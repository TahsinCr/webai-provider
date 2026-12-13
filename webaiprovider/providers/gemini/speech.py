"""Gemini WebChannel v8 / S3 protobuf speech-to-text client and resource collections."""

from __future__ import annotations

import asyncio
import base64
import contextlib
import hashlib
import random
import string
import struct
import threading
import time
from collections.abc import AsyncIterable, AsyncIterator, Callable, Iterable, Iterator, Mapping
from dataclasses import dataclass
from typing import Any
from urllib.parse import urlencode, urlsplit

from ...core.json import json_loads
from ...errors import AccountPaused, AudioValidationError, RateLimited, TranscriptionError
from ...resources.audio.collections import (
    AsyncAudioCollection,
    AsyncTranscriptionSession,
    AudioCollection,
    TranscriptionSession,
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
from ...transport.audio import (
    async_prepare_pcm16,
    async_read_account_cookies,
    build_cookie_header_from_dict,
    downmix_pcm16_to_mono,
    encode_wav_pcm16,
    prepare_pcm16,
    read_account_cookies,
    resample_pcm16,
    validate_positive_finite,
)
from .base import ORIGIN as GEMINI_ORIGIN

GEMINI_SPEECH_CHANNEL_URL = (
    "https://speechs3proto2-pa.clients6.google.com/s3web/prod/streaming/channel"
)
GEMINI_S3_SERVICE = (
    "intelligent-dictation"  # Streams live partials; beyond-a2a-recognizer buffers until EOF
)
GEMINI_S3_APP_ID = "bard-web-frontend"
GEMINI_MAX_DURATION_SECONDS = 210.0
GEMINI_DEFAULT_SILENCE_TIMEOUT_SECONDS = 30.0
GEMINI_STREAM_COALESCE_BYTES = 8192
GEMINI_STREAM_COALESCE_INTERVAL = 0.24

GEMINI_AUDIO_LIMITS = AudioLimits(
    provider="gemini",
    supported_formats=frozenset(
        {
            AudioFormat.PCM16,
            AudioFormat.WAV,
            AudioFormat.WEBM_OPUS,
            AudioFormat.OGG_VORBIS,
            AudioFormat.MP4_AAC,
        }
    ),
    default_sample_rate=16000,
    default_channels=1,
    max_duration_seconds=GEMINI_MAX_DURATION_SECONDS,
    max_bytes=None,
    max_utterance_seconds=None,
    silence_timeout_seconds=GEMINI_DEFAULT_SILENCE_TIMEOUT_SECONDS,
    supports_language_hint=True,
    supports_live_stream=True,
    supports_conversation_context=False,
    requires_resampling=True,
)

_S3_FORMAT_ENUM: dict[AudioFormat, int] = {
    AudioFormat.PCM16: 0,
    AudioFormat.WAV: 0,
    AudioFormat.OGG_VORBIS: 7,
    AudioFormat.WEBM_OPUS: 11,
    AudioFormat.MP4_AAC: 13,
}


# ---------------------------------------------------------------------------
# Minimal zero-dependency Protobuf wire codec for S3Request / S3Response
# ---------------------------------------------------------------------------


def _pb_varint(value: int) -> bytes:
    if value < 0:
        value &= (1 << 64) - 1
    out = bytearray()
    while True:
        byte = value & 0x7F
        value >>= 7
        if value:
            out.append(byte | 0x80)
        else:
            out.append(byte)
            break
    return bytes(out)


def _pb_tag(field_number: int, wire_type: int) -> bytes:
    return _pb_varint((field_number << 3) | wire_type)


def _pb_uint(field_number: int, value: int) -> bytes:
    return _pb_tag(field_number, 0) + _pb_varint(value)


def _pb_bytes(field_number: int, payload: bytes) -> bytes:
    return _pb_tag(field_number, 2) + _pb_varint(len(payload)) + payload


def _pb_str(field_number: int, text: str) -> bytes:
    return _pb_bytes(field_number, text.encode("utf-8"))


def _pb_float(field_number: int, value: float) -> bytes:
    return _pb_tag(field_number, 5) + struct.pack("<f", value)


def _pb_read_varint(buf: bytes, pos: int) -> tuple[int, int]:
    shift = 0
    result = 0
    length = len(buf)
    while pos < length:
        byte = buf[pos]
        pos += 1
        result |= (byte & 0x7F) << shift
        if not (byte & 0x80):
            return result, pos
        shift += 7
        if shift >= 70:
            break
    raise TranscriptionError(
        "Truncated protobuf varint in Gemini speech response", provider="gemini"
    )


def _pb_parse(buf: bytes) -> list[tuple[int, int, Any]]:
    fields: list[tuple[int, int, Any]] = []
    pos = 0
    length = len(buf)
    while pos < length:
        tag, pos = _pb_read_varint(buf, pos)
        field_no = tag >> 3
        wire_type = tag & 0x07
        if wire_type == 0:
            val, pos = _pb_read_varint(buf, pos)
            fields.append((field_no, 0, val))
        elif wire_type == 1:
            if pos + 8 > length:
                raise TranscriptionError(
                    "Truncated fixed64 field in Gemini speech response", provider="gemini"
                )
            fields.append((field_no, 1, buf[pos : pos + 8]))
            pos += 8
        elif wire_type == 2:
            size, pos = _pb_read_varint(buf, pos)
            if pos + size > length:
                raise TranscriptionError(
                    "Truncated length-delimited field in Gemini speech response",
                    provider="gemini",
                )
            fields.append((field_no, 2, buf[pos : pos + size]))
            pos += size
        elif wire_type == 5:
            if pos + 4 > length:
                raise TranscriptionError(
                    "Truncated fixed32 field in Gemini speech response", provider="gemini"
                )
            fields.append((field_no, 5, buf[pos : pos + 4]))
            pos += 4
        else:
            raise TranscriptionError(
                f"Unsupported protobuf wire type {wire_type} in Gemini speech response",
                provider="gemini",
            )
    return fields


def normalize_gemini_language(language: str | None, fallback: str = "en-US") -> str:
    """Normalize Gemini speech language codes (`zh-TW` -> `cmn-Hant-TW`, etc.)."""
    raw = (language or fallback or "en-US").strip() or "en-US"
    mapping = {
        "zh-tw": "cmn-Hant-TW",
        "zh-hk": "yue-Hant-HK",
    }
    return mapping.get(raw.lower(), raw)


def encode_s3_init_request(
    *,
    language: str,
    audio_format: AudioFormat = AudioFormat.WAV,
    sample_rate: int = 16000,
    channels: int = 1,
    locale: str | None = None,
    service: str = GEMINI_S3_SERVICE,
    app_id: str = GEMINI_S3_APP_ID,
) -> bytes:
    """Encode the initial S3Request protobuf frame configuring recognizer and audio format."""
    if audio_format not in _S3_FORMAT_ENUM:
        raise AudioValidationError(f"Unsupported Gemini audio format: {audio_format.value!r}")
    format_enum = _S3_FORMAT_ENUM[audio_format]
    resolved_lang = normalize_gemini_language(language)
    resolved_locale = normalize_gemini_language(locale or resolved_lang)

    # Extension 294000: S3ClientInfo (appId=field 2, platform=field 8)
    client_info = _pb_str(2, app_id) + _pb_str(8, "Web")

    # Extension 293100: S3AudioInfo (sample_rate=field 2 float, format=field 3 enum, channels=field 4)
    audio_info = _pb_float(2, float(sample_rate)) + _pb_uint(3, format_enum) + _pb_uint(4, channels)

    # Extension 294500: S3RecognizerInfo (field 1 = submessage {field 10 = lang}, flags 5, 40, 41 [partial], 52)
    lang_msg = _pb_str(10, resolved_lang)
    recognizer_info = (
        _pb_bytes(1, lang_msg)
        + _pb_uint(5, 1)
        + _pb_uint(40, 1)
        + _pb_uint(41, 1)
        + _pb_uint(52, 1)
    )

    # Extension 293000: S3UserInfo (field 2 = LocaleMsg {field 1 = locale})
    user_info = _pb_bytes(2, _pb_str(1, resolved_locale))

    return (
        _pb_str(1, service)
        + _pb_uint(2, 0)
        + _pb_bytes(293000, user_info)
        + _pb_bytes(293100, audio_info)
        + _pb_bytes(294000, client_info)
        + _pb_bytes(294500, recognizer_info)
    )


def encode_s3_audio_chunk(audio_bytes: bytes) -> bytes:
    """Encode an S3Request audio frame wrapping bytes in extension 293101 field 1."""
    return _pb_bytes(293101, _pb_bytes(1, audio_bytes))


def encode_s3_end_of_data() -> bytes:
    """Encode the final S3Request end_of_data=True signal (field 3 = 1)."""
    return _pb_uint(3, 1)


@dataclass(frozen=True, slots=True)
class DecodedS3Response:
    """Parsed fields from a Gemini S3Response protobuf message."""

    status: int = 0
    error_code: int | None = None
    error_message: str = ""
    event_kind: str | None = None  # "speech_started" | "partial" | "final"
    text: str = ""


def _extract_utf8_text(raw: bytes) -> str:
    try:
        return raw.decode("utf-8")
    except UnicodeDecodeError:
        return raw.decode("utf-8", errors="replace")


def _extract_hypothesis_texts(container_bytes: bytes, list_field: int) -> list[str]:
    texts: list[str] = []
    for fno, wtype, val in _pb_parse(container_bytes):
        if fno == list_field and wtype == 2:
            for tfno, twtype, tval in _pb_parse(val):
                if tfno == 1 and twtype == 2:
                    texts.append(_extract_utf8_text(tval))
    return texts


def decode_s3_response(payload: bytes) -> DecodedS3Response:
    """Decode an S3Response protobuf binary frame from Gemini WebChannel downlink."""
    status = 0
    error_code: int | None = None
    error_message = ""
    event_kind: str | None = None
    recognized_text = ""

    for fno, wtype, val in _pb_parse(payload):
        if fno == 1 and wtype == 0:
            status = int(val)
        elif fno == 6 and wtype == 2:
            for efno, ewtype, eval_ in _pb_parse(val):
                if efno == 1 and ewtype == 0 and error_code is None:
                    error_code = int(eval_)
                elif ewtype == 2 and not error_message:
                    candidate = _extract_utf8_text(eval_).strip()
                    if candidate and all(ord(ch) >= 32 or ch in "\t\n\r" for ch in candidate):
                        error_message = candidate
        elif fno == 1253625 and wtype == 2:
            for rfno, rwtype, rval in _pb_parse(val):
                if rfno == 1 and rwtype == 2:
                    bgn_status: int | None = None
                    final_bytes: bytes | None = None
                    partial_bytes: list[bytes] = []
                    for bfno, bwtype, bval in _pb_parse(rval):
                        if bfno == 2 and bwtype == 0:
                            bgn_status = int(bval)
                        elif bfno == 3 and bwtype == 2:
                            final_bytes = bval
                        elif bfno == 4 and bwtype == 2:
                            partial_bytes.append(bval)
                    if bgn_status in (None, 0):
                        if final_bytes is not None:
                            finals = _extract_hypothesis_texts(final_bytes, 3)
                            if finals and finals[0]:
                                event_kind = "final"
                                recognized_text = finals[0].strip()
                        elif partial_bytes:
                            partials_14 = _extract_hypothesis_texts(partial_bytes[0], 14)
                            if partials_14 and partials_14[0]:
                                event_kind = "partial"
                                recognized_text = partials_14[0].strip()
                            else:
                                joined: list[str] = []
                                for part_msg in partial_bytes:
                                    joined.extend(_extract_hypothesis_texts(part_msg, 1))
                                if joined:
                                    event_kind = "partial"
                                    recognized_text = "".join(joined).strip()
                elif rfno == 2 and rwtype == 2 and event_kind is None:
                    for ofno, owtype, oval in _pb_parse(rval):
                        if ofno == 1 and owtype == 0 and int(oval) == 0:
                            event_kind = "speech_started"

    return DecodedS3Response(
        status=status,
        error_code=error_code,
        error_message=error_message,
        event_kind=event_kind,
        text=recognized_text,
    )


# ---------------------------------------------------------------------------
# SAPISIDHASH + WebChannel v8 framing helpers
# ---------------------------------------------------------------------------


def build_sapisidhash(
    cookies: Mapping[str, Any],
    origin: str = GEMINI_ORIGIN,
    *,
    timestamp: int | None = None,
) -> str | None:
    """Compute Google ``SAPISIDHASH`` Authorization header from account cookies."""
    sapisid = (
        cookies.get("SAPISID")
        or cookies.get("__Secure-3PAPISID")
        or cookies.get("__Secure-1PAPISID")
    )
    if not isinstance(sapisid, str) or not sapisid.strip():
        return None
    ts = int(time.time()) if timestamp is None else timestamp
    digest = hashlib.sha1(f"{ts} {sapisid.strip()} {origin}".encode("utf-8")).hexdigest()
    return f"SAPISIDHASH {ts}_{digest}"


def _random_zx(length: int = 12) -> str:
    alphabet = string.ascii_lowercase + string.digits
    return "".join(random.choice(alphabet) for _ in range(length))


class WebChannelFrameDecoder:
    """Incremental O(n) parser for Google WebChannel v8 ``<len>\\n<json>`` frames."""

    def __init__(self) -> None:
        self._buf = ""

    def feed_bytes(self, chunk: bytes) -> list[Any]:
        return self.feed_text(chunk.decode("utf-8", errors="replace"))

    def feed_text(self, chunk: str) -> list[Any]:
        if not chunk:
            return []
        buf = self._buf + chunk if self._buf else chunk
        buf_len = len(buf)
        pos = 0
        frames: list[Any] = []
        while pos < buf_len:
            while pos < buf_len and buf[pos] in "\r\n ":
                pos += 1
            if pos >= buf_len:
                break
            nl_idx = buf.find("\n", pos)
            if nl_idx == -1:
                break
            len_str = buf[pos:nl_idx].strip()
            if not len_str.isdigit():
                if buf[pos] == "[":
                    try:
                        frames.append(json_loads(buf[pos:]))
                        pos = buf_len
                    except ValueError:
                        pass
                else:
                    pos = nl_idx + 1
                break
            frame_len = int(len_str)
            body_start = nl_idx + 1
            body_end = body_start + frame_len
            if buf_len < body_end:
                break
            frame_str = buf[body_start:body_end]
            pos = body_end
            try:
                frames.append(json_loads(frame_str))
            except ValueError:
                continue
        self._buf = buf[pos:] if pos < buf_len else ""
        return frames


def _extract_sid_from_frames(frames: list[Any]) -> str | None:
    for frame in frames:
        if not isinstance(frame, list):
            continue
        for item in frame:
            if (
                isinstance(item, list)
                and len(item) >= 2
                and isinstance(item[1], list)
                and len(item[1]) >= 2
                and item[1][0] == "c"
                and isinstance(item[1][1], str)
            ):
                return item[1][1]
    return None


def _extract_s3_payloads_from_frame(frame: Any) -> list[bytes]:
    payloads: list[bytes] = []
    if not isinstance(frame, list):
        return payloads
    for item in frame:
        if not (isinstance(item, list) and len(item) >= 2 and isinstance(item[1], list)):
            continue
        for entry in item[1]:
            if isinstance(entry, str) and entry != "noop":
                try:
                    raw = base64.b64decode(entry, validate=False)
                except Exception:
                    continue
                if raw:
                    payloads.append(raw)
    return payloads


def _raise_gemini_s3_error(decoded: DecodedS3Response) -> None:
    msg = decoded.error_message or f"Gemini speech error (code={decoded.error_code or 'unknown'})"
    lowered = msg.lower()
    if any(
        tok in lowered for tok in ("unauth", "permission", "credential", "sign in", "forbidden")
    ):
        raise AccountPaused("Gemini speech session authentication failed")
    if any(tok in lowered for tok in ("quota", "rate", "resource_exhausted", "too many")):
        raise RateLimited(provider="Gemini")
    raise TranscriptionError(
        msg,
        provider="gemini",
        code=str(decoded.error_code) if decoded.error_code is not None else None,
    )


def _check_http_status(status_code: int) -> None:
    if status_code in (401, 403):
        raise AccountPaused("Gemini speech endpoint rejected authentication")
    if status_code == 429:
        raise RateLimited(provider="Gemini")
    if status_code >= 400:
        raise TranscriptionError(
            f"Gemini speech WebChannel HTTP error {status_code}",
            provider="gemini",
            code=str(status_code),
        )


def _map_gemini_http_error(error: BaseException) -> TranscriptionError:
    if isinstance(error, TranscriptionError):
        return error
    return TranscriptionError(
        f"Gemini speech WebChannel transport error: {error}",
        provider="gemini",
        code="transport_error",
    )


def _streaming_wav_header(sample_rate: int, channels: int) -> bytes:
    """Create a 44-byte RIFF/WAVE header usable for incremental PCM16 chunk streaming."""
    byte_rate = sample_rate * channels * 2
    block_align = channels * 2
    data_size = 0x7FFF0000
    riff_size = data_size + 36
    return struct.pack(
        "<4sI4s4sIHHIIHH4sI",
        b"RIFF",
        riff_size,
        b"WAVE",
        b"fmt ",
        16,
        1,
        channels,
        sample_rate,
        byte_rate,
        block_align,
        16,
        b"data",
        data_size,
    )


class _GeminiTranscriptMerger:
    """Tracks committed final utterances + active interim text from Gemini S3."""

    def __init__(self) -> None:
        self.finalized: list[str] = []
        self.interim = ""

    @property
    def current_text(self) -> str:
        parts = list(self.finalized)
        if self.interim:
            parts.append(self.interim)
        return " ".join(parts)

    def feed_s3(self, payload: bytes) -> list[TranscriptionEvent]:
        decoded = decode_s3_response(payload)
        if decoded.status == 2:
            _raise_gemini_s3_error(decoded)

        events: list[TranscriptionEvent] = []
        if decoded.event_kind == "speech_started":
            events.append(TranscriptionEvent(type="speech_started", text=self.current_text))
        elif decoded.event_kind == "partial" and decoded.text:
            self.interim = decoded.text
            events.append(
                TranscriptionEvent(
                    type="partial",
                    text=self.current_text,
                    delta=decoded.text,
                    is_final=False,
                )
            )
        elif decoded.event_kind == "final" and decoded.text:
            self.finalized.append(decoded.text)
            self.interim = ""
            events.append(
                TranscriptionEvent(
                    type="final",
                    text=self.current_text,
                    delta=decoded.text,
                    is_final=True,
                )
            )
        if decoded.status == 1:
            if self.interim:
                self.finalized.append(self.interim)
                self.interim = ""
            events.append(TranscriptionEvent(type="done", text=self.current_text, is_final=True))
        return events


class _GeminiSessionConfig:
    """Shared WebChannel auth, URLs, and S3 encoding state for sync & async Gemini sessions."""

    def __init__(
        self,
        provider: Any,
        *,
        audio_format: AudioFormat,
        sample_rate: int,
        channels: int,
        input_sample_rate: int,
        input_channels: int,
        language: str | None,
        locale: str | None,
        silence_timeout_seconds: float,
        auth_user: str | None,
        expect_raw_pcm: bool = True,
    ) -> None:
        self.provider = provider
        self.audio_format = audio_format
        self.sample_rate = sample_rate
        self.channels = channels
        self.input_sample_rate = input_sample_rate
        self.input_channels = input_channels
        self.language = language
        self.locale = locale
        self.silence_timeout_seconds = silence_timeout_seconds
        self.auth_user_override = auth_user
        self.expect_raw_pcm = expect_raw_pcm

        self.cookies: dict[str, str] = {}
        self.api_key = ""
        self.auth_user = "0"
        self.resolved_language = "en-US"
        self.gsessionid = ""
        self.sid = ""
        self.rid = random.randint(10000, 90000)
        self.aid = 0
        self.ofs = 0

    def apply_client_state(self, *, client: Any, cookies: dict[str, str]) -> None:
        self.cookies = dict(cookies)
        self.api_key = str(getattr(client, "speech_api_key", "") or "")
        client_auth_user = str(getattr(client, "auth_user", "") or "0")
        self.auth_user = (
            self.auth_user_override.strip()
            if isinstance(self.auth_user_override, str) and self.auth_user_override.strip()
            else client_auth_user
        )
        fallback_lang = str(getattr(client, "language", "") or "en-US")
        self.resolved_language = normalize_gemini_language(self.language, fallback=fallback_lang)

    def base_headers(self, *, form: bool = False) -> dict[str, str]:
        headers: dict[str, str] = {
            "Origin": GEMINI_ORIGIN,
            "Referer": GEMINI_ORIGIN + "/",
            "X-Goog-AuthUser": self.auth_user,
            "X-Goog-Encode-Response-If-Executable": "base64",
            "X-WebChannel-Content-Type": "application/x-protobuf",
        }
        if form:
            headers["Content-Type"] = "application/x-www-form-urlencoded"
        if self.api_key:
            headers["X-Goog-Api-Key"] = self.api_key
        sapisidhash = build_sapisidhash(self.cookies, GEMINI_ORIGIN)
        if sapisidhash:
            headers["Authorization"] = sapisidhash
        cookie_hdr = build_cookie_header_from_dict(self.cookies)
        if cookie_hdr:
            headers["Cookie"] = cookie_hdr
        return headers

    def handshake_url(self) -> str:
        query = urlencode(
            {
                "VER": "8",
                "RID": str(self.rid),
                "CVER": "22",
                "X-HTTP-Session-Id": "gsessionid",
                "zx": _random_zx(),
                "t": "1",
            }
        )
        return f"{GEMINI_SPEECH_CHANNEL_URL}?{query}"

    def downlink_url(self) -> str:
        query = urlencode(
            {
                "gsessionid": self.gsessionid,
                "VER": "8",
                "RID": "rpc",
                "SID": self.sid,
                "AID": "0",
                "CI": "0",
                "TYPE": "xmlhttp",
                "zx": _random_zx(),
                "t": "1",
            }
        )
        return f"{GEMINI_SPEECH_CHANNEL_URL}?{query}"

    def next_uplink_request(self, protobuf_payload: bytes) -> tuple[str, str]:
        self.rid += 1
        self.aid += 1
        ofs = self.ofs
        self.ofs += 1
        query = urlencode(
            {
                "VER": "8",
                "gsessionid": self.gsessionid,
                "SID": self.sid,
                "RID": str(self.rid),
                "AID": str(self.aid),
                "zx": _random_zx(),
                "t": "1",
            }
        )
        b64 = base64.b64encode(protobuf_payload).decode("ascii")
        body = urlencode({"count": "1", "ofs": str(ofs), "req0___data__": b64})
        return f"{GEMINI_SPEECH_CHANNEL_URL}?{query}", body

    def init_proto(self) -> bytes:
        return encode_s3_init_request(
            language=self.resolved_language,
            audio_format=self.audio_format,
            sample_rate=self.sample_rate,
            channels=self.channels,
            locale=self.locale,
        )


async def _prepare_gemini_auth_async(cfg: _GeminiSessionConfig, *, allow_connect: bool) -> None:
    provider = cfg.provider
    client = getattr(provider, "_client", None)
    if client is None and allow_connect and hasattr(provider, "_connect"):
        with contextlib.suppress(Exception):
            client = await provider._connect()
    cookies = dict(getattr(client, "_cookies", {}) or {})
    if not cookies:
        store = getattr(provider, "cookie_file", None) or provider.account.store()
        cookies = await async_read_account_cookies(store, provider_name="Gemini")
    cfg.apply_client_state(client=client, cookies=cookies)


def _prepare_gemini_auth_sync(cfg: _GeminiSessionConfig, *, allow_connect: bool) -> None:
    provider = cfg.provider
    client = getattr(provider, "_client", None)
    if client is None and allow_connect and hasattr(provider, "_connect"):
        with contextlib.suppress(Exception):
            client = provider._connect()
    cookies = dict(getattr(client, "_cookies", {}) or {})
    if not cookies:
        store = getattr(provider, "cookie_file", None) or provider.account.store()
        cookies = read_account_cookies(store, provider_name="Gemini")
    cfg.apply_client_state(client=client, cookies=cookies)


def _prepare_gemini_stream_chunk(
    cfg: _GeminiSessionConfig,
    chunk: bytes,
    *,
    sent_wav_header: bool,
    remainder: bytearray | None = None,
) -> tuple[bytes | None, bool]:
    data = bytes(chunk)
    is_wav_prefixed = len(data) >= 12 and data[:4] == b"RIFF" and data[8:12] == b"WAVE"
    if cfg.audio_format is AudioFormat.PCM16 and not is_wav_prefixed:
        if remainder is not None and len(remainder) > 0:
            data = bytes(remainder) + data
            remainder.clear()
        align = max(2, cfg.input_channels * 2)
        rem_len = len(data) % align
        if rem_len:
            if remainder is not None:
                remainder.extend(data[-rem_len:])
            data = data[:-rem_len]
        if not data:
            return None, sent_wav_header
        if cfg.input_channels != 1:
            data = downmix_pcm16_to_mono(data, cfg.input_channels)
        if cfg.input_sample_rate != cfg.sample_rate:
            data = resample_pcm16(data, cfg.input_sample_rate, cfg.sample_rate)
    if not sent_wav_header:
        sent_wav_header = True
        if not is_wav_prefixed:
            data = _streaming_wav_header(cfg.sample_rate, cfg.channels) + data
    return encode_s3_audio_chunk(data), sent_wav_header


def _feed_gemini_downlink_bytes(
    decoder: WebChannelFrameDecoder,
    raw_chunk: bytes,
    merger: _GeminiTranscriptMerger,
    push_event: Callable[[TranscriptionEvent], None],
) -> bool:
    for frame in decoder.feed_bytes(raw_chunk):
        for payload in _extract_s3_payloads_from_frame(frame):
            for ev in merger.feed_s3(payload):
                push_event(ev)
                if ev.type == "done":
                    return True
    return False


def _build_gemini_result(
    cfg: _GeminiSessionConfig,
    merger: _GeminiTranscriptMerger,
    duration_seconds: float | None,
    events: list[TranscriptionEvent],
) -> TranscriptionResult:
    return TranscriptionResult(
        text=merger.current_text,
        provider="gemini",
        language=cfg.resolved_language,
        duration_seconds=duration_seconds,
        events=tuple(events),
        metadata={"sample_rate": cfg.sample_rate, "format": cfg.audio_format.value},
    )


def _apply_handshake_response(
    cfg: _GeminiSessionConfig, status_code: int, headers: Any, body: bytes
) -> None:
    _check_http_status(status_code)
    header_gsid = ""
    if hasattr(headers, "get"):
        header_gsid = headers.get("x-http-session-id") or headers.get("X-HTTP-Session-Id") or ""
    decoder = WebChannelFrameDecoder()
    frames = decoder.feed_bytes(body)
    sid = _extract_sid_from_frames(frames)
    if not sid:
        raise TranscriptionError(
            "Gemini WebChannel handshake did not return a session ID", provider="gemini"
        )
    cfg.sid = sid
    cfg.gsessionid = str(header_gsid or sid)


class _AsyncGeminiSession(AsyncTranscriptionSession):
    """Stateful async Gemini WebChannel v8 + S3 protobuf session."""

    def __init__(
        self,
        config: _GeminiSessionConfig,
        *,
        connect_timeout: float,
        finish_timeout: float,
        http_factory: Any = None,
    ) -> None:
        super().__init__()
        self._cfg = config
        self._connect_timeout = connect_timeout
        self._finish_timeout = finish_timeout
        self._http_factory = http_factory
        self._http: Any = None
        self._uplink_http: Any = None
        self._owns_http = False
        self._merger = _GeminiTranscriptMerger()
        self._queue: asyncio.Queue[TranscriptionEvent | BaseException | None] = asyncio.Queue()
        self._history: list[TranscriptionEvent] = []
        self._downlink_task: asyncio.Task[None] | None = None
        self._downlink_resp: Any = None
        self._uplink_task: asyncio.Task[None] | None = None
        self._uplink_buf = bytearray()
        self._uplink_wake = asyncio.Event()
        self._uplink_first_at: float | None = None
        self._uplink_eof = False
        self._ended_event = asyncio.Event()
        self._send_lock = asyncio.Lock()
        self._error: BaseException | None = None
        self._duration_seconds: float | None = None
        self._sent_wav_header = not (
            config.audio_format is AudioFormat.PCM16 and config.expect_raw_pcm
        )
        self._pcm_remainder = bytearray()

    def _push_event(self, event: TranscriptionEvent) -> None:
        self._history.append(event)
        self._queue.put_nowait(event)

    def _finish_queue(self, error: BaseException | None = None) -> None:
        if error is not None and self._error is None:
            self._error = error
        if not self._ended_event.is_set():
            self._ended_event.set()
            self._queue.put_nowait(self._error if self._error is not None else None)

    async def _post_uplink(self, protobuf_bytes: bytes) -> None:
        client = self._uplink_http or self._http
        url, body = self._cfg.next_uplink_request(protobuf_bytes)
        try:
            resp = await client.post(
                url,
                headers=self._cfg.base_headers(form=True),
                data=body,
                timeout=self._connect_timeout,
            )
        except (AccountPaused, RateLimited, TranscriptionError):
            raise
        except Exception as error:
            raise _map_gemini_http_error(error) from error
        _check_http_status(resp.status_code)

    async def _uplink_loop(self) -> None:
        """Coalesce trickle PCM16 chunks into ~240ms/8KiB WebChannel POST batches."""
        is_raw_pcm = self._cfg.audio_format is AudioFormat.PCM16 and self._cfg.expect_raw_pcm
        try:
            while True:
                if self._closed or self._error is not None:
                    return
                if not self._uplink_buf:
                    if self._uplink_eof:
                        return
                    self._uplink_wake.clear()
                    if not self._uplink_buf and not self._uplink_eof:
                        await self._uplink_wake.wait()
                    continue
                if (
                    is_raw_pcm
                    and not self._uplink_eof
                    and len(self._uplink_buf) < GEMINI_STREAM_COALESCE_BYTES
                    and self._uplink_first_at is not None
                ):
                    remaining = GEMINI_STREAM_COALESCE_INTERVAL - (
                        time.monotonic() - self._uplink_first_at
                    )
                    if remaining > 0.005:
                        self._uplink_wake.clear()
                        if (
                            not self._uplink_eof
                            and len(self._uplink_buf) < GEMINI_STREAM_COALESCE_BYTES
                        ):
                            with contextlib.suppress(TimeoutError, asyncio.TimeoutError):
                                await asyncio.wait_for(self._uplink_wake.wait(), timeout=remaining)
                            continue
                batch = bytes(self._uplink_buf)
                self._uplink_buf.clear()
                self._uplink_first_at = None
                async with self._send_lock:
                    payload, self._sent_wav_header = _prepare_gemini_stream_chunk(
                        self._cfg,
                        batch,
                        sent_wav_header=self._sent_wav_header,
                        remainder=self._pcm_remainder,
                    )
                    if payload is not None:
                        await self._post_uplink(payload)
        except asyncio.CancelledError:
            return
        except (AccountPaused, RateLimited, TranscriptionError) as error:
            self._finish_queue(error)
        except Exception as error:
            self._finish_queue(_map_gemini_http_error(error))

    async def _downlink_loop(self) -> None:
        decoder = WebChannelFrameDecoder()
        try:
            stream_ctx = self._http.stream(
                "GET",
                self._cfg.downlink_url(),
                headers=self._cfg.base_headers(form=False),
                timeout=max(self._connect_timeout, self._cfg.silence_timeout_seconds, 60.0),
            )
            async with stream_ctx as resp:
                self._downlink_resp = resp
                try:
                    _check_http_status(resp.status_code)
                    async for raw_chunk in resp.aiter_content():
                        if raw_chunk and _feed_gemini_downlink_bytes(
                            decoder, raw_chunk, self._merger, self._push_event
                        ):
                            self._finish_queue()
                            return
                finally:
                    self._downlink_resp = None
            self._finish_queue()
        except asyncio.CancelledError:
            self._finish_queue()
            raise
        except (AccountPaused, RateLimited, TranscriptionError) as error:
            self._finish_queue(error)
        except Exception as error:
            self._finish_queue(_map_gemini_http_error(error))

    async def _open(self) -> None:
        await _prepare_gemini_auth_async(self._cfg, allow_connect=self._http_factory is None)
        if self._http_factory is not None:
            self._http = self._http_factory()
            self._uplink_http = self._http
            self._owns_http = callable(getattr(self._http, "close", None))
        else:
            from curl_cffi.requests import AsyncSession

            self._http = AsyncSession(
                impersonate="chrome", trust_env=False, timeout=max(self._connect_timeout, 60.0)
            )
            self._uplink_http = AsyncSession(
                impersonate="chrome", trust_env=False, timeout=self._connect_timeout
            )
            self._owns_http = True

        try:
            try:
                if self._http_factory is None:
                    from ...transport.async_http import _async_prepare_curl_session

                    parsed = urlsplit(GEMINI_SPEECH_CHANNEL_URL)
                    if parsed.hostname:
                        port = parsed.port or 443
                        await asyncio.gather(
                            _async_prepare_curl_session(
                                self._http,
                                parsed.hostname,
                                port,
                                timeout=self._connect_timeout,
                            ),
                            _async_prepare_curl_session(
                                self._uplink_http,
                                parsed.hostname,
                                port,
                                timeout=self._connect_timeout,
                            ),
                        )
                resp = await self._uplink_http.post(
                    self._cfg.handshake_url(),
                    headers=self._cfg.base_headers(form=True),
                    data="count=0",
                    timeout=self._connect_timeout,
                )
            except (AccountPaused, RateLimited, TranscriptionError):
                raise
            except Exception as error:
                raise _map_gemini_http_error(error) from error
            content = await resp.aread() if hasattr(resp, "aread") else resp.content
            _apply_handshake_response(self._cfg, resp.status_code, resp.headers, content)
            self._downlink_task = asyncio.create_task(self._downlink_loop())
            await self._post_uplink(self._cfg.init_proto())
            self._uplink_task = asyncio.create_task(self._uplink_loop())
            self._push_event(TranscriptionEvent(type="session_started", text=""))
        except BaseException:
            await self.cancel()
            raise

    async def send(self, chunk: bytes) -> None:
        if self._closed or self._finished:
            raise RuntimeError("Transcription session is already closed or finished")
        if self._error is not None:
            raise self._error
        if not chunk:
            return
        if self._uplink_first_at is None:
            self._uplink_first_at = time.monotonic()
        self._uplink_buf.extend(chunk)
        self._uplink_wake.set()

    async def finish(self) -> TranscriptionResult:
        if self._closed:
            raise RuntimeError("Transcription session is already closed")
        self._finished = True
        try:
            self._uplink_eof = True
            self._uplink_wake.set()
            uplink_task, self._uplink_task = self._uplink_task, None
            if uplink_task is not None:
                await uplink_task
            if self._error is not None:
                raise self._error
            async with self._send_lock:
                if (self._uplink_http or self._http) is not None and not self._ended_event.is_set():
                    await self._post_uplink(encode_s3_end_of_data())
            if self._downlink_task is not None and not self._ended_event.is_set():
                with contextlib.suppress(TimeoutError):
                    await asyncio.wait_for(self._ended_event.wait(), timeout=self._finish_timeout)
        finally:
            await self._close_http()
        if self._error is not None:
            raise self._error
        return _build_gemini_result(self._cfg, self._merger, self._duration_seconds, self._history)

    async def _close_http(self) -> None:
        self._closed = True
        self._uplink_eof = True
        self._uplink_wake.set()
        utask, self._uplink_task = self._uplink_task, None
        if utask is not None and not utask.done():
            utask.cancel()
            with contextlib.suppress(BaseException):
                await utask
        resp, self._downlink_resp = self._downlink_resp, None
        if resp is not None:
            stream_task = getattr(resp, "astream_task", None)
            if isinstance(stream_task, asyncio.Task) and not stream_task.done():
                stream_task.cancel()
        task, self._downlink_task = self._downlink_task, None
        if task is not None and not task.done():
            task.cancel()
            with contextlib.suppress(BaseException):
                await task
        http, self._http = self._http, None
        uplink_http, self._uplink_http = self._uplink_http, None
        if self._owns_http:
            for client in {http, uplink_http} - {None}:
                with contextlib.suppress(Exception):
                    await client.close()
        self._finish_queue()

    async def cancel(self) -> None:
        await self._close_http()

    async def events(self) -> AsyncIterator[TranscriptionEvent]:
        while True:
            item = await self._queue.get()
            if item is None:
                break
            if isinstance(item, BaseException):
                raise item
            yield item


class _SyncGeminiSession(TranscriptionSession):
    """Stateful blocking Gemini WebChannel v8 + S3 protobuf session."""

    def __init__(
        self,
        config: _GeminiSessionConfig,
        *,
        connect_timeout: float,
        finish_timeout: float,
        http_factory: Any = None,
    ) -> None:
        super().__init__()
        self._cfg = config
        self._connect_timeout = connect_timeout
        self._finish_timeout = finish_timeout
        self._http_factory = http_factory
        self._uplink_http: Any = None
        self._downlink_http: Any = None
        self._owns_http = False
        self._merger = _GeminiTranscriptMerger()
        self._history: list[TranscriptionEvent] = []
        self._history_lock = threading.Lock()
        self._downlink_thread: threading.Thread | None = None
        self._uplink_thread: threading.Thread | None = None
        self._uplink_cond = threading.Condition()
        self._uplink_buf = bytearray()
        self._uplink_first_at: float | None = None
        self._uplink_eof = False
        self._stop_event = threading.Event()
        self._done_event = threading.Event()
        self._lock = threading.RLock()
        self._yield_cursor = 0
        self._error: BaseException | None = None
        self._duration_seconds: float | None = None
        self._sent_wav_header = not (
            config.audio_format is AudioFormat.PCM16 and config.expect_raw_pcm
        )
        self._pcm_remainder = bytearray()

    def _push_event(self, event: TranscriptionEvent) -> None:
        with self._history_lock:
            self._history.append(event)

    def _finish_queue(self, error: BaseException | None = None) -> None:
        if error is not None and self._error is None:
            self._error = error
        self._done_event.set()

    def _post_uplink(self, protobuf_bytes: bytes) -> None:
        url, body = self._cfg.next_uplink_request(protobuf_bytes)
        try:
            resp = self._uplink_http.post(
                url,
                headers=self._cfg.base_headers(form=True),
                data=body,
                timeout=self._connect_timeout,
            )
        except (AccountPaused, RateLimited, TranscriptionError):
            raise
        except Exception as error:
            raise _map_gemini_http_error(error) from error
        _check_http_status(resp.status_code)

    def _uplink_worker(self) -> None:
        is_raw_pcm = self._cfg.audio_format is AudioFormat.PCM16 and self._cfg.expect_raw_pcm
        try:
            while True:
                with self._uplink_cond:
                    while True:
                        if self._stop_event.is_set() or self._error is not None:
                            return
                        if not self._uplink_buf:
                            if self._uplink_eof:
                                return
                            self._uplink_cond.wait()
                            continue
                        if (
                            is_raw_pcm
                            and not self._uplink_eof
                            and len(self._uplink_buf) < GEMINI_STREAM_COALESCE_BYTES
                            and self._uplink_first_at is not None
                        ):
                            remaining = GEMINI_STREAM_COALESCE_INTERVAL - (
                                time.monotonic() - self._uplink_first_at
                            )
                            if remaining > 0.005:
                                self._uplink_cond.wait(timeout=remaining)
                                continue
                        batch = bytes(self._uplink_buf)
                        self._uplink_buf.clear()
                        self._uplink_first_at = None
                        break
                payload, self._sent_wav_header = _prepare_gemini_stream_chunk(
                    self._cfg,
                    batch,
                    sent_wav_header=self._sent_wav_header,
                    remainder=self._pcm_remainder,
                )
                if payload is not None:
                    self._post_uplink(payload)
        except (AccountPaused, RateLimited, TranscriptionError) as error:
            if not self._stop_event.is_set():
                self._finish_queue(error)
        except Exception as error:
            if not self._stop_event.is_set():
                self._finish_queue(_map_gemini_http_error(error))

    def _downlink_worker(self) -> None:
        decoder = WebChannelFrameDecoder()
        try:
            with self._downlink_http.stream(
                "GET",
                self._cfg.downlink_url(),
                headers=self._cfg.base_headers(form=False),
                timeout=max(self._connect_timeout, self._cfg.silence_timeout_seconds, 60.0),
            ) as resp:
                _check_http_status(resp.status_code)
                for raw_chunk in resp.iter_content():
                    if self._stop_event.is_set():
                        break
                    if raw_chunk and _feed_gemini_downlink_bytes(
                        decoder, raw_chunk, self._merger, self._push_event
                    ):
                        self._finish_queue()
                        return
            self._finish_queue()
        except (AccountPaused, RateLimited, TranscriptionError) as error:
            if not self._stop_event.is_set():
                self._finish_queue(error)
            else:
                self._finish_queue()
        except Exception as error:
            if not self._stop_event.is_set():
                self._finish_queue(_map_gemini_http_error(error))
            else:
                self._finish_queue()

    def _open(self) -> None:
        _prepare_gemini_auth_sync(self._cfg, allow_connect=self._http_factory is None)
        if self._http_factory is not None:
            self._uplink_http = self._http_factory()
            self._downlink_http = self._http_factory()
            self._owns_http = callable(getattr(self._uplink_http, "close", None))
        else:
            from curl_cffi.requests import Session

            self._uplink_http = Session(
                impersonate="chrome", trust_env=False, timeout=self._connect_timeout
            )
            self._downlink_http = Session(
                impersonate="chrome", trust_env=False, timeout=max(self._connect_timeout, 60.0)
            )
            self._owns_http = True

        try:
            try:
                if self._http_factory is None:
                    from ...transport.network import _prepare_curl_session

                    parsed = urlsplit(GEMINI_SPEECH_CHANNEL_URL)
                    if parsed.hostname:
                        port = parsed.port or 443
                        _prepare_curl_session(self._uplink_http, parsed.hostname, port)
                        _prepare_curl_session(self._downlink_http, parsed.hostname, port)
                resp = self._uplink_http.post(
                    self._cfg.handshake_url(),
                    headers=self._cfg.base_headers(form=True),
                    data="count=0",
                    timeout=self._connect_timeout,
                )
            except (AccountPaused, RateLimited, TranscriptionError):
                raise
            except Exception as error:
                raise _map_gemini_http_error(error) from error
            _apply_handshake_response(self._cfg, resp.status_code, resp.headers, resp.content)
            self._downlink_thread = threading.Thread(
                target=self._downlink_worker, name="gemini-s3-downlink", daemon=True
            )
            self._downlink_thread.start()
            self._post_uplink(self._cfg.init_proto())
            self._uplink_thread = threading.Thread(
                target=self._uplink_worker, name="gemini-s3-uplink", daemon=True
            )
            self._uplink_thread.start()
            self._push_event(TranscriptionEvent(type="session_started", text=""))
        except BaseException:
            self.cancel()
            raise

    def send(self, chunk: bytes) -> None:
        if self._closed or self._finished:
            raise RuntimeError("Transcription session is already closed or finished")
        if self._error is not None:
            raise self._error
        if not chunk:
            return
        with self._uplink_cond:
            if self._uplink_first_at is None:
                self._uplink_first_at = time.monotonic()
            self._uplink_buf.extend(chunk)
            self._uplink_cond.notify()

    def finish(self) -> TranscriptionResult:
        with self._lock:
            if self._closed:
                raise RuntimeError("Transcription session is already closed")
            self._finished = True
            try:
                with self._uplink_cond:
                    self._uplink_eof = True
                    self._uplink_cond.notify_all()
                uthread, self._uplink_thread = self._uplink_thread, None
                if uthread is not None and uthread.is_alive():
                    uthread.join(timeout=max(self._connect_timeout, self._finish_timeout, 5.0))
                if self._error is not None:
                    raise self._error
                if self._uplink_http is not None and not self._done_event.is_set():
                    self._post_uplink(encode_s3_end_of_data())
                self._done_event.wait(timeout=self._finish_timeout)
            finally:
                self._close_http()
            if self._error is not None:
                raise self._error
            with self._history_lock:
                events = list(self._history)
            return _build_gemini_result(self._cfg, self._merger, self._duration_seconds, events)

    def _close_http(self) -> None:
        self._closed = True
        self._stop_event.set()
        with self._uplink_cond:
            self._uplink_eof = True
            self._uplink_cond.notify_all()
        if self._owns_http:
            for client in (self._downlink_http, self._uplink_http):
                if client is not None:
                    with contextlib.suppress(Exception):
                        client.close()
        for attr in ("_uplink_thread", "_downlink_thread"):
            thread = getattr(self, attr, None)
            setattr(self, attr, None)
            if thread is not None and thread.is_alive():
                thread.join(timeout=1.0)
        self._uplink_http = None
        self._downlink_http = None
        self._finish_queue()

    def cancel(self) -> None:
        self._close_http()

    def events(self) -> Iterator[TranscriptionEvent]:
        with self._history_lock:
            pending = self._history[self._yield_cursor :]
            self._yield_cursor = len(self._history)
        yield from pending
        if self._error is not None:
            raise self._error


def _prepare_gemini_transcribe_payload(
    limits: AudioLimits,
    audio: AudioSource,
    *,
    format: AudioFormat | str | None,
    sample_rate: int | None,
    channels: int | None,
) -> tuple[bytes, AudioFormat, int, int, float | None]:
    data, info = validate_audio_source(
        limits,
        audio,
        format=format,
        sample_rate=sample_rate,
        channels=channels,
    )
    if info.format in (AudioFormat.PCM16, AudioFormat.WAV):
        pcm, rate, ch = prepare_pcm16(
            data,
            info,
            default_sample_rate=limits.default_sample_rate,
            target_sample_rate=16000,
            target_channels=1,
        )
        wav_bytes = encode_wav_pcm16(pcm, sample_rate=rate, channels=ch)
        return wav_bytes, AudioFormat.WAV, rate, ch, info.duration_seconds
    return data, info.format, info.sample_rate or 48000, info.channels or 1, info.duration_seconds


async def _async_prepare_gemini_transcribe_payload(
    limits: AudioLimits,
    audio: AudioSource,
    *,
    format: AudioFormat | str | None,
    sample_rate: int | None,
    channels: int | None,
) -> tuple[bytes, AudioFormat, int, int, float | None]:
    data, info = validate_audio_source(
        limits,
        audio,
        format=format,
        sample_rate=sample_rate,
        channels=channels,
    )
    if info.format in (AudioFormat.PCM16, AudioFormat.WAV):
        pcm, rate, ch = await async_prepare_pcm16(
            data,
            info,
            default_sample_rate=limits.default_sample_rate,
            target_sample_rate=16000,
            target_channels=1,
        )
        wav_bytes = (
            await asyncio.to_thread(encode_wav_pcm16, pcm, rate, ch)
            if len(pcm) >= 65_536
            else encode_wav_pcm16(pcm, sample_rate=rate, channels=ch)
        )
        return wav_bytes, AudioFormat.WAV, rate, ch, info.duration_seconds
    return data, info.format, info.sample_rate or 48000, info.channels or 1, info.duration_seconds


def _build_gemini_session_config(
    provider: Any,
    *,
    limits: AudioLimits,
    format: AudioFormat | str,
    sample_rate: int | None,
    channels: int,
    timeout: float | None,
    language: str | None,
    locale: str | None,
    silence_timeout_seconds: float,
    auth_user: str | None,
    expect_raw_pcm: bool = True,
) -> _GeminiSessionConfig:
    parsed_fmt, input_rate, input_ch = validate_stream_parameters(
        limits, format=format, sample_rate=sample_rate, channels=channels, timeout=timeout
    )
    validated_silence = validate_positive_finite(silence_timeout_seconds, "silence_timeout_seconds")
    assert validated_silence is not None
    wire_rate = 16000 if parsed_fmt in (AudioFormat.PCM16, AudioFormat.WAV) else input_rate
    wire_ch = 1 if parsed_fmt in (AudioFormat.PCM16, AudioFormat.WAV) else input_ch
    return _GeminiSessionConfig(
        provider,
        audio_format=parsed_fmt,
        sample_rate=wire_rate,
        channels=wire_ch,
        input_sample_rate=input_rate,
        input_channels=input_ch,
        language=language,
        locale=locale,
        silence_timeout_seconds=validated_silence,
        auth_user=auth_user,
        expect_raw_pcm=expect_raw_pcm,
    )


class AsyncGeminiAudio(AsyncAudioCollection):
    """Gemini async speech-to-text audio collection (WebChannel v8 + S3 protobuf)."""

    _limits = GEMINI_AUDIO_LIMITS

    def session(
        self,
        *,
        language: str | None = None,
        format: AudioFormat | str = AudioFormat.PCM16,
        sample_rate: int | None = None,
        channels: int = 1,
        timeout: float | None = None,
        locale: str | None = None,
        silence_timeout_seconds: float = GEMINI_DEFAULT_SILENCE_TIMEOUT_SECONDS,
        auth_user: str | None = None,
        **options: Any,
    ) -> _AsyncGeminiSession:
        """Create a live async Gemini S3 WebChannel transcription session."""
        expect_raw_pcm = bool(options.pop("_expect_raw_pcm", True))
        self._provider._require_provider()
        cfg = _build_gemini_session_config(
            self._provider,
            limits=self._limits,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
            timeout=timeout,
            language=language,
            locale=locale,
            silence_timeout_seconds=silence_timeout_seconds,
            auth_user=auth_user,
            expect_raw_pcm=expect_raw_pcm,
        )
        connect_timeout = 10.0 if timeout is None else timeout
        return _AsyncGeminiSession(
            cfg,
            connect_timeout=connect_timeout,
            finish_timeout=3.5,
            http_factory=getattr(self, "_http_factory", None),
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
        locale: str | None = None,
        silence_timeout_seconds: float = GEMINI_DEFAULT_SILENCE_TIMEOUT_SECONDS,
        auth_user: str | None = None,
        **options: Any,
    ) -> TranscriptionResult:
        """Transcribe WAV, PCM16, WebM/Opus, Ogg/Vorbis, or MP4/AAC audio via Gemini S3."""
        self._provider._require_provider()
        payload, send_fmt, rate, ch, duration = await _async_prepare_gemini_transcribe_payload(
            self._limits,
            audio,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
        )
        sess = self.session(
            language=language,
            format=send_fmt,
            sample_rate=rate,
            channels=ch,
            timeout=timeout,
            locale=locale,
            silence_timeout_seconds=silence_timeout_seconds,
            auth_user=auth_user,
            _expect_raw_pcm=False,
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
        locale: str | None = None,
        silence_timeout_seconds: float = GEMINI_DEFAULT_SILENCE_TIMEOUT_SECONDS,
        auth_user: str | None = None,
        **options: Any,
    ) -> AsyncIterator[TranscriptionEvent]:
        """Stream audio chunks through Gemini S3 and yield incremental events."""
        sess = self.session(
            language=language,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
            timeout=timeout,
            locale=locale,
            silence_timeout_seconds=silence_timeout_seconds,
            auth_user=auth_user,
            **options,
        )
        async for event in stream_async_session(sess, chunks, chunk_size=4096):
            yield event


class GeminiAudio(AudioCollection):
    """Gemini blocking speech-to-text audio collection (WebChannel v8 + S3 protobuf)."""

    _limits = GEMINI_AUDIO_LIMITS

    def session(
        self,
        *,
        language: str | None = None,
        format: AudioFormat | str = AudioFormat.PCM16,
        sample_rate: int | None = None,
        channels: int = 1,
        timeout: float | None = None,
        locale: str | None = None,
        silence_timeout_seconds: float = GEMINI_DEFAULT_SILENCE_TIMEOUT_SECONDS,
        auth_user: str | None = None,
        **options: Any,
    ) -> _SyncGeminiSession:
        """Create a live blocking Gemini S3 WebChannel transcription session."""
        expect_raw_pcm = bool(options.pop("_expect_raw_pcm", True))
        self._provider._require_provider()
        cfg = _build_gemini_session_config(
            self._provider,
            limits=self._limits,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
            timeout=timeout,
            language=language,
            locale=locale,
            silence_timeout_seconds=silence_timeout_seconds,
            auth_user=auth_user,
            expect_raw_pcm=expect_raw_pcm,
        )
        connect_timeout = 10.0 if timeout is None else timeout
        return _SyncGeminiSession(
            cfg,
            connect_timeout=connect_timeout,
            finish_timeout=3.5,
            http_factory=getattr(self, "_http_factory", None),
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
        locale: str | None = None,
        silence_timeout_seconds: float = GEMINI_DEFAULT_SILENCE_TIMEOUT_SECONDS,
        auth_user: str | None = None,
        **options: Any,
    ) -> TranscriptionResult:
        """Transcribe WAV, PCM16, WebM/Opus, Ogg/Vorbis, or MP4/AAC audio via Gemini S3."""
        self._provider._require_provider()
        payload, send_fmt, rate, ch, duration = _prepare_gemini_transcribe_payload(
            self._limits,
            audio,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
        )
        sess = self.session(
            language=language,
            format=send_fmt,
            sample_rate=rate,
            channels=ch,
            timeout=timeout,
            locale=locale,
            silence_timeout_seconds=silence_timeout_seconds,
            auth_user=auth_user,
            _expect_raw_pcm=False,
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
        locale: str | None = None,
        silence_timeout_seconds: float = GEMINI_DEFAULT_SILENCE_TIMEOUT_SECONDS,
        auth_user: str | None = None,
        **options: Any,
    ) -> Iterator[TranscriptionEvent]:
        """Stream audio chunks through Gemini S3 and yield incremental events."""
        sess = self.session(
            language=language,
            format=format,
            sample_rate=sample_rate,
            channels=channels,
            timeout=timeout,
            locale=locale,
            silence_timeout_seconds=silence_timeout_seconds,
            auth_user=auth_user,
            **options,
        )
        yield from stream_sync_session(sess, chunks, chunk_size=4096)


__all__ = [
    "GEMINI_AUDIO_LIMITS",
    "AsyncGeminiAudio",
    "DecodedS3Response",
    "GeminiAudio",
    "WebChannelFrameDecoder",
    "build_sapisidhash",
    "decode_s3_response",
    "encode_s3_audio_chunk",
    "encode_s3_end_of_data",
    "encode_s3_init_request",
    "normalize_gemini_language",
]
