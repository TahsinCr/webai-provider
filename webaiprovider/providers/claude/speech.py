"""Claude speech-to-text streaming WebSocket client and resource collections."""

from __future__ import annotations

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
)
from ...transport.audio import (
    AsyncWebSocketHandle,
    SyncWebSocketHandle,
    async_prepare_pcm16,
    async_read_account_cookies,
    parse_json_ws_message,
    prepare_pcm16,
    read_account_cookies,
)
from .base import ORIGIN as CLAUDE_ORIGIN

CLAUDE_STT_URL = "wss://claude.ai/api/ws/speech_to_text/voice_stream"
CLAUDE_DEFAULT_STT_PROVIDER = "deepgram-nova3"
CLAUDE_BACKEND_REFUSED_CLOSE_CODE = 4421

CLAUDE_AUDIO_LIMITS = AudioLimits(
    provider="claude",
    supported_formats=frozenset({AudioFormat.PCM16, AudioFormat.WAV, AudioFormat.OPUS}),
    default_sample_rate=16000,
    default_channels=1,
    max_duration_seconds=600.0,
    max_bytes=None,
    max_utterance_seconds=None,
    silence_timeout_seconds=None,
    supports_language_hint=True,
    supports_live_stream=True,
    supports_conversation_context=True,
    requires_resampling=False,
)


def _extract_claude_text(payload: dict[str, Any]) -> str:
    for key in ("text", "transcript", "utterance", "data"):
        val = payload.get(key)
        if isinstance(val, str) and val.strip():
            return val.strip()
    channel = payload.get("channel")
    if isinstance(channel, dict):
        alts = channel.get("alternatives")
        if isinstance(alts, list) and alts and isinstance(alts[0], dict):
            alt_text = alts[0].get("transcript") or alts[0].get("text")
            if isinstance(alt_text, str):
                return alt_text.strip()
    return ""


def _raise_claude_stt_error(payload: dict[str, Any]) -> None:
    raw_err = payload.get("error")
    err_obj: dict[str, Any] = raw_err if isinstance(raw_err, dict) else {}
    raw_details = err_obj.get("details")
    details: dict[str, Any] = raw_details if isinstance(raw_details, dict) else {}
    code = str(
        payload.get("error_code")
        or details.get("error_code")
        or err_obj.get("type")
        or err_obj.get("code")
        or payload.get("code")
        or ""
    ).lower()
    msg = str(
        payload.get("message")
        or err_obj.get("message")
        or (raw_err if isinstance(raw_err, str) else "")
        or "Claude speech-to-text failed"
    )
    lowered = msg.lower()
    if (
        code in ("authentication_error", "unauthorized", "unauthenticated", "permission_error")
        or "auth" in lowered
        or "session" in lowered
    ):
        raise AccountPaused("Claude speech session is not authenticated")
    if "rate" in code or "overload" in code or "limit" in lowered or "too many" in lowered:
        raise RateLimited(provider="Claude")
    raise TranscriptionError(msg, provider="claude", code=code or None)


class _ClaudeTranscriptMerger:
    """Shared transcript state machine for Claude STT WebSocket events."""

    def __init__(self) -> None:
        self.finalized: list[str] = []
        self.interim = ""
        self.received_transcript = False

    @property
    def current_text(self) -> str:
        parts = list(self.finalized)
        if self.interim:
            parts.append(self.interim)
        return " ".join(parts)

    def feed(self, message: str | bytes) -> tuple[list[TranscriptionEvent], bool]:
        payload = parse_json_ws_message(message)
        if payload is None:
            return [], False

        msg_type = str(payload.get("type") or "")
        if msg_type == "KeepAliveAck":
            return [], False

        if msg_type == "TranscriptInterim":
            self.received_transcript = True
            text = _extract_claude_text(payload)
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

        if msg_type == "TranscriptText":
            self.received_transcript = True
            text = _extract_claude_text(payload)
            is_cumulative_snapshot = (
                "data" in payload
                and "text" not in payload
                and "transcript" not in payload
                and "utterance" not in payload
            )
            if text:
                if is_cumulative_snapshot:
                    self.interim = text
                else:
                    self.finalized.append(text)
                    self.interim = ""
            else:
                self.interim = ""
            return [
                TranscriptionEvent(
                    type="partial" if (text and is_cumulative_snapshot) else "final",
                    text=self.current_text,
                    delta=text,
                    is_final=not (text and is_cumulative_snapshot),
                    raw=payload,
                )
            ], False

        if msg_type == "TranscriptEndpoint":
            self.received_transcript = True
            committed = self.interim.strip()
            if committed:
                self.finalized.append(committed)
                self.interim = ""
                return [
                    TranscriptionEvent(
                        type="final",
                        text=self.current_text,
                        delta=committed,
                        is_final=True,
                        raw=payload,
                    ),
                    TranscriptionEvent(
                        type="speech_stopped",
                        text=self.current_text,
                        raw=payload,
                    ),
                ], False
            return [
                TranscriptionEvent(
                    type="speech_stopped",
                    text=self.current_text,
                    raw=payload,
                )
            ], False

        if msg_type == "TranscriptStreamEnd":
            if self.interim.strip():
                self.finalized.append(self.interim.strip())
                self.interim = ""
            return [
                TranscriptionEvent(
                    type="done",
                    text=self.current_text,
                    is_final=True,
                    raw=payload,
                )
            ], True

        if msg_type in ("TranscriptError", "error") or "error" in payload:
            _raise_claude_stt_error(payload)

        return [], False


