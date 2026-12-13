"""Comprehensive offline tests for provider.audio speech-to-text across all 4 providers."""

from __future__ import annotations

import array
import asyncio
import base64
import contextlib
import io
import json
import math
import tempfile
import unittest
import wave
from pathlib import Path
from typing import Any
from urllib.parse import parse_qs

from curl_cffi.const import CurlWsFlag
from curl_cffi.requests.websockets import WebSocketClosed, WebSocketTimeout

from webaiprovider import (
    AsyncChatGPTWebAIProvider,
    AsyncClaudeWebAIProvider,
    AsyncGeminiWebAIProvider,
    AsyncGrokWebAIProvider,
    AudioCollection,
    AudioFormat,
    AudioLimits,
    AudioValidationError,
    Capability,
    ChatGPTWebAIProvider,
    ClaudeWebAIProvider,
    FeatureUnavailable,
    GeminiWebAIProvider,
    GrokWebAIProvider,
    RateLimited,
    TranscriptionError,
    TranscriptionResult,
    WebAIAccount,
    WebAIProviderError,
)
from webaiprovider.providers.gemini.client import GeminiClient
from webaiprovider.providers.gemini.speech import (
    _pb_bytes,
    _pb_parse,
    _pb_str,
    _pb_uint,
    build_sapisidhash,
    decode_s3_response,
    encode_s3_audio_chunk,
    encode_s3_end_of_data,
    encode_s3_init_request,
    normalize_gemini_language,
)
from webaiprovider.transport.audio import (
    downmix_pcm16_to_mono,
    encode_wav_pcm16,
    extract_wav_pcm16,
    resample_pcm16,
)


def _tone_pcm16(
    duration_seconds: float = 0.25,
    *,
    sample_rate: int = 16000,
    channels: int = 1,
    freq: float = 440.0,
) -> bytes:
    nframes = max(1, int(sample_rate * duration_seconds))
    samples = array.array("h")
    for i in range(nframes):
        val = int(12000 * math.sin(2.0 * math.pi * freq * (i / sample_rate)))
        for _ in range(channels):
            samples.append(val)
    return samples.tobytes()


def _tone_wav(
    duration_seconds: float = 0.25,
    *,
    sample_rate: int = 16000,
    channels: int = 1,
) -> bytes:
    pcm = _tone_pcm16(duration_seconds, sample_rate=sample_rate, channels=channels)
    return encode_wav_pcm16(pcm, sample_rate=sample_rate, channels=channels)


class _ScriptedAsyncWS:
    """In-memory mock async WebSocket supporting text, binary, and close codes."""

    def __init__(self, script: list[Any], *, on_send: Any = None) -> None:
        self._incoming = list(script)
        self._on_send = on_send
        self.sent: list[tuple[str, Any]] = []
        self.closed = False
        self.close_code: int | None = None

    async def send_text(self, text: str) -> None:
        self.sent.append(("text", text))
        if self._on_send is not None:
            self._on_send(self, "text", text)

    async def send_bytes(self, data: bytes) -> None:
        self.sent.append(("bytes", bytes(data)))
        if self._on_send is not None:
            self._on_send(self, "bytes", data)

    async def recv(self, *, timeout: float | None = None) -> tuple[bytes, int]:
        del timeout
        if not self._incoming:
            raise WebSocketClosed("EOF", 1000)
        item = self._incoming.pop(0)
        if isinstance(item, tuple) and item[0] == "CLOSE":
            self.close_code = int(item[1])
            raise WebSocketClosed("Closed by peer", self.close_code)
        if isinstance(item, dict):
            return json.dumps(item).encode("utf-8"), CurlWsFlag.TEXT
        if isinstance(item, str):
            return item.encode("utf-8"), CurlWsFlag.TEXT
        return bytes(item), CurlWsFlag.BINARY

    async def close(self, code: int = 1000, reason: bytes = b"") -> None:
        del reason
        self.closed = True
        self.close_code = code


class _ScriptedSyncWS:
    """In-memory mock blocking WebSocket supporting non-blocking timeout polls."""

    def __init__(self, script: list[Any], *, on_send: Any = None) -> None:
        self._incoming = list(script)
        self._on_send = on_send
        self.sent: list[tuple[str, Any]] = []
        self.closed = False
        self.close_code: int | None = None

    def send_text(self, text: str) -> None:
        self.sent.append(("text", text))
        if self._on_send is not None:
            self._on_send(self, "text", text)

    def send_bytes(self, data: bytes) -> None:
        self.sent.append(("bytes", bytes(data)))
        if self._on_send is not None:
            self._on_send(self, "bytes", data)

    def recv(self, *, timeout: float | None = None) -> tuple[bytes, int]:
        if not self._incoming:
            raise WebSocketClosed("EOF", 1000)
        head = self._incoming[0]
        if isinstance(head, str) and head == "WAIT":
            self._incoming.pop(0)
            if timeout == 0 or (timeout is not None and timeout < 0.02):
                raise WebSocketTimeout("no frame ready")
            return self.recv(timeout=timeout)
        item = self._incoming.pop(0)
        if isinstance(item, tuple) and item[0] == "CLOSE":
            self.close_code = int(item[1])
            raise WebSocketClosed("Closed by peer", self.close_code)
        if isinstance(item, dict):
            return json.dumps(item).encode("utf-8"), CurlWsFlag.TEXT
        if isinstance(item, str):
            return item.encode("utf-8"), CurlWsFlag.TEXT
        return bytes(item), CurlWsFlag.BINARY

    def close(self, code: int = 1000, reason: bytes = b"") -> None:
        del reason
        self.closed = True
        self.close_code = code


