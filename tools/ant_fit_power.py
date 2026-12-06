#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""Read record timestamps and power from a FIT activity file.

A bench tool only (provenance Milestone 1): it shows how a real activity file,
such as a saved Zwift or head-unit ride, compares with a device trace. It
issues **no verdict**. Nothing in the race server reads it, and a file is never
evidence of origin (docs/radiant-provenance-spec.md 12.2.7).

    # one line per record: unix seconds, watts (empty when absent)
    python tools/ant_fit_power.py ride.fit

    # side by side with a device trace (CSV: unix seconds, watts), with an
    # optional shift applied to the FIT side, and the two energy totals
    python tools/ant_fit_power.py ride.fit --trace device.csv --offset-s -2

What it handles, from the FIT protocol's public description: the file header
by its size byte (12, 14 or larger, with its own CRC when present), definition messages in either byte
order, developer-field definitions (skipped), data messages, compressed
timestamp headers, chained files, and the trailing CRC-16 over the whole file.
Only the `record` message (global number 20) is read, and from it only
`timestamp` (field 253, seconds since 1989-12-31 00:00:00 UTC) and `power`
(field 7, watts, 0xFFFF = invalid). A record with no timestamp of its own takes
the one its compressed header implies, or the last one seen.

Standard library only.
"""

from __future__ import annotations

import argparse
import bisect
import csv
import dataclasses
import statistics
import struct
import sys
from typing import Iterable, List, Optional, Tuple

FIT_EPOCH_UNIX = 631065600      # 1989-12-31T00:00:00Z
MESG_RECORD = 20
FIELD_TIMESTAMP = 253
FIELD_POWER = 7
POWER_INVALID = 0xFFFF
TIMESTAMP_INVALID = 0xFFFFFFFF

_CRC_TABLE = (0x0000, 0xCC01, 0xD801, 0x1400, 0xF001, 0x3C00, 0x2800, 0xE401,
              0xA001, 0x6C00, 0x7800, 0xB401, 0x5000, 0x9C01, 0x8801, 0x4400)


class FitError(ValueError):
    pass


def fit_crc(data: bytes, crc: int = 0) -> int:
    """The FIT CRC-16 (nibble-table form of CRC-16/ARC)."""
    for byte in data:
        tmp = _CRC_TABLE[crc & 0xF]
        crc = (crc >> 4) & 0x0FFF
        crc = crc ^ tmp ^ _CRC_TABLE[byte & 0xF]
        tmp = _CRC_TABLE[crc & 0xF]
        crc = (crc >> 4) & 0x0FFF
        crc = crc ^ tmp ^ _CRC_TABLE[(byte >> 4) & 0xF]
    return crc


@dataclasses.dataclass(frozen=True)
class Record:
    timestamp: int          # FIT seconds
    power: Optional[int]    # watts, None when absent or invalid

    @property
    def unix(self) -> int:
        return self.timestamp + FIT_EPOCH_UNIX


@dataclasses.dataclass
class _Definition:
    big_endian: bool
    global_num: int
    fields: List[Tuple[int, int]]   # (field number, size)
    dev_size: int                   # bytes of developer fields to skip

    @property
    def size(self) -> int:
        return sum(s for _, s in self.fields) + self.dev_size


def _read_one(data: bytes, pos: int, out: List[Record],
              check_crc: bool) -> int:
    """Parse one FIT file starting at `pos`; return the position after it."""
    if len(data) - pos < 12:
        raise FitError("truncated header")
    hsize = data[pos]
    # The header size byte says where the data starts; 12 and 14 are the
    # sizes in use, and a reader skips whatever a larger header adds.
    if hsize < 12 or len(data) - pos < hsize:
        raise FitError(f"bad header size {hsize}")
    data_size = struct.unpack_from("<I", data, pos + 4)[0]
    if data[pos + 8:pos + 12] != b".FIT":
        raise FitError("no .FIT signature")
    if hsize >= 14 and check_crc:
        hcrc = struct.unpack_from("<H", data, pos + 12)[0]
        if hcrc != 0 and hcrc != fit_crc(data[pos:pos + 12]):
            raise FitError("header CRC mismatch")
    end = pos + hsize + data_size
    if end + 2 > len(data):
        raise FitError("truncated data")
    if check_crc:
        want = struct.unpack_from("<H", data, end)[0]
        if fit_crc(data[pos:end]) != want:
            raise FitError("file CRC mismatch")

    defs = {}
    last_ts: Optional[int] = None
    p = pos + hsize
    while p < end:
        hdr = data[p]
        p += 1
        if hdr & 0x80:                      # compressed timestamp header
            local = (hdr >> 5) & 0x03
            offset = hdr & 0x1F
            if last_ts is None:
                raise FitError("compressed timestamp before any timestamp")
            ts = (last_ts & ~0x1F) + offset
            if offset < (last_ts & 0x1F):
                ts += 0x20
            last_ts = ts
            implied = ts
        elif hdr & 0x40:                    # definition message
            local = hdr & 0x0F
            if p + 5 > end:
                raise FitError("truncated definition")
            big = data[p + 1] == 1
            if data[p + 1] not in (0, 1):
                raise FitError("bad architecture byte")
            gnum = struct.unpack_from(">H" if big else "<H", data, p + 2)[0]
            nfields = data[p + 4]
            p += 5
            if p + 3 * nfields > end:
                raise FitError("truncated field definitions")
            fields = [(data[p + 3 * i], data[p + 3 * i + 1])
                      for i in range(nfields)]
            p += 3 * nfields
            dev_size = 0
            if hdr & 0x20:                  # developer data flag
                if p >= end:
                    raise FitError("truncated developer definitions")
                ndev = data[p]
                p += 1
                if p + 3 * ndev > end:
                    raise FitError("truncated developer definitions")
                dev_size = sum(data[p + 3 * i + 1] for i in range(ndev))
                p += 3 * ndev
            defs[local] = _Definition(big, gnum, fields, dev_size)
            continue
        else:                               # normal data message
            local = hdr & 0x0F
            implied = None

        d = defs.get(local)
        if d is None:
            raise FitError(f"data for undefined local message {local}")
        if p + d.size > end:
            raise FitError("truncated data message")
        ts, power = None, None
        q = p
        for num, size in d.fields:
            if num == FIELD_TIMESTAMP and size == 4:
                v = struct.unpack_from(">I" if d.big_endian else "<I",
                                       data, q)[0]
                if v != TIMESTAMP_INVALID:
                    ts = v
            elif num == FIELD_POWER and size == 2 and d.global_num == MESG_RECORD:
                v = struct.unpack_from(">H" if d.big_endian else "<H",
                                       data, q)[0]
                if v != POWER_INVALID:
                    power = v
            q += size
        p += d.size
        if ts is not None:
            last_ts = ts
        elif implied is not None:
            ts = implied
        if d.global_num == MESG_RECORD:
            if ts is None:
                ts = last_ts
            if ts is None:
                raise FitError("record with no timestamp")
            out.append(Record(ts, power))
    if p != end:
        raise FitError("message overran the data size")
    return end + 2


def read_records(data: bytes, check_crc: bool = True) -> List[Record]:
    """Every `record` message's timestamp and power, in file order."""
    out: List[Record] = []
    pos = 0
    while pos < len(data):
        pos = _read_one(data, pos, out, check_crc)
    return out


