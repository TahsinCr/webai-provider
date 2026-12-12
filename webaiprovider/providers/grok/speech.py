"""Grok speech-to-text streaming WebSocket client and resource collections."""

from __future__ import annotations

import time
from collections.abc import AsyncIterable, AsyncIterator, Iterable, Iterator
from typing import Any
from urllib.parse import urlencode

from ...core.json import json_dumps
from ...errors import AccountPaused, AudioValidationError, RateLimited, TranscriptionError
from ...resources.audio.collections import (
    AsyncAudioCollection,
    AudioCollection,
    run_async_transcribe,
    run_sync_transcribe,
    stream_async_session,
    stream_sync_session,
    validate_audio_source,
    validate_stream_parameters,
)
from ...resources.audio.types import (
    AudioFormat,
    AudioLimits,
    AudioSource,
    TranscriptionEvent,
    TranscriptionResult,
)
from ...resources.audio.ws_session import (
    BaseAsyncWSTranscriptionSession,
    BaseSyncWSTranscriptionSession,
    _remaining_timeout,
)
from ...transport.audio import (
    AsyncWebSocketHandle,
    SyncWebSocketHandle,
    async_prepare_pcm16,
    async_read_account_cookies,
    parse_json_ws_message,
    prepare_pcm16,
    read_account_cookies,
    validate_positive_finite,
)

GROK_ORIGIN = "https://grok.com"
GROK_STT_URL = "wss://grok.com/ws/v1/stt"
GROK_DEFAULT_STT_MODEL = "grok-voice-transcribe-2.0"

GROK_AUDIO_LIMITS = AudioLimits(
    provider="grok",
    supported_formats=frozenset({AudioFormat.PCM16, AudioFormat.WAV}),
    default_sample_rate=16000,
    default_channels=1,
    max_duration_seconds=None,
    max_bytes=None,
    max_utterance_seconds=None,
    silence_timeout_seconds=None,
    supports_language_hint=False,
    supports_live_stream=True,
    supports_conversation_context=False,
    requires_resampling=False,
)


def _join_segments(*parts: str) -> str:
    return " ".join(part.strip() for part in parts if isinstance(part, str) and part.strip())


def _raise_grok_stt_error(payload: dict[str, Any]) -> None:
    raw_err = payload.get("error")
    err_dict = raw_err if isinstance(raw_err, dict) else {}
    code = str(payload.get("code") or err_dict.get("code") or err_dict.get("type") or "").lower()
    msg = str(
        payload.get("message")
        or err_dict.get("message")
        or (raw_err if isinstance(raw_err, str) else "")
        or "Grok speech-to-text failed"
    )
    lowered = msg.lower()
    if code in ("unauthorized", "unauthenticated", "forbidden") or "auth" in lowered:
        raise AccountPaused("Grok speech session is not authenticated")
    if "rate" in code or "limit" in code or "rate limit" in lowered or "too many" in lowered:
        raise RateLimited(provider="Grok")
    raise TranscriptionError(msg, provider="grok", code=code or None)


class _GrokTranscriptMerger:
    """Shared transcript state machine for Grok STT WebSocket frames."""

    def __init__(self) -> None:
        self.finalized = ""
        self.chunk = ""
        self.interim = ""

    @property
    def current_text(self) -> str:
        return _join_segments(self.finalized, self.chunk, self.interim)

    def feed(self, message: str | bytes) -> tuple[list[TranscriptionEvent], bool]:
        payload = parse_json_ws_message(message)
        if payload is None:
            return [], False

        msg_type = payload.get("type")
        if msg_type == "transcript.created":
            return [
                TranscriptionEvent(
                    type="session_started",
                    text=self.current_text,
                    raw=payload,
                )
            ], False

        if msg_type == "transcript.partial":
            text = str(payload.get("text") or "").strip()
            is_final = bool(payload.get("is_final"))
            speech_final = bool(payload.get("speech_final"))
            if not is_final:
                self.interim = text
                return [
                    TranscriptionEvent(
                        type="partial",
                        text=self.current_text,
                        delta=text,
                        is_final=False,
                        raw=payload,
                    )
                ], False
            if not speech_final:
                self.chunk = _join_segments(self.chunk, text)
                self.interim = ""
                return [
                    TranscriptionEvent(
                        type="partial",
                        text=self.current_text,
                        delta=text,
                        is_final=False,
                        raw=payload,
                    )
                ], False
            self.finalized = _join_segments(self.finalized, text)
            self.chunk = ""
            self.interim = ""
            return [
                TranscriptionEvent(
                    type="final",
                    text=self.current_text,
                    delta=text,
                    is_final=True,
                    raw=payload,
                )
            ], False

        if msg_type == "transcript.done":
            done_text = str(payload.get("text") or "").strip()
            if done_text:
                self.finalized = done_text
                self.chunk = ""
                self.interim = ""
            return [
                TranscriptionEvent(
                    type="done",
                    text=self.current_text,
                    delta=done_text,
                    is_final=True,
                    raw=payload,
                )
            ], True

        if msg_type == "error" or "error" in payload:
            _raise_grok_stt_error(payload)

        return [], False


