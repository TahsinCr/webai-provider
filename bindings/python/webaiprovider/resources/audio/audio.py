from __future__ import annotations

import contextlib
import io
import json
import math
import os
import stat
import threading
import wave
from collections import deque
from collections.abc import AsyncIterable, AsyncIterator, Iterable, Iterator
from pathlib import Path
from typing import TYPE_CHECKING, Any

from ...base import Capability
from ...errors import AudioValidationError, FeatureUnavailable
from .types import (
    AudioFormat,
    AudioInfo,
    AudioLimits,
    AudioSource,
    TranscriptionEvent,
    TranscriptionResult,
)

if TYPE_CHECKING:
    import asyncio

    from ...async_provider import AsyncWebAIProvider
    from ...provider import WebAIProvider


_EXT_TO_FORMAT: dict[str, AudioFormat] = {
    ".wav": AudioFormat.WAV,
    ".wave": AudioFormat.WAV,
    ".pcm": AudioFormat.PCM16,
    ".s16le": AudioFormat.PCM16,
    ".raw": AudioFormat.PCM16,
    ".opus": AudioFormat.OPUS,
    ".webm": AudioFormat.WEBM_OPUS,
    ".ogg": AudioFormat.OGG_VORBIS,
    ".oga": AudioFormat.OGG_VORBIS,
    ".m4a": AudioFormat.MP4_AAC,
    ".mp4": AudioFormat.MP4_AAC,
    ".aac": AudioFormat.MP4_AAC,
}


def _format_to_native_code(core: Any, fmt: AudioFormat | str | None) -> int:
    if fmt is None:
        return int(core.WP_AUDIO_UNKNOWN)
    parsed = AudioFormat.parse(fmt)
    return int(
        {
            AudioFormat.PCM16: core.WP_AUDIO_PCM16,
            AudioFormat.WAV: core.WP_AUDIO_WAV,
            AudioFormat.OPUS: core.WP_AUDIO_OPUS,
            AudioFormat.WEBM_OPUS: core.WP_AUDIO_WEBM_OPUS,
            AudioFormat.OGG_VORBIS: core.WP_AUDIO_OGG_VORBIS,
            AudioFormat.MP4_AAC: core.WP_AUDIO_MP4_AAC,
        }[parsed]
    )


def read_audio_bytes(
    source: AudioSource,
    *,
    max_bytes: int | None = None,
) -> tuple[bytes, str | None]:
    """Load audio bytes and optional filename from bytes, a path, or a binary stream."""
    if isinstance(source, (bytes, bytearray, memoryview)):
        data = bytes(source)
        filename = None
    elif isinstance(source, (str, os.PathLike)):
        path = Path(source).expanduser()
        try:
            resolved = path.resolve(strict=True)
            with resolved.open("rb") as handle:
                info = os.fstat(handle.fileno())
                if not stat.S_ISREG(info.st_mode):
                    raise AudioValidationError("Audio path is not a regular file")
                if max_bytes is not None and info.st_size > max_bytes:
                    raise AudioValidationError(
                        f"Audio size ({info.st_size} bytes) exceeds maximum ({max_bytes} bytes)"
                    )
                data = handle.read(max_bytes + 1 if max_bytes is not None else -1)
        except AudioValidationError:
            raise
        except OSError as error:
            raise AudioValidationError(f"Could not read audio file: {error}") from None
        filename = resolved.name
    elif hasattr(source, "read") and callable(source.read):
        raw_name = getattr(source, "name", None)
        filename = Path(raw_name).name if isinstance(raw_name, (str, os.PathLike)) else None
        raw = source.read(max_bytes + 1) if max_bytes is not None else source.read()
        if not isinstance(raw, (bytes, bytearray, memoryview)):
            raise AudioValidationError("Audio stream must be opened in binary mode")
        data = bytes(raw)
    else:
        raise AudioValidationError(
            "Audio source must be bytes, a filesystem path, or a readable binary stream"
        )
    if not data:
        raise AudioValidationError("Audio input is empty")
    if max_bytes is not None and len(data) > max_bytes:
        raise AudioValidationError(
            f"Audio size ({len(data)} bytes) exceeds maximum ({max_bytes} bytes)"
        )
    return data, filename


