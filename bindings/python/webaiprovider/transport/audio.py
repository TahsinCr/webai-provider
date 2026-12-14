"""Shared zero-dependency audio inspection, PCM16 processing, and WebSocket helpers."""

from __future__ import annotations

import array
import asyncio
import contextlib
import io
import math
import os
import stat
import struct
import sys
import wave
from collections.abc import AsyncIterator, Iterator, Mapping
from contextlib import asynccontextmanager, contextmanager
from pathlib import Path
from typing import Any
from urllib.parse import urlsplit

from ..accounts.credentials import async_read_session, read_session
from ..core.json import json_loads
from ..errors import AccountPaused, AudioValidationError, TranscriptionError, WebAIProviderError
from ..resources.audio.types import AudioFormat, AudioInfo, AudioSource

_NON_COOKIE_FIELDS = frozenset(
    {
        "token",
        "build",
        "sid",
        "language",
        "push_id",
        "rpc_path_prefix",
        "speech_api_key",
        "auth_user",
        "cookies",
    }
)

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


def read_audio_bytes(
    source: AudioSource,
    *,
    max_bytes: int | None = None,
) -> tuple[bytes, str | None]:
    """Load audio bytes and optional filename from bytes, a file path, or a binary stream."""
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
    """Detect audio container/codec from explicit hint, magic bytes, or file extension."""
    parsed_hint = AudioFormat.parse(hint) if hint is not None else None
    if parsed_hint is not None:
        return parsed_hint

    if len(data) >= 12 and data[:4] == b"RIFF" and data[8:12] == b"WAVE":
        return AudioFormat.WAV
    if len(data) >= 4 and data[:4] == b"\x1a\x45\xdf\xa3":
        return AudioFormat.WEBM_OPUS
    if len(data) >= 4 and data[:4] == b"OggS":
        if b"OpusHead" in data[:128]:
            return AudioFormat.OPUS
        return AudioFormat.OGG_VORBIS
    if len(data) >= 8 and data[4:8] == b"ftyp":
        return AudioFormat.MP4_AAC

    if filename:
        ext = Path(filename).suffix.lower()
        if ext in _EXT_TO_FORMAT:
            return _EXT_TO_FORMAT[ext]

    return AudioFormat.PCM16


def _validate_positive_int(value: int | None, name: str) -> int | None:
    if value is None:
        return None
    if isinstance(value, bool) or not isinstance(value, int) or value <= 0:
        raise AudioValidationError(f"{name} must be a positive integer")
    return value


def validate_positive_finite(
    value: float | int | None,
    name: str,
    *,
    min_value: float = 0.0,
    max_value: float | None = None,
    allow_min: bool = False,
) -> float | None:
    """Validate optional numeric audio option as finite and within bounds."""
    if value is None:
        return None
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
        raise AudioValidationError(f"{name} must be a finite number")
    num = float(value)
    if allow_min:
        if num < min_value:
            raise AudioValidationError(f"{name} must be at least {min_value:g}")
    elif num <= min_value:
        raise AudioValidationError(f"{name} must be greater than {min_value:g}")
    if max_value is not None and num > max_value:
        raise AudioValidationError(f"{name} must be at most {max_value:g}")
    return num


def _read_wav_metadata(
    data: bytes, *, read_frames: bool = False
) -> tuple[int, int, int, int, bytes]:
    try:
        with wave.open(io.BytesIO(data), "rb") as reader:
            channels = reader.getnchannels()
            sample_width = reader.getsampwidth()
            sample_rate = reader.getframerate()
            nframes = reader.getnframes()
            comptype = reader.getcomptype()
            frames = reader.readframes(nframes) if read_frames else b""
    except (wave.Error, EOFError, struct.error) as error:
        raise AudioValidationError(f"Invalid WAV audio: {error}") from None

    if comptype != "NONE":
        raise AudioValidationError(f"Compressed WAV codecs ({comptype}) are not supported")
    if channels <= 0 or sample_rate <= 0 or nframes <= 0 or sample_width not in (1, 2, 3, 4):
        raise AudioValidationError("WAV audio header is invalid or empty")
    if read_frames:
        expected_step = channels * sample_width
        if not frames or len(frames) % expected_step != 0:
            raise AudioValidationError("WAV audio frames are truncated or misaligned")
    return channels, sample_width, sample_rate, nframes, frames


