from __future__ import annotations

import json
import threading
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any

from webaiprovider._native_bridge import (
    _core,
    default_runtime,
    has_native_core,
    native_lz4_decompress,
    translate_core_error,
)
from webaiprovider.accounts.account import session_fingerprint
from webaiprovider.base import Capability
from webaiprovider.errors import (
    AccountPaused,
    ChatRateLimit,
    ContentError,
    FeatureUnavailable,
    FrameDecodeError,
    OperationCancelledError,
    PromptTooLong,
    RateLimited,
)
from webaiprovider.transport.frames import JSPBFrameDecoder, SSEFrameDecoder

_REPO_ROOT = Path(__file__).resolve().parents[3]
_FIXTURES_DIR = _REPO_ROOT / "fixtures" / "providers"


def _make_batchexecute(rpc_id: str, inner_json: str) -> bytes:
    body = ")]}'\n\n" + json.dumps([["wrb.fr", rpc_id, inner_json]]) + "\n"
    return body.encode("utf-8")


@unittest.skipUnless(has_native_core(), "Compiled _core extension is not present")
class NativeCoreExtensionTests(unittest.TestCase):
    def test_abi_primitives_and_hot_path_bindings(self) -> None:
        assert _core is not None
        self.assertEqual(_core.abi_version(), 0x10000)
        self.assertEqual(_core.version_string(), "3.0.0")
        self.assertEqual(_core.sentinel_fnv1a_utf8("seed-🚀"), "91c6ee9b")
        self.assertEqual(_core.parse_retry_after_ms("4.25", -1), 4250)
        self.assertIsNone(_core.parse_retry_after_ms("invalid", -1))

        payload = b"webai-provider-native-lz4-" * 16
        compressed = _core.lz4_compress(payload)
        self.assertEqual(_core.lz4_decompress(compressed, len(payload) + 128), payload)
        self.assertEqual(native_lz4_decompress(compressed), payload)
        with self.assertRaises(_core.CoreError):
            _core.lz4_decompress(compressed, 4)

        parent = _core.CancelToken()
        child = parent.child()
        self.assertFalse(parent.is_cancelled())
        self.assertFalse(child.is_cancelled())
        parent.cancel()
        self.assertTrue(parent.is_cancelled())
        self.assertTrue(child.is_cancelled())

        sse = SSEFrameDecoder()
        self.assertIsNotNone(sse._native)
        jspb = JSPBFrameDecoder()
        self.assertIsNotNone(jspb._native)

        policy = _core.cookie_policy_info("gemini")
        self.assertEqual(policy["origin"], "https://gemini.google.com")
        self.assertTrue(
            _core.cookie_policy_validate("gemini", {"__Secure-1PSID": "psid", "SID": "sid"})
        )
        self.assertFalse(_core.cookie_policy_validate("gemini", {"SID": "sid"}))

        rt = default_runtime()
        acc = _core.Account(rt, "gemini", {"__Secure-1PSID": "psid-val", "SID": "sid-val"})
        self.assertEqual(acc.provider, "gemini")
        self.assertEqual(len(acc.id), 36)
        self.assertEqual(
            acc.session_fingerprint(),
            session_fingerprint("gemini", {"__Secure-1PSID": "psid-val", "SID": "sid-val"}),
        )

    def test_error_translation_preserves_domain_taxonomy(self) -> None:
        assert _core is not None
        cases = [
            (_core.WP_ERR_FRAME_DECODE, FrameDecodeError, -1),
            (_core.WP_ERR_CHAT_RATE_LIMIT, ChatRateLimit, -1),
            (_core.WP_ERR_PROMPT_TOO_LONG, PromptTooLong, -1),
            (_core.WP_ERR_ACCOUNT_PAUSED, AccountPaused, -1),
            (_core.WP_ERR_CONTENT, ContentError, -1),
            (_core.WP_ERR_CANCELLED, OperationCancelledError, -1),
            (_core.WP_ERR_RATE_LIMITED, RateLimited, 3500),
        ]
        for status_code, expected_cls, retry_ms in cases:
            err = _core.CoreError("synthetic error")
            err.status = status_code
            err.provider = "gemini"
            err.retry_after_ms = retry_ms
            err.message_submitted = False
            err.fatal = False
            err.message = "synthetic error"
            mapped = translate_core_error(err)
            self.assertIsInstance(mapped, expected_cls)
            if isinstance(mapped, RateLimited):
                self.assertEqual(mapped.retry_after, 3.5)

        err = _core.CoreError("unsupported")
        err.status = _core.WP_ERR_FEATURE_UNAVAILABLE
        for capability in Capability:
            with self.subTest(capability=capability):
                err.capability = getattr(_core, f"WP_CAP_{capability.name}")
                mapped = translate_core_error(err)
                self.assertIsInstance(mapped, FeatureUnavailable)
                self.assertEqual(mapped.capability, capability)

    @unittest.skipUnless(_FIXTURES_DIR.is_dir(), "Provider replay fixtures live in checkout")
    def test_loopback_end_to_end_across_all_four_providers(self) -> None:
        assert _core is not None
        fixtures = {
            "chatgpt": (_FIXTURES_DIR / "chatgpt_stream.sse").read_bytes(),
            "claude": (_FIXTURES_DIR / "claude_stream.sse").read_bytes(),
            "gemini": (_FIXTURES_DIR / "gemini_stream.jspb").read_bytes(),
            "grok": (_FIXTURES_DIR / "grok_stream.ndjson").read_bytes(),
        }
        claude_org = "11111111-1111-1111-1111-111111111111"

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, format: str, *args: Any) -> None:  # noqa: A002
                return

            def _send(self, code: int, ctype: str, body: bytes) -> None:
                self.send_response(code)
                self.send_header("Content-Type", ctype)
                self.send_header("Content-Length", str(len(body)))
                self.send_header("Connection", "close")
                self.end_headers()
                if body:
                    self.wfile.write(body)

            def _read_body(self) -> bytes:
                length = int(self.headers.get("Content-Length", "0") or "0")
                return self.rfile.read(length) if length > 0 else b""

            def do_GET(self) -> None:  # noqa: N802
                if self.path == "/api/auth/session":
                    self._send(200, "application/json", b'{"accessToken":"tok-py"}')
                elif self.path == "/backend-api/models":
                    self._send(200, "application/json", b'{"models":[{"slug":"gpt-5"}]}')
                elif self.path == "/api/bootstrap":
                    payload = json.dumps(
                        {
                            "account": {
                                "memberships": [
                                    {"organization": {"uuid": claude_org, "capabilities": ["chat"]}}
                                ]
                            }
                        }
                    ).encode("utf-8")
                    self._send(200, "application/json", payload)
                elif self.path == f"/api/organizations/{claude_org}/model_selector/chat":
                    self._send(200, "application/json", b'{"models":[{"id":"claude-sonnet-4-6"}]}')
                elif self.path == "/app":
                    self._send(
                        200,
                        "text/html",
                        b'"SNlM0e":"tok-py","cfb2h":"bl-1","FdrFJe":"0"',
                    )
                elif self.path == "/rest/user-settings":
                    self._send(200, "application/json", b'{"userId":"u-1"}')
                elif self.path == "/rest/workspaces":
                    self._send(200, "application/json", b'{"workspaces":[{"workspaceId":"w-1"}]}')
                else:
                    self._send(404, "application/json", b'{"error":"not found"}')

            def do_POST(self) -> None:  # noqa: N802
                _ = self._read_body()
                if self.path == "/backend-api/f/conversation":
                    self._send(200, "text/event-stream", fixtures["chatgpt"])
                elif self.path == f"/api/organizations/{claude_org}/chat_conversations":
                    self._send(
                        200,
                        "application/json",
                        b'{"uuid":"cl-py-1","current_leaf_message_uuid":"leaf-0"}',
                    )
                elif self.path.endswith("/completion"):
                    self._send(200, "text/event-stream", fixtures["claude"])
                elif self.path.startswith("/_/BardChatUi/data/batchexecute"):
                    if "rpcids=MUAZcd" in self.path:
                        self._send(
                            200,
                            "text/plain",
                            _make_batchexecute("MUAZcd", '[null,["c1","Renamed"]]'),
                        )
                    else:
                        self._send(200, "text/plain", _make_batchexecute("MaZiqc", "[]"))
                elif "/StreamGenerate" in self.path:
                    self._send(200, "text/plain", fixtures["gemini"])
                elif self.path == "/rest/app-chat/conversations/new":
                    self._send(200, "application/x-ndjson", fixtures["grok"])
                else:
                    self._send(404, "application/json", b'{"error":"not found"}')

        server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            origin = f"http://127.0.0.1:{server.server_port}"
            rt = _core.Runtime()
            provider_cases = [
                (
                    "chatgpt",
                    {"__Secure-next-auth.session-token": "tok", "oai-did": "did-1"},
                    "gpt-5",
                    "Hello native world!",
                ),
                (
                    "claude",
                    {"sessionKey": "sk-ant-sid01-py"},
                    "claude-sonnet-4-6",
                    "Hi from Claude!",
                ),
                (
                    "gemini",
                    {"__Secure-1PSID": "psid", "SID": "sid"},
                    "gemini-2.5-flash",
                    "Hello Gemini!",
                ),
                ("grok", {"sso": "sso-v", "sso-rw": "rw-v"}, "grok-3", "Answer!"),
            ]
            for pname, cookies, expected_model, expected_text in provider_cases:
                with self.subTest(provider=pname):
                    acc = _core.Account(rt, pname, cookies)
                    cli = _core.Client(
                        rt,
                        acc,
                        origin_override=origin,
                        allow_private_ips=True,
                        verify_tls=False,
                    )
                    cli.open()
                    self.assertIn(expected_model, cli.models_list())
                    self.assertIn(pname, cli.audio_limits())
                    chunks: list[str] = []
                    completed = False

                    def on_ev(ev: dict[str, Any]) -> bool:
                        nonlocal completed
                        if ev["kind"] == _core.WP_EVENT_OUTPUT_DELTA:
                            chunks.append(ev["text"])
                        elif (
                            ev["kind"] == _core.WP_EVENT_STATUS_TERMINAL
                            and ev["operation_state"] == _core.WP_OP_COMPLETED
                        ):
                            completed = True
                        return True

                    timing = cli.chats_send_stream("Hello", on_ev)
                    self.assertGreaterEqual(timing["total_ms"], 0.0)
                    self.assertEqual("".join(chunks), expected_text)
                    self.assertTrue(completed)
                    cli.close()

            # Verify Python callback exceptions propagate untouched through the C ABI boundary
            acc = _core.Account(rt, "gemini", {"__Secure-1PSID": "psid", "SID": "sid"})
            cli = _core.Client(
                rt, acc, origin_override=origin, allow_private_ips=True, verify_tls=False
            )
            cli.open()

            def raising_cb(ev: dict[str, Any]) -> bool:
                raise RuntimeError("callback boom")

            with self.assertRaisesRegex(RuntimeError, "callback boom"):
                cli.chats_send_stream("Trigger error", raising_cb)
            cli.close()
        finally:
            server.shutdown()
            server.server_close()
