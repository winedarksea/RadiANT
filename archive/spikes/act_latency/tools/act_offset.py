# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""Fast-beacon timing offset on air (CONFIG_RADIANT_FAST_SLOT_OFFSET).

Two gear changers at 120 Hz (period 273) on the same RF channel. Pair A is a
component and a lever that presses by itself (`act auto`, link `ri`). B is a
second component with no lever: a beacon source, as a neighbour's would be. A
Garmin stick runs one 4 Hz observer per component (period 8190, every 30th
slot), the display's view: the offset must leave it unchanged.

Equal periods keep the phase they start with, so every segment restarts B
after a random delay: the segment, not the press, is the sample. Each round
runs every arm once, in random order.

  python act_offset.py --out DIR --rounds 36 --presses 40 [--arms 1,2] [--seed 1]

Arms (docs/evidence/bench/2026-12-18-fast-beacon-offset.md):
  1  same RF 57, offset off on both
  2  same RF 57, offset on both
  3  same RF 57, offset on B only (a neighbour on old firmware)
  4  B on RF 66, offset on both (the cost of the offset alone)
  5  B silent, offset off
  6  B silent, offset on

Writes DIR/segments.jsonl; act_offset_report.py summarises it against the pass
limits fixed before the run.
"""
import argparse
import json
import os
import random
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(__file__))
from act_bench import Shell, parse_kv  # noqa: E402
import act_master as am  # noqa: E402

PERIOD = 273
OBS_PERIOD = 8190
EV_RX_FAIL, EV_GO_TO_SEARCH = 0x02, 0x08

# arm: (offset on A, offset on B, RF of B or None for silent)
ARMS = {
    "1": (False, False, 57),
    "2": (True, True, 57),
    "3": (False, True, 57),
    "4": (True, True, 66),
    "5": (False, False, None),
    "6": (True, False, None),
}


class Observers:
    """Two 4 Hz slaves on the stick, ch0 on component A, ch1 on B."""

    def __init__(self, serial, dev_a, dev_b):
        self.dev = am.open_device(False, serial=serial)
        self.reader = am.FrameReader(self.dev, timeout_ms=200)
        if not am.reset_stack(self.dev, self.reader):
            sys.exit("observer stick: no startup message after reset")
        rc = am.send(self.dev, self.reader, am.NETWORK_KEY, bytes([0]) + am.ANT_PLUS_KEY)
        if rc != 0:
            sys.exit(f"observer stick: key refused {rc}")
        for ch, num in ((0, dev_a), (1, dev_b)):
            for mid, p in ((am.ASSIGN, [ch, 0x00, 0]),
                           (am.CHANNEL_ID, [ch, num & 0xFF, num >> 8, 0x74, 0]),
                           (am.PERIOD, [ch, OBS_PERIOD & 0xFF, OBS_PERIOD >> 8]),
                           (am.RADIO_FREQ, [ch, 57]),
                           (0x44, [ch, 255]),
                           (am.OPEN, [ch])):
                rc = am.send(self.dev, self.reader, mid, p)
                if rc != 0:
                    sys.exit(f"observer ch{ch}: 0x{mid:02X} refused {rc}")
        self.lock = threading.Lock()
        self.pending = []
        self._zero()
        self.run = True
        self.t = threading.Thread(target=self._rx, daemon=True)
        self.t.start()

    def _zero(self):
        self.c = {ch: {"heard": 0, "rx_fail": 0, "losses": 0} for ch in (0, 1)}

    def freq_b(self, rf):
        with self.lock:
            self.pending.append(am.frame(am.RADIO_FREQ, bytes([1, rf])))

    def _rx(self):
        while self.run:
            with self.lock:
                out, self.pending = self.pending, []
            for f in out:
                self.dev.write(am.EP_OUT, f)
            r = self.reader.next_frame(time.monotonic() + 0.3)
            if r is None:
                continue
            mid, p = r
            with self.lock:
                if mid in (am.BROADCAST, am.ACKED) and len(p) >= 1 and p[0] in self.c:
                    self.c[p[0]]["heard"] += 1
                elif mid == am.RESPONSE and len(p) >= 3 and p[1] == 1 and p[0] in self.c:
                    if p[2] == EV_RX_FAIL:
                        self.c[p[0]]["rx_fail"] += 1
                    elif p[2] == EV_GO_TO_SEARCH:
                        self.c[p[0]]["losses"] += 1

    def take(self, reset=False):
        with self.lock:
            out = {f"ch{k}": dict(v) for k, v in self.c.items()}
            if reset:
                self._zero()
        return out


def dump(sh):
    txt = sh.cmd("act dump", wait=4.0, until="DUMP END")
    out = []
    for line in txt.splitlines():
        if line.startswith("D "):
            out += [int(x) for x in line[2:].split(",") if x.strip().isdigit()]
    return out


def first(txt):
    lines = txt.strip().splitlines()
    return lines[1].strip() if len(lines) > 1 else txt.strip()


def segment(a, comp, rem, comp_b, obs, name, rnd, cur):
    off_a, off_b, rf_b = ARMS[name]
    on = lambda v: "on" if v else "off"  # noqa: E731
    if cur.get("off_a") != off_a:
        comp.cmd(f"act offset {on(off_a)}", wait=0.5)
        rem.cmd(f"act offset {on(off_a)}", wait=0.5)
        cur["off_a"] = off_a
    # B restarts every segment, after a random delay: a fresh phase.
    comp_b.cmd("act master off", wait=0.5)
    comp_b.cmd(f"act offset {on(off_b)}", wait=0.3)
    if rf_b is not None:
        if cur.get("rf_b") != rf_b:
            obs.freq_b(rf_b)
            cur["rf_b"] = rf_b
        time.sleep(random.uniform(0.0, 0.25))
        comp_b.cmd(f"act freq {rf_b}", wait=1.0, until="reopen rc")
    time.sleep(1.5)                       # the lever relocks after a change
    comp.cmd("act status reset", wait=0.4)
    rem.cmd("act status reset", wait=0.4)
    rem.cmd("act stats reset", wait=0.4)
    obs.take(reset=True)
    t0 = time.time()
    rem.cmd(f"act auto {a.gap[0]} {a.gap[1]}", wait=0.3)
    time.sleep(a.presses * sum(a.gap) / 2000.0 * 0.95)
    while True:
        rs = parse_kv(rem.cmd("act status", wait=0.5), "STATUS remote")
        if int(rs.get("presses", 0)) >= a.presses or time.time() - t0 > a.presses * 1.5 + 20:
            break
        time.sleep(0.1)
    rem.cmd("act auto 0", wait=0.3)
    secs = time.time() - t0
    time.sleep(2.5)                       # the last press's retries finish
    observers = obs.take()
    rec = {
        "arm": name, "round": rnd, "time": time.strftime("%Y-%m-%dT%H:%M:%S"),
        "offset_a": off_a, "offset_b": off_b, "rf_b": rf_b, "seconds": round(secs, 1),
        "lever_a": parse_kv(rem.cmd("act status", wait=0.6), "STATUS remote"),
        "stats_a": parse_kv(rem.cmd("act stats", wait=0.6), "STATS"),
        "samples_us": dump(rem),
        "comp_a": parse_kv(comp.cmd("act status", wait=0.6), "STATUS component"),
        "comp_b": parse_kv(comp_b.cmd("act status", wait=0.6), "STATUS component"),
        "observers": observers,
        "obs_expected": round(secs * 32768 / OBS_PERIOD, 1),
    }
    if a.mpsl:
        # The MPSL gate logs its counters every 5 s (D2STAT, D2BOOK, ...):
        # keep the first full set after the segment.
        txt = comp.cmd("", wait=5.5)
        rec["gate_log"] = [l.strip() for l in txt.splitlines() if " D2" in l or "UNPEND" in l]
    with open(os.path.join(a.out, "segments.jsonl"), "a") as f:
        f.write(json.dumps(rec) + "\n")
    la, st, ca = rec["lever_a"], rec["stats_a"], rec["comp_a"]
    print(f"{rnd:3d} arm {name} presses={la.get('presses')} exec={ca.get('exec')} "
          f"ok={st.get('ok')} lost={st.get('lost')} p50={st.get('p50')} p95={st.get('p95')} "
          f"max={st.get('max')} | obs A {observers['ch0']['heard']} B {observers['ch1']['heard']} "
          f"/ {rec['obs_expected']:.0f} losses {observers['ch0']['losses']}/{observers['ch1']['losses']}",
          flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--comp", required=True, help="component A shell")
    ap.add_argument("--remote", required=True, help="lever A shell")
    ap.add_argument("--comp-b", required=True, help="component B shell")
    ap.add_argument("--stick", default="006", help="observer stick USB serial suffix")
    ap.add_argument("--dev-a", type=int, default=30001)
    ap.add_argument("--dev-b", type=int, default=30003)
    ap.add_argument("--rounds", type=int, default=36)
    ap.add_argument("--presses", type=int, default=40)
    ap.add_argument("--gap", type=int, nargs=2, default=[150, 450])
    ap.add_argument("--arms", default=",".join(ARMS))
    ap.add_argument("--seed", type=int)
    ap.add_argument("--mpsl", action="store_true",
                    help="component A is the MPSL build: keep its gate log per segment")
    ap.add_argument("--comp-extra", action="append", default=[],
                    help="more component A setup lines, e.g. \"act phone\" (BLE advertising)")
    a = ap.parse_args()
    random.seed(a.seed)
    os.makedirs(a.out, exist_ok=True)
    comp, rem, comp_b = Shell(a.comp), Shell(a.remote), Shell(a.comp_b)
    setup = (
        (comp, ["act stop", "act fwd off", "act r1 off", "act standby 0", "act shift 0 60",
                f"act period {PERIOD}", f"act devnum {a.dev_a}", "act freq 57", "act offset off",
                "act link ri", "act master on"] + a.comp_extra),
        (comp_b, ["act stop", "act fwd off", "act r1 off", "act standby 0",
                  f"act period {PERIOD}", f"act devnum {a.dev_b}", "act freq 57",
                  "act offset off", "act link ri", "act master on"]),
        (rem, ["act auto 0", "act r1 off", "act drop 0", f"act period {PERIOD}",
               f"act devnum {a.dev_a}", "act freq 57", "act offset off", "act link ri"]),
    )
    for s, cmds in setup:
        for c in cmds:
            print("  ", c, "->", first(s.cmd(c, wait=1.0)), flush=True)
    obs = Observers(a.stick, a.dev_a, a.dev_b)
    cur = {"off_a": False, "rf_b": 57}
    for rnd in range(a.rounds):
        order = a.arms.split(",")
        random.shuffle(order)
        for name in order:
            segment(a, comp, rem, comp_b, obs, name, rnd, cur)
    obs.run = False
    print("ALLDONE")


if __name__ == "__main__":
    main()
