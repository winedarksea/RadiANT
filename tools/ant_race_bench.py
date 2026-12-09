#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""On-air race bench for device provenance (milestone 1 phase C, bench
items 2, 4b and 7).

    # a short race against apps/trainer (0x0B serving), recorded for item 7
    python tools/ant_race_bench.py --serial 006 --chan 0x0B:4244:5 \\
        --gun 150 --race 540 --out run1.json --record run1.txt \\
        --shell COM3

    # the same race fed back offline (item 7): unaltered, then through
    # tools/ant_provenance_mitm.py --inflate 10
    python tools/ant_race_bench.py --replay run1.txt --out replay.json
    python tools/ant_provenance_mitm.py --inflate 10 < run1.txt > inf.txt
    python tools/ant_race_bench.py --replay inf.txt --times run1.txt.json \\
        --out replay_inf.json

Runs the reference relay (tools/ant_race_relay.py, UsbLink on a real ANT
stick), the reference scorer and the reference race server IN ONE PROCESS
with no TCP between them, against a provisioned device on the air: probe,
certificate fetch, a session opened in the pen at the policy's default T
(16 s), checkpoints, the gun, the race, the finish (a signed close at the
line) and the release; then the receipt.

Trust is DEMO mode with the published demo batch
(tools/ant_provenance_fixtures.py); the device certificate comes from
`tools/ant_provenance_provision.py issue`. The bench devices sign every
statement negative (a simulated source, vouch bit 0), so the server runs
with accept-negative (`RacePolicy.accept_standing_vouch`). The expected
ineligibility reasons are therefore the demo chain and the negative /
simulated labels only; anything else is a finding.

RECORD AND REPLAY. `--record FILE` writes every ANT serial message the
relay's stick exchanged after setup in the format
tools/ant_provenance_mitm.py reads ("d <hex>" from the stick, "h <hex>" to
it), and FILE.json beside it: the loop's tick times (server microseconds),
which tick processed each line, link-layer timeouts, the harness's actions
(hello, gun, finish, feed end) and the run's seed and token. The server's
randomness is a seeded generator, so `--replay FILE` rebuilds the same
server and feeds it the recorded stick messages at their recorded ticks:
the server makes the same requests, the recorded device answers still fit
them, and the receipt is a pure function of what was fed. A MITM-filtered
recording keeps one line per line (inflation never drops one), so it is
replayed against the ORIGINAL sidecar (`--times`). Run with
PYTHONHASHSEED=0 on both sides.

