from __future__ import annotations

import unittest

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


@unittest.skipUnless(has_native_core(), "Compiled _core extension is not present")
class NativeCoreExtensionTests(unittest.TestCase):
    def test_abi_primitives_and_hot_path_bindings(self) -> None:
        assert _core is not None
        self.assertEqual(_core.abi_version(), 0x10000)
        self.assertEqual(_core.version_string(), "3.0.1")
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
