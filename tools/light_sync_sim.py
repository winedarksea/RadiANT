#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""Randomised runs of Bike Lights group sync across riders, on the Python
mirrors (ap.LightMaster with group_sync, ap.LightSync): whole riders, each
light on its own drifting clock, joining and leaving, out of and back into
range, with loss, a spoofer and a buggy peer.

    python tools/light_sync_sim.py                 # 2000 seeds
    python tools/light_sync_sim.py --seeds 50 --first 1234
    python tools/light_sync_sim.py --seed 77 -v    # one seed, its story
    python tools/light_sync_sim.py --pack          # 60 lights, 40 % loss

The model, per light (as apps/bike_light/src/light_glue.h runs it):
- its clock runs at 1 + drift (drift uniform +-50 ppm); the light ticks
  every 4084/32768 s of its own clock (the 0x23 EVENT_TX): tick(), then
  next();
- its beacon (light_beacon.h), looked at on the same 100 ms timer as below:
  planned for a place in the message period picked at random, an eighth of
  it clear of the light's own 0x23 slot, 0.38-0.50 s ahead, with the position
  worked out for that moment. A light with nothing to share, or in a hold,
  takes the planned one back;
- light_group_step() on its own 100 ms timer (random phase): step(), take()
  -> group_correct(), take_drift() -> group_drift(), advert() -> group_set()
  unless group_busy(), so a correction can land
  between ticks, as on the light;
- a beacon from B is heard by A when A is on, in range of B, A's scan window
  is open (LightSync.in_window) and the frame is not lost (probability p);
  A places it at the true RX instant: off = A.cycle_pos(now) - B's pos, as
  light_group_rx(). The sender's frame goes out 0-400 us late (event jitter).

Per seed (random): 3-7 riders joining over the first 4 min, some leaving,
on a 1-D road with a range smaller than the road (chains: the range graph
is not complete), positions walking every 10 s, mode changes; loss 0-60 %;
half the seeds a spoofer (random or sticky old domain, phase jumping),
half a buggy peer (a real light whose beacon carries a random position).
The last 5 min are quiet (no joins, moves or mode changes).

Invariants checked on every seed (levels followed edge by edge: the hold
walk of radiant_light_master.c's held_us(), checked against level() with
--verify):
 (a) no dark run longer than the mode's longest dark run (+2 ms): every
     move back is held while lit;
 (b) no lit run longer than the mode's by more than 250 ms (+2), no run
     cut by more than 20 ms (+2: a small move forward). Runs under 1 ms
     (the tick blips of test_hold_leaves_no_dark_blip_at_a_tick) are
     counted and merged, not judged;
 (c) in each component of the range graph unchanged for the last
     2 min + 1 min per hop past the first (a domain crosses a hop in two
     windows), the honest lights never tripped end in one domain within
     4 ms of each other (two +-50 ppm
     crystals part by up to 2 ms between 20 s windows, plus jitter);
 (d) breaker trips: none on a light that never heard the spoofer or the
     buggy peer, and at most one per light per seed (a seed is shorter
     than the 30 min a trip lasts, so a second would be a defect).
"""

from __future__ import annotations

import argparse
import heapq
import os
import random
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_pages as ap  # noqa: E402

T_MSG = 4084 * 1e6 / 32768          # us of the light's own clock
MSG_US = 124634
STD = (1 << 1) | (1 << 6) | (1 << 7)
MODES = (63, 62, 6, 7, 1)
TOL_CNT = 131                        # 4 ms: in step (apps/bike_light group.c)

_DESC = {}


class SimMaster(ap.LightMaster):
    """ap.LightMaster with its mode descriptions cached (pure, per mode):
    the same answers, a lot faster."""

    def mode_desc(self, mode):
        d = _DESC.get(mode, False)
        if d is False:
            d = _DESC[mode] = super().mode_desc(mode)
        return d

    def _pattern(self):
        p = _PAT.get(self.mode, False)
        if p is False:
            p = _PAT[self.mode] = super()._pattern()
        return p


_PAT = {}
_SEGS = {}
_lgt_mode_segments = ap.lgt_mode_segments


def _cached_segments(seg):
    """ap.lgt_mode_segments for the cached descriptions' own lists."""
    n = _SEGS.get(id(seg))
    if n is None:
        n = _SEGS[id(seg)] = _lgt_mode_segments(seg)
    return n


