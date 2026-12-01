#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""No-verifier A/B on air for device provenance (milestone 1 bench 4c):
the same device, provenance on vs off, alternated in one window, measured
at several receivers at once.

    python tools/ant_prov_ab.py --dev 12345 --type 0x11 \\
        --arm A=build/cu_pvb_st/zephyr/zephyr.hex \\
        --arm B=build/cu_pvb_st_np/zephyr/zephyr.hex \\
        --order ABABABAB --seconds 180 --probe 1057737173 \\
        --receiver garmin=usb:006 --receiver net5340=port:COM5@115200 \\
        --out ab.json

Each leg flashes the arm's image on the nRF54L15 DK through the guarded
scripts/flash_sim_jlink.ps1 (no erase, so the identity and certificate
records survive), waits for the boot plus a random delay, then opens one
pinned slave channel per receiver, each after its own random delay over two
channel periods (bench-reopen-phase-lock: a fixed reopen delay samples one
search phase), and listens.

Per receiver and leg: packets, slots missed (from the radio's receive
timestamp where the stick reports one, else the host clock), RX_FAIL
events, the power page's rate (FE-C page 25, Bicycle Power page 0x10) and
its inter-arrival gaps, every page's count, and the acquisition time.
Receivers listening to the same device in the same window are each other's
control: a room change moves every receiver, an image change moves the
device.
"""

from __future__ import annotations

import argparse
import collections
import json
import os
import random
import statistics
import subprocess
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_wire as w  # noqa: E402
from ant_fec_control import command  # noqa: E402
from ant_probe import FrameReader, close_device, open_device, reset_stack  # noqa: E402
from ant_verify import extended_fields, open_slave  # noqa: E402

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FLASH = os.path.join(REPO, "scripts", "flash_sim_jlink.ps1")
ANT_PLUS_KEY = bytes([0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45])
POWER_PAGE = {0x11: 0x19, 0x0B: 0x10}
PERIOD = {0x11: 8192, 0x0B: 8182}
EVENT_RX_FAIL = 0x02
EVENT_RX_FAIL_GO_TO_SEARCH = 0x08


def parse_receiver(text):
    name, _, where = text.partition("=")
    kind, _, val = where.partition(":")
    baud = 57600
    if "@" in val:
        val, b = val.split("@")
        baud = int(b)
    if kind not in ("usb", "port") or not name or not val:
        raise argparse.ArgumentTypeError("NAME=usb:SERIAL or NAME=port:COMn[@baud]")
    return name, kind, val, baud


def flash(hexpath, probe):
    cmd = ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
           FLASH, "-HexPath", hexpath, "-Serial", str(probe)]
    out = subprocess.run(cmd, capture_output=True, text=True, timeout=300)
    text = out.stdout + out.stderr
    ok = ("Cannot connect" not in text and "ERROR" not in text.upper().replace(
        "ERRORS", "") and "O.K." in text and out.returncode == 0)
    return ok, text


class Listener(threading.Thread):
    def __init__(self, name, kind, val, baud, dev, dtype, tt, seconds, delay):
        super().__init__(daemon=True)
        self.name_ = name
        self.kind, self.val, self.baud = kind, val, baud
        self.dev, self.dtype, self.tt = dev, dtype, tt
        self.seconds, self.delay = seconds, delay
        self.rows = []          # (host t, rx_ticks or None, page0, rssi)
        self.events = collections.Counter()
        self.error = None
        self.t_open = None

    def setup(self):
        """Open and reset the stick, in the caller's thread: libusb0 opens
        of two sticks racing in threads left both deaf (2026-12-01)."""
        try:
            if self.kind == "usb":
                self.d = open_device(False, serial=self.val)
            else:
                self.d = open_device(False, port=self.val, baud=self.baud)
            self.rd = FrameReader(self.d)
            if not reset_stack(self.d, self.rd):
                raise RuntimeError("no startup message")
            command(self.d, self.rd, w.MESG_ANTLIB_CONFIG_ID,
                    bytes([0x00, 0xE0]), "extended messages")
            if not command(self.d, self.rd, w.MESG_NETWORK_KEY_ID,
                           bytes([0]) + ANT_PLUS_KEY, "network key"):
                raise RuntimeError("network key refused")
        except Exception as exc:  # noqa: BLE001
            self.error = "%s: %s" % (type(exc).__name__, exc)

    def run(self):
        if self.error:
            return
        try:
            self._run()
        except Exception as exc:  # noqa: BLE001
            self.error = "%s: %s" % (type(exc).__name__, exc)

    def _run(self):
        d, rd = self.d, self.rd
        try:
            time.sleep(self.delay)
            if not open_slave(d, rd, 0, self.dtype, PERIOD[self.dtype],
                              self.dev, self.tt):
                raise RuntimeError("channel did not open")
            self.t_open = time.monotonic()
            end = self.t_open + self.seconds
            while time.monotonic() < end:
                r = rd.next_frame(min(end, time.monotonic() + 0.25))
                if r is None:
                    continue
                msg_id, body = r
                t = time.monotonic() - self.t_open
                if msg_id in (w.MESG_BROADCAST_DATA_ID,
                              w.MESG_ACKNOWLEDGED_DATA_ID) and len(body) >= 9:
                    f = extended_fields(bytes(body))
                    self.rows.append((t, f.get("rx_ticks"), body[1],
                                      f.get("rssi_dbm")))
                elif msg_id == w.MESG_RESPONSE_EVENT_ID and len(body) >= 3 \
                        and body[1] == w.MESG_EVENT_ID:
                    self.events[body[2]] += 1
            command(d, rd, w.MESG_CLOSE_CHANNEL_ID, bytes([0]), "close")
        finally:
            close_device(d)


def analyse(rows, events, dtype):
    if len(rows) < 2:
        return {"packets": len(rows), "events": dict(events)}
    period = PERIOD[dtype]
    missed = 0
    radio = rows[0][1] is not None
    for (t0, r0, _, _), (t1, r1, _, _) in zip(rows, rows[1:]):
        host = (t1 - t0) * 32768
        ticks = host
        if r0 is not None and r1 is not None:
            g = (r1 - r0) & 0xFFFF
            m = round((host - g) / 65536)
            cand = g + 65536 * max(m, 0)
            # A stick whose timestamp does not move (the Garmin USB-m
            # reports a constant) falls back to the host clock.
            if abs(cand - host) < period * 0.6:
                ticks = cand
            else:
                radio = False
        slots = max(1, round(ticks / period))
        missed += slots - 1
    n = len(rows)
    pp = POWER_PAGE[dtype]
    pt = [r[0] for r in rows if r[2] == pp]
    gaps = sorted(b - a for a, b in zip(pt, pt[1:]))
    span = rows[-1][0] - rows[0][0]
    rssi = [r[3] for r in rows if r[3] is not None]

    def pct(q):
        return round(gaps[min(len(gaps) - 1, int(q * len(gaps)))], 3) \
            if gaps else None

    return {
        "packets": n, "missed": missed,
        "loss_pct": round(100.0 * missed / (n + missed), 3),
        "radio_clock": radio,
        "acquired_s": round(rows[0][0], 3), "span_s": round(span, 3),
        "power_pages": len(pt),
        "power_per_s": round(len(pt) / span, 4) if span else None,
        "power_gap_mean_s": round(statistics.mean(gaps), 4) if gaps else None,
        "power_gap_p50_s": pct(0.50), "power_gap_p99_s": pct(0.99),
        "power_gap_max_s": round(gaps[-1], 3) if gaps else None,
        "power_gaps_over_1s": sum(1 for g in gaps if g > 1.0),
        "power_gaps_over_2s": sum(1 for g in gaps if g > 2.0),
        "pages": {"0x%02X" % k: v for k, v in sorted(
            collections.Counter(r[2] for r in rows).items())},
        "rx_fail": events.get(EVENT_RX_FAIL, 0),
        "rx_fail_go_to_search": events.get(EVENT_RX_FAIL_GO_TO_SEARCH, 0),
        "events": {"0x%02X" % k: v for k, v in sorted(events.items())},
        "rssi_mean_dbm": round(statistics.mean(rssi), 1) if rssi else None,
    }


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--dev", type=int, required=True)
    ap.add_argument("--type", type=lambda s: int(s, 0), default=0x11)
    ap.add_argument("--tt", type=int, default=5)
    ap.add_argument("--arm", action="append", required=True,
                    help="LETTER=hex path")
    ap.add_argument("--order", default="ABABABAB")
    ap.add_argument("--seconds", type=float, default=180.0)
    ap.add_argument("--probe", default="1057737173")
    ap.add_argument("--receiver", type=parse_receiver, action="append",
                    required=True)
    ap.add_argument("--boot-s", type=float, default=4.0)
    ap.add_argument("--no-flash", action="store_true",
                    help="listen only (one leg per letter, image as is)")
    ap.add_argument("--out", required=True)
    args = ap.parse_args(argv)
    arms = dict(a.split("=", 1) for a in args.arm)
    rng = random.Random()
    legs = []
    for i, letter in enumerate(args.order):
        hexpath = arms[letter]
        leg = {"leg": i, "arm": letter, "hex": hexpath,
               "start_unix": round(time.time(), 1)}
        if not args.no_flash:
            ok, text = flash(hexpath, args.probe)
            leg["flash_ok"] = ok
            if not ok:
                leg["flash_tail"] = text[-3000:]
                legs.append(leg)
                print("leg %d %s: FLASH FAILED" % (i, letter), flush=True)
                break
        boot = args.boot_s + rng.uniform(0.0, 1.0)
        time.sleep(boot)
        leg["boot_wait_s"] = round(boot, 3)
        ls = []
        for (name, kind, val, baud) in args.receiver:
            delay = rng.uniform(0.0, 2 * PERIOD[args.type] / 32768)
            ls.append(Listener(name, kind, val, baud, args.dev, args.type,
                               args.tt, args.seconds, delay))
        for x in ls:
            x.setup()
        for x in ls:
            x.start()
        for x in ls:
            x.join(args.seconds + 60)
        leg["receivers"] = {}
        for x in ls:
            r = analyse(x.rows, x.events, args.type)
            r["open_delay_s"] = round(x.delay, 3)
            if x.error:
                r["error"] = x.error
            leg["receivers"][x.name_] = r
        legs.append(leg)
        print("leg %d %s: %s" % (i, letter, json.dumps(
            {k: {kk: v.get(kk) for kk in ("packets", "loss_pct",
                                          "power_per_s", "power_gap_max_s",
                                          "rx_fail", "error")}
             for k, v in leg["receivers"].items()})), flush=True)
        with open(args.out, "w", encoding="utf-8") as f:
            json.dump({"args": vars(args), "legs": legs}, f, indent=2,
                      default=str)
    # per arm, per receiver
    summary = collections.defaultdict(lambda: collections.defaultdict(list))
    for leg in legs:
        for name, r in leg.get("receivers", {}).items():
            if "loss_pct" in r:
                summary[leg["arm"]][name].append(r)
    table = {}
    for arm, recs in summary.items():
        for name, rs in recs.items():
            table["%s/%s" % (arm, name)] = {
                "legs": len(rs),
                "loss_pct": [r["loss_pct"] for r in rs],
                "power_per_s": [r["power_per_s"] for r in rs],
                "power_gap_max_s": [r["power_gap_max_s"] for r in rs],
                "power_gap_p99_s": [r["power_gap_p99_s"] for r in rs],
            }
    print(json.dumps(table, indent=1))
    with open(args.out, "w", encoding="utf-8") as f:
        json.dump({"args": vars(args), "legs": legs, "table": table}, f,
                  indent=2, default=str)
    return 0


if __name__ == "__main__":
    sys.exit(main())