def detect_audio_format(
    data: bytes,
    filename: str | None = None,
    hint: AudioFormat | str | None = None,
) -> AudioFormat:
    """Detect audio format from hint, magic bytes, or filename extension."""
    parsed_hint = AudioFormat.parse(hint) if hint is not None else None
    if parsed_hint is not None:
        return parsed_hint
    if len(data) >= 12 and data[:4] == b"RIFF" and data[8:12] == b"WAVE":
        return AudioFormat.WAV
    if len(data) >= 4 and data[:4] == b"\x1a\x45\xdf\xa3":
        return AudioFormat.WEBM_OPUS
    if len(data) >= 4 and data[:4] == b"OggS":
        return AudioFormat.OPUS if b"OpusHead" in data[:128] else AudioFormat.OGG_VORBIS
    if len(data) >= 8 and data[4:8] == b"ftyp":
        return AudioFormat.MP4_AAC
    if filename:
        ext = Path(filename).suffix.lower()
        if ext in _EXT_TO_FORMAT:
            return _EXT_TO_FORMAT[ext]
    return AudioFormat.PCM16


def validate_positive_finite(
    value: float | int | None,
    name: str,
    *,
    min_value: float = 0.0,
    max_value: float | None = None,
    allow_min: bool = False,
) -> float | None:
    if value is None:
        return None
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
        raise AudioValidationError(f"{name} must be a finite number")
    num = float(value)
    if (allow_min and num < min_value) or (not allow_min and num <= min_value):
        raise AudioValidationError(f"{name} must be greater than {min_value:g}")
    if max_value is not None and num > max_value:
        raise AudioValidationError(f"{name} must be at most {max_value:g}")
    return num


def inspect_audio_bytes(
    data: bytes,
    *,
    filename: str | None = None,
    format: AudioFormat | str | None = None,
    sample_rate: int | None = None,
    channels: int | None = None,
) -> AudioInfo:
    if not data:
        raise AudioValidationError("Audio input is empty")
    for val, label in ((sample_rate, "sample_rate"), (channels, "channels")):
        if val is not None and (isinstance(val, bool) or not isinstance(val, int) or val <= 0):
            raise AudioValidationError(f"{label} must be a positive integer")

    from ..._native import require_core
    from ..._native_bridge import translate_core_error

    core = require_core()
    try:
        fmt_hint = _format_to_native_code(core, format)
    except ValueError as error:
        raise AudioValidationError(str(error)) from None

    try:
        raw_json = core.audio_inspect(
            data,
            filename=filename or "",
            format_hint=fmt_hint,
            sample_rate_hz=sample_rate or 0,
            channels=channels or 0,
        )
    except core.CoreError as exc:
        raise translate_core_error(exc) from None

    meta = json.loads(raw_json)
    fmt = AudioFormat.parse(str(meta.get("format") or "pcm16"))
    raw_sr = meta.get("sample_rate_hz")
    raw_ch = meta.get("channels")
    raw_sw = meta.get("sample_width")
    raw_dur = meta.get("duration_seconds")
    return AudioInfo(
        format=fmt,
        size_bytes=int(meta.get("size_bytes", len(data))),
        sample_rate=int(raw_sr) if raw_sr else None,
        channels=int(raw_ch) if raw_ch else None,
        sample_width=int(raw_sw) if raw_sw else None,
        duration_seconds=float(raw_dur) if raw_dur is not None else None,
    )


def chunk_bytes(data: bytes, chunk_size: int = 4096) -> Iterator[bytes]:
    if chunk_size <= 0:
        raise AudioValidationError("chunk_size must be positive")
    for idx in range(0, len(data), chunk_size):
        yield data[idx : idx + chunk_size]


def extract_wav_pcm16(data: bytes) -> tuple[bytes, int, int]:
    """Decode uncompressed WAV bytes into signed 16-bit PCM frames for fixtures/tests."""
    with wave.open(io.BytesIO(data), "rb") as reader:
        ch = reader.getnchannels()
        sw = reader.getsampwidth()
        sr = reader.getframerate()
        frames = reader.readframes(reader.getnframes())
    if sw != 2:
        raise AudioValidationError(
            f"Expected 16-bit WAV input in thin Python helper, got {sw * 8}-bit"
        )
    return frames, sr, ch


