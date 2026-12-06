# SPDX-License-Identifier: Apache-2.0
"""FrameReader resynchronisation: oversize LEN and a corrupted in-range LEN.

No ANT message is longer than MAX_SIZE_VALUE, so a LEN above it is a false
SYNC and must be skipped at once rather than waited on. A checksum failure
must drop only the SYNC byte: a corrupted LEN can claim a span that covers
the next real frame, and that frame must still come out.
"""
from __future__ import annotations

import contextlib
import io
import os
import sys
import time
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from ant_wire import MAX_SIZE_VALUE, SYNC_TX, frame  # noqa: E402

try:
    import ant_ep_order
    import ant_probe
    import usb.core
except SystemExit:  # pyusb missing: ant_probe exits rather than raising
    ant_probe = None
except ImportError:
    ant_probe = None

VALID = frame(0x54, bytes([0x08, 0x03, 0x00, 0xBA, 0x36, 0x00]))
VALID_PARSED = (0x54, bytes([0x08, 0x03, 0x00, 0xBA, 0x36, 0x00]))


class FakeDev:
    """Serves scripted bulk-IN chunks, then times out like an idle dongle."""

    def __init__(self, chunks):
        self.chunks = list(chunks)

    def read(self, ep, size, timeout=None):
        if self.chunks:
            return self.chunks.pop(0)
        raise usb.core.USBTimeoutError("timed out")


@unittest.skipIf(ant_probe is None, "pyusb is not installed")
class FrameReaderResync(unittest.TestCase):
    def next_frame(self, chunks, budget_s=2.0):
        reader = ant_probe.FrameReader(FakeDev(chunks), timeout_ms=1)
        start = time.monotonic()
        with contextlib.redirect_stdout(io.StringIO()):
            got = reader.next_frame(start + budget_s)
        return reader, got, time.monotonic() - start

    def test_oversize_len_is_skipped_without_waiting(self):
        reader, got, elapsed = self.next_frame(
            [bytes([SYNC_TX, 0xFF, 0x11, 0x22]) + VALID])
        self.assertEqual(got, VALID_PARSED)
        self.assertLess(elapsed, 1.0)
        self.assertGreaterEqual(reader.discarded_bytes, 1)
        self.assertEqual(reader.checksum_errors, 0)

    def test_oversize_header_split_across_chunks(self):
        reader, got, _ = self.next_frame(
            [bytes([0x00, SYNC_TX, MAX_SIZE_VALUE + 1]), VALID])
        self.assertEqual(got, VALID_PARSED)

    def test_corrupted_len_covering_the_next_frame_still_yields_it(self):
        # LEN 0x08 claims 12 bytes: the bad header's 2 bytes plus all 10 of the
        # valid frame behind it. The checksum fails; the valid frame survives.
        bad = bytes([SYNC_TX, 0x08])
        self.assertGreater(0x08 + 4, len(bad))
        self.assertLessEqual(0x08 + 4, len(bad) + len(VALID))
        reader, got, _ = self.next_frame([bad + VALID])
        self.assertEqual(got, VALID_PARSED)
        self.assertEqual(reader.checksum_errors, 1)
        # The SYNC byte is counted as the checksum error, not again as a
        # discard; only the stray LEN byte is hunted past.
        self.assertEqual(reader.discarded_bytes, 1)

    def test_incomplete_false_span_on_an_idle_stream_yields_the_frame(self):
        # LEN 0x0A claims 14 bytes but only 12 are buffered and the dongle
        # then goes quiet: the complete frame behind must not be lost.
        bad = bytes([SYNC_TX, 0x0A])
        self.assertGreater(0x0A + 4, len(bad) + len(VALID))
        reader, got, elapsed = self.next_frame([bad + VALID])
        self.assertEqual(got, VALID_PARSED)
        self.assertLess(elapsed, 1.0)
        self.assertEqual(reader.discarded_bytes, 2)

    def test_len_at_max_size_value_is_accepted(self):
        payload = bytes(range(MAX_SIZE_VALUE))
        big = frame(0x4E, payload)
        self.assertEqual(len(big), MAX_SIZE_VALUE + 4)
        reader, got, _ = self.next_frame([big[:20], big[20:]])
        self.assertEqual(got, (0x4E, payload))
        self.assertEqual(reader.discarded_bytes, 0)

    def test_ep_order_read_frames_skips_oversize_len(self):
        chunks = [bytes([SYNC_TX, 0xFF, 0x33]) + VALID]

        def read_fn():
            return chunks.pop(0) if chunks else b""

        with contextlib.redirect_stdout(io.StringIO()):
            got = ant_ep_order.read_frames(
                read_fn, time.monotonic() + 1.0, VALID_PARSED[0])
        self.assertEqual(got, VALID_PARSED[1])


if __name__ == "__main__":
    unittest.main()
