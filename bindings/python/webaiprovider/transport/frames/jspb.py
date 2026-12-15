"""Length-prefixed UTF-16-counted JSON/JSPB framing."""

import codecs
import re
from collections.abc import Iterator
from io import StringIO
from typing import Any

from ..._native_bridge import _core
from ...core.json import json_loads
from ...errors import FrameDecodeError


class JSPBFrameDecoder:
    """Decode length-prefixed JSON/JSPB frames incrementally."""

    _LENGTH_MARKER = re.compile(r"([0-9]{1,10})\n")
    _SCAN_CHARS = 64 * 1024

    def __init__(
        self,
        *,
        prefix: str = "",
        max_frame_units: int = 8 * 1024 * 1024,
        length_includes_separator: bool = False,
    ):
        if max_frame_units <= 0:
            raise ValueError("max_frame_units must be positive")
        self.prefix = prefix
        self.max_frame_units = max_frame_units
        self.length_includes_separator = length_includes_separator
        self._native = (
            _core.JspbDecoder(
                prefix=prefix,
                max_frame_units=max_frame_units,
                length_includes_separator=length_includes_separator,
            )
            if _core is not None
            else None
        )
        self.decoder = codecs.getincrementaldecoder("utf-8")()
        self.pending = ""
        self._offset = 0
        self.expected_units = None
        self.payload_start = 0
        self.scanned_chars = 0
        self.scanned_units = 0
        self._partial: StringIO | None = None
        self.prefix_checked = False

    def feed(self, data: bytes, final: bool = False) -> Iterator[Any]:
        if self._native is not None:
            try:
                raw_frames = self._native.feed(bytes(data), final=final)
            except _core.CoreError as error:
                raise FrameDecodeError(str(getattr(error, "message", None) or error)) from None
        else:
            raw_frames = self._feed_text(data, final)
        for payload in raw_frames:
            try:
                rows = json_loads(payload)
            except ValueError as error:
                raise FrameDecodeError("JSPB stream format has changed") from error
            yield rows

    def _feed_text(self, data: bytes, final: bool) -> Iterator[str]:
        try:
            self.pending += self.decoder.decode(data, final=final)
        except UnicodeDecodeError as error:
            raise FrameDecodeError("JSPB stream contains invalid UTF-8") from error

        self._strip_prefix()
        while self.expected_units is not None or self._read_length_marker():
            complete = self._scan_payload()
            self._offset = self.payload_start + self.scanned_chars
            payload = self.pending[self.payload_start : self._offset]
            if not complete:
                if self._partial is None:
                    self._partial = StringIO()
                self._partial.write(payload)
                self.payload_start = self.scanned_chars = 0
                break
            if self._partial is not None:
                self._partial.write(payload)
                payload = self._partial.getvalue()
                self._partial = None
            self.expected_units = None
            self.payload_start = self.scanned_chars = self.scanned_units = 0
            yield payload

        # Discard consumed frames once, even when a chunk contains thousands.
        if self._offset:
            self.pending = self.pending[self._offset :]
            self._offset = 0
        if len(self.pending) > self.max_frame_units + 16:
            raise FrameDecodeError("JSPB stream frame exceeds the size limit")
        if final and (self.expected_units is not None or self.pending.strip()):
            raise FrameDecodeError("JSPB stream ended with an incomplete frame")

    def _strip_prefix(self):
        if self.prefix_checked:
            return
        if len(self.pending) < len(self.prefix) and self.prefix.startswith(self.pending):
            return
        if self.pending.startswith(self.prefix):
            self.pending = self.pending[len(self.prefix) :].lstrip()
        self.prefix_checked = True

    def _read_length_marker(self):
        if not self.prefix_checked:
            return False
        while self._offset < len(self.pending) and self.pending[self._offset].isspace():
            self._offset += 1
        if self._offset == len(self.pending):
            return False
        match = self._LENGTH_MARKER.match(self.pending, self._offset)
        if match is None:
            tail = self.pending[self._offset : self._offset + 11]
            if len(tail) <= 10 and tail.isascii() and tail.isdecimal():
                return False
            if tail[0].isdigit() and "\n" not in tail:
                raise FrameDecodeError("JSPB stream frame length is invalid")
            raise FrameDecodeError("JSPB stream frame length field is invalid")

        length = int(match.group(1))
        if not 1 <= length <= self.max_frame_units:
            raise FrameDecodeError("JSPB stream frame exceeds the size limit")
        self.expected_units = length
        # Some protocols include the separator in their UTF-16 frame length.
        self.payload_start = match.end() - int(self.length_includes_separator)
        return True

    def _scan_payload(self) -> bool:
        expected = self.expected_units
        if expected is None:
            raise FrameDecodeError("JSPB frame length is missing")
        index = self.payload_start
        needed_units = expected - self.scanned_units
        pending = self.pending
        end = len(pending)
        if pending.isascii():
            size = min(needed_units, end - index)
            self.scanned_chars = size
            self.scanned_units += size
            return size == needed_units
        while needed_units and index < end:
            chunk = pending[index : index + min(needed_units, self._SCAN_CHARS)]
            chars = units = len(chunk)
            if not chunk.isascii():
                encoded = chunk.encode("utf-16-le")
                units = len(encoded) // 2
                if units > needed_units:
                    # A single trailing BMP character can be dropped without decoding again.
                    if units == needed_units + 1 and ord(chunk[-1]) <= 0xFFFF:
                        chars -= 1
                    else:
                        try:
                            chars = len(encoded[: needed_units * 2].decode("utf-16-le"))
                        except UnicodeDecodeError as error:
                            raise FrameDecodeError(
                                "JSPB stream frame UTF-16 length is invalid"
                            ) from error
                    units = needed_units
            index += chars
            needed_units -= units
        self.scanned_chars = index - self.payload_start
        self.scanned_units = expected - needed_units
        return needed_units == 0
