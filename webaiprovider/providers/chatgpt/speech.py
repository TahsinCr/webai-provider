"""ChatGPT speech-to-text dictation WebSocket client and resource collections."""

from __future__ import annotations

import base64
import time
import uuid
from collections import OrderedDict
from collections.abc import AsyncIterable, AsyncIterator, Iterable, Iterator, Mapping
from dataclasses import dataclass
from typing import Any, Literal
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
    parse_json_ws_message,
    prepare_pcm16,
    validate_positive_finite,
)
from .constants import CHATGPT_ORIGIN

CHATGPT_DICTATION_HOST = "wss://chatgpt.com"
CHATGPT_MAX_BUFFER_BYTES = 4 * 1024 * 1024
CHATGPT_MAX_UTTERANCE_MS = 30_000
CHATGPT_SESSION_TTL_MS = 300_000

CHATGPT_AUDIO_LIMITS = AudioLimits(
    provider="chatgpt",
    supported_formats=frozenset({AudioFormat.PCM16, AudioFormat.WAV}),
    default_sample_rate=16000,
    default_channels=1,
    max_duration_seconds=300.0,
    max_bytes=CHATGPT_MAX_BUFFER_BYTES,
    max_utterance_seconds=30.0,
    silence_timeout_seconds=None,
    supports_language_hint=True,
    supports_live_stream=True,
    supports_conversation_context=True,
    requires_resampling=False,
)


@dataclass(slots=True)
class _UtteranceState:
    partial: str = ""
    final: str | None = None
    last_partial_rev: int = -1
    last_final_rev: int = -1


def _extract_chatgpt_dictation_auth(saved_headers: Mapping[str, str]) -> tuple[str, dict[str, str]]:
    auth_header = str(saved_headers.get("authorization") or "").strip()
    if auth_header.lower().startswith("bearer "):
        token = auth_header[7:].strip()
    else:
        token = auth_header
    if not token or any(ch in token for ch in ("\r", "\n", ",", " ")):
        raise AccountPaused("ChatGPT session access token is missing; verify the account")
    headers: dict[str, str] = {
        "Origin": CHATGPT_ORIGIN,
        "Referer": CHATGPT_ORIGIN + "/",
        "Sec-WebSocket-Protocol": f"chatgpt-dictation, openai-bearer.{token}",
    }
    cookie = saved_headers.get("cookie")
    if isinstance(cookie, str) and cookie.strip() and not any(ch in cookie for ch in "\r\n"):
        headers["Cookie"] = cookie.strip()
    ua = saved_headers.get("user-agent")
    if isinstance(ua, str) and ua.strip() and not any(ch in ua for ch in "\r\n"):
        headers["User-Agent"] = ua.strip()
    return token, headers


def _raise_chatgpt_dictation_error(payload: dict[str, Any]) -> None:
    err = payload.get("error")
    err_dict = err if isinstance(err, dict) else {}
    code = str(err_dict.get("code") or payload.get("code") or "").lower()
    msg = str(
        err_dict.get("message")
        or (err if isinstance(err, str) else "")
        or payload.get("message")
        or "ChatGPT dictation failed"
    )
    lowered = msg.lower()
    if (
        code in ("unauthorized", "invalid_token", "token_expired", "forbidden")
        or "unauthorized" in lowered
        or "authentication" in lowered
    ):
        raise AccountPaused("ChatGPT dictation session is not authenticated")
    if (
        "rate" in code
        or "cap" in code
        or "quota" in code
        or "rate limit" in lowered
        or "too many" in lowered
    ):
        raise RateLimited(provider="ChatGPT")
    raise TranscriptionError(
        msg,
        provider="chatgpt",
        code=code or None,
        fatal=bool(payload.get("fatal", True)),
    )


