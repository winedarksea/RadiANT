#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""Measure a receiver's sensitivity by walking the *transmitter* down a power ladder.

Not the same as the (closed) sweep of the dongle's own TX power against loss at
high SNR, which found nothing at 60 dB of margin. This steps the **master's**
TX power down until the *receiver* starts missing packets, and reports the
power at 5 % loss - the receiver's sensitivity knee; the transmitter is only
the dial.

`[gates.sensitivity]` in tools/ab_gates.toml requires two backends' 5 %-loss
points to agree within 1 dB. Transmit power substitutes for the attenuator or
repeatable distance this bench does not have.

    # coarse ladder, six ANT power levels, no firmware change needed anywhere
    python tools/ant_sens.py --tx-serial 1234 --rx-serial 5678 --seconds 60

    # the Phase 0 acceptance run: two ladders back to back, must agree to 1 dB
    python tools/ant_sens.py --tx-serial 1234 --rx-serial 5678 --repeat 2 \
        --json sens.json

    # several receivers hearing the SAME rungs at the same moment, one knee
    # each - the only form whose between-receiver differences mean anything
    python tools/ant_sens.py --tx-port COM4 --rungs fine --tx-part nrf54l15 \
        --rx "Feather=usb:755972D7183A6183" --rx "Garmin=usb:006"

Exit status: 0 if the run (or, under `--repeat`, the agreement between runs)
passes the gate; 1 otherwise, including any rig setup failure.

**Two boards are required, and this script drives both of them.** One is opened
as an ANT+ master and paced from EVENT_TX exactly as tools/ant_sim.py does it
(on a thread, because the receive loop is the other half of the measurement);
the other is opened as a slave and its stream is handed to
tools/ant_verify.py's analyser unchanged. `loss (exact)`, from the
transmitter's own event counter, is read out of that analyser's summary.

**Ladder range.** The six ANT power levels span -20 to +8 dBm (28 dB). With
`--rungs fine` and a transmitter carrying the custom byte of
MESG_CHANNEL_RADIO_TX_POWER (0x60), the nRF52840 register table reaches
-40 dBm (48 dB), the nRF5340 network core's 0 to -40 dBm (its ceiling is
0 dBm) and the nRF54L15's +8 to -28 dBm (its -40/-46 dBm settings are 11-bit
register values the one custom byte cannot carry). If the bottom rung still
shows no loss, the knee was not reached - this reports that rather than
extrapolating a fabricated figure; move the boards apart or add absorber and
rerun.

**The RSSI slope check is not decoration.** Every rung's mean RSSI should fall
~1 dB per commanded dB. It won't if the transmitter folds two levels onto one
power - `CONFIG_ANT_DONGLE_TX_POWER_BOOST` raises level 4 to the part's
maximum, and before 2026-11 it raised level 3 too, so an older RadiANT image
folds the top three coarse rungs together - if `--rungs fine` is used against the
wrong `--tx-part` (the raw register values then mean something else), or if
the firmware predates the custom byte and silently transmits at 0 dBm for
every fine rung. All three still produce a plausible-looking curve, which is
why both axes are checked rather than one.

**Transmitter provenance.** archive/captures/README.md bars `ant_sim_py` as a
*profile-conformance* baseline transmitter; that does not apply here, since a
sensitivity ladder measures RF level (not timing) and both sides of any A/B
see the same transmitter within one sitting. The JSON records
`transmitter: ant_sim_py`.