_ASYNC_OFFLOAD_BYTES = 65_536
_S16_STRUCT = struct.Struct("<h")


def _pcm_to_s16le(frames: bytes, sample_width: int) -> bytes:
    if sample_width == 2:
        return frames
    if sample_width == 1:
        samples = array.array("h", ((byte - 128) << 8 for byte in frames))
    elif sample_width == 3:
        if len(frames) % 3 != 0:
            raise AudioValidationError("24-bit PCM audio frames are misaligned")
        count = len(frames) // 3
        unpack = _S16_STRUCT.unpack_from
        samples = array.array("h", (unpack(frames, idx * 3 + 1)[0] for idx in range(count)))
    elif sample_width == 4:
        if len(frames) % 4 != 0:
            raise AudioValidationError("32-bit PCM audio frames are misaligned")
        src = array.array("i")
        src.frombytes(frames)
        if sys.byteorder == "big":
            src.byteswap()
        samples = array.array("h", (sample >> 16 for sample in src))
    else:
        raise AudioValidationError(f"Unsupported WAV sample width: {sample_width} bytes")
    if sys.byteorder == "big":
        samples.byteswap()
    return samples.tobytes()


def extract_wav_pcm16(data: bytes) -> tuple[bytes, int, int]:
    """Decode RIFF/WAVE bytes into signed 16-bit little-endian PCM, sample rate, and channels."""
    channels, sample_width, sample_rate, _, frames = _read_wav_metadata(data, read_frames=True)
    return _pcm_to_s16le(frames, sample_width), sample_rate, channels


def inspect_audio_bytes(
    data: bytes,
    *,
    filename: str | None = None,
    format: AudioFormat | str | None = None,
    sample_rate: int | None = None,
    channels: int | None = None,
) -> AudioInfo:
    """Inspect audio bytes and extract format, sample rate, channel count, and duration."""
    if not data:
        raise AudioValidationError("Audio input is empty")
    rate = _validate_positive_int(sample_rate, "sample_rate")
    ch = _validate_positive_int(channels, "channels")
    detected = detect_audio_format(data, filename=filename, hint=format)

    if detected is AudioFormat.WAV:
        wav_channels, sample_width, wav_rate, nframes, _ = _read_wav_metadata(data)
        return AudioInfo(
            format=AudioFormat.WAV,
            size_bytes=len(data),
            sample_rate=wav_rate,
            channels=wav_channels,
            sample_width=sample_width,
            duration_seconds=nframes / wav_rate,
        )

    if detected is AudioFormat.PCM16:
        if len(data) < 2 or len(data) % 2 != 0:
            raise AudioValidationError("PCM16 audio must contain an even non-zero number of bytes")
        resolved_channels = ch or 1
        frame_bytes = resolved_channels * 2
        if len(data) % frame_bytes != 0:
            raise AudioValidationError(
                f"PCM16 byte length ({len(data)}) is not aligned to {resolved_channels} channel(s)"
            )
        duration = (len(data) / (rate * frame_bytes)) if rate is not None else None
        return AudioInfo(
            format=AudioFormat.PCM16,
            size_bytes=len(data),
            sample_rate=rate,
            channels=resolved_channels,
            sample_width=2,
            duration_seconds=duration,
        )

    return AudioInfo(
        format=detected,
        size_bytes=len(data),
        sample_rate=rate,
        channels=ch,
        sample_width=None,
        duration_seconds=None,
    )


def downmix_pcm16_to_mono(pcm: bytes, channels: int) -> bytes:
    """Average interleaved multi-channel signed 16-bit LE PCM samples down to mono."""
    if channels == 1 or not pcm:
        return pcm
    if channels < 1:
        raise AudioValidationError("channels must be at least 1")
    if len(pcm) % (channels * 2) != 0:
        raise AudioValidationError("PCM16 byte length is not aligned to channel count")
    src = array.array("h")
    src.frombytes(pcm)
    if sys.byteorder == "big":
        src.byteswap()
    if channels == 2:
        out = array.array("h", ((a + b) >> 1 for a, b in zip(src[::2], src[1::2], strict=True)))
    else:
        nframes = len(src) // channels
        out = array.array("h", [0]) * nframes
        for frame_idx in range(nframes):
            base = frame_idx * channels
            total = 0
            for ch_idx in range(channels):
                total += src[base + ch_idx]
            avg = total // channels
            if avg > 32767:
                avg = 32767
            elif avg < -32768:
                avg = -32768
            out[frame_idx] = avg
    if sys.byteorder == "big":
        out.byteswap()
    return out.tobytes()


