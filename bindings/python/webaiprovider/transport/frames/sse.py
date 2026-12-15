"""Bounded incremental Server-Sent Events framing."""

import re
from collections.abc import AsyncIterable, AsyncIterator, Iterable, Iterator
from typing import NamedTuple, overload

from ..._native_bridge import _core
from ...core.timing import _STREAM_PAUSED, _StreamPause
from ...errors import FrameDecodeError

_LINE_END = re.compile(rb"\r\n|\r|\n")


class SSEFrame(NamedTuple):
    data: str
    event: str = "message"
    id: str | None = None
    retry: int | None = None


class SSEFrameDecoder:
    def __init__(
        self,
        *,
        max_event_bytes: int = 2_000_000,
        max_data_lines: int = 65_536,
        utf8_errors: str = "replace",
    ):
        if max_event_bytes <= 0 or max_data_lines <= 0:
            raise ValueError("SSE frame limits must be positive")
        self.max_event_bytes = max_event_bytes
        self.max_data_lines = max_data_lines
        self.utf8_errors = utf8_errors
        self._native = (
            _core.SseDecoder(
                max_event_bytes=max_event_bytes,
                max_data_lines=max_data_lines,
                strict_utf8=(utf8_errors == "strict"),
            )
            if _core is not None and utf8_errors in ("replace", "strict")
            else None
        )
        self._line = bytearray()
        self._data = []
        self._size = 0
        self._skip_lf = False
        self._first_line = True
        self._event = "message"
        self._id = None
        self._retry = None

    def _append(self, piece):
        length = len(self._line)
        is_data = self._line.startswith(b"data:")
        if not is_data and length < 5:
            is_data = bytes(self._line) + piece[: 5 - length] == b"data:"
        if is_data:
            value_size = max(0, length + len(piece) - 5)
            start = max(0, 5 - length)
            first = self._line[5:6] if length > 5 else piece[start : start + 1]
            value_size -= first == b" "
            if self._size + bool(self._data) + value_size > self.max_event_bytes:
                raise FrameDecodeError("SSE event payload exceeds the size limit")
        if length + len(piece) > self.max_event_bytes + (9 if self._first_line else 6):
            raise FrameDecodeError("SSE line exceeds the size limit")
        self._line.extend(piece)

    def feed_line(self, line: bytes | str) -> Iterator[SSEFrame]:
        """Consume one line without its CR/LF terminator."""
        raw = line.encode("utf-8") if isinstance(line, str) else line
        if self._native is not None:
            yield from self.feed(raw + b"\n", final=False)
            return
        if self._first_line:
            raw = raw.removeprefix(b"\xef\xbb\xbf")
            self._first_line = False
        if len(raw) > self.max_event_bytes + 6:
            raise FrameDecodeError("SSE line exceeds the size limit")
        if not raw:
            frame = None
            if self._data:
                frame = SSEFrame("\n".join(self._data), self._event, self._id, self._retry)
                self._data.clear()
                self._size = 0
            self._event = "message"
            self._retry = None
            if frame is not None:
                yield frame
            return
        if raw.startswith(b":"):
            return
        field, _, value = raw.partition(b":")
        if value.startswith(b" "):
            value = value[1:]
        if field == b"data":
            if len(self._data) >= self.max_data_lines:
                raise FrameDecodeError("SSE event exceeds the data line limit")
            value_size = len(value) + bool(self._data)
            if self._size + value_size > self.max_event_bytes:
                raise FrameDecodeError("SSE event payload exceeds the size limit")
            try:
                self._data.append(value.decode("utf-8", errors=self.utf8_errors))
            except UnicodeDecodeError as error:
                raise FrameDecodeError("SSE stream contains invalid UTF-8") from error
            self._size += value_size
        elif field == b"event":
            self._event = value.decode("utf-8", errors="replace") or "message"
        elif field == b"id" and b"\x00" not in value:
            self._id = value.decode("utf-8", errors="replace")
        elif field == b"retry" and len(value) <= 10 and value.isdigit():
            self._retry = int(value)

    def feed(self, chunk: bytes, *, final: bool = False) -> Iterator[SSEFrame]:
        if self._native is not None:
            try:
                frames = self._native.feed(bytes(chunk), final=final)
            except _core.CoreError as error:
                raise FrameDecodeError(str(getattr(error, "message", None) or error)) from None
            for data, event, frame_id, retry in frames:
                yield SSEFrame(data, event, frame_id, retry)
            return
        offset = 0
        if self._skip_lf and chunk:
            self._skip_lf = False
            offset = int(chunk[0] == 10)
        if not final and chunk.find(b"\n", offset) < 0 and chunk.find(b"\r", offset) < 0:
            self._append(chunk[offset:])
            return
        for match in _LINE_END.finditer(chunk, offset):
            raw = chunk[offset : match.start()]
            if self._line:
                self._append(raw)
                raw = bytes(self._line)
                self._line.clear()
            yield from self.feed_line(raw)
            offset = match.end()
            self._skip_lf = chunk[match.start()] == 13 and offset == len(chunk)
        if offset < len(chunk):
            self._append(chunk[offset:])
        if final:
            if self._line:
                raw = bytes(self._line)
                self._line.clear()
                yield from self.feed_line(raw)
            yield from self.feed_line(b"")

    @overload
    def decode(self, chunks: Iterable[bytes]) -> Iterator[SSEFrame]: ...

    @overload
    def decode(
        self, chunks: Iterable[bytes | _StreamPause]
    ) -> Iterator[SSEFrame | _StreamPause]: ...

    def decode(self, chunks: Iterable[bytes | _StreamPause]) -> Iterator[SSEFrame | _StreamPause]:
        for chunk in chunks:
            if chunk is _STREAM_PAUSED:
                yield chunk
            else:
                yield from self.feed(chunk)
        yield from self.feed(b"", final=True)

    async def decode_async(self, chunks: AsyncIterable[bytes]) -> AsyncIterator[SSEFrame]:
        async for chunk in chunks:
            for frame in self.feed(chunk):
                yield frame
        for frame in self.feed(b"", final=True):
            yield frame