**The transmitter's modulation moves the knee by 2 to 4 dB** (docs/decisions.md,
ADR 0032), more than the 1 dB gate, and no ANT message reports it. Say it with
`--tx-modulation`: an nRF image with CONFIG_RADIANT_NRF_TX_BLE_1MBIT=y sends
Ble_1Mbit. Unsaid it is recorded as "unknown", and tools/ant_ab.py warns.
"""

from __future__ import annotations

import argparse
import contextlib
import json
import random
import statistics
import sys
import threading
import time

sys.path.insert(0, __file__.rsplit("\\", 1)[0].rsplit("/", 1)[0])

# These exit rather than raise when pyusb is missing, so importing this module
# exits too. tools/test_ant_sens.py catches that and skips, the same way
# tools/test_ant_sim.py does.
import ant_pages as ap  # noqa: E402
import ant_sim  # noqa: E402
import ant_verify  # noqa: E402
from ant_multi_verify import Target, parse_target  # noqa: E402
from ant_probe import (  # noqa: E402
    EP_OUT,
    FrameReader,
    close_device,
    frame,
    open_device,
    reset_stack,
)
from ant_scan import ANT_PLUS_FREQ, ANT_PLUS_KEY, command  # noqa: E402
from ant_session import wait_for_close  # noqa: E402
from ant_wire import (  # noqa: E402
    MESG_CHANNEL_RADIO_TX_POWER_ID,
    MESG_CLOSE_CHANNEL_ID,
    MESG_EVENT_ID,
    MESG_NETWORK_KEY_ID,
    MESG_UNASSIGN_CHANNEL_ID,
    RADIO_TX_POWER_LVL_CUSTOM,
)

# ---------------------------------------------------------------------------
# The dial
# ---------------------------------------------------------------------------

# The six levels ANT names, and the dBm each one means. tools/ant_wire.py holds
# the same table in its constant comments and apps/common/ant_serial_bridge.c holds the
# firmware half; this is the one a ladder is built from.
LEVEL_DBM = {0: -20, 1: -12, 2: -4, 3: 0, 4: 4, 5: 8}
DBM_LEVEL = {dbm: level for level, dbm in LEVEL_DBM.items()}

# Raw TXPOWER register values, per part, for the fine ladder.
#
# Part-specific and there is no way to ask the board which part it is: per
# radiant/src/radiant_radio_nrf.c, nRF52840 encodes TXPOWER as signed dBm
# (+8 = 0x08, -40 = 0xD8) while nRF54L15 encodes +8 as 0x3F and 0 as 0x18 - the
# same byte means two different powers, with no error on the wrong one. Only
# parts with an entry here can drive a fine ladder; the RSSI slope check below
# catches a wrong --tx-part.
#
# {dBm: register byte}. Every value is copied from the NCS MDK's
# RADIO_TXPOWER_TXPOWER_* enumerators (C:\ncs\v3.4.3\modules\hal\nordic\nrfx\
# bsp\stable\mdk\), never derived from a formula: the firmware writes the byte
# straight to NRF_RADIO->TXPOWER (apply_power()'s use_raw), so a wrong entry is
# a wrong power with no error anywhere.
PART_FINE_DBM: dict[str, dict[int, int]] = {
    # nrf52840_bitfields.h, as radiant/src/radiant_radio_nrf.c's
    # radiant_txp_table[] carries it: signed dBm in two's complement.
    "nrf52840": {dbm: dbm & 0xFF
                 for dbm in (8, 7, 6, 5, 4, 3, 2, 0, -4, -8, -12, -16, -20,
                             -40)},
    # nrf5340_network_bitfields.h. Also two's complement, but the ceiling is
    # 0 dBm in silicon (no Pos* enumerators at all) and -1..-8 is a 1 dB
    # ladder the nRF52840 lacks. Neg30dBm (0xE2) is omitted: the header marks
    # it "Deprecated enumerator - -40 dBm", so it is not a -30 dBm rung.
    "nrf5340net": {0: 0x00, -1: 0xFF, -2: 0xFE, -3: 0xFD, -4: 0xFC,
                   -5: 0xFB, -6: 0xFA, -7: 0xF9, -8: 0xF8, -12: 0xF4,
                   -16: 0xF0, -20: 0xEC, -40: 0xD8},
    # nrf54l15_types.h. NOT dBm at all: +8 is 0x3F and 0 is 0x18. The field
    # is 11 bits wide and Neg40dBm (0x130) / Neg46dBm (0x110) do not fit the
    # one custom byte the wire carries (radiant/src/ant_api/radiant_ant.c holds
    # it as uint8_t), so -28 dBm is the floor of a fine ladder on this part.
    # Neg22dBm is omitted because the header gives it 0x002, the same value as
    # Neg20dBm - one register value cannot be two rungs.
    "nrf54l15": {8: 0x3F, 7: 0x39, 6: 0x33, 5: 0x2D, 4: 0x28, 3: 0x23,
                 2: 0x1F, 1: 0x1B, 0: 0x18, -1: 0x15, -2: 0x13, -3: 0x11,
                 -4: 0x0F, -5: 0x0D, -6: 0x0B, -7: 0x0A, -8: 0x09, -9: 0x08,
                 -10: 0x07, -12: 0x06, -14: 0x05, -16: 0x04, -18: 0x03,
                 -20: 0x02, -28: 0x01},
}

# The highest power each part can actually transmit. A named ANT level above
# this is clamped by the firmware (radiant_channel.c against
# caps.tx_power_max_dbm), so a ladder rung above it would be measured at the
# ceiling while labelled as something louder - and the RSSI slope check would
# then fail the whole ladder for a reason that is not the dial.
PART_MAX_DBM = {"nrf52840": 8, "nrf5340net": 0, "nrf54l15": 8}

# archive/benchmarks/baseline.schema.json's sensitivity.tx_modulation.
TX_MODULATIONS = ("Ble_1Mbit", "Nrf_1Mbit", "other", "unknown")


def encode_power(dbm: int, part: str | None = None) -> tuple[int, int]:
    """The (level, custom) bytes of MESG_CHANNEL_RADIO_TX_POWER for `dbm`.

    With a `part` (the fine ladder - main() passes one only for --rungs fine),
    EVERY rung is the custom escape with that part's raw register value, the
    named levels included. A named level is not a power, it is a request the
    transmitter's bridge may remap: CONFIG_ANT_DONGLE_TX_POWER_BOOST raises
    level 4 to the part's maximum (and raised level 3 too before 2026-11), so a
    fine ladder that sent its +4 rung as LVL_4 would measure +8 there and fail
    its own dial check - the 2026-11-07 54L15 failure, one rung higher. The raw
    escape is passed through untouched by every bridge.

    Without a part (the levels ladder), a named level is sent as that level -
    it needs nothing part-specific, and on a RadiANT transmitter its LVL_4 rung
    reads at the ceiling (use --rungs fine there). Anything else needs the
    custom escape and therefore a part, and refuses rather than guessing.
    """
    if part is not None and dbm > PART_MAX_DBM.get(part, dbm):
        raise ValueError(f"{part} cannot transmit at {dbm} dBm; its ceiling "
                         f"is {PART_MAX_DBM[part]} dBm and the firmware would "
                         f"clamp the rung there while it is labelled {dbm}")
    if part is None and dbm in DBM_LEVEL:
        return DBM_LEVEL[dbm], 0
    if part is None:
        raise ValueError(
            f"{dbm} dBm is not one of the six ANT power levels "
            f"({sorted(LEVEL_DBM.values())}), so it needs the custom register "
            f"escape and therefore needs a part name")
    if part not in PART_FINE_DBM:
        raise ValueError(
            f"no TXPOWER register table for {part!r}. Known parts: "
            f"{sorted(PART_FINE_DBM)}. A raw register value guessed for the "
            f"wrong part transmits at some unrelated power with no error "
            f"anywhere - see radiant/src/radiant_radio_nrf.c")
    if dbm not in PART_FINE_DBM[part]:
        raise ValueError(f"{part} has no {dbm} dBm setting; it has "
                         f"{sorted(PART_FINE_DBM[part])}")
    return RADIO_TX_POWER_LVL_CUSTOM, PART_FINE_DBM[part][dbm]


def ladder_dbm(rungs: str, part: str | None, top: int | None = None,
               bottom: int | None = None) -> list[int]:
    """The ladder, loudest first. Loudest first is the point: the receiver has to
    be tracking before the link is walked into the ground, and a ladder that
    started at the bottom would spend every rung in search.
    """
    if rungs == "levels":
        steps = sorted(LEVEL_DBM.values(), reverse=True)
    elif rungs == "fine":
        if part not in PART_FINE_DBM:
            raise ValueError(
                f"--rungs fine needs a known --tx-part; {part!r} is not one of "
                f"{sorted(PART_FINE_DBM)}")
        steps = sorted(PART_FINE_DBM[part], reverse=True)
    else:
        raise ValueError(f"unknown rung set {rungs!r}")

    if top is not None:
        steps = [d for d in steps if d <= top]
    if bottom is not None:
        steps = [d for d in steps if d >= bottom]
    if len(steps) < 2:
        raise ValueError("a ladder needs at least two rungs")
    return steps


# ---------------------------------------------------------------------------
# Reading the curve
# ---------------------------------------------------------------------------

# Below this the interpolation is between two rungs that are far enough apart
# that the answer is mostly the straight line's opinion rather than the link's.
# Not an error - the coarse ladder's -12 to -20 gap is 8 dB by construction -
# but it is reported, because it bounds what the 1 dB gate can mean.
WIDE_BRACKET_DB = 5.0


def interpolate_knee(steps: list[dict], target_pct: float = 5.0) -> dict:
    """Where the loss curve crosses `target_pct`, in dBm.

    `steps` are rungs in measured order (loudest first), each with
    `tx_power_dbm` and `loss_pct`. Takes the first crossing walking *down* from
    the loud end - below the knee the curve is noise and can wander back and
    forth across the line, so the last crossing would report whichever rung
    happened to bounce lowest.

    Linear interpolation between the two bracketing rungs; PER-vs-SNR is not
    linear, so this is only as good as the rungs are close, which is what
    `bracket_db` reports.

    Always carries `reason`; `tx_power_dbm` is None if the ladder never
    contained the crossing. Never extrapolates.
    """
    if len(steps) < 2:
        return {"tx_power_dbm": None, "reason": "fewer than two rungs"}

    ordered = sorted(steps, key=lambda s: -s["tx_power_dbm"])
    first = ordered[0]
    if first["loss_pct"] > target_pct:
        return {
            "tx_power_dbm": None,
            "reason": (f"the loudest rung ({first['tx_power_dbm']} dBm) already "
                       f"loses {first['loss_pct']:.2f} %, over the "
                       f"{target_pct:.1f} % target - the link is broken before "
                       f"the ladder starts, so this measures the bench and not "
                       f"the receiver"),
        }

    for above, below in zip(ordered, ordered[1:], strict=False):
        if below["loss_pct"] <= target_pct:
            continue
        span = below["loss_pct"] - above["loss_pct"]
        if span <= 0:
            # Cannot happen given the guard above, but a zero divisor here
            # would be an invented number rather than an exception.
            continue
        fraction = (target_pct - above["loss_pct"]) / span
        dbm = (above["tx_power_dbm"]
               + fraction * (below["tx_power_dbm"] - above["tx_power_dbm"]))
        bracket = abs(above["tx_power_dbm"] - below["tx_power_dbm"])
        result = {
            "tx_power_dbm": dbm,
            "bracket_db": bracket,
            "bracket": [above["tx_power_dbm"], below["tx_power_dbm"]],
            "bracket_loss_pct": [above["loss_pct"], below["loss_pct"]],
            "reason": "interpolated between the two rungs that bracket it",
        }
        if bracket > WIDE_BRACKET_DB:
            result["reason"] += (
                f"; the bracket is {bracket:.0f} dB wide, which is most of "
                f"what this number is made of - use --rungs fine for a "
                f"tighter one")
        return result

    last = ordered[-1]
    return {
        "tx_power_dbm": None,
        "reason": (f"the quietest rung ({last['tx_power_dbm']} dBm) still only "
                   f"loses {last['loss_pct']:.2f} %, so the knee is below the "
                   f"bottom of the ladder. The ladder spans "
                   f"{first['tx_power_dbm'] - last['tx_power_dbm']} dB and the "
                   f"link needs more: move the boards apart and run it again. "
                   f"Extrapolating past the last rung would invent the answer"),
    }


def rssi_slope(steps: list[dict]) -> dict:
    """How far the measured RSSI actually moved per commanded dB.

    Least-squares slope of mean RSSI against commanded TX power, over rungs
    where the receiver heard enough to have an opinion. 1 is the only right
    answer: the path loss does not care what the register says.

    Rungs past the knee are excluded - once most packets are gone the
    survivors are the ones that faded up, flattening the slope for a reason
    unrelated to the dial.
    """
    usable = [s for s in steps
              if s.get("rssi_dbm_mean") is not None
              and s.get("rssi_samples", 0) >= 10
              and s["loss_pct"] <= 20.0]
    if len(usable) < 3:
        return {"slope": None, "n": len(usable),
                "reason": "fewer than three rungs with usable RSSI below the knee"}

    xs = [s["tx_power_dbm"] for s in usable]
    ys = [s["rssi_dbm_mean"] for s in usable]
    mean_x = statistics.fmean(xs)
    mean_y = statistics.fmean(ys)
    denominator = sum((x - mean_x) ** 2 for x in xs)
    if denominator == 0:
        return {"slope": None, "n": len(usable),
                "reason": "every usable rung commanded the same power"}
    slope = sum((x - mean_x) * (y - mean_y)
                for x, y in zip(xs, ys, strict=True)) / denominator
    residuals = [y - (mean_y + slope * (x - mean_x))
                for x, y in zip(xs, ys, strict=True)]
    return {
        "slope": slope,
        "n": len(usable),
        "worst_residual_db": max(abs(r) for r in residuals),
        "reason": "least squares of mean RSSI against commanded transmit power",
    }


# How far the slope may sit from 1, and how far any one rung may sit off the
# fitted line.
#
# The residual bound does the real work, not the slope bound: a pre-2026-11
# TX_POWER_BOOST image collapses the coarse ladder's top three rungs onto one
# point and leaves the bottom three alone, giving a best-fit slope of 1.12
# (inside tolerance) while three rungs sit 3-6 dB off the line - only the
# residual catches it. A current image folds only level 4 onto level 5 (both
# the part's maximum), which the residual catches the same way.
#
# 3 dB is loose against a real path (RSSI is a mean over hundreds of packets,
# so the residual is mostly the part's own TX-power accuracy) and tight
# against every folding failure.
SLOPE_TOLERANCE = 0.25
MAX_RESIDUAL_DB = 3.0


def slope_verdict(slope: dict, tolerance: float = SLOPE_TOLERANCE,
                  max_residual: float = MAX_RESIDUAL_DB) -> tuple[bool, str]:
    """Whether the dial can be believed. See the module docstring for the three
    ways it comes out wrong, all of which produce a curve that looks fine."""
    if slope["slope"] is None:
        return False, (f"the transmit-power dial was never checked against "
                       f"measured RSSI ({slope['reason']}), so nothing here "
                       f"knows whether the ladder moved the power it asked for")
    blame = ("Check CONFIG_ANT_DONGLE_TX_POWER_BOOST on the transmitter (it "
             "raises level 4 to the part's maximum, and images before 2026-11 "
             "raised level 3 too), and --tx-part if --rungs fine is in use")
    if abs(slope["slope"] - 1.0) > tolerance:
        return False, (
            f"RSSI moved {slope['slope']:.2f} dB per commanded dB, not ~1. The "
            f"transmitter is not transmitting at the powers it was told to. "
            f"{blame}")
    if slope["worst_residual_db"] > max_residual:
        return False, (
            f"the ladder's average slope is {slope['slope']:.2f} dB per "
            f"commanded dB, but one rung sits "
            f"{slope['worst_residual_db']:.1f} dB off the line (limit "
            f"{max_residual:.1f}) - so the ladder walks about the right total "
            f"distance while some of its rungs are not where they were asked "
            f"to be. {blame}")
    return True, (f"RSSI moved {slope['slope']:.2f} dB per commanded dB over "
                  f"{slope['n']} rungs, worst rung "
                  f"{slope['worst_residual_db']:.1f} dB off the line, so the "
                  f"dial is real")


def agreement_db(values: list[float]) -> float | None:
    """Spread across repeated ladders. The Phase 0 gate is on this, not on the
    ladder's own arithmetic: two runs of a broken instrument agree perfectly."""
    clean = [v for v in values if v is not None]
    if len(clean) < 2:
        return None
    return max(clean) - min(clean)


