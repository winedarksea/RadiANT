#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generate the differential session vectors: the C device against the
Python session model (provenance package 7a).

    python tools/gen_prov_session_c_vectors.py            write the header
    python tools/gen_prov_session_c_vectors.py --check    exit 1 if it is stale

Runs the reference device - tools/ant_provenance_model.py with package
4b-device's session layer, tools/ant_provenance_session.py - through a set
of scenarios and records, at the device's API, every input it received
(request frames, measurement updates, transmits, settings changes, the
instants it signed and the session timers that fired) and every page it
offered. radiant/tests/prov_session_vectors.h holds the record;
radiant/tests/prov_session_runner.c feeds the same inputs to the C device
(the core, the session layer radiant_sec_prov_session.c and the
measurement side radiant_profile_provenance.c, on the PSA backend) and
compares every offered page byte for byte.

Two kinds of scenario:

  * LOSS: the verifier rig (tools/ant_provenance_rig.py) with the plan's
    three seeded loss generators - scattered 5 and 8 %, clustered at
    channel crossings (ADR 0024), clustered on a sprint end and on a coast
    - an open, the rig's keepalives, a close and its release. Before
    anything is written the generator checks the honest-ride properties
    on the reference run: no page charged to F, no verdict but "closed",
    every verified checkpoint equal to the device's latch. The C device
    offers the same pages, so a genuine page from it is never charged
    through loss alone either.
  * RULES: scripted SESSION_CTL and notice cases (the run_script format of
    tools/ant_provenance_session.py): replay, lost ACK, the counter window,
    the spare sub-op, a forged flood to F_dev, six ahead, set T granted,
    refused and rescheduled, two-slot closes with release and duplicates,
    the held close's drops, idle and lifetime ends, state notices and their
    coalescing, the close's own latch, vouch since open.