class _BoundedLineDecoder:
    def __init__(self, max_line_bytes: int, max_stream_bytes: int, error_label: str):
        if max_line_bytes <= 0 or max_stream_bytes <= 0:
            raise ValueError("Stream line and byte limits must be positive")
        self.max_line_bytes = max_line_bytes
        self.max_stream_bytes = max_stream_bytes
        self.error_label = error_label
        self.buffer = bytearray()
        self.total = 0

    def decode(self, line: bytes | bytearray) -> str:
        try:
            return line.decode("utf-8")
        except UnicodeDecodeError:
            raise FrameDecodeError(f"{self.error_label} response format has changed") from None

    def flush(self) -> str:
        line = self.decode(self.buffer)
        self.buffer.clear()
        return line

    def feed(self, chunk: bytes) -> Iterator[str]:
        self.total += len(chunk)
        if self.total > self.max_stream_bytes:
            raise FrameDecodeError(f"{self.error_label} response exceeds the size limit")
        buffer = self.buffer
        max_line_bytes = self.max_line_bytes
        start = 0
        while (end := chunk.find(b"\n", start)) >= 0:
            if len(buffer) + end - start > max_line_bytes:
                raise FrameDecodeError(f"{self.error_label} response exceeds the size limit")
            if not buffer:
                stop = end - 1 if end > start and chunk[end - 1] == 13 else end
                yield self.decode(chunk[start:stop])
            else:
                buffer.extend(chunk[start:end])
                if buffer[-1] == 13:
                    buffer.pop()
                yield self.flush()
            start = end + 1
        if len(buffer) + len(chunk) - start > max_line_bytes:
            raise FrameDecodeError(f"{self.error_label} response exceeds the size limit")
        if start < len(chunk):
            buffer.extend(chunk[start:])


def iter_bounded_lines(
    chunks: Iterable[bytes | _StreamPause],
    *,
    max_line_bytes: int = 1_048_576,
    max_stream_bytes: int = 64 * 1024 * 1024,
    error_label: str = "Stream",
) -> Iterator[str | _StreamPause]:
    """Decode UTF-8 lines from byte chunks within strict line and total byte caps."""
    decoder = _BoundedLineDecoder(max_line_bytes, max_stream_bytes, error_label)
    for chunk in chunks:
        if chunk is _STREAM_PAUSED:
            yield chunk
        else:
            yield from decoder.feed(chunk)
    if decoder.buffer:
        yield decoder.flush()


async def aiter_bounded_lines(
    chunks: AsyncIterable[bytes],
    *,
    max_line_bytes: int = 1_048_576,
    max_stream_bytes: int = 64 * 1024 * 1024,
    error_label: str = "Stream",
) -> AsyncIterator[str]:
    """Decode UTF-8 lines from async byte chunks within strict line and total byte caps."""
    decoder = _BoundedLineDecoder(max_line_bytes, max_stream_bytes, error_label)
    async for chunk in chunks:
        for line in decoder.feed(chunk):
            yield line
    if decoder.buffer:
        yield decoder.flush()