# ---------------------------------------------------------------------------
# Driving the master
# ---------------------------------------------------------------------------

class MasterDriver(threading.Thread):
    """tools/ant_sim.py's EVENT_TX pacing loop, on a thread, with a power dial.

    Reuses `ant_sim.Sensor`'s page-building and EVENT_TX pacing rather than
    approximating it - a wall-clock fallback would manufacture exactly the
    loss this tool measures.

    A thread, not a subprocess per rung, so the receiver stays tracked for the
    whole ladder: restarting the master per rung would put a re-acquisition
    inside every step and count it as loss.
    """

    def __init__(self, dev, reader, sensor, verbose: bool = False):
        super().__init__(daemon=True, name="ant-sens-master")
        self.dev = dev
        self.reader = reader
        self.sensor = sensor
        self.verbose = verbose

        self.sent = 0
        self.events = 0
        self.fallbacks = 0
        self.failures: list[str] = []

        # NOT self._stop: threading.Thread._stop() is a private method of the
        # base class, and join() calls it internally - binding an Event over
        # that name makes every join() raise TypeError('Event' object is not
        # callable') from inside threading.py.
        self._stop_evt = threading.Event()
        self._lock = threading.Lock()
        self._pending: tuple[int, int] | None = None
        self._applied = threading.Event()
        # What _apply_pending() actually got back from command(), read by
        # set_power() after _applied fires - a rejected or unacknowledged power
        # command must not make set_power() return True, or the ladder measures
        # a rung at the OLD power while believing it is at the new one, which
        # falsifies the x-axis (this is how ~40% of unacknowledged TX_POWER
        # commands went unnoticed in the cc26xx sitting).
        self._last_applied_ok = False

    # -- the dial, called from the measuring thread --------------------------

    def set_power(self, level: int, custom: int, timeout: float = 5.0) -> bool:
        """Ask for a transmit power and block until the master has applied it.

        The command has to be sent from the thread that owns the reader (see
        _apply_pending(), which runs on this object's own single reader loop -
        run()'s thread never has two callers reading `self.reader` at once),
        or its acknowledgement would be consumed by whichever loop reads next
        and the confirmation would be lost.

        Returns False on EITHER a timeout waiting for run()'s thread to get to
        it, OR a real command() failure (rejected, or no acknowledgement at
        all) - the caller must not be able to tell "definitely not applied"
        from "we don't know", because both mean the same thing to a rung: do
        not trust the power it was measured at.
        """
        with self._lock:
            self._pending = (level, custom)
            self._applied.clear()
        if not self._applied.wait(timeout):
            return False
        with self._lock:
            return self._last_applied_ok

    def stop(self) -> None:
        self._stop_evt.set()

    # -- the loop ------------------------------------------------------------

    def _send(self) -> None:
        self.dev.write(EP_OUT, frame(ant_sim.MESG_BROADCAST_DATA_ID,
                                     bytes([self.sensor.channel])
                                     + self.sensor.next_payload()))
        self.sent += 1

    def _apply_pending(self) -> None:
        with self._lock:
            pending = self._pending
            self._pending = None
        if pending is None:
            return
        level, custom = pending
        # Three bytes, not two. A stick that predates the custom byte ignores
        # the third and applies the level, which is exactly right for the six
        # named levels and exactly wrong for a custom one - which is what the
        # RSSI slope check is there to notice.
        payload = bytes([self.sensor.channel, level, custom])
        ok = command(self.dev, self.reader, MESG_CHANNEL_RADIO_TX_POWER_ID,
                     payload, f"tx power level 0x{level:02X} "
                              f"custom 0x{custom:02X}")
        if not ok:
            self.failures.append(
                f"the transmitter refused level 0x{level:02X}")
        with self._lock:
            self._last_applied_ok = ok
        self._applied.set()

    def run(self) -> None:
        deadline = time.monotonic() + 2.0 * self.sensor.period_s
        while not self._stop_evt.is_set():
            self._apply_pending()

            result = self.reader.next_frame(time.monotonic() + 0.25)
            if result is not None:
                msg_id, body = result
                if (msg_id == ant_sim.MESG_RESPONSE_EVENT_ID and len(body) >= 3
                        and body[1] == MESG_EVENT_ID
                        and body[2] == ant_sim.EVENT_TX
                        and body[0] == self.sensor.channel):
                    self.events += 1
                    self._send()
                    deadline = (time.monotonic()
                                + 2.0 * self.sensor.period_s)

            if time.monotonic() >= deadline:
                # Same rule and the same reason as ant_sim.run(): two periods,
                # not one, so ordinary jitter does not double the message rate.
                self.fallbacks += 1
                self._send()
                deadline = time.monotonic() + 2.0 * self.sensor.period_s

        # Whatever is pending when the ladder ends is nobody's business, but a
        # caller blocked in set_power() is.
        self._applied.set()


