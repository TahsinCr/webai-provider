"""Live checks for provider.audio speech-to-text across async and sync APIs."""

from __future__ import annotations

from pathlib import Path
from typing import Any

from webaiprovider import (
    AudioFormat,
    AudioInfo,
    AudioLimits,
    TranscriptionEvent,
    TranscriptionResult,
)
from webaiprovider.base import Capability
from webaiprovider.providers.chatgpt.speech import AsyncChatGPTAudio, ChatGPTAudio
from webaiprovider.providers.claude.speech import AsyncClaudeAudio, ClaudeAudio
from webaiprovider.providers.gemini.speech import AsyncGeminiAudio, GeminiAudio
from webaiprovider.providers.grok.speech import AsyncGrokAudio, GrokAudio
from webaiprovider.transport.audio import chunk_bytes, extract_wav_pcm16

from .support.case import LiveAsyncTestCase, LiveSyncTestCase

_FIXTURE_PATH = Path(__file__).resolve().parent / "fixtures" / "sample_en.wav"
_EXPECTED_KEYWORDS = ("hello", "world", "audio", "test")
_PROVIDER_AUDIO_TYPES: dict[str, tuple[type[Any], type[Any]]] = {
    "chatgpt": (AsyncChatGPTAudio, ChatGPTAudio),
    "claude": (AsyncClaudeAudio, ClaudeAudio),
    "gemini": (AsyncGeminiAudio, GeminiAudio),
    "grok": (AsyncGrokAudio, GrokAudio),
}


def _fixture_path() -> Path:
    if not _FIXTURE_PATH.is_file():
        raise FileNotFoundError(f"Missing live English audio fixture: {_FIXTURE_PATH}")
    return _FIXTURE_PATH


def _fixture_pcm16_and_chunks(
    chunk_ms: int = 100, tail_silence_ms: int = 300
) -> tuple[bytes, int, int, list[bytes]]:
    raw_wav = _fixture_path().read_bytes()
    pcm, sample_rate, channels = extract_wav_pcm16(raw_wav)
    bytes_per_second = sample_rate * channels * 2
    tail = b"\x00" * int(bytes_per_second * (tail_silence_ms / 1000.0))
    chunk_size = max(320, int(bytes_per_second * (chunk_ms / 1000.0)))
    # Ensure chunk size stays frame-aligned to 16-bit samples.
    frame_bytes = channels * 2
    chunk_size -= chunk_size % frame_bytes
    chunks = list(chunk_bytes(pcm + tail, chunk_size))
    return pcm, sample_rate, channels, chunks


def _provider_transcribe_kwargs(provider_id: str) -> dict[str, Any]:
    if provider_id == "chatgpt":
        return {"transcript_delivery_mode": "segment"}
    if provider_id == "claude":
        return {"endpointing_ms": 300}
    if provider_id == "gemini":
        return {"locale": "en-US", "silence_timeout_seconds": 10.0}
    if provider_id == "grok":
        return {"interim_results": True, "endpointing_ms": 400}
    return {}


def _require_audio_capability(case: Any, *, is_async: bool) -> Any:
    session = case.context.session
    if Capability.TRANSCRIBE not in session.capabilities:
        case.skipTest("Provider does not advertise Capability.TRANSCRIBE")
    expected_pair = _PROVIDER_AUDIO_TYPES.get(session.id)
    if expected_pair is not None:
        expected_cls = expected_pair[0] if is_async else expected_pair[1]
        case.assertIsInstance(session.audio, expected_cls)
    return session


def _assert_english_transcript(case: Any, text: str, *, context: str) -> None:
    normalized = text.strip().casefold()
    case.assertTrue(normalized, f"{context} returned empty transcript")
    hits = [word for word in _EXPECTED_KEYWORDS if word in normalized]
    case.assertGreaterEqual(
        len(hits),
        2,
        f"{context} transcript did not match expected English keywords ({_EXPECTED_KEYWORDS}): {text!r}",
    )


