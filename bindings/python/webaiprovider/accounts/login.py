"""Temporary-profile interactive browser login via Chrome DevTools Protocol."""

from __future__ import annotations

import contextlib
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from ..errors import (
    ProfileError,
    ProfileNotFoundError,
    ProfileSessionNotFoundError,
    ProfileTimeoutError,
)
from ..provider import WebAIProviderType
from .cdp import DevToolsError, is_devtools_available, read_provider_cookies
from .cookie_policy import PROVIDER_COOKIE_POLICIES
from .cookies import select_cookies
from .profiles import _browser_source, default_browser

_CHROMIUM_LOGIN_BROWSERS: tuple[str, ...] = (
    "edge",
    "chrome",
    "brave",
    "brave-origin",
    "chromium",
    "vivaldi",
    "arc",
)

_BROWSER_EXECUTABLES: dict[str, tuple[str, ...]] = {
    "edge": (
        "msedge",
        "microsoft-edge",
        "microsoft-edge-stable",
        "microsoft-edge-beta",
        "microsoft-edge-dev",
    ),
    "chrome": (
        "google-chrome",
        "google-chrome-stable",
        "google-chrome-beta",
        "chrome",
    ),
    "brave": ("brave-browser", "brave-browser-stable", "brave"),
    "brave-origin": ("brave-origin", "brave-origin-browser"),
    "chromium": ("chromium", "chromium-browser", "ungoogled-chromium"),
    "vivaldi": ("vivaldi", "vivaldi-stable"),
    "arc": ("arc",),
}

_BROWSER_PLATFORM_PATHS: dict[str, dict[str, tuple[str, ...]]] = {
    "edge": {
        "win32": (
            "Microsoft/Edge/Application/msedge.exe",
            "Microsoft/Edge Beta/Application/msedge.exe",
        ),
        "darwin": ("/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge",),
    },
    "chrome": {
        "win32": ("Google/Chrome/Application/chrome.exe",),
        "darwin": ("/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",),
    },
    "brave": {
        "win32": ("BraveSoftware/Brave-Browser/Application/brave.exe",),
        "darwin": ("/Applications/Brave Browser.app/Contents/MacOS/Brave Browser",),
    },
    "brave-origin": {
        "win32": ("BraveSoftware/Brave-Origin/Application/brave.exe",),
        "darwin": ("/Applications/Brave Origin.app/Contents/MacOS/Brave Origin",),
    },
    "chromium": {
        "win32": ("Chromium/Application/chrome.exe",),
        "darwin": ("/Applications/Chromium.app/Contents/MacOS/Chromium",),
    },
    "vivaldi": {
        "win32": ("Vivaldi/Application/vivaldi.exe",),
        "darwin": ("/Applications/Vivaldi.app/Contents/MacOS/Vivaldi",),
    },
    "arc": {
        "win32": ("Arc/Application/arc.exe",),
        "darwin": ("/Applications/Arc.app/Contents/MacOS/Arc",),
    },
}


def _find_for_canonical_browser(browser_name: str) -> str | None:
    for binary in _BROWSER_EXECUTABLES.get(browser_name, ()):
        found = shutil.which(binary)
        if found:
            return found

    platform_map = _BROWSER_PLATFORM_PATHS.get(browser_name, {})
    platform_key = "win32" if sys.platform == "win32" else sys.platform
    rel_or_abs = platform_map.get(platform_key, ())
    if platform_key == "win32":
        bases = [
            Path(env_val)
            for env_key in ("PROGRAMFILES", "PROGRAMFILES(X86)", "LOCALAPPDATA")
            if (env_val := os.environ.get(env_key))
        ]
        for rel in rel_or_abs:
            for base in bases:
                candidate = base / rel
                if candidate.is_file():
                    return str(candidate)
    else:
        for abs_path in rel_or_abs:
            candidate = Path(abs_path)
            if candidate.is_file():
                return str(candidate)
    return None


def _find_browser_executable(browser: str | None = None) -> tuple[str, str]:
    if browser is not None:
        raw = browser.strip().lower()
        source = _browser_source(raw)
        canonical = source.location if source is not None else raw
        if canonical not in _CHROMIUM_LOGIN_BROWSERS:
            raise ProfileError(
                "Interactive browser login requires a Chromium-based browser "
                "(chrome, edge, brave, chromium, vivaldi, arc)"
            )
        executable = _find_for_canonical_browser(canonical)
        if executable is None:
            raise ProfileNotFoundError(
                f"Browser executable not found for interactive login: {canonical}"
            )
        return canonical, executable

    candidates: list[str] = []
    detected_default = default_browser()
    if detected_default in _CHROMIUM_LOGIN_BROWSERS:
        candidates.append(detected_default)
    for item in _CHROMIUM_LOGIN_BROWSERS:
        if item not in candidates:
            candidates.append(item)

    for candidate in candidates:
        executable = _find_for_canonical_browser(candidate)
        if executable is not None:
            return candidate, executable
    raise ProfileNotFoundError("No supported Chromium browser executable found for login")


def _pick_free_port() -> int:
    with contextlib.closing(socket.socket(socket.AF_INET, socket.SOCK_STREAM)) as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


def login_browser_session(
    provider: WebAIProviderType | str,
    *,
    browser: str | None = None,
    timeout: float = 300.0,
    poll_interval: float = 1.0,
) -> dict[str, str]:
    """Launch an isolated temporary browser profile to log in and capture provider cookies via CDP."""
    provider_name = WebAIProviderType.parse(provider).value
    policy = PROVIDER_COOKIE_POLICIES[provider_name]
    _, executable = _find_browser_executable(browser)
    port = _pick_free_port()
    cdp_url = f"http://127.0.0.1:{port}"
    temp_dir = tempfile.mkdtemp(prefix=f"webai-login-{provider_name}-")
    proc: subprocess.Popen[bytes] | None = None
    try:
        proc = subprocess.Popen(
            [
                executable,
                f"--remote-debugging-port={port}",
                f"--user-data-dir={temp_dir}",
                "--no-first-run",
                "--no-default-browser-check",
                "--disable-default-apps",
                policy.origin,
            ],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        deadline = time.monotonic() + max(timeout, 0.1)
        ready = False
        while not ready:
            if proc.poll() is not None:
                raise ProfileSessionNotFoundError("Browser closed before login completed")
            if is_devtools_available(cdp_url, timeout=0.5):
                ready = True
                break
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise ProfileTimeoutError("Browser login timed out before debugger became ready")
            time.sleep(min(0.25, remaining))

        while True:
            if proc.poll() is not None:
                raise ProfileSessionNotFoundError("Browser closed before login completed")
            try:
                raw_cookies = read_provider_cookies(cdp_url, policy.origin)
            except DevToolsError:
                raw_cookies = None
            if raw_cookies is not None:
                try:
                    return select_cookies(raw_cookies, provider_name)
                except ProfileSessionNotFoundError:
                    pass
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise ProfileTimeoutError("Browser login timed out before authentication completed")
            time.sleep(min(poll_interval, max(0.05, remaining)))
    finally:
        if proc is not None and proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.kill()
                with contextlib.suppress(subprocess.TimeoutExpired, OSError):
                    proc.wait(timeout=2)
        shutil.rmtree(temp_dir, ignore_errors=True)