# ---------------------------------------------------------------------------
# The measurement
# ---------------------------------------------------------------------------

def rung_loss(summary: dict, sent: int) -> tuple[float, str]:
    """(loss_pct, loss_basis) for one rung from an analyser summary.

    The transmitter's event counter where the analyser could read it, with
    "(upper bound)" carried through when ant_verify scoped it so; otherwise
    the count this host handed the master; otherwise NaN.
    """
    exact = summary.get("exact_loss")
    if exact is not None:
        loss_pct = exact["loss_pct"]
        # 0x60 with a host-driven master (--profile telemetry) can count a
        # slot the master never sent: ant_verify scopes that figure as an
        # upper bound, and the label has to carry it to the ladder.
        basis = ("event_counter (upper bound)"
                 if ap.is_upper_bound(exact.get("scope"))
                 else "event_counter")
    elif sent > 0:
        # Past the knee. The receiver has too little of the stream left to read
        # the transmitter's counter out of it, so the count this host handed the
        # transmitter stands in - which is the same quantity by a shorter path,
        # and only ever used where the answer is "most of it is gone".
        loss_pct = 100.0 * max(0, sent - summary["packets"]) / sent
        basis = "master_sent"
    else:
        loss_pct = float("nan")
        basis = "none"
    return loss_pct, basis


