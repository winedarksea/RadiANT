# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""When two 120 Hz gear changers send, from the receive times of one ANT stick in scan
mode: does each follow the pattern of the timing offset (tools/gen_fast_offset_vectors.py),
how fast does the one grid slide past the other, and where does it lie now?

All times are the stick's own 32768 Hz ticks, so its clock drops out of every comparison
of two gear changers. `fit` is arithmetic; only `Scan` needs the stick. Used by
tools/offset_bench.py."""

from __future__ import annotations

import time
from dataclasses import dataclass

from gen_fast_offset_vectors import FRAME_US, SLOTS, pattern

PERIOD = 273                # ticks from beacon to beacon
SHIFTING = 0x22             # the device type of the beacon for stock displays
US = 1e6 / 32768
SLOT_US = PERIOD * US       # 8331.3
FLAT = (0,) * SLOTS

# A stamp is good to one tick (9 us rms); 17 to 20 us rms was seen on the boards of
# 2026-12-18 and 12-26. A pattern read at a wrong place, or not there, is off by 250 to 400.
FITS_US = 45.0
WRONG_US = 120.0
MEET_US = FRAME_US - 24.0   # so near, two frames of 144 us overlap by 24 us or more

# What the stick does with two frames close together, measured on 2026-12-26 with two even
# grids that slid past each other: of two that begin under 450 us apart it hears the first
# alone, and at 450 to 560 it often gives the first the time of the second, and loses the
# second. So the first is stamped that much late, and a grid read from such stamps alone lies
# at a place where nobody is.
WRONG_LATE_US = (350.0, 600.0)
MOST_WRONG = 0.15           # of the stamps. More, and nothing is said about them
CLOSE_US = 600.0            # two even grids so near are not placed


@dataclass
class Grid:
    """Beacon k was due at start + k * period, in microseconds of the stick's clock."""
    start: float
    period: float
    middle: float           # the time in the middle of the stamps: best known there
    rms: float
    turn: int               # the slot of the pattern that beacon 0 has

    @property
    def early_ppm(self):
        return 1e6 * (SLOT_US - self.period) / SLOT_US


def numbers(ticks):
    """The number of each beacon after the first. From gap to gap: a grid 250 ppm fast
    would be miscounted against the exact one within half a minute."""
    out = [0]
    for a, b in zip(ticks, ticks[1:]):
        out.append(out[-1] + round((b - a) / PERIOD))
    return out


def fit(ticks, delays, turn=None, period=None):
    """The Grid that explains these stamps best, if each beacon is late by delays[slot].
    `turn`, `period`: known already."""
    ks, best = numbers(ticks), None
    n, mk = len(ks), sum(ks) / len(ks)
    # Sums by slot, of what is left over an exact grid: then each turn costs 30 steps.
    by = [[0, 0.0] for _ in range(SLOTS)]
    sxx = sy = syy = sxy = 0.0
    for x, k in zip(ticks, ks):
        y, c, at = (x - ticks[0]) * US - k * SLOT_US, k - mk, by[k % SLOTS]
        at[0] += 1
        at[1] += y
        sxx, sy, syy, sxy = sxx + c * c, sy + y, syy + y * y, sxy + c * y
    cs = [0.0] * SLOTS
    for k in ks:
        cs[k % SLOTS] += k - mk
    for t in range(SLOTS) if turn is None else [turn]:
        d = [delays[(j + t) % SLOTS] for j in range(SLOTS)]
        ty = sy - sum(a[0] * v for a, v in zip(by, d))
        tyy = syy + sum(a[0] * v * v - 2 * v * a[1] for a, v in zip(by, d))
        txy = sxy - sum(c * v for c, v in zip(cs, d))
        slope = period - SLOT_US if period else txy / (sxx or 1.0)
        my = ty / n
        rms = max(0.0, tyy / n - my * my + (slope * slope * sxx - 2 * slope * txy) / n) ** 0.5
        if best is None or rms < best.rms:
            middle = ticks[0] * US + my + mk * SLOT_US
            best = Grid(middle - (slope + SLOT_US) * mk, slope + SLOT_US, middle, rms, t)
        if delays == FLAT:
            break
    return best