class _ClaudeSessionConfig:
    """Shared URL, query params, and cookies logic for sync & async Claude STT sessions."""

    def __init__(
        self,
        provider: Any,
        *,
        encoding: str,
        sample_rate: int,
        channels: int,
        language: str,
        endpointing_ms: int,
        utterance_end_ms: int,
        stt_provider: str,
        conversation_id: str | None,
        organization_uuid: str | None,
        use_conversation_engine: bool,
    ) -> None:
        self.provider = provider
        self.encoding = encoding
        self.sample_rate = sample_rate
        self.channels = channels
        self.language = language
        self.endpointing_ms = endpointing_ms
        self.utterance_end_ms = utterance_end_ms
        self.stt_provider = stt_provider
        self.conversation_id = conversation_id
        self.organization_uuid = organization_uuid
        self.use_conversation_engine = use_conversation_engine
        self.cookies: dict[str, str] = {}

    def build_ws_spec(
        self, *, fallback: bool = False
    ) -> tuple[str, dict[str, str], dict[str, str]]:
        org = self.organization_uuid or getattr(
            getattr(self.provider, "client", None), "organization", None
        )
        params: dict[str, str] = {
            "encoding": self.encoding,
            "sample_rate": str(self.sample_rate),
            "channels": str(self.channels),
            "endpointing_ms": str(self.endpointing_ms),
            "utterance_end_ms": str(self.utterance_end_ms),
            "language": self.language,
            "use_conversation_engine": "true" if self.use_conversation_engine else "false",
            "stt_provider": self.stt_provider,
            "keepalive_ack": "true",
            "client_platform": "web_claude_ai",
        }
        if isinstance(org, str) and org.strip():
            params["organization_uuid"] = org.strip()
        if isinstance(self.conversation_id, str) and self.conversation_id.strip():
            params["conversation_uuid"] = self.conversation_id.strip()
        if not fallback:
            params["speech_backend"] = "claudeai-speech"
        headers = {
            "Origin": CLAUDE_ORIGIN,
            "Referer": CLAUDE_ORIGIN + "/",
        }
        return f"{CLAUDE_STT_URL}?{urlencode(params)}", headers, self.cookies


class _ClaudeSessionMixin:
    """Shared WS config, 4421 redial check, and merger hooks for Claude STT sessions."""

    _cfg: _ClaudeSessionConfig
    _merger: _ClaudeTranscriptMerger
    _metadata: dict[str, Any]
    _replay_enabled: bool
    _redialed: bool

    def _init_claude_state(self, config: _ClaudeSessionConfig) -> None:
        self._cfg = config
        self._merger = _ClaudeTranscriptMerger()
        self._replay_enabled = True
        self._metadata = {
            "stt_provider": config.stt_provider,
            "encoding": config.encoding,
            "sample_rate": config.sample_rate,
        }

    def _credential_store(self) -> Any:
        return (
            getattr(self._cfg.provider, "credential_file", None)
            or self._cfg.provider.account.store()
        )

    def _build_ws_spec(
        self, *, fallback: bool = False
    ) -> tuple[str, dict[str, str], dict[str, str]]:
        return self._cfg.build_ws_spec(fallback=fallback)

    def _should_retry_close(self, code: int | None) -> bool:
        return code == CLAUDE_BACKEND_REFUSED_CLOSE_CODE and not self._merger.received_transcript

    def _process_ws_message(self, message: str | bytes) -> tuple[list[TranscriptionEvent], bool]:
        events, terminal = self._merger.feed(message)
        if self._merger.received_transcript:
            self._disable_replay()  # type: ignore[attr-defined]
        return events, terminal

    def _current_text(self) -> str:
        return self._merger.current_text


