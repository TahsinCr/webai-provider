from __future__ import annotations

import json
import unittest
from pathlib import Path

from webaiprovider.accounts.account import session_fingerprint
from webaiprovider.accounts.cookie_policy import PROVIDER_COOKIE_POLICIES
from webaiprovider.providers.chatgpt.base import _ChatGPTSSEProcessor
from webaiprovider.providers.chatgpt.sentinel import _native
from webaiprovider.providers.claude.base import _ClaudeSSEProcessor
from webaiprovider.providers.gemini.generation import _GeminiFrameProcessor
from webaiprovider.providers.grok.records import _GrokStreamProcessor
from webaiprovider.resources.message.protocol import ProviderRequest, TextDelta
from webaiprovider.transport.frames.jspb import JSPBFrameDecoder
from webaiprovider.transport.frames.sse import SSEFrameDecoder

_REPO_ROOT = Path(__file__).resolve().parents[3]
_FIXTURES_DIR = _REPO_ROOT / "fixtures"


@unittest.skipUnless(_FIXTURES_DIR.is_dir(), "Contract fixtures live in the source checkout")
class NativeFixturesParityTests(unittest.TestCase):
    def test_sse_contract_fixtures(self) -> None:
        payload = json.loads((_FIXTURES_DIR / "frames" / "sse_contract.json").read_text("utf-8"))
        for case in payload["cases"]:
            with self.subTest(case=case["name"]):
                decoder = SSEFrameDecoder()
                frames = []
                chunks = [chunk.encode("utf-8") for chunk in case["chunks"]]
                for idx, chunk in enumerate(chunks):
                    frames.extend(decoder.feed(chunk, final=idx + 1 == len(chunks)))
                actual = [
                    {
                        "event": frame.event,
                        "id": frame.id,
                        "retry": frame.retry,
                        "data": frame.data,
                    }
                    for frame in frames
                ]
                self.assertEqual(actual, case["expected"])

    def test_jspb_contract_fixtures(self) -> None:
        payload = json.loads((_FIXTURES_DIR / "frames" / "jspb_contract.json").read_text("utf-8"))
        for case in payload["cases"]:
            with self.subTest(case=case["name"]):
                decoder = JSPBFrameDecoder(prefix=case["prefix"])
                decoded = []
                chunks = [chunk.encode("utf-8") for chunk in case["chunks"]]
                for idx, chunk in enumerate(chunks):
                    decoded.extend(decoder.feed(chunk, final=idx + 1 == len(chunks)))
                expected = [json.loads(raw) for raw in case["expected"]]
                self.assertEqual(decoded, expected)

    def test_cookie_policy_and_fingerprint_fixtures(self) -> None:
        payload = json.loads(
            (_FIXTURES_DIR / "auth" / "cookie_policy_contract.json").read_text("utf-8")
        )
        for entry in payload["policies"]:
            provider = entry["provider"]
            with self.subTest(provider=provider):
                policy = PROVIDER_COOKIE_POLICIES[provider]
                self.assertEqual(policy.origin, entry["origin"])
                self.assertEqual(policy.host, entry["host"])
                self.assertEqual(policy.browser_domain, entry["browser_domain"])
                self.assertEqual(policy.required, entry["required_cookie"])
                self.assertEqual(policy.allow_chunks, entry["allow_chunks"])
                self.assertTrue(policy.accepted(entry["valid_cookies"]))
                self.assertFalse(policy.accepted(entry["invalid_cookies"]))
                self.assertEqual(
                    session_fingerprint(provider, entry["valid_cookies"]),
                    entry["expected_fingerprint_sha256"],
                )

    def test_sentinel_fnv1a_vectors(self) -> None:
        if _native is None:
            self.skipTest("Sentinel native C extension is not compiled")
        payload = json.loads((_FIXTURES_DIR / "sentinel" / "pow_vectors.json").read_text("utf-8"))
        for vec in payload["fnv1a_vectors"]:
            with self.subTest(input=vec["input"]):
                self.assertEqual(_native.fnv1a_avalanche(vec["input"]), vec["expected_hex"])

    def test_provider_stream_fixtures_parity(self) -> None:
        providers_dir = _FIXTURES_DIR / "providers"

        # 1. ChatGPT golden SSE replay
        gpt_raw = (providers_dir / "chatgpt_stream.sse").read_bytes()
        gpt_sse = SSEFrameDecoder()
        gpt_proc = _ChatGPTSSEProcessor(None, None)
        gpt_thinking: list[str] = []
        gpt_output: list[str] = []
        gpt_tools: list[str] = []
        gpt_done = False
        for frame in gpt_sse.feed(gpt_raw, final=True):
            done, events = gpt_proc.feed_frame(frame.data)
            if done:
                gpt_done = True
            for ev in events:
                if ev.get("type") == "tool":
                    gpt_tools.append(ev.get("delta", ""))
                elif ev.get("type") in ("delta", "replace"):
                    target = gpt_thinking if ev.get("channel") == "analysis" else gpt_output
                    target.append(ev.get("text", ""))
        cid, _ = gpt_proc.finish()
        self.assertTrue(gpt_done)
        self.assertEqual(cid, "conv-gpt-1")
        self.assertEqual("".join(gpt_thinking), "Let me inspect the query.")
        self.assertEqual("".join(gpt_output), "Hello native world!")
        self.assertTrue(gpt_tools)

        # 2. Claude golden SSE replay
        claude_raw = (providers_dir / "claude_stream.sse").read_bytes()
        claude_sse = SSEFrameDecoder()
        claude_proc = _ClaudeSSEProcessor(timing=None, response_opened=None, action=None)
        claude_thinking: list[str] = []
        claude_output: list[str] = []
        for frame in claude_sse.feed(claude_raw, final=True):
            for ev in claude_proc.feed_raw(frame.data):
                if ev.get("type") == "delta":
                    target = claude_thinking if ev.get("channel") == "analysis" else claude_output
                    target.append(ev.get("text", ""))
        self.assertTrue(claude_proc.completed)
        self.assertEqual("".join(claude_thinking), "Checking details.")
        self.assertEqual("".join(claude_output), "Hi from Claude!")
        self.assertTrue(claude_proc.raw_file_roots)
        self.assertTrue(claude_proc.raw_source_roots)

        # 3. Gemini golden JSPB replay
        gem_raw = (providers_dir / "gemini_stream.jspb").read_bytes().replace(b"\r\n", b"\n")
        gem_dec = JSPBFrameDecoder(prefix=")]}'\n\n", length_includes_separator=True)
        gem_proc = _GeminiFrameProcessor(ProviderRequest(prompt="Hi"), [], None)
        for packet in gem_dec.feed(gem_raw, final=True):
            sub_frames = (
                packet
                if isinstance(packet, list) and packet and isinstance(packet[0], list)
                else [packet]
            )
            for frame in sub_frames:
                list(gem_proc.feed_frame(frame))
        self.assertTrue(gem_proc.completed)
        self.assertEqual(gem_proc.last_thoughts, "Thinking step 2.")
        self.assertEqual(gem_proc.last_text, "Hello Gemini!")

        # 4. Grok golden NDJSON replay
        grok_lines = (providers_dir / "grok_stream.ndjson").read_text("utf-8").splitlines()
        remembered: list[tuple[str, str]] = []
        grok_proc = _GrokStreamProcessor(
            ProviderRequest(prompt="Hi"),
            model="grok-3",
            raise_stream_error=lambda err: self.fail(f"unexpected error: {err}"),
            remember=lambda cid, rid: remembered.append((cid, rid)),
        )
        grok_events = []
        for line in grok_lines:
            grok_events.extend(grok_proc.feed(json.loads(line)))
        grok_events.extend(grok_proc.finish())
        grok_thinking = "".join(
            ev.text for ev in grok_events if isinstance(ev, TextDelta) and ev.channel == "analysis"
        )
        grok_output = "".join(
            ev.text for ev in grok_events if isinstance(ev, TextDelta) and ev.channel != "analysis"
        )
        self.assertTrue(grok_proc.complete)
        self.assertEqual(grok_thinking, "Step 1.")
        self.assertEqual(grok_output, "Answer!")
        self.assertTrue(grok_proc.sources)
        self.assertTrue(grok_proc.file_records)
        self.assertEqual(remembered, [("conv-grok-1", "resp-grok-1")])
