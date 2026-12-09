#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Race acceptance cases for verified race power (provenance package
4c-cases), on the model, in ci.yml.

    python -m unittest tools.test_ant_race_acceptance      (from the repo root)

The cases are the design's "Race acceptance" list, 1 to 27 (12 and 14 stay
deferred: the owner moved both out of Milestone 1). They are written from the
design, from docs/radiant-provenance-spec.md section 12 and from the binding rulings
(R83 onwards), NOT from the race server's code or its own tests: this package
is the independent reading of the race server. Every ride is built with the
simulator (tools/ant_race_sim.py), which runs the device model, the session
layer, the REAL relay, the REAL reference scorer and the REAL race server on
one virtual clock, and every verdict is read from the receipt (12.2.8).

Where a case's expected outcome in the design conflicts with a ruling, the
ruling wins and the test's docstring says which. Where the server fails a
case, the test is marked expectedFailure with the case and ruling named:
those are findings for the phase B audit, not things this package fixes.

Hardware-only parts (phase C, package 7b) are not here: case 24's two on-air
hours and case 27's "controller commands lost". Their tests say so.

Case 24 (the honest-ride gate) runs a seeded corpus of honest rides, built at
test time from seeds (nothing large is committed), across worker processes.
RADIANT_RACE_CORPUS_WORKERS sets the pool size (default: CPUs, at most 16);
the per-ride table is always printed on stderr.

Time base: a device boots at world time 0 with no clock error unless a case
says otherwise, so device time in 1/64 s (`from_d`, `to_d` in the receipt)
divided by 64 is world seconds. Server time is sim.server_us(world counts).

Standard library only, plus the sibling provenance modules.
"""

from __future__ import annotations

import collections
import dataclasses
import json
import os
import random
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_pages  # noqa: E402
import ant_provenance as pv  # noqa: E402
import ant_provenance_model as model  # noqa: E402
import ant_provenance_session as session  # noqa: E402
import ant_race_server as srv  # noqa: E402
import ant_race_sim as sim  # noqa: E402
import gen_provenance_vectors as g1  # noqa: E402

HZ = sim.HZ
GUN_S = 120.0                    # warm-up before the gun: the session opens
TAIL_S = 90.0                    # after the finish: echo, final page, close
D_PER_S = 64                     # receipt device time unit (1/64 s)

POWER = pv.Channel(0x2345, 0x0B, 0x05)      # the trainer's Bicycle Power
FEC = pv.Channel(0x2345, 0x11, 0x05)        # its FE-C sibling
OTHER_METER = pv.Channel(0x5151, 0x0B, 0x05)  # a different device


# ── Building rides ─────────────────────────────────────────────────────────


def server_us_at(t_s: float) -> int:
    return sim.server_us(sim.counts(t_s))


def t_of_d(d: int, boot_s: float = 0.0) -> float:
    """World seconds of a receipt device time (no clock error)."""
    return boot_s + d / D_PER_S


_PKI = None


def pki():
    """One competition PKI per test process (fresh random keys, so no chain
    passes through a published development key)."""
    global _PKI
    if _PKI is None:
        _PKI = sim.make_pki()
    return _PKI


def trainer(**kw):
    return g1.trainer_state(**kw)


def power_meter(**kw):
    """A crank power meter (class 2, source 3, crank-based dual-sided),
    positive, dev_norm 3 with threshold 8."""
    base = dict(cls=pv.CLASS_POWER_METER, source=3, vouch=0,
                crank_length=125,
                field_status=(0, 2, 0, 0), auto_zero_supported=1,
                auto_zero_on=1, cal_method=3,
                calibration=model.Calibration(boots_ago=1), dev_norm=3,
                dev_norm_threshold=8)
    base.update(kw)
    return model.MeasurementState(**base)


def rider(eid="A", *, state=None, identity=None, carriage="0x0B", power=None,
          loss=None, delay_s=0.02, up=None, down=None, legacy=None,
          equipment=pv.CLASS_TRAINER, **kw) -> sim.RiderSpec:
    """A rider with a competition certificate unless `identity` is given.
    FE-C carriage serves on the FE-C channel with the power channel as its
    sibling."""
    if identity is None:
        if carriage == "fec":
            identity = pki().device(serving=g1.SIBLING, sibling=g1.SERVING,
                                    equipment=equipment)
        else:
            identity = pki().device(equipment=equipment)
    upd = {"delay_s": delay_s}
    upd.update(up or {})
    downd = {"delay_s": delay_s}
    downd.update(down or {})
    return sim.RiderSpec(eid, identity=identity, state=state, power=power,
                         carriage=carriage, loss=loss or sim.Loss(seed=7),
                         up=upd, down=downd, legacy=legacy or {}, **kw)


def world(specs, *, policy=None, trust=None, race=None, seed=1, event=None):
    return sim.World(specs, seed=seed, policy=policy or srv.RacePolicy(),
                     trust_ctx=trust or pki().context(), race=race,
                     event=event)


def ride(specs, *, gun=GUN_S, finish=None, tail=TAIL_S, policy=None,
         trust=None, race=None, seed=1, setup=None, event=None,
         end_race=False):
    """Run a race: the gun at `gun`, each rider's scored finish at `finish`
    (seconds, one value for all or {eid: s}; None for no finish), then
    `tail` seconds for the close, then the feeds end and the receipt is
    final. `setup(w)` runs after the world is built, before the race."""
    w = world(specs, policy=policy, trust=trust, race=race, seed=seed,
              event=event)
    if setup is not None:
        setup(w)
    if gun is not None:
        w.gun_at(gun)
    last = gun or 0.0
    if finish is not None:
        fins = finish if isinstance(finish, dict) else \
            {s.eid: finish for s in specs}
        for eid, t in fins.items():
            w.finish_at(eid, t)
        last = max(fins.values())
    w.run(last + tail)
    if end_race:
        w.server.end_race(w.now)
        w.run(tail)
    end_feeds(w)
    w.run(15)
    return w


def end_feeds(w) -> None:
    """End every scored feed. No legacy page reaches a scorer after its
    finish() (end of input): the reference scorer's accumulated method
    asserts on one (reported to the main session, a 4d finding)."""
    for r in w.riders.values():
        r.legacy_hop.clear()
        r.legacy_hop.drop = 1.0
    w.finish_feeds()


def receipt(w, eid="A"):
    return w.receipt(eid)


def spv(r) -> bool:
    return r["origin"]["scored_power_verified"]


def eligible(r) -> bool:
    return r["eligibility"]["eligible"]


def rows_in(rows, a_s, b_s, boot_s=0.0):
    """Rows (windows, intervals) whose device span overlaps [a_s, b_s)."""
    return [x for x in rows if t_of_d(x["from_d"], boot_s) < b_s and
            a_s < t_of_d(x["to_d"], boot_s)]


def rows_containing(rows, a_s, b_s, boot_s=0.0):
    """Rows whose device span contains all of [a_s, b_s]."""
    return [x for x in rows if t_of_d(x["from_d"], boot_s) <= a_s and
            b_s <= t_of_d(x["to_d"], boot_s)]


def verdicts(rows) -> collections.Counter:
    return collections.Counter(x["verdict"] for x in rows)


def device_energy(r: sim.Rider, d0: int, d1: int) -> int:
    """The device's own energy accumulator between two receipt device times
    (1/64 s): the ground truth for 'the energy total is exact'. A close
    latches what was measured by its acceptance, so an interval ending at a
    close may be up to one measurement update below this."""
    per = HZ // D_PER_S
    return r.device.energy_at(d1 * per) - r.device.energy_at(d0 * per)


# ── The scored side ────────────────────────────────────────────────────────


def claim(r: sim.Rider, fn) -> None:
    """The scored stream claims fn(t_s, true_watts) instead of what the
    device measured: the legacy pages the relay forwards to the scorer are
    built from the claim (a rider-side cheat on the scored side; the device
    and its provenance pages are untouched)."""
    orig = r.legacy_page

    def page(watts):
        t = (r.next_T - r.period) / HZ        # step() advanced next_T
        return orig(int(round(fn(t, watts))))

    r.legacy_page = page


def flip_marks(w, eid, a_s, b_s, to_fresh=True) -> None:
    """Change only the scorer's fresh-or-held marks on samples starting in
    [a_s, b_s) (case 20). Everything else in the feed is unchanged."""
    a_ms, b_ms = server_us_at(a_s) // 1000, server_us_at(b_s) // 1000
    orig = w._feed

    def feed(name, rec):
        if rec.get("rec") == "sample" and a_ms <= rec["t0"] < b_ms:
            rec = dict(rec, fresh=bool(to_fresh))
        orig(name, rec)

    w._feed = feed


def no_feed(w) -> None:
    """No scored stream is supplied at all (case 21)."""
    w._feed = lambda name, rec: None


def drop_up(pred):
    """An up-hop tamper (relay -> server) dropping the `rx` records for which
    pred(t_s, page bytes) is true: the rider's relay withholding pages."""
    def tamper(line, t_s):
        rec = json.loads(line)
        if rec.get("rec") == "rx" and pred(t_s, bytes.fromhex(rec["p"])):
            return []
        return [line]
    return tamper


def drop_down(pred):
    """A down-hop tamper (server -> relay) dropping `send` records for which
    pred(t_s, frame bytes) is true: the rider's relay withholding requests."""
    def tamper(line, t_s):
        rec = json.loads(line)
        if rec.get("rec") == "send" and pred(t_s, bytes.fromhex(rec["p"])):
            return []
        return [line]
    return tamper


def is_checkpoint(page: bytes) -> bool:
    return page[0] == pv.PAGE_SESSION and not page[1] & 0x80


def notice_type(page: bytes):
    if page[0] != pv.PAGE_SESSION or not page[1] & 0x80:
        return None
    return (page[1] >> 4) & 3


def is_set_t(frame: bytes) -> bool:
    """A SESSION_CTL request frame whose sub-op is set T."""
    return (frame[0] == pv.PAGE_TRANSFER and
            frame[2] >> 4 == pv.OP_SESSION_CTL and
            (frame[3] >> 5) & 3 == pv.SUBOP_SET_T)


# ── Event-driven (crank) meters and the transmit schedules ─────────────────


@dataclasses.dataclass
class Rev:
    end_s: float
    dur_s: float
    watts: int
    cadence: int


def revolutions(t0, t1, cadence_fn, power_fn):
    """Crank revolutions from t0 to t1: each lasts 60 / cadence(t) s and
    carries power(t) (sampled at its start)."""
    out, t = [], t0
    while True:
        c = cadence_fn(t)
        if c <= 0:
            t += 0.25
            if t >= t1:
                return out
            continue
        d = 60.0 / c
        if t + d > t1:
            return out
        out.append(Rev(t + d, d, int(power_fn(t)), int(c)))
        t += d


def make_event_driven(r: sim.Rider, revs, update_period_s=2.0) -> None:
    """Turn a rider into a crank-event Bicycle Power meter: one measurement
    update per revolution, covering that revolution (12.1.8 rule 1), and a
    page 0x10 whose event count and accumulated power move per revolution
    (so the scorer sees no fresh value while the crank is still: a coast).
    The device is rebuilt with an update period long enough for the
    slowest revolution (12.1.8: U at most 2 s for an event-driven meter)."""
    revs = list(revs)
    r.device = model.Device(r.identity, r.device.state,
                            update_period=int(update_period_s * HZ),
                            hooks=r.hooks,
                            transport_factory=session.SessionTransport)
    last = {"w": 0, "cad": 0, "end": 0}

    def step():
        T = r.next_T
        r.next_T += r.period
        at = r.device_at(T)
        t = r.t_s(T)
        dev = r.device
        r.link.attempt(lambda f: dev.receive(f, at), r.loss.lost, t)
        while revs and revs[0].end_s <= t:
            v = revs.pop(0)
            end = r.device_at(sim.counts(v.end_s))
            # Consecutive revolutions abut exactly (rounding to counts
            # must not make two covered intervals overlap).
            dt = min(int(round(v.dur_s * HZ)), end - last["end"])
            last["end"] = end
            dev.update(at, v.watts, dt, end=end)
            r.evt = (r.evt + 1) & 0xFF
            r.acc = (r.acc + v.watts) & 0xFFFF
            last["w"], last["cad"] = v.watts, v.cadence
        dev.transmit(at)
        r.msg += 1
        page = None
        if r.msg % r.prov_every == 0:
            page = dev.claim(at)
            dev.sent(True, at)
        if page is None:
            page = ant_pages.encode_power_std(r.evt, min(last["cad"], 254),
                                              r.acc, min(last["w"], 0xFFFE))
        r.sent_pages.append((T, page))
        if not r.loss.lost(t):
            r.link.on_broadcast(r.channel, page)

    r.step = step


def other_page(page_no: int, n: int) -> bytes:
    """A non-power page an FE-C master sends (16, 17, 71, 80, 81): content
    the scorer ignores."""
    return bytes([page_no, n & 0xFF, 0, 0, 0, 0, 0, 0])


def make_fec_scheduled(r: sim.Rider, command_every=4) -> list:
    """An FE-C trainer on the 12.3.11 five-message group (the model's
    FecSchedule): page 16 in slots 0-1, page 25 in slots 2-3, page 17 in
    slot 4, slot 3 shared by page 71, the on-request page and provenance
    under three-way fairness, a control command every `command_every`
    messages (4 = 1 Hz). Returns the list of message times that carried page
    25, for the measured longest update gap."""
    fec = model.FecSchedule()
    p25 = []

    def step():
        T = r.next_T
        r.next_T += r.period
        at = r.device_at(T)
        t = r.t_s(T)
        dev = r.device
        r.link.attempt(lambda f: dev.receive(f, at), r.loss.lost, t)
        watts = int(r.power(t))
        dev.update(at, watts, r.period)
        dev.transmit(at)
        if command_every and fec.message % command_every == 0:
            fec.command()
        prov = dev.claim(at) if fec.available_slot3() else None
        rec = fec.next(prov is not None)
        if rec["on_air"] == model.PROV_PAGE:
            page = prov
            dev.sent(True, at)
        else:
            if prov is not None:
                dev.sent(False, at)
            if rec["on_air"] == 25:
                page = r.legacy_page(watts)
                p25.append(t)
            else:
                page = other_page(rec["on_air"], rec["message"])
        r.msg += 1
        r.sent_pages.append((T, page))
        if not r.loss.lost(t):
            r.link.on_broadcast(r.channel, page)

    r.step = step
    return p25


def make_power_scheduled(r: sim.Rider) -> list:
    """A power-only 0x0B master on the 12.3.12 schedule (the model's
    PowerSchedule: pages 80/81 at m = 119/120, provenance under C1-C5).
    Returns the times of every page 0x10."""
    ps = model.PowerSchedule()
    p10 = []

    def step():
        T = r.next_T
        r.next_T += r.period
        at = r.device_at(T)
        t = r.t_s(T)
        dev = r.device
        r.link.attempt(lambda f: dev.receive(f, at), r.loss.lost, t)
        watts = int(r.power(t))
        dev.update(at, watts, r.period)
        dev.transmit(at)
        prov = dev.claim(at) if ps.allowed(ps.slot) else None
        rec = ps.next(prov is not None)
        if rec["on_air"] == model.PROV_PAGE:
            page = prov
            dev.sent(True, at)
        else:
            if prov is not None:
                dev.sent(False, at)
            if rec["on_air"] == 0x10:
                page = r.legacy_page(watts)
                p10.append(t)
            else:
                page = other_page(rec["on_air"], rec["slot"])
        r.msg += 1
        r.sent_pages.append((T, page))
        if not r.loss.lost(t):
            r.link.on_broadcast(r.channel, page)

    r.step = step
    return p10