ap.lgt_mode_segments = _cached_segments   # this process only: the sim's lists live on


def nominal(mode):
    """Longest and shortest lit and dark runs of a mode (ms), cyclic; None
    for a mode with no edges."""
    m = SimMaster(2, STD, battery=2, device_number=1)
    d = m.mode_desc(mode)
    if d is None or d["pattern"] != ap.LGT_PATTERN_DEFINED:
        return None
    n = ap.lgt_mode_segments(d["seg"])
    lit = [d["seg"][i] != ap.LGT_LEVEL_OFF for i in range(n)]
    if all(lit) or not any(lit):
        return None
    k = lit.index(not lit[0])           # rotate to start on a change
    lit = lit[k:] + lit[:k]
    runs = {True: [], False: []}
    cur, n_run = lit[0], 0
    for x in lit + [not lit[-1]]:
        if x == cur:
            n_run += 1
        else:
            runs[cur].append(n_run * d["segment_10ms"] * 10)
            cur, n_run = x, 1
    return {"lit_min": min(runs[True]), "lit_max": max(runs[True]),
            "dark_min": min(runs[False]), "dark_max": max(runs[False])}


NOMINAL = {mode: nominal(mode) for mode in MODES}


def walk_edges(m, u0, u1):
    """(us, lit) level changes of light `m` at us in (u0, u1] after its last
    tick, under its present state: radiant_light_master_level()'s
    base + us - held_us(us), walked once instead of sampled."""
    pat = m._pattern()
    if pat is None:
        return []
    d, n, seg_us = pat
    segs = d["seg"]
    period = seg_us * n
    allow = (ap._lgt_cnt_us(min(m.hold_left, m.hold_budget))
             if m.hold_left > 0 else 0)
    p = m._base_us()
    t = held = 0
    out = []
    cur = segs[(p % period) // seg_us] != 0
    k = 0                                # held_us()'s iterations, capped
    while t < u1:
        q = p % period
        holding = held < allow and k < 2 * n + 2
        if holding and segs[q // seg_us] != 0:
            h = min(u1 - t, allow - held)
            held += h
            t += h
            k += 1
            continue
        if holding:
            k += 1
        adv = seg_us - q % seg_us
        step = min(adv, u1 - t)
        p += step
        t += step
        if step == adv:
            nl = segs[(p % period) // seg_us] != 0
            if nl != cur:
                cur = nl
                if t > u0:
                    out.append((t, nl))
    return out


class Rider:
    def __init__(self, sim, dev, kind, mode, t_on, t_off, x):
        rng = sim.rng
        self.sim, self.dev, self.kind = sim, dev, kind
        self.rate = 1 + rng.uniform(-50e-6, 50e-6)
        self.t_on, self.t_off, self.x = t_on, t_off, x
        self.ms_off = rng.randrange(1 << 32)
        self.on = False
        self.mode = mode
        self.heard_adversary = False
        self.trips = 0
        self.blips = 0
        self.corrections = []
        self.gen = 0                     # bumped by each switch-on (a reboot)

    # -- clocks --
    def local_ms(self, t):
        return (self.ms_off + int((t - self.t_on) * self.rate / 1000)) & 0xFFFFFFFF

    def us(self, t):
        return (t - self.tick_t) * self.rate

    def switch_on(self, t):
        self.on = True
        self.gen += 1
        self.m = SimMaster(2, STD, battery=2, device_number=self.dev,
                           group_sync=True, initial_mode=self.mode)
        self.s = ap.LightSync(self.dev, self.local_ms(t))
        self.tick_t = self.track_t = t
        self.k = 0
        self.m.next()
        self.booked = None               # the beacon channel's next frame
        self.cur_lit = self.m.level(0)[0] != 0
        self.run_start, self.run_valid, self.run_mode = t, False, self.mode
        self.held_run = None             # the last run, judged at the next edge
        self.seq = 0

    # -- levels --
    def advance(self, t):
        if t <= self.track_t:
            return
        u0, u1 = self.us(self.track_t), self.us(t)
        for u, lit in walk_edges(self.m, u0, u1):
            self.edge(self.tick_t + u / self.rate, lit)
        self.track_t = t
        if self.sim.verify:
            for _ in range(3):
                uu = int(self.sim.rng_v.uniform(0, u1))
                want = self.m.level(uu)[0] != 0
                ed = walk_edges(self.m, -1, uu)
                at = (self.m.level(0)[0] != 0) if not ed else ed[-1][1]
                if at != want:
                    self.sim.fail("verify", self, t, f"walk {at}, level() {want} at us {uu}")

    def settle(self, t):
        """After a state change at t: the level now, an edge if it moved."""
        lit = self.m.level(int(self.us(t)))[0] != 0
        if lit != self.cur_lit:
            self.edge(t, lit)
        self.track_t = t

    def edge(self, te, lit):
        length = (te - self.run_start) * self.rate / 1000          # local ms
        h = self.held_run
        if length < 1.0 and h is not None and h[0] == lit:
            # A sub-ms run: merged into the one it interrupted.
            self.blips += 1
            self.cur_lit, self.run_start, self.run_valid, self.run_mode = lit, h[1], h[3], h[4]
            self.held_run = None
            return
        if h is not None:
            self.judge(*h)
        self.held_run = (self.cur_lit, self.run_start, te, self.run_valid, self.run_mode)
        self.cur_lit, self.run_start, self.run_valid, self.run_mode = lit, te, True, self.mode

    def judge(self, lit, start, end, valid, mode):
        """A whole run (not the first after switch-on, not across a mode
        change) against its mode's runs."""
        if not valid:
            return
        nom = NOMINAL.get(mode)
        if nom is None:
            self.sim.fail("b_edge_in_a_mode_without_edges", self, end, f"mode {mode}")
            return
        length = (end - start) * self.rate / 1000
        sim = self.sim
        if lit:
            if length > nom["lit_max"] + 252:
                sim.fail("b_hold", self, end, f"lit {length:.1f} ms, mode {mode}")
            if length < nom["lit_min"] - 22:
                sim.fail("b_cut_lit", self, end, f"lit {length:.1f} ms, mode {mode}")
        else:
            if length > nom["dark_max"] + 2:
                sim.fail("a_dark", self, end, f"dark {length:.1f} ms, mode {mode}")
            if length < nom["dark_min"] - 22:
                sim.fail("b_cut_dark", self, end, f"dark {length:.1f} ms, mode {mode}")

    def set_mode(self, t, mode):
        self.advance(t)
        self.seq = (self.seq + 1) % 255
        self.m.rx(ap.encode_lgt_settings(0, 1, self.seq, beam=ap.LGT_BEAM_LOW, mode=mode))
        self.mode = mode
        self.run_valid = False
        self.settle(t)
        self.run_valid, self.run_mode = False, mode   # a run that starts here is partial

    def pos(self, t):
        return self.m.cycle_pos(int(self.us(t)))


class Spoofer:
    """Not a light: a transmitter of beacons. Half its frames carry a
    fresh random domain and age, half a sticky old domain (the oldest age) whose
    phase jumps every 10-60 s."""

    kind = "spoofer"

    def __init__(self, sim, x):
        rng = sim.rng
        self.sim, self.x, self.on = sim, x, True
        self.dev = rng.randrange(1, 65536)
        self.sticky = rng.randrange(1, 65536)
        self.phase = rng.randrange(65536)
        self.next_jump = 0.0

    def frame(self, t):
        rng = self.sim.rng
        if t >= self.next_jump:
            self.phase = rng.randrange(65536)
            self.next_jump = t + rng.uniform(10e6, 60e6)
        pos = int(self.phase + t * 32768 / 1e6) & 0xFFFF
        if rng.random() < 0.5:
            return {"pos": pos, "domain": rng.randrange(1, 65536),
                    "age": rng.randrange(ap.LGT_SYNC_AGE_MAX + 1), "relay": rng.random() < 0.2}
        return {"pos": pos, "domain": self.sticky, "age": ap.LGT_SYNC_AGE_MAX, "relay": False}


class Sim:
    def __init__(self, seed, *, pack=False, verify=False, verbose=False, step_at_tick=False,
                 restart=False):
        self.seed, self.pack, self.verify, self.verbose = seed, pack, verify, verbose
        self.restart = restart
        self.restarted = None            # the founder-restart record, if one ran
        self.step_at_tick = step_at_tick
        self.rng = random.Random(seed)
        self.rng_v = random.Random(seed ^ 0x5A5A)
        self.events = []
        self.n_ev = 0
        self.failures = []
        self.infos = {}
        self.riders = []
        self.spoofer = None
        self.in_range_since = {}
        self.graph_since = 0.0               # the range graph last changed
        self.log = []

    # -- bookkeeping --
    def fail(self, kind, who, t, what):
        self.failures.append((kind, getattr(who, "dev", 0), t / 1e6, what))

    def info(self, kind, who, t, length):
        self.infos[kind] = self.infos.get(kind, 0) + 1

    def at(self, t, fn, *args):
        self.n_ev += 1
        heapq.heappush(self.events, (t, self.n_ev, fn, args))

    # -- scenario --
    def build(self):
        rng = self.rng
        if self.pack:
            self.duration = 20 * 60e6
            self.quiet_from = self.duration
            self.loss = 0.4
            self.road, self.range = 1.0, 0.07
            self.move_every, self.move_kind = 60e6, "reshuffle"
            devs = rng.sample(range(1, 65536), 60)
            for dev in devs:
                r = Rider(self, dev, "honest", rng.choice(MODES), rng.uniform(0, 300e6),
                          None, rng.uniform(0, self.road))
                self.riders.append(r)
            self.mode_changes = False
        else:
            self.duration = 10 * 60e6
            self.quiet_from = self.duration - 300e6
            self.loss = rng.uniform(0, 0.6)
            self.road, self.range = 3.0, 1.0
            self.move_every, self.move_kind = 10e6, "walk"
            n = rng.randint(3, 7)
            kinds = ["honest"] * n
            if rng.random() < 0.5:
                kinds.append("buggy")
            devs = rng.sample(range(1, 65536), len(kinds))
            for dev, kind in zip(devs, kinds):
                t_on = rng.uniform(0, 240e6)
                t_off = None
                if rng.random() < 0.3:
                    t_off = rng.uniform(t_on + 30e6, self.quiet_from)
                    if t_off <= t_on + 30e6:
                        t_off = None
                self.riders.append(Rider(self, dev, kind, rng.choice(MODES), t_on, t_off,
                                         rng.uniform(0, self.road)))
            if rng.random() < 0.5:
                self.spoofer = Spoofer(self, rng.uniform(0, self.road))
            self.mode_changes = True
        for r in self.riders:
            self.at(r.t_on, self.on_switch_on, r)
            if r.t_off is not None:
                self.at(r.t_off, self.on_switch_off, r)
        if self.spoofer is not None:
            self.at(rng.uniform(0, 1e6), self.on_spoof, self.spoofer)
        self.at(0.0, self.on_move)
        if self.restart:
            self.at(self.quiet_from + 30e6 if not self.pack else 10 * 60e6, self.on_restart)
        if self.mode_changes:
            for r in self.riders:
                for _ in range(rng.randint(0, 3)):
                    self.at(rng.uniform(r.t_on + 1e6, self.quiet_from), self.on_mode, r)

    def nodes(self):
        out = [r for r in self.riders if r.on]
        if self.spoofer is not None:
            out.append(self.spoofer)
        return out

    def neighbours(self, a):
        return [b for b in self.nodes() if b is not a and abs(a.x - b.x) <= self.range]

    def update_range(self, t):
        on = [r for r in self.riders if r.on]
        now = {}
        for i, a in enumerate(on):
            for b in on[i + 1:]:
                if abs(a.x - b.x) <= self.range:
                    key = (min(a.dev, b.dev), max(a.dev, b.dev))
                    now[key] = self.in_range_since.get(key, t)
        if now.keys() != self.in_range_since.keys():
            self.graph_since = t
        self.in_range_since = now
        self.nbr = {id(n): self.neighbours(n) for n in self.nodes()}

    # -- events --
    def on_move(self, t):
        rng = self.rng
        if t < self.quiet_from:
            for n in self.nodes():
                if self.move_kind == "reshuffle":
                    n.x = rng.uniform(0, self.road)
                else:
                    n.x = min(self.road, max(0.0, n.x + rng.gauss(0, 0.25)))
            self.at(t + self.move_every, self.on_move)
        self.update_range(t)

    def on_switch_on(self, t, r):
        r.switch_on(t)
        self.update_range(t)
        self.at(t + T_MSG / r.rate, self.on_tick, r, r.gen)
        if not self.step_at_tick:
            self.at(t + self.rng.uniform(0, 100e3), self.on_step, r, r.gen)

    def on_restart(self, t):
        """The founder of the largest domain reboots: a new master and
        LightSync under its own ID, a new phase (its switch-on instant) and
        a new uptime clock. Its old group, if it moves, is the finding."""
        on = [r for r in self.riders if r.on]
        doms = {}
        for r in on:
            doms[r.s.domain] = doms.get(r.s.domain, 0) + 1
        for dom, _ in sorted(doms.items(), key=lambda kv: -kv[1]):
            f = next((r for r in on if r.dev == dom), None)
            if f is not None and doms[dom] >= 2:
                break
        else:
            return
        comp = next((c for c, _ in self.components() if f in c), [f])
        others = [r for r in comp if r is not f and r.s.domain == dom]
        if not others:
            return
        f.advance(t)
        f.ms_off = self.rng.randrange(1 << 32)
        f.t_on = t
        f.trips = 0
        self.restarted = {"t": t, "founder": f, "domain": dom, "others": others,
                          "sw0": {r.dev: r.s.stats["switches"] for r in others}}
        self.on_switch_on(t, f)
        self.at(t + 120e6, self.on_restart_check)
        if self.verbose:
            print(f"  {t / 1e6:8.3f} s  #{f.dev} RESTART (founder of {dom}, "
                  f"{len(others)} members)")

    def on_restart_check(self, t):
        rs = self.restarted
        rs["back"] = rs["founder"].s.domain == rs["domain"]
        rs["left"] = [r for r in rs["others"]
                      if r.s.stats["switches"] != rs["sw0"][r.dev] or r.s.domain != rs["domain"]]
        rs["moved"] = [r for r in rs["others"]
                       if any(rs["t"] < tc <= t and abs(c) > 655 for tc, c in r.corrections)]

    def restart_result(self):
        """2 min after the restart, of the members in the founder's range
        component: (founder back in its old domain, members that switched
        domain, members that took a correction > 20 ms)."""
        rs = self.restarted
        if "back" not in rs:
            return None
        return rs["back"], rs["left"], rs["moved"]

    def on_switch_off(self, t, r):
        r.advance(t)
        r.on = False
        self.update_range(t)

    def on_mode(self, t, r):
        if r.on:
            r.set_mode(t, self.rng.choice([m for m in MODES if m != r.mode]))

    def on_tick(self, t, r, gen):
        if not r.on or gen != r.gen:
            return
        r.advance(t)
        r.m.tick()
        r.tick_t = t
        r.k += 1
        r.m.next()
        r.settle(t)
        if self.step_at_tick:
            self.group_step(t, r)
        self.at(r.t_on + (r.k + 1) * T_MSG / r.rate, self.on_tick, r, gen)

    def on_beacon(self, t, r, booked):
        if not r.on or r.booked is not booked:
            return
        g = ap.decode_lgt_beacon(booked[0])
        if r.kind == "buggy":
            g["pos"] = self.rng.randrange(65536)
        self.at(t + self.rng.uniform(0, 100), self.on_rx, r, g)

    def beacon_step(self, t, r):
        """light_beacon_step(), _plan() and _body()."""
        if r.booked is not None:
            if not r.m.group_domain or t >= r.booked[1] + 1000:
                r.booked = None
            return
        if not r.m.group_domain:
            return
        first = r.us(t) + 3 * MSG_US + 5000
        place = self.rng.uniform(MSG_US / 8, MSG_US * 7 / 8)
        ahead = 3 * MSG_US + 5000 + (place - first) % MSG_US
        age = r.m.group_age
        page = ap.encode_lgt_beacon(r.m.cycle_pos(int(r.us(t) + ahead)), r.m.group_domain, r.dev,
                                    age & ~ap.LGT_GROUP_RELAY & 0xFF,
                                    bool(age & ap.LGT_GROUP_RELAY))
        r.booked = (page, t + ahead / r.rate)
        self.at(r.booked[1], self.on_beacon, r, r.booked)

    def on_step(self, t, r, gen):
        """The app's 100 ms timer (light_group_step())."""
        if not r.on or gen != r.gen:
            return
        self.group_step(t, r)
        self.at(t + 100e3 / r.rate, self.on_step, r, gen)

    def group_step(self, t, r):
        m, s = r.m, r.s
        s.step(r.local_ms(t), m.group_role(), m.main_device, m.group_busy())
        c = s.take()
        if c is not None:
            r.advance(t)
            m.group_correct(c)
            r.settle(t)
            r.corrections.append((t, c))
            if self.verbose:
                print(f"  {t / 1e6:8.3f} s  #{r.dev} correct {c} -> domain {s.domain}")
        c = s.take_drift()
        if c is not None:
            m.group_drift(c)
        if s.stats["trips"] != r.trips:
            r.trips = s.stats["trips"]
            self.graph_since = max(self.graph_since, t)   # it relays no more
            if self.verbose:
                print(f"  {t / 1e6:8.3f} s  #{r.dev} TRIP")
        # A correction just taken may have started a hold: no beacon until done.
        adv = None if m.group_busy() else s.advert()
        m.group_set(*(adv or (0, 0)))
        self.beacon_step(t, r)

    def on_spoof(self, t, sp):
        self.on_rx(t, sp, sp.frame(t))
        self.at(t + self.rng.uniform(0.9e6, 1.1e6), self.on_spoof, sp)

    def on_rx(self, t, src, g):
        for a in self.nbr.get(id(src), ()):
            if a.kind == "spoofer" or not a.on or not a.s.in_window:
                continue
            if self.rng.random() < self.loss:
                continue
            if src.kind in ("spoofer", "buggy"):
                a.heard_adversary = True
            off = ap._s16(a.pos(t) - g["pos"])
            a.s.heard(src.dev, g, off)

    # -- run --
    def run(self):
        self.build()
        dom_t90 = None
        last_on = max(r.t_on for r in self.riders)
        next_census = 10e6
        while self.events:
            t, _, fn, args = heapq.heappop(self.events)
            if t > self.duration:
                break
            if self.pack and t >= next_census:
                on = [r for r in self.riders if r.on]
                if on and dom_t90 is None and t >= last_on:
                    doms = {}
                    for r in on:
                        doms[r.s.domain] = doms.get(r.s.domain, 0) + 1
                    if max(doms.values()) >= 0.9 * len(on):
                        dom_t90 = t
                next_census += 10e6
            fn(t, *args)
        self.end = self.duration
        for r in self.riders:
            if r.on:
                r.advance(self.end)
        self.check_end()
        self.dom_t90, self.last_on = dom_t90, last_on
        return self

    def components(self):
        """The range graph's components over the lights on and not tripped (a
        tripped light sends no beacon): lists of riders, each with its hop
        diameter."""
        on = [r for r in self.riders if r.on and not r.trips]
        adj = {r.dev: [] for r in on}
        for a, b in self.in_range_since:
            if a in adj and b in adj:
                adj[a].append(b)
                adj[b].append(a)
        byd = {r.dev: r for r in on}
        seen, out = set(), []
        for r in on:
            if r.dev in seen:
                continue
            comp, todo = [], [r.dev]
            seen.add(r.dev)
            while todo:
                d = todo.pop()
                comp.append(d)
                for e in adj[d]:
                    if e not in seen:
                        seen.add(e)
                        todo.append(e)
            diam = 0
            for d in comp:
                dist, front = {d: 0}, [d]
                while front:
                    nxt = []
                    for x in front:
                        for e in adj[x]:
                            if e not in dist:
                                dist[e] = dist[x] + 1
                                nxt.append(e)
                    front = nxt
                diam = max(diam, max(dist.values()))
            out.append(([byd[d] for d in comp], diam))
        return out

    def check_end(self):
        """(c) per component of the range graph: one that has not changed for
        2 min + 1 min per hop past the first (a domain change crosses a hop
        in two windows), honest lights never tripped end in one domain
        within TOL_CNT."""
        t = self.end
        self.pairs = []
        self.chains_skipped = 0
        stable = t - self.graph_since
        for comp, diam in self.components():
            honest = [r for r in comp if r.kind == "honest"]
            if len(honest) < 2:
                continue
            if stable < 120e6 + 60e6 * max(0, diam - 1):
                self.chains_skipped += 1
                continue
            ref = honest[0]
            for rb in honest[1:]:
                ra = ref
                err = ap._s16(ra.pos(t) - rb.pos(t))
                same = ra.s.domain == rb.s.domain
                self.pairs.append((abs(err), same, ra, rb))
                if not same or abs(err) > TOL_CNT:
                    self.fail("c_split_domains" if not same else "c_apart_in_one_domain", ra, t,
                              f"#{ra.dev}/#{rb.dev} ({diam} hops): domains "
                              f"{ra.s.domain}/{rb.s.domain}, "
                              f"{abs(err) / 32.768:.2f} ms apart, drift "
                              f"{(ra.rate - rb.rate) * 1e6:+.0f} ppm, busy "
                              f"{ra.m.group_busy()}/{rb.m.group_busy()}, adversary heard "
                              f"{ra.heard_adversary}/{rb.heard_adversary}")
        clean = self.spoofer is None and all(r.kind == "honest" for r in self.riders)
        for r in self.riders:
            if r.trips > 1:
                self.fail("d_two_trips", r, t, f"{r.trips} trips")
            if r.trips and (clean or self.pack):
                self.fail("d_trip_without_adversary", r, t, f"stats {r.s.stats}")

    def describe(self):
        kinds = {}
        for r in self.riders:
            kinds[r.kind] = kinds.get(r.kind, 0) + 1
        return (f"riders {kinds}, spoofer {self.spoofer is not None}, "
                f"loss {self.loss:.2f}, modes {[r.mode for r in self.riders]}")


def main(argv=None) -> int:
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("--seeds", type=int, default=2000)
    p.add_argument("--first", type=int, default=1)
    p.add_argument("--seed", type=int, help="run this one seed")
    p.add_argument("--pack", action="store_true", help="60 lights, 40 %% loss")
    p.add_argument("--verify", action="store_true",
                   help="spot-check the edge walk against level()")
    p.add_argument("-v", "--verbose", action="store_true")
    p.add_argument("--restart", action="store_true",
                   help="the founder of the largest domain reboots 30 s into the "
                        "quiet 5 min (pack: at 10 min); report whether its group moves")
    p.add_argument("--no-refound", action="store_true",
                   help="WHAT-IF: LightSync without the refounded() rule (pre-c5dc9e17)")
    p.add_argument("--step-at-tick", action="store_true",
                   help="WHAT-IF: light_group_step() right after each tick, not on "
                        "its own 100 ms timer (no correction lands mid-message)")
    args = p.parse_args(argv)
    kw = dict(verify=args.verify, verbose=args.verbose, step_at_tick=args.step_at_tick,
              restart=args.restart)
    if args.no_refound:
        ap.LightSync._refounded = lambda self, h, code: False
    rs_tot = {"runs": 0, "founder_back": 0, "members_left": 0, "members_moved": 0,
              "members": 0, "seeds_moved": []}

    def tally(sim):
        if sim.restarted is None or sim.restart_result() is None:
            return
        if not sim.pack and (sim.spoofer is not None
                             or any(r.kind != "honest" for r in sim.riders)):
            return                       # clean seeds only: no buggy beacon in the way
        back, left, moved = sim.restart_result()
        rs_tot["runs"] += 1
        rs_tot["founder_back"] += back
        rs_tot["members"] += len(sim.restarted["others"])
        rs_tot["members_left"] += len(left)
        rs_tot["members_moved"] += len(moved)
        if left or moved or not back:
            rs_tot["seeds_moved"].append(sim.seed)

    def print_restart():
        if args.restart:
            print(f"founder restarts (clean seeds, members = same domain and range "
                  f"component, judged 2 min on): {rs_tot['runs']}, founder back in its old domain "
                  f"{rs_tot['founder_back']}; members {rs_tot['members']}: left the domain "
                  f"{rs_tot['members_left']}, took a correction > 20 ms "
                  f"{rs_tot['members_moved']}; seeds where the group moved or the founder "
                  f"did not return: {rs_tot['seeds_moved'][:40]}")

    if args.pack:
        t0 = time.time()
        sim = Sim(args.seed or 1, pack=True, **kw).run()
        trips = sum(r.trips for r in sim.riders)
        tally(sim)
        print(f"pack seed {sim.seed}: {len(sim.riders)} lights, last on at "
              f"{sim.last_on / 1e6:.0f} s, run {time.time() - t0:.1f} s")
        if sim.dom_t90 is None:
            print("  90 % never shared one domain")
        else:
            print(f"  90 % in one domain at {sim.dom_t90 / 1e6:.0f} s "
                  f"({(sim.dom_t90 - sim.last_on) / 1e6:.0f} s after the last switch-on)")
        doms = {}
        for r in sim.riders:
            doms[r.s.domain] = doms.get(r.s.domain, 0) + 1
        st = {k: sum(r.s.stats[k] for r in sim.riders)
              for k in ("flip_backs", "large", "switches")}
        print(f"  flip-backs {st['flip_backs']}, large {st['large']}, switches {st['switches']}")
        print(f"  domains at the end: {sorted(doms.values(), reverse=True)[:5]}; "
              f"trips {trips}; blips {sum(r.blips for r in sim.riders)}; infos {sim.infos}")
        for f in sim.failures[:20]:
            print("  FAIL", f)
        print(f"  failures {len(sim.failures)}")
        print_restart()
        return 1 if sim.failures else 0

    seeds = [args.seed] if args.seed is not None else range(args.first,
                                                           args.first + args.seeds)
    t0 = time.time()
    tot = {f"{k}_{c}": 0 for k in ("trips", "flip_backs", "large", "switches")
           for c in ("clean", "adv")}
    bad = {}
    bad_adv = {}                         # seeds with a spoofer or a buggy peer
    infos = {}
    n = 0
    errs = []
    for seed in seeds:
        sim = Sim(seed, **kw).run()
        n += 1
        tally(sim)
        for k, v in sim.infos.items():
            infos[k] = infos.get(k, 0) + v
        errs += [e for e, same, _, _ in sim.pairs if same]
        kinds = sorted({f[0] for f in sim.failures})
        adv = sim.spoofer is not None or any(r.kind != "honest" for r in sim.riders)
        for r in sim.riders:
            if r.kind == "honest":
                for k in ("trips", "flip_backs", "large", "switches"):
                    tot[k + ("_adv" if adv else "_clean")] += r.s.stats[k]
        for k in kinds:
            bad.setdefault(k, []).append(seed)
            if adv:
                bad_adv.setdefault(k, []).append(seed)
        if sim.failures:
            detail = args.verbose or len(bad.get(kinds[0], [])) <= 3
            print(f"seed {seed}: {' '.join(kinds)}; {sim.describe()}", flush=True)
            for f in sim.failures[:6 if detail else 1]:
                print(f"    {f[0]} light #{f[1]} at {f[2]:.3f} s: {f[3]}")
    dt = time.time() - t0
    print(f"{n} seeds in {dt:.0f} s ({dt / max(n, 1):.2f} s/seed)")
    print(f"small-correction runs (not failures): {infos}")
    if errs:
        errs.sort()
        print(f"converged pairs: {len(errs)}, error ms median "
              f"{errs[len(errs) // 2] / 32.768:.2f}, 99 % {errs[int(len(errs) * .99)] / 32.768:.2f}, "
              f"max {errs[-1] / 32.768:.2f}")
    print("honest lights, clean seeds / seeds with an adversary: " + ", ".join(
        f"{k} {tot[k + '_clean']}/{tot[k + '_adv']}"
        for k in ("trips", "flip_backs", "large", "switches")))
    print_restart()
    for k, v in sorted(bad.items()):
        a = bad_adv.get(k, [])
        print(f"FAIL {k}: {len(v)} seeds ({len(a)} with a spoofer or buggy peer): {v}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