def _assert_transcription_result(
    case: Any,
    result: TranscriptionResult | None,
    *,
    provider_id: str,
    context: str,
) -> None:
    case.assertIsNotNone(result, f"{context} returned None")
    assert result is not None
    case.assertIsInstance(result, TranscriptionResult)
    case.assertEqual(result.provider, provider_id)
    if result.duration_seconds is not None:
        case.assertGreater(result.duration_seconds, 0.0)
    _assert_english_transcript(case, result.text, context=context)


def _extract_stream_text(events: list[TranscriptionEvent]) -> str:
    done_texts = [
        event.text.strip() for event in events if event.type == "done" and event.text.strip()
    ]
    if done_texts:
        return done_texts[-1]
    final_texts = [
        event.text.strip() for event in events if event.type == "final" and event.text.strip()
    ]
    if final_texts:
        return " ".join(final_texts)
    partial_texts = [event.text.strip() for event in events if event.text.strip()]
    return partial_texts[-1] if partial_texts else ""


def _assert_stream_events(
    case: Any, events: list[TranscriptionEvent] | None, *, context: str
) -> None:
    case.assertIsNotNone(events, f"{context} returned None")
    assert events is not None
    case.assertTrue(events, f"{context} emitted no TranscriptionEvent items")
    for event in events:
        case.assertIsInstance(event, TranscriptionEvent)
    event_types = {event.type for event in events}
    case.assertIn("session_started", event_types, f"{context} missed session_started event")
    _assert_english_transcript(case, _extract_stream_text(events), context=context)


def _assert_limits_inspect_and_validate(case: Any, *, is_async: bool) -> None:
    session = _require_audio_capability(case, is_async=is_async)
    audio = session.audio
    limits = audio.limits
    case.assertIsInstance(limits, AudioLimits)
    case.assertEqual(limits.provider, session.id)
    case.assertIn(AudioFormat.WAV, limits.supported_formats)
    case.assertIn(AudioFormat.PCM16, limits.supported_formats)
    case.assertGreater(limits.default_sample_rate, 0)
    case.assertGreaterEqual(limits.default_channels, 1)
    case.assertTrue(limits.supports_live_stream)

    wav_path = _fixture_path()
    for info in (audio.inspect(wav_path), audio.validate(wav_path)):
        case.assertIsInstance(info, AudioInfo)
        case.assertEqual(info.format, AudioFormat.WAV)
        case.assertEqual(info.sample_rate, 16000)
        case.assertEqual(info.channels, 1)
        case.assertIsNotNone(info.duration_seconds)
        assert info.duration_seconds is not None
        case.assertGreater(info.duration_seconds, 0.0)

    pcm, sample_rate, channels, _ = _fixture_pcm16_and_chunks()
    for info in (
        audio.inspect(pcm, format="pcm16", sample_rate=sample_rate, channels=channels),
        audio.validate(pcm, format="pcm16", sample_rate=sample_rate, channels=channels),
    ):
        case.assertIsInstance(info, AudioInfo)
        case.assertEqual(info.format, AudioFormat.PCM16)
        case.assertEqual(info.sample_rate, sample_rate)
        case.assertEqual(info.channels, channels)
        case.assertIsNotNone(info.duration_seconds)
        assert info.duration_seconds is not None
        case.assertGreater(info.duration_seconds, 0.0)