_UNSUPPORTED_LIMITS = AudioLimits(
    provider="unknown",
    supported_formats=frozenset(),
    default_sample_rate=16000,
    default_channels=1,
    supports_language_hint=False,
    supports_live_stream=False,
    supports_conversation_context=False,
)


def inspect_audio_source(
    audio: AudioSource,
    *,
    format: AudioFormat | str | None = None,
    sample_rate: int | None = None,
    channels: int | None = None,
) -> tuple[bytes, AudioInfo]:
    """Read and inspect an AudioSource without enforcing provider-specific caps."""
    data, filename = read_audio_bytes(audio)
    info = inspect_audio_bytes(
        data,
        filename=filename,
        format=format,
        sample_rate=sample_rate,
        channels=channels,
    )
    return data, info


def validate_audio_source(
    limits: AudioLimits,
    audio: AudioSource,
    *,
    format: AudioFormat | str | None = None,
    sample_rate: int | None = None,
    channels: int | None = None,
) -> tuple[bytes, AudioInfo]:
    """Read, inspect, and enforce provider format, byte, and duration limits."""
    data, filename = read_audio_bytes(audio, max_bytes=limits.max_bytes)
    info = inspect_audio_bytes(
        data,
        filename=filename,
        format=format,
        sample_rate=sample_rate,
        channels=channels,
    )
    if limits.supported_formats and info.format not in limits.supported_formats:
        supported = ", ".join(sorted(fmt.value for fmt in limits.supported_formats))
        raise AudioValidationError(
            f"{limits.provider} does not support {info.format.value!r} audio; supported: {supported}"
        )
    if (
        limits.max_duration_seconds is not None
        and info.duration_seconds is not None
        and info.duration_seconds > limits.max_duration_seconds
    ):
        raise AudioValidationError(
            f"{limits.provider} audio duration ({info.duration_seconds:.2f}s) exceeds "
            f"maximum ({limits.max_duration_seconds:g}s)"
        )
    return data, info


def validate_stream_parameters(
    limits: AudioLimits,
    *,
    format: AudioFormat | str = AudioFormat.PCM16,
    sample_rate: int | None = None,
    channels: int = 1,
    timeout: float | None = None,
) -> tuple[AudioFormat, int, int]:
    """Validate format, sample_rate, channels, and optional timeout for a streaming session."""
    try:
        parsed_format = AudioFormat.parse(format)
    except ValueError as error:
        raise AudioValidationError(str(error)) from None
    if limits.supported_formats and parsed_format not in limits.supported_formats:
        supported = ", ".join(sorted(fmt.value for fmt in limits.supported_formats))
        raise AudioValidationError(
            f"{limits.provider} does not support {parsed_format.value!r} audio; supported: {supported}"
        )
    rate = limits.default_sample_rate if sample_rate is None else sample_rate
    if isinstance(rate, bool) or not isinstance(rate, int) or rate <= 0:
        raise AudioValidationError("sample_rate must be a positive integer")
    if isinstance(channels, bool) or not isinstance(channels, int) or channels <= 0:
        raise AudioValidationError("channels must be a positive integer")
    validate_positive_finite(timeout, "timeout")
    return parsed_format, rate, channels


