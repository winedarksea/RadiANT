#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The PB-03F's receive settings A/B, on a real strap, beside a Garmin stick.

  strap_ab.py record OUT.json --pb COM18 --stick 006 --dev 8265 --planned 2
      [--seconds 600] [--settings 6,7,9] [--weight 3] [--seed 1] [--type 0x78]
      [--tt 0] [--period 8070]
  strap_ab.py analyse OUT.json [MORE.json ...]

rx_bench must already be loaded (README.md). One recording has the baseline
(clean frames), CRC repair (clean and repaired) and every setting: they are
dealt window by window in shuffled blocks, so they share the minute, the body
and the lock. The stick logs the same strap as the reference for wrong values:
it hears the strap before the PB-03F starts and stops after it. --planned says
how many recordings the comparison was to have, before the first is seen.

analyse exits 0 only if no wrong heart rate was accepted: 1 for a wrong one,
2 if a value could not be checked against anything, or a recording is suspect
or not whole (a window without its line may have held a wrong one).
"""
from __future__ import annotations

import argparse
import bisect
import json
import math
import re
import statistics
import sys
import threading
import time
from collections import Counter
from dataclasses import dataclass
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parents[3] / "tools"))

from pb_console import Console, Unwrap, fields, parse_window  # noqa: E402
from rx_settings import BY_N, SETTINGS  # noqa: E402

GOAL = 95.0            # % usable: reported, not a limit
ALPHA = 0.05           # shared between the settings tested
NEAR_S = 0.06          # a stick frame this close is the same slot
AROUND_S = 2.5         # how far the values either side may be, to vouch
FIRST_S = 30.0         # for the stick to hear the strap
LAST_S = 3.0           # for its frame after the PB-03F has stopped
OUTSIDE_MAX = 3        # accepted frames the stick was not there for, a recording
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
    stop, why = threading.Event(), None
    lines, stat = [], []
    pb, stick = Console(a.pb), Stick(a, stop)
    with open(a.out, "x"):     # before ten minutes of somebody's time
        pass
    t0 = time.time()
    regs, block, dropped = {}, [], []
    try:
        pb.quiet()
        regs, block, dropped = program(pb, a.settings, a.weight, a.seed)
        stick.start()
        stick.ready.wait(20)
        if stick.error or not stick.ready.is_set():
            raise RuntimeError(f"stick: {stick.error or 'not listening after 20 s'}")
        # An open channel is still searching: its first frame says it is not.
        end = time.monotonic() + FIRST_S
        while not stick.frames:
            if stick.error or time.monotonic() > end:
                raise RuntimeError("stick: " + (stick.error or "the stick heard no strap "
                                                f"{a.dev} in {FIRST_S:.0f} s"))
            time.sleep(0.02)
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
        t1 = time.time()
        try:
            # Windows printed while it closes, then RXSTATUS and the counts.
            stat = pb.cmd("rx stop", "RXSTATUS", 5.0)
            lines += [[round(time.time(), 4), x] for x in stat if x.startswith(("W ", "LOST"))]
            stat = stat[-1:]
        except Exception as exc:  # noqa: BLE001
            stat, why = [], why or f"PB-03F: {exc}"
        pb.close()
        if stick.ident is not None:
            # The stick last: a frame of its own after the PB-03F's last window.
            over = time.time()
            while stick.is_alive() and time.time() < over + LAST_S \
                    and not (stick.frames and stick.frames[-1][0] > over):
                time.sleep(0.02)
            stop.set()
            stick.join(15)
    if not lines:
        Path(a.out).unlink()
        print(f"not recorded: {why or 'the PB-03F printed nothing'}")
        return 1
    Path(a.out).write_text(json.dumps({
        "args": {k: v for k, v in vars(a).items() if k != "fn"}, "started": t0,
        "stopped": t1, "cut_short": why, "block": block,
        "dropped": dropped, "regs": {f"{k:08x}": v for k, v in regs.items()},
        "rxstatus": stat, "lines": lines, "stick": stick.frames}))
    if why:
        print(f"CUT SHORT: {why}")
    return max(analyse([a.out]), int(why is not None))


# ---- analysis ----

def windows(d) -> tuple[list, dict]:
    """([(chip seconds, Window)], notes). Leaves out windows that were cut
    short, and the misses that ended in a lost channel: no strap, no test."""
    clock, out, run, lost = Unwrap(), [], [], 0
    notes = {"cut lines": 0, "aborted": 0, "before a lost lock": 0, "locks lost": 0}
    for _, line in d["lines"]:
        m = re.fullmatch(r"LOST (\d+)", line)
        if m:
            # The next window's number. The line of the miss that lost the
            # lock is still to come: the image prints the event first.
            lost = int(m[1])
            notes["locks lost"] += 1
            notes["before a lost lock"] += len(run)
            run = []
            continue
        w = parse_window(line)
        if w is None:
            notes["cut lines"] += line.startswith(("W ", "LOST"))
            continue
        t = clock(w.t_us) / 1e6
        if w.outcome == "N":
            notes["aborted"] += 1
        elif w.outcome in "CR":
            out += run + [(t, w)]
            run = []
        elif w.n < lost:
            notes["before a lost lock"] += 1
        else:
            run.append((t, w))
    return out + run, notes


def not_whole(d, st, cut) -> list[str]:
    """Why the recording may not hold every window and every accepted frame.
    st: the RXSTATUS fields; cut: how many lines were cut."""
    need = {"windows", "delivered", "differs", "lost_lines", "regs_changed", "engine_lost"}
    if not need <= st.keys():
        return ["the final counters are cut"] if st else []
    out = [f"lost_lines={st['lost_lines']}"] if st["lost_lines"] else []
    if cut:
        out.append(f"{cut} cut lines")
    # The image numbers every window it opens from 0, and each ends in one
    # line. Characters its UART had no room for are not counted anywhere.
    seen, usable, last, locks, relocked = set(), 0, 0, 0, False
    for _, line in d["lines"]:
        m = re.fullmatch(r"LOST (\d+)", line)
        if m:
            last, locks, relocked = int(m[1]), locks + 1, False
            continue
        w = parse_window(line)
        if w:
            seen.add(w.n)
            usable += w.outcome in "CR"
            relocked = relocked or w.n >= last
    gone = len(seen ^ set(range(st["windows"])))
    if gone:
        out.append(f"{gone} of {st['windows']} windows without a line")
    # The stack hands up each clean and repaired frame, and the frame that
    # ends a search, which has no window. After a last search with no window
    # since, whether that one came is not known.
    most = usable + locks + 1
    if not most - (not relocked) <= st["delivered"] <= most:
        out.append(f"{st['delivered']} frames delivered, not the {most} of the lines")
    return out


def of_all_slots(d) -> tuple[float, int, int]:
    """(usable %, slots, slots with no window) from `rx` to its stop, for the
    default registers with repair. Every window counts, also the misses before
    a lost lock; a slot with no window (searching, refused, cut short) belongs
    to no setting, and is a loss in the same share for each. The frame that
    ends a search is not a window either: one a lock."""
    ws = [w for w in (parse_window(x) for _, x in d["lines"]) if w and w.outcome != "N"]
    slots = round((d["stopped"] - d["started"]) * 32768 / d["args"]["period"])
    base = [w.outcome in "CR" for w in ws if w.setting == 0]
    share = sum(base) / max(len(base), 1) * min(1.0, len(ws) / max(slots, 1))
    return 100 * share, slots, max(slots - len(ws), 0)


def check_deal(d, ws):
    """Every window's setting is the one the seed deals."""
    if not ws:
        return
    want = deal(d["block"], int(d["args"]["seed"]), max(w.n for _, w in ws) + 1)
    bad = sum(want[w.n] != w.setting for _, w in ws)
    if bad:
        raise ValueError(f"{bad} windows ran under a setting the seed does not deal")