The inputs are model outputs, not a claim about device behaviour beyond
"the C device does what the model does". Times: 32,768 Hz counts; the C
core takes ms = at * 1000 // 32768, like vector set 1 (set1/README.md).
Provisional values (ModelParams, SessionParams) are written into the
header, and the C runner checks each against this build's Kconfig value.
"""

from __future__ import annotations

import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_model as model  # noqa: E402
import ant_provenance_rig as rig  # noqa: E402
import ant_provenance_session as session  # noqa: E402
import ant_provenance_verifier as ver  # noqa: E402
import gen_prov_glue_vectors as glue  # noqa: E402
import gen_provenance_vectors as gen  # noqa: E402

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(REPO, "radiant", "tests", "prov_session_vectors.h")
OUT_REL = "radiant/tests/prov_session_vectors.h"

S = model.SECOND

# Event ops (prov_session_runner.c).
OP_RX, OP_OFFER, OP_UPDATE, OP_TRANSMIT, OP_SIGN, OP_TIMER, OP_ADVANCE, \
    OP_DEVNORM, OP_VOUCH = range(1, 10)
SIGN_PLAIN, SIGN_OPEN, SIGN_CLOSE = 0, 1, 2


# ── Recording the reference device at its API ──────────────────────────────


class Recorder:
    """Wraps one model.Device (and its SessionLayer) so every input and
    every offered page is recorded in order, with the signing instants and
    the session timers."""

    def __init__(self, device: model.Device):
        self.d = device
        self.ev = []        # (op, at, a, b, data)
        self.eph = []       # each open's device-ephemeral scalar, in order
        self.pages = 0
        orig_adv = device.advance
        self._advance = orig_adv
        layer = device.hooks
        orig_timer = layer.on_timer

        def on_timer(dev, t):
            self.ev.append((OP_TIMER, t, 0, 0, None))
            orig_timer(dev, t)
        layer.on_timer = on_timer

        tr = device.transport
        orig_finish = tr.finish_sign

        def finish_sign(latched, at):
            prep = tr.preparing
            if prep.op == pv.OP_GET_STATEMENT:
                self.ev.append((OP_SIGN, at, SIGN_PLAIN, 0, None))
            else:
                self.ev.append((OP_SIGN, at, SIGN_OPEN, len(self.eph), None))
                self.eph.append(prep.eph_d)
            orig_finish(latched, at)
        tr.finish_sign = finish_sign

        signer = device.signer
        orig_close = signer.sign_close

        def sign_close(*a, **kw):
            self.ev.append((OP_SIGN, device.now, SIGN_CLOSE, 0, None))
            return orig_close(*a, **kw)
        signer.sign_close = sign_close

        orig = {k: getattr(device, k) for k in
                ("receive", "claim", "sent", "update", "transmit",
                 "dev_norm", "change")}
        self._claimed = None

        def receive(frame, at):
            orig_adv(at)
            self.ev.append((OP_RX, at, 0, 0, bytes(frame)))
            orig["receive"](frame, at)

        def claim(at):
            orig_adv(at)
            page = orig["claim"](at)
            self._claimed = (at, page)
            return page

        def sent(ok, at):
            c_at, page = self._claimed
            assert c_at == at, "a claim and its sent() at different instants"
            self.ev.append((OP_OFFER, at, 1 if ok else 0, 0,
                            None if page is None else bytes(page)))
            self.pages += page is not None
            self._claimed = None
            orig["sent"](ok, at)

        def update(at, value, dt, end=None):
            if end is not None and end != at:
                raise ValueError("the C runner replays updates ending at "
                                 "their processing instant only")
            orig_adv(at)
            self.ev.append((OP_UPDATE, at, value, dt, None))
            orig["update"](at, value, dt, end)

        def transmit(at):
            orig_adv(at)
            self.ev.append((OP_TRANSMIT, at, 0, 0, None))
            orig["transmit"](at)

        def dev_norm(at, value):
            orig_adv(at)
            self.ev.append((OP_DEVNORM, at, value, 0, None))
            orig["dev_norm"](at, value)

        def change(at, **fields):
            if set(fields) != {"vouch"}:
                raise ValueError("the C runner replays vouch changes only")
            orig_adv(at)
            self.ev.append((OP_VOUCH, at, fields["vouch"], 0, None))
            orig["change"](at, **fields)

        device.receive = receive
        device.claim = claim
        device.sent = sent
        device.update = update
        device.transmit = transmit
        device.dev_norm = dev_norm
        device.change = change

    def advance(self, at):
        self._advance(at)
        self.ev.append((OP_ADVANCE, at, 0, 0, None))


# ── Scenarios ───────────────────────────────────────────────────────────────


def _params_obj(bench_params, sp, period):
    return {"model": bench_params.to_obj(), "session": sp.to_obj(),
            "period": period}


def loss_ride(name, seconds, *, seed, t_code, carriage="0x0B", power=None,
              loss=None):
    """An honest ride on the rig under seeded loss: open at once, the rig's
    keepalives, a close at `seconds` and 90 s for the release."""
    r = rig.Rig(seed=seed, t_code=t_code, carriage=carriage, loss=loss,
                power=power, deterministic_keys=True)
    rec = Recorder(r.device)
    r.open()
    r.run(seconds)
    s = [x for x in r.dv.sessions if x.state == "active"][0]
    r.close(s)
    r.run(90)
    # The honest-ride properties, on the reference run.
    why = (name, s.verdicts, s.f_used)
    if s.f_used != 0 or r.charged() != 0:
        raise SystemExit("%s: a genuine page was charged: %r" % why)
    if s.denied or s.clock_fault or s.close is None or s.final is None:
        raise SystemExit("%s: not an honest closed ride: %r" % why)
    for cp in s.checkpoints:
        lt = r.device.latched[cp.tick]
        if cp.accumulator != lt.energy or cp.epoch != lt.epoch:
            raise SystemExit("%s: checkpoint %d is not the latch" % (name,
                                                                     cp.tick))
    if not s.checkpoints:
        raise SystemExit("%s: no verified checkpoint" % name)
    sp = r.hooks.p
    return {"name": name, "rec": rec,
            "state": gen.state_to_obj(gen.trainer_state()),
            "period": r.period, "update_period": r.period,
            "floor": sp.floor_t_code, "budget": sp.budget16,
            "params": r.device.p, "sp": sp,
            "summary": "%d checkpoints verified, %d pages offered, F used 0"
                       % (len(s.checkpoints), rec.pages)}


def script(name, events, *, carriage="power", verifiers=None,
           session_params=None, state=None, expect=()):
    """A run_script-format scenario (tools/ant_provenance_session.py),
    replayed with the same dispatch as run_script, recorded."""
    preset, period = session.CARRIAGES[carriage]
    sp = session.SessionParams(**{**preset().to_obj(),
                                  **(session_params or {})})
    st = state or gen.trainer_state()
    # The device mutates its state object as it runs: the C device boots
    # from the state as it was at boot.
    boot_state = gen.state_to_obj(st)
    bench = session.SessionBench(
        session_params=sp, state=st, identity=gen.identity(),
        update_period=period)
    rec = Recorder(bench.device)
    clients, opens = {}, {}
    for vname, v in (verifiers or {"A": {}}).items():
        clients[vname] = session.VerifierClient(
            session.session_key(v.get("key", "verifier-0")),
            v.get("t_code", 3),
            bytes.fromhex(v.get("context", bytes(range(0xA0, 0xAF)).hex())))
        opens[vname] = []
    history = bench.layer.history
    dev = bench.device
    last = 0
    for ev in events:
        at, op = ev["at"], ev["op"]
        if at < last:
            raise ValueError("%s: events out of order at %d" % (name, at))
        last = at
        if op == "open":
            c = clients[ev["verifier"]]
            c.reset()
            opens[ev["verifier"]].append(len(history))
            bench.rx_all(at, c.open_frames(ev["tid"]), ev.get("gap", 0))
        elif op == "ctl":
            c = clients[ev["verifier"]]
            if c.keys is None:
                s = bench.opened_for(c, opens[ev["verifier"]][-1])
                c.accept_opening(s.statement, bench.identity)
            tag = bytes.fromhex(ev["tag"]) if "tag" in ev else None
            bench.rx(at, c.control(ev["sub_op"], ev["counter"],
                                   ev.get("tid", 0), ev.get("t_code", 0),
                                   slot=ev.get("slot"), tag=tag))
        elif op == "frame":
            bench.rx(at, bytes.fromhex(ev["frame"]))
        elif op == "offers":
            bench.offer_run(at, ev["count"], ev.get("period", period),
                            ev.get("ok", True))
        elif op == "update":
            dev.update(at, ev["value"], ev["dt"])
        elif op == "transmit":
            dev.transmit(at)
        elif op == "dev_norm":
            dev.dev_norm(at, ev["value"])
        elif op == "vouch":
            dev.change(at, vouch=ev["value"])
        elif op == "advance":
            rec.advance(at)
        else:
            raise ValueError("%s: unknown op %r" % (name, op))
    # What the scenario is for: each (event, detail) must be in the model's
    # log (tools/ant_provenance_session.py's log events), so a script that
    # stopped exercising its rule fails here, before anything is written.
    for want in expect:
        if not any(e[1] == want[0] and e[2] == want[1] for e in bench.log):
            raise SystemExit("%s: the reference log has no %r" % (name, want))
    return {"name": name, "rec": rec, "state": boot_state, "period": period,
            "update_period": period, "floor": sp.floor_t_code,
            "budget": sp.budget16, "params": dev.p, "sp": sp,
            "log": bench.log, "summary": "%d pages offered" % rec.pages}


def ride_events(start, end, period, value=200, every=4, offers_ok=True):
    """A measuring device's steady events from `start` to `end`: an update
    and a transmit each period, one provenance slot every `every`."""
    out = []
    at = start
    n = 0
    while at <= end:
        out.append({"at": at, "op": "update", "value": value, "dt": period})
        out.append({"at": at, "op": "transmit"})
        n += 1
        if n % every == 0:
            out.append({"at": at, "op": "offers", "count": 1,
                        "ok": offers_ok})
        at += period
    return out


def merge(*lists):
    """Time-ordered merge; equal instants keep list order (stable)."""
    out = []
    for i, lst in enumerate(lists):
        out += [(e["at"], i, j, e) for j, e in enumerate(lst)]
    out.sort(key=lambda x: (x[0], x[1], x[2]))
    return [x[3] for x in out]


P = session.POWER_PERIOD


def opened(t=S, tid=1, verifier="A"):
    return {"at": t, "op": "open", "verifier": verifier, "tid": tid}


def ctl(at, sub_op, counter, tid=0, verifier="A", **kw):
    e = {"at": at, "op": "ctl", "verifier": verifier, "sub_op": sub_op,
         "counter": counter, "tid": tid}
    e.update(kw)
    return e


def spare(at, counter, tid, slot=0, tag=bytes((0x5A, 0xA5, 0x5A, 0xA5))):
    """A SESSION_CTL frame with the spare sub-op 3, built raw (the codec
    refuses to build one: it is dropped before its MAC)."""
    b3 = (slot << 7) | (3 << 5) | (counter & 7)
    frame = bytes([pv.PAGE_TRANSFER, 0x00, (pv.OP_SESSION_CTL << 4) | tid,
                   b3]) + tag
    return {"at": at, "op": "frame", "frame": frame.hex()}


def resend(at, *, slot, toggle, mask, tid, kind=pv.KIND_CLOSE):
    """A RESEND request (12.3.3 op 3): kind, toggle, slot, the frame mask."""
    b3 = (kind << 6) | (toggle << 5) | (slot << 4)
    frame = bytes([pv.PAGE_TRANSFER, 0x00, (pv.OP_RESEND << 4) | tid, b3])
    frame += mask.to_bytes(4, "little")
    return {"at": at, "op": "frame", "frame": frame.hex()}


def rules():
    """The scripted SESSION_CTL and notice scenarios."""
    KA, CL, ST = pv.SUBOP_KEEPALIVE, pv.SUBOP_CLOSE, pv.SUBOP_SET_T
    out = []
    w = 40 * S                       # the open is out well before this
    base = ride_events(P, 120 * S, P)

    # Replay and lost ACK: an accepted keepalive repeated with the same and
    # a new transfer id (rule 3: the transfer id is not content) - one
    # re-sent echo per 4 s, the rest ignored; then a fresh counter.
    out.append(script("ctl-replay-and-lost-ack", merge(base, [
        opened(), ctl(w, KA, 1, tid=1), ctl(w + 1000, KA, 1, tid=1),
        ctl(w + 2 * S, KA, 1, tid=2), ctl(w + 6 * S, KA, 1, tid=3),
        ctl(w + 7 * S, KA, 1, tid=3), ctl(w + 12 * S, KA, 2, tid=4)]),
        expect=[("duplicate", [0, 1]), ("duplicate_suppressed", [0]),
                ("accepted", [0, "keepalive", 2, 3328])]))

    # The window: six counters lost, the seventh and eighth ahead accepted;
    # after seven lost frames the next carries the last accepted counter's
    # bits with a new tag (not a duplicate); and the spare sub-op dropped
    # before its MAC (no counter advance, no reply, no charge).
    out.append(script("ctl-window-and-spare", merge(base, [
        opened(), ctl(w, KA, 1, tid=1), ctl(w + 2 * S, KA, 8, tid=2),
        ctl(w + 4 * S, KA, 16, tid=3), spare(w + 6 * S, 17, tid=4),
        spare(w + 8 * S, 17, tid=5, tag=bytes(4)),
        ctl(w + 10 * S, KA, 17, tid=6)]),
        expect=[("accepted", [0, "keepalive", 8, 2688]),
                ("accepted", [0, "keepalive", 16, 2816]),
                ("accepted", [0, "keepalive", 17, 3200])]))

    # Six ahead: a server six counters ahead of the last confirmed one
    # repeats its most recent frame; the device accepts it at the
    # seventh candidate, then the older unconfirmed frame fails (charged).
    out.append(script("ctl-six-ahead", merge(base, [
        opened(), ctl(w, KA, 1, tid=1), ctl(w + 2 * S, KA, 7, tid=2),
        ctl(w + 2 * S + 1000, KA, 7, tid=2), ctl(w + 4 * S, KA, 6, tid=3),
        ctl(w + 6 * S, KA, 8, tid=4)]),
        expect=[("accepted", [0, "keepalive", 7, 2688]),
                ("duplicate", [0, 7]), ("failed", [0, 0, 14, 1]),
                ("accepted", [0, "keepalive", 8, 2944])]))

    # A forged flood: F_dev failures end the session with a terminal notice
    # (end_reason 1); later frames are dropped (no open session); the slot
    # frees once the notice's copies are out and a new open succeeds.
    # 300 ms apart: inside the per-slot keepalive limit (4 per second),
    # which would otherwise drop the excess before any CMAC.
    # Every eighth frame is a genuine keepalive, and each verifies until
    # the cap (the design's "forged SESSION_CTL frames at 4 Hz: every
    # genuine frame sent before the cap still verifies").
    flood, n = [], 0
    for i in range(64 + 8):
        at = w + i * 9830
        if i % 9 == 8:
            n += 1
            flood.append(ctl(at, KA, n, tid=i % 16))
        else:
            flood.append(ctl(at, KA, n + 1 + (i % 5), tid=i % 16,
                             tag="%08x" % (0xDEAD0000 + i)))
    tail = (64 + 8) * 9830 + w
    out.append(script("ctl-forged-flood-to-f-dev", merge(
        ride_events(P, tail + 80 * S, P), [opened()], flood,
        [ctl(tail + 4 * S, KA, 1, tid=1), opened(tail + 40 * S, tid=7,
                                                   verifier="B")]),
        verifiers={"A": {}, "B": {"key": "verifier-1"}},
        expect=[("accepted", [0, "keepalive", 7, 3750]),
                ("failed", [0, 0, 8, 64]), ("terminal", [0, 1, 30]),
                ("opened", [0, 3, 2])]))

    # Set T: granted (takes effect at the first boundary of the new T),
    # repeated (the stored T-change notice), replaced while pending (R64),
    # refused below the floor on FE-C, refused over the budget with a
    # second session.
    out.append(script("set-t-granted-replaced-refused", merge(
        ride_events(P, 175 * S, P), [
            opened(), ctl(w, ST, 1, tid=1, t_code=1),
            ctl(w + 1000, ST, 1, tid=1, t_code=1),
            ctl(w + 20 * S, ST, 2, tid=2, t_code=3),
            ctl(w + 20 * S + 5000, ST, 3, tid=3, t_code=0),
            opened(w + 40 * S, tid=4, verifier="B"),
            ctl(w + 90 * S, ST, 4, tid=5, t_code=0),
            ctl(w + 100 * S, KA, 5, tid=6),
            ctl(w + 110 * S, ST, 1, tid=7, t_code=0, verifier="B"),
            ctl(w + 112 * S, ST, 2, tid=8, t_code=2, verifier="B")]),
        verifiers={"A": {"t_code": 2}, "B": {"key": "verifier-1",
                                             "t_code": 0}},
        expect=[("t_change", [0, 1, 1, 0, 22]), ("duplicate", [0, 1]),
                ("t_change", [0, 2, 3, 0, 32]), ("t_change", [0, 3, 0, 0, 31]),
                ("opened", [1, 3, 2]), ("t_change", [1, 1, 3, 1, 80]),
                ("t_change", [1, 2, 3, 1, 80])]))
    out.append(script("set-t-refused-below-floor-fec", merge(
        ride_events(session.FEC_PERIOD, 100 * S, session.FEC_PERIOD, every=5),
        [opened(), ctl(w, ST, 1, tid=1, t_code=0),
         ctl(w + 10 * S, ST, 2, tid=2, t_code=2)]), carriage="fec",
        expect=[("t_change", [0, 1, 3, 1, 24]),
                ("t_change", [0, 2, 2, 0, 28])]))

    # Two slots: both close one after the other (two held closes, first
    # passes in acceptance order, repairs alternate); a duplicate close is
    # answered from the stored echo and final page; a keepalive and a set T
    # for a held slot are dropped before any MAC; a wrong release counter
    # is dropped; a forged release is charged; the true release frees the
    # slot; slot 1's close expires after its 5 min hold.
    # (RESENDs of both held closes after their first passes: the repairs
    # alternate, one frame from each, R46. The objects so far are the two
    # opening statements and the two closes: transfer toggles 0, 1, 0, 1.)
    two = merge(ride_events(P, 460 * S, P), [
        opened(), opened(w, tid=2, verifier="B"),
        ctl(w + 40 * S, KA, 1, tid=3), ctl(w + 41 * S, KA, 1, tid=4,
                                           verifier="B"),
        ctl(w + 50 * S, CL, 2, tid=5), ctl(w + 50 * S + 2000, CL, 2, tid=6,
                                           verifier="B"),
        resend(w + 105 * S, slot=0, toggle=0, mask=0b111, tid=7),
        resend(w + 105 * S + 1000, slot=1, toggle=1, mask=0b111, tid=8),
        ctl(w + 110 * S, CL, 2, tid=9),
        ctl(w + 111 * S, KA, 3, tid=10), ctl(w + 112 * S, ST, 3, tid=11,
                                             t_code=1),
        ctl(w + 113 * S, CL, 4, tid=12),
        ctl(w + 114 * S, CL, 3, tid=13, tag="01020304"),
        ctl(w + 120 * S, CL, 3, tid=14)])
    out.append(script("close-two-slots-release-and-expiry", two,
                      verifiers={"A": {"t_code": 1},
                                 "B": {"key": "verifier-1", "t_code": 1}},
                      expect=[("closed", [0, 2, 45, 17978, 0, 3, 0]),
                              ("closed", [1, 2, 45, 17978, 0, 4, 0]),
                              ("duplicate", [0, 2]), ("dropped", [0, "held"]),
                              ("failed", [0, 1, 3, 1]), ("released", [0, 3]),
                              ("close_expired", [1])]))

    # F_dev spans the close (R68): failed releases while the close is held
    # count with the session's earlier failures; at F_dev K_v2d goes, the
    # close stays held, a duplicate of the close is still answered from the
    # stored echo and final page, and a true release is no longer possible.
    pre = [ctl(w + 2 * S + i * 9830, KA, 2, tid=i % 16, tag="%08x" % (
        0xBAD00000 + i)) for i in range(10)]
    rel = [ctl(w + 20 * S + i * 2000, CL, 3, tid=i % 16, tag="%08x" % (
        0xFEED0000 + i)) for i in range(54)]
    tail = w + 20 * S + 54 * 2000
    out.append(script("close-held-f-dev", merge(ride_events(P, 200 * S, P), [
        opened(), ctl(w, KA, 1, tid=1)], pre, [ctl(w + 10 * S, CL, 2, tid=2)],
        rel, [ctl(tail + 5 * S, CL, 2, tid=2), ctl(tail + 10 * S, CL, 3,
                                                   tid=3)]),
        expect=[("failed", [0, 1, 3, 64]), ("keys_destroyed", [0]),
                ("duplicate", [0, 2])]))

    # The idle timeout: no control frame for 300 s ends the session with a
    # terminal notice (end_reason 2) whose effective tick is the last tick
    # latched; a coasting device (no updates, transmits only) still latches
    # (point 2) and keeps its checkpoints.
    coast = []
    at = P
    while at <= 420 * S:
        if at < 100 * S:
            coast.append({"at": at, "op": "update", "value": 180, "dt": P})
        coast.append({"at": at, "op": "transmit"})
        if (at // P) % 4 == 0:
            coast.append({"at": at, "op": "offers", "count": 1})
        at += P
    out.append(script("idle-timeout-through-a-coast", merge(coast, [
        opened(), ctl(w, KA, 1, tid=1)]), verifiers={"A": {"t_code": 1}},
        expect=[("terminal", [0, 2, 169])]))

    # The 8 h lifetime: keepalives every 250 s keep it from idling; it ends
    # with end_reason 3. Sparse events (a transmit and a slot every 64 s).
    life = [opened()]
    at = P
    while at < 64 * S:              # the opening statement goes out
        life.append({"at": at, "op": "transmit"})
        life.append({"at": at, "op": "offers", "count": 1})
        at += P
    at = 64 * S
    k = 1
    while at <= 8 * 3600 * S + 300 * S:
        life.append({"at": at, "op": "transmit"})
        life.append({"at": at, "op": "offers", "count": 3, "period": P})
        if at % (256 * S) == 0 and at < 8 * 3600 * S:
            life.append(ctl(at + 3 * P, KA, k, tid=k % 16))
            k += 1
        at += 64 * S
    out.append(script("lifetime-eight-hours", sorted(
        life, key=lambda e: e["at"]), verifiers={"A": {"t_code": 3}},
        expect=[("terminal", [0, 3, 14399])]))

    # State notices: a dev_norm drift past the threshold bumps the epoch
    # (a state notice at the next latch); bumps in three successive
    # intervals with no slot offered coalesce to the newest (R76); a
    # close right after a vouch change in the same tick raises no notice
    # for the closing session (R71) and its close carries the epoch, the
    # vouch since open (the excursion set and cleared) and the dev_norm
    # range (R72).
    sn = merge(ride_events(P, 30 * S, P), ride_events(
        30 * S + P, 130 * S, P, offers_ok=True), [
        opened(), {"at": w + 3 * S, "op": "dev_norm", "value": 20},
        {"at": w + 20 * S, "op": "dev_norm", "value": 40},
        {"at": w + 22 * S, "op": "dev_norm", "value": 60},
        {"at": w + 24 * S, "op": "dev_norm", "value": 70},
        {"at": w + 40 * S, "op": "vouch", "value": 0x02},
        {"at": w + 44 * S, "op": "vouch", "value": 0x00},
        {"at": w + 60 * S + 100, "op": "dev_norm", "value": 10},
        ctl(w + 60 * S + 200, CL, 1, tid=1)])
    # No slot offered between the three bumps: drop those offers.
    sn = [e for e in sn if not (e["op"] == "offers" and
                                w + 19 * S < e["at"] < w + 30 * S)]
    out.append(script("state-notices-coalesce-and-the-close-latch", sn,
                      verifiers={"A": {"t_code": 0}},
                      expect=[("state", [0, 1, 22]), ("state_replaced", [0, 1]),
                              ("state", [0, 4, 33]), ("state", [0, 6, 43]),
                              ("closed", [0, 1, 50, 19975, 7, 2, 1])]))

    # A close is never refused (rule 5): accepted while a certificate is
    # being sent (it pre-empts it, which then resumes), while another
    # verifier's half-sent OPEN_SESSION holds the reassembly buffer, and
    # 5 s after a statement signature; and a close while a set T is pending
    # cancels it (R80) and latches at acceptance.
    other = session.VerifierClient(session.session_key("verifier-2"), 3)
    half = pv.split_request(pv.OP_OPEN_SESSION, 9, other.request().payload())
    nonce = bytes(range(0x30, 0x40))
    stmt = pv.split_request(pv.OP_GET_STATEMENT, 11,
                            pv.get_statement_payload(nonce))
    cert = bytes([pv.PAGE_TRANSFER, 0x00, (pv.OP_GET_CERT << 4) | 5]) + \
        bytes(5)
    tr = merge(ride_events(P, 300 * S, P), [
        opened(), opened(w, tid=2, verifier="B"),
        ctl(w + 40 * S, KA, 1, tid=3), ctl(w + 41 * S, KA, 1, tid=4,
                                           verifier="B"),
        {"at": w + 50 * S, "op": "frame", "frame": cert.hex()},
        ctl(w + 54 * S, CL, 2, tid=6)] + [
        {"at": w + 100 * S + i * 1000, "op": "frame", "frame": f.hex()}
        for i, f in enumerate(half[:8])] + [
        ctl(w + 101 * S, ST, 2, tid=7, t_code=1, verifier="B"),
        ctl(w + 101 * S + 3000, CL, 3, tid=8, verifier="B")] + [
        {"at": w + 150 * S + i * 1000, "op": "frame", "frame": f.hex()}
        for i, f in enumerate(stmt)])
    out.append(script("close-during-transfers-and-a-pending-set-t", tr,
                      verifiers={"A": {"t_code": 3},
                                 "B": {"key": "verifier-1", "t_code": 3}},
                      expect=[("closed", [0, 2, 47, 18777, 0, 3, 0]),
                              ("t_change", [1, 2, 1, 0, 72]),
                              ("closed", [1, 3, 70, 28215, 0, 4, 0])]))

    # dev_norm unavailable for part of a session: the epoch bumps at each
    # change of availability (rule 4), and the close reports the range of
    # the available values with the unavailable bit (12.1.11).
    dn = merge(ride_events(P, 120 * S, P), [
        opened(), ctl(w, KA, 1, tid=1),
        {"at": w + 10 * S, "op": "dev_norm", "value": -128},
        {"at": w + 20 * S, "op": "dev_norm", "value": 5},
        {"at": w + 30 * S, "op": "dev_norm", "value": -2},
        ctl(w + 40 * S, CL, 2, tid=2)])
    out.append(script("dev-norm-unavailable-range", dn,
                      verifiers={"A": {"t_code": 1}},
                      expect=[("state", [0, 1, 26]), ("state", [0, 2, 31]),
                              ("closed", [0, 2, 40, 15980, 2, 2, 0])]))

    # Vouch set and cleared between the opening manifest's tick and the
    # open's acceptance: it reaches the close's vouch since open (R72).
    vx = merge(ride_events(P, 90 * S, P), [
        {"at": 10 * S + 100, "op": "vouch", "value": 0x02},
        {"at": 10 * S + 200, "op": "vouch", "value": 0x00},
        opened(10 * S + 300), ctl(w, KA, 1, tid=1),
        ctl(w + 20 * S, CL, 2, tid=2)])
    out.append(script("vouch-excursion-before-the-open", vx,
                      expect=[("closed", [0, 2, 30, 11985, 1, 2, 1])]))
    return out


def loss_scenarios():
    def sprint(t):
        if 140 <= t < 156:
            return 900
        return 230

    def coast(t):
        return 0 if 200 <= t < 240 else 210

    return [
        loss_ride("loss-scattered-5", 330, seed=5, t_code=1,
                  loss=rig.Loss(seed=5, scattered=0.05)),
        loss_ride("loss-scattered-8", 330, seed=8, t_code=0,
                  loss=rig.Loss(seed=8, scattered=0.08)),
        loss_ride("loss-crossings", 420, seed=24, t_code=0,
                  loss=rig.Loss(seed=24, scattered=0.06, crossings=True)),
        loss_ride("loss-crossings-fec", 420, seed=25, t_code=1,
                  carriage="fec",
                  loss=rig.Loss(seed=25, scattered=0.06, crossings=True)),
        loss_ride("loss-sprint-end", 300, seed=31, t_code=0, power=sprint,
                  loss=rig.Loss(seed=31, scattered=0.06,
                                clusters=((152, 6, 0.7),))),
        loss_ride("loss-coast", 330, seed=32, t_code=3, power=coast,
                  loss=rig.Loss(seed=32, scattered=0.06,
                                clusters=((205, 30, 0.6),))),
    ]


# ── Rendering ───────────────────────────────────────────────────────────────


def hexbytes(b):
    return ", ".join("0x%02x" % x for x in b)


def cfg_c(sc):
    st = sc["state"]
    ident = gen.identity()
    return ("{ .cls = %d, .fields = %s, .dev_norm = %d, .cal_age_boot = 0x%04x, "
            ".update_period = %d, .firmware = { %s }, .sibling = { %s } }"
            % (st["cls"], glue.fields_c(st), st["dev_norm"],
               glue.cal_age_boot(st.get("calibration")), sc["update_period"],
               hexbytes(ident.firmware.encode()),
               hexbytes(ident.sibling.encode())))


def scenario_c(sc, idx):
    name = "ps%d" % idx
    rec = sc["rec"]
    pool = []
    pool_ix = {}

    def ix(b):
        if b not in pool_ix:
            pool_ix[b] = len(pool)
            pool.append(b)
        return pool_ix[b]

    lines = ["static const struct psv_ev %s_ev[] = {" % name]
    for op, at, a, b, data in rec.ev:
        if at >= 1 << 32:
            raise SystemExit("%s: an instant past 2^32 counts" % sc["name"])
        flag, val, dt, k = 0, 0, 0, 0
        if op == OP_RX:
            k = ix(data)
        elif op == OP_OFFER:
            flag = a | (2 if data is not None else 0)
            k = ix(data) if data is not None else 0
        elif op == OP_UPDATE:
            val, dt = a, b
        elif op == OP_SIGN:
            flag, k = a, b
        elif op in (OP_DEVNORM, OP_VOUCH):
            val = a & 0xFFFF
        lines.append("\t{ %du, %du, 0x%04x, %d, %d, %d }," % (at, dt, val, op,
                                                             flag, k))
    lines.append("};")
    lines.append("static const uint8_t %s_pool[][8] = {" % name)
    for b in pool or [bytes(8)]:
        lines.append("\t{ %s }," % hexbytes(b))
    lines.append("};")
    if rec.eph:
        lines.append("static const uint8_t %s_eph[][32] = {" % name)
        for d in rec.eph:
            lines.append("\t{ %s }," % hexbytes(d.to_bytes(32, "big")))
        lines.append("};")
    mp, sp = sc["params"], sc["sp"]
    entry = ("\t{ .name = \"%s\",\n"
             "\t  .cfg = %s,\n"
             "\t  .floor_t = %d, .budget16 = %d, .f_dev = %d, .sessions = %d,\n"
             "\t  .idle = %du, .lifetime = %du,\n"
             "\t  .hold_ms = %du, .sign_ms = %du, .open_ms = %du, "
             ".status_ms = %du, .dup_ms = %du,\n"
             "\t  .resend_max = %d, .keepalive_per_s = %d, .burst = %d, "
             ".refill = %d,\n"
             "\t  .notice = %d, .echo = %d, .final = %d,\n"
             "\t  .ev = %s_ev, .n_ev = ARRAY_SIZE(%s_ev), .pool = %s_pool,\n"
             "\t  .eph = %s, .n_eph = %d },"
             % (sc["name"], cfg_c(sc), sc["floor"], sc["budget"], sp.f_dev,
                sp.sessions, sp.idle, sp.lifetime,
                mp.hold * 1000 // S, mp.sign_window * 1000 // S,
                mp.open_window * 1000 // S, mp.status_interval * 1000 // S,
                mp.dup_reply_interval * 1000 // S, mp.resend_cap,
                mp.keepalives_per_s, mp.bucket_burst, mp.bucket_refill_per_s,
                mp.notice_repeats, mp.echo_repeats, mp.final_repeats,
                name, name, name,
                ("%s_eph" % name) if rec.eph else "NULL", len(rec.eph)))
    return lines, entry


def render() -> str:
    scs = loss_scenarios() + rules()
    ident = gen.identity()
    body = []
    entries = []
    for i, sc in enumerate(scs):
        lines, entry = scenario_c(sc, i)
        body += ["/* %s: %s */" % (sc["name"], sc["summary"])] + lines + [""]
        entries.append(entry)
    head = [
        "/* SPDX-License-Identifier: Apache-2.0 */",
        "/*",
        " * prov_session_vectors.h - GENERATED by tools/gen_prov_session_c_vectors.py",
        " * from the reference device (tools/ant_provenance_model.py with",
        " * tools/ant_provenance_session.py); do not edit. The differential",
        " * session vectors: radiant/tests/prov_session_runner.c feeds each",
        " * scenario's inputs to the C device and compares every offered page.",
        " */",
        "",
        "#ifndef PROV_SESSION_VECTORS_H_",
        "#define PROV_SESSION_VECTORS_H_",
        "",
        "#include <stdint.h>",
        "",
        "#include <zephyr/sys/util.h>",
        "",
        "#include <radiant/radiant_profile_provenance.h>",
        "",
        "enum { PSV_RX = %d, PSV_OFFER, PSV_UPDATE, PSV_TRANSMIT, PSV_SIGN, "
        "PSV_TIMER, PSV_ADVANCE, PSV_DEVNORM, PSV_VOUCH };" % OP_RX,
        "enum { PSV_SIGN_PLAIN = 0, PSV_SIGN_OPEN = 1, PSV_SIGN_CLOSE = 2 };",
        "",
        "/* One device input or offered slot. at: 32,768 Hz counts. RX: pool[k]",
        " * is the frame. OFFER: flag bit 0 the write was accepted, bit 1 a page",
        " * was offered (pool[k]). UPDATE: val watts over dt counts ending at at.",
        " * SIGN: flag the kind, k the open's eph index. DEVNORM, VOUCH: val. */",
        "struct psv_ev {",
        "\tuint32_t at;",
        "\tuint32_t dt;",
        "\tuint16_t val;",
        "\tuint8_t  op;",
        "\tuint8_t  flag;",
        "\tuint16_t k;",
        "};",
        "",
        "struct psv_scenario {",
        "\tconst char *name;",
        "\tstruct radiant_profile_prov_cfg cfg;",
        "\tuint8_t  floor_t, budget16, f_dev, sessions;",
        "\tuint32_t idle, lifetime;",
        "\tuint32_t hold_ms, sign_ms, open_ms, status_ms, dup_ms;",
        "\tuint8_t  resend_max, keepalive_per_s, burst, refill;",
        "\tuint8_t  notice, echo, final;",
        "\tconst struct psv_ev *ev;",
        "\tsize_t n_ev;",
        "\tconst uint8_t (*pool)[8];",
        "\tconst uint8_t (*eph)[32];",
        "\tsize_t n_eph;",
        "};",
        "",
        "/* The device: the set-1 identity (tools/gen_provenance_vectors.py). */",
        "static const uint8_t psv_device_priv[32] = { %s };"
        % hexbytes(ident.device_d.to_bytes(32, "big")),
        "static const uint8_t psv_cert[120] = { %s };"
        % hexbytes(ident.certificate.encode()),
        "static const uint8_t psv_serving[4] = { %s };"
        % hexbytes(ident.serving.encode()),
        "#define PSV_BOOT_COUNTER %du" % ident.boot_counter,
        "",
    ]
    tail = ["static const struct psv_scenario psv_scenarios[] = {"] + entries + \
        ["};", "", "#endif /* PROV_SESSION_VECTORS_H_ */", ""]
    return "\n".join(head + body + tail)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--check", action="store_true",
                    help="exit 1 if the header is stale")
    args = ap.parse_args(argv)
    text = render()
    if args.check:
        try:
            with open(OUT, encoding="utf-8", newline="") as f:
                cur = f.read()
        except OSError:
            cur = None
        if cur != text:
            print("%s is stale: run tools/gen_prov_session_c_vectors.py"
                  % OUT_REL)
            return 1
        print("%s is up to date" % OUT_REL)
        return 0
    with open(OUT, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print("wrote %s" % OUT_REL)
    return 0


if __name__ == "__main__":
    sys.exit(main())