class _BaseTranscriptionSession:
    """Shared lifecycle state and stream helpers for transcription sessions."""

    def __init__(
        self,
        provider: Any = None,
        *,
        provider_name: str = "unknown",
        format: AudioFormat = AudioFormat.PCM16,
        sample_rate: int = 16000,
        channels: int = 1,
        language: str | None = None,
        timeout: float | None = None,
    ) -> None:
        self._provider = provider
        self._provider_name = provider_name
        self._format = format
        self._sample_rate = sample_rate
        self._channels = channels
        self._language = language
        self._timeout = timeout
        self._closed = False
        self._finished = False
        self._stream: Any = None
        self._cancel_token: Any = None
        self._lock = threading.Lock()
        self._all_events: list[TranscriptionEvent] = []

    def _begin_open(self, on_event: Any) -> dict[str, Any]:
        if self._provider is None:
            raise FeatureUnavailable(Capability.TRANSCRIBE)
        from ..._native import require_core

        self._cancel_token = require_core().CancelToken()
        return {
            "on_event": on_event,
            "format": self._format.value,
            "sample_rate": self._sample_rate,
            "channels": self._channels,
            "language": self._language or "",
            "cancel_token": self._cancel_token,
        }

    def _require_open_stream(self) -> Any:
        if self._stream is None:
            raise AudioValidationError("Transcription session is not open")
        return self._stream

    def _close_stream(self) -> None:
        stream = self._stream
        self._stream = None
        if stream is not None:
            with contextlib.suppress(Exception):
                stream.close()

    def _cancel_and_close_stream(self) -> None:
        stream = self._stream
        self._stream = None
        if stream is not None:
            with contextlib.suppress(Exception):
                stream.cancel()
            with contextlib.suppress(Exception):
                stream.close()

    def _build_result(self, raw: str) -> TranscriptionResult:
        from ..._native import parse_transcription_result

        self._finished = True
        with self._lock:
            events = tuple(self._all_events)
        return parse_transcription_result(self._provider_name, raw, events)


class AsyncTranscriptionSession(_BaseTranscriptionSession):
    """Stateful async live speech-to-text streaming session over the A2 reactor."""

    def __init__(self, provider: Any = None, **options: Any) -> None:
        super().__init__(provider, **options)
        self._queue: asyncio.Queue[TranscriptionEvent | None] | None = None
        self._reactor: Any = None

    def _ensure_queue(self) -> asyncio.Queue[TranscriptionEvent | None]:
        if self._queue is None:
            import asyncio

            self._queue = asyncio.Queue()
        return self._queue

    async def __aenter__(self) -> AsyncTranscriptionSession:
        await self._open()
        return self

    async def __aexit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        if not self._closed and (exc_type is not None or not self._finished):
            await self.cancel()

    async def _open(self) -> None:
        import asyncio

        from ..._native import call_native, parse_transcription_event

        loop = asyncio.get_running_loop()
        loop_thread_id = threading.get_ident()
        q: asyncio.Queue[TranscriptionEvent | None] = asyncio.Queue()
        self._queue = q

        def on_event(raw_ev: dict[str, Any]) -> None:
            ev = parse_transcription_event(raw_ev)
            with self._lock:
                self._all_events.append(ev)
            if (
                self._reactor is not None
                and not self._reactor.is_shared
                and threading.get_ident() == loop_thread_id
            ):
                q.put_nowait(ev)
            else:
                with contextlib.suppress(RuntimeError):
                    loop.call_soon_threadsafe(q.put_nowait, ev)

        kwargs = self._begin_open(on_event)
        client, reactor = await self._provider._ensure_native_client_async(opened=True)
        self._reactor = reactor
        if reactor is not None:
            self._stream = await reactor.call_value(client.audio_open_stream_async, **kwargs)
        else:
            self._stream = await asyncio.to_thread(call_native, client.audio_open_stream, **kwargs)

    async def send(self, chunk: bytes) -> None:
        """Push the next raw audio frame to the transcription stream."""
        stream = self._require_open_stream()
        if not chunk:
            return
        payload = bytes(chunk)
        if self._reactor is not None:
            await self._reactor.call_status(stream.push_async, payload)
        else:
            import asyncio

            from ..._native import call_native

            await asyncio.to_thread(call_native, stream.push, payload)

    async def finish(self) -> TranscriptionResult:
        """Signal end-of-audio, drain final events, and return the result."""
        stream = self._require_open_stream()
        q = self._ensure_queue()
        try:
            if self._reactor is not None:
                raw = await self._reactor.call_value(stream.finish_async)
            else:
                import asyncio

                from ..._native import call_native

                raw = await asyncio.to_thread(call_native, stream.finish)
            return self._build_result(raw)
        finally:
            q.put_nowait(None)
            self._close_stream()

    async def cancel(self) -> None:
        """Abort the active session immediately and release transport resources."""
        if self._closed:
            return
        self._closed = True
        if self._cancel_token is not None:
            with contextlib.suppress(Exception):
                self._cancel_token.cancel()
        if self._reactor is not None and self._stream is not None:
            with contextlib.suppress(Exception):
                await self._reactor.call_status(self._stream.cancel_async)
            self._close_stream()
        else:
            import asyncio

            await asyncio.to_thread(self._cancel_and_close_stream)
        self._ensure_queue().put_nowait(None)

    async def events(self) -> AsyncIterator[TranscriptionEvent]:
        """Iterate asynchronously over incremental transcription events."""
        q = self._ensure_queue()
        while (item := await q.get()) is not None:
            yield item

    def __aiter__(self) -> AsyncIterator[TranscriptionEvent]:
        return self.events()


