from __future__ import annotations

import unittest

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
    def test_abi_primitives_and_hot_path_bindings(self) -> None:
        assert _core is not None
        self.assertEqual(_core.abi_version(), 0x10000)
        self.assertEqual(_core.version_string(), "3.2.0")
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
