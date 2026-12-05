from __future__ import annotations

import json
import sqlite3
import tempfile
import unittest
from contextlib import closing
from pathlib import Path
from subprocess import CompletedProcess, TimeoutExpired
from types import SimpleNamespace
from unittest.mock import patch

from webaiprovider.accounts import profiles
from webaiprovider.accounts.cookies import import_cookies
from webaiprovider.accounts.profiles import BrowserProfile, snapshot_sqlite_file
from webaiprovider.errors import (
    ProfileError,
    ProfileInvalidResultError,
    ProfileNotFoundError,
    ProfileSessionNotFoundError,
    ProfileTimeoutError,
)


class BrowserProfileTests(unittest.TestCase):
    def test_chromium_uses_last_profile_and_rejects_traversal(self):
        with tempfile.TemporaryDirectory() as directory:
            home = Path(directory)
            root = home / ".config/google-chrome"
            state = root / "Local State"
            state.parent.mkdir(parents=True)
            state.write_text(json.dumps({"profile": {"last_used": "Profile 2"}}))
            cookies = root / "Profile 2/Network/Cookies"
            cookies.parent.mkdir(parents=True)
            cookies.touch()

            with (
                patch.object(profiles.Path, "home", return_value=home),
                patch.object(profiles, "_default_id", return_value="google-chrome"),
                patch.object(profiles.sys, "platform", "linux"),
                patch.dict("os.environ", {"XDG_CONFIG_HOME": str(home / ".config")}),
            ):
                profile = profiles.default_profile()
                self.assertEqual(profile.family, "chromium")
                self.assertEqual(profile.cookies, cookies)
                self.assertEqual(profile.key_file, state)
                self.assertEqual(profiles.list_profiles(), [profile])

                state.write_text(json.dumps({"profile": {"last_used": "../outside"}}))
                with self.assertRaises(ProfileNotFoundError):
                    profiles.default_profile()

    def test_firefox_default_profile_comes_from_profiles_ini(self):
        with tempfile.TemporaryDirectory() as directory:
            home = Path(directory)
            root = home / ".mozilla/firefox"
            profile_dir = root / "Profiles/default"
            profile_dir.mkdir(parents=True)
            (profile_dir / "cookies.sqlite").touch()
            (root / "profiles.ini").write_text(
                "[Profile0]\nName=default\nIsRelative=1\nPath=Profiles/default\nDefault=1\n",
                encoding="utf-8",
            )

            with (
                patch.object(profiles.Path, "home", return_value=home),
                patch.object(profiles, "_default_id", return_value="firefox"),
                patch.object(profiles.sys, "platform", "linux"),
            ):
                profile = profiles.default_profile()

            self.assertEqual(profile.family, "firefox")
            self.assertEqual(profile.cookies, profile_dir / "cookies.sqlite")
            self.assertIsNone(profile.key_file)

    def test_edge_profiles_are_discoverable_and_selectable_by_returned_browser(self):
        with tempfile.TemporaryDirectory() as directory:
            home = Path(directory)
            cookies = home / ".config/microsoft-edge/Default/Network/Cookies"
            cookies.parent.mkdir(parents=True)
            cookies.touch()

            with (
                patch.object(profiles.Path, "home", return_value=home),
                patch.object(profiles.sys, "platform", "linux"),
                patch.dict("os.environ", {"XDG_CONFIG_HOME": str(home / ".config")}),
            ):
                profile = profiles.default_profile("microsoft-edge.desktop")
                self.assertIn(profile, profiles.list_all_profiles())
                self.assertEqual(profiles.default_profile(profile.browser, profile.id), profile)

    def test_firefox_cookie_rows_exclude_containers_and_other_hosts(self):
        with tempfile.TemporaryDirectory() as directory:
            cookie_file = Path(directory) / "cookies.sqlite"
            with closing(sqlite3.connect(cookie_file)) as database, database:
                database.execute(
                    "CREATE TABLE moz_cookies "
                    "(host TEXT, path TEXT, isSecure INTEGER, expiry INTEGER, "
                    "name TEXT, value TEXT, isHttpOnly INTEGER, originAttributes TEXT)"
                )
                database.executemany(
                    "INSERT INTO moz_cookies VALUES (?, '/', 1, 0, 'sessionKey', ?, 1, ?)",
                    [
                        (".claude.ai", "account", ""),
                        (".claude.ai", "container", "^userContextId=1"),
                        (".example.com", "other", ""),
                    ],
                )

            rows = profiles._firefox_rows(cookie_file, "claude")

        self.assertEqual([row[5] for row in rows], ["account"])

    def test_firefox_session_backup_filters_other_sites_and_private_contexts(self):
        with tempfile.TemporaryDirectory() as directory:
            profile_dir = Path(directory)
            backup = profile_dir / "sessionstore.js"
            backup.write_text(
                json.dumps(
                    {
                        "cookies": [
                            {"host": ".claude.ai", "name": "sessionKey", "value": "ok"},
                            {"host": ".example.com", "name": "sessionKey", "value": "other"},
                            {
                                "host": ".claude.ai",
                                "name": "sessionKey",
                                "value": "private",
                                "userContextId": 1,
                            },
                        ]
                    }
                ),
                encoding="utf-8",
            )

            cookies = profiles._firefox_session_cookies(profile_dir, "claude")

        self.assertEqual([cookie["value"] for cookie in cookies], ["ok"])

    def test_sqlite_snapshot_copies_sidecars_and_cleans_up(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "cookies.sqlite"
            source.write_bytes(b"database")
            source.with_name(source.name + "-wal").write_bytes(b"wal")
            source.with_name(source.name + "-journal").write_bytes(b"journal")

            snapshot, temp_dir = snapshot_sqlite_file(source)
            snapshot_dir = Path(temp_dir.name)
            try:
                self.assertEqual(snapshot.read_bytes(), b"database")
                self.assertEqual(snapshot.with_name(snapshot.name + "-wal").read_bytes(), b"wal")
                self.assertEqual(
                    snapshot.with_name(snapshot.name + "-journal").read_bytes(), b"journal"
                )
            finally:
                temp_dir.cleanup()

            self.assertFalse(snapshot_dir.exists())


class CookieImportBoundaryTests(unittest.TestCase):
    def setUp(self):
        self.profile = BrowserProfile(
            "chromium", "chromium", Path("/profile/Cookies"), Path("/profile/Local State")
        )

    @patch("webaiprovider.accounts.cookies.subprocess.run")
    def test_import_passes_profile_to_isolated_reader_and_parses_credentials(self, run):
        run.return_value = CompletedProcess([], 0, '{"sessionKey":"fixture-cookie"}', "")

        family, cookies = import_cookies("claude", profile=self.profile)

        payload = json.loads(run.call_args.kwargs["input"])
        self.assertEqual(family, "chromium")
        self.assertEqual(cookies, {"sessionKey": "fixture-cookie"})
        self.assertEqual(payload["cookies"], str(self.profile.cookies))
        self.assertEqual(payload["key_file"], str(self.profile.key_file))
        self.assertEqual(run.call_args.kwargs["timeout"], 25)

    def test_import_rejects_missing_session_and_invalid_output(self):
        with (
            patch(
                "webaiprovider.accounts.cookies.subprocess.run",
                return_value=SimpleNamespace(returncode=2, stdout=""),
            ),
            self.assertRaises(ProfileSessionNotFoundError),
        ):
            import_cookies("claude", profile=self.profile)

        with (
            patch(
                "webaiprovider.accounts.cookies.subprocess.run",
                return_value=SimpleNamespace(returncode=0, stdout="[]"),
            ),
            self.assertRaises(ProfileInvalidResultError),
        ):
            import_cookies("claude", profile=self.profile)

    def test_import_translates_reader_timeout(self):
        with (
            patch(
                "webaiprovider.accounts.cookies.subprocess.run",
                side_effect=TimeoutExpired("reader", 25),
            ),
            self.assertRaises(ProfileTimeoutError),
        ):
            import_cookies("claude", profile=self.profile)

    def test_chromium_lists_multiple_profiles_and_matches_by_name_or_id(self):
        with tempfile.TemporaryDirectory() as directory:
            home = Path(directory)
            root = home / ".config/google-chrome"
            state = root / "Local State"
            state.parent.mkdir(parents=True)
            state.write_text(
                json.dumps(
                    {
                        "profile": {
                            "last_used": "Profile 1",
                            "info_cache": {
                                "Default": {"name": "Personal", "user_name": "me@example.com"},
                                "Profile 1": {"name": "Work", "user_name": "work@example.com"},
                            },
                        }
                    }
                )
            )
            for name in ("Default", "Profile 1"):
                cookies = root / name / "Network/Cookies"
                cookies.parent.mkdir(parents=True)
                cookies.touch()

            with (
                patch.object(profiles.Path, "home", return_value=home),
                patch.object(profiles.sys, "platform", "linux"),
                patch.dict("os.environ", {"XDG_CONFIG_HOME": str(home / ".config")}),
            ):
                found = profiles.list_profiles("chrome")
                self.assertEqual([p.id for p in found], ["Profile 1", "Default"])
                self.assertTrue(found[0].is_default)
                self.assertFalse(found[1].is_default)
                self.assertEqual(found[0].name, "Work (work@example.com)")
                self.assertEqual(
                    profiles.default_profile("chrome", profile="Personal").id, "Default"
                )
                self.assertEqual(
                    profiles.default_profile("chrome", profile="Profile 1").id, "Profile 1"
                )

    def test_profile_id_takes_precedence_and_ambiguous_names_are_rejected(self):
        personal = BrowserProfile(
            "chromium", "chrome", Path("/personal"), id="Default", name="Work"
        )
        shared = BrowserProfile("chromium", "chrome", Path("/shared"), id="Profile 1", name="Work")
        work = BrowserProfile("chromium", "chrome", Path("/work"), id="Work", name="Office")
        with patch.object(profiles, "list_profiles", return_value=[personal, shared, work]):
            self.assertEqual(profiles.default_profile("chrome", "work"), work)
        with patch.object(profiles, "list_profiles", return_value=[personal, shared]):
            with self.assertRaisesRegex(ProfileError, "ambiguous"):
                profiles.default_profile("chrome", "Work")

    def test_firefox_lists_multiple_profiles_without_failing(self):
        with tempfile.TemporaryDirectory() as directory:
            home = Path(directory)
            root = home / ".mozilla/firefox"
            p1 = root / "Profiles/one"
            p2 = root / "Profiles/two"
            p1.mkdir(parents=True)
            p2.mkdir(parents=True)
            (p1 / "cookies.sqlite").touch()
            (p2 / "cookies.sqlite").touch()
            (root / "profiles.ini").write_text(
                "[Install1]\nDefault=Profiles/one\n"
                "[Install2]\nDefault=Profiles/two\n"
                "[Profile0]\nName=Personal\nIsRelative=1\nPath=Profiles/one\n"
                "[Profile1]\nName=Work\nIsRelative=1\nPath=Profiles/two\n",
                encoding="utf-8",
            )

            with (
                patch.object(profiles.Path, "home", return_value=home),
                patch.object(profiles.sys, "platform", "linux"),
            ):
                found = profiles.list_profiles("firefox")
                self.assertEqual(len(found), 2)
                self.assertEqual(profiles.default_profile("firefox", profile="Work").id, "two")

    def test_import_cookies_falls_back_across_profiles_until_session_found(self):
        p1 = BrowserProfile("chromium", "chrome", Path("/tmp/p1/Cookies"), id="Default")
        p2 = BrowserProfile("chromium", "chrome", Path("/tmp/p2/Cookies"), id="Profile 1")
        responses = [
            SimpleNamespace(returncode=2, stdout=""),
            SimpleNamespace(returncode=0, stdout=json.dumps({"sessionKey": "ok"})),
        ]
        with (
            patch("webaiprovider.accounts.profiles.list_profiles", return_value=[p1, p2]),
            patch("webaiprovider.accounts.cookies.subprocess.run", side_effect=responses) as run,
        ):
            family, cookies = import_cookies("claude", browser="chrome")
            self.assertEqual(family, "chromium")
            self.assertEqual(cookies, {"sessionKey": "ok"})
            self.assertEqual(run.call_count, 2)

    def test_default_browser_maps_os_tokens_and_handles_failures(self):
        with patch("webaiprovider.accounts.profiles._default_id", return_value="MSEdgeHTM"):
            self.assertEqual(profiles.default_browser(), "edge")
            self.assertEqual(
                __import__("webaiprovider").WebAIAccount.default_browser(),
                "edge",
            )
        with patch(
            "webaiprovider.accounts.profiles._default_id",
            return_value="google-chrome.desktop",
        ):
            self.assertEqual(profiles.default_browser(), "chrome")
        with patch("webaiprovider.accounts.profiles._default_id", return_value="unknown.desktop"):
            self.assertIsNone(profiles.default_browser())
        with patch("webaiprovider.accounts.profiles._default_id", side_effect=OSError("no xdg")):
            self.assertIsNone(profiles.default_browser())

    def test_pure_python_lz4_block_decompress_and_bounds_safety(self):
        # Overlapping RLE match: literal "AB" (len=2) + match offset=2, match_len=6 -> "ABABABAB"
        rle_block = bytes([(2 << 4) | (6 - 4)]) + b"AB" + (2).to_bytes(2, "little")
        self.assertEqual(profiles._decompress_lz4_block(rle_block, 8, max_size=1024), b"ABABABAB")

        # Full Firefox recovery.jsonlz4 round-trip (literal-only block)
        payload = json.dumps(
            {
                "cookies": [
                    {"host": "claude.ai", "name": "sessionKey", "value": "sk-ff-123"},
                    {"host": "example.com", "name": "other", "value": "drop"},
                ]
            }
        ).encode("utf-8")
        # Encode as pure literal LZ4 block: token=(15<<4)|0 + extended literal length + payload
        rem_len = len(payload) - 15
        ext = bytearray()
        while rem_len >= 255:
            ext.append(255)
            rem_len -= 255
        ext.append(rem_len)
        lz4_block = bytes([0xF0]) + bytes(ext) + payload
        moz_file = b"mozLz40\0" + len(payload).to_bytes(4, "little") + lz4_block

        with tempfile.TemporaryDirectory() as directory:
            prof_dir = Path(directory)
            backups = prof_dir / "sessionstore-backups"
            backups.mkdir()
            (backups / "recovery.jsonlz4").write_bytes(moz_file)
            cookies = profiles._firefox_session_cookies(prof_dir, "claude")
            self.assertEqual(len(cookies), 1)
            self.assertEqual(cookies[0]["value"], "sk-ff-123")

        # Bounds / bomb safety checks
        with self.assertRaises(ValueError):
            profiles._decompress_lz4_block(rle_block, 2048, max_size=1024)
        with self.assertRaises(ValueError):
            profiles._decompress_lz4_block(rle_block, 4, max_size=1024)
        with self.assertRaises(ValueError):
            # offset=0 invalid
            profiles._decompress_lz4_block(bytes([0x10]) + b"A" + b"\x00\x00", 5, max_size=1024)
        with self.assertRaises(ValueError):
            # offset > len(out) invalid
            profiles._decompress_lz4_block(bytes([0x10]) + b"A" + b"\x05\x00", 5, max_size=1024)