async def run_async_transcribe(
    session: AsyncTranscriptionSession,
    payload: bytes,
    *,
    chunk_size: int = 4096,
) -> TranscriptionResult:
    """Drive an async session over a complete payload buffer and return the result."""
    async with session:
        for chunk in chunk_bytes(payload, chunk_size):
            await session.send(chunk)
        return await session.finish()


async def stream_async_session(
    session: AsyncTranscriptionSession,
    chunks: AsyncIterable[bytes] | Iterable[bytes],
    *,
    chunk_size: int = 4096,
) -> AsyncIterator[TranscriptionEvent]:
    """Stream chunks into an async session while yielding events as they arrive."""
    import asyncio

    async with session:

        async def _pump() -> None:
            try:
                if isinstance(chunks, AsyncIterable):
                    async for item in chunks:
                        if item:
                            for sub in chunk_bytes(bytes(item), chunk_size):
                                await session.send(sub)
                else:
                    for item in chunks:
                        if item:
                            for sub in chunk_bytes(bytes(item), chunk_size):
                                await session.send(sub)
                await session.finish()
            except BaseException:
                with contextlib.suppress(BaseException):
                    await session.cancel()
                raise

        pump = asyncio.create_task(_pump())
        try:
            async for event in session.events():
                yield event
            await pump
        except BaseException:
            if not pump.done():
                pump.cancel()
                with contextlib.suppress(BaseException):
                    await pump
            raise


def run_sync_transcribe(
    session: TranscriptionSession,
    payload: bytes,
    *,
    chunk_size: int = 4096,
) -> TranscriptionResult:
    """Drive a blocking session over a complete payload buffer and return the result."""
    with session:
        for chunk in chunk_bytes(payload, chunk_size):
            session.send(chunk)
        return session.finish()


def stream_sync_session(
    session: TranscriptionSession,
    chunks: Iterable[bytes],
    *,
    chunk_size: int = 4096,
) -> Iterator[TranscriptionEvent]:
    """Stream chunks into a blocking session while yielding available events incrementally."""
    with session:
        for item in chunks:
            if not item:
                continue
            for sub in chunk_bytes(bytes(item), chunk_size):
                session.send(sub)
                for event in session.events():
                    yield event
        session.finish()
        yield from session.events()


class TranscriptionSession(_BaseTranscriptionSession):
    """Stateful blocking live speech-to-text streaming session."""

    def __init__(self, provider: Any = None, **options: Any) -> None:
        super().__init__(provider, **options)
        self._pending: deque[TranscriptionEvent] = deque()

    def __enter__(self) -> TranscriptionSession:
        self._open()
        return self

    def __exit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        if not self._closed and (exc_type is not None or not self._finished):
            self.cancel()

    def _open(self) -> None:
        from ..._native import call_native, parse_transcription_event

        def on_event(raw_ev: dict[str, Any]) -> None:
            ev = parse_transcription_event(raw_ev)
            with self._lock:
                self._pending.append(ev)
                self._all_events.append(ev)

        kwargs = self._begin_open(on_event)
        client = self._provider._ensure_native_client(opened=True)
        self._stream = call_native(client.audio_open_stream, **kwargs)

    def send(self, chunk: bytes) -> None:
        """Push the next raw audio frame to the transcription stream."""
        stream = self._require_open_stream()
        if chunk:
            from ..._native import call_native

            call_native(stream.push, bytes(chunk))

    def finish(self) -> TranscriptionResult:
        """Signal end-of-audio, drain final events, and return the result."""
        stream = self._require_open_stream()
        from ..._native import call_native

        try:
            raw = call_native(stream.finish)
            return self._build_result(raw)
        finally:
            self._close_stream()

    def cancel(self) -> None:
        """Abort the active session immediately and release transport resources."""
        if self._closed:
            return
        self._closed = True
        if self._cancel_token is not None:
            with contextlib.suppress(Exception):
                self._cancel_token.cancel()
        self._cancel_and_close_stream()

    def events(self) -> Iterator[TranscriptionEvent]:
        """Iterate over currently buffered or streaming transcription events."""
        while True:
            with self._lock:
                if not self._pending:
                    break
                ev = self._pending.popleft()
            yield ev

    def __iter__(self) -> Iterator[TranscriptionEvent]:
        return self.events()