class _GrokSessionConfig:
    """Shared URL, headers, and parameter logic for sync & async Grok STT sessions."""

    def __init__(
        self,
        provider: Any,
        *,
        sample_rate: int,
        model: str,
        endpointing_ms: int,
        vad_threshold: float,
        interim_results: bool,
    ) -> None:
        self.provider = provider
        self.sample_rate = sample_rate
        self.model = model
        self.endpointing_ms = endpointing_ms
        self.vad_threshold = vad_threshold
        self.interim_results = interim_results
        self.cookies: dict[str, str] = {}

    def build_ws_spec(self) -> tuple[str, dict[str, str], dict[str, str]]:
        query = urlencode(
            {
                "sample_rate": str(self.sample_rate),
                "encoding": "pcm",
                "interim_results": "true" if self.interim_results else "false",
                "endpointing": str(self.endpointing_ms),
                "vad_threshold": f"{self.vad_threshold:g}",
                "model": self.model,
            }
        )
        headers = {
            "Origin": GROK_ORIGIN,
            "Referer": GROK_ORIGIN + "/",
        }
        return f"{GROK_STT_URL}?{query}", headers, self.cookies


class _GrokSessionMixin:
    """Shared WS spec and merger hooks for async and blocking Grok sessions."""

    _cfg: _GrokSessionConfig
    _merger: _GrokTranscriptMerger
    _metadata: dict[str, Any]

    def _init_grok_state(self, config: _GrokSessionConfig) -> None:
        self._cfg = config
        self._merger = _GrokTranscriptMerger()
        self._metadata = {"model": config.model, "sample_rate": config.sample_rate}

    def _build_ws_spec(
        self, *, fallback: bool = False
    ) -> tuple[str, dict[str, str], dict[str, str]]:
        del fallback
        return self._cfg.build_ws_spec()

    def _process_ws_message(self, message: str | bytes) -> tuple[list[TranscriptionEvent], bool]:
        return self._merger.feed(message)

    def _current_text(self) -> str:
        return self._merger.current_text


class _AsyncGrokSession(_GrokSessionMixin, BaseAsyncWSTranscriptionSession):
    def __init__(
        self,
        config: _GrokSessionConfig,
        *,
        connect_timeout: float,
        finish_timeout: float,
        ws_factory: Any = None,
    ) -> None:
        super().__init__(
            provider_name="grok",
            language=None,
            connect_timeout=connect_timeout,
            finish_timeout=finish_timeout,
            ws_factory=ws_factory,
        )
        self._init_grok_state(config)

    async def _prepare_auth(self) -> None:
        self._cfg.cookies = await async_read_account_cookies(
            self._cfg.provider.account.store(), provider_name="Grok"
        )

    async def _on_connected(self, handle: AsyncWebSocketHandle) -> None:
        deadline = time.monotonic() + self._connect_timeout
        while True:
            msg = await handle.recv_message(timeout=_remaining_timeout(deadline))
            events, terminal = self._merger.feed(msg)
            for event in events:
                self._push_event(event)
                if event.type == "session_started":
                    return
            if terminal:
                self._ended = True
                return

    async def _send_finish(self, handle: AsyncWebSocketHandle) -> None:
        await handle.send_text(json_dumps({"type": "audio.done"}))