class _ChatGPTTranscriptMerger:
    """Revision-ordered utterance merger matching ChatGPT dictation semantics."""

    def __init__(self) -> None:
        self.utterances: OrderedDict[str, _UtteranceState] = OrderedDict()

    @property
    def current_text(self) -> str:
        parts: list[str] = []
        for utt in self.utterances.values():
            piece = (utt.final if utt.final is not None else utt.partial).strip()
            if piece:
                parts.append(piece)
        return " ".join(parts)

    def _entry(self, utterance_id: str) -> _UtteranceState:
        state = self.utterances.get(utterance_id)
        if state is None:
            state = _UtteranceState()
            self.utterances[utterance_id] = state
        return state

    def feed(self, message: str | bytes) -> tuple[list[TranscriptionEvent], bool]:
        payload = parse_json_ws_message(message)
        if payload is None:
            return [], False

        msg_type = str(payload.get("type") or "")
        utterance_id = payload.get("utterance_id")
        utt_key = str(utterance_id) if utterance_id is not None else "_default"
        rev_raw = payload.get("revision")
        revision = rev_raw if isinstance(rev_raw, int) and not isinstance(rev_raw, bool) else 0

        if msg_type == "session.started":
            return [
                TranscriptionEvent(type="session_started", text=self.current_text, raw=payload)
            ], False

        if msg_type in ("session.updated", "audio.frame_processed", "transcript.delta"):
            return [], False

        if msg_type == "speech.started":
            self._entry(utt_key)
            return [
                TranscriptionEvent(
                    type="speech_started",
                    text=self.current_text,
                    utterance_id=utt_key,
                    raw=payload,
                )
            ], False

        if msg_type == "speech.stopped":
            return [
                TranscriptionEvent(
                    type="speech_stopped",
                    text=self.current_text,
                    utterance_id=utt_key,
                    raw=payload,
                )
            ], False

        if msg_type == "transcript.segment":
            text = str(payload.get("text") or "").strip()
            entry = self._entry(utt_key)
            if entry.final is None and revision >= entry.last_partial_rev:
                entry.partial = text
                entry.last_partial_rev = revision
                return [
                    TranscriptionEvent(
                        type="partial",
                        text=self.current_text,
                        delta=text,
                        is_final=False,
                        utterance_id=utt_key,
                        revision=revision,
                        raw=payload,
                    )
                ], False
            return [], False

        if msg_type == "transcript.final":
            text = str(payload.get("text") or "").strip()
            entry = self._entry(utt_key)
            if revision >= entry.last_final_rev:
                entry.final = text
                entry.partial = ""
                entry.last_final_rev = revision
                return [
                    TranscriptionEvent(
                        type="final",
                        text=self.current_text,
                        delta=text,
                        is_final=True,
                        utterance_id=utt_key,
                        revision=revision,
                        raw=payload,
                    )
                ], False
            return [], False

        if msg_type == "session.stop_requested":
            reason = str(payload.get("reason") or "stop_requested")
            return [
                TranscriptionEvent(
                    type="warning",
                    text=self.current_text,
                    delta=reason,
                    raw=payload,
                )
            ], False

        if msg_type == "session.error":
            if payload.get("fatal") is False:
                err = payload.get("error")
                msg = err.get("message") if isinstance(err, dict) else str(err or "warning")
                return [
                    TranscriptionEvent(
                        type="warning",
                        text=self.current_text,
                        delta=str(msg),
                        raw=payload,
                    )
                ], False
            _raise_chatgpt_dictation_error(payload)

        if msg_type == "transcript.failed":
            _raise_chatgpt_dictation_error(payload)

        return [], False