@dataclass
class Row:
    """One setting, in % and points, averaged over the blocks it was dealt in."""
    n: int                 # its windows
    rate: float
    base: float            # the default's, in the same blocks
    gain: float
    se: float
    p: float               # one-sided


def compare_settings(blocks: list[list[tuple[int, int]]]) -> dict[int, Row]:
    """Each setting against setting 0. blocks: per dealt block its (setting,
    usable) pairs.

    The gain is the mean of the blocks' own differences, so a setting that was
    in one recording only is not compared with another recording's default. p
    is over every way to deal that setting's windows and the default's again
    within each block, which is how they were dealt: if the two are equal it is
    right whatever the strap did from block to block, and whatever other
    settings do."""
    out = {}
    for s in sorted({x for b in blocks for x, _ in b}):
        pairs = [([u for x, u in b if x == s], [u for x, u in b if x == 0]) for b in blocks]
        pairs = [(us, base) for us, base in pairs if us and base]
        n = sum(x == s for b in blocks for x, _ in b)
        if not pairs:
            out[s] = Row(n, 0.0, 0.0, 0.0, 0.0, 1.0)
            continue
        rate = statistics.fmean(sum(us) / len(us) for us, _ in pairs)
        base = statistics.fmean(sum(b) / len(b) for _, b in pairs)
        diffs = [sum(us) / len(us) - sum(b) / len(b) for us, b in pairs]
        se = statistics.stdev(diffs) / len(diffs) ** 0.5 if len(diffs) > 1 else 0.0
        out[s] = Row(n, 100 * rate, 100 * base, 100 * (rate - base), 100 * se,
                     1.0 if s == 0 else chance(pairs, sum(diffs)))
    return out