def resample_pcm16(pcm: bytes, src_rate: int, dst_rate: int) -> bytes:
    """Resample mono signed 16-bit LE PCM using C-slice decimation or linear interpolation."""
    if src_rate <= 0 or dst_rate <= 0:
        raise AudioValidationError("Sample rates must be positive integers")
    if src_rate == dst_rate or not pcm:
        return pcm
    if len(pcm) % 2 != 0:
        raise AudioValidationError("PCM16 byte length must be even")
    src = array.array("h")
    src.frombytes(pcm)
    if sys.byteorder == "big":
        src.byteswap()
    src_len = len(src)
    if src_len == 0:
        return b""
    # Fast C-level slice decimation when src_rate is an exact integer multiple (e.g. 48000 -> 16000)
    if src_rate > dst_rate and src_rate % dst_rate == 0:
        step = src_rate // dst_rate
        if sys.byteorder == "little":
            out = array.array("h", src[::step])
            return out.tobytes()
        out = array.array("h", src[::step])
        out.byteswap()
        return out.tobytes()
    dst_len = max(1, int(round(src_len * (dst_rate / src_rate))))
    if src_len == 1:
        out = array.array("h", [src[0]]) * dst_len
    else:
        ratio = src_rate / dst_rate
        out = array.array("h", [0]) * dst_len
        last_idx = src_len - 1
        src_data = src
        for i in range(dst_len):
            pos = i * ratio
            idx = int(pos)
            if idx >= last_idx:
                out[i] = src_data[last_idx]
            else:
                frac = pos - idx
                s0 = src_data[idx]
                val = int(round(s0 + (src_data[idx + 1] - s0) * frac))
                if val > 32767:
                    val = 32767
                elif val < -32768:
                    val = -32768
                out[i] = val
    if sys.byteorder == "big":
        out.byteswap()
    return out.tobytes()


async def async_prepare_pcm16(
    data: bytes,
    info: AudioInfo,
    *,
    default_sample_rate: int = 16000,
    target_sample_rate: int | None = None,
    target_channels: int = 1,
) -> tuple[bytes, int, int]:
    """Async wrapper offloading heavy PCM decode/downmix/resample off the event loop."""
    if len(data) >= _ASYNC_OFFLOAD_BYTES:
        return await asyncio.to_thread(
            prepare_pcm16,
            data,
            info,
            default_sample_rate=default_sample_rate,
            target_sample_rate=target_sample_rate,
            target_channels=target_channels,
        )
    return prepare_pcm16(
        data,
        info,
        default_sample_rate=default_sample_rate,
        target_sample_rate=target_sample_rate,
        target_channels=target_channels,
    )


def encode_wav_pcm16(pcm: bytes, sample_rate: int = 16000, channels: int = 1) -> bytes:
    """Wrap signed 16-bit LE PCM bytes in a canonical RIFF/WAVE header."""
    buf = io.BytesIO()
    with wave.open(buf, "wb") as writer:
        writer.setnchannels(channels)
        writer.setsampwidth(2)
        writer.setframerate(sample_rate)
        writer.writeframes(pcm)
    return buf.getvalue()


def prepare_pcm16(
    data: bytes,
    info: AudioInfo,
    *,
    default_sample_rate: int = 16000,
    target_sample_rate: int | None = None,
    target_channels: int = 1,
) -> tuple[bytes, int, int]:
    """Extract PCM16 audio, downmix to target channels, and optionally resample."""
    if info.format is AudioFormat.WAV:
        pcm, rate, channels = extract_wav_pcm16(data)
    elif info.format is AudioFormat.PCM16:
        pcm = data
        rate = info.sample_rate or default_sample_rate
        channels = info.channels or 1
    else:
        raise AudioValidationError(
            f"Format {info.format.value!r} is a compressed container and cannot be decoded to PCM16 directly"
        )

    if channels != target_channels:
        if target_channels != 1:
            raise AudioValidationError(f"Unsupported target channel count: {target_channels}")
        pcm = downmix_pcm16_to_mono(pcm, channels)
        channels = 1

    if target_sample_rate is not None and rate != target_sample_rate:
        pcm = resample_pcm16(pcm, rate, target_sample_rate)
        rate = target_sample_rate

    return pcm, rate, channels