class _ChatGPTSessionConfig:
    """Shared URL, headers, and session.start builder for ChatGPT dictation."""

    def __init__(
        self,
        provider: Any,
        *,
        sample_rate: int,
        channels: int,
        language: str | None,
        conversation_id: str | None,
        parent_message_id: str | None,
        vad_threshold: float,
        prefix_padding_ms: int,
        silence_duration_ms: int,
        transcript_delivery_mode: Literal["segment", "final_only"],
        use_v2_stream: bool,
    ) -> None:
        self.provider = provider
        self.sample_rate = sample_rate
        self.channels = channels
        self.language = language
        self.conversation_id = conversation_id
        self.parent_message_id = parent_message_id
        self.vad_threshold = vad_threshold
        self.prefix_padding_ms = prefix_padding_ms
        self.silence_duration_ms = silence_duration_ms
        self.transcript_delivery_mode = transcript_delivery_mode
        self.use_v2_stream = use_v2_stream
        self.session_uuid = str(uuid.uuid4())
        self.attempt_id = str(uuid.uuid4())
        self.headers: dict[str, str] = {}

    def apply_loaded_headers(self, saved_headers: Mapping[str, str]) -> None:
        _, self.headers = _extract_chatgpt_dictation_auth(saved_headers)

    def build_ws_spec(self) -> tuple[str, dict[str, str], dict[str, str]]:
        path = (
            "/backend-api/dictation/v2/stream"
            if self.use_v2_stream
            else "/backend-api/dictation/stream"
        )
        query = urlencode(
            {
                "client_type": "web",
                "dictation_surface": "composer",
                "dictation_attempt_id": self.attempt_id,
            }
        )
        return f"{CHATGPT_DICTATION_HOST}{path}?{query}", dict(self.headers), {}

    def start_payload(self) -> str:
        config: dict[str, Any] = {
            "input_audio_format": "pcm16",
            "sample_rate_hz": self.sample_rate,
            "num_channels": self.channels,
            "max_buffer_size_bytes": CHATGPT_MAX_BUFFER_BYTES,
            "max_utterance_duration_ms": CHATGPT_MAX_UTTERANCE_MS,
            "session_ttl_ms": CHATGPT_SESSION_TTL_MS,
            "provider_mode": "streaming_sse",
            "transcript_delivery_mode": self.transcript_delivery_mode,
            "vad": {
                "type": "server_vad",
                "threshold": self.vad_threshold,
                "prefix_padding_ms": self.prefix_padding_ms,
                "silence_duration_ms": self.silence_duration_ms,
            },
        }
        if isinstance(self.language, str) and self.language.strip():
            config["language"] = self.language.strip()

        body: dict[str, Any] = {
            "type": "session.start",
            "dictation_session_id": self.session_uuid,
            "attempt_id": self.attempt_id,
            "client_capabilities": ["server_stop_requested"],
            "config": config,
        }
        if isinstance(self.conversation_id, str) and self.conversation_id.strip():
            body["conversation_id"] = self.conversation_id.strip()
        if isinstance(self.parent_message_id, str) and self.parent_message_id.strip():
            body["parent_message_id"] = self.parent_message_id.strip()
        return json_dumps(body)


def _encode_audio_append(chunk: bytes) -> str:
    return json_dumps(
        {
            "type": "audio.append",
            "audio": base64.b64encode(chunk).decode("ascii"),
        }
    )


class _ChatGPTSessionMixin:
    """Shared WS spec and merger hooks for async and blocking ChatGPT sessions."""

    _cfg: _ChatGPTSessionConfig
    _merger: _ChatGPTTranscriptMerger
    _metadata: dict[str, Any]

    def _init_chatgpt_state(self, config: _ChatGPTSessionConfig) -> None:
        self._cfg = config
        self._merger = _ChatGPTTranscriptMerger()
        self._metadata = {
            "dictation_session_id": config.session_uuid,
            "sample_rate": config.sample_rate,
            "delivery_mode": config.transcript_delivery_mode,
        }

    def _build_ws_spec(
        self, *, fallback: bool = False
    ) -> tuple[str, dict[str, str], dict[str, str]]:
        del fallback
        return self._cfg.build_ws_spec()

    def _process_ws_message(self, message: str | bytes) -> tuple[list[TranscriptionEvent], bool]:
        return self._merger.feed(message)

    def _current_text(self) -> str:
        return self._merger.current_text