def read_trace_csv(lines: Iterable[str]) -> List[Tuple[float, float]]:
    """A device trace: rows of unix seconds and watts; a header row and
    blank or `#` lines are skipped."""
    out = []
    for row in csv.reader(lines):
        if not row or row[0].lstrip().startswith("#"):
            continue
        try:
            out.append((float(row[0]), float(row[1])))
        except (ValueError, IndexError):
            if out:
                raise FitError(f"bad trace row {row!r}")
    out.sort()
    return out


def compare(records: List[Record], trace: List[Tuple[float, float]],
            offset_s: float = 0.0, max_skew_s: float = 1.0):
    """Pair each FIT record (shifted by `offset_s`) with the trace sample
    nearest in time, within `max_skew_s`. Returns the rows and the two energy
    totals over the paired records, each record weighted by the time to the
    next record (records need not be 1 s apart). A span is capped at twice
    the median record spacing, so a pause in the recording is not credited
    as one long sample, and a span that is not positive (the last record, a
    repeated or backward timestamp) counts nothing. Descriptive only: no
    verdict."""
    trace = sorted(trace)
    times = [t for t, _ in trace]
    spacings = [b.unix - a.unix for a, b in zip(records, records[1:])
                if b.unix > a.unix]
    cap = 2 * statistics.median(spacings) if spacings else 0
    rows = []
    fit_j = trace_j = 0.0
    for k, r in enumerate(records):
        t = r.unix + offset_s
        span = records[k + 1].unix - r.unix if k + 1 < len(records) else 0
        span = min(span, cap) if span > 0 else 0
        i = bisect.bisect_left(times, t)
        best = None
        for j in (i - 1, i):
            if 0 <= j < len(times) and abs(times[j] - t) <= max_skew_s and (
                    best is None or abs(times[j] - t) < abs(times[best] - t)):
                best = j
        dev = trace[best][1] if best is not None else None
        rows.append((t, r.power, dev))
        if dev is not None and r.power is not None:
            fit_j += r.power * span
            trace_j += dev * span
    return rows, fit_j, trace_j


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(
        description="FIT record timestamps and power (bench tool, no verdict).")
    ap.add_argument("fit")
    ap.add_argument("--no-crc", action="store_true",
                    help="read a file whose CRC does not check")
    ap.add_argument("--trace", help="device trace CSV: unix seconds, watts")
    ap.add_argument("--offset-s", type=float, default=0.0,
                    help="shift added to the FIT timestamps")
    ap.add_argument("--max-skew-s", type=float, default=1.0)
    args = ap.parse_args(argv)
    with open(args.fit, "rb") as f:
        data = f.read()
    try:
        records = read_records(data, check_crc=not args.no_crc)
    except FitError as e:
        print(f"{args.fit}: {e}", file=sys.stderr)
        return 1
    if not args.trace:
        for r in records:
            print(f"{r.unix},{'' if r.power is None else r.power}")
        return 0
    with open(args.trace, newline="") as f:
        trace = read_trace_csv(f)
    rows, fit_j, trace_j = compare(records, trace, args.offset_s,
                                   args.max_skew_s)
    print("unix_s,fit_w,trace_w")
    for t, fw, dw in rows:
        print(f"{t:g},{'' if fw is None else fw},"
              f"{'' if dw is None else f'{dw:g}'}")
    paired = sum(1 for _, fw, dw in rows if fw is not None and dw is not None)
    print(f"# paired records {paired}; FIT {fit_j:.0f} J, trace "
          f"{trace_j:.0f} J, difference {fit_j - trace_j:+.0f} J "
          "(descriptive only, no verdict)", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