def chunk_bytes(data: bytes, chunk_size: int) -> Iterator[bytes]:
    """Yield fixed-size contiguous slices from a bytes buffer."""
    if chunk_size <= 0:
        raise ValueError("chunk_size must be positive")
    for offset in range(0, len(data), chunk_size):
        yield data[offset : offset + chunk_size]


def unwrap_cookie_dict(record: Mapping[str, Any]) -> dict[str, str]:
    """Extract sanitized cookie key/value pairs from a saved credential record."""
    raw_cookies = record.get("cookies")
    source: Mapping[str, Any] = raw_cookies if isinstance(raw_cookies, Mapping) else record
    cookies: dict[str, str] = {}
    for key, value in source.items():
        if key in _NON_COOKIE_FIELDS:
            continue
        if not isinstance(key, str) or not isinstance(value, str):
            continue
        if any(char in value for char in "\r\n") or any(char in key for char in "\r\n;="):
            continue
        cookies[key] = value
    return cookies


def build_cookie_header_from_dict(cookies: Mapping[str, Any]) -> str:
    """Serialize sanitized cookies into a Cookie request header."""
    cleaned = unwrap_cookie_dict(cookies)
    return "; ".join(f"{key}={value}" for key, value in cleaned.items())


def _extract_cookies_or_raise(record: Any, provider_name: str) -> dict[str, str]:
    if not isinstance(record, Mapping):
        raise AccountPaused(f"{provider_name} session credentials are invalid")
    cookies = unwrap_cookie_dict(record)
    if not cookies:
        raise AccountPaused(f"{provider_name} session cookies are missing")
    return cookies


def read_account_cookies(store: Any, *, provider_name: str = "Provider") -> dict[str, str]:
    """Load saved session cookies synchronously, raising AccountPaused if missing."""
    try:
        record = read_session(store)
    except (FileNotFoundError, AccountPaused, OSError):
        raise AccountPaused(f"{provider_name} session credentials are missing") from None
    return _extract_cookies_or_raise(record, provider_name)


async def async_read_account_cookies(
    store: Any, *, provider_name: str = "Provider"
) -> dict[str, str]:
    """Load saved session cookies asynchronously, raising AccountPaused if missing."""
    try:
        record = await async_read_session(store)
    except (FileNotFoundError, AccountPaused, OSError):
        raise AccountPaused(f"{provider_name} session credentials are missing") from None
    return _extract_cookies_or_raise(record, provider_name)


def parse_json_ws_message(message: str | bytes) -> dict[str, Any] | None:
    """Parse a text WebSocket frame into a JSON dictionary, ignoring non-JSON frames."""
    if not isinstance(message, str):
        return None
    try:
        payload = json_loads(message)
    except ValueError:
        return None
    return payload if isinstance(payload, dict) else None


class WSConnectionClosed(Exception):
    """Normalized WebSocket closed signal carrying optional close code."""

    def __init__(self, code: int | None = None, reason: str = "") -> None:
        super().__init__(reason or f"WebSocket closed ({code})")
        self.code = code
        self.reason = reason


class WSReceiveTimeout(TimeoutError):
    """Raised when a timed WebSocket receive poll elapses with no frame."""


def _decode_ws_item(item: Any, ws: Any, curl_ws_flag: Any) -> str | bytes:
    if isinstance(item, tuple) and len(item) == 2:
        payload, flags = item
        if flags & curl_ws_flag.CLOSE:
            code = getattr(ws, "close_code", None)
            if code is None and isinstance(payload, (bytes, bytearray)) and len(payload) >= 2:
                code = int.from_bytes(payload[:2], "big")
            raise WSConnectionClosed(code)
        if flags & curl_ws_flag.TEXT:
            return (
                payload.decode("utf-8", errors="replace")
                if isinstance(payload, bytes)
                else str(payload)
            )
        return bytes(payload) if isinstance(payload, (bytearray, memoryview)) else payload
    if isinstance(item, str):
        return item
    if isinstance(item, (bytes, bytearray, memoryview)):
        return bytes(item)
    raise TranscriptionError("Received unsupported WebSocket message payload")