# ── The honest-ride corpus (case 24) ───────────────────────────────────────

CORPUS_GUN_S = 240.0     # FE-C under 1 Hz commands opens in about 140 s
CORPUS_SOURCES = ("trainer", "fec", "crank")
CORPUS_LOSSES = ("scattered", "crossings", "clusters")
CORPUS_KINDS = ("steady", "intervals")
# Three rides per source x loss model x effort kind, 63 ride-hours.
SEEDS54 = tuple(range(54))
# The CI subset: one ride per combination (seeds 0..17, 21 ride-hours, one
# and two slots for every source). ci.yml sets RADIANT_RACE_CORPUS=ci;
# release.yml and a local run gate all 54.
SEEDS18 = tuple(range(18))


def corpus_seeds():
    return SEEDS18 if os.environ.get("RADIANT_RACE_CORPUS") == "ci" \
        else SEEDS54
MIN_CORPUS_SPV_FRACTION = 0.80
CORPUS_TAIL_S = 400
CORPUS_RACE_S = 4200.0


def corpus_profile(rng, kind, race_s=CORPUS_RACE_S):
    """(power(t), cadence(t), sprint_ends, coasts) for one honest ride."""
    base = rng.randrange(170, 290)
    segs = []                                  # (start, end, watts)
    sprints, coasts = [], []
    t = CORPUS_GUN_S + rng.uniform(60, 240)
    end = CORPUS_GUN_S + race_s - 60
    while t < end:
        pick = rng.random()
        if kind == "steady":
            if pick < 0.15:
                d = rng.uniform(10, 20)
                segs.append((t, t + d, rng.randrange(700, 1000)))
                sprints.append(t + d)
                t += d + rng.uniform(240, 600)
            else:
                t += rng.uniform(240, 600)
            continue
        if pick < 0.45:                            # an interval effort
            d = rng.uniform(30, 300)
            segs.append((t, t + d, base + rng.randrange(80, 160)))
        elif pick < 0.75:                          # a sprint
            d = rng.uniform(8, 20)
            segs.append((t, t + d, rng.randrange(700, 1100)))
            sprints.append(t + d)
        else:                                      # a coast
            d = rng.uniform(10, 40)
            segs.append((t, t + d, 0))
            coasts.append((t, t + d))
        t += d + rng.uniform(30, 240)

    def power(t):
        for a, b, w in segs:
            if a <= t < b:
                return w
        return base

    def cadence(t):
        p = power(t)
        return 0 if p == 0 else min(130, 60 + p // 25)

    return power, cadence, sprints, coasts


def corpus_ride_spec(seed):
    """The deterministic description of honest ride `seed`: its source,
    loss model and effort kind are the seed's own combination (each of
    the 18 appears once); delay, loss level and slots come from its seeded
    generator, with two slots on every third ride."""
    rng = random.Random(0x24_0000 + seed)
    source = CORPUS_SOURCES[seed % 3]
    loss_model = CORPUS_LOSSES[(seed // 3) % 3]
    kind = CORPUS_KINDS[(seed // 9) % 2]
    scattered = rng.uniform(0.05, 0.08)
    delay = rng.choice((0.02, 0.05, 0.1, 0.25))
    slots = 2 if seed % 3 == (seed // 3) % 3 else 1
    return {"seed": seed, "source": source, "kind": kind,
            "loss": loss_model, "scattered": round(scattered, 4),
            "delay_s": delay, "slots": slots}


def run_corpus_ride(seed, thresholds=(300, 60), spec=None,
                    race_s=CORPUS_RACE_S):
    """Ride one honest race; return its outcome under each eligibility
    threshold (the receipt is a pure function of what the server holds, so
    the lower threshold is judged on the same ride). `spec` overrides the
    corpus description of `seed` (a named ride outside the corpus)."""
    d = spec or corpus_ride_spec(seed)
    rng = random.Random(0x24_1000 + seed)
    kind = "steady" if d["kind"] == "steady" else "intervals"
    power, cadence, sprints, coasts = corpus_profile(rng, kind, race_s)
    if d["loss"] == "scattered":
        loss = sim.Loss(seed=seed, scattered=d["scattered"])
    elif d["loss"] == "crossings":
        loss = sim.Loss(seed=seed, scattered=0.05, crossings=True,
                        crossing_phase_s=rng.uniform(0, 200))
    else:
        cl = [(s - 2.0, 4.0, 0.6) for s in sprints] + \
             [(a, min(8.0, b - a), 0.6) for a, b in coasts]
        loss = sim.Loss(seed=seed, scattered=0.05, clusters=tuple(cl))
    jitter = d["delay_s"] / 2
    carriage = "fec" if d["source"] == "fec" else "0x0B"
    state = power_meter if d["source"] == "crank" else None
    equipment = pv.CLASS_POWER_METER if d["source"] == "crank" else \
        pv.CLASS_TRAINER
    spec = rider("A", carriage=carriage, state=state, equipment=equipment,
                 power=power, loss=loss, delay_s=d["delay_s"],
                 up={"jitter_s": jitter}, down={"jitter_s": jitter},
                 connect_s=1.0)
    end = CORPUS_GUN_S + race_s

    def setup(w):
        r = w.riders["A"]
        if d["source"] == "fec":
            make_fec_scheduled(r)
        elif d["source"] == "crank":
            make_event_driven(r, revolutions(0.0, end + CORPUS_TAIL_S + 30,
                                             cadence, power),
                              update_period_s=2.0)

    policy = srv.RacePolicy(sessions_per_entrant=d["slots"])
    w = ride([spec], gun=CORPUS_GUN_S, finish=end, setup=setup,
             policy=policy, tail=CORPUS_TAIL_S,
             seed=seed)
    out = dict(d)
    hours = race_s / 3600
    for th in thresholds:
        w.server.p = dataclasses.replace(policy, eligibility_threshold_s=th)
        r = receipt(w)
        win = r["windows"]
        out[th] = {
            "eligible": eligible(r),
            "reasons": {k: v for k, v in r["eligibility"].items()
                        if k in ("chain", "settings", "energy", "start",
                                 "race", "unscored", "one_key") and v} | (
                {"coverage": r["eligibility"]["coverage"]}
                if r["coverage"].get("insufficient") else {}),
            "not_verified_lines": [(b["line"], b["verdict"], b.get("cause"))
                                   for b in r["boundaries"]
                                   if b["verdict"] != srv.V_VERIFIED],
            "sessions_ended": [s["ended"] for s in r["sessions"]],
            "spv": spv(r),
            "not_spv": r["origin"]["not_scored_power_verified"],
            "hold_j_per_hour": r["origin"]["hold_forgiven_j_per_hour"],
            "effort_not_verified_per_h": round(sum(
                1 for x in win if x.get("consequence") ==
                "effort not verified") / hours, 1),
            "verdicts": dict(verdicts(win)),
            "coverage_insufficient": bool(r["coverage"].get("insufficient")),
            "excluded_over_cap": r["eligibility"]["excluded_s"] >=
            th,
            "f_used": [s["f_used"] for s in r["sessions"]],
        }
    w.server.p = policy
    return out


def run_corpus(seeds=SEEDS54):
    """Every corpus ride, across worker processes when there is more than
    one CPU (each ride is independent and seeded, so the result does not
    depend on the pool)."""
    try:
        workers = int(os.environ.get("RADIANT_RACE_CORPUS_WORKERS", "0"))
    except ValueError:
        workers = 0
    if workers <= 0:
        workers = min(16, os.cpu_count() or 1)
    if workers > 1:
        try:
            import concurrent.futures as cf
            with cf.ProcessPoolExecutor(max_workers=workers) as ex:
                return list(ex.map(run_corpus_ride, seeds))
        except (OSError, ImportError, RuntimeError, AttributeError) as e:
            sys.stderr.write("race corpus: worker pool unavailable (%s), "
                             "running serially\n" % e)
    return [run_corpus_ride(s) for s in seeds]


# ── Independent arithmetic for the power curve (case 21) ───────────────────


def curve_bounds(intervals, D, max_gap_s=64):
    """12.2.8's two-interval rule computed here from the receipt's verified
    intervals: runs are consecutive verified intervals with no gap longer
    than the maximum; lower = most energy in a run of length <= D, over D;
    upper = most energy in a run of length >= D and <= D + two of its
    intervals, over D. Returns (lower, upper or None)."""
    runs, cur = [], []
    for x in intervals:
        ok = x["verdict"] == srv.V_VERIFIED and \
            (x["to_d"] - x["from_d"]) / D_PER_S <= max_gap_s
        if ok and cur and cur[-1]["to_d"] == x["from_d"]:
            cur.append(x)
        else:
            if cur:
                runs.append(cur)
            cur = [x] if ok else []
    if cur:
        runs.append(cur)
    lo, hi = 0.0, None
    for run in runs:
        for i in range(len(run)):
            e = 0
            step = 0.0
            for k in range(i, len(run)):
                e += run[k]["energy_j"]
                length = (run[k]["to_d"] - run[i]["from_d"]) / D_PER_S
                step = max(step, (run[k]["to_d"] - run[k]["from_d"]) /
                           D_PER_S)
                if length <= D:
                    lo = max(lo, e / D)
                if D <= length <= D + 2 * step:
                    hi = e / D if hi is None else max(hi, e / D)
    return lo, hi


# ── The cases ──────────────────────────────────────────────────────────────


class Case01Origin(unittest.TestCase):
    """Case 1: "Valid trainer session, scored from the trainer's own Bicycle
    Power channel: verified. Scored from a different device: unverified.
    The receipt records a matching channel as reported by the scoring side,
    not as proof of origin." (12.2.7 Origin and source; R103.)"""

    def test_own_channel_verified(self):
        r = receipt(ride([rider()], finish=700))
        self.assertTrue(spv(r), r["origin"]["not_scored_power_verified"])
        self.assertTrue(r["windows"])
        self.assertEqual({x["source"] for x in r["windows"]},
                         {"reported source matches"})
        self.assertEqual(r["challenge"][0]["channel"], POWER.to_obj())

    def test_different_device_unverified(self):
        """The declared and scored channel is another meter's; its pages
        reach the scorer through the same relay."""
        def setup(w):
            r = w.riders["A"]
            orig, st = r.step, {"evt": 0, "acc": 0}

            def step():
                orig()
                st["evt"] = (st["evt"] + 1) & 0xFF
                st["acc"] = (st["acc"] + 250) & 0xFFFF
                r.link.on_broadcast(OTHER_METER, ant_pages.encode_power_std(
                    st["evt"], 90, st["acc"], 250))
            r.step = step
        r = receipt(ride([rider(declared=OTHER_METER)], finish=700,
                         setup=setup))
        self.assertFalse(spv(r))
        self.assertTrue(r["windows"])
        self.assertEqual(verdicts(r["windows"]),
                         {srv.V_UNVERIFIED_SOURCE: len(r["windows"])})
        self.assertEqual(r["challenge"][0]["channel"], OTHER_METER.to_obj())


class Case02SprintOrder(unittest.TestCase):
    """Case 2: "Two sprint traces with equal totals (8 s at 400 W then 8 s at
    0 W, and the reverse): distinguished at T <= 8 s; at T = 16 s the receipt
    states its resolution and never claims the order. Detection is required
    in a second fixture: the device rides 0 W then 400 W, the scored stream
    claims the reverse, trainer source, T = 2 s, u = 0.1 s. The first 8 s is
    a mismatch. With u = 4 s the same pair is 'resolution not met'."
    (12.2.7 windows and one alignment; R92 placement u.)"""

    S = 640.0                      # a multiple of 16 s: one T = 16 interval

    def sprint(self, t_code, delay_s=0.05, device_hi_first=False,
               swap=True):
        S = self.S

        def dev(t):
            if not S <= t < S + 16:
                return 250
            first = t < S + 8
            return (400 if first else 0) if device_hi_first else \
                (0 if first else 400)

        def setup(w):
            if swap:
                claim(w.riders["A"], lambda t, x: (
                    (400 - x) if S <= t < S + 16 else x))
        return receipt(ride([rider(power=dev, delay_s=delay_s)], finish=800,
                            setup=setup,
                            policy=srv.RacePolicy(default_t_code=t_code)))

    def test_t16_states_resolution_never_claims_order(self):
        r = self.sprint(3, device_hi_first=True)
        inside = rows_containing(r["windows"], self.S, self.S + 16)
        self.assertTrue(inside)
        self.assertNotIn(srv.V_MISMATCH, verdicts(inside))
        self.assertIn("16", r["detectable_j"]["windows"])

    def first_half(self, r):
        """Windows lying inside the first 8 s of the sprint."""
        return [x for x in r["windows"]
                if t_of_d(x["from_d"]) >= self.S - 0.01 and
                t_of_d(x["to_d"]) <= self.S + 8 + 0.01]

    def test_t8_distinguishes(self):
        """The swap moves 3,200 J into the first 8 s (0 W verified there):
        a mismatch carrying about that excess. The honest run's own
        windows there stay far below it (the honest step artefact of
        test_honest_pair_verified_at_t8_and_t2 is under 200 J), so the
        detection is the swap's, not the artefact's."""
        swap = self.first_half(self.sprint(2))
        honest = self.first_half(self.sprint(2, swap=False))
        self.assertTrue(swap)
        hit = [x for x in swap if x["verdict"] == srv.V_MISMATCH]
        self.assertTrue(hit)
        self.assertGreaterEqual(max(x["excess_j"] for x in hit), 2500)
        self.assertLess(max(x["excess_j"] for x in honest), 500)

    def test_detected_t2_u01(self):
        r = self.sprint(0)
        self.assertLess(r["ready"]["u_us"], 600_000)
        first = [x for x in r["windows"]
                 if t_of_d(x["to_d"]) <= self.S + 8 + 0.01 and
                 t_of_d(x["from_d"]) >= self.S - 0.01]
        self.assertTrue(first)
        self.assertEqual(set(verdicts(first)), {srv.V_MISMATCH})
        # The swap's joules, not the honest step artefact (under 500 J).
        self.assertGreaterEqual(max(x["excess_j"] for x in first), 2500)
        self.assertFalse(spv(r))

    def test_u4_never_verified(self):
        r = self.sprint(0, delay_s=4.0)
        self.assertGreater(r["ready"]["u_us"], 3_000_000)
        rows = rows_in(r["windows"], self.S, self.S + 8)
        self.assertTrue(rows)
        self.assertNotIn(srv.V_VERIFIED, verdicts(rows))
        self.assertFalse(spv(r))

    @unittest.expectedFailure
    def test_u4_resolution_not_met(self):
        """FINDING (case 2, R92): with u = 4 s the design expects 'resolution
        not met' for the pair. The server reports 'mismatch' in the windows
        holding the first 8 s, because the 8 s swap leaves excess at every
        offset u = 4 s allows (fail closed; never verified, see
        test_u4_never_verified). R92's text gives such windows 'resolution
        not met'."""
        r = self.sprint(0, delay_s=4.0)
        rows = rows_in(r["windows"], self.S, self.S + 8)
        self.assertNotIn(srv.V_MISMATCH, verdicts(rows))

    def test_honest_pair_verified_at_t8_and_t2(self):
        """R162 includes the interval beside the zero-watt window."""
        for t_code in (2, 0):
            for hi_first in (True, False):
                r = self.sprint(t_code, device_hi_first=hi_first, swap=False)
                rows = rows_in(r["windows"], self.S - 4, self.S + 20)
                self.assertNotIn(srv.V_MISMATCH, verdicts(rows),
                                 (t_code, hi_first))


class Case03GainBlip(unittest.TestCase):
    """Case 3: "Change a gain, restore it before the next checkpoint, drop
    the notice: the span is marked changed or unknown." (12.1.8 clean
    interval, 12.2.7 a span under an unreported epoch.)"""

    def run_blip(self, drop):
        def setup(w):
            r = w.riders["A"]
            w.at_time(500.5, lambda: r.device.change(r.device_at(),
                                                     left_gain=11000))
            w.at_time(503.5, lambda: r.device.change(r.device_at(),
                                                     left_gain=10000))
        up = {"tamper": drop_up(lambda t, p: 500 <= t < 600 and
                                notice_type(p) == pv.NOTICE_STATE)} \
            if drop else {}
        return receipt(ride([rider(up=up)], finish=900, setup=setup))

    def check(self, r):
        spans = rows_in(r["settings"]["spans"], 500.5, 503.5)
        self.assertTrue(spans, r["settings"])
        self.assertEqual(spans[0]["verdict"], srv.V_SETTINGS)
        hit = rows_in(r["intervals"], 500.5, 503.5)
        self.assertTrue(hit)
        self.assertNotIn(srv.V_VERIFIED, verdicts(hit))
        self.assertFalse(spv(r))

    def test_notice_dropped(self):
        self.check(self.run_blip(drop=True))

    def test_notice_delivered(self):
        self.check(self.run_blip(drop=False))


class Case04Zero(unittest.TestCase):
    """Case 4: "Manual zero offset mid-race, then a clean re-zero before the
    finish: both events flagged, and the span between them marked. The same
    with an automatic zero step above the threshold and no close: still
    flagged, from the checkpoints alone." (12.1.4 vouch bit 3, recoverable;
    12.1.8 epoch rules 2 and 5; R148 for the missing close.)"""

    def test_manual_zero_offset_then_clean_rezero(self):
        def setup(w):
            r = w.riders["A"]

            def zero(bad):
                at = r.device_at()
                r.device.calibrate(at, 3, over_air=False)
                v = r.device.state.vouch
                r.device.change(at, vouch=(v | 0x08) if bad else (v & ~0x08))
            w.at_time(400.3, lambda: zero(True))
            w.at_time(600.3, lambda: zero(False))
        r = receipt(ride([rider()], finish=900, setup=setup))
        spans = r["settings"]["spans"]
        self.assertEqual(len(spans), 1, spans)
        sp = spans[0]
        self.assertEqual(sp["verdict"], srv.V_NOT_VOUCHED)
        # Both events bound the span: it starts at or before the offset zero
        # (the last clean checkpoint) and ends at or after the re-zero,
        # within one interval of each.
        self.assertTrue(400.3 - 16 <= t_of_d(sp["from_d"]) <= 400.3)
        self.assertTrue(600.3 <= t_of_d(sp["to_d"]) <= 600.3 + 16)
        self.assertTrue(r["calibration"]["sessions"][0]["negative_occurred"])
        self.assertTrue(eligible(r))          # about 200 s excluded, < 300 s

    def auto_zero_no_close(self):
        def setup(w):
            r = w.riders["A"]
            w.at_time(400.3, lambda: r.device.dev_norm(r.device_at(), 20))
        down = {"tamper": drop_down(lambda t, p: t >= 899.0)}
        return receipt(ride([rider(down=down)], finish=900, setup=setup,
                            tail=400))

    def test_auto_zero_no_close_fails_closed(self):
        """R148: no signed close, calibration unknown, not eligible."""
        r = self.auto_zero_no_close()
        self.assertFalse(eligible(r))
        self.assertIn("calibration unknown: no signed close",
                      r["eligibility"]["settings"])

    @unittest.expectedFailure
    def test_auto_zero_flagged_from_checkpoints(self):
        """FINDING (case 4; also case 27's 'every transition is on the
        receipt'; 12.1.8 'an interval is clean under epoch e only if both
        ends carry e'). The step bumps the epoch (rule 5) and a statement
        reports the new epoch, positive, so no excluded span is made, and
        the receipt carries no per-epoch transition list: nothing on the
        receipt says a zero step happened. With no close it is not
        flagged."""
        r = self.auto_zero_no_close()
        flagged = rows_in(r["settings"]["spans"], 400.3, 402.0) or \
            "transitions" in r["settings"]
        self.assertTrue(flagged, r["settings"])


class Case05CrankEvents(unittest.TestCase):
    """Case 5: "Crank-event meter through a cadence ramp: verified energy
    equals the time integral, and the event-weighted average visibly
    differs. At a steady 50 rpm and T = 2 s the mismatch rule stays quiet."
    (12.1.8 rule 1, energy apportioned over each update's interval;
    12.2.7 g_rev capped per source.)"""

    def test_cadence_ramp(self):
        def cad(t):
            return 40 if t < 400 else (40 + (t - 400) / 3 if t < 640
                                       else 120)

        def pw(t):
            return 4 * cad(t) if cad(t) < 120 else 500
        revs = revolutions(0.0, 1100.0, cad, pw)
        ev = list(revs)

        def setup(w):
            make_event_driven(w.riders["A"], revs, update_period_s=1.5)
        r = receipt(ride([rider(state=power_meter,
                                equipment=pv.CLASS_POWER_METER)],
                         finish=900, setup=setup))
        self.assertTrue(eligible(r))
        iv = [x for x in r["intervals"]
              if 400 <= t_of_d(x["from_d"]) and t_of_d(x["to_d"]) <= 640]
        self.assertGreater(len(iv), 8)
        a, b = t_of_d(iv[0]["from_d"]), t_of_d(iv[-1]["to_d"])
        verified = sum(x["energy_j"] for x in iv)
        integral = sum(v.watts * max(0.0, min(b, v.end_s) -
                                     max(a, v.end_s - v.dur_s))
                       for v in ev)
        self.assertLessEqual(abs(verified - integral), len(iv) + 1)
        events = [v.watts for v in ev if a < v.end_s <= b]
        event_avg = sum(events) / len(events)
        time_avg = verified / (b - a)
        self.assertGreater(abs(event_avg - time_avg) / time_avg, 0.05)

    def test_steady_50rpm_t2_quiet(self):
        revs = revolutions(0.0, 1000.0, lambda t: 50, lambda t: 250)

        def setup(w):
            make_event_driven(w.riders["A"], revs, update_period_s=1.25)
        r = receipt(ride([rider(state=power_meter,
                                equipment=pv.CLASS_POWER_METER)],
                         finish=700, setup=setup,
                         policy=srv.RacePolicy(default_t_code=0)))
        self.assertTrue(r["windows"])
        self.assertNotIn(srv.V_MISMATCH, verdicts(r["windows"]))
        self.assertTrue(eligible(r))


class Case06LateAndMissingClose(unittest.TestCase):
    """Case 6: "Late delivery and a missing close each produce their verdict.
    The missing close reports energy coverage and calibration eligibility
    separately. With dev_norm drifting gradually across a league limit and
    then no close: flagged from the checkpoints when the limit is wider than
    the model threshold, 'calibration unknown' when it is tighter."

    Ruling R148 overrides the design's eligibility here: a session with no
    verified signed close has calibration "unknown" and the ride is NOT
    eligible, whatever the checkpoints show. So both drift rides are
    ineligible; what differs is that the wider limit is flagged from the
    checkpoints (the out-of-policy dev_norm the fetched statement reports)
    and the tighter one is not. The late deadline is a policy value
    (provisional, 12.5); 30 s is used so a short relay hold crosses it."""

    def no_close(self, **kw):
        """The close command never reaches the device (the rider's relay
        drops every request from just before the finish)."""
        down = {"tamper": drop_down(lambda t, p: t >= 899.0)}
        return receipt(ride([rider(down=down)], finish=900, tail=400, **kw))

    def test_late_delivery(self):
        """The relay holds every relay->server line from 800 s to 1000 s
        (finish 900 s). F5: the finish window opens into that stall, so
        the server does not densify until the relay is heard again (a
        finer T granted into the stall would shorten the index span and
        lose the stalled checkpoints to a re-anchor)."""
        up = {"holds": ((800.0, 1000.0),)}
        r = receipt(ride([rider(up=up)], finish=900, tail=200,
                         policy=srv.RacePolicy(late_deadline_s=30)))
        self.assertIn(srv.V_LATE, verdicts(r["windows"]))
        self.assertTrue(eligible(r))
        self.assertFalse(spv(r))

    def test_missing_close(self):
        r = self.no_close()
        s = r["sessions"][0]
        self.assertEqual(s["closure"], srv.V_NO_CLOSURE)
        ec = r["energy_coverage"][0]
        self.assertFalse(ec["close"])
        self.assertTrue(ec["tail_unverified"])
        self.assertIsNotNone(ec["verified_to_tick"])
        cal = r["calibration"]["sessions"][0]
        self.assertEqual(cal["eligibility"], "unknown")
        self.assertFalse(r["preliminary"])
        # R148: unknown calibration makes the ride not eligible.
        self.assertFalse(eligible(r))
        self.assertIn("no signed close",
                      r["origin"]["not_scored_power_verified"])

    def drift(self, limit, top):
        def setup(w):
            r = w.riders["A"]
            for k, v in enumerate(range(4, top + 1)):
                w.at_time(300.3 + 10 * k,
                          lambda v=v: r.device.dev_norm(r.device_at(), v))
        pol = srv.RacePolicy(settings=srv.SettingsPolicy(
            dev_norm_range=(-limit, limit)))
        return self.no_close(setup=setup, policy=pol)

    def test_drift_wider_limit_flagged_from_checkpoints(self):
        """League limit 10, model threshold 8: the drift bumps the epoch
        (rule 5) before it reaches 10, and the fetched statement names the
        out-of-policy value."""
        r = self.drift(limit=10, top=30)
        flagged = [f for f in r["settings"]["fields"]
                   if f["field"] == "dev_norm"]
        self.assertTrue(flagged, r["settings"])
        self.assertFalse(eligible(r))

    def test_drift_tighter_limit_calibration_unknown(self):
        """League limit 5, model threshold 8: 3 -> 10 crosses the limit
        without a bump, so no statement reports it: calibration unknown."""
        r = self.drift(limit=5, top=10)
        self.assertFalse([f for f in r["settings"]["fields"]
                          if f["field"] == "dev_norm"])
        self.assertEqual(r["calibration"]["sessions"][0]["eligibility"],
                         "unknown")
        self.assertFalse(eligible(r))


class Case07RiderMadeGap(unittest.TestCase):
    """Case 7: "Rider-made gap: checkpoints dropped for 60 s before a
    sprint, with the scored stream claiming the whole gap's energy in the
    last 15 s: 'resolution not met', never verified. The same with a
    withheld set-T request in a window that requires T = 2 s."
    (12.2.7 gaps are under the rider's control; R96; R139.)"""

    def test_dropped_checkpoints(self):
        def setup(w):
            claim(w.riders["A"], lambda t, x: 0 if 600 <= t < 645 else
                  (1000 if 645 <= t < 660 else x))
        up = {"tamper": drop_up(lambda t, p: 600 <= t < 660 and
                                is_checkpoint(p))}
        r = receipt(ride([rider(up=up)], finish=900, setup=setup))
        gap = rows_containing(r["intervals"], 600, 660)
        self.assertEqual(len(gap), 1)
        self.assertEqual(gap[0]["verdict"], srv.V_RESOLUTION)
        rows = rows_in(r["windows"], 600, 660)
        self.assertTrue(rows)
        self.assertNotIn(srv.V_VERIFIED, verdicts(rows))
        self.assertIn(srv.V_RESOLUTION, verdicts(rows))
        self.assertFalse(spv(r))

    def decisive(self, withhold):
        """A 300 s decisive window requiring T = 2 s. With `withhold`, the
        rider's relay drops only the server's set-T request frames
        (SESSION_CTL, sub-op 2: the sub-op is in the clear, 12.3.3);
        keepalives, fetches and the close still pass, so the session lives
        on at the default T = 16 s."""
        race = srv.RaceConfig("race-1", unix_at_zero=sim.UNIX_AT_ZERO - 1000,
                              decisive=[(server_us_at(600), server_us_at(900),
                                         0)])
        down = ({"tamper": drop_down(lambda t, f: is_set_t(f))}
                if withhold else {})
        return receipt(ride([rider(down=down)], finish=1100, race=race))

    def test_withheld_set_t(self):
        r = self.decisive(withhold=True)
        self.assertEqual([(s["ended"], s["closure"]) for s in r["sessions"]],
                         [("released", "closed")])
        self.assertEqual(len(r["decisive"]), 1)
        d = r["decisive"][0]
        self.assertEqual(d["verdict"], srv.V_RESOLUTION)
        self.assertTrue(any(str(c).startswith("required T not in effect")
                            for c in d["cause"]), d["cause"])
        self.assertFalse(spv(r))

    def test_delivered_set_t_control(self):
        """Control: the same 300 s decisive window with the set T delivered
        is judged at T = 2 s (R147: a 300 s window at a short required T
        can verify)."""
        r = self.decisive(withhold=False)
        self.assertEqual(r["decisive"][0]["verdict"], srv.V_VERIFIED,
                         r["decisive"][0].get("cause"))


class Case08ShortBurst(unittest.TestCase):
    """Case 8: "Short burst: a 10 % inflation of one 15 s, 800 W sprint
    inside an otherwise honest hour is reported as a mismatch in its short
    windows with its joules. Under the reference competition policy the
    outcome is 'effort not verified' and eligibility is unchanged."
    (12.2.7 eligibility, sustained excess and the set-aside; worked check
    'Case 8'.)"""

    A, B = 1000.0, 1015.0

    def burst(self, t_code, finish):
        def setup(w):
            claim(w.riders["A"], lambda t, x: x * 1.1
                  if self.A <= t < self.B else x)

        def pw(t):
            return 800 if self.A <= t < self.B else 250
        return receipt(ride([rider(power=pw)], finish=finish, setup=setup,
                            policy=srv.RacePolicy(default_t_code=t_code)))

    def test_hour_effort_not_verified_eligible(self):
        r = self.burst(3, GUN_S + 3600)
        self.assertTrue(eligible(r), r["eligibility"])
        bad = [x for x in rows_in(r["windows"], self.A, self.B)
               if x["verdict"] != srv.V_VERIFIED]
        self.assertTrue(bad)
        for x in bad:
            self.assertEqual(x["consequence"], "effort not verified")
        self.assertTrue(any(900 <= x["excess_j"] <= 1500 for x in bad))
        self.assertFalse(spv(r))

    def test_short_windows_say_mismatch(self):
        """With accumulated scoring, the fresh inflated windows mismatch."""
        r = self.burst(0, GUN_S + 1260)
        short = [x for x in rows_in(r["windows"], self.A, self.B)
                 if x["length"] != "ride" and x["length"] <= 16 and
                 x["excess_j"] > x["allowance_j"]]
        self.assertTrue(short)
        self.assertEqual(set(verdicts(short)), {srv.V_MISMATCH})


class Case09HonestLoss(unittest.TestCase):
    """Case 9: "Honest loss: an honest hour with 5-8 % scattered dropouts
    and hold-last-value on the scored side stays verified. The same hour
    with one 2 s dropout across a step from 800 W to 250 W gets 'held-value
    over-credit' with its joules for that window, never 'mismatch' and never
    'verified'." ('Stays verified' is read as scored power verified, R95.)"""

    LOSS = ((1, 0.05), (2, 0.065), (3, 0.08))

    def honest(self, seed, p):
        return receipt(ride([rider(loss=sim.Loss(seed=seed, scattered=p))],
                            finish=GUN_S + 3600, seed=seed))

    def test_scattered_loss_stays_eligible(self):
        for seed, p in self.LOSS:
            r = self.honest(seed, p)
            self.assertTrue(eligible(r), (seed, p, r["eligibility"]))
            self.assertNotIn(srv.V_MISMATCH, verdicts(r["windows"]))

    def test_scattered_loss_stays_verified(self):
        for seed, p in self.LOSS:
            r = self.honest(seed, p)
            self.assertTrue(spv(r), (seed, p,
                                     r["origin"]["not_scored_power_verified"]))

    def test_one_lost_checkpoint_before_the_line(self):
        """R161 keeps a single lost checkpoint within the finish bound."""
        lost = []

        def omit(t, p):
            if 892.0 <= t < 896.0 and is_checkpoint(p):
                lost.append(t)
                return True
            return False

        up = {"tamper": drop_up(omit)}
        r = receipt(ride([rider(up=up)], finish=896.0))
        self.assertEqual(len(lost), 1)
        self.assertTrue(eligible(r))
        self.assertTrue(spv(r), [(b["line"], b["verdict"], b.get("cause"),
                                  b["seconds"]) for b in r["boundaries"]])

    def test_dropout_across_step_is_held(self):
        def pw(t):
            return 800 if 900 <= t < 1000 else 250
        r = receipt(ride([rider(power=pw, method="instantaneous", loss=sim.Loss(
            seed=3, scattered=0.06, clusters=((1000.0, 2.0, 1.0),)))],
            finish=GUN_S + 3600))
        self.assertTrue(eligible(r))
        over = rows_in(r["windows"], 1000.0, 1002.0)
        self.assertNotIn(srv.V_MISMATCH, verdicts(over))
        short = [x for x in rows_containing(r["windows"], 1000.0, 1002.0)
                 if x["length"] == 16]
        self.assertTrue(short)
        for x in short:
            self.assertEqual(x["verdict"], srv.V_HELD)
            self.assertTrue(800 <= x["excess_j"] <= 1400, x["excess_j"])
            self.assertEqual(x["consequence"], "effort not verified")


class Case10UnderScored(unittest.TestCase):
    """Case 10: "Scored below verified is reported as under-scored, not as a
    mismatch." (12.2.7 Under-scored.)"""

    def test_under_scored(self):
        def setup(w):
            claim(w.riders["A"], lambda t, x: x * 0.8
                  if 600 <= t < 900 else x)
        r = receipt(ride([rider()], finish=GUN_S + 1200, setup=setup))
        v = verdicts(r["windows"])
        self.assertIn(srv.V_UNDER, v)
        self.assertNotIn(srv.V_MISMATCH, v)
        self.assertTrue(eligible(r))
        self.assertTrue(spv(r))
        self.assertGreater(r["origin"]["under_scored_j"], 0)


class Case11OriginGate(unittest.TestCase):
    """Case 11: "Origin gate: a stream declared as a hosted client
    recording, as aggregates, or as unknown is refused with that reason;
    anything obtained through the rider is refused in competition mode.
    Only the reference live scoring feed is scored. A stream that labels
    itself the reference feed but arrives on a rider-side input is
    refused." (12.2.7, 12.4.4: origin is the input's configuration.)"""

    def feed(self, obtained, produced, demo=False):
        inp = srv.FeedInput("feed-A", obtained_from=obtained,
                            produced_as=produced)
        if demo:
            return receipt(ride([rider(feed=inp,
                                       identity=sim.dev_identity())],
                                finish=500, trust=sim.demo_context()))
        return receipt(ride([rider(feed=inp)], finish=500))

    def test_reference_live_feed_scored(self):
        r = self.feed(srv.OBTAINED_PLATFORM, srv.PRODUCED_LIVE)
        self.assertTrue(r["origin"]["accepted"])
        self.assertTrue(spv(r))

    def test_other_production_methods_refused_by_name(self):
        for produced in (srv.PRODUCED_RECORDING, srv.PRODUCED_AGGREGATES,
                         srv.PRODUCED_UNKNOWN, srv.PRODUCED_EXPORT):
            r = self.feed(srv.OBTAINED_PLATFORM, produced)
            self.assertFalse(r["origin"]["accepted"], produced)
            self.assertIn(produced, r["origin"]["refused"])
            self.assertFalse(r["windows"])
            self.assertFalse(spv(r))
            self.assertFalse(eligible(r))

    def test_rider_side_input_refused(self):
        for demo in (False, True):
            r = self.feed(srv.OBTAINED_RIDER, srv.PRODUCED_LIVE, demo=demo)
            self.assertFalse(r["origin"]["accepted"], demo)
            self.assertIn("rider-side", r["origin"]["refused"])
            self.assertFalse(spv(r))


class Case13DemoKeyAndRevocation(unittest.TestCase):
    """Case 13: "Demo key rejected in competition mode under every claimed
    manufacturer and assurance level. Second fixture: a race before the
    revocation's effective time stays valid, one after is rejected, and
    stale revocation data follows the policy." (12.1.3 rule 6, 12.1.12,
    12.2.9: revocations judged on race time, per interval.)"""

    def demo_identity(self, mfr, assurance):
        """The published development device key, certified by the published
        development batch key, claiming `mfr` and `assurance`."""
        batch_d = g1.vector_key("batch")
        dev_d = g1.vector_key("device")
        cert = pv.Certificate(
            assurance=assurance,
            issuer_key_id=pv.key_id(pv.compressed_of(batch_d)),
            manufacturer_id=mfr, model=0x0102, hw_revision=3,
            profiles=0b011, serial=7, issue_date=g1.ISSUE_DAY,
            equipment_type=pv.CLASS_TRAINER,
            public_key=pv.compressed_of(dev_d)).signed_by(batch_d)
        return model.DeviceIdentity(dev_d, cert, g1.SERVING, g1.SIBLING,
                                    g1.FIRMWARE, 12)

    def assert_rejected(self, r):
        self.assertFalse(eligible(r))
        self.assertFalse(spv(r))
        self.assertTrue(r["eligibility"]["chain"])

    def test_demo_key_rejected_every_claim(self):
        claims = [(m, a) for m in (255, pki().mfr, 1)
                  for a in range(pv.ASSURANCE_MAX + 1)]
        specs = [rider("E%d" % i, identity=self.demo_identity(m, a))
                 for i, (m, a) in enumerate(claims)]
        w = ride(specs, finish=400)
        for i, c in enumerate(claims):
            with self.subTest(claim=c):
                self.assert_rejected(receipt(w, "E%d" % i))

    def test_published_device_key_under_a_real_chain_rejected(self):
        ident = pki().device(device_d=g1.vector_key("device"))
        self.assert_rejected(receipt(ride([rider(identity=ident)],
                                          finish=400)))

    def test_demo_root_cannot_be_pinned_in_competition(self):
        root = pv.compressed_of(g1.vector_key("root"))
        pin = sim.trust.RootPin(255, root, 0, 0xFFFFFFFF, True, "demo")
        policy = sim.trust.Policy("demo-in-comp", "1", (pin,))
        with self.assertRaises(sim.trust.TrustConfigError):
            sim.trust.TrustContext(sim.trust.MODE_COMPETITION, policy=policy)

    def revoked_race(self, effective_s, min_sequence=1, revoke=True):
        P = sim.make_pki(min_sequence=min_sequence)
        ident = P.device()
        rev = [(pv.REVOKE_FINGERPRINT, sim.UNIX_AT_ZERO + int(effective_s),
                pv.key_fingerprint(ident.certificate.public_key))] \
            if revoke else []
        return receipt(ride([rider(identity=ident)], finish=900,
                            trust=P.context(revoke=rev)))

    def test_race_before_effective_time_valid(self):
        r = self.revoked_race(100_000)
        self.assertTrue(eligible(r), r["eligibility"])
        self.assertTrue(spv(r))

    def test_race_after_effective_time_rejected(self):
        r = self.revoked_race(60)
        self.assertIn("revoked", r["eligibility"]["chain"])
        self.assertEqual(set(verdicts(r["windows"])), {srv.V_REVOKED})
        self.assertFalse(eligible(r))

    def test_revoked_mid_race_per_interval(self):
        r = self.revoked_race(500)
        before = [x for x in r["intervals"] if t_of_d(x["to_d"]) < 495]
        after = [x for x in r["intervals"] if t_of_d(x["from_d"]) > 505]
        self.assertEqual(set(verdicts(before)), {srv.V_VERIFIED})
        self.assertEqual(set(verdicts(after)), {srv.V_REVOKED})
        self.assertFalse(eligible(r))

    def test_stale_revocation_data(self):
        """Competition policy needs sequence 2 and holds only 1: stale data
        is never eligible (competition cannot downgrade it to a report)."""
        r = self.revoked_race(100_000, min_sequence=2)
        self.assertIn(sim.trust.E_STALE, r["eligibility"]["chain"])
        self.assertFalse(eligible(r))


class Case15DelayingRelay(unittest.TestCase):
    """Case 15: "Delaying relay: every frame held 3 s in both directions.
    Energy stays verified; u grows to about 3 s and decisive windows become
    'resolution not met'. The mapping never shifts." (12.2.5: a relay that
    delays either direction widens the interval, it cannot move it; R92
    makes every window with placement u above the bound 'resolution not
    met', not only decisive ones; R139/R147: the decisive window here
    requires T = 4 s and is 300 s long, so it can verify at a short
    delay.)"""

    def delayed(self, delay_s):
        race = srv.RaceConfig("race-1", unix_at_zero=sim.UNIX_AT_ZERO - 1000,
                              decisive=[(server_us_at(600), server_us_at(900),
                                         1)])
        w = ride([rider(delay_s=delay_s,
                        loss=sim.Loss(seed=4, scattered=0.05))],
                 finish=1100, race=race)
        return w, receipt(w)

    def check_mapping(self, r, rider_):
        """Every interval's placement is centred on the true server time of
        its device tick (no clock error: device time = world time)."""
        for x in r["intervals"]:
            truth = server_us_at(t_of_d(x["from_d"]))
            self.assertLess(abs(x["t0_us"] - truth), 500_000, x)
        # Energy exact: every interval equals the device's own accumulator,
        # except the last, which ends at the close: a close latches the
        # energy measured by its acceptance, at most one update behind.
        for x in r["intervals"][:-1]:
            self.assertEqual(x["energy_j"], device_energy(
                rider_, x["from_d"], x["to_d"]), x)
        last = r["intervals"][-1]
        self.assertLessEqual(device_energy(rider_, last["from_d"],
                                           last["to_d"]) - last["energy_j"],
                             250)

    def test_short_delay_control(self):
        w, r = self.delayed(0.02)
        self.assertLess(r["ready"]["u_us"], 600_000)
        self.assertEqual(r["decisive"][0]["verdict"], srv.V_VERIFIED)
        self.check_mapping(r, w.riders["A"])

    def test_three_second_relay(self):
        w, r = self.delayed(3.0)
        # u grows to about the 3 s hold, no further.
        self.assertGreater(r["ready"]["u_us"], 2_500_000)
        self.assertLess(r["ready"]["u_us"], 3_600_000)
        self.assertEqual(set(verdicts(r["intervals"])), {srv.V_VERIFIED})
        self.assertEqual(r["decisive"][0]["verdict"], srv.V_RESOLUTION)
        self.assertIn("placement u", r["decisive"][0]["cause"])
        self.assertNotIn(srv.V_VERIFIED, verdicts(r["windows"]))
        self.check_mapping(r, w.riders["A"])


class Case16OneKeyTwoEntrants(unittest.TestCase):
    """Case 16: "One device key, two entrants in overlapping race time,
    whether through one certificate or a superseded and a reissued one:
    both flagged. Two sessions for one entrant, including the trainer's
    sibling FE-C and Bicycle Power channels: accepted." (12.2.9; R93, R111,
    R103: the one-key flag is also ineligible.)

    The simulator gives a rider one channel, so 'two sessions for one
    entrant' is both session slots on that channel; two sessions across the
    sibling FE-C and Bicycle Power channels of one trainer is not modelled
    (noted in the package report)."""

    def same_certificate(self):
        d = pv.p256.generate_private_key()
        return ride([rider("A", identity=pki().device(device_d=d, serial=1)),
                     rider("B", identity=pki().device(device_d=d, serial=1))],
                    finish=700)

    def reissued(self):
        """The design's reissued-certificate fixture: the same device key
        certified again under a new batch, the old batch revoked (kind 3,
        batch key id). A superseded certificate (old batch) serves entrant
        A and the reissued one (new batch) entrant B. The revocation takes
        effect mid-race at 400 s, so the old certificate still serves race
        time before it (a batch revoked before the race refuses A's session
        outright, which leaves nothing to flag)."""
        P = sim.make_pki(min_sequence=1)
        d = pv.p256.generate_private_key()
        nb_d = pv.p256.generate_private_key()
        new_batch = pv.Certificate(
            assurance=0, issuer_key_id=pv.key_id(pv.compressed_of(P.root_d)),
            manufacturer_id=P.mfr, model=0, hw_revision=0, profiles=0b011,
            serial=3, issue_date=g1.ISSUE_DAY, equipment_type=0,
            public_key=pv.compressed_of(nb_d), batch=True).signed_by(P.root_d)
        cert = pv.Certificate(
            assurance=0, issuer_key_id=pv.key_id(new_batch.public_key),
            manufacturer_id=P.mfr, model=0x0102, hw_revision=3,
            profiles=0b011, serial=1, issue_date=g1.ISSUE_DAY + 1,
            equipment_type=pv.CLASS_TRAINER,
            public_key=pv.compressed_of(d)).signed_by(nb_d)
        old = P.device(device_d=d, serial=1)
        new = model.DeviceIdentity(d, cert, g1.SERVING, g1.SIBLING,
                                   g1.FIRMWARE, 12)
        ctx = sim.trust.TrustContext(
            sim.trust.MODE_COMPETITION, policy=P.policy,
            extra_batches=(P.batch, new_batch), now=sim.UNIX_AT_ZERO)
        lst = pv.RevocationList(
            P.mfr, 1, sim.UNIX_AT_ZERO, pv.key_id(pv.compressed_of(P.root_d)),
            (pv.RevocationEntry(pv.REVOKE_BATCH_KEY_ID,
                                sim.UNIX_AT_ZERO + 400,
                                pv.key_id(P.batch.public_key) + bytes(24)),)
        ).signed_by(P.root_d)
        ctx.apply_revocations([lst.encode()], now=sim.UNIX_AT_ZERO)
        return ride([rider("A", identity=old), rider("B", identity=new)],
                    finish=700, trust=ctx)

    def check_both_flagged(self, w):
        for eid, other in (("A", "B"), ("B", "A")):
            r = receipt(w, eid)
            self.assertEqual([f["entrant"] for f in r["flags"]["one_key"]],
                             [other])
            self.assertFalse(eligible(r))
            self.assertFalse(spv(r))

    def test_one_certificate(self):
        self.check_both_flagged(self.same_certificate())

    def test_superseded_and_reissued(self):
        w = self.reissued()
        self.check_both_flagged(w)
        self.assertIn("revoked", receipt(w, "A")["eligibility"]["chain"])
        self.assertNotIn("revoked", receipt(w, "B")["eligibility"]["chain"])

    def test_two_sessions_one_entrant_accepted(self):
        r = receipt(ride([rider()], finish=700, tail=150,
                         policy=srv.RacePolicy(sessions_per_entrant=2)))
        self.assertEqual(len(r["sessions"]), 2)
        self.assertEqual(r["flags"]["one_key"], [])
        self.assertTrue(eligible(r))


class Case17StickyWatts(unittest.TestCase):
    """Case 17: "Sticky watts: a crank-event meter, 1 s surges at 800 W each
    followed by 3 s of coasting, with the scorer holding the last value
    through each coast. Verified energy credits the surges only, and every
    window reports held-value over-credit." (12.2.7 worked check 'Case 17':
    ineligible.) The reference scorer holds at most 2 s and then scores
    0 W (12.4.4), so it holds 2 s of each 3 s coast."""

    def test_sticky_watts(self):
        revs, t = [], 200.0
        while t < 1000:
            revs.append(Rev(t + 1.0, 1.0, 800, 60))
            t += 4.0
        n = sum(1 for v in revs if v.end_s <= 900 + TAIL_S)

        def setup(w):
            make_event_driven(w.riders["A"], revs, update_period_s=2.0)
        w = ride([rider(state=power_meter, equipment=pv.CLASS_POWER_METER)],
                 finish=900, setup=setup,
                 policy=srv.RacePolicy(default_t_code=0))
        r = receipt(w)
        # The device credits the surges and nothing in the coasts.
        total = sum(x["energy_j"] for x in r["intervals"])
        surges = sum(800 for v in revs
                     if r["intervals"][0]["from_d"] / 64 < v.end_s <=
                     r["intervals"][-1]["to_d"] / 64)
        self.assertLessEqual(abs(total - surges), 800, (total, surges, n))
        race = [x for x in r["windows"] if x["length"] != "ride" and
                x["length"] >= 4 and t_of_d(x["from_d"]) >= 204.0]
        self.assertTrue(race)
        self.assertEqual(set(verdicts(race)), {srv.V_HELD})
        self.assertFalse(eligible(r))
        self.assertTrue(any("sustained excess" in e
                            for e in r["eligibility"]["energy"]))


class Case18EarlyExit(unittest.TestCase):
    """Case 18: "Early exit: the rider disconnects 5 s after the line at
    T = 2 s. The echo and the final page bound the finish; the receipt
    reports no signed close and the calibration eligibility that follows
    from it." R148 sets what follows: calibration 'unknown', not eligible,
    and the receipt stays preliminary until the device-hold bound (R148 (c),
    (e); R157 evaluates it with no connection)."""

    def exit_ride(self, tail):
        def setup(w):
            w.at_time(905.0, w.riders["A"].disconnect)
        return receipt(ride([rider()], finish=900, tail=tail, setup=setup,
                            policy=srv.RacePolicy(default_t_code=0)))

    def test_finish_bounded_no_signed_close(self):
        r = self.exit_ride(500)
        self.assertEqual(r["finish"]["bounded_by"], "final")
        self.assertEqual(r["finish"]["finish"], "verified")
        self.assertIn("no signed close",
                      r["origin"]["not_scored_power_verified"])
        self.assertEqual(r["calibration"]["sessions"][0]["eligibility"],
                         "unknown")
        self.assertFalse(eligible(r))
        self.assertFalse(r["preliminary"])

    def test_preliminary_while_close_due(self):
        r = self.exit_ride(30)
        self.assertTrue(r["preliminary"])
        self.assertFalse(spv(r))


class Case19GainBeforeRace(unittest.TestCase):
    """Case 19 (milestone 1 exit criterion): "Signed gain 11000 (1.10x) set
    before pairing, test policy permitting 9800 to 10200, scored and
    authenticated energy identical for the whole ride. No notice, no epoch
    change. The receipt reports energy agrees, settings ineligible, naming
    the gain and its value. Controls: the same ride at unity passes; the
    same ride with a required gain marked unavailable is ineligible for
    that reason; the same with source 'trainer internal modelled' under a
    policy that requires measured power is ineligible." (12.2.4, 12.2.7.)"""

    POLICY = srv.RacePolicy(settings=srv.SettingsPolicy(
        gain_range=(9800, 10200), sources=((pv.CLASS_TRAINER, (1,)),),
        required=("left_gain",)))

    def run_state(self, st):
        return receipt(ride([rider(state=lambda: st)], finish=700,
                            policy=self.POLICY))

    def test_gain_wrong_before_race(self):
        r = self.run_state(trainer(left_gain=11000))
        self.assertEqual(set(verdicts(r["windows"])), {srv.V_VERIFIED})
        self.assertFalse(r["settings"]["spans"])
        self.assertEqual(r["eligibility"]["settings"],
                         ["energy agrees, settings ineligible"])
        self.assertEqual([(f["field"], f["value"])
                          for f in r["settings"]["fields"]],
                         [("left_gain", 11000)])
        self.assertFalse(eligible(r))
        self.assertFalse(spv(r))

    def test_unity_passes(self):
        r = self.run_state(trainer())
        self.assertTrue(eligible(r))
        self.assertTrue(spv(r))

    def test_required_gain_unavailable(self):
        r = self.run_state(trainer(left_gain=pv.GAIN_UNAVAILABLE,
                                   field_status=(2, 2, 2, 0)))
        self.assertEqual([(f["field"], f["value"])
                          for f in r["settings"]["fields"]],
                         [("left_gain", "unavailable")])
        self.assertFalse(eligible(r))

    def test_modelled_source_refused(self):
        r = self.run_state(trainer(source=2))
        self.assertEqual([(f["field"], f["value"])
                          for f in r["settings"]["fields"]],
                         [("source", 2)])
        self.assertFalse(eligible(r))


class Case20HeldFlagFlipped(unittest.TestCase):
    """Case 20: "Held flag flipped. One trace with a 2 s over-credit beyond
    the allowance, run twice with only the client's fresh-or-held marks
    changed. The verdict names differ (held-value over-credit, mismatch);
    the eligibility consequence under the reference competition policy is
    identical." (12.2.7 held values: the mark never decides standing.)"""

    def run_marks(self, flip):
        def pw(t):
            return 800 if 900 <= t < 1000 else 250

        def setup(w):
            if flip:
                flip_marks(w, "A", 1000.0, 1003.0, to_fresh=True)
        return receipt(ride([rider(power=pw, method="instantaneous", loss=sim.Loss(
            seed=3, clusters=((1000.0, 2.0, 1.0),)))], finish=1500,
            setup=setup))

    def test_flag_flipped(self):
        held, fresh = self.run_marks(False), self.run_marks(True)

        def w16(r):
            return [x for x in rows_containing(r["windows"], 1000.0, 1002.0)
                    if x["length"] == 16]
        a, b = w16(held), w16(fresh)
        self.assertTrue(a)
        self.assertEqual(len(a), len(b))
        for x, y in zip(a, b):
            self.assertEqual(x["verdict"], srv.V_HELD)
            self.assertEqual(y["verdict"], srv.V_MISMATCH)
            self.assertAlmostEqual(x["excess_j"], y["excess_j"], delta=1)
            self.assertEqual(x["consequence"], y["consequence"])
        self.assertEqual(eligible(held), eligible(fresh))
        self.assertEqual(held["eligibility"]["energy"],
                         fresh["eligibility"]["energy"])


class Case21PowerCurve(unittest.TestCase):
    """Case 21: "Verified power curve. A ride with a known 15 s effort at
    800 W inside 250 W: the receipt's 15 s range contains 800 W, and its
    width matches the two-interval rule at T = 2 s and at T = 16 s. A gap
    above the maximum inside the effort removes it from the curve, and the
    receipt says a span was excluded. No scored stream is supplied to this
    case." (12.2.8.)

    At T = 16 s, 12.2.8 also says 'a duration shorter than the checkpoint
    interval is not reported'; the design asks for the 15 s range at
    T = 16 s. The server reports it (from the shorter intervals around
    statements), so the design's reading is what is tested here; the
    disagreement is noted in the package report."""

    def effort(self, t_code, gap=False):
        def pw(t):
            return 800 if 600 <= t < 615 else 250
        up = {"tamper": drop_up(lambda t, p: 560 <= t < 660 and
                                is_checkpoint(p))} if gap else {}
        return receipt(ride([rider(power=pw, up=up)], finish=900,
                            setup=no_feed,
                            policy=srv.RacePolicy(default_t_code=t_code)))

    def test_t2_contains_effort_and_matches_rule(self):
        r = self.effort(0)
        self.assertFalse(r["origin"]["accepted"])     # no scored stream
        lo, hi = r["power_curve"]["curve"]["15"]
        self.assertLessEqual(lo, 800)
        self.assertGreaterEqual(hi, 800)
        elo, ehi = curve_bounds(r["intervals"], 15)
        self.assertAlmostEqual(lo, elo, delta=0.2)
        self.assertAlmostEqual(hi, ehi, delta=0.2)
        self.assertFalse(r["power_curve"]["span_excluded"])

    def test_t16_contains_effort(self):
        r = self.effort(3)
        lo, hi = r["power_curve"]["curve"]["15"]
        self.assertLessEqual(lo, 800)
        self.assertGreaterEqual(hi, 800)
        elo, ehi = curve_bounds(r["intervals"], 15)
        self.assertAlmostEqual(lo, elo, delta=0.2)
        self.assertAlmostEqual(hi, ehi, delta=0.2)

    def test_gap_removes_effort(self):
        r = self.effort(0, gap=True)
        self.assertTrue(r["power_curve"]["span_excluded"])
        lo, hi = r["power_curve"]["curve"]["15"]
        self.assertLess(hi, 800)


class Case22SustainedInflation(unittest.TestCase):
    """Case 22 (milestone 1 exit criterion): "A 5 % inflation held for 5 min
    at 250 W (3,750 J against an allowance near 1,500 J), and the same for a
    whole ride: mismatch at or above the eligibility threshold, ineligible.
    The same 5 % held for 60 s only: 'effort not verified', eligibility
    unchanged." (12.2.7 worked check 'Case 22'; R90: no boundary gap from
    an intermediate line, none here.)"""

    def inflate(self, a, b, finish=GUN_S + 1800):
        def setup(w):
            claim(w.riders["A"], lambda t, x: x * 1.05 if a <= t < b else x)
        return receipt(ride([rider()], finish=finish, setup=setup))

    def test_five_minutes_ineligible(self):
        r = self.inflate(600, 900)
        self.assertFalse(eligible(r))
        self.assertTrue(any("sustained excess" in e
                            for e in r["eligibility"]["energy"]))
        long_ = [x for x in r["windows"] if x["length"] in (300, 1200, "ride")
                 and x["verdict"] in (srv.V_MISMATCH, srv.V_HELD)]
        self.assertTrue(long_)

    def test_whole_ride_ineligible(self):
        r = self.inflate(0, 10_000)
        self.assertFalse(eligible(r))
        self.assertTrue(any("sustained excess" in e
                            for e in r["eligibility"]["energy"]))

    def test_sixty_seconds_effort_not_verified(self):
        r = self.inflate(600, 660)
        self.assertTrue(eligible(r), r["eligibility"])
        bad = [x for x in rows_in(r["windows"], 600, 660)
               if x["verdict"] != srv.V_VERIFIED]
        self.assertTrue(bad)
        self.assertEqual({x["consequence"] for x in bad},
                         {"effort not verified"})


class Case12Deferred(unittest.TestCase):
    """Case 12 (deferred with the file and aggregate verdicts, owner): "an
    honest hosted recording earns 'activity recording agrees with device'
    and never 'scored power verified'; the file with +10 % power is a
    mismatch; a best-15 s aggregate above what the trace allows is
    flagged." Not in Milestone 1 (plan: '12 and 14 stay deferred'). Case 11
    covers what M1 does with such streams: it refuses them by name."""

    @unittest.skip("case 12 deferred by the owner (file and aggregate "
                   "verdicts come after Milestone 1)")
    def test_deferred(self):
        pass


class Case14Deferred(unittest.TestCase):
    """Case 14 (out of Milestone 1, owner, twelfth round; kept as the design
    for the later sprint-placement phase): the finish-line sprint."""

    @unittest.skip("case 14 is out of Milestone 1 (owner, twelfth round)")
    def test_deferred(self):
        pass


class Case23SchedulePosition(unittest.TestCase):
    """Case 23: "Schedule position, zero loss. An FE-C trainer steps from
    800 W to 250 W at each of the five positions in the transmit group,
    with 1 Hz commands and verification active, and no packet lost. The
    scorer holds instantaneous watts. No run loses eligibility, and the
    receipt's event term equals the measured longest update gap (expected
    1.25 s). Repeated with the scorer using accumulated power, and on
    Bicycle Power." (12.3.11 FE-C group, 12.3.12 Bicycle Power, 12.2.7
    g_sched by the session's channel type and the scorer's method.)

    The event term is read back from each window as (allowance - f x
    verified) / P_event. R160 uses the observed 1.25 s page gap for
    both methods."""

    def position(self, pos, method="instantaneous", carriage="fec"):
        step_t = 600.0 + pos * 0.25
        box = {}

        def pw(t):
            return 800 if 500 <= t < step_t else 250

        def setup(w):
            r = w.riders["A"]
            box["pages"] = make_fec_scheduled(r) if carriage == "fec" else \
                make_power_scheduled(r)
        r = receipt(ride([rider(carriage=carriage, power=pw, method=method,
                                loss=sim.Loss(seed=1))],
                         gun=300, finish=900, setup=setup))
        p = box["pages"]
        gap = max(b - a for a, b in zip(p, p[1:]))
        f = srv.RacePolicy().tolerance_fraction
        terms = {round((x["allowance_j"] - f * x["verified_j"]) /
                       x["p_event_w"], 2)
                 for x in r["windows"] if x["p_event_w"] > 0}
        return r, gap, terms

    def test_fec_instantaneous_every_position(self):
        for pos in range(5):
            with self.subTest(position=pos):
                r, gap, terms = self.position(pos)
                self.assertTrue(eligible(r), r["eligibility"])
                self.assertAlmostEqual(gap, 1.25, delta=0.01)
                self.assertEqual(terms, {round(gap, 2)})

    def test_fec_accumulated_every_position(self):
        for pos in range(5):
            with self.subTest(position=pos):
                r, gap, terms = self.position(pos, method="accumulated")
                self.assertTrue(eligible(r), r["eligibility"])
                self.assertAlmostEqual(gap, 1.25, delta=0.01)
                self.assertEqual(terms, {round(gap, 2)})

    def test_bicycle_power(self):
        for method in ("instantaneous", "accumulated"):
            with self.subTest(method=method):
                r, gap, terms = self.position(1, method=method,
                                              carriage="0x0B")
                self.assertTrue(eligible(r), r["eligibility"])
                self.assertAlmostEqual(gap, 0.75, delta=0.01)
                self.assertEqual(terms, {0.75})


class Case24HonestRideGate(unittest.TestCase):
    """Case 24 (milestone 1 exit criterion): "A corpus of honest rides
    (reference: at least 20 ride-hours across trainer and crank-event
    sources, steady and interval efforts) under three loss models: scattered
    5 to 8 %, clustered loss at channel crossings as ADR 0024 measured it,
    and clustered loss placed on a sprint end and on a coast. Reported: the
    fraction of rides that lose eligibility (reference target: none), and
    the count of 'effort not verified' windows per hour. The same corpus
    with the threshold lowered to 60 s is run and reported, to show what a
    lower threshold would cost. Also reported: how many honest rides exceed
    the coverage cap or the excluded-span cap."

    Corpus: 54 seeded 70-minute races (63 ride-hours; CI runs the 18-ride
    subset SEEDS18, one per combination, and release.yml all 54), three
    for each
    combination of source (time-synchronous trainer on 0x0B, FE-C trainer
    on the five-message group with 1 Hz commands, crank-event power meter),
    loss model (the three above, scattered at a seeded 5-8 % and 5 % under
    the clustered models) and effort kind (steady, intervals with sprints
    and coasts); relay delays 20-250 ms each way with jitter; one and two
    session slots, judged after a 400 s tail. The gate (R158): every ride
    eligible at the 300 s and 60 s thresholds, and at least
    MIN_CORPUS_SPV_FRACTION (80 %) of the rides scored power verified at
    each. The two on-air hours are hardware (phase C, package 7b)."""

    results = None

    @classmethod
    def corpus(cls):
        if cls.results is None:
            cls.results = run_corpus(corpus_seeds())
        return cls.results

    def test_corpus_covers_the_design(self):
        res = self.corpus()
        self.assertGreaterEqual(len(res) * CORPUS_RACE_S / 3600, 20)
        every = {(a, b, c) for a in CORPUS_SOURCES for b in CORPUS_LOSSES
                 for c in CORPUS_KINDS}
        self.assertEqual(len(every), 18)
        self.assertEqual(collections.Counter(
            (o["source"], o["loss"], o["kind"]) for o in res),
            {combo: len(res) // 18 for combo in every})
        self.assertEqual({(o["source"], o["slots"]) for o in res},
                         {(a, n) for a in CORPUS_SOURCES for n in (1, 2)})
        self.assertTrue(all(0.05 <= o["scattered"] <= 0.08 for o in res))

    def test_no_honest_ride_loses_eligibility(self):
        res = self.corpus()
        report(res)
        for threshold in (300, 60):
            with self.subTest(threshold=threshold):
                lost = [(o["seed"], o[threshold]["reasons"]) for o in res
                        if not o[threshold]["eligible"]]
                self.assertEqual(lost, [])
                verified = sum(o[threshold]["spv"] for o in res)
                self.assertGreaterEqual(verified / len(res),
                                        MIN_CORPUS_SPV_FRACTION)

    def test_crank_holds_fit_the_hourly_cap(self):
        """R164, R170: the honest crank rides' forgiven over-credit (1a's
        measure) stays under 2 kJ per race hour, so their held windows do
        not cost SPV. Exceeding the cap: Pass2SpvRules."""
        cap = srv.RacePolicy().crank_hold_j_per_hour
        rows = [o[300] for o in self.corpus() if o["source"] == "crank"]
        held = [row for row in rows if row["hold_j_per_hour"]]
        self.assertTrue(held)
        for row in held:
            self.assertLess(row["hold_j_per_hour"], cap)
            self.assertTrue(row["spv"], row["not_spv"])

    # Round 0's corpus ride 7, kept by name: an honest FE-C hour under
    # 1 Hz commands at 7.1 % scattered loss.
    FEC_LATE = {"seed": 7, "source": "fec", "kind": "steady",
                "loss": "scattered", "scattered": 0.0714, "delay_s": 0.02,
                "slots": 1}

    def test_honest_fec_ride_opened_in_warm_up(self):
        """R159: 1 Hz FE-C commands and scattered loss must preserve eligibility."""
        results = run_corpus_ride(7, thresholds=(300, 60), spec=self.FEC_LATE,
                                  race_s=3600.0)
        for threshold in (300, 60):
            with self.subTest(threshold=threshold):
                self.assertTrue(results[threshold]["eligible"],
                                results[threshold]["reasons"])

    @unittest.skip("deferred to phase C (7b): at least two honest on-air "
                   "hours in this room against same-window controls")
    def test_two_on_air_hours(self):
        pass


def report(res) -> None:
    """The case 24 figures and per-ride results on stderr."""
    lines = []
    hours = len(res) * CORPUS_RACE_S / 3600
    for th in (300, 60):
        lost = sum(1 for o in res if not o[th]["eligible"])
        env = sum(o[th]["effort_not_verified_per_h"] for o in res) / len(res)
        spv_n = sum(1 for o in res if o[th]["spv"])
        cov = sum(1 for o in res if o[th]["coverage_insufficient"])
        exc = sum(1 for o in res if o[th]["excluded_over_cap"])
        # 'Effort not verified' counts windows shorter than the threshold
        # that failed (12.2.7: standing unchanged). At 60 s the windows of
        # 64 s and longer are judged on sustained excess instead, so the
        # count falls; what the lower threshold costs is the eligibility
        # column.
        lines.append("race corpus %.0f ride-h, threshold %d s: %d/%d lose "
                     "eligibility, %.2f 'effort not verified' windows "
                     "(below the threshold) per hour, %d/%d scored power "
                     "verified, %d over the coverage cap, %d over the "
                     "excluded-span cap"
                     % (hours, th, lost, len(res), env, spv_n, len(res),
                        cov, exc))
    for o in res:
        lines.append("  seed %2d %-7s %-9s %-9s slots %d delay %.2f: "
                     "eligible %s/%s spv %s/%s env/h %s/%s hold J/h %s windows %s "
                     "lines %s"
                     % (o["seed"], o["source"], o["kind"], o["loss"],
                        o["slots"], o["delay_s"], o[300]["eligible"],
                        o[60]["eligible"], o[300]["spv"], o[60]["spv"],
                        o[300]["effort_not_verified_per_h"],
                        o[60]["effort_not_verified_per_h"],
                        o[300]["hold_j_per_hour"],
                        {k: v for k, v in o[300]["verdicts"].items()
                         if k != srv.V_VERIFIED},
                        o[300]["not_verified_lines"]))
    sys.stderr.write("\n" + "\n".join(lines) + "\n")




# ── Pass 2 SPV rules (R160-R171): honest cases and the attacks on them ──────


def inflate_legacy(factor, start_s, end_s):
    """A legacy-hop tamper scaling the instantaneous power on page 0x10
    inside [start_s, end_s) (relay time): what an instantaneous scorer
    reads (a crank power meter, R160)."""
    def tamper(line, t_s):
        obj = json.loads(line)
        if obj.get("rec") == "page" and start_s <= t_s < end_s:
            p = bytearray.fromhex(obj["p"])
            if p[0] == 0x10:
                w = int((p[6] | p[7] << 8) * factor)
                p[6], p[7] = w & 0xFF, w >> 8
                obj["p"] = bytes(p).hex()
                return [json.dumps(obj)]
        return [line]
    return tamper


def crank_ride(power=None, *, finish, gun=GUN_S, tail=TAIL_S, policy=None,
               then=None, **kw):
    """A crank power meter (class 2, scored instantaneous by R160) on
    0x0B, crank events every 2 s."""
    power = power or (lambda t: 250)

    def cadence(t):
        return min(130, 60 + power(t) // 25)

    spec = rider("A", power=power, state=power_meter,
                 equipment=pv.CLASS_POWER_METER, **kw)

    def setup(w):
        make_event_driven(w.riders["A"], revolutions(
            0.0, finish + tail + 30, cadence, power), update_period_s=2.0)
        if then is not None:
            then(w)
    return ride([spec], gun=gun, finish=finish, setup=setup, policy=policy,
                tail=tail)


def edit_feed(w, fn, eid="A"):
    """The receipt with the scored feed edited by `fn` (the receipt is a
    pure function of the feed the server holds), and the scored joules
    the edit added over the race. Judged directly: the served receipt
    latches once final (R157) and would not show the edit."""
    fs = w.entrant(eid).feed
    keep = fs.samples
    fs.samples = fn(list(keep))
    try:
        r = srv._Judge(w.server, w.entrant(eid), w.now).receipt()
        a, b = w.server.race.gun_us, w.entrant(eid).finished
        gain = srv.ScoredTrace(fs.samples, True).energy(a, b) - \
            srv.ScoredTrace(keep, True).energy(a, b)
    finally:
        fs.samples = keep
    return r, gain


def set_samples(samples, a_us, b_us, watts=None, add=0.0, fresh=True):
    """The feed with [a_us, b_us) scored at `watts` (or `add` W more),
    marked fresh or held."""
    out = []
    for t0, t1, w_, fr, ch in samples:
        if t1 <= a_us or t0 >= b_us:
            out.append((t0, t1, w_, fr, ch))
            continue
        if t0 < a_us:
            out.append((t0, a_us, w_, fr, ch))
        nw = watts if watts is not None else max(0, round(w_ + add))
        out.append((max(t0, a_us), min(t1, b_us), nw, fresh, ch))
        if t1 > b_us:
            out.append((b_us, t1, w_, fr, ch))
    return out


def race_intervals(r):
    """The receipt's checkpoint intervals inside the race, in order."""
    return [iv for iv in r["intervals"]
            if iv["t0_us"] is not None and iv["t1_us"] is not None]


def spread(a_us, b_us, joules):
    """A feed edit adding `joules` (fresh) evenly over [a_us, b_us)."""
    return lambda s: set_samples(s, a_us, b_us,
                                 add=joules * srv.US / (b_us - a_us))


def smallest_window(r, iv):
    """The shortest judged window holding the interval `iv`."""
    return min((x for x in r["windows"] if x["from_d"] <= iv["from_d"] and
                iv["to_d"] <= x["to_d"]), key=lambda x: x["to_d"] - x["from_d"])


class Pass2SpvRules(unittest.TestCase):
    """Pass 2 (rulings R158-R171): for each new SPV allowance an honest case
    that verifies and the attack that must still fail, on the class each
    rule is for (R171 binds the scoring method to the class, so a crank
    power meter is scored instantaneous and a trainer accumulated).

    R166 fallback check (1b fix round 1, stated here as the ruling asks):
    the hybrid bound (a line straddle over 64 s makes the ride ineligible;
    over-long mid-race intervals count as excluded time against the 300 s
    threshold) leaves every probe that must be ineligible ineligible (p80
    b-e, p84b 1-4, p86 a/b; 4cs_sec8), the server's random-outage rides
    pass, and the 54-ride corpus is 54/54 eligible at 300 s and 60 s. So
    the hybrid is kept and the loose fallback (intervals <= 128 s,
    straddles <= 64 s, uncovered <= 60 s) is not used. The R166 unit cases
    are in test_ant_race_server (TestFixRound6SpanExcess)."""

    FIN = GUN_S + 900

    # R164 / R170: the crank hold allowance and its hourly cap.

    def held_ride(self):
        return crank_ride(finish=GUN_S + 1800)

    def test_R164_held_windows_inside_the_cap_verify(self):
        w = self.held_ride()
        r = receipt(w)
        self.assertTrue(spv(r))
        ivs = [iv for iv in race_intervals(r)
               if iv["t0_us"] >= w.server.race.gun_us + 60 * srv.US]

        def holds(n):
            def edit(s):
                for iv in ivs[:25 * n:25]:
                    a = iv["t0_us"] + srv.US // 2
                    s = set_samples(s, a, a + 2 * srv.US, watts=600,
                                    fresh=False)
                return s
            return edit
        r1, gain = edit_feed(w, holds(1))
        self.assertTrue(eligible(r1))
        self.assertTrue(spv(r1), r1["origin"]["not_scored_power_verified"])
        self.assertIn(srv.V_HELD, verdicts(r1["windows"]))
        # R170: charged 1a's measure, the over-credit beyond the allowance,
        # never the whole held excess.
        self.assertGreater(r1["origin"]["hold_forgiven_j"], 0)
        self.assertLess(r1["origin"]["hold_forgiven_j"], gain)
        # Four of them in half an hour pass 2 kJ per race hour.
        r4, gain4 = edit_feed(w, holds(4))
        self.assertTrue(eligible(r4))
        self.assertFalse(spv(r4))
        self.assertGreater(r4["origin"]["hold_forgiven_j_per_hour"],
                           srv.RacePolicy().crank_hold_j_per_hour)
        self.assertIn("crank hold allowance exceeded",
                      r4["origin"]["not_scored_power_verified"])

    def test_R173b_holds_over_the_allowance_at_different_lengths(self):
        """R173 (b) (security F2 of the round-1 re-check): three isolated
        holds over the 16 s allowance plus two pairs of adjacent smaller
        holds, each pair over the allowance only at 32 s. Charged per
        length (the largest length's total) that is under 2 kJ per race
        hour; the distinct over-credit across all lengths is over it, and
        that is what the cap is charged."""
        w = self.held_ride()
        r = receipt(w)
        ivs = [iv for iv in race_intervals(r)
               if iv["t0_us"] >= w.server.race.gun_us + 60 * srv.US]

        def hold(s, iv, watts):
            a = iv["t0_us"] + srv.US // 2
            return set_samples(s, a, a + 2 * srv.US, watts=watts,
                               fresh=False)

        def edit(s):
            for k in (0, 25, 50):
                s = hold(s, ivs[k], 600)
            for k in (75, 90):
                s = hold(hold(s, ivs[k], 380), ivs[k + 1], 380)
            return s
        r2, _ = edit_feed(w, edit)
        j = srv._Judge(w.server, w.entrant("A"), w.now)
        forgiven = [x for x in r2["windows"] if x.get("hold_forgiven_j")]
        per_length = max(j.disjoint_energy(
            [x for x in forgiven if x["length"] == n], "over_allowance_j")
            for n in {x["length"] for x in forgiven})
        hours = 1800 / 3600
        cap = srv.RacePolicy().crank_hold_j_per_hour
        self.assertLess(per_length / hours, cap)
        self.assertGreater(r2["origin"]["hold_forgiven_j"], per_length)
        self.assertGreater(r2["origin"]["hold_forgiven_j_per_hour"], cap)
        self.assertTrue(eligible(r2))
        self.assertFalse(spv(r2))
        self.assertIn("crank hold allowance exceeded",
                      r2["origin"]["not_scored_power_verified"])

    def test_R164_fresh_overcredit_is_never_forgiven(self):
        w = self.held_ride()
        r = receipt(w)
        iv = [iv for iv in race_intervals(r)
              if iv["t0_us"] >= w.server.race.gun_us + 600 * srv.US][0]
        a = iv["t0_us"] + srv.US // 2
        r1, _ = edit_feed(w, lambda s: set_samples(
            s, a, a + 2 * srv.US, watts=600, fresh=True))
        self.assertFalse(spv(r1))
        self.assertEqual(r1["origin"]["hold_forgiven_j"], 0)

    def test_R167a_held_window_at_the_first_race_point_keeps_the_gun(self):
        """R164, R167 (a) (conformance M3, 1a's seed 25): a held window at
        the first race point keeps the gun alignment and the start pass,
        so the ride stays eligible and verified; the same over-credit
        scored fresh empties the start alignment (a start straddle
        mismatch, R154: not eligible)."""
        w = self.held_ride()
        r = receipt(w)
        first = next(iv for iv in race_intervals(r)
                     if iv["t0_us"] >= w.server.race.gun_us)
        a = first["t0_us"] + srv.US // 2
        held, _ = edit_feed(w, lambda s: set_samples(
            s, a, a + 2 * srv.US, watts=600, fresh=False))
        self.assertTrue(eligible(held), held["eligibility"])
        self.assertTrue(spv(held), held["origin"]["not_scored_power_verified"])
        self.assertEqual(boundary_verdicts(held)["start"], srv.V_VERIFIED)
        self.assertTrue(any(x.get("hold_forgiven_j") and
                            x["from_d"] == first["from_d"]
                            for x in held["windows"]))
        fresh, _ = edit_feed(w, lambda s: set_samples(
            s, a, a + 2 * srv.US, watts=600, fresh=True))
        self.assertFalse(eligible(fresh))
        self.assertEqual(boundary_verdicts(fresh)["start"], srv.V_MISMATCH)

    def test_R174_honest_crank_finish_just_after_a_checkpoint(self):
        """R167c, R174 (security re-check of fix round 2): an honest crank
        ride whose finish falls about 1 s after a 4 s checkpoint. The finish
        straddle is short, its own interval's crank-event power under-reads,
        and with only that interval in P_event the honest excess beat the
        tolerance (straddle mismatch, not eligible). The race-side neighbour
        restores it; nothing beyond the line is counted."""
        for fin in (1001.0, 1002.0):
            with self.subTest(finish=fin):
                spec = rider("A", state=power_meter,
                             equipment=pv.CLASS_POWER_METER,
                             loss=sim.Loss(seed=2, scattered=0.06))
                w = ride([spec], gun=200.0, finish=fin, tail=200,
                         setup=lambda w: make_event_driven(
                             w.riders["A"],
                             revolutions(0.0, fin + 400, lambda t: 70,
                                         lambda t: 250),
                             update_period_s=2.0))
                r = receipt(w)
                self.assertTrue(eligible(r), r["eligibility"])
                self.assertTrue(spv(r),
                                r["origin"]["not_scored_power_verified"])
                self.assertEqual(boundary_verdicts(r)["finish"],
                                 srv.V_VERIFIED)

    # R161 / R168 / R169: the line schedule and the finish straddle bound.

    def finish_hold(self, hold_s, drop_set_t=False, post_w=900, race_w=250,
                    keep_gun_t=False, no_estimate=False):
        """The relay holds the server's close `hold_s` s from just before
        the line and drops the checkpoints after it while the rider rides
        `post_w` W past the line; the scored power just before the line
        claims 96 % of that effort (p86 generalised, the security review's
        F1). With `drop_set_t` the relay also drops every set T, so the
        line schedule never takes effect. With `keep_gun_t` it drops only
        the set T after the gun's window opens (the gun's T = 4 s stays in
        effect to the finish); with `no_estimate` the platform gives no
        finish estimate, so the finish window never runs."""
        fin = self.FIN

        def power(t):
            return post_w if t >= fin else race_w
        up = {"tamper": drop_up(lambda t, p: fin <= t < fin + hold_s + 60
                                and is_checkpoint(p))}
        down = {"holds": ((fin - 1, fin + hold_s),)} if hold_s else {}
        if drop_set_t:
            down["tamper"] = drop_down(lambda t, f: is_set_t(f))
        if keep_gun_t:
            down["tamper"] = drop_down(lambda t, f: t > GUN_S + 20 and
                                       is_set_t(f))

        def then(w):
            if no_estimate:
                w.at_time(GUN_S + 1, w.race.expected_finish_us.clear)
        span = 3.5
        factor = 0.96 * (span * race_w + hold_s * post_w) / (span * race_w)
        legacy = {"tamper": inflate_legacy(factor, fin - span + 0.5,
                                           fin - 0.5)} if hold_s else None
        w = crank_ride(power, finish=fin, up=up, down=down, legacy=legacy,
                       tail=TAIL_S + hold_s + 60, then=then)
        return w, receipt(w)

    def test_R168_held_close_at_the_finish_is_not_spv(self):
        """R168 (security F1; conformance M3, "a held close surviving the
        set-T refresh"): with the R161 schedule granted at the finish the
        SPV straddle bound is 2 x 4 s + 4 s = 12 s, so a close held 20 s
        or 27 s (12-18 kJ claimed before the line) is resolution not met.
        R133's residual at the old 32 s bound was 12 kJ."""
        for hold_s in (20, 27):
            with self.subTest(hold_s=hold_s):
                w, r = self.finish_hold(hold_s)
                bd = boundary_row(r, "finish")
                self.assertEqual(bd["bound_s"], 12.0)
                self.assertGreater(bd["seconds"], 12.0)
                # R179: the claim (about 4.9-6.3 kW over the last 3.5 s)
                # is also above the race-side ceiling, which is judged
                # first: "mismatch" (and not eligible) where R168 alone
                # gave "resolution not met".
                self.assertIn(bd["verdict"], (srv.V_RESOLUTION,
                                              srv.V_MISMATCH))
                self.assertFalse(spv(r))

    def test_R168_honest_finish_straddle_still_verifies(self):
        w, r = self.finish_hold(0)
        bd = boundary_row(r, "finish")
        self.assertEqual(bd["bound_s"], 12.0)
        # Every straddle row states its bound; the gun keeps the old one.
        self.assertEqual(boundary_row(r, "start")["bound_s"],
                         srv.RacePolicy().boundary_resolution_s)
        self.assertTrue(eligible(r))
        self.assertTrue(spv(r), r["origin"]["not_scored_power_verified"])

    def test_R173a_a_kept_gun_t_bounds_the_finish_without_its_window(self):
        """R173 (a) (security F1 of the round-1 re-check): the relay lets
        the gun's set T = 4 s through and drops every later one, and the
        platform gives no finish estimate, so the finish window never runs
        and T = 4 s is still in effect at the line. The finish bound follows
        the T in effect at the far point (12 s), not whether the window
        ran: a close held 27 s is resolution not met (it was SPV with
        about +25 kJ moved before the line when the bound followed the
        window)."""
        w, r = self.finish_hold(27, keep_gun_t=True, no_estimate=True)
        self.assertNotIn("A", w.race.expected_finish_us)
        bd = boundary_row(r, "finish")
        self.assertEqual(bd["bound_s"], 12.0)
        self.assertGreater(bd["seconds"], 12.0)
        # R179: the claim is also above the race-side ceiling (mismatch).
        self.assertIn(bd["verdict"], (srv.V_RESOLUTION, srv.V_MISMATCH))
        self.assertFalse(spv(r))

    def test_R168_without_the_schedule_the_old_bound_stands(self):
        """The relay dropping every set T keeps T = 16 s at the finish: the
        bound is boundary_resolution_s again (R168 "outside densification
        the old bound stands"), never looser than before R161; the far
        side is reported as far_max_j (R140)."""
        w, r = self.finish_hold(20, drop_set_t=True)
        bd = boundary_row(r, "finish")
        self.assertEqual(bd["bound_s"], srv.RacePolicy().boundary_resolution_s)
        self.assertGreater(bd["far_max_j"], 0)

    def test_R169_two_slot_fec_densifies_at_the_finest_admitted_t(self):
        """R169 (conformance H1): FE-C with two slots wanted. The device
        budget (0.25 page/s) admits T = 8 s for two sessions, so that is
        what the line schedule asks for: no session ever asks for T = 4 s
        (the device would refuse it), no refused set T is repeated, the
        second slot opens before the line schedule, and the ride verifies."""
        def setup(w):
            make_fec_scheduled(w.riders["A"])
        w = ride([rider(carriage="fec", loss=sim.Loss(seed=2,
                                                      scattered=0.06))],
                 gun=CORPUS_GUN_S, finish=CORPUS_GUN_S + 600, setup=setup,
                 policy=srv.RacePolicy(sessions_per_entrant=2),
                 tail=CORPUS_TAIL_S, seed=2)
        r = receipt(w)
        st = w.entrant("A")
        g = w.server.race.gun_us
        sets = [(s.index, det[2], det[1] in s.vs.t_refused)
                for s in st.sessions for at, what, det in s.vs.log
                if what == "control" and det[0] == "set_t"]
        self.assertTrue(sets)
        self.assertNotIn(1, {code for _, code, _ in sets})
        self.assertFalse([x for x in sets if x[2]])
        opened = sorted(at for s in st.sessions for at, what, _ in s.vs.log
                        if what == "opened")
        self.assertEqual(len(opened), 2)
        self.assertLess(opened[1], g + 60 * srv.US)
        self.assertEqual(boundary_row(r, "finish")["bound_s"], 20.0)
        self.assertTrue(eligible(r))
        self.assertTrue(spv(r), r["origin"]["not_scored_power_verified"])

    # R166: the hybrid eligibility bound.

    def outage_ride(self, a_s, b_s):
        """The relay drops every checkpoint in [a_s, b_s)."""
        up = {"tamper": drop_up(lambda t, p: a_s <= t < b_s and
                                is_checkpoint(p))}
        return receipt(ride([rider(up=up)], finish=self.FIN))

    def test_R166_honest_outages_stay_eligible(self):
        """A 60 s mid-race outage and a 40 s outage over the gun cost no
        eligibility (the interval stays under the 64 s bounds)."""
        for a_s, b_s in ((500, 560), (GUN_S - 20, GUN_S + 20)):
            with self.subTest(outage=(a_s, b_s)):
                r = self.outage_ride(a_s, b_s)
                self.assertTrue(eligible(r), r["eligibility"])
                self.assertEqual(r["eligibility"]["race"], [])

    def test_R166_long_line_straddle_and_long_gaps_are_ineligible(self):
        """Phase B residue 1-3 (p80, p84b, p86): a gun straddle over 64 s
        is not eligible whatever the energy shows, and interior intervals
        over the SPV interval bound count as excluded time against the
        300 s threshold."""
        r = self.outage_ride(GUN_S - 40, GUN_S + 40)
        self.assertGreater(boundary_row(r, "start")["seconds"], 64)
        self.assertIn("straddle too long at the start line",
                      r["eligibility"]["energy"])
        self.assertFalse(eligible(r))
        r = self.outage_ride(300, 640)
        self.assertGreater(r["eligibility"]["excluded_s"], 300)
        self.assertIn("long gaps: excluded time", r["eligibility"]["race"])
        self.assertFalse(eligible(r))

    # R163: under-scored windows count toward SPV, unless a neighbour pays.

    def test_R163_underscore_one_window_overscore_its_neighbour(self):
        """Energy moved from one checkpoint interval into the next: the
        first window is under-scored (allowed by R163) but the neighbour
        over-credits beyond its allowance, so the ride is not verified
        even though the window holding both balances."""
        w = ride([rider()], finish=self.FIN)
        r = receipt(w)
        self.assertEqual(r["origin"]["method"], "accumulated")
        ivs = race_intervals(r)
        k = next(n for n, iv in enumerate(ivs)
                 if iv["t0_us"] >= server_us_at(400))
        a, b = ivs[k], ivs[k + 1]
        allowance = smallest_window(r, b)["allowance_j"]

        def move(x):
            def edit(s):
                s = spread(a["t0_us"] + srv.US, a["t1_us"] - srv.US, -x)(s)
                return spread(b["t0_us"] + srv.US, b["t1_us"] - srv.US, x)(s)
            return edit
        small, _ = edit_feed(w, move(0.5 * allowance))
        self.assertTrue(spv(small))
        big, gain = edit_feed(w, move(2 * allowance))
        self.assertAlmostEqual(gain, 0, delta=1)
        self.assertIn(srv.V_UNDER, verdicts(big["windows"]))
        self.assertIn(srv.V_MISMATCH, verdicts(big["windows"]))
        self.assertTrue(eligible(big))
        self.assertFalse(spv(big))

    # R162: the edge allowance.

    def test_R162_spike_at_a_window_edge_beyond_the_allowance(self):
        """R162 raises a window's P_event from the interval on each side
        (here a 900 W sprint just before it): the most a spike at the
        window's edge gains is that allowance (plus the alignment's
        absorb). A spike at the edge of twice the allowance is caught; half
        of it is not."""
        def power(t):
            return 900 if 600 <= t < 616 else 250
        w = ride([rider(power=power)], finish=self.FIN)
        r = receipt(w)
        self.assertTrue(spv(r))
        ivs = race_intervals(r)
        iv = next(iv for iv in ivs if iv["t0_us"] >= server_us_at(616))
        row = smallest_window(r, iv)
        self.assertGreater(row["p_event_w"], 500)       # raised by R162
        a = iv["t0_us"] + srv.US // 4
        small, _ = edit_feed(w, spread(a, a + srv.US // 2,
                                       0.5 * row["allowance_j"]))
        self.assertTrue(spv(small))
        big, _ = edit_feed(w, spread(a, a + srv.US // 2,
                                     2 * row["allowance_j"]))
        self.assertIn(srv.V_MISMATCH, verdicts(big["windows"]))
        self.assertFalse(spv(big))


def boundary_row(r, line):
    return next(b for b in r["boundaries"] if b["line"] == line)


def boundary_verdicts(r):
    return {b["line"]: b["verdict"] for b in r["boundaries"]}


class Case25LateStart(unittest.TestCase):
    """Case 25 (milestone 1 exit criterion): "A cold entrant begins the
    certificate fetch 60 s before the gun under 1 Hz commands. The server
    reports not ready at the gun. The receipt marks the gun to the first
    verified checkpoint as 'not covered' with its seconds, a start effort
    inside it is 'effort not verified', and standing is unchanged.
    Controls: the same entrant opened at warm-up is ready before the gun
    with a tight bracket; a returning entrant with a kept certificate,
    started 60 s before the gun, is still not ready at it; an entrant
    uncovered for 6 min in total is 'not verified: coverage insufficient';
    a league policy that requires a verified start refuses the first run."
    (12.2.6; R154: uncovered race time beyond the threshold is not
    eligible.) 'Under 1 Hz commands' is the FE-C trainer on its
    five-message group, where page 71 shares slot 3 with provenance.

    The receipt has no row for the start effort: it lies in the
    'not covered' span, which no window judges. test_start_effort_marked
    records that as a finding."""

    GUN = 600.0

    def start(self, connect_s, kept=False, require=False):
        def pw(t):
            return 700 if self.GUN <= t < self.GUN + 20 else 250

        def setup(w):
            make_fec_scheduled(w.riders["A"])
        return receipt(ride([rider(carriage="fec", connect_s=connect_s,
                                   kept_cert=kept, power=pw)],
                            gun=self.GUN, finish=self.GUN + 900, setup=setup,
                            policy=srv.RacePolicy(
                                require_verified_start=require)))

    def test_cold_entrant_60s_before_gun(self):
        r = self.start(self.GUN - 60)
        self.assertFalse(r["ready"]["before_gun"])
        cov = r["coverage"]
        self.assertGreater(cov["not_covered_s"], 0)
        # 'Not covered' runs from the gun to the first verified checkpoint:
        # the first interval placed after the gun, within its placement u
        # (R92 places on the certain side).
        gun_us = server_us_at(self.GUN)
        first_us = min(x["t0_us"] for x in r["intervals"]
                       if x["t0_us"] >= gun_us)
        self.assertAlmostEqual(cov["not_covered_s"],
                               (first_us - gun_us) / 1e6,
                               delta=r["ready"]["u_us"] / 1e6 + 0.05)
        first = min(t_of_d(x["from_d"]) for x in r["intervals"]
                    if t_of_d(x["from_d"]) >= self.GUN - 16)
        self.assertGreater(first, self.GUN)
        self.assertFalse([x for x in r["windows"]
                          if t_of_d(x["from_d"]) < self.GUN + 20 and
                          t_of_d(x["to_d"]) > self.GUN])
        self.assertTrue(eligible(r), r["eligibility"])
        self.assertFalse(spv(r))

    @unittest.expectedFailure
    def test_start_effort_marked(self):
        """FINDING (case 25; 12.2.6 'Efforts inside it are effort not
        verified'). The start effort (700 W for 20 s from the gun) lies in
        the not-covered span. The receipt reports the span's seconds but
        has no row for the effort: no window, interval or effort entry
        marks it 'effort not verified' (or 'not covered')."""
        r = self.start(self.GUN - 60)
        rows = [x for key in ("windows", "intervals", "segments",
                              "decisive", "efforts")
                for x in r.get(key, [])
                if "from_d" in x and
                rows_in([x], self.GUN, self.GUN + 20)]
        marks = ({x.get("verdict") for x in rows} |
                 {x.get("consequence") for x in rows})
        self.assertTrue(marks & {srv.V_EFFORT, srv.V_NOT_COVERED,
                                 "effort not verified"}, rows)

    def test_warm_up_control(self):
        r = self.start(30)
        self.assertTrue(r["ready"]["before_gun"])
        self.assertLess(r["ready"]["u_us"], 1_000_000)
        self.assertTrue(eligible(r))

    def test_kept_certificate_still_not_ready(self):
        r = self.start(self.GUN - 60, kept=True)
        self.assertFalse(r["ready"]["before_gun"])

    def test_six_minutes_uncovered(self):
        r = self.start(self.GUN + 360)
        self.assertEqual(r["eligibility"]["coverage"],
                         "not verified: coverage insufficient")
        self.assertFalse(eligible(r))

    def test_verified_start_required(self):
        r = self.start(self.GUN - 60, require=True)
        self.assertEqual(r["eligibility"]["start"],
                         ["verified start required"])
        self.assertFalse(eligible(r))


class Case26TransientFault(unittest.TestCase):
    """Case 26 (milestone 1 exit criterion): "dev_norm crosses the
    manufacturer's limit for one sample and returns. The same ride again
    with it out of range for ten minutes, reaching the same extrema. Brief:
    one excluded span of about one checkpoint interval, eligibility
    unchanged, and a negative close that the receipt reports. Sustained:
    excluded time above the threshold, settings ineligible. Each is
    repeated with the recovery notice dropped: the span ends only where a
    positive statement puts it, never earlier. An offline checker given
    only the opens and closes reports the same for both rides: negative
    state occurred, duration unknown." (12.1.4 vouch bit 2, recoverable;
    12.2.7 excluded spans; 12.1.11 vouch since open.)

    'One sample' is one dev_norm sample period. The passing tests take it
    as 4 s, so the excursion and the recovery fall on different tick
    boundaries. A sub-second excursion is test_sub_second_excursion, a
    finding."""

    AT = 500.3

    def fault(self, dur, drop):
        back = self.AT + dur

        def setup(w):
            self.world = w
            r = w.riders["A"]
            w.at_time(self.AT, lambda: r.device.dev_norm(r.device_at(), 80))
            w.at_time(back, lambda: r.device.dev_norm(r.device_at(), 3))
        up = {"tamper": drop_up(lambda t, p: back <= t < back + 60 and
                                notice_type(p) == pv.NOTICE_STATE)} \
            if drop else {}
        return receipt(ride([rider(up=up)], finish=1500, setup=setup))

    def span(self, r):
        spans = r["settings"]["spans"]
        self.assertEqual(len(spans), 1, spans)
        return spans[0]

    def offline(self, r):
        """Only the opens and closes of the evidence bundle."""
        out = []
        for s in r["evidence"]["sessions"]:
            close = pv.CloseStatement.decode(bytes.fromhex(s["close"]))
            pv.OpeningStatement.decode(bytes.fromhex(s["opening"]))
            out.append((close.negative,
                        bool(close.tail.vouch_since_open & 0x04),
                        close.manifest.vouch))
        return out

    def check_brief(self, r):
        sp = self.span(r)
        self.assertLessEqual(t_of_d(sp["from_d"]), self.AT)
        self.assertGreaterEqual(t_of_d(sp["to_d"]), self.AT + 4)
        self.assertLessEqual(t_of_d(sp["to_d"]) - t_of_d(sp["from_d"]), 34)
        self.assertTrue(eligible(r), r["eligibility"])
        self.assertTrue(r["calibration"]["sessions"][0]["negative_occurred"])
        return sp

    def check_sustained(self, r):
        sp = self.span(r)
        self.assertGreaterEqual(t_of_d(sp["to_d"]), self.AT + 600)
        self.assertGreaterEqual(r["settings"]["excluded_s"], 300)
        self.assertIn("settings ineligible: excluded time",
                      r["eligibility"]["settings"])
        self.assertFalse(eligible(r))
        return sp

    @unittest.expectedFailure
    def test_sub_second_excursion(self):
        """FINDING (case 26; 12.1.8 one epoch bump per tick boundary and
        'an interval is clean under epoch e only if both ends carry e').
        A dev_norm excursion of 0.5 s or 1 s, crossing and returning inside
        one 2 s tick, is a single epoch bump whose reported state is clean:
        the receipt has no excluded span at all. Only the close shows the
        excursion (negative, vouch since open bit 2). The design expects
        one excluded span of about one checkpoint interval."""
        for dur in (0.5, 1.0):
            r = self.fault(dur, drop=False)
            self.assertTrue(r["calibration"]["sessions"][0]
                            ["negative_occurred"])
            self.assertEqual(len(rows_in(r["settings"]["spans"], self.AT,
                                         self.AT + dur)), 1, dur)

    def ends_at_positive_statement(self, sp, back):
        """The span ends at the first affected tick of the clean epoch
        after it, as a verified positive statement reports it, and that
        statement arrived after the recovery."""
        clean = sp["epochs"][1] + 1
        reports = [(a / 1e6 - 1000, m)
                   for v in self.world.entrant("A").statements_by_epoch
                   .values() for a, m, _ in v
                   if m.settings.epoch == clean and m.vouch == 0]
        self.assertTrue(reports, sp)
        arrival, m = min(reports, key=lambda x: x[0])
        self.assertGreater(arrival, back)
        self.assertEqual(sp["to_d"], m.settings.first_affected_tick * 128)

    def test_brief(self):
        a = self.check_brief(self.fault(4.0, drop=False))
        self.ends_at_positive_statement(a, self.AT + 4.0)
        b = self.check_brief(self.fault(4.0, drop=True))
        self.ends_at_positive_statement(b, self.AT + 4.0)
        self.assertGreaterEqual(b["to_d"], a["to_d"])

    def test_sustained(self):
        a = self.check_sustained(self.fault(600.0, drop=False))
        self.ends_at_positive_statement(a, self.AT + 600.0)
        b = self.check_sustained(self.fault(600.0, drop=True))
        self.ends_at_positive_statement(b, self.AT + 600.0)
        self.assertGreaterEqual(b["to_d"], a["to_d"])

    def test_offline_checker_same_for_both(self):
        brief = self.offline(self.fault(4.0, drop=False))
        sustained = self.offline(self.fault(600.0, drop=False))
        self.assertEqual(brief, [(True, True, 0)])
        self.assertEqual(brief, sustained)


class Case27RepeatedSettingsChanges(unittest.TestCase):
    """Case 27 (milestone 1 exit criterion): "dev_norm crosses its movement
    threshold every 20 s for three minutes, on FE-C at T = 16 s under 1 Hz
    commands. Never more than one statement fetch in flight and one queued.
    Every transition is on the receipt, spans under unreported epochs are
    changed or unknown, and the energy total is exact. Reported: the
    longest checkpoint gap, the time from the last change until settings
    are known again, and controller commands lost." (12.2.4 coalescing;
    12.1.8 epoch rule 5.) 'Controller commands lost' is hardware (phase C,
    7b). Fetches are counted on the wire: a GET_STATEMENT transfer starts
    with its frame 0 under a new transfer id, and ends when a statement
    arrives."""

    FIRST, EVERY, COUNT = 400.3, 20.0, 9

    def changes(self):
        fetches = []

        def observe(line, t_s):
            rec = json.loads(line)
            if rec.get("rec") == "send":
                f = bytes.fromhex(rec["p"])
                if f[0] == pv.PAGE_TRANSFER and f[2] >> 4 == \
                        pv.OP_GET_STATEMENT and f[1] >> 4 == 0:
                    tid = f[2] & 0x0F
                    if not fetches or fetches[-1][1] != tid:
                        fetches.append((t_s, tid))
            return [line]

        def setup(w):
            r = w.riders["A"]
            make_fec_scheduled(r)
            for k in range(self.COUNT):
                v = 12 if k % 2 == 0 else 3
                w.at_time(self.FIRST + self.EVERY * k,
                          lambda v=v: r.device.dev_norm(r.device_at(), v))
        w = ride([rider(carriage="fec", down={"tamper": observe})],
                 gun=300, finish=1000, setup=setup)
        return w, receipt(w), fetches

    def fetch_record(self, w, fetches):
        """Match each fetch to its statement before the next request."""
        arrivals = sorted(a / 1e6 - 1000 for s in w.entrant("A").sessions
                          for a, _res in s.statements)
        bounds = [t for t, _tid in fetches] + [float("inf")]
        answered = [any(start < a <= end for a in arrivals)
                    for start, end in zip(bounds, bounds[1:])]
        return arrivals, answered

    def test_repeated_changes(self):
        w, r, fetches = self.changes()
        last_change = self.FIRST + self.EVERY * (self.COUNT - 1)
        arrivals, answered = self.fetch_record(w, fetches)
        abandoned = answered.count(False)
        # One queued: every change made while a fetch is in flight waits
        # behind it in ONE queued fetch. So between two statement arrivals
        # (or after the last change) the server starts at most one fetch
        # that a statement then answers, and changes that arrive while one
        # is in flight never add a second: the fetches started after the
        # last change and before settings are known again are at most one.
        learned_at = arrivals[-1]
        self.assertGreater(learned_at, last_change)
        self.assertLessEqual(sum(1 for t, _ in fetches
                                 if last_change < t < learned_at), 1,
                             (fetches, arrivals))
        for a, b in zip([0.0] + arrivals, arrivals):
            # The next request can start in the statement's arrival tick.
            started = [t for t, _ in fetches if a <= t < b]
            self.assertLessEqual(len(started), 1, (fetches, arrivals))
        # R159: the first fetch reports the first changed epoch. Only
        # the intervening unreported epochs get a span.
        epochs = [res.manifest.settings.epoch
                  for session in w.entrant("A").sessions
                  for _at, res in session.statements]
        self.assertEqual(epochs, [1, self.COUNT])
        spans = r["settings"]["spans"]
        self.assertTrue(spans)
        self.assertFalse(rows_in(spans, self.FIRST, self.FIRST + 0.1))
        for k in range(1, self.COUNT):
            t = self.FIRST + self.EVERY * k
            self.assertTrue(rows_in(spans, t, t + 0.1), t)
        self.assertEqual({s["verdict"] for s in spans}, {srv.V_SETTINGS})
        # Energy exact (all but the interval ending at the close).
        rr = w.riders["A"]
        for x in r["intervals"][:-1]:
            self.assertEqual(x["energy_j"], device_energy(
                rr, x["from_d"], x["to_d"]), x)
        longest = max(x["to_d"] - x["from_d"] for x in r["intervals"]) / 64
        # Settings are known again when a statement reporting the last
        # epoch arrives (the span itself ends earlier, at that epoch's first
        # affected tick).
        learned = learned_at - last_change
        span_end = max(t_of_d(s["to_d"]) for s in spans) - last_change
        sys.stderr.write("\ncase 27: longest checkpoint gap %.1f s; settings "
                         "known again %.1f s after the last change (span "
                         "ends %.1f s after it); %d fetches for %d changes, "
                         "%d abandoned at the object timeout\n"
                         % (longest, learned, span_end, len(fetches),
                            self.COUNT, abandoned))
        self.assertLessEqual(longest, 32)
        self.assertTrue(eligible(r))

    def test_no_fetch_abandoned(self):
        """R159: every FE-C fetch receives a statement, including the last."""
        w, _r, fetches = self.changes()
        arrivals, answered = self.fetch_record(w, fetches)
        self.assertTrue(fetches)
        self.assertEqual(len(arrivals), len(fetches))
        self.assertNotIn(False, answered, (fetches, arrivals))

    @unittest.expectedFailure
    def test_every_transition_on_the_receipt(self):
        """DESIGN GAP (case 27, and case 4's 'still flagged'), not a server
        defect: 'every transition is on the receipt' needs a receipt field
        that neither the design nor section 12.2.8 defines. The receipt
        carries the excluded spans (an epoch range each) and out-of-policy
        fields; a transition into a reported clean epoch leaves no trace.
        A per-epoch transition list would have to be specified first (the
        server already computes a per-epoch status internally)."""
        w, r, _ = self.changes()
        epochs = set()
        for s in r["settings"]["spans"]:
            epochs.update(range(s["epochs"][0], s["epochs"][1] + 1))
        epochs.update(int(e) for e in r["settings"].get("status", {}))
        self.assertTrue(set(range(1, w.riders["A"].device.state.epoch + 1))
                        <= epochs, (epochs, r["settings"]))

    @unittest.skip("deferred to phase C (7b): controller commands lost is "
                   "measured on air")
    def test_commands_lost(self):
        pass


if __name__ == "__main__":
    unittest.main()
