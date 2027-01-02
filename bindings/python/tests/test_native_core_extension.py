from __future__ import annotations

import asyncio
import json
import os
import stat
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any

from webaiprovider._native import _attachment_dicts, _StreamTranslatorState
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
from webaiprovider.resources.message.protocol import MessageMetadata, ProviderToolEvent


@unittest.skipUnless(has_native_core(), "Compiled _core extension is not present")
class NativeCoreExtensionTests(unittest.TestCase):
    def test_operation_notification_lifetime(self) -> None:
        import weakref

        assert _core is not None
        # Null native client selects the synthetic, manually driven operation.
        op = _core.Operation(_core.Client.__new__(_core.Client), "synthetic")
        calls = []

        def first(state: int, seq: int) -> None:
            calls.append(seq)
            op.unsubscribe_notify(second_id)
            op.unsubscribe_notify(first_id)

        first_id = op.subscribe_notify(first)
        second_id = op.subscribe_notify(lambda *_: calls.append(-1))
        op.start()
        op.cancel()
        self.assertEqual(calls, [0])
        op.unsubscribe_notify(first_id)
        ref = weakref.ref(first)
        op.subscribe_notify(first)
        del first
        self.assertIsNotNone(ref())
        op.close()
        op.close()
        self.assertIsNone(ref())

    def test_abi_primitives_and_hot_path_bindings(self) -> None:
        assert _core is not None
        self.assertEqual(_core.abi_version(), 0x30000)
        self.assertEqual(_core.version_string(), "3.3.8")
        self.assertEqual(_core.sentinel_fnv1a_utf8("seed-🚀"), "91c6ee9b")
        self.assertEqual(_core.parse_retry_after_ms("4.25", -1), 4250)
        self.assertIsNone(_core.parse_retry_after_ms("invalid", -1))

        payload = b"webaiprovider-native-lz4-" * 16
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

        sse = _core.SseDecoder()
        frames = sse.feed(b"event: message\ndata: hello\n\n", True)
        self.assertEqual(len(frames), 1)
        self.assertEqual(frames[0][0], "hello")
        self.assertEqual(frames[0][1], "message")

        jspb = _core.JspbDecoder(prefix=")]}'\n")
        jframes = jspb.feed(b")]}'\n3\n[1]\n", True)
        self.assertEqual(jframes, ["[1]"])

        sentinel_rt = _core.SentinelRuntime()
        req_tok = sentinel_rt.build_requirement_token()
        self.assertTrue(req_tok.startswith("gAAAAAC"))
        bundle = sentinel_rt.solve_challenge(
            '{"token":"tok","persona":"p","proofofwork":{"required":false},"turnstile":{"required":false}}',
            cached_token=req_tok,
        )
        self.assertIn("tok", bundle)
        sentinel_rt.clear()

        for attr in (
            "capabilities",
            "account_verify",
            "chats_prepare",
            "chats_move_to_project",
            "chats_download_resource",
            "projects_get",
            "projects_list_chats",
            "projects_options",
            "projects_create",
            "projects_update",
            "projects_delete",
            "projects_attachments_list",
            "projects_attachments_upload",
            "projects_attachments_delete",
            "audio_open_stream",
            "audio_transcribe",
            "audio_transcribe_stream",
            "research_start",
            "research_approve",
            "research_poll",
        ):
            self.assertTrue(hasattr(_core.Client, attr), f"Missing Client.{attr}")
        self.assertTrue(hasattr(_core, "AudioStream"))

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

    def test_attachment_dicts_maps_bytes_to_data(self) -> None:
        mapped = _attachment_dicts(
            [{"bytes": b"hello", "name": "note.txt", "mime_type": "text/plain"}]
        )
        self.assertEqual(len(mapped), 1)
        self.assertEqual(mapped[0]["data"], b"hello")
        self.assertNotIn("bytes", mapped[0])
        self.assertEqual(mapped[0]["name"], "note.txt")

    def test_stream_translator_sources_and_artifacts_dict_and_list(self) -> None:
        assert _core is not None
        state = _StreamTranslatorState()

        src_events = state.convert(
            {
                "kind": _core.WP_EVENT_SOURCE_DISCOVERED,
                "metadata_json": '[{"url": "https://example.com/a", "title": "A"}, "https://example.com/b"]',
            }
        )
        self.assertEqual(len(src_events), 1)
        self.assertIsInstance(src_events[0], MessageMetadata)
        assert isinstance(src_events[0], MessageMetadata)
        self.assertEqual(len(src_events[0].sources), 2)
        self.assertEqual(src_events[0].sources[0]["url"], "https://example.com/a")
        self.assertEqual(src_events[0].sources[1]["url"], "https://example.com/b")

        art_single = state.convert(
            {
                "kind": _core.WP_EVENT_ARTIFACT_DISCOVERED,
                "part_id": "image",
                "text": "img.png",
                "metadata_json": '{"kind": "image", "name": "img.png", "url": "https://assets.grok.com/img.png", "mime_type": "image/png"}',
            }
        )
        self.assertIsInstance(art_single[0], MessageMetadata)
        assert isinstance(art_single[0], MessageMetadata)
        self.assertEqual(art_single[0].files[0]["url"], "https://assets.grok.com/img.png")
        self.assertIsInstance(art_single[1], ProviderToolEvent)

        art_list = state.convert(
            {
                "kind": _core.WP_EVENT_ARTIFACT_DISCOVERED,
                "part_id": "image",
                "text": "gen.png",
                "metadata_json": '["https://assets.grok.com/1.png"]',
            }
        )
        self.assertIsInstance(art_list[0], MessageMetadata)
        assert isinstance(art_list[0], MessageMetadata)
        self.assertEqual(art_list[0].files[0]["download_url"], "https://assets.grok.com/1.png")

    def test_claude_model_selector_and_list_projects_page(self) -> None:
        from webaiprovider._native import parse_models_catalog, parse_projects_page

        payload = """
        {
          "model_selector_config": [
            {
              "id": "chat",
              "models": [
                {"id": "claude-disabled", "name": "Disabled", "disabled_reason": "plan"},
                {"id": "claude-inactive", "name": "Inactive", "inactive": true},
                {
                  "id": "claude-sonnet-4-6",
                  "name": "Claude Sonnet 4.6",
                  "thinking": {
                    "effort_options": [
                      {"id": "low", "name": "Low"},
                      {"id": "high", "name": "High", "recommended": true}
                    ],
                    "mode_options": [
                      {"id": "auto", "name": "Auto"},
                      {"id": "off", "name": "Off"}
                    ]
                  }
                }
              ]
            }
          ],
          "model_selector_state": [{"id": "chat", "model": "claude-sonnet-4-6"}]
        }
        """
        cat = parse_models_catalog("claude", payload)
        self.assertEqual([m.id for m in cat.models], ["claude-sonnet-4-6"])
        self.assertEqual(cat.default_model, "claude-sonnet-4-6")
        self.assertEqual(
            [e.id for e in cat.models[0].efforts],
            ["low:auto", "low:off", "high:auto", "high:off"],
        )

        page = parse_projects_page('[{"uuid": "cl-proj-1", "name": "One"}]')
        self.assertEqual(len(page.items), 1)
        self.assertEqual(page.items[0].id, "cl-proj-1")
        self.assertEqual(page.items[0].name, "One")

    def test_parse_chats_page_claude_and_gemini_formats(self) -> None:
        from webaiprovider._native import parse_chats_page

        claude_page = parse_chats_page('[{"uuid": "cl-c1", "name": "Claude Chat"}]')
        self.assertEqual([(c.id, c.title) for c in claude_page.items], [("cl-c1", "Claude Chat")])
        self.assertIsNone(claude_page.next_cursor)

        gemini_page = parse_chats_page('[null, "next-cur", [["c_123", "Gemini Chat"]]]')
        self.assertEqual([(c.id, c.title) for c in gemini_page.items], [("c_123", "Gemini Chat")])
        self.assertEqual(gemini_page.next_cursor, "next-cur")

        gemini_nested = parse_chats_page('[[null, [["c_456", "Nested Gem"]]]]')
        self.assertEqual([(c.id, c.title) for c in gemini_nested.items], [("c_456", "Nested Gem")])

    def test_parse_conversation_claude_attachments_and_gemini_turns(self) -> None:
        from webaiprovider._native import parse_conversation

        claude_chat = parse_conversation(
            """
            {
              "uuid": "cl-1",
              "name": "Claude Attach",
              "chat_messages": [
                {
                  "uuid": "m-1",
                  "sender": "human",
                  "text": "See attached",
                  "attachments": [{"id": "att-1", "file_name": "note.txt", "file_type": "text/plain"}]
                }
              ]
            }
            """
        )
        self.assertEqual(len(claude_chat.messages), 1)
        self.assertIsNotNone(claude_chat.messages[0].content[1].resource)
        assert claude_chat.messages[0].content[1].resource is not None
        self.assertEqual(claude_chat.messages[0].content[1].resource.mime_type, "text/plain")

        gem_chat = parse_conversation(
            '[[[["c_1", "r_1"], null, [["Prompt text"]], [[["rc_1", ["Reply text"]]]]]]]',
            "c_1",
        )
        self.assertEqual(
            [(m.id, m.role, m.content[0].text if m.content else None) for m in gem_chat.messages],
            [
                ("r_1:user", "user", "Prompt text"),
                ("r_1:model", "assistant", "Reply text"),
            ],
        )

    def test_parse_project_merges_docs_and_files_and_grok_asset_ids(self) -> None:
        from webaiprovider._native import parse_project

        claude_proj = parse_project(
            """
            {
              "uuid": "proj-1",
              "name": "Claude Project",
              "docs": [{"uuid": "doc-1", "file_name": "notes.txt"}],
              "files": [
                {"uuid": "doc-1", "file_name": "notes.txt"},
                {"uuid": "file-2", "file_name": "diagram.png"}
              ]
            }
            """
        )
        self.assertEqual([r.id for r in claude_proj.resources], ["doc-1", "file-2"])

        grok_proj = parse_project(
            """
            {
              "workspaceId": "ws-1",
              "name": "Grok Workspace",
              "files": [{"path": "/note.txt", "name": "note.txt", "assetId": "asset-99"}]
            }
            """
        )
        self.assertEqual(grok_proj.id, "ws-1")
        self.assertEqual([r.id for r in grok_proj.resources], ["asset-99"])

    def test_store_and_module_helpers(self) -> None:
        assert _core is not None
        rt = default_runtime()

        mem = _core.Store.memory(rt)
        mem.save("acct-1", '{"cookies":{"sso":"val"}}')
        self.assertEqual(mem.load("acct-1"), '{"cookies":{"sso":"val"}}')
        self.assertIn("acct-1", mem.list_keys())
        mem.delete("acct-1")
        with self.assertRaises(_core.CoreError):
            mem.load("acct-1")
        mem.close()

        with tempfile.TemporaryDirectory() as tmp:
            store_file = Path(tmp) / "store.json"
            fstore = _core.Store.file(rt, str(store_file))
            fstore.save("acct-file", '{"ok":true}')
            self.assertEqual(fstore.load("acct-file"), '{"ok":true}')
            self.assertIn("acct-file", fstore.list_keys())
            if os.name == "posix":
                self.assertTrue(store_file.is_file())
                mode = stat.S_IMODE(store_file.stat().st_mode)
                self.assertEqual(mode, 0o600)
            fstore.delete("acct-file")
            with self.assertRaises(_core.CoreError):
                fstore.load("acct-file")
            fstore.close()

        # PCM16 WAV-like / raw audio inspection
        raw_pcm = b"\x00\x00" * 1600
        info = json.loads(
            _core.audio_inspect(
                raw_pcm,
                filename="clip.pcm",
                format_hint=_core.WP_AUDIO_PCM16,
                sample_rate_hz=16000,
                channels=1,
            )
        )
        self.assertIsInstance(info, dict)

        events_json = json.dumps(
            [
                {
                    "kind": _core.WP_EVENT_SOURCE_DISCOVERED,
                    "text": "https://example.com",
                    "metadata_json": json.dumps({"url": "https://example.com", "title": "Ex"}),
                },
                {
                    "kind": _core.WP_EVENT_ARTIFACT_DISCOVERED,
                    "text": "report.pdf",
                    "metadata_json": json.dumps(
                        {"name": "report.pdf", "mime_type": "application/pdf"}
                    ),
                },
            ]
        )
        sources = json.loads(
            _core.details_extract_sources(events_json, "[Doc](https://docs.example.com)", True)
        )
        self.assertIsInstance(sources, list)
        self.assertTrue(sources)

        artifacts = json.loads(
            _core.details_extract_artifacts(events_json, "[Out](sandbox:/mnt/out.txt)", True)
        )
        self.assertIsInstance(artifacts, list)

        file_refs = json.loads(_core.details_extract_file_references(events_json))
        self.assertIsInstance(file_refs, list)

        links = json.loads(_core.markdown_scan_links("See [Docs](https://example.com/docs)"))
        self.assertEqual(links[0]["url"], "https://example.com/docs")

        catalog = json.dumps(
            [
                {"id": "gpt-5", "name": "GPT 5", "efforts": [{"id": "low"}, {"id": "high"}]},
                {"id": "gpt-4o", "name": "GPT 4o", "efforts": []},
            ]
        )
        found = json.loads(_core.models_search(catalog, "gpt-5", _core.WP_MATCH_EXACT, True))
        self.assertTrue(found)
        resolved = json.loads(_core.models_resolve_selection(catalog, "gpt-5", "high"))
        self.assertEqual(resolved["model_id"], "gpt-5")

        items = json.dumps([{"id": "1", "title": "Alpha"}, {"id": "2", "title": "Beta"}])
        queried = json.loads(
            _core.query_items_json(items, "Alph", _core.WP_MATCH_STARTS_WITH, False, 10)
        )
        self.assertEqual(len(queried), 1)
        self.assertEqual(queried[0]["id"], "1")

    def test_audio_rename_and_native_inspect(self) -> None:
        import io
        import wave

        import webaiprovider
        from webaiprovider.errors import AudioValidationError
        from webaiprovider.resources.audio import (
            AsyncAudio,
            Audio,
            AudioFormat,
        )
        from webaiprovider.resources.audio.audio import inspect_audio_bytes

        self.assertIs(webaiprovider.Audio, Audio)
        self.assertIs(webaiprovider.AsyncAudio, AsyncAudio)
        self.assertFalse(hasattr(webaiprovider, "AudioCollection"))
        self.assertFalse(hasattr(webaiprovider, "AsyncAudioCollection"))

        wav_buf = io.BytesIO()
        with wave.open(wav_buf, "wb") as writer:
            writer.setnchannels(1)
            writer.setsampwidth(2)
            writer.setframerate(16000)
            writer.writeframes(b"\x00\x00" * 1600)
        wav_info = inspect_audio_bytes(wav_buf.getvalue(), filename="clip.wav")
        self.assertEqual(wav_info.format, AudioFormat.WAV)
        self.assertEqual(wav_info.sample_rate, 16000)
        self.assertEqual(wav_info.channels, 1)
        self.assertEqual(wav_info.sample_width, 2)
        self.assertAlmostEqual(wav_info.duration_seconds or 0.0, 0.1, places=3)

        pcm_info = inspect_audio_bytes(
            b"\x00\x00" * 800,
            filename="clip.pcm",
            format=AudioFormat.PCM16,
            sample_rate=16000,
            channels=1,
        )
        self.assertEqual(pcm_info.format, AudioFormat.PCM16)
        self.assertAlmostEqual(pcm_info.duration_seconds or 0.0, 0.05, places=3)

        with self.assertRaises(AudioValidationError):
            inspect_audio_bytes(b"RIFF\x00\x00\x00\x00WAVEjunk", filename="bad.wav")

    def test_a2_zero_thread_concurrency_and_operation_and_memory_share(self) -> None:
        assert _core is not None
        from webaiprovider._async_reactor import get_asyncio_reactor, stream_operation_async
        from webaiprovider.resources.message.protocol import ProviderRequest

        captured_project_bodies: list[str] = []
        body_lock = threading.Lock()

        grok_ndjson = (
            Path(__file__).resolve().parents[3] / "fixtures" / "providers" / "grok_stream.ndjson"
        ).read_text(encoding="utf-8")

        class MockServer(ThreadingHTTPServer):
            request_queue_size = 128

            def process_request(self, request: Any, client_address: Any) -> None:
                t = threading.Thread(
                    target=self.process_request_thread,
                    args=(request, client_address),
                    name="mock-http-worker",
                    daemon=self.daemon_threads,
                )
                t.start()

        def client_thread_count() -> int:
            return sum(
                1 for t in threading.enumerate() if not t.name.startswith("mock-http-worker")
            )

        class MockHandler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, format: str, *args: Any) -> None:  # noqa: A002
                del format, args

            def _send(self, code: int, content_type: str, body: str) -> None:
                data = body.encode("utf-8")
                self.send_response(code)
                self.send_header("Content-Type", content_type)
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

            def do_GET(self) -> None:  # noqa: N802
                if self.path.startswith("/rest/app-chat/conversations"):
                    self._send(
                        200,
                        "application/json",
                        '{"conversations":[{"conversationId":"grk-1","title":"Grok Chat"}]}',
                    )
                    return
                if self.path == "/api/auth/session":
                    self._send(
                        200,
                        "application/json",
                        '{"accessToken":"tok-gpt","user":{"id":"u1"}}',
                    )
                    return
                if self.path.startswith("/backend-api/models"):
                    self._send(
                        200,
                        "application/json",
                        '{"models":[{"slug":"gpt-5","title":"GPT-5"}]}',
                    )
                    return
                self._send(200, "application/json", '{"userId":"grok-u1"}')

            def do_POST(self) -> None:  # noqa: N802
                length = int(self.headers.get("Content-Length", "0"))
                body = self.rfile.read(length).decode("utf-8") if length > 0 else ""
                if self.path == "/rest/modes":
                    self._send(
                        200,
                        "application/json",
                        '{"defaultModeId":"auto","modes":[{"id":"auto","title":"Auto","availability":{"available":{}}},{"id":"fast","title":"Fast","modelMode":"MODEL_MODE_FAST","availability":{"available":{}}}]}',
                    )
                    return
                if self.path == "/rest/models":
                    self._send(
                        200,
                        "application/json",
                        '{"models":[{"modelId":"grok-3","modelMode":"MODEL_MODE_FAST","name":"Grok 3"}]}',
                    )
                    return
                if self.path == "/rest/app-chat/conversations/new":
                    self._send(200, "application/x-ndjson", grok_ndjson)
                    return
                if self.path == "/backend-api/projects":
                    with body_lock:
                        captured_project_bodies.append(body)
                    self._send(
                        200,
                        "application/json",
                        '{"resource":{"id":"proj-priv","name":"Private Project"}}',
                    )
                    return
                self._send(200, "application/json", '{"userId":"grok-u1"}')

        server = MockServer(("127.0.0.1", 0), MockHandler)
        port = server.server_address[1]
        origin = f"http://127.0.0.1:{port}"
        srv_thread = threading.Thread(
            target=server.serve_forever, name="mock-http-worker-accept", daemon=True
        )
        srv_thread.start()
        try:
            rt = default_runtime()

            # 1) Grok A2 zero-thread concurrency + Operation lifecycle
            grok_acc = _core.Account(rt, "grok", {"sso": "tok-grok"})
            grok_cli = _core.Client(rt, grok_acc, origin_override=origin, allow_private_ips=True)

            async def run_a2() -> tuple[int, int, int, int]:
                reactor = get_asyncio_reactor()
                grok_cli.attach_reactor(reactor.raw)
                await reactor.call_status(grok_cli.open_async)

                # Record baseline after server & reactor are initialized (excluding mock HTTP workers).
                baseline = client_thread_count()
                peak = baseline

                async def list_once() -> str:
                    nonlocal peak
                    peak = max(peak, client_thread_count())
                    res = await reactor.call_value(
                        grok_cli.chats_list_page_async, cursor="", limit=10
                    )
                    peak = max(peak, client_thread_count())
                    return str(res)

                async def stream_once() -> int:
                    nonlocal peak
                    req = ProviderRequest(prompt="hi from a2")
                    count = 0
                    async for _ev in stream_operation_async(grok_cli, reactor, req):
                        count += 1
                        peak = max(peak, client_thread_count())
                    return count

                list_tasks = [list_once() for _ in range(32)]
                stream_tasks = [stream_once() for _ in range(16)]
                results = await asyncio.gather(*list_tasks, *stream_tasks)
                list_results = results[:32]
                stream_results = results[32:]
                self.assertTrue(all("grk-1" in r for r in list_results))
                self.assertTrue(all(c >= 1 for c in stream_results))

                # Direct Operation lifecycle + cancel test
                op = _core.Operation(grok_cli, "direct op")
                obs = op.register_observer()
                op.start(reactor.raw)
                while not op.is_done():
                    await asyncio.sleep(0.005)
                ev_json, next_seq, _eof = op.poll_events(from_seq=0, max_events=64)
                self.assertIsInstance(json.loads(ev_json), list)
                if next_seq > 0:
                    op.ack_events(obs, next_seq)
                snap = json.loads(op.snapshot_response())
                self.assertIsInstance(snap, dict)
                timing = op.timing()
                self.assertIsInstance(timing, dict)
                op.cancel()
                op.unregister_observer(obs)
                op.close()

                await reactor.call_status(grok_cli.close_async)
                return baseline, peak, int(reactor.is_shared), len(results)

            baseline, peak, is_shared, total_ops = asyncio.run(run_a2())
            self.assertEqual(total_ops, 48)
            if not is_shared:
                self.assertEqual(
                    peak - baseline, 0, f"Expected 0 extra OS threads, got {peak - baseline}"
                )
            grok_cli.close()

            # 2) ChatGPT projects_create / projects_create_async memory_share=False forwarding
            gpt_acc = _core.Account(
                rt,
                "chatgpt",
                {
                    "__Secure-next-auth.session-token": "sess-tok",
                    "oai-did": "did-1",
                },
            )
            gpt_sync = _core.Client(rt, gpt_acc, origin_override=origin, allow_private_ips=True)
            gpt_sync.open()
            gpt_sync.projects_create(
                "Private Project", instructions="Keep local", memory_share=False
            )
            gpt_sync.close()

            gpt_async = _core.Client(rt, gpt_acc, origin_override=origin, allow_private_ips=True)

            async def run_gpt_project_async() -> None:
                reactor = get_asyncio_reactor()
                gpt_async.attach_reactor(reactor.raw)
                await reactor.call_status(gpt_async.open_async)
                await reactor.call_value(
                    gpt_async.projects_create_async,
                    "Private Project",
                    "Keep local async",
                    memory_share=False,
                )
                await reactor.call_status(gpt_async.close_async)

            asyncio.run(run_gpt_project_async())
            gpt_async.close()

            self.assertEqual(len(captured_project_bodies), 2)
            for payload in captured_project_bodies:
                self.assertIn('"memory_scope":"project_only"', payload)
        finally:
            server.shutdown()
            server.server_close()
            srv_thread.join(timeout=2.0)