class AsyncWebSocketHandle:
    """Thin adapter normalizing curl_cffi AsyncWebSocket and mock async test sockets."""

    def __init__(self, ws: Any, *, owns_session: Any = None) -> None:
        self._ws = ws
        self._session = owns_session

    async def send_text(self, text: str) -> None:
        if hasattr(self._ws, "send_text"):
            await self._ws.send_text(text)
        elif hasattr(self._ws, "send_str"):
            await self._ws.send_str(text)
        else:
            await self._ws.send(text)

    async def send_bytes(self, data: bytes) -> None:
        if hasattr(self._ws, "send_bytes"):
            await self._ws.send_bytes(data)
        elif hasattr(self._ws, "send_binary"):
            await self._ws.send_binary(data)
        else:
            await self._ws.send(data)

    async def recv_message(self, *, timeout: float | None = None) -> str | bytes:
        from curl_cffi.const import CurlWsFlag
        from curl_cffi.requests.websockets import WebSocketClosed, WebSocketError, WebSocketTimeout

        try:
            item = (
                await self._ws.recv(timeout=timeout)
                if timeout is not None
                else await self._ws.recv()
            )
        except WebSocketTimeout as error:
            raise WSReceiveTimeout from error
        except WebSocketClosed as error:
            raise WSConnectionClosed(
                getattr(error, "code", None) or getattr(self._ws, "close_code", None),
                str(error),
            ) from error
        except WebSocketError as error:
            raise TranscriptionError(f"WebSocket transport error: {error}") from error
        return _decode_ws_item(item, self._ws, CurlWsFlag)

    async def close(self, code: int = 1000, reason: str = "") -> None:
        with contextlib.suppress(Exception):
            if hasattr(self._ws, "close"):
                await self._ws.close(code, reason.encode("utf-8") if reason else b"")
        if self._session is not None:
            with contextlib.suppress(Exception):
                await self._session.close()


class SyncWebSocketHandle:
    """Thin adapter normalizing curl_cffi blocking WebSocket and mock sync test sockets."""

    def __init__(self, ws: Any, *, owns_session: Any = None) -> None:
        self._ws = ws
        self._session = owns_session

    def send_text(self, text: str) -> None:
        if hasattr(self._ws, "send_text"):
            self._ws.send_text(text)
        elif hasattr(self._ws, "send_str"):
            self._ws.send_str(text)
        else:
            self._ws.send(text)

    def send_bytes(self, data: bytes) -> None:
        if hasattr(self._ws, "send_bytes"):
            self._ws.send_bytes(data)
        elif hasattr(self._ws, "send_binary"):
            self._ws.send_binary(data)
        else:
            self._ws.send(data)

    def recv_message(self, *, timeout: float | None = None) -> str | bytes:
        from curl_cffi.const import CurlWsFlag
        from curl_cffi.requests.websockets import WebSocketClosed, WebSocketError, WebSocketTimeout

        try:
            item = self._ws.recv(timeout=timeout) if timeout is not None else self._ws.recv()
        except WebSocketTimeout as error:
            raise WSReceiveTimeout from error
        except WebSocketClosed as error:
            raise WSConnectionClosed(
                getattr(error, "code", None) or getattr(self._ws, "close_code", None),
                str(error),
            ) from error
        except WebSocketError as error:
            raise TranscriptionError(f"WebSocket transport error: {error}") from error
        return _decode_ws_item(item, self._ws, CurlWsFlag)

    def close(self, code: int = 1000, reason: str = "") -> None:
        with contextlib.suppress(Exception):
            if hasattr(self._ws, "close"):
                self._ws.close(code, reason.encode("utf-8") if reason else b"")
        if self._session is not None:
            with contextlib.suppress(Exception):
                self._session.close()


def _map_ws_connect_error(error: Exception) -> AccountPaused | TranscriptionError:
    status = getattr(getattr(error, "response", None), "status_code", None)
    if status in (401, 403):
        return AccountPaused("Provider rejected audio WebSocket authentication")
    return TranscriptionError(f"Failed to connect audio WebSocket: {error}")