class _AsyncChatGPTSession(_ChatGPTSessionMixin, BaseAsyncWSTranscriptionSession):
    def __init__(
        self,
        config: _ChatGPTSessionConfig,
        *,
        connect_timeout: float,
        finish_timeout: float,
        ws_factory: Any = None,
    ) -> None:
        super().__init__(
            provider_name="chatgpt",
            language=config.language,
            connect_timeout=connect_timeout,
            finish_timeout=finish_timeout,
            ws_factory=ws_factory,
        )
        self._init_chatgpt_state(config)

    async def _prepare_auth(self) -> None:
        _, saved_headers = await self._cfg.provider.session_state.load_async()
        self._cfg.apply_loaded_headers(saved_headers)

    async def _on_connected(self, handle: AsyncWebSocketHandle) -> None:
        await handle.send_text(self._cfg.start_payload())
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

    async def _send_audio_frame(self, handle: AsyncWebSocketHandle, chunk: bytes) -> None:
        await handle.send_text(_encode_audio_append(chunk))

    async def _send_finish(self, handle: AsyncWebSocketHandle) -> None:
        await handle.send_text(json_dumps({"type": "session.close"}))


class _SyncChatGPTSession(_ChatGPTSessionMixin, BaseSyncWSTranscriptionSession):
    def __init__(
        self,
        config: _ChatGPTSessionConfig,
        *,
        connect_timeout: float,
        finish_timeout: float,
        ws_factory: Any = None,
    ) -> None:
        super().__init__(
            provider_name="chatgpt",
            language=config.language,
            connect_timeout=connect_timeout,
            finish_timeout=finish_timeout,
            ws_factory=ws_factory,
        )
        self._init_chatgpt_state(config)

    def _prepare_auth(self) -> None:
        _, saved_headers = self._cfg.provider.session_state.load()
        self._cfg.apply_loaded_headers(saved_headers)

    def _on_connected(self, handle: SyncWebSocketHandle) -> None:
        handle.send_text(self._cfg.start_payload())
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

    def _send_audio_frame(self, handle: SyncWebSocketHandle, chunk: bytes) -> None:
        handle.send_text(_encode_audio_append(chunk))

    def _send_finish(self, handle: SyncWebSocketHandle) -> None:
        handle.send_text(json_dumps({"type": "session.close"}))


def _build_chatgpt_session_config(
    provider: Any,
    *,
    limits: AudioLimits,
    language: str | None,
    format: AudioFormat | str,
    sample_rate: int | None,
    channels: int,
    timeout: float | None,
    conversation_id: str | None,
    parent_message_id: str | None,
    vad_threshold: float,
    prefix_padding_ms: int,
    silence_duration_ms: int,
    transcript_delivery_mode: Literal["segment", "final_only"],
    use_v2_stream: bool,
) -> _ChatGPTSessionConfig:
    _, rate, ch = validate_stream_parameters(
        limits, format=format, sample_rate=sample_rate, channels=channels, timeout=timeout
    )
    validate_positive_finite(
        vad_threshold, "vad_threshold", min_value=0.0, max_value=1.0, allow_min=True
    )
    if (
        isinstance(prefix_padding_ms, bool)
        or not isinstance(prefix_padding_ms, int)
        or prefix_padding_ms < 0
    ):
        raise AudioValidationError("prefix_padding_ms must be a non-negative integer")
    if (
        isinstance(silence_duration_ms, bool)
        or not isinstance(silence_duration_ms, int)
        or silence_duration_ms < 0
    ):
        raise AudioValidationError("silence_duration_ms must be a non-negative integer")
    if transcript_delivery_mode not in ("segment", "final_only"):
        raise AudioValidationError("transcript_delivery_mode must be 'segment' or 'final_only'")
    return _ChatGPTSessionConfig(
        provider,
        sample_rate=rate,
        channels=ch,
        language=language,
        conversation_id=conversation_id,
        parent_message_id=parent_message_id,
        vad_threshold=vad_threshold,
        prefix_padding_ms=prefix_padding_ms,
        silence_duration_ms=silence_duration_ms,
        transcript_delivery_mode=transcript_delivery_mode,
        use_v2_stream=use_v2_stream,
    )