def _wc_frame(inner: Any) -> bytes:
    encoded = json.dumps(inner)
    return f"{len(encoded)}\n{encoded}".encode("utf-8")


def _encode_s3_recognition_response(
    *,
    final_text: str | None = None,
    partial_text: str | None = None,
    partial_tokens: list[str] | None = None,
    speech_started: bool = False,
    status: int = 0,
    error_code: int | None = None,
    error_message: str | None = None,
) -> bytes:
    parts = bytearray()
    if status:
        parts.extend(_pb_uint(1, status))
    if error_code is not None or error_message:
        err = bytearray()
        if error_code is not None:
            err.extend(_pb_uint(1, error_code))
        if error_message:
            err.extend(_pb_str(2, error_message))
        parts.extend(_pb_bytes(6, bytes(err)))
    rec_ext = bytearray()
    if final_text is not None or partial_text is not None or partial_tokens is not None:
        bgn = bytearray(_pb_uint(2, 0))
        if final_text is not None:
            hyp = _pb_bytes(3, _pb_str(1, final_text))
            bgn.extend(_pb_bytes(3, hyp))
        elif partial_text is not None:
            zfn = _pb_bytes(14, _pb_str(1, partial_text))
            bgn.extend(_pb_bytes(4, zfn))
        elif partial_tokens is not None:
            for tok in partial_tokens:
                zfn = _pb_bytes(1, _pb_str(1, tok))
                bgn.extend(_pb_bytes(4, zfn))
        rec_ext.extend(_pb_bytes(1, bytes(bgn)))
    elif speech_started:
        rec_ext.extend(_pb_bytes(2, _pb_uint(1, 0)))
    if rec_ext:
        parts.extend(_pb_bytes(1253625, bytes(rec_ext)))
    return bytes(parts)


class _MockHTTPResponse:
    def __init__(
        self,
        *,
        status_code: int = 200,
        headers: dict[str, str] | None = None,
        content: bytes = b"",
        chunks: list[bytes] | None = None,
    ) -> None:
        self.status_code = status_code
        self.headers = headers or {}
        self.content = content
        self._chunks = chunks if chunks is not None else ([content] if content else [])

    async def aread(self) -> bytes:
        return self.content

    def iter_content(self):
        yield from self._chunks

    async def aiter_content(self):
        for chunk in self._chunks:
            yield chunk


class _MockWebChannelClient:
    """Shared mock HTTP client simulating Google WebChannel v8 handshake, downlink, and uplink."""

    def __init__(
        self,
        log: dict[str, Any],
        downlink_chunks: list[bytes],
        *,
        handshake_status: int = 200,
        uplink_status: int = 200,
        hold_final_until_audio: bool = False,
    ) -> None:
        self.log = log
        self.downlink_chunks = downlink_chunks
        self.handshake_status = handshake_status
        self.uplink_status = uplink_status
        self.hold_final_until_audio = hold_final_until_audio
        self._audio_seen = asyncio.Event() if hold_final_until_audio else None

    def _handle_post(self, url: str, *, headers: dict[str, str], data: str) -> _MockHTTPResponse:
        if data == "count=0":
            self.log["handshake"] = {"url": url, "headers": headers}
            body = _wc_frame([[0, ["c", "SID-TEST-1", "", 8]]])
            return _MockHTTPResponse(
                status_code=self.handshake_status,
                headers={"x-http-session-id": "GSID-TEST-1"},
                content=body,
            )
        uplinks = self.log.setdefault("uplinks", [])
        uplinks.append({"url": url, "headers": headers, "data": data})
        if self._audio_seen is not None and len(uplinks) >= 3:
            self._audio_seen.set()
        return _MockHTTPResponse(status_code=self.uplink_status, content=b"1")

    def post(
        self, url: str, *, headers: dict[str, str], data: str, timeout: float = 10.0
    ) -> _MockHTTPResponse:
        del timeout
        return self._handle_post(url, headers=headers, data=data)

    @contextlib.contextmanager
    def stream(self, method: str, url: str, *, headers: dict[str, str], timeout: float = 60.0):
        del timeout
        if method == "GET":
            self.log["downlink"] = {"url": url, "headers": headers}
            yield _MockHTTPResponse(status_code=200, chunks=self.downlink_chunks)

    def close(self) -> None:
        self.log["closed"] = True


class _MockAsyncWebChannelClient(_MockWebChannelClient):
    async def post(
        self, url: str, *, headers: dict[str, str], data: str, timeout: float = 10.0
    ) -> _MockHTTPResponse:
        del timeout
        return self._handle_post(url, headers=headers, data=data)

    @contextlib.asynccontextmanager
    async def stream(
        self, method: str, url: str, *, headers: dict[str, str], timeout: float = 60.0
    ):
        del timeout
        if method == "GET":
            self.log["downlink"] = {"url": url, "headers": headers}
            if self._audio_seen is None:
                yield _MockHTTPResponse(status_code=200, chunks=self.downlink_chunks)
            else:
                parent = self

                class _GatedResp:
                    status_code = 200

                    async def aiter_content(self):
                        for idx, ch in enumerate(parent.downlink_chunks):
                            if idx == len(parent.downlink_chunks) - 1:
                                await parent._audio_seen.wait()
                            yield ch

                yield _GatedResp()

    async def close(self) -> None:
        self.log["closed"] = True