@asynccontextmanager
async def open_async_ws(
    url: str,
    *,
    headers: dict[str, str] | None = None,
    cookies: dict[str, str] | None = None,
    timeout: float = 15.0,
    ws_factory: Any = None,
) -> AsyncIterator[AsyncWebSocketHandle]:
    """Open an async WebSocket connection using curl_cffi Chrome impersonation or a test factory."""
    if ws_factory is not None:
        ws = ws_factory(url, headers=headers or {}, cookies=cookies or {}, timeout=timeout)
        if hasattr(ws, "__aenter__"):
            async with ws as entered:
                yield AsyncWebSocketHandle(entered)
            return
        if callable(getattr(ws, "close", None)):
            handle = AsyncWebSocketHandle(ws)
            try:
                yield handle
            finally:
                await handle.close()
            return
        yield AsyncWebSocketHandle(ws)
        return

    from curl_cffi.requests import AsyncSession
    from curl_cffi.requests.exceptions import RequestException
    from curl_cffi.requests.websockets import WebSocketError

    from .async_http import _async_prepare_curl_session

    session = AsyncSession(impersonate="chrome", trust_env=False, timeout=timeout)
    async with session:
        try:
            parsed = urlsplit(url)
            if parsed.hostname:
                await _async_prepare_curl_session(
                    session,
                    parsed.hostname,
                    parsed.port or (443 if parsed.scheme == "wss" else 80),
                    timeout=timeout,
                )
            ws_ctx = session.ws_connect(
                url,
                headers=headers,
                cookies=cookies,
                timeout=timeout,
                impersonate="chrome",
            )
            async with ws_ctx as ws:
                yield AsyncWebSocketHandle(ws)
        except (WebSocketError, RequestException, WebAIProviderError) as error:
            raise _map_ws_connect_error(error) from error


@contextmanager
def open_sync_ws(
    url: str,
    *,
    headers: dict[str, str] | None = None,
    cookies: dict[str, str] | None = None,
    timeout: float = 15.0,
    ws_factory: Any = None,
) -> Iterator[SyncWebSocketHandle]:
    """Open a blocking WebSocket connection using curl_cffi Chrome impersonation or a test factory."""
    if ws_factory is not None:
        ws = ws_factory(url, headers=headers or {}, cookies=cookies or {}, timeout=timeout)
        if hasattr(ws, "__enter__"):
            with ws as entered:
                yield SyncWebSocketHandle(entered)
            return
        handle = SyncWebSocketHandle(ws)
        try:
            yield handle
        finally:
            handle.close()
        return

    from curl_cffi.requests import Session
    from curl_cffi.requests.exceptions import RequestException
    from curl_cffi.requests.websockets import WebSocketError

    from .network import _prepare_curl_session

    session = Session(impersonate="chrome", trust_env=False, timeout=timeout)
    with session:
        try:
            parsed = urlsplit(url)
            if parsed.hostname:
                _prepare_curl_session(
                    session,
                    parsed.hostname,
                    parsed.port or (443 if parsed.scheme == "wss" else 80),
                )
            ws = session.ws_connect(
                url,
                headers=headers,
                cookies=cookies,
                timeout=timeout,
                impersonate="chrome",
            )
        except (WebSocketError, RequestException, WebAIProviderError) as error:
            raise _map_ws_connect_error(error) from error
        handle = SyncWebSocketHandle(ws)
        try:
            yield handle
        finally:
            handle.close()


__all__ = [
    "AsyncWebSocketHandle",
    "SyncWebSocketHandle",
    "WSConnectionClosed",
    "WSReceiveTimeout",
    "async_prepare_pcm16",
    "async_read_account_cookies",
    "build_cookie_header_from_dict",
    "chunk_bytes",
    "detect_audio_format",
    "downmix_pcm16_to_mono",
    "encode_wav_pcm16",
    "extract_wav_pcm16",
    "inspect_audio_bytes",
    "open_async_ws",
    "open_sync_ws",
    "parse_json_ws_message",
    "prepare_pcm16",
    "read_account_cookies",
    "read_audio_bytes",
    "resample_pcm16",
    "unwrap_cookie_dict",
    "validate_positive_finite",
]
