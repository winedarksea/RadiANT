# SPDX-License-Identifier: Apache-2.0
"""strap_ab.py recordings as one list of windows with, for every failed frame,
what was sent and so which bits were wrong. Shared by analyse.py."""
from __future__ import annotations

import bisect
import json
import sys
from dataclasses import dataclass, field
from itertools import product
from pathlib import Path

RXB = Path(__file__).resolve().parents[3] / "radiant" / "port" / "phy62xx" / "rx_bench"
sys.path.insert(0, str(RXB))
import strap_ab as sa  # noqa: E402

NBITS = 104            # type, trans type, control, d0..d7, CRC: 13 bytes


def crc16(data: bytes, c: int = 0xFFFF) -> int:
    for b in data:
        c ^= b << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
    return c


# Syndrome of every bit the stack may repair (trans type .. CRC: bits 8-103),
# and of the type byte's bits, which it never sees wrong.
SYN = []
for _i in range(88):
    _v = bytearray(11)
    _v[_i // 8] = 0x80 >> (_i % 8)
    SYN.append(crc16(_v, 0))
SYN += [0x8000 >> _i for _i in range(16)]
BIT_OF = {s: i for i, s in enumerate(SYN) if i >= 8}


def bits(e: bytes) -> list[int]:
    return [i for i in range(len(e) * 8) if e[i // 8] >> (7 - i % 8) & 1]


def alias(err: list[int]) -> int | None:
    """The bit the repair would flip for this error: None if it refuses."""
    s = 0
    for b in err:
        s ^= SYN[b]
    return BIT_OF.get(s)


@dataclass
class Frame:
    rec: str
    n: int
    t: float                # chip seconds
    setting: int
    outcome: str
    raw: bytes
    payload: bytes          # as delivered (C, R), else empty
    rssi: int
    foff: int
    sent: bytes | None = None      # the 13 bytes sent
    how: str = ""                  # where `sent` comes from
    err: list[int] = field(default_factory=list)
    fixed: bytes | None = None     # the 13 bytes after repair, if it is one bit


def load(path) -> tuple[dict, list[Frame]]:
    d = json.loads(Path(path).read_text())
    name = Path(path).stem
    ws, _ = sa.windows(d)
    fr = [Frame(name, w.n, t, w.setting, w.outcome, w.raw, w.payload, w.rssi, w.foff)
          for t, w in ws]
    dev, typ = d["args"]["dev"], d["args"]["type"]
    addr = bytes([0xA6, 0xC5, dev & 255, dev >> 8 & 255])
    head = next(f.raw[:3] for f in fr if f.outcome == "C")

    def seal(p: bytes) -> bytes:
        b = head + p
        return b + crc16(addr + b).to_bytes(2, "big")

    assert all(seal(f.payload) == f.raw for f in fr if f.outcome == "C")
    # The stick's clock against the chip's, five minutes at a time.
    parts: dict[int, list] = {}
    for t, w in ws:
        parts.setdefault(int((t - ws[0][0]) // 300), []).append((t, w))
    offs = {i: sa.clock_offset(p, d["stick"]) for i, p in parts.items()}
    known = [i for i in offs if offs[i] is not None]
    times = [t for t, _ in d["stick"]]
    clean = [i for i, f in enumerate(fr) if f.outcome == "C"]
    for i, f in enumerate(fr):
        if f.outcome in "CU":
            continue
        cand, k = {}, int((f.t - fr[0].t) // 300)
        at = f.t + offs[min(known, key=lambda j: abs(j - k))]
        j = bisect.bisect_left(times, at)
        for x in (j - 1, j):
            if 0 <= x < len(times) and abs(times[x] - at) <= sa.NEAR_S:
                cand = {bytes.fromhex(d["stick"][x][1]): "stick"}
        if not cand:
            # The stick missed the slot: what this receiver's clean frames and
            # the stick's on either side allow. The toggle bit, the page, the
            # beat and the rate can each have changed before or after it.
            c = bisect.bisect_left(clean, i)
            side = [fr[clean[x]].payload for x in (c - 1, c)
                    if 0 <= x < len(clean) and abs(fr[clean[x]].t - f.t) < 1.1]
            side += [bytes.fromhex(d["stick"][x][1]) for x in (j - 1, j)
                     if 0 <= x < len(times) and abs(times[x] - at) < 1.1]
            cand = {bytes([p[0] & 0x7F | q[0] & 0x80]) + p[1:4] + r[4:7] + u[7:]: "neighbour"
                    for p, q, r, u in product(sorted(set(side)), repeat=4)}
        best = None
        for p, how in cand.items():
            s = seal(p)
            e = bits(bytes(a ^ b for a, b in zip(s, f.raw)))
            if best is None or len(e) < len(best[2]):
                best = (s, how, e)
        if best:
            f.sent, f.how, f.err = best
        s = crc16(addr + f.raw[:11]) ^ int.from_bytes(f.raw[11:], "big")
        b = BIT_OF.get(s)
        if b is not None and f.raw[0] == typ:
            x = bytearray(f.raw)
            x[b // 8] ^= 0x80 >> (b % 8)
            f.fixed = bytes(x)
    return d, fr