def measure_rung(rx_dev, rx_reader, channel: int, profile: str, seconds: float,
                 master: MasterDriver, verbose: bool) -> dict:
    """One rung: listen, then let ant_verify.py say how much was lost.

    `ChannelAnalyzer.summary()`'s `exact_loss`, from the transmitter's own
    event counter, is the figure every gate reads. This adds a fallback for
    rungs past the knee, where too few packets arrive for that counter to be
    readable and the analyser declines to report it.
    """
    spec = ap.PROFILES[profile]
    analyzer = ant_verify.ChannelAnalyzer(profile, spec["device_type"],
                                          spec["period"], None, None, 2.105)
    sent_before = master.sent
    # The thresholds are irrelevant - this reads numbers out of the summary and
    # never its verdicts - but they have to be permissive or the summary spends
    # its time deciding a rung past the knee has failed, which is the point of
    # the rung.
    extra = ant_verify.listen(rx_dev, rx_reader, {channel: analyzer}, seconds,
                              False, [])
    sent = master.sent - sent_before
    summary = analyzer.summary(100.0, 10.0, None)

    loss_pct, basis = rung_loss(summary, sent)

    signal = summary.get("signal")
    fails = sum(count for name, count in extra.get("events", {}).items()
                if name in ant_verify.RADIO_FAIL_EVENTS)

    return {
        "loss_pct": loss_pct,
        "loss_basis": basis,
        "packets": summary["packets"],
        "master_sent": sent,
        "rx_fail": fails,
        "rssi_dbm_mean": signal["mean_dbm"] if signal else None,
        "rssi_samples": signal["n"] if signal else 0,
        "accumulator_violations": summary["violations"]["count"],
        "events": extra.get("events", {}),
    }


def measure_rung_all(receivers: list[tuple[str, object, object]], channel: int,
                     profile: str, seconds: float, master: MasterDriver,
                     verbose: bool, measure=None) -> dict[str, dict]:
    """One rung on every receiver at once: one thread per receiver, all
    listening to the same transmitted packets in the same window.

    That simultaneity is the whole point of a multi-receiver ladder. Two
    receivers measured one after the other sit in two different rooms as far
    as this bench is concerned (run-to-run drift is as large as the effects
    being compared); measured together, any difference is the receiver's.

    `measure` defaults to measure_rung and is a parameter so the threading can
    be tested without a radio. A receiver whose thread raises gets an `error`
    entry instead of a step, rather than taking the other receivers' rung down
    with it.
    """
    measure = measure or measure_rung
    if len(receivers) == 1:
        name, dev, reader = receivers[0]
        return {name: measure(dev, reader, channel, profile, seconds, master,
                              verbose)}

    out: dict[str, dict] = {}
    lock = threading.Lock()

    def one(name, dev, reader):
        try:
            step = measure(dev, reader, channel, profile, seconds, master,
                           verbose)
        except Exception as exc:  # noqa: BLE001 - reported, not swallowed
            step = {"error": f"{type(exc).__name__}: {exc}"}
        with lock:
            out[name] = step

    threads = [threading.Thread(target=one, args=r, daemon=True,
                                name=f"ant-sens-rx-{r[0]}")
               for r in receivers]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    # Receiver order, not completion order, so the JSON is stable.
    return {name: out[name] for name, _, _ in receivers}


def drain_all(receivers: list[tuple[str, object, object]],
              seconds: float) -> None:
    """Read and discard every receiver's frames for `seconds`, concurrently.

    The settle period after a power change used to be a bare sleep, so each
    receiver went on receiving into its transport queue with nobody reading.
    The queue is bounded: it kept the oldest frames and dropped the rest, so the
    next rung's first reads were stale frames from the settle (hence 34 packets
    against 32 sent) followed by a counter gap of about one settle's worth of
    slots, which the exact-loss rule read as 7 of 40 lost (17.5 %) with 0
    RX_FAIL. Reading through the settle leaves nothing stale at the rung's
    start. One thread per receiver, each blocking on its own reader, because a
    short per-read timeout on USB can lose a frame (ant_probe.READ_TIMEOUT_MS).
    """
    if seconds <= 0:
        return
    end = time.monotonic() + seconds

    def one(reader):
        try:
            while time.monotonic() < end:
                reader.next_frame(end)
        except Exception:  # noqa: BLE001 - the measurement will report a dead port
            pass

    threads = [threading.Thread(target=one, args=(reader,), daemon=True,
                                name=f"ant-sens-drain-{name}")
               for name, _, reader in receivers]
    for t in threads:
        t.start()
    for t in threads:
        t.join()


def run_ladder_multi(receivers: list[tuple[str, object, object]], channel: int,
                     profile: str, rungs: list[int], part: str | None,
                     seconds: float, settle: float, master: MasterDriver,
                     verbose: bool, measure=None) -> dict[str, list[dict]]:
    """The ladder, measured on every receiver at each rung. Returns
    {receiver name: steps}, each list in rung order."""
    steps: dict[str, list[dict]] = {name: [] for name, _, _ in receivers}
    for dbm in rungs:
        level, custom = encode_power(dbm, part)
        if not master.set_power(level, custom):
            # An unacknowledged power-set aborts the rung rather than being
            # measured anyway (see _last_applied_ok above): measuring would
            # proceed at whatever power the transmitter was ALREADY at, which
            # falsifies the ladder's x-axis.
            print(f"  ! {dbm} dBm was not acknowledged by the transmitter - "
                  f"skipping this rung rather than measuring it at the wrong "
                  f"power")
            continue
        # Give the master a slot or two at the new power before anything is
        # counted. A rung that includes the change includes a partial rung.
        # Reading, not sleeping: see drain_all().
        drain_all(receivers, settle)
        rung = measure_rung_all(receivers, channel, profile, seconds, master,
                                verbose, measure)
        for name, step in rung.items():
            if "error" in step:
                print(f"  ! {name} at {dbm:+d} dBm: {step['error']} - rung "
                      f"dropped for this receiver")
                continue
            step["tx_power_dbm"] = dbm
            step["tx_level"] = level
            step["tx_custom"] = custom
            steps[name].append(step)
            if verbose:
                rssi = step["rssi_dbm_mean"]
                who = f"{name}: " if len(receivers) > 1 else ""
                print(f"  {dbm:+4d} dBm: {who}loss {step['loss_pct']:6.2f} % "
                      f"({step['loss_basis']}), {step['packets']} packets"
                      + (f", RSSI {rssi:.1f} dBm" if rssi is not None else ""))
    return steps


