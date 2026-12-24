#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The PB-03F's receive settings A/B, on a real strap, beside a Garmin stick.

  strap_ab.py record OUT.json --pb COM18 --stick 006 --dev 8265 --seconds 600
      [--settings 6,7,9] [--weight 3] [--seed 1] [--type 0x78] [--tt 0] [--period 8070]
  strap_ab.py analyse OUT.json [MORE.json ...]

rx_bench must already be loaded (README.md). One recording has the baseline
(clean frames), CRC repair (clean and repaired) and every setting: they are
dealt window by window in shuffled blocks, so they share the minute, the body
and the lock. The stick logs the same strap as the reference for wrong values.

analyse exits 0 only if no wrong heart rate was accepted: 1 for a wrong one,
2 if a value could not be checked against anything.
"""
from __future__ import annotations

import argparse
import bisect
import json
import random
import sys
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parents[3] / "tools"))

from pb_console import Console, Unwrap, fields, parse_window  # noqa: E402
from rx_settings import BY_N, SETTINGS  # noqa: E402

GOAL = 95.0            # % usable: reported, not a limit
ALPHA = 0.05           # shared between the settings tested
PERMS = 4000
NEAR_S = 0.06          # a stick frame this close is the same slot
AROUND_S = 2.5         # how far the values either side may be, to vouch
HR_TYPE = 0x78


def deal(entries: list[int], seed: int, n: int) -> list[int]:
    """The setting of each window, as the firmware deals them (rxb_core.h)."""
    e, rng, out = list(entries), seed, []
    while len(out) < n:
        for i in range(len(e) - 1, 0, -1):
            rng ^= (rng << 13) & 0xFFFFFFFF
            rng ^= rng >> 17
            rng ^= (rng << 5) & 0xFFFFFFFF
            j = rng % (i + 1)
            e[i], e[j] = e[j], e[i]
        out += e
    return out[:n]


# ---- recording ----

class Stick(threading.Thread):
    """A stock ANT stick as a slave on the same strap: [[t, payload hex]]."""

    def __init__(self, a, stop):
        super().__init__(daemon=True)
        self.a, self.stop, self.frames, self.error = a, stop, [], None
        self.ready = threading.Event()

    def run(self):
        dev = None
        try:
            import ant_probe as pr
            import ant_verify as av
            import ant_wire as w
            dev = pr.open_device(False, serial=self.a.stick)
            rd = pr.FrameReader(dev)
            if not (pr.reset_stack(dev, rd) or pr.reset_stack(dev, rd)):
                raise RuntimeError("no startup message")
            key = bytes([0, 0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45])
            if not av.command(dev, rd, w.MESG_NETWORK_KEY_ID, key, "key"):
                raise RuntimeError("network key refused")
            if not av.open_slave(dev, rd, 0, self.a.type, self.a.period, self.a.dev, self.a.tt):
                raise RuntimeError("channel refused")
            self.ready.set()
            while not self.stop.is_set():
                got = rd.next_frame(time.monotonic() + 0.2)
                if got and got[0] in (w.MESG_BROADCAST_DATA_ID, w.MESG_ACKNOWLEDGED_DATA_ID) \
                        and len(got[1]) >= 9:
                    self.frames.append([round(time.time(), 4), bytes(got[1][1:9]).hex()])
        except BaseException as exc:  # noqa: BLE001 - SystemExit included
            self.error = repr(exc)
        finally:
            self.ready.set()
            if dev is not None:
                try:
                    pr.reset_stack(dev, rd)
                    pr.close_device(dev)
                except Exception as exc:  # noqa: BLE001
                    self.error = self.error or f"close: {exc!r}"


def program(pb: Console, wanted: list[int], weight: int, seed: int):
    """Give the image the settings and the block. (registers, block, dropped)"""
    pb.cmd("clear")
    pb.send("regs")
    regs, end = {}, time.monotonic() + 1.0
    while time.monotonic() < end:
        for _, line in pb.lines(0.1):
            if line.startswith("REG "):
                _, addr, value = line.split()[:3]
                regs[int(addr, 16)] = int(value, 16)
    block, dropped = [0] * weight, []
    for n in wanted:
        s = BY_N[n]
        if s.addr not in regs:
            raise RuntimeError(f"no register {s.addr:08x} in the image's `regs`")
        if regs[s.addr] & s.mask == s.value:
            dropped.append(n)      # it is what the chip holds already
            continue
        pb.cmd(f"set {n} {s.addr:#x} {s.mask:#x} {s.value:#x}")
        block.append(n)
    pb.cmd("block " + " ".join(map(str, block)))
    pb.cmd(f"seed {seed}")
    return regs, block, dropped


def record(a) -> int:
    with open(a.out, "x"):     # before ten minutes of somebody's time
        pass
    stop, why = threading.Event(), None
    lines, stat = [], []
    pb, stick = Console(a.pb), Stick(a, stop)
    t0 = time.time()
    regs, block, dropped = {}, [], []
    try:
        pb.quiet()
        regs, block, dropped = program(pb, a.settings, a.weight, a.seed)
        stick.start()
        stick.ready.wait(20)
        if stick.error or not stick.ready.is_set():
            raise RuntimeError(f"stick: {stick.error or 'not listening after 20 s'}")
        pb.cmd(f"rx {a.dev} {a.type:#x} {a.tt} {a.period} 0", "ok rx")
        t0 = note = time.time()
        while time.time() - t0 < a.seconds:
            lines += [[round(t, 4), x] for t, x in pb.lines(0.2)]
            if not stick.is_alive():
                raise RuntimeError(f"stick: {stick.error or 'stopped'}")
            if time.time() - note > 60:
                note = time.time()
                print(f"{note - t0:.0f} s: PB-03F "
                      f"{sum(x.startswith('W ') for _, x in lines)} windows, "
                      f"stick {len(stick.frames)} frames", flush=True)
    except KeyboardInterrupt:
        why = "stopped by hand"
    except Exception as exc:  # noqa: BLE001 - give both devices back first
        why = str(exc) or repr(exc)
    finally:
        stop.set()
        if stick.ident is not None:
            stick.join(15)
        try:
            # Windows printed while it closes, then RXSTATUS and the counts.
            stat = pb.cmd("rx stop", "RXSTATUS", 5.0)
            lines += [[round(time.time(), 4), x] for x in stat if x.startswith("W ")]
            stat = stat[-1:]
        except Exception as exc:  # noqa: BLE001
            why = why or f"PB-03F: {exc}"
        pb.close()
    if not lines:
        print(f"not recorded: {why or 'the PB-03F printed nothing'}")
        return 1
    Path(a.out).write_text(json.dumps({
        "args": {k: v for k, v in vars(a).items() if k != "fn"}, "started": t0,
        "seconds": round(time.time() - t0, 1), "cut_short": why, "block": block,
        "dropped": dropped, "regs": {f"{k:08x}": v for k, v in regs.items()},
        "rxstatus": stat, "lines": lines, "stick": stick.frames}))
    if why:
        print(f"CUT SHORT: {why}")
    return max(analyse([a.out]), int(why is not None))


# ---- analysis ----

def windows(d) -> tuple[list, dict]:
    """([(chip seconds, Window)], notes). Leaves out windows that were cut
    short, and the misses that ended in a lost channel: no strap, no test."""
    clock, out, run = Unwrap(), [], []
    notes = {"cut lines": 0, "aborted": 0, "before a lost lock": 0, "locks lost": 0}
    for _, line in d["lines"]:
        if line.startswith("LOST"):
            notes["locks lost"] += 1
            notes["before a lost lock"] += len(run)
            run = []
            continue
        w = parse_window(line)
        if w is None:
            notes["cut lines"] += line.startswith("W ")
            continue
        t = clock(w.t_us) / 1e6
        if w.outcome == "N":
            notes["aborted"] += 1
        elif w.outcome in "CR":
            out += run + [(t, w)]
            run = []
        else:
            run.append((t, w))
    return out + run, notes


def check_deal(d, ws):
    """Every window's setting is the one the seed deals."""
    if not ws:
        return
    want = deal(d["block"], int(d["args"]["seed"]), max(w.n for _, w in ws) + 1)
    bad = sum(want[w.n] != w.setting for _, w in ws)
    if bad:
        raise ValueError(f"{bad} windows ran under a setting the seed does not deal")