def chance(pairs, seen) -> float:
    """How often dealing again gives a sum of block differences like `seen`:
    exact. The blocks with the same counts are added to it together."""
    kinds = Counter((len(us), len(base), sum(us) + sum(base)) for us, base in pairs)
    odds = {0.0: 1.0}
    for (k, m, hits), n in kinds.items():
        if hits in (0, k + m):
            continue               # no difference, however it is dealt
        ways = math.comb(k + m, hits)
        steps = [(h / k - (hits - h) / m, math.comb(k, h) * math.comb(m, hits - h) / ways)
                 for h in range(max(0, hits - m), min(k, hits) + 1)]
        if len(steps) == 2:        # a setting dealt once a block: binomial
            # In whole numbers up to the division: comb(n, i) is past what a
            # float holds from about 1030 blocks.
            (a, _), (b, _) = steps
            p, q = (math.comb(m, hits - h) * math.comb(k, h)
                    for h in range(max(0, hits - m), min(k, hits) + 1))
            every = ways ** n
            steps = [(i * a + (n - i) * b,
                      math.comb(n, i) * p ** i * q ** (n - i) / every)
                     for i in range(n + 1)]
            n = 1
        for _ in range(n):
            more = {}
            for at, p in odds.items():
                for step, q in steps:
                    x = round(at + step, 9)
                    more[x] = more.get(x, 0.0) + p * q
            odds = {x: p for x, p in more.items() if p > 1e-15}
    return min(1.0, sum(p for x, p in odds.items() if x >= seen - 1e-6))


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
    the frames to look at. Judged from the stick's first frame to its last."""
    out = {o: {"accepted": 0, "same": 0, "wrong payload": 0, "wrong HR": 0,
               "vouched": 0, "unchecked": 0, "outside the stick's recording": 0} for o in "CR"}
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
            at = None if off is None else t + off
            if at is not None and not times[0] - NEAR_S <= at <= times[-1] + NEAR_S:
                c["outside the stick's recording"] += 1
                continue
            c["accepted"] += 1
            if at is None:
                c["unchecked"] += 1
                continue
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
    runs, doubts, moved = [], [], False
    totals = {o: {} for o in "CR"}
    given = []
    for p in paths:
        d = json.loads(Path(p).read_text())
        # The lines carry their arrival times: no two recordings share them.
        for q, other in given:
            if d["lines"] == other["lines"]:
                print(f"REFUSED: {p} is the same recording as {q}")
                return 2
        given.append((p, d))
    for p, d in given:
        ws, notes = windows(d)
        check_deal(d, ws)
        runs.append((d, ws))
        print(f"{Path(p).name}: dev {d['args']['dev']}, {d['stopped'] - d['started']:.0f} s, {len(ws)} windows; "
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
        # A receive whose end the engine never reported ends as an N window: it
        # accepts nothing and is in no setting's rate, so it is only a note.
        if st.get("engine_lost"):
            print(f"  ! engine_lost={st['engine_lost']}")
        bad = not_whole(d, st, notes["cut lines"])
        # A register under test that moved by itself: the windows did not run
        # under the settings they are counted for.
        if st.get("regs_changed"):
            moved = True
            bad.append(f"regs_changed={st['regs_changed']}: the settings were not in force")
        for why in bad:
            print(f"  SUSPECT: {why}")
            doubts.append(f"{Path(p).name}: {why}")
        # What the stack delivered is not what came in, so the payloads it
        # printed for repaired frames may not be theirs either.
        if st.get("differs") or not st:
            why = f"differs={st['differs']}" if st else "no final counters"
            print(f"  SUSPECT: {why}")
            doubts.append(f"{Path(p).name} is suspect ({why})")
        base = [w for _, w in ws if w.setting == 0]
        if base:
            n = len(base)
            pc = {o: 100 * sum(w.outcome in o for w in base) / n
                  for o in ("C", "CR", "R", "XTPA", "U", "W")}
            share, slots, none = of_all_slots(d)
            print(f"  default registers, {n} windows: clean {pc['C']:.1f} %, with repair "
                  f"{pc['CR']:.1f} % while locked; refused {pc['XTPA']:.1f}, "
                  f"unheard {pc['U'] + pc['W']:.1f}")
            print(f"  of all {slots} slots: {share:.1f} % usable (goal {GOAL:.0f}); {none} without "
                  f"a window: {st.get('collisions', '?')} collisions, {st.get('arm_late', '?')} "
                  f"late and {st.get('arm_busy', '?')} busy arms, "
                  f"{st.get('search_ms', 0) / 1000:.1f} s without a lock")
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
        outside = sum(c["outside the stick's recording"] for c in ref["by"].values())
        if outside > OUTSIDE_MAX:
            doubts.append(f"{outside} frames of {Path(p).name} are outside the stick's recording")

    planned = sorted({r[0]["args"]["planned"] for r in runs})
    more = len(runs) > planned[0]
    print(f"\n{len(runs)} recording{'s' * (len(runs) > 1)} of "
          f"{' or '.join(map(str, planned))} planned" + (": MORE THAN PLANNED" if more else ""))
    print("\nsettings against the default in the same blocks; clean or repaired is usable:")
    print(f"  {'':12}{'windows':>8}{'clean %':>9}{'usable %':>10}{'default %':>11}"
          f"{'gain':>7}{'+-':>6}{'p':>8}")
    clean = compare_settings(by_block(runs, "C"))
    use = compare_settings(by_block(runs, "CR"))
    tested = [s for s in use if s != 0]
    limit = ALPHA / max(len(tested), 1)
    each = [compare_settings(by_block([r], "CR")) for r in runs]
    for s, row in use.items():
        name = BY_N[s].name if s else "default"
        line = f"  {name:12}{row.n:8}{clean[s].rate:9.1f}{row.rate:10.1f}"
        if s:
            line += f"{row.base:11.1f}{row.gain:+7.1f}{1.96 * row.se:6.1f}{row.p:8.4f}  "
            better = [e[s].gain > 0 for e in each if s in e]
            if moved:
                line += "not known: regs_changed"
            elif row.p > limit:
                line += "leave"
            elif len(better) < 2:
                line += "better here: confirm in a second recording"
            elif not all(better):
                line += "leave: not better in every recording"
            elif len(runs) < planned[-1]:
                line += f"better so far: {len(runs)} of {planned[-1]} planned recordings"
            else:
                line += "KEEP" + (", but more recordings than planned" if more else "")
        print(line)
    if tested:
        print(f"  a setting is better at p <= {limit:.4f} ({ALPHA} over {len(tested)} settings), "
              "and kept if two or more recordings all agree and all planned ones are in")

    print("\naccepted frames against the stick:")
    for o, what in (("C", "clean"), ("R", "repaired")):
        print(f"  {what:9}" + ", ".join(f"{v} {k}" for k, v in totals[o].items()))
    wrong = sum(totals[o].get("wrong HR", 0) for o in "CR")
    unchecked = sum(totals[o].get("unchecked", 0) for o in "CR")
    accepted = sum(totals[o].get("accepted", 0) for o in "CR")
    if wrong:
        print(f"FAIL: {wrong} wrong heart rates accepted")
        return 1
    if unchecked or not accepted:
        doubts.insert(0, f"{unchecked} of {accepted} accepted frames could not be checked")
    if doubts:
        print("UNCLEAR: no wrong heart rate seen, but " + "; ".join(doubts))
        return 2
    outside = sum(totals[o].get("outside the stick's recording", 0) for o in "CR")
    print(f"PASS: no wrong heart rate in {accepted} accepted frames; "
          f"{outside} more outside the stick's recording, not checked")
    return 0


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
    r.add_argument("--planned", type=int, required=True, choices=range(1, 21), metavar="N",
                   help="how many recordings this comparison is to have, this one included")
    r.set_defaults(fn=record)
    s = sub.add_parser("analyse")
    s.add_argument("out", nargs="+")
    s.set_defaults(fn=lambda a: analyse(a.out))
    a = ap.parse_args()
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
