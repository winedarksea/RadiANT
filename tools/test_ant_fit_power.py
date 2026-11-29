#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""Host tests for tools/ant_fit_power.py, the bench FIT reader.

The files are built here by a tiny FIT encoder with its own bitwise CRC-16, so
the reader's nibble-table CRC is checked against a second implementation.
"""

from __future__ import annotations

import io
import pathlib
import struct
import subprocess
import sys
import tempfile
import unittest

TOOLS = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))

import ant_fit_power as fp  # noqa: E402

UINT8, UINT16, UINT32, ENUM = 0x02, 0x84, 0x86, 0x00


def crc16_arc(data: bytes) -> int:
    """Bitwise CRC-16/ARC (poly 0xA001 reflected, init 0): the FIT CRC."""
    crc = 0
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


class FitWriter:
    """Just enough FIT to exercise the reader."""

    def __init__(self):
        self.body = bytearray()

    def define(self, local, global_num, fields, big=False, dev_fields=()):
        """fields: (number, size, base type); dev_fields: (num, size, idx)."""
        hdr = 0x40 | local | (0x20 if dev_fields else 0)
        self.body += bytes([hdr, 0, 1 if big else 0])
        self.body += struct.pack(">H" if big else "<H", global_num)
        self.body += bytes([len(fields)])
        for f in fields:
            self.body += bytes(f)
        if dev_fields:
            self.body += bytes([len(dev_fields)])
            for f in dev_fields:
                self.body += bytes(f)

    def data(self, local, payload: bytes):
        self.body += bytes([local & 0x0F]) + payload

    def compressed(self, local, offset, payload: bytes):
        self.body += bytes([0x80 | ((local & 3) << 5) | (offset & 0x1F)])
        self.body += payload

    def build(self, header_size=14, header_crc=True) -> bytes:
        hdr = struct.pack("<BBHI4s", header_size, 0x20, 2132, len(self.body),
                          b".FIT")
        if header_size >= 14:
            hdr += struct.pack("<H", crc16_arc(hdr) if header_crc else 0)
            hdr += b"\xA5" * (header_size - 14)     # a future header's tail
        out = hdr + bytes(self.body)
        return out + struct.pack("<H", crc16_arc(out))


REC = [(253, 4, UINT32), (7, 2, UINT16), (3, 1, UINT8)]   # ts, power, hr
REC_NO_TS = [(7, 2, UINT16), (3, 1, UINT8)]
T0 = 1_100_000_000          # FIT seconds (2024-11-09)


def rec(ts, power, hr=120, big=False):
    e = ">" if big else "<"
    return struct.pack(e + "IHB", ts, power, hr)


def rec_no_ts(power, hr=120):
    return struct.pack("<HB", power, hr)


def simple_file(header_size=14, header_crc=True):
    w = FitWriter()
    # a file_id message first (global 0) with a time_created timestamp
    # field number 4, which must not be taken for a record timestamp
    w.define(0, 0, [(0, 1, ENUM), (4, 4, UINT32)])
    w.data(0, struct.pack("<BI", 4, T0 - 100))
    w.define(1, 20, REC)
    for i in range(3):
        w.data(1, rec(T0 + i, 200 + i))
    return w.build(header_size, header_crc)


class TestCrc(unittest.TestCase):
    def test_check_value(self):
        self.assertEqual(fp.fit_crc(b"123456789"), 0xBB3D)
        self.assertEqual(crc16_arc(b"123456789"), 0xBB3D)


class TestRead(unittest.TestCase):
    def test_timestamps_and_power(self):
        recs = fp.read_records(simple_file())
        self.assertEqual(recs, [fp.Record(T0, 200), fp.Record(T0 + 1, 201),
                                fp.Record(T0 + 2, 202)])
        self.assertEqual(recs[0].unix, T0 + 631065600)

    def test_header_size_byte_is_honoured_beyond_14(self):
        self.assertEqual(len(fp.read_records(simple_file(header_size=16))),
                         3)
        data = bytearray(simple_file())
        data[0] = 11
        with self.assertRaises(fp.FitError):
            fp.read_records(bytes(data))

    def test_12_byte_header_and_zero_header_crc(self):
        self.assertEqual(len(fp.read_records(simple_file(header_size=12))), 3)
        self.assertEqual(len(fp.read_records(simple_file(header_crc=False))),
                         3)

    def test_compressed_timestamps(self):
        w = FitWriter()
        w.define(0, 20, REC)
        base = T0 - (T0 & 0x1F) + 30          # low five bits 30
        w.data(0, rec(base, 100))
        w.define(1, 20, REC_NO_TS)
        w.compressed(1, 31, rec_no_ts(110))   # +1
        w.compressed(1, 2, rec_no_ts(120))    # rolls over: +3 -> base+4
        w.compressed(1, 2, rec_no_ts(130))    # same offset: no change
        w.compressed(1, 9, rec_no_ts(140))    # +7
        recs = fp.read_records(w.build())
        self.assertEqual([(r.timestamp - base, r.power) for r in recs],
                         [(0, 100), (1, 110), (4, 120), (4, 130), (11, 140)])

    def test_compressed_before_any_timestamp_is_an_error(self):
        w = FitWriter()
        w.define(1, 20, REC_NO_TS)
        w.compressed(1, 3, rec_no_ts(110))
        with self.assertRaises(fp.FitError):
            fp.read_records(w.build())

    def test_invalid_power_is_none(self):
        w = FitWriter()
        w.define(0, 20, REC)
        w.data(0, rec(T0, 0xFFFF))
        w.data(0, rec(T0 + 1, 0))
        self.assertEqual([r.power for r in fp.read_records(w.build())],
                         [None, 0])

    def test_big_endian_definition(self):
        w = FitWriter()
        w.define(2, 20, REC, big=True)
        w.data(2, rec(T0, 0x0123, big=True))
        self.assertEqual(fp.read_records(w.build()), [fp.Record(T0, 0x0123)])

    def test_developer_fields_are_skipped(self):
        w = FitWriter()
        w.define(0, 20, REC, dev_fields=[(0, 3, 0), (1, 2, 0)])
        w.data(0, rec(T0, 250) + b"\xAA\xBB\xCC" + b"\xDD\xEE")
        w.data(0, rec(T0 + 1, 260) + b"\x00" * 5)
        self.assertEqual([r.power for r in fp.read_records(w.build())],
                         [250, 260])

    def test_local_type_redefined(self):
        w = FitWriter()
        w.define(0, 20, REC)
        w.data(0, rec(T0, 100))
        w.define(0, 21, [(253, 4, UINT32), (0, 1, ENUM)])   # event message
        w.data(0, struct.pack("<IB", T0 + 5, 0))
        w.define(0, 20, REC_NO_TS)
        w.data(0, rec_no_ts(150))     # takes the last timestamp seen
        self.assertEqual(fp.read_records(w.build()),
                         [fp.Record(T0, 100), fp.Record(T0 + 5, 150)])

    def test_chained_files(self):
        data = simple_file() + simple_file(header_size=12)
        self.assertEqual(len(fp.read_records(data)), 6)

    def test_undefined_local_type_is_an_error(self):
        w = FitWriter()
        w.data(3, b"\x00")
        with self.assertRaises(fp.FitError):
            fp.read_records(w.build())


class TestCrcFailures(unittest.TestCase):
    def test_file_crc_failure(self):
        data = bytearray(simple_file())
        data[-6] ^= 0x01                         # inside the last record
        with self.assertRaisesRegex(fp.FitError, "file CRC"):
            fp.read_records(bytes(data))
        # readable when asked to skip the check, and the flip shows
        recs = fp.read_records(bytes(data), check_crc=False)
        self.assertEqual(len(recs), 3)

    def test_trailing_crc_failure(self):
        data = bytearray(simple_file())
        data[-1] ^= 0x80
        with self.assertRaises(fp.FitError):
            fp.read_records(bytes(data))

    def test_header_crc_failure(self):
        data = bytearray(simple_file())
        data[12] ^= 0x01
        with self.assertRaisesRegex(fp.FitError, "header CRC"):
            fp.read_records(bytes(data))

    def test_truncated(self):
        data = simple_file()
        for n in (5, 13, len(data) - 1):
            with self.subTest(n=n):
                with self.assertRaises(fp.FitError):
                    fp.read_records(data[:n])

    def test_bad_signature(self):
        data = bytearray(simple_file(header_size=12))
        data[8:12] = b".FIX"
        with self.assertRaises(fp.FitError):
            fp.read_records(bytes(data))


class TestCompare(unittest.TestCase):
    def test_pairs_nearest_and_totals_without_verdict(self):
        recs = [fp.Record(T0 + i, 200) for i in range(4)]
        u = T0 + fp.FIT_EPOCH_UNIX
        trace = fp.read_trace_csv(io.StringIO(
            "unix_s,watts\n"
            f"{u + 0.2},190\n{u + 1.1},210\n{u + 2.4},205\n# gap\n"))
        rows, fit_j, trace_j = fp.compare(recs, trace, max_skew_s=0.5)
        self.assertEqual([r[2] for r in rows], [190, 210, 205, None])
        self.assertEqual((fit_j, trace_j), (600, 605))
        rows, _, _ = fp.compare(recs, trace, offset_s=10)
        self.assertTrue(all(r[2] is None for r in rows))

    def test_records_need_not_be_one_second_apart(self):
        # Records at 0, 2 and 5 s (smart recording): spans 2 s and 3 s.
        recs = [fp.Record(T0, 100), fp.Record(T0 + 2, 300),
                fp.Record(T0 + 5, 999)]
        u = T0 + fp.FIT_EPOCH_UNIX
        trace = [(u + 0.1, 110.0), (u + 2.0, 290.0), (u + 5.0, 1.0)]
        rows, fit_j, trace_j = fp.compare(recs, trace, max_skew_s=0.5)
        self.assertEqual([r[2] for r in rows], [110.0, 290.0, 1.0])
        self.assertEqual(fit_j, 100 * 2 + 300 * 3)
        self.assertEqual(trace_j, 110 * 2 + 290 * 3)

    def test_spans_are_capped_and_never_negative(self):
        # 1 s records, a 60 s pause, a repeated and a backward timestamp:
        # positive spacings 1, 1, 60, 2 have median 1.5, so the pause
        # counts 3 s; the repeated and backward ones count nothing.
        recs = [fp.Record(T0, 100), fp.Record(T0 + 1, 100),
                fp.Record(T0 + 2, 100), fp.Record(T0 + 62, 200),
                fp.Record(T0 + 62, 300), fp.Record(T0 + 61, 400),
                fp.Record(T0 + 63, 500)]
        u = T0 + fp.FIT_EPOCH_UNIX
        trace = [(u + r.timestamp - T0, 10.0) for r in recs]
        _, fit_j, trace_j = fp.compare(recs, trace, max_skew_s=0.1)
        # spans: 1, 1, 60->3, 0, -1->0, 2, last 0
        self.assertEqual(fit_j, 100 + 100 + 100 * 3 + 400 * 2)
        self.assertEqual(trace_j, 10 * (1 + 1 + 3 + 2))

    def test_cli(self):
        with tempfile.TemporaryDirectory() as d:
            path = pathlib.Path(d) / "a.fit"
            path.write_bytes(simple_file())
            out = subprocess.run(
                [sys.executable, str(TOOLS / "ant_fit_power.py"), str(path)],
                capture_output=True, timeout=60, check=True).stdout.decode()
            self.assertEqual(out.split(),
                             [f"{T0 + fp.FIT_EPOCH_UNIX + i},{200 + i}"
                              for i in range(3)])
            path.write_bytes(simple_file()[:-1] + b"\x00")
            bad = subprocess.run(
                [sys.executable, str(TOOLS / "ant_fit_power.py"), str(path)],
                capture_output=True, timeout=60)
            self.assertEqual(bad.returncode, 1)


if __name__ == "__main__":
    unittest.main()