Driving the device's shell (`--shell COMn`) is optional: it sets the
simulated rider's power to a step profile so the energy is not constant.
"""

from __future__ import annotations

import argparse
import collections
import json
import math
import os
import queue
import random
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_fixtures as fx  # noqa: E402
import ant_provenance_trust as trust  # noqa: E402
import ant_race_relay as relay  # noqa: E402
import ant_race_scorer as scorer  # noqa: E402
import ant_race_server as srv  # noqa: E402
import ant_wire as wire  # noqa: E402

US = srv.US
EID = "race-bench"
BASE_US = 10 ** 9
TRUST_NOW = 1_796_000_000
FEED = "scorer"
RELAY_CONN = "relay"
SCORER_CONN = "relay-legacy"
TICK_S = 0.02
INF = float("inf")


# ── Links ─────────────────────────────────────────────────────────────────


class Recorder:
    """The mitm-format lines plus the sidecar."""

    def __init__(self):
        self.lines = []            # "d <hex>" / "h <hex>"
        self.line_tick = []
        self.ticks = []            # server us of each tick
        self.timeouts = []         # [tick, ANT channel number]
        self.actions = []          # [tick, name, arg]

    @property
    def tick(self) -> int:
        return len(self.ticks) - 1

    def d(self, msg_id: int, body: bytes) -> None:
        self.lines.append("d " + wire.frame(msg_id, bytes(body)).hex())
        self.line_tick.append(self.tick)

    def h(self, frame: bytes) -> None:
        self.lines.append("h " + bytes(frame).hex())
        self.line_tick.append(self.tick)

    def save(self, path: str, meta: dict) -> None:
        with open(path, "w", encoding="ascii", newline="\n") as f:
            for ln in self.lines:
                f.write(ln + "\n")
        with open(path + ".json", "w", encoding="utf-8") as f:
            json.dump({"meta": meta, "ticks": self.ticks,
                       "line_tick": self.line_tick,
                       "timeouts": self.timeouts,
                       "actions": self.actions}, f)


class _RecQueue(queue.Queue):
    """The UsbLink queue, logging each stick message as the loop takes it."""

    def __init__(self, rec: Recorder):
        super().__init__()
        self.rec = rec

    def get(self, block=True, timeout=None):
        item = super().get(block, timeout)
        if item[0] is not None:
            self.rec.d(item[0], item[1])
        return item


class RecLink(relay.UsbLink):
    """UsbLink with every message recorded. The terminal timeout is
    checked here (not inside UsbLink.pump) so that it can be recorded."""

    def __init__(self, specs, rec: Recorder, **kw):
        super().__init__(specs, **kw)
        self.rec = rec
        self.deadline = {}

    def start_recording(self) -> None:
        self.q = _RecQueue(self.rec)

    def _write(self, num: int) -> None:
        tr = self.inflight[num]
        frame = wire.frame(wire.MESG_ACKNOWLEDGED_DATA_ID, bytes([num]) + tr[0])
        super()._write(num)
        self.rec.h(frame)
        self.deadline[num] = tr[3]
        tr[3] = INF

    def pump(self, timeout: float) -> None:
        super().pump(timeout)
        now = time.monotonic()
        for num, tr in list(self.inflight.items()):
            if now > self.deadline.get(num, INF):
                self.rec.timeouts.append([self.rec.tick, num])
                self.deadline.pop(num, None)
                self._finish(num, relay.FAILED)


class ReplayLink(relay.UsbLink):
    """The relay's link fed from a recording: UsbLink's own message
    handling (pump) with no device behind it."""

    def __init__(self, specs):
        relay.Link.__init__(self)
        self.specs = {s.ch: s for s in specs}
        self.by_channel = {s.channel: s.ch for s in specs}
        self.q = queue.Queue()
        self.queues = collections.defaultdict(collections.deque)
        self.inflight = {}
        self.writes = []

    def _write(self, num: int) -> None:
        tr = self.inflight[num]
        self.writes.append(wire.frame(wire.MESG_ACKNOWLEDGED_DATA_ID,
                                      bytes([num]) + tr[0]))
        tr[2] += 1
        tr[3] = INF

    def feed(self, msg: bytes) -> None:
        un = wire.unframe(msg)
        if un is None:
            raise ValueError("a recorded line is not an ANT message: %s"
                             % msg.hex())
        self.q.put((un[0], bytes(un[1])))

    def timeout(self, num: int) -> None:
        self._finish(num, relay.FAILED)

    def close(self) -> None:
        pass


# ── The rider's power (shell) ─────────────────────────────────────────────


class Shell:
    """The device shell on its VCOM: `rider power=W`."""

    def __init__(self, port: str):
        import serial
        self.s = serial.Serial(port, 115200, timeout=0)
        self.s.dtr = True
        self.log = []

    def power(self, w: int) -> None:
        self.s.write(b"rider power=%d\r\n" % w)

    def drain(self) -> None:
        data = self.s.read(4096)
        if data:
            self.log.append(data.decode("ascii", "replace"))

    def close(self) -> None:
        self.drain()
        self.s.close()


def power_profile(t_rel_gun: float) -> int:
    """Pen 180 W; race: 60 s blocks 230/300 W, a 20 s 550 W effort at
    minute 4."""
    if t_rel_gun < 0:
        return 180
    if 240 <= t_rel_gun < 260:
        return 550
    return 230 if int(t_rel_gun // 60) % 2 == 0 else 300


# ── The bench ─────────────────────────────────────────────────────────────


class Bench:
    """Relay + scorer + server, ticked by the caller. `link` is a RecLink
    (live) or a ReplayLink."""

    def __init__(self, spec, link, token: bytes, seed: int, gun_s: float,
                 finish_s: float, equipment_class: int, threshold_s=None):
        self.spec = spec
        self.link = link
        self.token = token
        self.now = BASE_US
        ctx = trust.TrustContext(trust.MODE_DEMO, now=TRUST_NOW,
                                 extra_batches=(fx.Fixtures().demo_batch,))
        self.policy = srv.RacePolicy(accept_standing_vouch=True)
        if threshold_s is not None:
            self.policy = srv.replace(self.policy,
                                      eligibility_threshold_s=threshold_s)
        self.race = srv.RaceConfig(
            "race-bench", scheduled_gun_us=BASE_US + int(gun_s * US),
            expected_finish_us={EID: BASE_US + int(finish_s * US)})
        self.entrant = srv.EntrantConfig(EID, token, spec.channel,
                                         srv.FeedInput(FEED))
        self.to_relay = collections.deque()
        self.to_server = collections.deque()
        self.to_scorer = collections.deque()
        self.server = srv.RaceServer(
            self.race, [self.entrant], trust_ctx=ctx, policy=self.policy,
            emit=lambda _c, line: self.to_relay.append(line),
            rng=random.Random(seed))
        ch = spec.channel
        cfg = scorer.ScorerConfig.for_source(
            scorer.Channel(ch.dev, ch.type, ch.tt), equipment_class, EID,
            self.server.issued(),
            accumulated_horizon_ms=self.policy.accumulated_horizon_ms)
        self.scorer = scorer.Scorer(
            cfg, lambda rec: self.server.handle_feed_line(
                FEED, json.dumps(rec), self.now),
            clock=lambda: self.now // 1000)
        self.relay = relay.Relay(token, link, self.to_server.append,
                                 self.to_scorer.append,
                                 clock=lambda: self.now // 1000)
        self.pages = []            # (t_s, ch type, page 0) heard by the relay
        inner = link.on_broadcast

        def watch(chan, page):
            self.pages.append((round((self.now - BASE_US) / US, 3),
                               chan.type, page[0]))
            inner(chan, page)

        link.on_broadcast = watch

    # one tick: the stick's messages (already pumped into the link), then
    # the records they made, the timers, and the server's sends
    def deliver(self) -> None:
        while self.to_server:
            self.server.handle_line(RELAY_CONN, self.to_server.popleft(),
                                    self.now)
        while self.to_scorer:
            self.scorer.handle_line(self.to_scorer.popleft(),
                                    now=self.now // 1000, conn=SCORER_CONN)
        self.scorer.advance(self.now // 1000)

    def poll(self) -> None:
        self.server.poll(self.now)
        while self.to_relay:
            self.relay.handle_server_line(self.to_relay.popleft())

    def action(self, name: str) -> None:
        if name == "hello":
            self.relay.hello_server()
            self.relay.hello_scorer()
        elif name == "gun":
            self.server.gun(self.now)
        elif name == "finish":
            self.scorer.finish_line(self.now // 1000)
            self.server.finish(EID, self.now, self.now)
        elif name == "feed_end":
            self.scorer.finish(self.now // 1000)
            self.server.close_feed(FEED)
        else:
            raise ValueError(name)

    def released(self) -> bool:
        st = self.server.entrants[EID]
        return bool(st.sessions) and all(
            r.release_sent_at is not None or r.ended is not None
            for r in st.sessions)


def summarise(bench: Bench, rc: dict, rc60: dict) -> dict:
    st = bench.server.entrants[EID]
    windows = collections.Counter(w["verdict"] for w in rc["windows"])
    t0 = BASE_US

    def rel(t):
        return None if t is None else round((t - t0) / US, 3)

    sessions = []
    for r in st.sessions:
        vs = r.vs
        sessions.append({
            "index": r.index, "verdict": vs.verdict(), "state": vs.state,
            "opened_at_s": rel(r.opened_at), "ready_at_s": rel(r.ready_at),
            "close_verified_at_s": rel(r.close_verified_at),
            "release_sent_at_s": rel(r.release_sent_at),
            "ended": r.ended, "checkpoints": len(vs.checkpoints),
            "f_used": vs.f_used, "r_used": vs.budget.used,
            "closure": "closed" if vs.close is not None else "none"})
    notes = [[rel(a), w, str(d)[:160]] for a, w, d in st.notes]
    cert_at = next((n[0] for n in notes if "cert" in n[1].lower()), None)
    return {
        "eligible_300": rc["eligibility"]["eligible"],
        "eligibility_300": rc["eligibility"],
        "eligible_60": rc60["eligibility"]["eligible"],
        "eligibility_60": rc60["eligibility"],
        "spv": rc["origin"]["scored_power_verified"],
        "not_spv": rc["origin"]["not_scored_power_verified"],
        "windows": dict(windows),
        "intervals": len(rc["intervals"]),
        "intervals_verified": sum(1 for x in rc["intervals"]
                                  if str(x.get("verdict", "")).startswith(
                                      "verified")),
        "interval_verdicts": dict(collections.Counter(
            str(x.get("verdict")) for x in rc["intervals"])),
        "failed_macs": sum(s["f_used"] for s in sessions),
        "sessions": sessions,
        "counts": rc["counts"],
        "feed_counts": rc["feed_counts"],
        "coverage": rc["coverage"],
        "finish": rc["finish"],
        "ready": rc["ready"],
        "notes": notes,
        "cert_note_at_s": cert_at,
    }


def page_rates(pages, transfer_spans) -> dict:
    """Pages heard by the relay: per second overall, by page, and inside
    the transfer spans (0xF6 frames flowing)."""
    if not pages:
        return {}
    t_end = pages[-1][0]
    by = collections.Counter(p[2] for p in pages)
    inside = [p for p in pages
              if any(a <= p[0] <= b for a, b in transfer_spans)]
    span_s = sum(b - a for a, b in transfer_spans)
    return {"seconds": t_end, "pages": len(pages),
            "per_s": round(len(pages) / t_end, 3) if t_end else None,
            "by_page": {"0x%02X" % k: v for k, v in sorted(by.items())},
            "transfer_spans_s": [[a, b] for a, b in transfer_spans],
            "in_transfer": {"seconds": round(span_s, 3),
                            "by_page": {"0x%02X" % k: v for k, v in sorted(
                                collections.Counter(
                                    p[2] for p in inside).items())}}}


def transfer_spans(pages, gap_s=3.0):
    """Runs of 0xF6 frames (gaps under gap_s merged)."""
    spans = []
    for t, _ty, p0 in pages:
        if p0 != pv.PAGE_TRANSFER:
            continue
        if spans and t - spans[-1][1] <= gap_s:
            spans[-1][1] = t
        else:
            spans.append([t, t])
    return spans


def receipts(bench: Bench) -> tuple:
    rc = bench.server.receipt(EID, bench.now)
    p300 = bench.server.p
    bench.server.p = srv.replace(p300, eligibility_threshold_s=60)
    try:
        # A what-if under another threshold, judged directly: the served
        # receipt latches once final (R157) and would repeat `rc`.
        rc60 = srv._Judge(bench.server, bench.server.entrants[EID],
                          bench.now).receipt()
    finally:
        bench.server.p = p300
    return rc, rc60


def finish_report(bench: Bench, args, extra: dict) -> dict:
    rc, rc60 = receipts(bench)
    summ = summarise(bench, rc, rc60)
    spans = transfer_spans(bench.pages)
    result = {"summary": summ, "page_rates": page_rates(bench.pages, spans),
              "relay_stats": vars(bench.relay.stats),
              "scorer_stats": bench.scorer.stats, **extra,
              "receipt": rc}
    text = json.dumps(result, indent=2, sort_keys=True, default=str)
    if args.out:
        with open(args.out, "w", encoding="utf-8") as f:
            f.write(text + "\n")
    s = summ
    print("\n== receipt summary ==")
    print("sessions:", json.dumps(s["sessions"], default=str))
    print("eligible @300 s:", s["eligible_300"], "| chain",
          s["eligibility_300"]["chain"], "| settings",
          s["eligibility_300"]["settings"], "| energy",
          s["eligibility_300"]["energy"], "| unscored",
          s["eligibility_300"]["unscored"])
    print("eligible @60 s:", s["eligible_60"], "| energy",
          s["eligibility_60"]["energy"], "| settings",
          s["eligibility_60"]["settings"])
    print("SPV:", s["spv"], s["not_spv"])
    print("windows:", s["windows"])
    print("intervals:", s["intervals"], s["interval_verdicts"])
    print("failed MACs:", s["failed_macs"])
    print("counts:", json.dumps(s["counts"], sort_keys=True))
    print("page rates:", json.dumps(result["page_rates"].get("by_page")),
          "transfer spans:", spans)
    return result


def run_live(args) -> int:
    spec = relay.parse_chan(args.chan, 0)
    rec = Recorder()
    seed = args.seed if args.seed is not None else random.randrange(1 << 30)
    token = os.urandom(16)
    link = RecLink([spec], rec, serial=args.serial, port=args.port,
                   baud=args.baud)
    finish_s = args.gun + args.race
    bench = Bench(spec, link, token, seed, args.gun, finish_s,
                  args.equipment)
    shell = Shell(args.shell) if args.shell else None
    link.setup()
    link.start_recording()
    t0 = time.monotonic()
    done_at = None
    last_power = None
    plan = [(0.0, "hello"), (args.gun, "gun"), (finish_s, "finish")]
    feed_ended = False
    try:
        while True:
            el = time.monotonic() - t0
            bench.now = max(bench.now, BASE_US + int(el * US))
            rec.ticks.append(bench.now)
            link.pump(TICK_S)
            bench.deliver()
            while plan and plan[0][0] <= el:
                name = plan.pop(0)[1]
                rec.actions.append([rec.tick, name, None])
                bench.action(name)
                print("%8.1f s  %s" % (el, name), flush=True)
            bench.poll()
            if shell is not None:
                w = power_profile(el - args.gun)
                if w != last_power:
                    shell.power(w)
                    last_power = w
                shell.drain()
            if not plan and not feed_ended and (
                    bench.released() or el > finish_s + args.tail):
                if done_at is None:
                    done_at = el
                if el >= done_at + 3.0:
                    rec.actions.append([rec.tick, "feed_end", None])
                    bench.action("feed_end")
                    feed_ended = True
                    print("%8.1f s  feed end" % el, flush=True)
                    break
            if int(el) % 30 == 0 and int(el) != getattr(bench, "_said", -1):
                bench._said = int(el)
                st = bench.server.entrants[EID]
                print("%8.1f s  sessions=%s cps=%s rx=%d pages=%d" % (
                    el, [r.vs.state for r in st.sessions],
                    [len(r.vs.checkpoints) for r in st.sessions],
                    bench.relay.stats.rx, bench.relay.stats.pages),
                    flush=True)
    finally:
        link.close()
        if shell is not None:
            shell.close()
    meta = {"chan": args.chan, "seed": seed, "token": token.hex(),
            "gun_s": args.gun, "finish_s": finish_s,
            "equipment": args.equipment}
    if args.record:
        rec.save(args.record, meta)
    extra = {"meta": meta, "mode": "live",
             "shell_log_tail": "".join(shell.log)[-4000:] if shell else None}
    finish_report(bench, args, extra)
    return 0


def run_replay(args) -> int:
    times = args.times or (args.replay + ".json")
    with open(times, encoding="utf-8") as f:
        side = json.load(f)
    meta = side["meta"]
    with open(args.replay, encoding="ascii") as f:
        lines = [ln.strip() for ln in f
                 if ln.strip() and not ln.startswith("#")]
    if len(lines) != len(side["line_tick"]):
        raise SystemExit("the recording has %d lines and the sidecar %d: "
                         "a filter that drops lines cannot be replayed "
                         "against this sidecar" % (len(lines),
                                                   len(side["line_tick"])))
    spec = relay.parse_chan(meta["chan"], 0)
    link = ReplayLink([spec])
    bench = Bench(spec, link, bytes.fromhex(meta["token"]), meta["seed"],
                  meta["gun_s"], meta["finish_s"], meta["equipment"])
    by_tick = collections.defaultdict(list)
    for ln, tk in zip(lines, side["line_tick"]):
        by_tick[tk].append(ln)
    timeouts = collections.defaultdict(list)
    for tk, num in side["timeouts"]:
        timeouts[tk].append(num)
    actions = collections.defaultdict(list)
    for tk, name, _arg in side["actions"]:
        actions[tk].append(name)
    host_rec = [ln[2:] for ln in lines if ln.startswith("h ")]
    for tk, now in enumerate(side["ticks"]):
        bench.now = now
        for ln in by_tick.get(tk, ()):
            if ln.startswith("d "):
                link.feed(bytes.fromhex(ln[2:]))
        link.pump(0)
        for num in timeouts.get(tk, ()):
            link.timeout(num)
        bench.deliver()
        for name in actions.get(tk, ()):
            if name != "feed_end":
                bench.action(name)
        bench.poll()
        for name in actions.get(tk, ()):
            if name == "feed_end":
                bench.action(name)
    writes = [w.hex() for w in link.writes]
    same = writes == host_rec
    print("replay: %d ticks, %d stick lines, server writes %d vs recorded "
          "%d (%s)" % (len(side["ticks"]), len(lines), len(writes),
                       len(host_rec), "identical" if same else "DIFFER"))
    extra = {"meta": meta, "mode": "replay", "replayed": args.replay,
             "writes_identical": same}
    finish_report(bench, args, extra)
    return 0


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--serial", help="USB ANT stick serial (the relay)")
    ap.add_argument("--port", help="UART ANT stick port")
    ap.add_argument("--baud", type=int, default=57600)
    ap.add_argument("--chan", default="0x0B:4244:5",
                    help="serving channel TYPE:DEVNUM[:TT[:PERIOD]] "
                    "(default 0x0B:4244:5, apps/trainer)")
    ap.add_argument("--equipment", type=int, default=pv.CLASS_TRAINER,
                    help="certificate equipment class (scoring method)")
    ap.add_argument("--gun", type=float, default=150.0,
                    help="gun this many seconds after start (default 150)")
    ap.add_argument("--race", type=float, default=540.0,
                    help="race length in seconds (default 540)")
    ap.add_argument("--tail", type=float, default=120.0,
                    help="most seconds after the finish to wait for the "
                    "release (default 120)")
    ap.add_argument("--seed", type=int, help="server rng seed")
    ap.add_argument("--shell", help="device shell port: drive rider power")
    ap.add_argument("--record", help="write the stick stream here "
                    "(mitm format) and FILE.json beside it")
    ap.add_argument("--replay", help="feed a recording back offline")
    ap.add_argument("--times", help="the sidecar for --replay "
                    "(default REPLAY.json)")
    ap.add_argument("--out", help="write the result JSON here")
    args = ap.parse_args(argv)
    if os.environ.get("PYTHONHASHSEED") != "0":
        print("note: PYTHONHASHSEED is not 0; record and replay should "
              "both run with it", file=sys.stderr)
    if args.replay:
        return run_replay(args)
    if not (args.serial or args.port):
        ap.error("--serial or --port (or --replay)")
    return run_live(args)


if __name__ == "__main__":
    sys.exit(main())
