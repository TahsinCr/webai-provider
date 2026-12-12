from __future__ import annotations

import asyncio
import contextlib
from abc import ABC, abstractmethod
from collections.abc import AsyncIterable, AsyncIterator, Iterable, Iterator
from typing import TYPE_CHECKING, Any

from ...base import Capability
from ...errors import AudioValidationError, FeatureUnavailable
from ...transport.audio import (
    chunk_bytes,
    inspect_audio_bytes,
    read_audio_bytes,
    validate_positive_finite,
)
from .types import (
    AudioFormat,
    AudioInfo,
    AudioLimits,
    AudioSource,
    TranscriptionEvent,
    TranscriptionResult,
)

if TYPE_CHECKING:
    from ...async_provider import AsyncWebAIProvider
    from ...provider import WebAIProvider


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


class AsyncTranscriptionSession(ABC):
    """Stateful async live speech-to-text streaming session."""

    def __init__(self) -> None:
        self._closed = False
        self._finished = False

    async def __aenter__(self) -> AsyncTranscriptionSession:
        await self._open()
        return self

    async def __aexit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        await self._cleanup(cancelled=exc_type is not None)

    @abstractmethod
    async def _open(self) -> None:
        raise NotImplementedError

    @abstractmethod
    async def send(self, chunk: bytes) -> None:
        """Push the next raw audio frame to the transcription stream."""
        raise NotImplementedError

    @abstractmethod
    async def finish(self) -> TranscriptionResult:
        """Signal end-of-audio, drain final events, and return the result."""
        raise NotImplementedError

    @abstractmethod
    async def cancel(self) -> None:
        """Abort the active session immediately and release transport resources."""
        raise NotImplementedError

    @abstractmethod
    def events(self) -> AsyncIterator[TranscriptionEvent]:
        """Iterate asynchronously over incremental transcription events."""
        raise NotImplementedError

    def __aiter__(self) -> AsyncIterator[TranscriptionEvent]:
        return self.events()

    async def _cleanup(self, *, cancelled: bool) -> None:
        if not self._closed:
            if cancelled or not self._finished:
                await self.cancel()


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


class TranscriptionSession(ABC):
    """Stateful blocking live speech-to-text streaming session."""

    def __init__(self) -> None:
        self._closed = False
        self._finished = False

    def __enter__(self) -> TranscriptionSession:
        self._open()
        return self

    def __exit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        self._cleanup(cancelled=exc_type is not None)

    @abstractmethod
    def _open(self) -> None:
        raise NotImplementedError

    @abstractmethod
    def send(self, chunk: bytes) -> None:
        """Push the next raw audio frame to the transcription stream."""
        raise NotImplementedError

    @abstractmethod
    def finish(self) -> TranscriptionResult:
        """Signal end-of-audio, drain final events, and return the result."""
        raise NotImplementedError

    @abstractmethod
    def cancel(self) -> None:
        """Abort the active session immediately and release transport resources."""
        raise NotImplementedError

    @abstractmethod
    def events(self) -> Iterator[TranscriptionEvent]:
        """Iterate over currently buffered or streaming transcription events."""
        raise NotImplementedError

    def __iter__(self) -> Iterator[TranscriptionEvent]:
        return self.events()

    def _cleanup(self, *, cancelled: bool) -> None:
        if not self._closed:
            if cancelled or not self._finished:
                self.cancel()


class _BaseAudioMixin:
    """Shared inspect/validate/limits behavior for sync and async audio collections."""

    _limits: AudioLimits = _UNSUPPORTED_LIMITS
    _provider: Any

    def __init__(self, provider: Any) -> None:
        self._provider = provider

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
        _, info = inspect_audio_source(
            audio,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
        )
        return info

    def validate(
        self,
        audio: AudioSource,
        *,
        format: AudioFormat | str | None = None,
        sample_rate: int | None = None,
        channels: int | None = None,
    ) -> AudioInfo:
        """Validate local audio against this provider's supported formats and limits."""
        _, info = validate_audio_source(
            self._limits,
            audio,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
        )
        return info


class AsyncAudioCollection(_BaseAudioMixin):
    """Asynchronous audio transcription resource exposed as ``provider.audio``."""

    def __init__(self, provider: AsyncWebAIProvider[Any, Any]) -> None:
        super().__init__(provider)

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
        self._provider._require_provider()
        del audio, language, format, sample_rate, channels, timeout, options
        raise FeatureUnavailable(Capability.TRANSCRIBE)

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
        self._provider._require_provider()
        del chunks, language, format, sample_rate, channels, timeout, options
        raise FeatureUnavailable(Capability.TRANSCRIBE)
        yield  # pragma: no cover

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
        self._provider._require_provider()
        del language, format, sample_rate, channels, timeout, options
        raise FeatureUnavailable(Capability.TRANSCRIBE)


class AudioCollection(_BaseAudioMixin):
    """Blocking audio transcription resource exposed as ``provider.audio``."""

    def __init__(self, provider: WebAIProvider[Any, Any]) -> None:
        super().__init__(provider)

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
        self._provider._require_provider()
        del audio, language, format, sample_rate, channels, timeout, options
        raise FeatureUnavailable(Capability.TRANSCRIBE)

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
        self._provider._require_provider()
        del chunks, language, format, sample_rate, channels, timeout, options
        raise FeatureUnavailable(Capability.TRANSCRIBE)
        yield  # pragma: no cover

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
        self._provider._require_provider()
        del language, format, sample_rate, channels, timeout, options
        raise FeatureUnavailable(Capability.TRANSCRIBE)


__all__ = [
    "AsyncAudioCollection",
    "AsyncTranscriptionSession",
    "AudioCollection",
    "TranscriptionSession",
    "inspect_audio_source",
    "validate_audio_source",
    "validate_stream_parameters",
]