class _BaseAudioMixin:
    """Shared inspect/validate/limits/prepare behavior for sync and async audio interfaces."""

    _limits: AudioLimits = _UNSUPPORTED_LIMITS
    _provider: Any

    def __init__(self, provider: Any, provider_name: str | None = None) -> None:
        self._provider = provider
        self._provider_name = (
            provider_name or getattr(getattr(provider, "type", None), "value", None) or "unknown"
        )
        if provider_name:
            from ..._native import default_audio_limits

            self._limits = default_audio_limits(provider_name)

    def _require_supported(self) -> None:
        self._provider._require_provider()
        if not self._limits.supported_formats:
            raise FeatureUnavailable(Capability.TRANSCRIBE)

    def _prepare_transcribe(
        self,
        audio: AudioSource,
        format: AudioFormat | str | None,
        sample_rate: int | None,
        channels: int | None,
        language: str | None,
    ) -> tuple[bytes, dict[str, Any]]:
        self._require_supported()
        data, info = validate_audio_source(
            self._limits, audio, format=format, sample_rate=sample_rate, channels=channels
        )
        return data, {
            "format": info.format.value,
            "sample_rate": info.sample_rate or self._limits.default_sample_rate,
            "channels": info.channels or self._limits.default_channels,
            "language": language or "",
        }

    def _prepare_session_kwargs(
        self,
        format: AudioFormat | str,
        sample_rate: int | None,
        channels: int,
        language: str | None,
        timeout: float | None,
    ) -> dict[str, Any]:
        self._require_supported()
        fmt, rate, ch = validate_stream_parameters(
            self._limits, format=format, sample_rate=sample_rate, channels=channels, timeout=timeout
        )
        return {
            "provider_name": self._provider_name,
            "format": fmt,
            "sample_rate": rate,
            "channels": ch,
            "language": language,
            "timeout": timeout,
        }

    @property
    def limits(self) -> AudioLimits:
        """Return published audio formats and duration/size limits for this provider."""
        return self._limits

    def inspect(
        self,
        audio: AudioSource,
        *,
        format: AudioFormat | str | None = None,
        sample_rate: int | None = None,
        channels: int | None = None,
    ) -> AudioInfo:
        """Inspect local audio metadata without calling a remote endpoint."""
        return inspect_audio_source(
            audio, format=format, sample_rate=sample_rate, channels=channels
        )[1]

    def validate(
        self,
        audio: AudioSource,
        *,
        format: AudioFormat | str | None = None,
        sample_rate: int | None = None,
        channels: int | None = None,
    ) -> AudioInfo:
        """Validate local audio against this provider's supported formats and limits."""
        return validate_audio_source(
            self._limits, audio, format=format, sample_rate=sample_rate, channels=channels
        )[1]