def compare_settings(blocks: list[list[tuple[int, int]]], perms=None, seed=1) -> dict:
    """{setting: (windows, rate, gain, se, p)} against setting 0, in points.

    blocks: per dealt block its (setting, usable) pairs. p is one-sided, by
    dealing the settings again within each block, which is how they were
    dealt: exact whatever the strap did from one block to the next."""
    perms = perms or PERMS
    names = sorted({s for b in blocks for s, _ in b})
    n = {s: sum(x == s for b in blocks for x, _ in b) for s in names}

    def gains(k):
        base = k.get(0, 0) / max(n.get(0, 0), 1)
        return {s: k[s] / n[s] - base for s in names}

    k = dict.fromkeys(names, 0)
    for b in blocks:
        for s, u in b:
            k[s] += u
    seen = gains(k)
    rng = random.Random(seed)
    atleast, sq = dict.fromkeys(names, 0), dict.fromkeys(names, 0.0)
    # A block where all or none were usable is the same however it is dealt.
    fixed, mixed = dict.fromkeys(names, 0), []
    for b in blocks:
        us = [u for _, u in b]
        if 0 < sum(us) < len(us):
            mixed.append(([s for s, _ in b], sum(us)))
        else:
            for s, u in b:
                fixed[s] += u
    for _ in range(perms):
        k = dict(fixed)
        for ss, hits in mixed:
            for s in rng.sample(ss, hits):
                k[s] += 1
        for s, g in gains(k).items():
            atleast[s] += g >= seen[s] - 1e-12
            sq[s] += g * g
    return {s: (n[s], 100 * (seen[s] + (sum(u for b in blocks for x, u in b if x == 0)
                                        / max(n.get(0, 0), 1))),
                100 * seen[s], 100 * (sq[s] / perms) ** 0.5, (atleast[s] + 1) / (perms + 1))
            for s in names}


