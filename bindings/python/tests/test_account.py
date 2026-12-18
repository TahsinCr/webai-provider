"""Account, credential store, and browser cookie import tests."""

import gc
import os
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import Mock, patch

from webaiprovider import WebAIProvider
from webaiprovider.accounts import (
    FileCredentialStore,
    MemoryCredentialStore,
    SessionState,
    SessionStatus,
    WebAIAccount,
    extract_cookie_map,
    read_session,
    session_exists,
    session_fingerprint,
)
from webaiprovider.accounts.cookie_policy import ALLOWED_PROVIDER_ORIGINS
from webaiprovider.accounts.credentials import _SESSION_WRITE_LOCKS, _session_write_lock
from webaiprovider.accounts.filters import (
    ProviderCookieFilter,
    filter_provider_cookies,
)
from webaiprovider.accounts.importer import (
    CookieReader,
    import_browser_session,
)
from webaiprovider.base import Capability
from webaiprovider.errors import AccountPaused, WebAIProviderError


class AccountsTests(unittest.TestCase):
    def test_account_creation_and_store_resolution(self):
        mem_acc = WebAIAccount(
            id="acc-1",
            provider="chatgpt",
            credentials={"session": "token123"},
            capabilities=(Capability.CHAT,),
            name="Primary",
        )
        self.assertEqual(mem_acc.id, "acc-1")
        self.assertEqual(mem_acc.provider, "chatgpt")
        self.assertEqual(mem_acc.name, "Primary")
        self.assertTrue(mem_acc.is_active)
        store = mem_acc.store()
        self.assertIsInstance(store, MemoryCredentialStore)
        self.assertEqual(store.load(), {"session": "token123"})

        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "creds.json"
            file_acc = WebAIAccount(
                id="acc-2",
                provider="claude",
                credentials=path,
            )
            file_store = file_acc.store()
            self.assertIsInstance(file_store, FileCredentialStore)
            file_store.save({"sessionKey": "sk-123"})
            self.assertTrue(file_store.exists())
            self.assertEqual(file_store.load(), {"sessionKey": "sk-123"})

    def test_file_credential_store_lifecycle_and_permissions(self):
        with tempfile.TemporaryDirectory() as folder:
            p = Path(folder) / "sub" / "store.json"
            store = FileCredentialStore(p)
            self.assertFalse(store.exists())
            self.assertFalse(session_exists(store))

            with self.assertRaises(AccountPaused):
                store.load()

            payload = {"auth": "secret_abc"}
            store.save(payload)
            self.assertTrue(store.exists())
            self.assertTrue(session_exists(p))
            self.assertEqual(store.load(), payload)
            self.assertEqual(read_session(store), payload)
            self.assertEqual(read_session(p), payload)

            if os.name != "nt":
                self.assertEqual(p.stat().st_mode & 0o777, 0o600)

            p.write_text("invalid json")
            with self.assertRaises(AccountPaused):
                store.load()

            p.write_bytes(b"a" * 1_048_577)
            with self.assertRaises(AccountPaused):
                store.load()

            store.delete()
            self.assertFalse(store.exists())
            self.assertFalse(session_exists(p))

    def test_memory_credential_store_lifecycle(self):
        store = MemoryCredentialStore()
        self.assertFalse(store.exists())
        self.assertFalse(session_exists(store))

        with self.assertRaises(AccountPaused):
            store.load()

        store.save({"key": "value"})
        self.assertTrue(store.exists())
        self.assertEqual(store.load(), {"key": "value"})

        store.delete()
        self.assertFalse(store.exists())
        with self.assertRaises(AccountPaused):
            store.load()

    def test_session_status(self):
        status = SessionStatus(state=SessionState.AUTHENTICATED, saved_snapshot=True)
        self.assertEqual(status.state, SessionState.AUTHENTICATED)
        self.assertTrue(status.saved_snapshot)
        self.assertIsNone(status.reason)

    def test_blocking_provider_reads_session_status_on_caller_without_starting_loop(self):
        caller = threading.get_ident()
        threads = []

        def exists(_store):
            threads.append(threading.get_ident())
            return True

        with patch.object(MemoryCredentialStore, "exists", exists):
            for kind in ("chatgpt", "claude", "gemini", "grok"):
                with self.subTest(provider=kind):
                    provider = WebAIProvider(WebAIAccount.from_cookies(kind, {"fixture": "saved"}))
                    try:
                        self.assertFalse(hasattr(provider, "_loop"))
                        self.assertFalse(hasattr(provider, "_provider"))
                        status = provider.session_status()
                        self.assertEqual(status.state, SessionState.UNKNOWN)
                        self.assertTrue(status.saved_snapshot)
                    finally:
                        provider.close()
                    with self.assertRaisesRegex(WebAIProviderError, "closing or is closed"):
                        provider.session_status()
        self.assertEqual(threads, [caller] * 4)

    def test_session_delete_serializes_with_an_in_progress_save(self):
        replacing = threading.Event()
        resume_save = threading.Event()
        delete_entered = threading.Event()
        replace = os.replace

        def delayed_replace(source, destination):
            replacing.set()
            if not resume_save.wait(5):
                raise AssertionError("Timed out waiting to finish the credential write")
            replace(source, destination)

        def observe_lock(path):
            if replacing.is_set():
                delete_entered.set()
            return _session_write_lock(path)

        with tempfile.TemporaryDirectory() as folder:
            store = FileCredentialStore(Path(folder) / "session.json")
            store.save({"generation": 1})

            def delete():
                store.delete()
                delete_entered.set()

            with (
                patch("webaiprovider.accounts.credentials.os.replace", delayed_replace),
                patch("webaiprovider.accounts.credentials._session_write_lock", observe_lock),
                ThreadPoolExecutor(max_workers=2) as workers,
            ):
                saving = workers.submit(store.save, {"generation": 2})
                try:
                    self.assertTrue(replacing.wait(5))
                    deleting = workers.submit(delete)
                    self.assertTrue(delete_entered.wait(5))
                finally:
                    resume_save.set()
                saving.result(timeout=5)
                deleting.result(timeout=5)

            self.assertFalse(store.exists())

    def test_session_write_lock_entries_reclaimed_by_gc(self):
        with tempfile.TemporaryDirectory() as folder:
            target = Path(folder) / "ephemeral.json"
            lock = _session_write_lock(target)
            with lock:
                self.assertGreater(len(_SESSION_WRITE_LOCKS), 0)
            del lock
            gc.collect()
            self.assertNotIn(str(target.resolve()), _SESSION_WRITE_LOCKS)
            self.assertEqual(len(_SESSION_WRITE_LOCKS), 0)

    def test_verified_session_reuses_snapshot_until_credentials_change_or_forget(self):

        from webaiprovider.resources.model import Model, ModelCatalog, ModelCatalogState

        account = WebAIAccount.from_cookies("grok", {"sso": "token-1"})
        catalog = ModelCatalog(ModelCatalogState.AVAILABLE, (Model("fast", "Grok"),))

        first = WebAIProvider(account)
        first._authenticate = Mock()
        first._load_catalog = Mock(return_value=catalog)
        first._ensure_native_client = Mock(return_value=Mock())
        first.open()
        first.close()
        first._load_catalog.assert_called_once()

        second = WebAIProvider(account)
        second._authenticate = Mock()
        second._load_catalog = Mock(side_effect=AssertionError("expected cached catalog"))
        second._ensure_native_client = Mock(return_value=Mock())
        second.open()
        self.assertEqual([item.id for item in second.models.list()], ["fast"])
        second._authenticate.assert_not_called()

        # Credential change invalidates the verified snapshot automatically.
        account.store().save({"sso": "token-2"})
        third = WebAIProvider(account)
        third._authenticate = Mock()
        third._load_catalog = Mock(return_value=catalog)
        third._ensure_native_client = Mock(return_value=Mock())
        third.open()
        third._load_catalog.assert_called_once()

        # Explicit forget_session clears the cached verified snapshot.
        third.forget_session()
        third.close()
        second.close()
        self.assertIsNone(account._verified_session)

    def test_gemini_verified_session_is_reused_and_cleared_on_account_paused(self):

        from webaiprovider.resources.model import Model, ModelCatalog, ModelCatalogState

        account = WebAIAccount.from_cookies(
            "gemini", {"__Secure-1PSID": "sid-1", "OSID": "o-1", "__Secure-OSID": "so-1"}
        )
        catalog = ModelCatalog(ModelCatalogState.AVAILABLE, (Model("gemini-hydrogen", "Hydrogen"),))

        first = WebAIProvider(account)
        first._ensure_native_client = Mock(return_value=Mock())
        first._load_catalog = Mock(return_value=catalog)
        first.open()
        first.close()

        second = WebAIProvider(account)
        second._ensure_native_client = Mock(return_value=Mock())
        second._load_catalog = Mock(side_effect=AssertionError("expected cached catalog"))
        second.open()
        self.assertEqual([item.id for item in second.models.list()], ["gemini-hydrogen"])
        with self.assertRaises(AccountPaused):
            with second._activity():
                raise AccountPaused("expired")
        second.close()

        self.assertEqual(first._load_catalog.call_count, 1)
        self.assertIsNone(account._verified_session)

    def test_sync_import_and_usage_does_not_load_async_providers(self):
        pkg_root = str(Path(__file__).resolve().parents[1])
        env = {**os.environ, "PYTHONPATH": pkg_root}
        code = (
            "import sys; "
            "from webaiprovider import WebAIAccount, WebAIProvider, ChatGPTWebAIProvider; "
            "p = WebAIProvider(WebAIAccount.from_cookies('chatgpt', {'a': 'b'})); "
            "assert 'webaiprovider.async_provider' not in sys.modules; "
            "assert 'webaiprovider._async_reactor' not in sys.modules; "
            "assert 'webaiprovider.providers.async_providers' not in sys.modules; "
            "p.close()"
        )
        proc = subprocess.run(
            [sys.executable, "-c", code],
            env=env,
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(proc.returncode, 0, msg=proc.stderr)

    def test_native_client_ensure_client_open_is_thread_safe(self):
        from webaiprovider._native import _NativeClient

        acc = WebAIAccount.from_cookies("chatgpt", {"a": "b"})
        native = _NativeClient(acc, "chatgpt")
        state = {"opened": False, "open_calls": 0}
        barrier = threading.Barrier(8)

        class FakeClient:
            def lifecycle_state(self):
                return 2 if state["opened"] else 0

            def open(self):
                time.sleep(0.02)
                state["open_calls"] += 1
                state["opened"] = True

            def close(self):
                state["opened"] = False

        fake_core = SimpleNamespace(
            WP_LIFECYCLE_OPEN=2,
            CoreError=RuntimeError,
            Account=lambda *a, **kw: object(),
            Client=lambda *a, **kw: FakeClient(),
        )
        with (
            patch("webaiprovider._native.require_core", return_value=fake_core),
            patch("webaiprovider._native.default_runtime", return_value=object()),
        ):

            def worker():
                barrier.wait()
                return native.ensure_client(opened=True)

            with ThreadPoolExecutor(max_workers=8) as pool:
                clients = [fut.result() for fut in [pool.submit(worker) for _ in range(8)]]

        self.assertEqual(state["open_calls"], 1)
        self.assertEqual(len(set(map(id, clients))), 1)
        native.close()


class AuthTests(unittest.TestCase):
    def test_cookie_policy_validation_matches_c_abi(self):
        from webaiprovider._native_bridge import _core

        assert _core is not None
        self.assertTrue(
            _core.cookie_policy_validate("chatgpt", {"__Secure-authjs.session-token": "fixture"})
        )
        self.assertTrue(_core.cookie_policy_validate("grok", {"sso-rw": "fixture"}))
        self.assertTrue(_core.cookie_policy_validate("gemini", {"__Secure-1PSID": "fixture"}))
        self.assertFalse(_core.cookie_policy_validate("grok", {"unrelated": "fixture"}))
        with patch.object(
            CookieReader, "read_provider_cookies", return_value={"__Secure-1PSID": "fixture"}
        ):
            self.assertEqual(
                import_browser_session("https://gemini.google.com"),
                {"__Secure-1PSID": "fixture"},
            )

    def test_origin_validation(self):
        for origin in ALLOWED_PROVIDER_ORIGINS:
            self.assertEqual(ProviderCookieFilter.validate_origin(origin), origin)

        for invalid in ("https://untrusted.com", "http://chatgpt.com", "ftp://example.com"):
            with self.assertRaises(ValueError):
                ProviderCookieFilter.validate_origin(invalid)

    def test_cookie_filtering_and_sanitation(self):
        from webaiprovider.accounts import REQUIRED_PROVIDER_COOKIES

        valid = {"sessionKey": "sk_valid_123", "extra": "val"}
        filtered = ProviderCookieFilter.filter_cookies("https://claude.ai", valid)
        self.assertEqual(filtered, valid)

        chatgpt_cookie = REQUIRED_PROVIDER_COOKIES["https://chatgpt.com"]
        chunked = {f"{chatgpt_cookie}.0": "chunk-zero", f"{chatgpt_cookie}.1": "chunk-one"}
        self.assertEqual(
            ProviderCookieFilter.filter_cookies("https://chatgpt.com", chunked), chunked
        )
        incomplete = {f"{chatgpt_cookie}.0": "chunk-zero", f"{chatgpt_cookie}.2": "chunk-two"}
        with self.assertRaises(AccountPaused):
            ProviderCookieFilter.filter_cookies("https://chatgpt.com", incomplete)
        with self.assertRaises(AccountPaused):
            ProviderCookieFilter.filter_cookies("https://chatgpt.com", {1: "invalid"})

        with self.assertRaises(AccountPaused):
            ProviderCookieFilter.filter_cookies("https://claude.ai", {"other": "token"})

        with self.assertRaises(AccountPaused):
            ProviderCookieFilter.filter_cookies("https://claude.ai", {})

        with self.assertRaises(AccountPaused):
            ProviderCookieFilter.filter_cookies(
                "https://claude.ai", {"sessionKey": "invalid\r\ntoken"}
            )

        with self.assertRaises(AccountPaused):
            ProviderCookieFilter.filter_cookies(
                "https://claude.ai", {"bad\nkey": "val", "sessionKey": "ok"}
            )

        gemini_valid = {"__Secure-1PSID": "sid_123"}
        self.assertEqual(
            filter_provider_cookies("https://gemini.google.com", gemini_valid), gemini_valid
        )

    def test_domain_matches(self):
        self.assertTrue(ProviderCookieFilter.domain_matches("claude.ai", "claude.ai"))
        self.assertTrue(ProviderCookieFilter.domain_matches("claude.ai", ".claude.ai"))
        self.assertTrue(ProviderCookieFilter.domain_matches("sub.claude.ai", ".claude.ai"))
        self.assertFalse(ProviderCookieFilter.domain_matches("evilclaude.ai", "claude.ai"))
        self.assertFalse(ProviderCookieFilter.domain_matches("claude.ai.attacker.com", "claude.ai"))

    def test_cookie_reader_provider_for_origin(self):
        self.assertEqual(CookieReader.provider_for_origin("https://chatgpt.com"), "chatgpt")
        self.assertEqual(CookieReader.provider_for_origin("https://claude.ai/chat"), "claude")
        self.assertEqual(CookieReader.provider_for_origin("gemini"), "gemini")
        with self.assertRaises(ValueError):
            CookieReader.provider_for_origin("https://unknown.com")

    def test_import_browser_session_with_mock_reader(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "imported.json"
            store = FileCredentialStore(path)

            mock_cookies = {"sso": "grok_sso_cookie"}
            with patch.object(CookieReader, "read_provider_cookies", return_value=mock_cookies):
                imported = import_browser_session("https://grok.com", target=store)
                self.assertEqual(imported, mock_cookies)
                self.assertTrue(store.exists())
                self.assertEqual(store.load(), mock_cookies)

    def test_extract_cookie_map_and_session_fingerprint_dedupe_rotating_noise(self):
        payload_a = {
            "headers": {
                "Cookie": (
                    "__Secure-next-auth.session-token.0=part0; "
                    "__Secure-next-auth.session-token.1=part1; "
                    "cf_clearance=cf_1; oai-did=did_1"
                )
            },
            "url": "https://chatgpt.com",
            "version": 1,
        }
        payload_b = {
            "headers": {
                "Cookie": (
                    "__Secure-next-auth.session-token.0=part0; "
                    "__Secure-next-auth.session-token.1=part1; "
                    "cf_clearance=cf_2; oai-did=did_2"
                )
            },
            "url": "https://chatgpt.com",
            "version": 2,
        }
        payload_other = {
            "headers": {
                "Cookie": (
                    "__Secure-next-auth.session-token.0=other0; "
                    "__Secure-next-auth.session-token.1=other1"
                )
            }
        }
        extracted = extract_cookie_map(payload_a)
        self.assertEqual(extracted["__Secure-next-auth.session-token.0"], "part0")
        self.assertEqual(extracted["cf_clearance"], "cf_1")

        fp_a = session_fingerprint("chatgpt", payload_a)
        fp_b = session_fingerprint("chatgpt", payload_b)
        fp_other = session_fingerprint("chatgpt", payload_other)
        self.assertIsNotNone(fp_a)
        self.assertEqual(fp_a, fp_b)
        self.assertEqual(fp_a, WebAIAccount.fingerprint_for("chatgpt", payload_a))
        self.assertNotEqual(fp_a, fp_other)

        acc_a = WebAIAccount.from_cookies("chatgpt", payload_a, id="a")
        acc_b = WebAIAccount.from_cookies("chatgpt", payload_b, id="b")
        acc_other = WebAIAccount.from_cookies("chatgpt", payload_other, id="c")
        self.assertEqual(acc_a.session_fingerprint(), fp_a)
        self.assertTrue(acc_a.same_session(acc_b))
        self.assertTrue(acc_a.same_session(payload_b))
        self.assertFalse(acc_a.same_session(acc_other))

    def test_from_cdp_and_from_store_factories(self):
        with patch(
            "webaiprovider.accounts.importer.cdp_extract_cookies",
            return_value={"__Secure-1PSID": "gem-cdp-tok"},
        ):
            cdp_acc = WebAIAccount.from_cdp("gemini", "http://127.0.0.1:9222", id="cdp-1")
            self.assertEqual(cdp_acc.provider, "gemini")
            self.assertEqual(cdp_acc.store().load()["__Secure-1PSID"], "gem-cdp-tok")

        mem = MemoryCredentialStore({"sessionKey": "sk-mem-store"})
        store_acc = WebAIAccount.from_store("claude", mem, id="store-1", name="Claude Store")
        self.assertEqual(store_acc.provider, "claude")
        self.assertEqual(store_acc.store().load()["sessionKey"], "sk-mem-store")

        with patch(
            "webaiprovider.accounts.importer.list_profiles",
            return_value=["profile-1"],
        ) as mocked_profiles:
            self.assertEqual(WebAIAccount.list_profiles("firefox"), ["profile-1"])
            mocked_profiles.assert_called_once_with("firefox")