class AsyncAudio(_BaseAudioMixin):
    """Asynchronous audio transcription interface exposed as ``provider.audio``."""

    def __init__(
        self, provider: AsyncWebAIProvider[Any, Any], provider_name: str | None = None
    ) -> None:
        super().__init__(provider, provider_name)

    async def transcribe(
        self,
        audio: AudioSource,
        *,
        language: str | None = None,
        format: AudioFormat | str | None = None,
        sample_rate: int | None = None,
        channels: int | None = None,
        timeout: float | None = None,
        **options: Any,
    ) -> TranscriptionResult:
        """Transcribe a complete audio buffer, file path, or binary stream."""
        del timeout, options
        data, kwargs = self._prepare_transcribe(audio, format, sample_rate, channels, language)
        from ..._native import call_native, parse_transcription_result

        async with self._provider._activity():
            client, reactor = await self._provider._ensure_native_client_async(opened=True)
            if reactor is not None:
                raw = await reactor.call_value(client.audio_transcribe_async, data, **kwargs)
            else:
                import asyncio

                raw = await asyncio.to_thread(call_native, client.audio_transcribe, data, **kwargs)
        return parse_transcription_result(self._provider_name, raw, ())

    async def transcribe_stream(
        self,
        chunks: AsyncIterable[bytes] | Iterable[bytes],
        *,
        language: str | None = None,
        format: AudioFormat | str = AudioFormat.PCM16,
        sample_rate: int | None = None,
        channels: int = 1,
        timeout: float | None = None,
        **options: Any,
    ) -> AsyncIterator[TranscriptionEvent]:
        """Stream audio chunks and yield incremental transcription events."""
        sess = self.session(
            language=language,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
            timeout=timeout,
            **options,
        )
        async for event in stream_async_session(sess, chunks):
            yield event

    def session(
        self,
        *,
        language: str | None = None,
        format: AudioFormat | str = AudioFormat.PCM16,
        sample_rate: int | None = None,
        channels: int = 1,
        timeout: float | None = None,
        **options: Any,
    ) -> AsyncTranscriptionSession:
        """Create a stateful async streaming transcription session."""
        del options
        kwargs = self._prepare_session_kwargs(format, sample_rate, channels, language, timeout)
        return AsyncTranscriptionSession(self._provider, **kwargs)


class Audio(_BaseAudioMixin):
    """Blocking audio transcription interface exposed as ``provider.audio``."""

    def __init__(self, provider: WebAIProvider[Any, Any], provider_name: str | None = None) -> None:
        super().__init__(provider, provider_name)

    def transcribe(
        self,
        audio: AudioSource,
        *,
        language: str | None = None,
        format: AudioFormat | str | None = None,
        sample_rate: int | None = None,
        channels: int | None = None,
        timeout: float | None = None,
        **options: Any,
    ) -> TranscriptionResult:
        """Transcribe a complete audio buffer, file path, or binary stream."""
        del timeout, options
        data, kwargs = self._prepare_transcribe(audio, format, sample_rate, channels, language)
        from ..._native import call_native, parse_transcription_result

        with self._provider._activity():
            client = self._provider._ensure_native_client(opened=True)
            raw = call_native(client.audio_transcribe, data, **kwargs)
        return parse_transcription_result(self._provider_name, raw, ())

    def transcribe_stream(
        self,
        chunks: Iterable[bytes],
        *,
        language: str | None = None,
        format: AudioFormat | str = AudioFormat.PCM16,
        sample_rate: int | None = None,
        channels: int = 1,
        timeout: float | None = None,
        **options: Any,
    ) -> Iterator[TranscriptionEvent]:
        """Stream audio chunks and yield incremental transcription events."""
        sess = self.session(
            language=language,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
            timeout=timeout,
            **options,
        )
        return stream_sync_session(sess, chunks)

    def session(
        self,
        *,
        language: str | None = None,
        format: AudioFormat | str = AudioFormat.PCM16,
        sample_rate: int | None = None,
        channels: int = 1,
        timeout: float | None = None,
        **options: Any,
    ) -> TranscriptionSession:
        """Create a stateful blocking streaming transcription session."""
        del options
        kwargs = self._prepare_session_kwargs(format, sample_rate, channels, language, timeout)
        return TranscriptionSession(self._provider, **kwargs)


__all__ = [
    "AsyncAudio",
    "AsyncTranscriptionSession",
    "Audio",
    "TranscriptionSession",
    "chunk_bytes",
    "extract_wav_pcm16",
    "inspect_audio_bytes",
    "inspect_audio_source",
    "read_audio_bytes",
    "run_async_transcribe",
    "run_sync_transcribe",
    "stream_async_session",
    "stream_sync_session",
    "validate_audio_source",
    "validate_stream_parameters",
]
