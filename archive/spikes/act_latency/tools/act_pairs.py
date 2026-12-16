# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""Two drivetrains side by side, at equal and at mixed beacon periods.

Pair A is the wired pair (gear changer and lever spike images, link `ri`).
Pair B is an ANT serial device run as a second gear changer (see act_master.py)
and a spike lever that presses by itself (`act auto`).

Two masters of equal period keep the phase they start with, give or take a few
ppm, so one long run samples one alignment. This runs many short segments
instead. Each one restarts master B after a random delay, so the segment, not the
press, is the sample. Every round runs all the arms once, in random order.

  python act_pairs.py --out DIR --rounds 30 --presses 60 [--arms a,b] [--seed 1]

Writes DIR/segments.jsonl, one line per segment, with every latency in press
order. Summarise it with act_pairs_report.py.
"""
import argparse
import json
import os
import queue
import random
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(__file__))
from act_bench import Shell, parse_kv  # noqa: E402
import act_master as am  # noqa: E402

# name: (period A, period B or None, RF B)
ARMS = {
    "273/273": (273, 273, 57),
    "315/315": (315, 315, 57),
    "273/315": (273, 315, 57),
    "315/273": (315, 273, 57),
    "273 apart": (273, 273, 66),
    "315 apart": (315, 315, 66),
}


class MasterB:
    def __init__(self, port, baud, dev_num):
        self.num = dev_num
        self.dev = am.open_device(False, port=port, baud=baud)
        self.reader = am.FrameReader(self.dev, timeout_ms=200)
        if not am.reset_stack(self.dev, self.reader):
            sys.exit("master B: no startup message after reset")
        self.resp = queue.Queue()
        self.lock = threading.Lock()
        self.ctrs, self.frames, self.tx = set(), 0, 0
        self.run = True
        self.closed = threading.Event()
        self.t = threading.Thread(target=self._rx, daemon=True)
        self.t.start()
        self._send(am.NETWORK_KEY, bytes([0]) + am.ANT_PLUS_KEY)

    def _rx(self):
        while self.run:
            r = self.reader.next_frame(time.monotonic() + 0.3)
            if r is None:
                continue
            mid, p = r
            if mid == am.ACKED and len(p) >= 9:
                with self.lock:
                    self.frames += 1
                    self.ctrs.add(p[2] | (p[3] << 8))
            elif mid == am.RESPONSE and len(p) >= 3:
                if p[1] != 1:
                    self.resp.put((p[1], p[2]))
                elif p[2] == 3:      # EVENT_TX
                    self.tx += 1
                elif p[2] == 7:      # EVENT_CHANNEL_CLOSED
                    self.closed.set()

    def _send(self, mid, payload):
        while not self.resp.empty():
            self.resp.get_nowait()
        self.dev.write(am.EP_OUT, am.frame(mid, bytes(payload)))
        t_end = time.monotonic() + 1.5
        while time.monotonic() < t_end:
            try:
                m, rc = self.resp.get(timeout=0.3)
            except queue.Empty:
                continue
            if m == mid:
                if rc != 0:
                    raise RuntimeError(f"master B: 0x{mid:02X} refused {rc}")
                return
        raise RuntimeError(f"master B: 0x{mid:02X} not answered")

    def open(self, period, freq):
        self._send(am.ASSIGN, [0, 0x10, 0])
        self._send(am.CHANNEL_ID, [0, self.num & 0xFF, self.num >> 8, 0x74, 5])
        self._send(am.PERIOD, [0, period & 0xFF, period >> 8])
        self._send(am.RADIO_FREQ, [0, freq])
        time.sleep(random.uniform(0.0, 0.2))      # random phase
        self._send(am.OPEN, [0])
        self.dev.write(am.EP_OUT, am.frame(am.BROADCAST,
                                           bytes([0, 0x10, 0, 0, 6, 255, 255, 255, 255])))

    def close(self):
        self.closed.clear()
        self._send(am.CLOSE, [0])
        self.closed.wait(2.0)
        self._send(am.UNASSIGN, [0])

    def take(self, reset=False):
        with self.lock:
            out = (len(self.ctrs), self.frames, self.tx)
            if reset:
                self.ctrs, self.frames, self.tx = set(), 0, 0
        return out


def dump(sh):
    txt = sh.cmd("act dump", wait=4.0, until="DUMP END")
    out = []
    for line in txt.splitlines():
        if line.startswith("D "):
            out += [int(x) for x in line[2:].split(",") if x.strip().isdigit()]
    return out


def segment(a, comp, rem, lev_b, mb, name, rnd, cur):
    pa, pb, fb = ARMS[name]
    if cur.get("a") != pa:
        for s in (comp, rem):
            s.cmd(f"act period {pa}", wait=3.0, until="reopen rc")
        cur["a"] = pa
    if cur.get("b") != (pb, fb):
        lev_b.cmd(f"act period {pb}", wait=2.0, until="reopen rc")
        lev_b.cmd(f"act freq {fb}", wait=2.0)
        cur["b"] = (pb, fb)
    mb.open(pb, fb)
    time.sleep(0.5)
    comp.cmd("act status reset", wait=0.4)
    rem.cmd("act status reset", wait=0.4)
    lev_b.cmd("act status reset", wait=0.4)
    mb.take(reset=True)
    lev_b.cmd(f"act auto {a.gap[0]} {a.gap[1]}", wait=0.3)
    t0 = time.time()
    comp.cmd(f"act run {a.presses} {a.gap[0]} {a.gap[1]} 2000", wait=0.3)
    time.sleep(a.presses * sum(a.gap) / 2000.0 * 0.9)
    while True:
        st = parse_kv(comp.cmd("act stats", wait=0.5), "STATS")
        if int(st.get("ok", 0)) + int(st.get("lost", 0)) >= a.presses:
            break
        if time.time() - t0 > a.presses * 2.5 + 20:
            break
        time.sleep(0.5)
    secs = time.time() - t0
    lev_b.cmd("act auto 0", wait=0.3)
    time.sleep(2.0)
    b_cmds, b_frames, b_tx = mb.take()
    rec = {
        "arm": name, "round": rnd, "time": time.strftime("%Y-%m-%dT%H:%M:%S"),
        "seconds": round(secs, 1), "stats": st, "samples_us": dump(comp),
        "lever_a": parse_kv(rem.cmd("act status", wait=0.6), "STATUS"),
        "pwr_a": parse_kv(comp.cmd("act status", wait=0.6), "PWR"),
        "lever_b": parse_kv(lev_b.cmd("act status", wait=0.6), "STATUS"),
        "stats_b": parse_kv(lev_b.cmd("act stats", wait=0.6), "STATS"),
        "samples_b_us": dump(lev_b),
        "master_b": {"commands": b_cmds, "frames": b_frames, "tx": b_tx},
    }
    mb.close()
    with open(os.path.join(a.out, "segments.jsonl"), "a") as f:
        f.write(json.dumps(rec) + "\n")
    print(f"{rnd:3d} {name:10s} ok={st.get('ok')} lost={st.get('lost')} dup={st.get('dup')} "
          f"p50={st.get('p50')} p95={st.get('p95')} max={st.get('max')} | B "
          f"{rec['stats_b'].get('ok')}/{rec['lever_b'].get('presses')} "
          f"p95={rec['stats_b'].get('p95')} max={rec['stats_b'].get('max')} "
          f"frames={b_frames} tx={b_tx}", flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--comp", default="COM14")
    ap.add_argument("--remote", default="COM12")
    ap.add_argument("--lever-b", default="COM11")
    ap.add_argument("--master-b", default="COM3")
    ap.add_argument("--baud", type=int, default=57600)
    ap.add_argument("--dev-b", type=int, default=30003)
    ap.add_argument("--rounds", type=int, default=30)
    ap.add_argument("--presses", type=int, default=60)
    ap.add_argument("--gap", type=int, nargs=2, default=[150, 450])
    ap.add_argument("--arms", default=",".join(ARMS))
    ap.add_argument("--seed", type=int)
    a = ap.parse_args()
    random.seed(a.seed)
    os.makedirs(a.out, exist_ok=True)
    comp, rem, lev_b = Shell(a.comp), Shell(a.remote), Shell(a.lever_b)
    for s, cmds in ((comp, ["act stop", "act fwd drop", "act fwd off", "act r1 off", "act bsb off", "act master on",
                            "act standby 0", "act shift 0 60", "act freq 57", "act link ri"]),
                    (rem, ["act r1 off", "act drop 0", "act freq 57", "act link ri"]),
                    (lev_b, ["act auto 0", f"act devnum {a.dev_b}", "act link ri"])):
        for c in cmds:
            print("  ", " / ".join(s.cmd(c, wait=1.0).strip().splitlines()[1:2]), flush=True)
    mb = MasterB(a.master_b, a.baud, a.dev_b)
    cur = {}
    for rnd in range(a.rounds):
        order = a.arms.split(",")
        random.shuffle(order)
        for name in order:
            segment(a, comp, rem, lev_b, mb, name, rnd, cur)
    mb.run = False
    print("ALLDONE")


if __name__ == "__main__":
    main()