class AsyncAudioApiTests(LiveAsyncTestCase):
    """Live tests for asynchronous provider.audio speech-to-text APIs."""

    async def test_audio_limits_inspect_and_validate(self) -> None:
        _assert_limits_inspect_and_validate(self, is_async=True)

    async def test_audio_transcribe(self) -> None:
        session = _require_audio_capability(self, is_async=True)
        kwargs = _provider_transcribe_kwargs(session.id)
        wav_path = _fixture_path()
        result = await self.call_or_skip_rate_limit(
            "audio.transcribe",
            lambda: session.audio.transcribe(wav_path, language="en", **kwargs),
        )
        _assert_transcription_result(
            self, result, provider_id=session.id, context="async audio.transcribe"
        )

    async def test_audio_transcribe_stream(self) -> None:
        session = _require_audio_capability(self, is_async=True)
        _, sample_rate, channels, chunks = _fixture_pcm16_and_chunks()

        async def _collect() -> list[TranscriptionEvent]:
            return [
                event
                async for event in session.audio.transcribe_stream(
                    chunks,
                    format="pcm16",
                    sample_rate=sample_rate,
                    channels=channels,
                    language="en",
                )
            ]

        events = await self.call_or_skip_rate_limit("audio.transcribe_stream", _collect)
        _assert_stream_events(self, events, context="async audio.transcribe_stream")

    async def test_audio_session_finish_and_cancel(self) -> None:
        session = _require_audio_capability(self, is_async=True)
        _, sample_rate, channels, chunks = _fixture_pcm16_and_chunks()

        async def _run_finish() -> TranscriptionResult:
            async with session.audio.session(
                format="pcm16",
                sample_rate=sample_rate,
                channels=channels,
                language="en",
            ) as live_audio:
                for chunk in chunks:
                    await live_audio.send(chunk)
                return await live_audio.finish()

        result = await self.call_or_skip_rate_limit("audio.session.finish", _run_finish)
        _assert_transcription_result(
            self, result, provider_id=session.id, context="async audio.session.finish"
        )

        async def _run_cancel() -> None:
            async with session.audio.session(
                format="pcm16",
                sample_rate=sample_rate,
                channels=channels,
                language="en",
            ) as live_audio:
                for chunk in chunks[:2]:
                    await live_audio.send(chunk)
                await live_audio.cancel()

        await self.call_or_skip_rate_limit("audio.session.cancel", _run_cancel)


class SyncAudioApiTests(LiveSyncTestCase):
    """Live tests for synchronous provider.audio speech-to-text APIs."""

    def test_audio_limits_inspect_and_validate(self) -> None:
        _assert_limits_inspect_and_validate(self, is_async=False)

    def test_audio_transcribe(self) -> None:
        session = _require_audio_capability(self, is_async=False)
        kwargs = _provider_transcribe_kwargs(session.id)
        wav_path = _fixture_path()
        result = self.call_or_skip_rate_limit(
            "audio.transcribe",
            lambda: session.audio.transcribe(wav_path, language="en", **kwargs),
        )
        _assert_transcription_result(
            self, result, provider_id=session.id, context="sync audio.transcribe"
        )

    def test_audio_transcribe_stream(self) -> None:
        session = _require_audio_capability(self, is_async=False)
        _, sample_rate, channels, chunks = _fixture_pcm16_and_chunks()
        events = self.call_or_skip_rate_limit(
            "audio.transcribe_stream",
            lambda: list(
                session.audio.transcribe_stream(
                    chunks,
                    format="pcm16",
                    sample_rate=sample_rate,
                    channels=channels,
                    language="en",
                )
            ),
        )
        _assert_stream_events(self, events, context="sync audio.transcribe_stream")

    def test_audio_session_finish_and_cancel(self) -> None:
        session = _require_audio_capability(self, is_async=False)
        _, sample_rate, channels, chunks = _fixture_pcm16_and_chunks()

        def _run_finish() -> TranscriptionResult:
            with session.audio.session(
                format="pcm16",
                sample_rate=sample_rate,
                channels=channels,
                language="en",
            ) as live_audio:
                for chunk in chunks:
                    live_audio.send(chunk)
                return live_audio.finish()

        result = self.call_or_skip_rate_limit("audio.session.finish", _run_finish)
        _assert_transcription_result(
            self, result, provider_id=session.id, context="sync audio.session.finish"
        )

        def _run_cancel() -> None:
            with session.audio.session(
                format="pcm16",
                sample_rate=sample_rate,
                channels=channels,
                language="en",
            ) as live_audio:
                for chunk in chunks[:2]:
                    live_audio.send(chunk)
                live_audio.cancel()

        self.call_or_skip_rate_limit("audio.session.cancel", _run_cancel)
