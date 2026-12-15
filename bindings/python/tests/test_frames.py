"""Protocol framing parity across byte boundaries and resource limits."""

import json
import unittest
from unittest.mock import patch

from webaiprovider.errors import FrameDecodeError
from webaiprovider.transport.frames import (
    JSPBFrameDecoder,
    SSEFrameDecoder,
    aiter_bounded_lines,
    iter_bounded_lines,
)


def sse_data(chunks, **limits):
    return [frame.data for frame in SSEFrameDecoder(**limits).decode(chunks)]


class FrameTests(unittest.TestCase):
    def test_jspb_defaults_accept_plain_packets_without_vendor_prefix(self):
        packet = [["hello", "🚀"]]
        payload = json.dumps(packet, ensure_ascii=False)
        wire = f"{len(payload.encode('utf-16-le')) // 2}\n{payload}".encode()
        wire = b"2\n[] \n" + wire + b"\n2\n{}"
        for split in range(len(wire) + 1):
            with self.subTest(split=split):
                decoder = JSPBFrameDecoder()
                frames = list(decoder.feed(wire[:split]))
                frames.extend(decoder.feed(wire[split:], final=True))
                self.assertEqual(frames, [[], packet, {}])

    def test_fragmented_jspb_fallback_limits_and_mixed_frames(self):
        with patch("webaiprovider.transport.frames.jspb._core", None):
            parser = JSPBFrameDecoder()
            text = "🚀abc" * 4096
            wire = f'{5 * 4096 + 2}\n"{text}"2\n[]'.encode()
            rows = []
            for start in range(0, len(wire), 31):
                rows.extend(parser.feed(wire[start : start + 31]))
            self.assertEqual(rows, [text, []])
            for data in (b"00000000002\n[]", "٢\n[]".encode(), b"4\n  "):
                with self.subTest(data=data), self.assertRaises(FrameDecodeError):
                    list(JSPBFrameDecoder().feed(data, final=True))

    def test_sse_fields_and_utf8_survive_every_chunk_boundary(self):
        wire = (
            "\ufeff:keepalive\r\nid: 123\revent: delta\nretry: 50\ndata: Türkçe 🚀\r\n\r\n".encode()
        )
        for split in range(len(wire) + 1):
            with self.subTest(split=split):
                frames = list(SSEFrameDecoder().decode((wire[:split], wire[split:])))
                self.assertEqual(len(frames), 1)
                self.assertEqual(
                    (frames[0].data, frames[0].event, frames[0].id, frames[0].retry),
                    ("Türkçe 🚀", "delta", "123", 50),
                )

    def test_sse_replaces_truncated_utf8_once_and_resets_before_yield(self):
        parser = SSEFrameDecoder()
        list(parser.feed_line(b"event: delta"))
        list(parser.feed_line(b"data: x\xf0\x9f"))
        first = next(parser.feed_line(b""))
        self.assertEqual((first.data, first.event), ("x\ufffd", "delta"))
        self.assertEqual(list(parser.feed(b"data: y\n\n")), [("y", "message", None, None)])

    def test_sse_strict_utf8_and_final_unterminated_data(self):
        self.assertEqual(sse_data((b"data: final",)), ["final"])
        with self.assertRaisesRegex(FrameDecodeError, "UTF-8"):
            list(SSEFrameDecoder(utf8_errors="strict").decode((b"data: \xff\n\n",)))

    def test_frames_handle_utf8_boundaries_lengths_and_multiple_packets(self):
        frames = [
            [["wrb.fr", None, json.dumps(["Türkçe 🛰️"])]],
            [["wrb.fr", None, json.dumps(["ikinci çerçeve"])]],
        ]

        def encode(rows):
            payload = json.dumps(rows, ensure_ascii=False, separators=(",", ":"))
            size = len(("\n" + payload).encode("utf-16-le")) // 2
            return f"{size}\n{payload}"

        wire = (")]}'\n\n" + "".join(encode(frame) for frame in frames) + "\n").encode()
        parser = JSPBFrameDecoder(prefix=")]}'", length_includes_separator=True)
        output = []
        for byte in wire:
            output.extend(parser.feed(bytes([byte])))
        output.extend(parser.feed(b"", final=True))
        self.assertEqual(output, frames)
        self.assertEqual(parser.pending, "")

    def test_frame_size_and_invalid_json_are_rejected(self):
        with self.assertRaises(FrameDecodeError):
            list(JSPBFrameDecoder().feed(b"9" * 5000 + b"\n"))
        with self.assertRaises(FrameDecodeError):
            list(JSPBFrameDecoder(prefix=")]}'", length_includes_separator=True).feed(b"8388609\n"))
        with self.assertRaises(FrameDecodeError):
            list(
                JSPBFrameDecoder(prefix=")]}'", length_includes_separator=True).feed(
                    b"10\n[[invalid", final=True
                )
            )

    def test_frames_fast_path_and_astral_planes(self):

        def encode(rows):
            payload = json.dumps(rows, ensure_ascii=False, separators=(",", ":"))
            size = len(("\n" + payload).encode("utf-16-le")) // 2
            return f"{size}\n{payload}"

        frames = JSPBFrameDecoder(prefix=")]}'", length_includes_separator=True)
        frame = [["test", "Merhaba dünya! 🚀"]]
        wire = (")]}'\n\n" + encode(frame) + "\n").encode()
        parsed = list(frames.feed(wire, final=True))
        self.assertEqual(len(parsed), 1)
        self.assertEqual(parsed[0][0][1], "Merhaba dünya! 🚀")

    def test_jspb_rejects_frame_ending_inside_a_surrogate_pair(self):
        with self.assertRaisesRegex(FrameDecodeError, "UTF-16 length is invalid"):
            list(JSPBFrameDecoder().feed('2\n"🚀"'.encode(), final=True))

    def test_sse_parser_keeps_valid_json_data_lines_in_one_event(self):

        payload = b'data: {"a":1}\ndata: {"b":2}\n\n'
        self.assertEqual(list(sse_data([payload])), ['{"a":1}\n{"b":2}'])

    def test_sse_event_limit_counts_utf8_bytes(self):
        chunks = (
            b"data: ",
            ("é" * 600_000).encode(),
            b"\n",
            b"data: ",
            ("é" * 400_001).encode(),
            b"\n\n",
        )

        with self.assertRaisesRegex(FrameDecodeError, "size limit"):
            list(sse_data(chunks))

    def test_sse_payload_limits_exclude_bom_and_include_separators(self):
        for data, expected in (
            (b"data:a\ndata:b\ndata:c\n\n", "a\nb\nc"),
            (b"data: abcde\n\n", "abcde"),
        ):
            for prefix in (b"", b"\xef\xbb\xbf"):
                wire = prefix + data
                for split in range(len(wire) + 1):
                    with self.subTest(prefix=prefix, split=split, data=data):
                        chunks = (wire[:split], wire[split:])
                        self.assertEqual(sse_data(chunks, max_event_bytes=5), [expected])
                        with self.assertRaisesRegex(FrameDecodeError, "size limit"):
                            sse_data(chunks, max_event_bytes=4)

    def test_sse_parser_handles_split_data_prefix_and_crlf(self):
        chunks = (b"da", b'ta:{"text":"hello"}\r', b"\n\r", b"\n")

        self.assertEqual(list(sse_data(chunks)), ['{"text":"hello"}'])

    def test_sse_event_line_limit_bounds_empty_data_lines(self):
        chunks = (b"data:\n" * 4) + b"\n"

        with self.assertRaisesRegex(FrameDecodeError, "data line limit"):
            sse_data((chunks,), max_data_lines=2)

    def test_sse_event_limit_stops_before_consuming_an_unbounded_line(self):
        consumed = 0

        def chunks():
            nonlocal consumed
            yield b"data: "
            for _ in range(100):
                consumed += 1
                yield b"x" * (64 * 1024)

        with self.assertRaisesRegex(FrameDecodeError, "size limit"):
            list(sse_data(chunks()))

        self.assertLess(consumed, 100)