class _AsyncClaudeSession(_ClaudeSessionMixin, BaseAsyncWSTranscriptionSession):
    def __init__(
        self,
        config: _ClaudeSessionConfig,
        *,
        language: str,
        connect_timeout: float,
        finish_timeout: float,
        ws_factory: Any = None,
    ) -> None:
        super().__init__(
            provider_name="claude",
            language=language,
            connect_timeout=connect_timeout,
            finish_timeout=finish_timeout,
            keepalive_interval=4.0,
            ws_factory=ws_factory,
        )
        self._init_claude_state(config)

    async def _prepare_auth(self) -> None:
        self._cfg.cookies = await async_read_account_cookies(
            self._credential_store(), provider_name="Claude"
        )

    async def _on_connected(self, handle: AsyncWebSocketHandle) -> None:
        del handle
        if not self._redialed:
            self._push_event(
                TranscriptionEvent(
                    type="session_started",
                    text=self._merger.current_text,
                )
            )

    async def _send_keepalive(self, handle: AsyncWebSocketHandle) -> None:
        await handle.send_text(json_dumps({"type": "KeepAlive"}))

    async def _send_finish(self, handle: AsyncWebSocketHandle) -> None:
        await handle.send_text(json_dumps({"type": "CloseStream"}))


class _SyncClaudeSession(_ClaudeSessionMixin, BaseSyncWSTranscriptionSession):
    def __init__(
        self,
        config: _ClaudeSessionConfig,
        *,
        language: str,
        connect_timeout: float,
        finish_timeout: float,
        ws_factory: Any = None,
    ) -> None:
        super().__init__(
            provider_name="claude",
            language=language,
            connect_timeout=connect_timeout,
            finish_timeout=finish_timeout,
            keepalive_interval=4.0,
            ws_factory=ws_factory,
        )
        self._init_claude_state(config)

    def _prepare_auth(self) -> None:
        self._cfg.cookies = read_account_cookies(self._credential_store(), provider_name="Claude")

    def _on_connected(self, handle: SyncWebSocketHandle) -> None:
        del handle
        if not self._redialed:
            self._push_event(
                TranscriptionEvent(
                    type="session_started",
                    text=self._merger.current_text,
                )
            )

    def _send_keepalive(self, handle: SyncWebSocketHandle) -> None:
        handle.send_text(json_dumps({"type": "KeepAlive"}))

    def _send_finish(self, handle: SyncWebSocketHandle) -> None:
        handle.send_text(json_dumps({"type": "CloseStream"}))


def _build_claude_session_config(
    provider: Any,
    *,
    limits: AudioLimits,
    language: str | None,
    format: AudioFormat | str,
    sample_rate: int | None,
    channels: int,
    timeout: float | None,
    endpointing_ms: int,
    utterance_end_ms: int,
    stt_provider: str,
    conversation_id: str | None,
    organization_uuid: str | None,
    use_conversation_engine: bool,
) -> tuple[_ClaudeSessionConfig, str]:
    parsed_fmt, rate, ch = validate_stream_parameters(
        limits, format=format, sample_rate=sample_rate, channels=channels, timeout=timeout
    )
    if (
        isinstance(endpointing_ms, bool)
        or not isinstance(endpointing_ms, int)
        or endpointing_ms < 0
    ):
        raise AudioValidationError("endpointing_ms must be a non-negative integer")
    if (
        isinstance(utterance_end_ms, bool)
        or not isinstance(utterance_end_ms, int)
        or utterance_end_ms < 0
    ):
        raise AudioValidationError("utterance_end_ms must be a non-negative integer")
    if not isinstance(stt_provider, str) or not stt_provider.strip():
        raise AudioValidationError("stt_provider must be a non-empty string")
    encoding = "opus" if parsed_fmt is AudioFormat.OPUS else "linear16"
    resolved_lang = (language or "en").strip() or "en"
    return (
        _ClaudeSessionConfig(
            provider,
            encoding=encoding,
            sample_rate=rate,
            channels=ch,
            language=resolved_lang,
            endpointing_ms=endpointing_ms,
            utterance_end_ms=utterance_end_ms,
            stt_provider=stt_provider.strip(),
            conversation_id=conversation_id,
            organization_uuid=organization_uuid,
            use_conversation_engine=use_conversation_engine,
        ),
        resolved_lang,
    )