def clean(ticks, delays, period=None):
    """(Grid, the stamps it is from, how many were left out): `fit`, without the stamps that
    are late as WRONG_LATE_US says. Any other stray stamp stays, and spoils the fit."""
    kept = ticks
    for _ in range(6):
        grid, ks = fit(kept, delays, period=period), numbers(kept)
        off = [x * US - grid.start - k * grid.period - delays[(k + grid.turn) % SLOTS]
               for x, k in zip(kept, ks)]
        middle = sorted(off)[len(off) // 2]
        left = [x for x, e in zip(kept, off)
                if not WRONG_LATE_US[0] < e - middle < WRONG_LATE_US[1]]
        if len(left) == len(kept):
            break
        kept = left
    return fit(kept, delays, period=period), kept, len(ticks) - len(kept)


def judge(ticks, device, transmission, want):
    """(fault or None, Grid, text) of one gear changer that should send the pattern of its
    device number (`want`) or none."""
    if len(ticks) < 10 * SLOTS:
        return f"only {len(ticks)} beacons heard", None, ""
    heard, delays = len(ticks), pattern(device, transmission)
    _, kept, wrong = clean(ticks, delays if want else FLAT)
    if wrong > MOST_WRONG * heard:
        kept, wrong = ticks, 0      # that is no slip of the stick: judge all of them
    ticks = kept
    flat, at = fit(ticks, FLAT), fit(ticks, delays)
    other = min(fit(ticks, delays, t).rms for t in range(SLOTS) if t != at.turn)
    good = at if want else flat
    text = (f"{heard} beacons, {wrong} with the time of another, off the pattern of #{device} by {at.rms:.0f} us rms (next "
            f"best place {other:.0f}), off an even beat by {flat.rms:.0f}; "
            f"{good.early_ppm:+.1f} ppm fast")
    if want and not (at.rms < FITS_US and other > WRONG_US and flat.rms > WRONG_US):
        return "it does not send the pattern of its number", good, text
    if not want and flat.rms >= FITS_US:
        return "it does not send evenly", good, text
    return None, good, text


def slide(ours, theirs):
    """How fast their grid moves against ours, in microseconds a second (= ppm)."""
    return 1e6 * (theirs.period / ours.period - 1)


def phase(ours, theirs, at):
    """How far their beacon is due after ours at this time: -half a period to half."""
    return -wrap(((at - theirs.start) / theirs.period - (at - ours.start) / ours.period) % 1.0 *
                 SLOT_US)


def wrap(us):
    """A phase, between half a period before and half a period after."""
    return us - SLOT_US * round(us / SLOT_US)


def meeting(first, rate, times, left):
    """Which of the moments `times` (seconds) falls best into the time in which the two frames
    lie on one another, or None. `first`: the phase at time 0; `rate`: how fast it moves. The
    two have to stay so for `left` seconds more."""
    best = None
    for i, t in enumerate(times):
        x = wrap(first + rate * t)
        if abs(x) < MEET_US and left * abs(rate) <= MEET_US - (x if rate > 0 else -x) and (
                best is None or abs(x) < best[0]):
            best = (abs(x), i)
    return None if best is None else best[1]


class Scan:
    """The stick hears every ANT+ frame on 2457 MHz and stamps it. `radio`: rd_display.Radio,
    just reset. Another reset ends it."""

    def __init__(self, radio, freq=57):
        w = radio.w
        radio.cmd(w.MESG_ASSIGN_CHANNEL_ID, bytes([0, 0, 0]), "assign")
        radio.cmd(w.MESG_CHANNEL_ID_ID, bytes(5), "any device")
        radio.cmd(w.MESG_CHANNEL_RADIO_FREQ_ID, bytes([0, freq]), "frequency")
        radio.cmd(w.MESG_OPEN_RX_SCAN_MODE_ID, bytes([0]), "scan mode")
        self.r, self.last, self.base = radio, None, 0

    def listen(self, seconds, devices):
        """{device: [ticks]} of these device numbers. Not of a rear's Shifting beacon, which it
        sends four times a second under the same number and between its own beacons."""
        from ant_verify import extended_fields

        out = {d: [] for d in devices}
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            got = self.r.reader.next_frame(end)
            if got is None or got[0] != self.r.w.MESG_BROADCAST_DATA_ID:
                continue
            f = extended_fields(got[1])
            if "rx_ticks" not in f:
                continue
            now = time.monotonic()
            if self.last is not None:       # the counter has 16 bits: 2 s
                step = (f["rx_ticks"] - self.last[1]) % 65536
                self.base += step + 65536 * max(
                    0, round(((now - self.last[0]) * 32768 - step) / 65536))
            self.last = (now, f["rx_ticks"])
            if f.get("device_number") in out and f.get("device_type") != SHIFTING:
                out[f["device_number"]].append(self.base)
        return out
