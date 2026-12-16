"""Optional desktop browser profile and cookie extraction add-on for ``webai-provider``."""

from __future__ import annotations

from dataclasses import dataclass

from webaiprovider.errors import (
    ProfileDatabaseError,
    ProfileDecryptionError,
    ProfileDependencyError,
    ProfileError,
    ProfileInvalidResultError,
    ProfileKeyringError,
    ProfileNotFoundError,
    ProfilePermissionError,
    ProfileSessionNotFoundError,
    ProfileTimeoutError,
)

try:
    from . import _native
except ImportError:  # pragma: no cover - optional compiled addon fallback
    _native = None  # type: ignore[assignment]

__all__ = [
    "BrowserProfile",
    "BrowserCookie",
    "has_native_addon",
    "abi_version",
    "list_profiles",
    "extract_cookies",
    "extract_cookies_from_profile",
    "cdp_extract_cookies",
    "login_interactive",
]

_PROFILE_ERRORS = {
    401: ProfileNotFoundError,
    402: ProfileSessionNotFoundError,
    403: ProfileDependencyError,
    404: ProfilePermissionError,
    405: ProfileDatabaseError,
    406: ProfileKeyringError,
    407: ProfileDecryptionError,
    408: ProfileTimeoutError,
    409: ProfileInvalidResultError,
}


@dataclass(frozen=True, slots=True)
class BrowserProfile:
    family: str
    browser: str
    id: str
    name: str
    cookies_path: str
    key_file_path: str = ""


@dataclass(frozen=True, slots=True)
class BrowserCookie:
    name: str
    value: str
    domain: str
    path: str
    expires_unix: int
    secure: bool


def has_native_addon() -> bool:
    return _native is not None


def _require_native():
    if _native is None:
        raise ProfileDependencyError(
            "webaiprovider_browser_auth native extension is not built; build bindings/python/browser-auth"
        )
    return _native


def _translate_error(exc: Exception) -> ProfileError:
    status = int(getattr(exc, "status", 400))
    msg = str(getattr(exc, "message", None) or exc)
    cls = _PROFILE_ERRORS.get(status, ProfileError)
    return cls(msg)


def abi_version() -> int:
    return int(_require_native().abi_version())


def list_profiles(browser_selector: str = "") -> list[BrowserProfile]:
    mod = _require_native()
    try:
        rows = mod.list_profiles(browser_selector)
    except mod.BrowserAuthError as exc:
        raise _translate_error(exc) from None
    return [BrowserProfile(**row) for row in rows]


def extract_cookies(
    provider: str,
    browser_selector: str = "",
    profile_id: str = "",
) -> list[BrowserCookie]:
    mod = _require_native()
    try:
        rows = mod.extract_cookies(provider, browser_selector, profile_id)
    except mod.BrowserAuthError as exc:
        raise _translate_error(exc) from None
    return [BrowserCookie(**row) for row in rows]


def extract_cookies_from_profile(
    provider: str,
    family: str,
    cookies_path: str,
    key_file_path: str = "",
) -> list[BrowserCookie]:
    mod = _require_native()
    try:
        rows = mod.extract_cookies_from_profile(provider, family, cookies_path, key_file_path)
    except mod.BrowserAuthError as exc:
        raise _translate_error(exc) from None
    return [BrowserCookie(**row) for row in rows]


def cdp_extract_cookies(
    provider: str,
    cdp_http_url: str,
    timeout_ms: int = 5000,
) -> list[BrowserCookie]:
    mod = _require_native()
    try:
        rows = mod.cdp_extract_cookies(provider, cdp_http_url, timeout_ms)
    except mod.BrowserAuthError as exc:
        raise _translate_error(exc) from None
    return [BrowserCookie(**row) for row in rows]


def login_interactive(
    provider: str,
    browser_selector: str = "",
    profile_id: str = "",
    timeout_ms: int = 120000,
    *,
    headless: bool = False,
) -> list[BrowserCookie]:
    mod = _require_native()
    try:
        rows = mod.login_interactive(
            provider, browser_selector, profile_id, timeout_ms, bool(headless)
        )
    except mod.BrowserAuthError as exc:
        raise _translate_error(exc) from None
    return [BrowserCookie(**row) for row in rows]