def _prepare_claude_payload(
    limits: AudioLimits,
    audio: AudioSource,
    *,
    format: AudioFormat | str | None,
    sample_rate: int | None,
    channels: int | None,
) -> tuple[bytes, int, int, AudioFormat, float | None]:
    data, info = validate_audio_source(
        limits,
        audio,
        format=format,
        sample_rate=sample_rate,
        channels=channels,
    )
    if info.format is AudioFormat.OPUS:
        return (
            data,
            info.sample_rate or 48000,
            info.channels or 1,
            AudioFormat.OPUS,
            info.duration_seconds,
        )
    pcm, rate, ch = prepare_pcm16(data, info, default_sample_rate=limits.default_sample_rate)
    return pcm, rate, ch, AudioFormat.PCM16, info.duration_seconds


async def _async_prepare_claude_payload(
    limits: AudioLimits,
    audio: AudioSource,
    *,
    format: AudioFormat | str | None,
    sample_rate: int | None,
    channels: int | None,
) -> tuple[bytes, int, int, AudioFormat, float | None]:
    data, info = validate_audio_source(
        limits,
        audio,
        format=format,
        sample_rate=sample_rate,
        channels=channels,
    )
    if info.format is AudioFormat.OPUS:
        return (
            data,
            info.sample_rate or 48000,
            info.channels or 1,
            AudioFormat.OPUS,
            info.duration_seconds,
        )
    pcm, rate, ch = await async_prepare_pcm16(
        data, info, default_sample_rate=limits.default_sample_rate
    )
    return pcm, rate, ch, AudioFormat.PCM16, info.duration_seconds


class AsyncClaudeAudio(AsyncAudioCollection):
    """Claude async speech-to-text audio collection."""

    _limits = CLAUDE_AUDIO_LIMITS

    def session(
        self,
        *,
        language: str | None = None,
        format: AudioFormat | str = AudioFormat.PCM16,
        sample_rate: int | None = None,
        channels: int = 1,
        timeout: float | None = None,
        endpointing_ms: int = 300,
        utterance_end_ms: int = 1000,
        stt_provider: str = CLAUDE_DEFAULT_STT_PROVIDER,
        conversation_id: str | None = None,
        organization_uuid: str | None = None,
        use_conversation_engine: bool = True,
        **options: Any,
    ) -> _AsyncClaudeSession:
        """Create a live async Claude STT WebSocket session."""
        del options
        self._provider._require_provider()
        cfg, resolved_lang = _build_claude_session_config(
            self._provider,
            limits=self._limits,
            language=language,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
            timeout=timeout,
            endpointing_ms=endpointing_ms,
            utterance_end_ms=utterance_end_ms,
            stt_provider=stt_provider,
            conversation_id=conversation_id,
            organization_uuid=organization_uuid,
            use_conversation_engine=use_conversation_engine,
        )
        connect_timeout = 20.0 if timeout is None else timeout
        return _AsyncClaudeSession(
            cfg,
            language=resolved_lang,
            connect_timeout=connect_timeout,
            finish_timeout=min(connect_timeout, 20.0),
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
        endpointing_ms: int = 300,
        utterance_end_ms: int = 1000,
        stt_provider: str = CLAUDE_DEFAULT_STT_PROVIDER,
        conversation_id: str | None = None,
        organization_uuid: str | None = None,
        use_conversation_engine: bool = True,
        **options: Any,
    ) -> TranscriptionResult:
        """Transcribe WAV, PCM16, or Opus audio via Claude speech-to-text."""
        self._provider._require_provider()
        payload, rate, ch, session_fmt, duration = await _async_prepare_claude_payload(
            self._limits,
            audio,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
        )
        sess = self.session(
            language=language,
            format=session_fmt,
            sample_rate=rate,
            channels=ch,
            timeout=timeout,
            endpointing_ms=endpointing_ms,
            utterance_end_ms=utterance_end_ms,
            stt_provider=stt_provider,
            conversation_id=conversation_id,
            organization_uuid=organization_uuid,
            use_conversation_engine=use_conversation_engine,
            **options,
        )
        sess._duration_seconds = duration
        return await run_async_transcribe(sess, payload, chunk_size=4096)

    async def transcribe_stream(
        self,
        chunks: AsyncIterable[bytes] | Iterable[bytes],
        *,
        language: str | None = None,
        format: AudioFormat | str = AudioFormat.PCM16,
        sample_rate: int | None = None,
        channels: int = 1,
        timeout: float | None = None,
        endpointing_ms: int = 300,
        utterance_end_ms: int = 1000,
        stt_provider: str = CLAUDE_DEFAULT_STT_PROVIDER,
        conversation_id: str | None = None,
        organization_uuid: str | None = None,
        use_conversation_engine: bool = True,
        **options: Any,
    ) -> AsyncIterator[TranscriptionEvent]:
        """Stream audio chunks through Claude STT and yield incremental events."""
        sess = self.session(
            language=language,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
            timeout=timeout,
            endpointing_ms=endpointing_ms,
            utterance_end_ms=utterance_end_ms,
            stt_provider=stt_provider,
            conversation_id=conversation_id,
            organization_uuid=organization_uuid,
            use_conversation_engine=use_conversation_engine,
            **options,
        )
        async for event in stream_async_session(sess, chunks, chunk_size=4096):
            yield event