class AsyncChatGPTAudio(AsyncAudioCollection):
    """ChatGPT async dictation speech-to-text audio collection."""

    _limits = CHATGPT_AUDIO_LIMITS

    def session(
        self,
        *,
        language: str | None = None,
        format: AudioFormat | str = AudioFormat.PCM16,
        sample_rate: int | None = None,
        channels: int = 1,
        timeout: float | None = None,
        conversation_id: str | None = None,
        parent_message_id: str | None = None,
        vad_threshold: float = 0.5,
        prefix_padding_ms: int = 300,
        silence_duration_ms: int = 500,
        transcript_delivery_mode: Literal["segment", "final_only"] = "segment",
        use_v2_stream: bool = False,
        **options: Any,
    ) -> _AsyncChatGPTSession:
        """Create a live async ChatGPT dictation WebSocket session."""
        del options
        self._provider._require_provider()
        cfg = _build_chatgpt_session_config(
            self._provider,
            limits=self._limits,
            language=language,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
            timeout=timeout,
            conversation_id=conversation_id,
            parent_message_id=parent_message_id,
            vad_threshold=vad_threshold,
            prefix_padding_ms=prefix_padding_ms,
            silence_duration_ms=silence_duration_ms,
            transcript_delivery_mode=transcript_delivery_mode,
            use_v2_stream=use_v2_stream,
        )
        connect_timeout = 10.0 if timeout is None else timeout
        return _AsyncChatGPTSession(
            cfg,
            connect_timeout=connect_timeout,
            finish_timeout=8.0,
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
        conversation_id: str | None = None,
        parent_message_id: str | None = None,
        vad_threshold: float = 0.5,
        prefix_padding_ms: int = 300,
        silence_duration_ms: int = 500,
        transcript_delivery_mode: Literal["segment", "final_only"] = "segment",
        use_v2_stream: bool = False,
        **options: Any,
    ) -> TranscriptionResult:
        """Transcribe WAV or PCM16 audio via ChatGPT dictation."""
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
        if len(pcm) > CHATGPT_MAX_BUFFER_BYTES:
            raise AudioValidationError(
                f"Prepared PCM16 audio ({len(pcm)} bytes) exceeds ChatGPT 4 MiB limit"
            )
        sess = self.session(
            language=language,
            format=AudioFormat.PCM16,
            sample_rate=rate,
            channels=ch,
            timeout=timeout,
            conversation_id=conversation_id,
            parent_message_id=parent_message_id,
            vad_threshold=vad_threshold,
            prefix_padding_ms=prefix_padding_ms,
            silence_duration_ms=silence_duration_ms,
            transcript_delivery_mode=transcript_delivery_mode,
            use_v2_stream=use_v2_stream,
            **options,
        )
        sess._duration_seconds = info.duration_seconds
        return await run_async_transcribe(sess, pcm, chunk_size=4096)

    async def transcribe_stream(
        self,
        chunks: AsyncIterable[bytes] | Iterable[bytes],
        *,
        language: str | None = None,
        format: AudioFormat | str = AudioFormat.PCM16,
        sample_rate: int | None = None,
        channels: int = 1,
        timeout: float | None = None,
        conversation_id: str | None = None,
        parent_message_id: str | None = None,
        vad_threshold: float = 0.5,
        prefix_padding_ms: int = 300,
        silence_duration_ms: int = 500,
        transcript_delivery_mode: Literal["segment", "final_only"] = "segment",
        use_v2_stream: bool = False,
        **options: Any,
    ) -> AsyncIterator[TranscriptionEvent]:
        """Stream PCM16 audio chunks through ChatGPT dictation and yield incremental events."""
        sess = self.session(
            language=language,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
            timeout=timeout,
            conversation_id=conversation_id,
            parent_message_id=parent_message_id,
            vad_threshold=vad_threshold,
            prefix_padding_ms=prefix_padding_ms,
            silence_duration_ms=silence_duration_ms,
            transcript_delivery_mode=transcript_delivery_mode,
            use_v2_stream=use_v2_stream,
            **options,
        )
        async for event in stream_async_session(sess, chunks, chunk_size=4096):
            yield event