def by_block(runs, usable) -> list:
    out = {}
    for r, (d, ws) in enumerate(runs):
        for _, w in ws:
            out.setdefault((r, w.n // len(d["block"])), []).append(
                (w.setting, int(w.outcome in usable)))
    return list(out.values())


def clock_offset(ws, stick) -> float | None:
    """Stick time less chip time: the one under which most clean frames have
    the same payload as the stick's frame of that moment."""
    clean = [(t, w.payload.hex()) for t, w in ws if w.outcome == "C"]
    if not clean or not stick:
        return None
    at = {}
    for t, p in stick:
        at.setdefault(p, []).append(t)
    # A payload both heard votes for its own time difference. The right one
    # is common to all; repeated payloads spread their other votes.
    votes = {}
    for t, p in clean:
        for s in at.get(p, []):
            votes.setdefault(round((s - t) / 0.02), []).append(s - t)
    if not votes:
        return None
    top = max(votes, key=lambda b: sum(len(votes.get(b + i, [])) for i in (-1, 0, 1)))
    near = sorted(x for i in (-1, 0, 1) for x in votes.get(top + i, []))
    return near[len(near) // 2] if len(near) >= 5 else None


def against_stick(ws, stick, hr: bool) -> dict:
    """Every accepted frame against the stick's: {outcome letter: counts} and
    the frames to look at."""
    out = {o: {"accepted": 0, "same": 0, "wrong payload": 0, "wrong HR": 0,
               "vouched": 0, "unchecked": 0} for o in "CR"}
    look = []
    # Five minutes at a time, so that the two clocks' drift stays small.
    parts = {}
    for t, w in ws:
        parts.setdefault(int((t - ws[0][0]) // 300), []).append((t, w))
    offs = {i: clock_offset(p, stick) for i, p in parts.items()}
    known = [i for i in offs if offs[i] is not None]
    times = [t for t, _ in stick]
    for i, part in parts.items():
        off = offs[min(known, key=lambda j: abs(j - i))] if known else None
        for t, w in part:
            if w.outcome not in "CR":
                continue
            c = out[w.outcome]
            c["accepted"] += 1
            if off is None:
                c["unchecked"] += 1
                continue
            at = t + off
            j = bisect.bisect_left(times, at)
            near = min((x for x in (j - 1, j) if 0 <= x < len(times)),
                       key=lambda x: abs(times[x] - at))
            if abs(times[near] - at) <= NEAR_S:
                ref = bytes.fromhex(stick[near][1])
                if ref == w.payload:
                    c["same"] += 1
                elif hr and ref[7] != w.payload[7]:
                    c["wrong HR"] += 1
                    look.append((w, "WRONG HR, the stick heard " + ref.hex()))
                else:
                    c["wrong payload"] += 1
                    look.append((w, "wrong payload, the stick heard " + ref.hex()))
                continue
            # The stick missed this slot: its values either side vouch.
            a, b = (j - 1 if j > 0 else None), (j if j < len(times) else None)
            if hr and a is not None and b is not None and at - times[a] <= AROUND_S \
                    and times[b] - at <= AROUND_S:
                lo, hi = sorted((bytes.fromhex(stick[a][1])[7], bytes.fromhex(stick[b][1])[7]))
                if lo <= w.payload[7] <= hi:
                    c["vouched"] += 1
                    continue
                look.append((w, f"unchecked: the stick missed it, HR {lo}-{hi} either side"))
            c["unchecked"] += 1
    return {"by": out, "look": look}


def analyse(paths) -> int:
    runs, result = [], 0
    totals = {o: {} for o in "CR"}
    for p in paths:
        d = json.loads(Path(p).read_text())
        ws, notes = windows(d)
        check_deal(d, ws)
        runs.append((d, ws))
        print(f"{Path(p).name}: dev {d['args']['dev']}, {d['seconds']:.0f} s, {len(ws)} windows; "
              + ", ".join(f"{v} {k}" for k, v in notes.items() if v))
        if d.get("cut_short"):
            print(f"  ! cut short: {d['cut_short']}")
        if d["dropped"]:
            print("  not tried, already the chip's value: "
                  + ", ".join(BY_N[n].name for n in d["dropped"]))
        for s in SETTINGS:
            have = d["regs"].get(f"{s.addr:08x}")
            if have is not None and s.default is not None and have & s.mask != s.default:
                print(f"  ! {s.name}: the chip's default is {have & s.mask:#x}, "
                      f"not the published {s.default:#x}")
        st = fields(d["rxstatus"][-1]) if d["rxstatus"] else {}
        for k in ("differs", "lost_lines", "regs_changed", "engine_lost"):
            if st.get(k):
                print(f"  ! {k}={st[k]}")
        base = [w for _, w in ws if w.setting == 0]
        if base:
            n = len(base)
            pc = {o: 100 * sum(w.outcome in o for w in base) / n
                  for o in ("C", "CR", "R", "XTPA", "U", "W")}
            print(f"  default registers, {n} windows: clean {pc['C']:.1f} %, with repair "
                  f"{pc['CR']:.1f} % (goal {GOAL:.0f}); refused {pc['XTPA']:.1f}, "
                  f"unheard {pc['U'] + pc['W']:.1f}")
        stick = d["stick"]
        if len(stick) > 1:
            slots = (stick[-1][0] - stick[0][0]) * 32768 / d["args"]["period"] + 1
            print(f"  stick: {len(stick)} frames, {100 * len(stick) / slots:.1f} % of slots")
        ref = against_stick(ws, stick, d["args"]["type"] == HR_TYPE)
        for w, what in ref["look"]:
            print(f"  ! window {w.n} {w.outcome} {w.payload.hex()}: {what}")
        for o, c in ref["by"].items():
            for k, v in c.items():
                totals[o][k] = totals[o].get(k, 0) + v

    print("\nsettings against the default, clean or repaired frames count as usable:")
    print(f"  {'':12}{'windows':>8}{'clean %':>9}{'usable %':>10}{'gain':>7}{'+-':>6}{'p':>8}")
    clean = compare_settings(by_block(runs, "C"), perms=1)
    use = compare_settings(by_block(runs, "CR"))
    tested = [s for s in use if s != 0]
    limit = ALPHA / max(len(tested), 1)
    each = [compare_settings(by_block([r], "CR"), perms=1) for r in runs]
    for s, (n, rate, gain, se, p) in use.items():
        name = BY_N[s].name if s else "default"
        line = f"  {name:12}{n:8}{clean[s][1]:9.1f}{rate:10.1f}"
        if s:
            line += f"{gain:+7.1f}{1.96 * se:6.1f}{p:8.4f}  "
            better = [e[s][2] > 0 for e in each if s in e]
            if p > limit:
                line += "leave"
            elif len(better) < 2:
                line += "better here: confirm in a second recording"
            else:
                line += "KEEP" if all(better) else "leave: not better in every recording"
        print(line)
    if tested:
        print(f"  a setting is better at p <= {limit:.4f} ({ALPHA} over {len(tested)} settings), "
              "and kept if two or more recordings all agree")

    print("\naccepted frames against the stick:")
    for o, what in (("C", "clean"), ("R", "repaired")):
        print(f"  {what:9}" + ", ".join(f"{v} {k}" for k, v in totals[o].items()))
    wrong = sum(totals[o].get("wrong HR", 0) for o in "CR")
    unchecked = sum(totals[o].get("unchecked", 0) for o in "CR")
    accepted = sum(totals[o].get("accepted", 0) for o in "CR")
    if wrong:
        print(f"FAIL: {wrong} wrong heart rates accepted")
        result = 1
    elif unchecked or not accepted:
        print(f"UNCLEAR: no wrong heart rate seen, but {unchecked} of {accepted} accepted "
              "frames could not be checked")
        result = 2
    else:
        print(f"PASS: no wrong heart rate in {accepted} accepted frames")
    return result


def numbers(text: str) -> list[int]:
    out = [int(x) for x in text.split(",") if x]
    if len(set(out)) != len(out) or any(x not in BY_N for x in out):
        raise argparse.ArgumentTypeError(f"settings are 1-{len(BY_N)}, each once")
    return out


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(required=True)
    r = sub.add_parser("record")
    r.add_argument("out")
    r.add_argument("--pb", required=True, help="the PB-03F's port")
    r.add_argument("--stick", required=True, help="the stick's USB serial number, or its end")
    r.add_argument("--dev", type=int, required=True)
    r.add_argument("--type", type=lambda s: int(s, 0), default=HR_TYPE)
    r.add_argument("--tt", type=int, default=0)
    r.add_argument("--period", type=int, default=8070)
    r.add_argument("--seconds", type=float, default=600)
    r.add_argument("--settings", type=numbers, default=sorted(BY_N),
                   help="which to try, as 6,7,9; '' for none (default: all)")
    r.add_argument("--weight", type=int, choices=range(1, 23), default=3, metavar="1-22",
                   help="default windows in a block, to one of each setting")
    r.add_argument("--seed", type=int, default=1, help="another one for each recording")
    r.set_defaults(fn=record)
    s = sub.add_parser("analyse")
    s.add_argument("out", nargs="+")
    s.set_defaults(fn=lambda a: analyse(a.out))
    a = ap.parse_args()
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