class ClaudeAudio(AudioCollection):
    """Claude blocking speech-to-text audio collection."""

    _limits = CLAUDE_AUDIO_LIMITS

    def session(
        self,
        *,
        language: str | None = None,
        format: AudioFormat | str = AudioFormat.PCM16,
        sample_rate: int | None = None,
        channels: int = 1,
        timeout: float | None = None,
        endpointing_ms: int = 300,
        utterance_end_ms: int = 1000,
        stt_provider: str = CLAUDE_DEFAULT_STT_PROVIDER,
        conversation_id: str | None = None,
        organization_uuid: str | None = None,
        use_conversation_engine: bool = True,
        **options: Any,
    ) -> _SyncClaudeSession:
        """Create a live blocking Claude STT WebSocket session."""
        del options
        self._provider._require_provider()
        cfg, resolved_lang = _build_claude_session_config(
            self._provider,
            limits=self._limits,
            language=language,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
            timeout=timeout,
            endpointing_ms=endpointing_ms,
            utterance_end_ms=utterance_end_ms,
            stt_provider=stt_provider,
            conversation_id=conversation_id,
            organization_uuid=organization_uuid,
            use_conversation_engine=use_conversation_engine,
        )
        connect_timeout = 20.0 if timeout is None else timeout
        return _SyncClaudeSession(
            cfg,
            language=resolved_lang,
            connect_timeout=connect_timeout,
            finish_timeout=min(connect_timeout, 20.0),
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
        endpointing_ms: int = 300,
        utterance_end_ms: int = 1000,
        stt_provider: str = CLAUDE_DEFAULT_STT_PROVIDER,
        conversation_id: str | None = None,
        organization_uuid: str | None = None,
        use_conversation_engine: bool = True,
        **options: Any,
    ) -> TranscriptionResult:
        """Transcribe WAV, PCM16, or Opus audio via Claude speech-to-text."""
        self._provider._require_provider()
        payload, rate, ch, session_fmt, duration = _prepare_claude_payload(
            self._limits,
            audio,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
        )
        sess = self.session(
            language=language,
            format=session_fmt,
            sample_rate=rate,
            channels=ch,
            timeout=timeout,
            endpointing_ms=endpointing_ms,
            utterance_end_ms=utterance_end_ms,
            stt_provider=stt_provider,
            conversation_id=conversation_id,
            organization_uuid=organization_uuid,
            use_conversation_engine=use_conversation_engine,
            **options,
        )
        sess._duration_seconds = duration
        return run_sync_transcribe(sess, payload, chunk_size=4096)

    def transcribe_stream(
        self,
        chunks: Iterable[bytes],
        *,
        language: str | None = None,
        format: AudioFormat | str = AudioFormat.PCM16,
        sample_rate: int | None = None,
        channels: int = 1,
        timeout: float | None = None,
        endpointing_ms: int = 300,
        utterance_end_ms: int = 1000,
        stt_provider: str = CLAUDE_DEFAULT_STT_PROVIDER,
        conversation_id: str | None = None,
        organization_uuid: str | None = None,
        use_conversation_engine: bool = True,
        **options: Any,
    ) -> Iterator[TranscriptionEvent]:
        """Stream audio chunks through Claude STT and yield incremental events."""
        sess = self.session(
            language=language,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
            timeout=timeout,
            endpointing_ms=endpointing_ms,
            utterance_end_ms=utterance_end_ms,
            stt_provider=stt_provider,
            conversation_id=conversation_id,
            organization_uuid=organization_uuid,
            use_conversation_engine=use_conversation_engine,
            **options,
        )
        yield from stream_sync_session(sess, chunks, chunk_size=4096)


__all__ = [
    "CLAUDE_AUDIO_LIMITS",
    "AsyncClaudeAudio",
    "ClaudeAudio",
]