def _make_chatgpt_account(tmpdir: Path, *, with_token: bool = True) -> WebAIAccount:
    session_file = tmpdir / "chatgpt-session.json"
    auth_val = "Bearer header.payload.sig" if with_token else ""
    headers = {"cookie": "__Secure-next-auth.session-token=tok"}
    if auth_val:
        headers["authorization"] = auth_val
    session_file.write_text(
        json.dumps(
            {
                "version": 1,
                "url": "https://chatgpt.com/backend-api/conversations",
                "headers": headers,
            }
        )
    )
    return WebAIAccount.from_cookies("chatgpt", session_file, id="gpt-audio")


class SharedAudioTests(unittest.TestCase):
    def test_audio_inspection_resampling_downmix_and_validation(self) -> None:
        stereo_wav = _tone_wav(0.2, sample_rate=48000, channels=2)
        with tempfile.TemporaryDirectory() as tmp:
            wav_path = Path(tmp) / "clip.wav"
            wav_path.write_bytes(stereo_wav)

            acc = WebAIAccount.from_cookies("grok", {"sso": "ok"}, id="g1")
            p = GrokWebAIProvider(acc)
            info = p.audio.inspect(wav_path)
            self.assertEqual(info.format, AudioFormat.WAV)
            self.assertEqual(info.sample_rate, 48000)
            self.assertEqual(info.channels, 2)
            self.assertAlmostEqual(info.duration_seconds or 0.0, 0.2, places=3)

            stream_info = p.audio.validate(io.BytesIO(stereo_wav))
            self.assertEqual(stream_info.format, AudioFormat.WAV)

        pcm, rate, ch = extract_wav_pcm16(stereo_wav)
        self.assertEqual((rate, ch), (48000, 2))
        mono = downmix_pcm16_to_mono(pcm, 2)
        self.assertEqual(len(mono), len(pcm) // 2)
        resampled = resample_pcm16(mono, 48000, 16000)
        self.assertEqual(len(resampled), len(mono) // 3)

        # Magic-byte detection for containers
        acc_gem = WebAIAccount.from_cookies("gemini", {"__Secure-1PSID": "s"}, id="gem1")
        gp = GeminiWebAIProvider(acc_gem)
        self.assertEqual(gp.audio.inspect(b"\x1a\x45\xdf\xa3abcd").format, AudioFormat.WEBM_OPUS)
        self.assertEqual(gp.audio.inspect(b"OggS\x00\x02vorbis").format, AudioFormat.OGG_VORBIS)
        self.assertEqual(gp.audio.inspect(b"\x00\x00\x00\x18ftypmp42").format, AudioFormat.MP4_AAC)

        with self.assertRaises(AudioValidationError):
            p.audio.validate(b"")
        with self.assertRaises(AudioValidationError):
            p.audio.validate(b"RIFF\x00\x00\x00\x00WAVEbad")
        with self.assertRaises(AudioValidationError):
            p.audio.validate(b"\x01\x02\x03", format="pcm16", sample_rate=16000)
        with self.assertRaises(AudioValidationError):
            p.audio.validate(b"\x1a\x45\xdf\xa3abcd")  # Grok does not support WEBM_OPUS

        # Reject NaN / Inf / negative numeric parameters uniformly
        p._opened = True
        gp._opened = True
        for bad_val in (-1.0, 0.0, float("nan"), float("inf")):
            with self.assertRaises(AudioValidationError):
                p.audio.session(timeout=bad_val)
            with self.assertRaises(AudioValidationError):
                gp.audio.session(silence_timeout_seconds=bad_val)
        for bad_vad in (-0.1, 1.1, float("nan"), float("inf")):
            with self.assertRaises(AudioValidationError):
                p.audio.session(vad_threshold=bad_vad)

        # Valid 24-bit mono WAV decodes cleanly to 16-bit PCM
        buf24 = io.BytesIO()
        with wave.open(buf24, "wb") as w24:
            w24.setnchannels(1)
            w24.setsampwidth(3)
            w24.setframerate(16000)
            w24.writeframes(b"\x00\x01\x02\x00\xff\x7f")
        pcm24, r24, c24 = extract_wav_pcm16(buf24.getvalue())
        self.assertEqual((r24, c24, len(pcm24)), (16000, 1, 4))

    def test_provider_limits_capabilities_and_unopened_guard(self) -> None:
        accounts = [
            ChatGPTWebAIProvider(WebAIAccount.from_cookies("chatgpt", {"a": "1"})),
            ClaudeWebAIProvider(WebAIAccount.from_cookies("claude", {"sessionKey": "k"})),
            GeminiWebAIProvider(WebAIAccount.from_cookies("gemini", {"__Secure-1PSID": "s"})),
            GrokWebAIProvider(WebAIAccount.from_cookies("grok", {"sso": "s"})),
        ]
        for prov in accounts:
            self.assertIn(Capability.TRANSCRIBE, prov.capabilities)
            self.assertIsInstance(prov.audio, AudioCollection)
            self.assertIsInstance(prov.audio.limits, AudioLimits)
            with self.assertRaises(WebAIProviderError):
                prov.audio.transcribe(_tone_wav())

        # Base unimplemented collection raises FeatureUnavailable
        base_col = AudioCollection(accounts[0])
        accounts[0]._opened = True
        with self.assertRaises(FeatureUnavailable):
            base_col.transcribe(_tone_wav())


class GrokAudioTests(unittest.IsolatedAsyncioTestCase):
    async def test_async_grok_transcribe_stream_and_session(self) -> None:
        acc = WebAIAccount.from_cookies("grok", {"sso": "grok-cookie"}, id="grok-1")
        captured: list[dict[str, Any]] = []

        def ws_factory(
            url: str, *, headers: dict[str, str], cookies: dict[str, str], timeout: float
        ):
            del timeout
            captured.append({"url": url, "headers": headers, "cookies": cookies})
            ws = _ScriptedAsyncWS(
                [
                    {"type": "transcript.created"},
                    {
                        "type": "transcript.partial",
                        "text": "mer",
                        "is_final": False,
                        "speech_final": False,
                    },
                    {
                        "type": "transcript.partial",
                        "text": "haba",
                        "is_final": True,
                        "speech_final": False,
                    },
                    {
                        "type": "transcript.partial",
                        "text": "merhaba",
                        "is_final": True,
                        "speech_final": True,
                    },
                    {"type": "transcript.done", "text": "merhaba dünya"},
                ]
            )
            captured[-1]["ws"] = ws
            return ws

        p = AsyncGrokWebAIProvider(acc)
        p._opened = True
        p.audio._ws_factory = ws_factory
        res = await p.audio.transcribe(_tone_wav(0.1), language="tr", model="grok-stt-2-fast")
        self.assertIsInstance(res, TranscriptionResult)
        self.assertEqual(res.text, "merhaba dünya")
        self.assertEqual(res.provider, "grok")
        self.assertIn("model=grok-stt-2-fast", captured[0]["url"])
        self.assertNotIn("language=", captured[0]["url"])
        self.assertIn(("text", '{"type":"audio.done"}'), captured[0]["ws"].sent)

        # Live streaming & cancel cleanup
        async def chunk_gen():
            yield _tone_pcm16(0.05)
            yield _tone_pcm16(0.05)

        events = [ev async for ev in p.audio.transcribe_stream(chunk_gen(), sample_rate=16000)]
        self.assertEqual(
            [e.type for e in events], ["session_started", "partial", "partial", "final", "done"]
        )
        self.assertEqual(events[-1].text, "merhaba dünya")

        # Session explicit cancel() & context exit closes WS cleanly without sending audio.done
        cancel_sockets: list[_ScriptedAsyncWS] = []

        def cancel_ws_factory(
            url: str, *, headers: dict[str, str], cookies: dict[str, str], timeout: float
        ):
            del url, headers, cookies, timeout
            ws = _ScriptedAsyncWS([{"type": "transcript.created"}, "WAIT_FOREVER"])
            cancel_sockets.append(ws)
            return ws

        p.audio._ws_factory = cancel_ws_factory
        async with p.audio.session(sample_rate=16000) as sess:
            await sess.send(_tone_pcm16(0.05))
            await sess.cancel()
        self.assertTrue(cancel_sockets[0].closed)
        self.assertFalse(any(k == "text" and "audio.done" in v for k, v in cancel_sockets[0].sent))

    def test_sync_grok_session_and_error_mapping(self) -> None:
        acc = WebAIAccount.from_cookies("grok", {"sso": "grok-cookie"}, id="grok-sync")
        p = GrokWebAIProvider(acc)
        p._opened = True

        def ws_ok(url: str, *, headers: dict[str, str], cookies: dict[str, str], timeout: float):
            del url, headers, cookies, timeout
            return _ScriptedSyncWS(
                [
                    {"type": "transcript.created"},
                    "WAIT",
                    {
                        "type": "transcript.partial",
                        "text": "selam",
                        "is_final": True,
                        "speech_final": True,
                    },
                    {"type": "transcript.done", "text": "selam"},
                ]
            )

        p.audio._ws_factory = ws_ok
        with p.audio.session(sample_rate=16000) as sess:
            sess.send(_tone_pcm16(0.05))
            res = sess.finish()
        self.assertEqual(res.text, "selam")

        def ws_rate_limit(
            url: str, *, headers: dict[str, str], cookies: dict[str, str], timeout: float
        ):
            del url, headers, cookies, timeout
            return _ScriptedSyncWS(
                [
                    {"type": "transcript.created"},
                    {
                        "type": "error",
                        "code": "rate_limit_exceeded",
                        "message": "too many requests",
                    },
                ]
            )

        p.audio._ws_factory = ws_rate_limit
        with self.assertRaises(RateLimited):
            p.audio.transcribe(_tone_wav(0.1))

        # Sync exception inside session context triggers cancel() and closes socket
        cancel_sockets: list[_ScriptedSyncWS] = []

        def ws_cancel_sync(
            url: str, *, headers: dict[str, str], cookies: dict[str, str], timeout: float
        ):
            del url, headers, cookies, timeout
            ws = _ScriptedSyncWS([{"type": "transcript.created"}, "WAIT"])
            cancel_sockets.append(ws)
            return ws

        p.audio._ws_factory = ws_cancel_sync
        with self.assertRaises(RuntimeError), p.audio.session(sample_rate=16000) as sess:
            sess.send(_tone_pcm16(0.05))
            raise RuntimeError("abort")
        self.assertTrue(cancel_sockets[0].closed)
        self.assertFalse(any(k == "text" and "audio.done" in v for k, v in cancel_sockets[0].sent))

        # Stalled Grok handshake translates internal WSReceiveTimeout into TranscriptionError
        def ws_handshake_timeout(
            url: str, *, headers: dict[str, str], cookies: dict[str, str], timeout: float
        ):
            del url, headers, cookies, timeout
            return _ScriptedSyncWS(["WAIT"])

        p.audio._ws_factory = ws_handshake_timeout
        with self.assertRaises(TranscriptionError) as ctx:
            p.audio.transcribe(_tone_wav(0.1), timeout=0.005)
        self.assertEqual(ctx.exception.code, "timeout")


class ClaudeAudioTests(unittest.IsolatedAsyncioTestCase):
    async def test_async_claude_4421_redial_and_transcript_merger(self) -> None:
        acc = WebAIAccount.from_cookies("claude", {"sessionKey": "sk-ant-test"}, id="cl-1")
        urls: list[str] = []
        sockets: list[_ScriptedAsyncWS] = []

        def ws_factory(
            url: str, *, headers: dict[str, str], cookies: dict[str, str], timeout: float
        ):
            del headers, cookies, timeout
            urls.append(url)
            if len(urls) == 1:
                # Close immediately with 4421 backend_refused after dial
                ws = _ScriptedAsyncWS([("CLOSE", 4421)])
            else:
                ws = _ScriptedAsyncWS(
                    [
                        {"type": "KeepAliveAck"},
                        {"type": "TranscriptInterim", "text": "merhaba"},
                        {"type": "TranscriptText", "text": "Merhaba."},
                        {"type": "TranscriptEndpoint"},
                        {"type": "TranscriptStreamEnd"},
                    ]
                )
            sockets.append(ws)
            return ws

        p = AsyncClaudeWebAIProvider(acc)
        p._opened = True
        p.client.organization = "org-uuid-123"
        p.audio._ws_factory = ws_factory
        res = await p.audio.transcribe(
            _tone_wav(0.1),
            language="tr",
            conversation_id="conv-xyz",
        )
        self.assertEqual(res.text, "Merhaba.")
        self.assertEqual(len(urls), 2)
        self.assertIn("speech_backend=claudeai-speech", urls[0])
        self.assertNotIn("speech_backend=", urls[1])
        self.assertIn("organization_uuid=org-uuid-123", urls[1])
        self.assertIn("conversation_uuid=conv-xyz", urls[1])
        # Buffered PCM16 bytes were replayed on retry socket
        self.assertTrue(any(kind == "bytes" for kind, _ in sockets[1].sent))
        # Redial must not emit duplicate session_started events
        self.assertEqual([ev.type for ev in res.events].count("session_started"), 1)

    def test_sync_claude_opus_and_error(self) -> None:
        acc = WebAIAccount.from_cookies("claude", {"sessionKey": "sk-ant-test"}, id="cl-sync")
        seen_urls: list[str] = []

        def ws_opus(url: str, *, headers: dict[str, str], cookies: dict[str, str], timeout: float):
            del headers, cookies, timeout
            seen_urls.append(url)
            return _ScriptedSyncWS(
                [
                    "WAIT",
                    {"type": "TranscriptInterim", "text": "pending text"},
                    {"type": "TranscriptEndpoint"},
                    {"type": "TranscriptStreamEnd"},
                ]
            )

        p = ClaudeWebAIProvider(acc)
        p._opened = True
        p.audio._ws_factory = ws_opus
        opus_stub = b"OggS\x00\x02OpusHead" + b"\x00" * 40
        res = p.audio.transcribe(opus_stub, format="opus", sample_rate=48000)
        self.assertEqual(res.text, "pending text")
        self.assertIn("encoding=opus", seen_urls[0])
        self.assertIn("sample_rate=48000", seen_urls[0])

        def ws_err(url: str, *, headers: dict[str, str], cookies: dict[str, str], timeout: float):
            del url, headers, cookies, timeout
            return _ScriptedSyncWS(
                [{"type": "TranscriptError", "error_code": "bad_audio", "message": "corrupt"}]
            )

        p.audio._ws_factory = ws_err
        with self.assertRaises(TranscriptionError):
            p.audio.transcribe(_tone_wav(0.1))

    def test_sync_claude_cumulative_data_snapshots(self) -> None:
        acc = WebAIAccount.from_cookies("claude", {"sessionKey": "sk-ant-test"}, id="cl-data")

        def ws_data(url: str, *, headers: dict[str, str], cookies: dict[str, str], timeout: float):
            del url, headers, cookies, timeout
            return _ScriptedSyncWS(
                [
                    "WAIT",
                    {"type": "TranscriptText", "data": "Hello"},
                    {"type": "TranscriptText", "data": "Hello World,"},
                    {"type": "TranscriptText", "data": "Hello World, audio test."},
                    {"type": "TranscriptEndpoint"},
                    {"type": "TranscriptStreamEnd", "outcome": "ok", "complete": True},
                ]
            )

        p = ClaudeWebAIProvider(acc)
        p._opened = True
        p.audio._ws_factory = ws_data
        res = p.audio.transcribe(_tone_wav(0.1), language="en")
        self.assertEqual(res.text, "Hello World, audio test.")


class ChatGPTAudioTests(unittest.IsolatedAsyncioTestCase):
    async def test_async_chatgpt_subprotocol_revision_merger_and_stop(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            acc = _make_chatgpt_account(Path(tmp))
            seen: dict[str, Any] = {}

            def ws_factory(
                url: str, *, headers: dict[str, str], cookies: dict[str, str], timeout: float
            ):
                del cookies, timeout
                seen["url"] = url
                seen["headers"] = headers
                ws = _ScriptedAsyncWS(
                    [
                        {"type": "session.started"},
                        {"type": "speech.started", "utterance_id": "u1"},
                        {"type": "transcript.delta", "delta": "ignored"},
                        {
                            "type": "transcript.segment",
                            "utterance_id": "u1",
                            "revision": 2,
                            "text": "hello wor",
                        },
                        {
                            "type": "transcript.segment",
                            "utterance_id": "u1",
                            "revision": 1,
                            "text": "stale",
                        },
                        {
                            "type": "transcript.final",
                            "utterance_id": "u1",
                            "revision": 3,
                            "text": "Hello world.",
                        },
                        {
                            "type": "transcript.segment",
                            "utterance_id": "u2",
                            "revision": 1,
                            "text": "Second part",
                        },
                        {
                            "type": "session.stop_requested",
                            "reason": "idle",
                            "grace_period_ms": 1000,
                        },
                    ]
                )
                seen["ws"] = ws
                return ws

            p = AsyncChatGPTWebAIProvider(acc)
            p._opened = True
            p.audio._ws_factory = ws_factory
            res = await p.audio.transcribe(
                _tone_wav(0.1),
                language="en",
                conversation_id="conv-1",
                parent_message_id="msg-1",
                use_v2_stream=True,
            )
            self.assertEqual(res.text, "Hello world. Second part")
            self.assertIn("/backend-api/dictation/v2/stream", seen["url"])
            self.assertEqual(
                seen["headers"]["Sec-WebSocket-Protocol"],
                "chatgpt-dictation, openai-bearer.header.payload.sig",
            )
            text_msgs = [json.loads(payload) for kind, payload in seen["ws"].sent if kind == "text"]
            self.assertEqual(text_msgs[0]["type"], "session.start")
            self.assertEqual(text_msgs[0]["conversation_id"], "conv-1")
            self.assertEqual(text_msgs[0]["config"]["sample_rate_hz"], 16000)
            self.assertEqual(text_msgs[1]["type"], "audio.append")
            pcm_decoded = base64.b64decode(text_msgs[1]["audio"])
            self.assertEqual(len(pcm_decoded), len(_tone_pcm16(0.1)))
            self.assertEqual(text_msgs[-1]["type"], "session.close")
            self.assertTrue(any(ev.type == "warning" for ev in res.events))

    def test_sync_chatgpt_error_and_types(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            acc = _make_chatgpt_account(Path(tmp))
            p = ChatGPTWebAIProvider(acc)
            p._opened = True

            def ws_err(
                url: str, *, headers: dict[str, str], cookies: dict[str, str], timeout: float
            ):
                del url, headers, cookies, timeout
                return _ScriptedSyncWS(
                    [
                        {"type": "session.started"},
                        {
                            "type": "session.error",
                            "fatal": True,
                            "error": {"code": "dictation_failed", "message": "server error"},
                        },
                    ]
                )

            p.audio._ws_factory = ws_err
            with self.assertRaises(TranscriptionError):
                p.audio.transcribe(_tone_wav(0.1))


class GeminiAudioTests(unittest.IsolatedAsyncioTestCase):
    def test_gemini_bootstrap_wiz_and_sapisidhash_and_protobuf(self) -> None:
        client = GeminiClient.__new__(GeminiClient)
        client._init_client_state(Path("/tmp/nonexistent"))
        html = (
            'window.WIZ_global_data = {"SNlM0e":"tok123","cfb2h":"boq_1","FdrFJe":"999",'
            '"TuX5cc":"tr","qKIAYe":"push","eptZe":"/app","VVlN6d":"AIzaFakeKey","QrtxK":2};'
        )
        client._apply_bootstrap_html(html)
        self.assertEqual(client.speech_api_key, "AIzaFakeKey")
        self.assertEqual(client.auth_user, "2")
        exported = client._export_bootstrap()
        self.assertEqual(exported["speech_api_key"], "AIzaFakeKey")
        self.assertEqual(exported["auth_user"], "2")

        auth = build_sapisidhash({"SAPISID": "secret-sapi"}, timestamp=1700000000)
        self.assertIsNotNone(auth)
        assert auth is not None
        self.assertTrue(auth.startswith("SAPISIDHASH 1700000000_"))
        self.assertEqual(normalize_gemini_language("zh-TW"), "cmn-Hant-TW")
        self.assertEqual(normalize_gemini_language("zh-HK"), "yue-Hant-HK")

        # Verify S3Request protobuf encoders produce valid non-empty wire frames
        init_pb = encode_s3_init_request(language="tr", audio_format=AudioFormat.WAV)
        self.assertIn(b"intelligent-dictation", init_pb)
        self.assertIn(b"bard-web-frontend", init_pb)
        init_fields = _pb_parse(init_pb)
        self.assertIn((2, 0, 0), init_fields)
        rec_info_bytes = next(val for fno, wt, val in init_fields if fno == 294500 and wt == 2)
        assert isinstance(rec_info_bytes, bytes)
        rec_info_fields = _pb_parse(rec_info_bytes)
        self.assertIn((41, 0, 1), rec_info_fields)
        self.assertEqual(encode_s3_end_of_data(), b"\x18\x01")
        chunk_pb = encode_s3_audio_chunk(b"RIFF\x00\x00\x00\x00WAVE")
        self.assertIn(b"RIFF", chunk_pb)

        # Verify S3Response decoder on speech_started, partial, final, error
        dec_start = decode_s3_response(_encode_s3_recognition_response(speech_started=True))
        self.assertEqual(dec_start.event_kind, "speech_started")
        dec_part = decode_s3_response(
            _encode_s3_recognition_response(partial_tokens=["mer", "haba"])
        )
        self.assertEqual(dec_part.event_kind, "partial")
        self.assertEqual(dec_part.text, "merhaba")
        dec_final = decode_s3_response(_encode_s3_recognition_response(final_text="Merhaba"))
        self.assertEqual(dec_final.event_kind, "final")
        self.assertEqual(dec_final.text, "Merhaba")
        dec_err = decode_s3_response(
            _encode_s3_recognition_response(
                status=2, error_code=429, error_message="quota exceeded"
            )
        )
        self.assertEqual(dec_err.status, 2)
        self.assertEqual(dec_err.error_message, "quota exceeded")

    async def test_async_gemini_webchannel_and_auto_resample(self) -> None:
        acc = WebAIAccount.from_cookies(
            "gemini",
            {"__Secure-1PSID": "psid", "SAPISID": "sapisid-val"},
            id="gem-async",
        )
        log: dict[str, Any] = {}
        f1 = base64.b64encode(_encode_s3_recognition_response(speech_started=True)).decode("ascii")
        f2 = base64.b64encode(_encode_s3_recognition_response(partial_text="merha")).decode("ascii")
        f3 = base64.b64encode(
            _encode_s3_recognition_response(final_text="Merhaba dünya", status=1)
        ).decode("ascii")
        chunks = [
            _wc_frame([[1, ["noop"]]]),
            _wc_frame([[2, [f1]], [3, [f2]]]),
            _wc_frame([[4, [f3]]]),
        ]

        p = AsyncGeminiWebAIProvider(acc)
        p._opened = True
        mock_client = GeminiClient.__new__(GeminiClient)
        mock_client._init_client_state(Path("/tmp/unused"))
        mock_client._cookies = {"__Secure-1PSID": "psid", "SAPISID": "sapisid-val"}
        mock_client.speech_api_key = "AIzaTestKey"
        mock_client.auth_user = "3"
        p._client = mock_client
        p.audio._http_factory = lambda: _MockAsyncWebChannelClient(
            log, chunks, hold_final_until_audio=True
        )

        # Pass 48 kHz stereo WAV -> must auto downmix & resample to 16 kHz mono WAV
        res = await p.audio.transcribe(
            _tone_wav(0.15, sample_rate=48000, channels=2), language="zh-TW"
        )
        self.assertEqual(res.text, "Merhaba dünya")
        self.assertEqual(res.language, "cmn-Hant-TW")
        self.assertEqual(log["handshake"]["headers"]["X-Goog-Api-Key"], "AIzaTestKey")
        self.assertEqual(log["handshake"]["headers"]["X-Goog-AuthUser"], "3")
        self.assertTrue(log["handshake"]["headers"]["Authorization"].startswith("SAPISIDHASH "))
        # init + audio + end_of_data
        self.assertGreaterEqual(len(log["uplinks"]), 3)
        self.assertIn("ofs=0", log["uplinks"][0]["data"])
        self.assertIn("req0___data__", log["uplinks"][-1]["data"])

        # Live streaming 48 kHz stereo PCM16 chunks must auto-downmix & resample to 16 kHz mono WAV
        stream_log: dict[str, Any] = {}
        stream_chunks = [_wc_frame([[1, [f3]]])]
        p.audio._http_factory = lambda: _MockAsyncWebChannelClient(stream_log, stream_chunks)
        async with p.audio.session(format="pcm16", sample_rate=48000, channels=2) as sess:
            await sess.send(_tone_pcm16(0.06, sample_rate=48000, channels=2))
            await sess.send(_tone_pcm16(0.06, sample_rate=48000, channels=2))
            sres = await sess.finish()
        self.assertEqual(sres.text, "Merhaba dünya")
        # Extract first audio chunk payload from uplink[1] and verify 16 kHz mono WAV header
        b64_req = parse_qs(stream_log["uplinks"][1]["data"])["req0___data__"][0]
        raw_pb = base64.b64decode(b64_req)
        riff_pos = raw_pb.find(b"RIFF")
        self.assertNotEqual(riff_pos, -1)
        wav_hdr = raw_pb[riff_pos : riff_pos + 44]
        self.assertEqual(int.from_bytes(wav_hdr[22:24], "little"), 1)  # mono
        self.assertEqual(int.from_bytes(wav_hdr[24:28], "little"), 16000)  # 16 kHz

        # Container format (WEBM_OPUS) passes through untouched without WAV header injection
        webm_log: dict[str, Any] = {}
        p.audio._http_factory = lambda: _MockAsyncWebChannelClient(
            webm_log, [_wc_frame([[1, [f3]]])]
        )
        webm_bytes = b"\x1a\x45\xdf\xa3" + b"\x42" * 64
        wres = await p.audio.transcribe(webm_bytes)
        self.assertEqual(wres.text, "Merhaba dünya")
        webm_pb = base64.b64decode(parse_qs(webm_log["uplinks"][1]["data"])["req0___data__"][0])
        self.assertIn(webm_bytes, webm_pb)
        self.assertNotIn(b"RIFF", webm_pb)

        # Unaligned stereo PCM16 chunks carry remainders cleanly + >64 KiB async offload works
        rem_log: dict[str, Any] = {}
        p.audio._http_factory = lambda: _MockAsyncWebChannelClient(
            rem_log, [_wc_frame([[1, [f3]]])]
        )
        stereo_pcm = _tone_pcm16(0.05, sample_rate=48000, channels=2)
        async with p.audio.session(format="pcm16", sample_rate=48000, channels=2) as sess:
            await sess.send(stereo_pcm[:7])  # unaligned (not % 4)
            await sess.send(stereo_pcm[7:])  # completes alignment
            rres = await sess.finish()
        self.assertEqual(rres.text, "Merhaba dünya")

        large_log: dict[str, Any] = {}
        p.audio._http_factory = lambda: _MockAsyncWebChannelClient(
            large_log, [_wc_frame([[1, [f3]]])]
        )
        big_wav = _tone_wav(0.6, sample_rate=48000, channels=2)  # > 64 KiB triggers to_thread path
        self.assertGreater(len(big_wav), 65_536)
        bres = await p.audio.transcribe(big_wav)
        self.assertEqual(bres.text, "Merhaba dünya")

        # Network/HTTP transport failure during WebChannel handshake raises TranscriptionError
        class _BrokenHTTP:
            async def post(self, *args: Any, **kwargs: Any) -> Any:
                del args, kwargs
                raise OSError("network unreachable")

            async def close(self) -> None:
                return None

        p.audio._http_factory = lambda: _BrokenHTTP()
        with self.assertRaises(TranscriptionError) as herr:
            await p.audio.transcribe(_tone_wav(0.1))
        self.assertEqual(herr.exception.code, "transport_error")

    def test_sync_gemini_webchannel_stream_and_error(self) -> None:
        acc = WebAIAccount.from_cookies(
            "gemini",
            {"__Secure-1PSID": "psid", "SAPISID": "sapisid-val"},
            id="gem-sync",
        )
        log: dict[str, Any] = {}
        f_final = base64.b64encode(
            _encode_s3_recognition_response(final_text="Tamam", status=1)
        ).decode("ascii")
        chunks = [_wc_frame([[1, [f_final]]])]

        p = GeminiWebAIProvider(acc)
        p._opened = True
        mock_client = GeminiClient.__new__(GeminiClient)
        mock_client._init_client_state(Path("/tmp/unused"))
        mock_client._cookies = {"__Secure-1PSID": "psid", "SAPISID": "sapisid-val"}
        p._client = mock_client
        p.audio._http_factory = lambda: _MockWebChannelClient(log, chunks)

        with p.audio.session(format="pcm16", sample_rate=16000) as sess:
            sess.send(_tone_pcm16(0.1))
            res = sess.finish()
        self.assertEqual(res.text, "Tamam")

        # Server S3 status=2 quota error -> RateLimited
        err_frame = base64.b64encode(
            _encode_s3_recognition_response(status=2, error_code=8, error_message="Quota exceeded")
        ).decode("ascii")
        p.audio._http_factory = lambda: _MockWebChannelClient({}, [_wc_frame([[1, [err_frame]]])])
        with self.assertRaises(RateLimited):
            p.audio.transcribe(_tone_wav(0.1))

        # Live wire frame: bfno=1 present (1), bfno=2 (bgn_status) omitted.
        wire_payload = bytes.fromhex(
            "2802ca8fe4044e0a4c08011a23080010dff7ac011a1a0a18"
            + b"Hello world. Audio test.".hex()
            + "2a23080010dff7ac011a1a0a18"
            + b"Hello world. Audio test.".hex()
        )
        decoded_wire = decode_s3_response(wire_payload)
        self.assertEqual(decoded_wire.event_kind, "final")
        self.assertEqual(decoded_wire.text, "Hello world. Audio test.")

    async def test_async_gemini_coalesces_trickle_chunks_into_batched_uplinks(self) -> None:
        acc = WebAIAccount.from_cookies(
            "gemini",
            {"__Secure-1PSID": "psid", "SAPISID": "sapisid-val"},
            id="gem-coalesce",
        )
        log: dict[str, Any] = {}
        f_partial = base64.b64encode(
            _encode_s3_recognition_response(partial_text="merhaba")
        ).decode("ascii")
        f_final = base64.b64encode(
            _encode_s3_recognition_response(final_text="Merhaba test", status=1)
        ).decode("ascii")
        frames = [_wc_frame([[1, [f_partial]], [2, [f_final]]])]

        p = AsyncGeminiWebAIProvider(acc)
        p._opened = True
        mock_client = GeminiClient.__new__(GeminiClient)
        mock_client._init_client_state(Path("/tmp/unused"))
        mock_client._cookies = {"__Secure-1PSID": "psid", "SAPISID": "sapisid-val"}
        p._client = mock_client
        p.audio._http_factory = lambda: _MockAsyncWebChannelClient(
            log, frames, hold_final_until_audio=True
        )

        # Push 6 trickle 60 ms PCM16 chunks (1920 bytes each = 11520 bytes total)
        chunk_60ms = _tone_pcm16(0.06, sample_rate=16000, channels=1)
        self.assertEqual(len(chunk_60ms), 1920)
        async with p.audio.session(format="pcm16", sample_rate=16000, channels=1) as sess:
            for _ in range(6):
                await sess.send(chunk_60ms)
            res = await sess.finish()

        self.assertEqual(res.text, "Merhaba test")
        # Init + coalesced audio batch(es) + end_of_data must be far fewer than 1 + 6 + 1 = 8
        self.assertLess(len(log["uplinks"]), 6)
        self.assertGreaterEqual(len(log["uplinks"]), 3)


if __name__ == "__main__":
    unittest.main()