def derive(steps: list[dict], target_pct: float) -> dict:
    """Everything the ladder says, including what it declines to say."""
    knee = interpolate_knee(steps, target_pct)
    slope = rssi_slope(steps)
    trustworthy, slope_detail = slope_verdict(slope)

    result = {
        "loss5pct_tx_power_dbm": knee["tx_power_dbm"],
        "knee": knee,
        "rssi_slope": slope,
        "dial_trustworthy": trustworthy,
        "dial_detail": slope_detail,
    }

    # The knee as received power, which is the number that means something off
    # this bench. Derived from a clean reference rung and the dB walked down
    # from it, not read off the rung at the knee itself: packets surviving past
    # the knee are the ones that faded up, so their RSSI is biased high.
    reference = next((s for s in sorted(steps, key=lambda s: -s["tx_power_dbm"])
                      if s.get("rssi_dbm_mean") is not None
                      and s.get("rssi_samples", 0) >= 10
                      and s["loss_pct"] <= 5.0), None)
    if reference is not None and knee["tx_power_dbm"] is not None:
        result["loss5pct_rssi_dbm"] = (
            reference["rssi_dbm_mean"]
            - (reference["tx_power_dbm"] - knee["tx_power_dbm"]))
        result["rssi_reference"] = {
            "tx_power_dbm": reference["tx_power_dbm"],
            "rssi_dbm_mean": reference["rssi_dbm_mean"],
        }
    else:
        result["loss5pct_rssi_dbm"] = None
    return result


# ---------------------------------------------------------------------------
# Bring-up
# ---------------------------------------------------------------------------

def open_master(args, verbose: bool):
    dev = open_device(verbose, serial=args.tx_serial, port=args.tx_port,
                      baud=args.tx_baud or args.baud)
    reader = FrameReader(dev)
    if not reset_stack(dev, reader):
        sys.exit("the transmitter sent no startup message after reset")
    if not command(dev, reader, MESG_NETWORK_KEY_ID,
                   bytes([ap.ANT_PLUS_NETWORK_NUM]) + ANT_PLUS_KEY,
                   "tx ANT+ network key"):
        sys.exit("the transmitter refused the ANT+ network key")

    rng = random.Random(args.seed)
    sensor = ant_sim.SENSORS[args.profile](
        args.channel, args.device_number, args.trans_type,
        ant_sim.Signal(args.watts, args.noise, rng),
        ant_sim.Signal(args.cadence, args.noise, rng))
    if not sensor.bring_up(dev, reader):
        sys.exit(f"the transmitter's channel {sensor.channel} did not open")
    return dev, reader, sensor


def receiver_targets(args) -> list[Target]:
    """Who listens. `--rx` (repeatable, NAME=usb:SERIAL|port:COMn) or the
    single-receiver `--rx-serial` / `--rx-port`, never both - mixing them would
    leave it unclear which one the top-level JSON fields describe."""
    single = args.rx_serial is not None or args.rx_port is not None
    if args.rx and single:
        raise ValueError("give receivers either as --rx (repeatable) or as "
                         "--rx-serial/--rx-port, not both")
    if args.rx:
        names = [t.name for t in args.rx]
        if len(set(names)) != len(names):
            raise ValueError(f"--rx names must be unique, got {names}: the "
                             f"per-receiver results are keyed by name")
        return list(args.rx)
    if args.rx_serial is not None and args.rx_port is not None:
        raise ValueError("give one of --rx-serial / --rx-port")
    if args.rx_port is not None:
        return [Target("rx", "port", args.rx_port)]
    # A bare --rx-serial, or nothing at all (open_device then takes the only
    # USB stick attached, as this tool always has).
    return [Target("rx", "usb", args.rx_serial)]


def open_receiver(args, verbose: bool, target: Target | None = None):
    if target is None:
        target = receiver_targets(args)[0]
    if target.kind == "port":
        dev = open_device(verbose, port=target.value,
                          baud=args.rx_baud or args.baud)
    else:
        dev = open_device(verbose, serial=target.value)
    reader = FrameReader(dev)
    if not reset_stack(dev, reader):
        sys.exit(f"the receiver {target.name} sent no startup message after "
                 f"reset")
    # 0xE0: channel id, RSSI and the receive timestamp. RSSI is not optional
    # here - it is the axis the dial is checked against, and without it this
    # tool cannot tell a working ladder from a stuck one.
    command(dev, reader, ant_verify.MESG_ANTLIB_CONFIG_ID,
            bytes([0x00, ant_verify.LIB_CONFIG_ALL_EXT_FIELDS]),
            "rx extended messages")
    if not command(dev, reader, MESG_NETWORK_KEY_ID,
                   bytes([ap.ANT_PLUS_NETWORK_NUM]) + ANT_PLUS_KEY,
                   "rx ANT+ network key"):
        sys.exit("the receiver refused the ANT+ network key")

    spec = ap.PROFILES[args.profile]
    if not ant_verify.open_slave(dev, reader, args.channel, spec["device_type"],
                                 spec["period"], 0, 0, args.rf_freq):
        sys.exit(f"the receiver's channel {args.channel} did not open")
    return dev, reader


def close_channel(dev, reader, channel: int, what: str) -> None:
    command(dev, reader, MESG_CLOSE_CHANNEL_ID, bytes([channel]),
            f"{what} close ch{channel}")
    if not wait_for_close(reader, channel):
        print(f"  ! {what} channel {channel} never reported closed")
    command(dev, reader, MESG_UNASSIGN_CHANNEL_ID, bytes([channel]),
            f"{what} unassign ch{channel}")


def report(result: dict) -> None:
    receivers = result.get("receivers") or {"rx": {"ladders": result["ladders"]}}
    for name, block in receivers.items():
        if len(receivers) > 1:
            print(f"\n##### receiver {name} #####")
        _report_ladders(block["ladders"])

    for check in result["checks"]:
        print(f"\n{'OK  ' if check['pass'] else 'FAIL'} {check['name']}: "
              f"{check['detail']}")


def _report_ladders(ladders: list[dict]) -> None:
    for index, ladder in enumerate(ladders, start=1):
        print(f"\n=== ladder {index} of {len(ladders)} ===")
        for step in ladder["steps"]:
            rssi = step["rssi_dbm_mean"]
            print(f"  {step['tx_power_dbm']:+4d} dBm  "
                  f"loss {step['loss_pct']:6.2f} %  "
                  f"{step['packets']:5d} packets  "
                  f"{step['rx_fail']:5d} RX_FAIL  "
                  + (f"RSSI {rssi:6.1f} dBm" if rssi is not None
                     else "RSSI      -   ")
                  + f"  [{step['loss_basis']}]")
        knee = ladder["knee"]
        if knee["tx_power_dbm"] is None:
            print(f"  no 5 % point: {knee['reason']}")
        else:
            print(f"  5 % loss at {knee['tx_power_dbm']:.2f} dBm transmitted "
                  f"({knee['reason']})")
            if ladder.get("loss5pct_rssi_dbm") is not None:
                print(f"    which is {ladder['loss5pct_rssi_dbm']:.1f} dBm at "
                      f"the receiver, from the "
                      f"{ladder['rssi_reference']['tx_power_dbm']:+d} dBm rung")
        print(f"  dial: {ladder['dial_detail']}")


