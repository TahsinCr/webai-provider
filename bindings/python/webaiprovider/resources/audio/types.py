from __future__ import annotations

from dataclasses import dataclass, field
from enum import Enum
from os import PathLike
from typing import Any, BinaryIO, Literal, TypeAlias


class AudioFormat(str, Enum):
    """Supported audio container and sample formats for provider transcription."""

    PCM16 = "pcm16"
    WAV = "wav"
    OPUS = "opus"
    WEBM_OPUS = "webm_opus"
    OGG_VORBIS = "ogg_vorbis"
    MP4_AAC = "mp4_aac"

    @classmethod
    def parse(cls, value: AudioFormat | str) -> AudioFormat:
        if isinstance(value, cls):
            return value
        normalized = value.strip().lower()
        aliases = {
            "linear16": cls.PCM16,
            "pcm": cls.PCM16,
            "s16le": cls.PCM16,
            "audio/wav": cls.WAV,
            "audio/x-wav": cls.WAV,
            "audio/webm": cls.WEBM_OPUS,
            "webm": cls.WEBM_OPUS,
            "audio/ogg": cls.OGG_VORBIS,
            "ogg": cls.OGG_VORBIS,
            "audio/mp4": cls.MP4_AAC,
            "m4a": cls.MP4_AAC,
            "mp4": cls.MP4_AAC,
        }
        if normalized in aliases:
            return aliases[normalized]
        try:
            return cls(normalized)
        except ValueError:
            supported = ", ".join(item.value for item in cls)
            raise ValueError(
                f"Unsupported audio format {value!r}; expected one of: {supported}"
            ) from None


AudioSource: TypeAlias = bytes | bytearray | memoryview | str | PathLike[str] | BinaryIO


@dataclass(frozen=True, slots=True)
class AudioLimits:
    """Published provider audio capabilities, formats, and duration/size limits."""

    provider: str
    supported_formats: frozenset[AudioFormat]
    default_sample_rate: int
    default_channels: int = 1
    max_duration_seconds: float | None = None
    max_bytes: int | None = None
    max_utterance_seconds: float | None = None
    silence_timeout_seconds: float | None = None
    supports_language_hint: bool = True
    supports_auto_language: bool = False
    supports_live_stream: bool = True
    supports_partial_transcript: bool = True
    supports_final_transcript: bool = True
    supports_conversation_context: bool = False
    supports_audio_context_prompt: bool = False
    requires_resampling: bool = False
    max_buffer_bytes: int | None = None
    session_ttl_ms: int | None = None
    max_concurrent_sessions: int | None = None
    supported_sample_rates: tuple[int, ...] | None = None
    supported_channels: tuple[int, ...] | None = None
    supported_languages: tuple[str, ...] | None = None
    limit_kinds: dict[str, str] = field(default_factory=dict)


@dataclass(frozen=True, slots=True)
class AudioInfo:
    """Inspected audio metadata extracted from headers or caller parameters."""

    format: AudioFormat
    size_bytes: int
    sample_rate: int | None = None
    channels: int | None = None
    sample_width: int | None = None
    duration_seconds: float | None = None


TranscriptionEventType: TypeAlias = Literal[
    "session_started",
    "speech_started",
    "speech_stopped",
    "partial",
    "final",
    "done",
    "warning",
    "error",
    "server_stop_requested",
    "session_expired",
    "disconnected",
]


@dataclass(frozen=True, slots=True)
class TranscriptionEvent:
    """Incremental speech-to-text event emitted while transcribing."""

    type: TranscriptionEventType
    text: str = ""
    delta: str = ""
    is_final: bool = False
    utterance_id: str | None = None
    revision: int | None = None
    audio_start_ms: int | None = None
    audio_duration_ms: int | None = None
    session_expires_at_ms: int | None = None
    raw: dict[str, Any] | None = field(default=None, repr=False)


@dataclass(frozen=True, slots=True)
class TranscriptionResult:
    """Completed transcription output produced by ``provider.audio``."""

    text: str
    provider: str
    language: str | None = None
    duration_seconds: float | None = None
    events: tuple[TranscriptionEvent, ...] = ()
    metadata: dict[str, Any] = field(default_factory=dict, repr=False)


__all__ = [
    "AudioFormat",
    "AudioInfo",
    "AudioLimits",
    "AudioSource",
    "TranscriptionEvent",
    "TranscriptionEventType",
    "TranscriptionResult",
]