class _SyncGrokSession(_GrokSessionMixin, BaseSyncWSTranscriptionSession):
    def __init__(
        self,
        config: _GrokSessionConfig,
        *,
        connect_timeout: float,
        finish_timeout: float,
        ws_factory: Any = None,
    ) -> None:
        super().__init__(
            provider_name="grok",
            language=None,
            connect_timeout=connect_timeout,
            finish_timeout=finish_timeout,
            ws_factory=ws_factory,
        )
        self._init_grok_state(config)

    def _prepare_auth(self) -> None:
        self._cfg.cookies = read_account_cookies(
            self._cfg.provider.account.store(), provider_name="Grok"
        )

    def _on_connected(self, handle: SyncWebSocketHandle) -> None:
        deadline = time.monotonic() + self._connect_timeout
        while True:
            msg = handle.recv_message(timeout=_remaining_timeout(deadline))
            events, terminal = self._merger.feed(msg)
            for event in events:
                self._push_event(event)
                if event.type == "session_started":
                    return
            if terminal:
                self._ended = True
                return

    def _send_finish(self, handle: SyncWebSocketHandle) -> None:
        handle.send_text(json_dumps({"type": "audio.done"}))


def _build_grok_session_config(
    provider: Any,
    *,
    limits: AudioLimits,
    format: AudioFormat | str,
    sample_rate: int | None,
    channels: int,
    timeout: float | None,
    endpointing_ms: int,
    vad_threshold: float,
    model: str,
    interim_results: bool,
) -> tuple[_GrokSessionConfig, float]:
    _, rate, _ = validate_stream_parameters(
        limits, format=format, sample_rate=sample_rate, channels=channels, timeout=timeout
    )
    if (
        isinstance(endpointing_ms, bool)
        or not isinstance(endpointing_ms, int)
        or endpointing_ms < 0
    ):
        raise AudioValidationError("endpointing_ms must be a non-negative integer")
    validate_positive_finite(
        vad_threshold, "vad_threshold", min_value=0.0, max_value=1.0, allow_min=True
    )
    if not isinstance(model, str) or not model.strip():
        raise AudioValidationError("model must be a non-empty string")
    cfg = _GrokSessionConfig(
        provider,
        sample_rate=rate,
        model=model.strip(),
        endpointing_ms=endpointing_ms,
        vad_threshold=vad_threshold,
        interim_results=interim_results,
    )
    return cfg, 15.0 if timeout is None else timeout


class AsyncGrokAudio(AsyncAudioCollection):
    """Grok async speech-to-text audio collection."""

    _limits = GROK_AUDIO_LIMITS

    def session(
        self,
        *,
        language: str | None = None,
        format: AudioFormat | str = AudioFormat.PCM16,
        sample_rate: int | None = None,
        channels: int = 1,
        timeout: float | None = None,
        model: str = GROK_DEFAULT_STT_MODEL,
        endpointing_ms: int = 400,
        vad_threshold: float = 0.5,
        interim_results: bool = True,
        **options: Any,
    ) -> _AsyncGrokSession:
        """Create a live async Grok STT WebSocket session (language hints are auto-detected)."""
        del language, options
        self._provider._require_provider()
        cfg, connect_timeout = _build_grok_session_config(
            self._provider,
            limits=self._limits,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
            timeout=timeout,
            endpointing_ms=endpointing_ms,
            vad_threshold=vad_threshold,
            model=model,
            interim_results=interim_results,
        )
        return _AsyncGrokSession(
            cfg,
            connect_timeout=connect_timeout,
            finish_timeout=min(connect_timeout, 2.5),
            ws_factory=getattr(self, "_ws_factory", None),
        )

    async def transcribe(
        self,
        audio: AudioSource,
        *,
        language: str | None = None,
        format: AudioFormat | str | None = None,
        sample_rate: int | None = None,
        channels: int | None = None,
        timeout: float | None = None,
        model: str = GROK_DEFAULT_STT_MODEL,
        endpointing_ms: int = 400,
        vad_threshold: float = 0.5,
        interim_results: bool = True,
        **options: Any,
    ) -> TranscriptionResult:
        """Transcribe WAV or PCM16 audio via Grok STT."""
        self._provider._require_provider()
        data, info = validate_audio_source(
            self._limits,
            audio,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
        )
        pcm, rate, ch = await async_prepare_pcm16(
            data, info, default_sample_rate=self._limits.default_sample_rate
        )
        sess = self.session(
            language=language,
            format=AudioFormat.PCM16,
            sample_rate=rate,
            channels=ch,
            timeout=timeout,
            model=model,
            endpointing_ms=endpointing_ms,
            vad_threshold=vad_threshold,
            interim_results=interim_results,
            **options,
        )
        sess._duration_seconds = info.duration_seconds
        chunk_size = max(3200, int(rate * 2 * 0.1))
        return await run_async_transcribe(sess, pcm, chunk_size=chunk_size)

    async def transcribe_stream(
        self,
        chunks: AsyncIterable[bytes] | Iterable[bytes],
        *,
        language: str | None = None,
        format: AudioFormat | str = AudioFormat.PCM16,
        sample_rate: int | None = None,
        channels: int = 1,
        timeout: float | None = None,
        model: str = GROK_DEFAULT_STT_MODEL,
        endpointing_ms: int = 400,
        vad_threshold: float = 0.5,
        interim_results: bool = True,
        **options: Any,
    ) -> AsyncIterator[TranscriptionEvent]:
        """Stream PCM16 audio chunks through Grok STT and yield incremental events."""
        sess = self.session(
            language=language,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
            timeout=timeout,
            model=model,
            endpointing_ms=endpointing_ms,
            vad_threshold=vad_threshold,
            interim_results=interim_results,
            **options,
        )
        async for event in stream_async_session(sess, chunks, chunk_size=4096):
            yield event