class BoundedLinesTests(unittest.IsolatedAsyncioTestCase):
    async def test_sync_and_async_readers_share_boundaries_and_limits(self):
        wire = "é\r\n\nend".encode()
        cases = (
            ([wire], {"max_line_bytes": 4}, ["é", "", "end"]),
            ([wire[:1], wire[1:3], wire[3:]], {"max_line_bytes": 4}, ["é", "", "end"]),
            ([b"abc\r\n"], {"max_line_bytes": 3}, None),
            ([b"early\n", b"too-long"], {"max_line_bytes": 5}, None),
            ([b"early\n", b"late"], {"max_stream_bytes": 8}, None),
            ([b"broken: \xff"], {}, None),
        )
        for chunks, limits, expected in cases:
            with self.subTest(chunks=chunks, limits=limits):

                async def asynchronous_chunks(chunks=chunks):
                    for chunk in chunks:
                        yield chunk

                if expected is None:
                    with self.assertRaises(FrameDecodeError):
                        list(iter_bounded_lines(chunks, **limits))
                    with self.assertRaises(FrameDecodeError):
                        [
                            line
                            async for line in aiter_bounded_lines(asynchronous_chunks(), **limits)
                        ]
                else:
                    self.assertEqual(list(iter_bounded_lines(chunks, **limits)), expected)
                    self.assertEqual(
                        [
                            line
                            async for line in aiter_bounded_lines(asynchronous_chunks(), **limits)
                        ],
                        expected,
                    )