class ChatGPTAudio(AudioCollection):
    """ChatGPT blocking dictation speech-to-text audio collection."""

    _limits = CHATGPT_AUDIO_LIMITS

    def session(
        self,
        *,
        language: str | None = None,
        format: AudioFormat | str = AudioFormat.PCM16,
        sample_rate: int | None = None,
        channels: int = 1,
        timeout: float | None = None,
        conversation_id: str | None = None,
        parent_message_id: str | None = None,
        vad_threshold: float = 0.5,
        prefix_padding_ms: int = 300,
        silence_duration_ms: int = 500,
        transcript_delivery_mode: Literal["segment", "final_only"] = "segment",
        use_v2_stream: bool = False,
        **options: Any,
    ) -> _SyncChatGPTSession:
        """Create a live blocking ChatGPT dictation WebSocket session."""
        del options
        self._provider._require_provider()
        cfg = _build_chatgpt_session_config(
            self._provider,
            limits=self._limits,
            language=language,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
            timeout=timeout,
            conversation_id=conversation_id,
            parent_message_id=parent_message_id,
            vad_threshold=vad_threshold,
            prefix_padding_ms=prefix_padding_ms,
            silence_duration_ms=silence_duration_ms,
            transcript_delivery_mode=transcript_delivery_mode,
            use_v2_stream=use_v2_stream,
        )
        connect_timeout = 10.0 if timeout is None else timeout
        return _SyncChatGPTSession(
            cfg,
            connect_timeout=connect_timeout,
            finish_timeout=8.0,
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
        conversation_id: str | None = None,
        parent_message_id: str | None = None,
        vad_threshold: float = 0.5,
        prefix_padding_ms: int = 300,
        silence_duration_ms: int = 500,
        transcript_delivery_mode: Literal["segment", "final_only"] = "segment",
        use_v2_stream: bool = False,
        **options: Any,
    ) -> TranscriptionResult:
        """Transcribe WAV or PCM16 audio via ChatGPT dictation."""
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
        if len(pcm) > CHATGPT_MAX_BUFFER_BYTES:
            raise AudioValidationError(
                f"Prepared PCM16 audio ({len(pcm)} bytes) exceeds ChatGPT 4 MiB limit"
            )
        sess = self.session(
            language=language,
            format=AudioFormat.PCM16,
            sample_rate=rate,
            channels=ch,
            timeout=timeout,
            conversation_id=conversation_id,
            parent_message_id=parent_message_id,
            vad_threshold=vad_threshold,
            prefix_padding_ms=prefix_padding_ms,
            silence_duration_ms=silence_duration_ms,
            transcript_delivery_mode=transcript_delivery_mode,
            use_v2_stream=use_v2_stream,
            **options,
        )
        sess._duration_seconds = info.duration_seconds
        return run_sync_transcribe(sess, pcm, chunk_size=4096)

    def transcribe_stream(
        self,
        chunks: Iterable[bytes],
        *,
        language: str | None = None,
        format: AudioFormat | str = AudioFormat.PCM16,
        sample_rate: int | None = None,
        channels: int = 1,
        timeout: float | None = None,
        conversation_id: str | None = None,
        parent_message_id: str | None = None,
        vad_threshold: float = 0.5,
        prefix_padding_ms: int = 300,
        silence_duration_ms: int = 500,
        transcript_delivery_mode: Literal["segment", "final_only"] = "segment",
        use_v2_stream: bool = False,
        **options: Any,
    ) -> Iterator[TranscriptionEvent]:
        """Stream PCM16 audio chunks through ChatGPT dictation and yield incremental events."""
        sess = self.session(
            language=language,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
            timeout=timeout,
            conversation_id=conversation_id,
            parent_message_id=parent_message_id,
            vad_threshold=vad_threshold,
            prefix_padding_ms=prefix_padding_ms,
            silence_duration_ms=silence_duration_ms,
            transcript_delivery_mode=transcript_delivery_mode,
            use_v2_stream=use_v2_stream,
            **options,
        )
        yield from stream_sync_session(sess, chunks, chunk_size=4096)


__all__ = [
    "CHATGPT_AUDIO_LIMITS",
    "AsyncChatGPTAudio",
    "ChatGPTAudio",
]
