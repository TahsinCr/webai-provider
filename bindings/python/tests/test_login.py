"""Unit tests for temporary-profile CDP interactive browser login."""

from __future__ import annotations

import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from webaiprovider.accounts import WebAIAccount, login_browser_session
from webaiprovider.accounts.cdp import DevToolsError
from webaiprovider.errors import (
    ProfileError,
    ProfileSessionNotFoundError,
    ProfileTimeoutError,
)


class _FakeProc:
    def __init__(self, exit_codes: list[int | None] | None = None) -> None:
        self._codes = list(exit_codes or [None])
        self.terminated = False
        self.killed = False

    def poll(self) -> int | None:
        if len(self._codes) > 1:
            return self._codes.pop(0)
        return self._codes[0]

    def terminate(self) -> None:
        self.terminated = True

    def wait(self, timeout: float | None = None) -> int:
        del timeout
        return 0

    def kill(self) -> None:
        self.killed = True


class LoginTests(unittest.TestCase):
    def test_login_browser_session_polls_oauth_then_returns_cookies_and_cleans_up(self) -> None:
        with tempfile.TemporaryDirectory() as parent:
            temp_profile = Path(parent) / "temp-prof"
            temp_profile.mkdir()
            fake_proc = _FakeProc([None, None, None, None])
            popen_calls: list[list[str]] = []

            def _fake_popen(cmd, **_kwargs):
                popen_calls.append(cmd)
                return fake_proc

            cookie_responses = iter(
                [
                    DevToolsError("Open the provider in the connected browser first"),
                    [
                        {
                            "domain": ".chatgpt.com",
                            "name": "cf_clearance",
                            "value": "cf1",
                            "path": "/",
                        }
                    ],
                    [
                        {
                            "domain": "chatgpt.com",
                            "name": "__Secure-next-auth.session-token",
                            "value": "sess-secret",
                            "path": "/",
                            "secure": True,
                        },
                        {
                            "domain": "chatgpt.com",
                            "name": "unrelated",
                            "value": "drop-me",
                            "path": "/",
                        },
                    ],
                ]
            )

            def _fake_read_cookies(_cdp_url: str, _origin: str):
                item = next(cookie_responses)
                if isinstance(item, Exception):
                    raise item
                return item

            with (
                patch(
                    "webaiprovider.accounts.login._find_browser_executable",
                    return_value=("edge", "/usr/bin/msedge"),
                ),
                patch("webaiprovider.accounts.login._pick_free_port", return_value=9333),
                patch(
                    "webaiprovider.accounts.login.tempfile.mkdtemp",
                    return_value=str(temp_profile),
                ),
                patch("webaiprovider.accounts.login.subprocess.Popen", side_effect=_fake_popen),
                patch(
                    "webaiprovider.accounts.login.is_devtools_available",
                    side_effect=[False, True],
                ),
                patch(
                    "webaiprovider.accounts.login.read_provider_cookies",
                    side_effect=_fake_read_cookies,
                ),
                patch("webaiprovider.accounts.login.time.sleep"),
            ):
                cookies = login_browser_session(
                    "chatgpt", browser="edge", timeout=30, poll_interval=0.1
                )

            self.assertEqual(cookies, {"__Secure-next-auth.session-token": "sess-secret"})
            self.assertTrue(fake_proc.terminated)
            self.assertFalse(temp_profile.exists())
            self.assertEqual(popen_calls[0][0], "/usr/bin/msedge")
            self.assertIn("--remote-debugging-port=9333", popen_calls[0])
            self.assertIn(f"--user-data-dir={temp_profile}", popen_calls[0])
            self.assertEqual(popen_calls[0][-1], "https://chatgpt.com")

    def test_login_raises_when_browser_closed_early(self) -> None:
        with tempfile.TemporaryDirectory() as parent:
            temp_profile = Path(parent) / "closed-prof"
            temp_profile.mkdir()
            fake_proc = _FakeProc([0])
            with (
                patch(
                    "webaiprovider.accounts.login._find_browser_executable",
                    return_value=("chrome", "/usr/bin/google-chrome"),
                ),
                patch("webaiprovider.accounts.login._pick_free_port", return_value=9444),
                patch(
                    "webaiprovider.accounts.login.tempfile.mkdtemp",
                    return_value=str(temp_profile),
                ),
                patch("webaiprovider.accounts.login.subprocess.Popen", return_value=fake_proc),
                self.assertRaises(ProfileSessionNotFoundError),
            ):
                login_browser_session("claude", timeout=10)
            self.assertFalse(temp_profile.exists())

    def test_login_raises_timeout_and_rejects_non_chromium(self) -> None:
        with self.assertRaises(ProfileError):
            login_browser_session("chatgpt", browser="firefox")

        with tempfile.TemporaryDirectory() as parent:
            temp_profile = Path(parent) / "timeout-prof"
            temp_profile.mkdir()
            fake_proc = _FakeProc([None])
            clock_vals = iter([0.0, 0.1, 0.2, 5.0])
            with (
                patch(
                    "webaiprovider.accounts.login._find_browser_executable",
                    return_value=("chrome", "/usr/bin/google-chrome"),
                ),
                patch("webaiprovider.accounts.login._pick_free_port", return_value=9555),
                patch(
                    "webaiprovider.accounts.login.tempfile.mkdtemp",
                    return_value=str(temp_profile),
                ),
                patch("webaiprovider.accounts.login.subprocess.Popen", return_value=fake_proc),
                patch("webaiprovider.accounts.login.is_devtools_available", return_value=True),
                patch(
                    "webaiprovider.accounts.login.read_provider_cookies",
                    return_value=[],
                ),
                patch("webaiprovider.accounts.login.time.monotonic", side_effect=clock_vals),
                patch("webaiprovider.accounts.login.time.sleep"),
                self.assertRaises(ProfileTimeoutError),
            ):
                login_browser_session("grok", timeout=1.0, poll_interval=0.1)
            self.assertTrue(fake_proc.terminated)
            self.assertFalse(temp_profile.exists())

    def test_webai_account_from_login_wraps_cookies(self) -> None:
        with patch(
            "webaiprovider.accounts.login.login_browser_session",
            return_value={"sessionKey": "sk-login"},
        ) as mock_login:
            acc = WebAIAccount.from_login(
                "claude", browser="edge", timeout=42, id="c1", name="Work"
            )
        mock_login.assert_called_once_with("claude", browser="edge", timeout=42)
        self.assertEqual(acc.provider, "claude")
        self.assertEqual(acc.id, "c1")
        self.assertEqual(acc.name, "Work")
        self.assertEqual(acc.store().load(), {"sessionKey": "sk-login"})