def assemble(ladders_by_rx: dict[str, list[dict]], *, profile: str,
             rf_channel: int, seconds: float, rungs: list[int],
             part: str | None, max_repeat_delta_db: float, repeat: int,
             master_sent: int, master_fallbacks: int,
             master_failures: list[str],
             tx_modulation: str = "unknown") -> dict:
    """The result document, from already-derived ladders.

    `ladders_by_rx` is {receiver name: [ladder, ...]} in receiver order, each
    ladder being {"steps": [...]} plus derive()'s block. With more than one
    receiver every per-ladder check is made per receiver and named after it;
    the top-level `ladders`, `steps`, `loss5pct_*` and `repeat_spread_db`
    describe the FIRST receiver, so a single-receiver consumer
    (archive/benchmarks/baseline.schema.json) reads exactly what it always did.
    """
    names = list(ladders_by_rx)
    multi = len(names) > 1
    checks: list[dict] = []

    def check(name: str, ok: bool, detail: str) -> None:
        checks.append({"name": name, "pass": bool(ok), "detail": detail})

    receivers: dict[str, dict] = {}
    for name in names:
        ladders = ladders_by_rx[name]
        knees = [ladder["loss5pct_tx_power_dbm"] for ladder in ladders]
        spread = agreement_db(knees)
        tag = f" [{name}]" if multi else ""
        check("knee reached" + tag,
              bool(ladders) and all(k is not None for k in knees),
              "; ".join(ladder["knee"]["reason"] for ladder in ladders)
              or "no ladder was measured")
        check("dial" + tag,
              bool(ladders) and all(ladder["dial_trustworthy"]
                                    for ladder in ladders),
              "; ".join(ladder["dial_detail"] for ladder in ladders)
              or "no ladder was measured")
        if spread is not None:
            # The Phase 0 gate. Everything downstream of this file is graded
            # against a 1 dB claim, and an instrument whose own repeat is
            # worse than 1 dB cannot grade one - so this failing means Phases
            # 2 and 5 have no gate, not that this run was unlucky.
            check("repeatability" + tag, spread <= max_repeat_delta_db,
                  f"{len(knees)} ladders spread {spread:.2f} dB "
                  f"(limit {max_repeat_delta_db:.2f} dB). Below the limit the "
                  f"instrument can grade a 1 dB claim; above it, nothing that "
                  f"depends on one has a gate")
        elif repeat > 1:
            check("repeatability" + tag, False,
                  "not every ladder produced a 5 % point, so they cannot be "
                  "compared")
        first = ladders[0] if ladders else {}
        receivers[name] = {
            "ladders": ladders,
            "steps": first.get("steps", []),
            "knee": first.get("knee"),
            "loss5pct_tx_power_dbm": knees[0] if knees else None,
            "loss5pct_rssi_dbm": first.get("loss5pct_rssi_dbm"),
            "rssi_reference": first.get("rssi_reference"),
            "rssi_slope": first.get("rssi_slope"),
            "dial_trustworthy": (bool(ladders)
                                 and all(ladder["dial_trustworthy"]
                                         for ladder in ladders)),
            "dial_detail": first.get("dial_detail"),
            "repeat_spread_db": spread,
        }

    # Transmitter-side checks, once: there is one master however many listen.
    if master_fallbacks:
        check("EVENT_TX pacing", False,
              f"{master_fallbacks} of {master_sent} messages went out on the "
              f"wall-clock fallback rather than paced by EVENT_TX, so the "
              f"transmitter's rate was guessed and the loss figures are not "
              f"the link's")
    else:
        check("EVENT_TX pacing", True,
              f"all {master_sent} messages paced by EVENT_TX")
    for failure in master_failures:
        check("transmit power accepted", False, failure)

    head = receivers[names[0]] if names else {}
    head_ladders = head.get("ladders", [])
    return {
        "method": "tx_ladder",
        "transmitter": "ant_sim_py",
        "profile": profile,
        "rf_channel": rf_channel,
        "seconds_per_step": seconds,
        "rungs": rungs,
        "tx_part": part,
        "tx_modulation": tx_modulation,
        "ladders": head_ladders,
        # The fields archive/benchmarks/baseline.schema.json names, lifted from
        # the first ladder, so this block can be pasted into a baseline whole.
        "steps": [{"tx_power_dbm": s["tx_power_dbm"],
                   "loss_exact_pct": s["loss_pct"],
                   # Which counter the figure came from. Named, because past
                   # the knee it is not the transmitter's event counter and a
                   # field called loss_exact_pct would otherwise say it was.
                   "loss_basis": s["loss_basis"],
                   "packets": s["packets"],
                   "rx_fail": s["rx_fail"],
                   "rssi_dbm_mean": s["rssi_dbm_mean"]}
                  for s in head_ladders[0]["steps"]] if head_ladders else [],
        "loss5pct_tx_power_dbm": head.get("loss5pct_tx_power_dbm"),
        "loss5pct_rssi_dbm": head.get("loss5pct_rssi_dbm"),
        "repeat_spread_db": head.get("repeat_spread_db"),
        "receivers": receivers,
        "checks": checks,
        "pass": all(c["pass"] for c in checks),
    }


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--profile", default="power", choices=sorted(ap.PROFILES),
                        help="profile to transmit and measure (default: power)")
    parser.add_argument("--seconds", type=float, default=60.0,
                        help="how long to measure each rung (default: 60). At "
                             "~4 Hz that is 240 packets, so one packet is "
                             "0.42 %% - the resolution the 5 %% point is read "
                             "at")
    parser.add_argument("--settle", type=float, default=2.0,
                        help="seconds after changing power before counting "
                             "again (default: 2)")
    parser.add_argument("--target", type=float, default=5.0,
                        help="loss percentage the reported point is at "
                             "(default: 5)")
    parser.add_argument("--repeat", type=int, default=1,
                        help="run the whole ladder this many times. Two is the "
                             "Phase 0 acceptance run: the instrument is only "
                             "good enough to grade a 1 dB claim if two ladders "
                             "on an unchanged rig agree to within 1 dB")
    parser.add_argument("--max-repeat-delta-db", type=float, default=1.0,
                        help="how far repeated ladders may disagree "
                             "(default: 1.0, matching gates.sensitivity)")
    parser.add_argument("--rungs", default="levels", choices=("levels", "fine"),
                        help="levels: the six ANT power levels, -20 to +8 dBm, "
                             "which every stick supports. fine: the part's own "
                             "register table via the custom byte, which needs "
                             "--tx-part and needs the transmitter's firmware to "
                             "carry byte 2 of 0x60 (default: levels)")
    parser.add_argument("--tx-part", default="nrf52840",
                        choices=sorted(PART_FINE_DBM),
                        help="the transmitter's SoC, for --rungs fine. The raw "
                             "TXPOWER encoding differs between parts and there "
                             "is no way to ask the board (default: nrf52840)")
    parser.add_argument("--tx-modulation", default="unknown",
                        choices=TX_MODULATIONS,
                        help="what the transmitter's image sends 1 Mbit/s "
                             "frames in, recorded in the JSON. The board "
                             "cannot be asked (default: unknown)")
    parser.add_argument("--top-dbm", type=int,
                        help="drop rungs above this")
    parser.add_argument("--bottom-dbm", type=int,
                        help="drop rungs below this")
    parser.add_argument("--rf-freq", type=int, default=ANT_PLUS_FREQ,
                        help="RF frequency as MHz above 2400 (default: 57)")
    parser.add_argument("--channel", type=int, default=0)
    parser.add_argument("--device-number", type=int, default=0x3A17)
    parser.add_argument("--trans-type", type=int, default=5)
    parser.add_argument("--watts", type=float, default=100.0)
    parser.add_argument("--cadence", type=float, default=80.0)
    parser.add_argument("--noise", type=float, default=3.0)
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--tx-serial", help="serial suffix of the transmitter")
    parser.add_argument("--tx-port", help="serial port of the transmitter")
    parser.add_argument("--rx-serial", help="serial suffix of the receiver")
    parser.add_argument("--rx-port", help="serial port of the receiver")
    parser.add_argument("--rx", type=parse_target, action="append",
                        default=[], metavar="NAME=usb:SERIAL|port:COMn",
                        help="a receiver; repeat for several, all measured "
                             "at the same moment on every rung (one thread "
                             "each), giving one knee per receiver. Replaces "
                             "--rx-serial/--rx-port. --rx-baud applies to "
                             "every port: receiver")
    parser.add_argument("--baud", type=int, default=115200,
                        help="serial baud for both sides, unless overridden "
                             "per-side (the TI LaunchXL's XDS110 backchannel "
                             "is fixed at 57600, not 115200)")
    parser.add_argument("--tx-baud", type=int,
                        help="overrides --baud for the transmitter")
    parser.add_argument("--rx-baud", type=int,
                        help="overrides --baud for the receiver")
    parser.add_argument("--json", metavar="FILE", nargs="?", const="-",
                        help="write the sensitivity block as JSON, in the shape "
                             "archive/benchmarks/baseline.schema.json expects "
                             "(to stdout if no file)")
    parser.add_argument("-q", "--quiet", action="store_true")
    args = parser.parse_args()

    json_to_stdout = args.json == "-"
    verbose = not args.quiet and not json_to_stdout

    stack = contextlib.ExitStack()
    if json_to_stdout:
        stack.enter_context(contextlib.redirect_stdout(sys.stderr))

    part = args.tx_part if args.rungs == "fine" else None
    try:
        # A part with a ceiling below +8 dBm (the nRF5340 network core's is
        # 0) cannot run the coarse ladder's top rungs either: the firmware
        # clamps them, so trim to the ceiling whichever rung set is in use.
        top = args.top_dbm
        ceiling = PART_MAX_DBM.get(args.tx_part)
        if ceiling is not None and (top is None or top > ceiling):
            top = ceiling
        rungs = ladder_dbm(args.rungs, part, top, args.bottom_dbm)
        targets = receiver_targets(args)
    except ValueError as exc:
        sys.exit(str(exc))

    print(f"Ladder: {', '.join(f'{d:+d}' for d in rungs)} dBm, "
          f"{args.seconds:.0f} s per rung, {args.repeat} pass(es)")
    print(f"Estimated bench time: "
          f"{args.repeat * len(rungs) * (args.seconds + args.settle) / 60.0:.0f} "
          f"minutes")

    print("\nOpening the transmitter")
    tx_dev, tx_reader, sensor = open_master(args, verbose)
    receivers = []
    for target in targets:
        print(f"\nOpening the receiver {target.name} "
              f"({target.kind}:{target.value})")
        rx_dev, rx_reader = open_receiver(args, verbose, target)
        receivers.append((target.name, rx_dev, rx_reader))

    master = MasterDriver(tx_dev, tx_reader, sensor, verbose)
    master.start()

    ladders_by_rx: dict[str, list[dict]] = {t.name: [] for t in targets}
    try:
        for pass_index in range(args.repeat):
            print(f"\nLadder {pass_index + 1} of {args.repeat}")
            by_rx = run_ladder_multi(receivers, args.channel, args.profile,
                                     rungs, part, args.seconds, args.settle,
                                     master, verbose)
            for name, steps in by_rx.items():
                ladder = {"steps": steps}
                ladder.update(derive(steps, args.target))
                ladders_by_rx[name].append(ladder)
    finally:
        master.stop()
        master.join(timeout=5.0)
        print("\nClosing")
        for name, rx_dev, rx_reader in receivers:
            close_channel(rx_dev, rx_reader, args.channel, f"rx {name}")
        close_channel(tx_dev, tx_reader, args.channel, "tx")
        for _, rx_dev, _ in receivers:
            close_device(rx_dev)
        close_device(tx_dev)

    result = assemble(ladders_by_rx, profile=args.profile,
                      rf_channel=args.rf_freq, seconds=args.seconds,
                      rungs=rungs, part=part,
                      max_repeat_delta_db=args.max_repeat_delta_db,
                      repeat=args.repeat, master_sent=master.sent,
                      master_fallbacks=master.fallbacks,
                      master_failures=master.failures,
                      tx_modulation=args.tx_modulation)
    result["receiver_targets"] = {t.name: f"{t.kind}:{t.value}"
                                  for t in targets}

    stack.close()

    if json_to_stdout:
        json.dump(result, sys.stdout, indent=2)
        sys.stdout.write("\n")
        return 0 if result["pass"] else 1

    report(result)
    if args.json:
        with open(args.json, "w", encoding="utf-8") as handle:
            json.dump(result, handle, indent=2)
        print(f"\nwrote {args.json}")

    print("\nPASS" if result["pass"] else "\nFAILED")
    return 0 if result["pass"] else 1


if __name__ == "__main__":
    sys.exit(main())