class GrokAudio(AudioCollection):
    """Grok blocking speech-to-text audio collection."""

    _limits = GROK_AUDIO_LIMITS

    def session(
        self,
        *,
        language: str | None = None,
        format: AudioFormat | str = AudioFormat.PCM16,
        sample_rate: int | None = None,
        channels: int = 1,
        timeout: float | None = None,
        model: str = GROK_DEFAULT_STT_MODEL,
        endpointing_ms: int = 400,
        vad_threshold: float = 0.5,
        interim_results: bool = True,
        **options: Any,
    ) -> _SyncGrokSession:
        """Create a live blocking Grok STT WebSocket session (language hints are auto-detected)."""
        del language, options
        self._provider._require_provider()
        cfg, connect_timeout = _build_grok_session_config(
            self._provider,
            limits=self._limits,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
            timeout=timeout,
            endpointing_ms=endpointing_ms,
            vad_threshold=vad_threshold,
            model=model,
            interim_results=interim_results,
        )
        return _SyncGrokSession(
            cfg,
            connect_timeout=connect_timeout,
            finish_timeout=min(connect_timeout, 2.5),
            ws_factory=getattr(self, "_ws_factory", None),
        )

    def transcribe(
        self,
        audio: AudioSource,
        *,
        language: str | None = None,
        format: AudioFormat | str | None = None,
        sample_rate: int | None = None,
        channels: int | None = None,
        timeout: float | None = None,
        model: str = GROK_DEFAULT_STT_MODEL,
        endpointing_ms: int = 400,
        vad_threshold: float = 0.5,
        interim_results: bool = True,
        **options: Any,
    ) -> TranscriptionResult:
        """Transcribe WAV or PCM16 audio via Grok STT."""
        self._provider._require_provider()
        data, info = validate_audio_source(
            self._limits,
            audio,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
        )
        pcm, rate, ch = prepare_pcm16(
            data, info, default_sample_rate=self._limits.default_sample_rate
        )
        sess = self.session(
            language=language,
            format=AudioFormat.PCM16,
            sample_rate=rate,
            channels=ch,
            timeout=timeout,
            model=model,
            endpointing_ms=endpointing_ms,
            vad_threshold=vad_threshold,
            interim_results=interim_results,
            **options,
        )
        sess._duration_seconds = info.duration_seconds
        chunk_size = max(3200, int(rate * 2 * 0.1))
        return run_sync_transcribe(sess, pcm, chunk_size=chunk_size)

    def transcribe_stream(
        self,
        chunks: Iterable[bytes],
        *,
        language: str | None = None,
        format: AudioFormat | str = AudioFormat.PCM16,
        sample_rate: int | None = None,
        channels: int = 1,
        timeout: float | None = None,
        model: str = GROK_DEFAULT_STT_MODEL,
        endpointing_ms: int = 400,
        vad_threshold: float = 0.5,
        interim_results: bool = True,
        **options: Any,
    ) -> Iterator[TranscriptionEvent]:
        """Stream PCM16 audio chunks through Grok STT and yield incremental events."""
        sess = self.session(
            language=language,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
            timeout=timeout,
            model=model,
            endpointing_ms=endpointing_ms,
            vad_threshold=vad_threshold,
            interim_results=interim_results,
            **options,
        )
        yield from stream_sync_session(sess, chunks, chunk_size=4096)


__all__ = [
    "GROK_AUDIO_LIMITS",
    "AsyncGrokAudio",
    "GrokAudio",
]
