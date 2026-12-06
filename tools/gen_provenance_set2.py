#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generate provenance vector set 2 (tools/vectors/provenance/set2/): the
VERIFIER's vectors (package 4b-verifier).

    python tools/gen_provenance_set2.py            write the files
    python tools/gen_provenance_set2.py --check    exit 1 if any is stale
    python tools/gen_provenance_set2.py --freeze   rewrite set2/FROZEN
    python tools/gen_provenance_set2.py --capture  capture session inputs

`--check` and the plain run never touch a session's INPUTS: they read them
from sessions.json (the device pages, arrivals and server sends, with the
policy and SessionParams as literals) and derive only the expectations, so
a later change to a provisional default or to the device's scheduling
cannot move a frozen byte. `--capture` re-records the inputs from the rig.

Set 1 pins what a device sends; set 2 pins what a verifier that claims
docs/radiant-provenance-spec.md section 12 does with what it receives:

  * candidates.json  the pinned candidate generator (12.2.1) and the page
                     budget (12.2.2): pages judged against a stated session
                     state and D_hi, every candidate tried in order, which
                     one verified, what was charged, the state after;
  * notices.json     the resolution and effect of state, T-change, start,
                     terminal, echo and final pages (12.2.1 notices);
  * mapping.json     the time mapping as an interval (12.2.5): bounds,
                     drift widening, D_hi, emptiness;
  * sessions.json    whole sessions as the server saw them (what it sent
                     and when, what arrived and when), with every outcome
                     and the verdicts: an independent verifier replays the
                     inputs and must produce the outputs.

The session inputs were produced by the model device
(tools/ant_provenance_model.py) with package 4b-device's session layer
(tools/ant_provenance_session.py) on the rig (tools/ant_provenance_rig.py):
they are fixed input bytes here, not a claim about device behaviour (set 1
and package 4b-device own that). Keys are published development keys: the
verifier's and the device's from set 1, the device-ephemeral keys from the
session module (all registered in tools/ant_provenance_devkeys.py). Session
MAC keys in the unit cases are fixed 16-byte strings.

THE SET IS FROZEN: set2/FROZEN holds the SHA-256 of every file and
tools/test_provenance_set2.py fails when one no longer matches. A change to
any frozen byte needs the owner. PROVISIONAL VALUES (ADR 0026) are explicit:
every case and session carries the VerifierPolicy it ran with.
"""

from __future__ import annotations

import argparse
import dataclasses
import hashlib
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_rig as rig  # noqa: E402
import ant_provenance_session as session_layer  # noqa: E402
import ant_provenance_verifier as ver  # noqa: E402
import gen_provenance_vectors as g1  # noqa: E402

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_DIR = os.path.join(REPO, "tools", "vectors", "provenance", "set2")
FROZEN = os.path.join(OUT_DIR, "FROZEN")
SET = "radiant-provenance-vectors/2"
FILES = ("candidates.json", "notices.json", "mapping.json", "sessions.json")

K = bytes(range(16))                     # K_d2v of the unit cases
KV = bytes(range(16, 32))                # K_v2d of the unit cases
T0 = 10 ** 9
US = ver.US
# Conformance M1: every provisional value a vector depends on is a literal
# here and in the vector, never a module default that phase C may move.
POLICY = ver.VerifierPolicy(F=16, R=64,
                            power_bound=((60, 2000), (300, 1500),
                                         (None, 1000)),
                            td_bound=1000, drift_ppm=500, buffer_pages=64,
                            fetch_timeout_s=150)
SESSION_PARAMS = {
    "0x0B": {"floor_t_code": 0, "budget16": 9, "f_dev": 64, "sessions": 2,
             "idle": 300 * 32768, "lifetime": 8 * 3600 * 32768},
    "fec": {"floor_t_code": 1, "budget16": 4, "f_dev": 64, "sessions": 2,
            "idle": 300 * 32768, "lifetime": 8 * 3600 * 32768},
}


def hx(b) -> str:
    return bytes(b).hex()


# The session vectors name set 1's published keys (the verifier's ephemeral
# key derives their session keys); registered in ant_provenance_devkeys.
SESSION_KEY_NAMES = ("verifier-ephemeral-0", "device")


def published_public_keys() -> dict:
    """{compressed public key: name} for set 1's private keys a set 2
    vector relies on (12.1.3 rule 6); the device-ephemeral keys are the
    session module's, published there."""
    return {pv.compressed_of(g1.vector_key(n)): "vector " + n
            for n in SESSION_KEY_NAMES}


# ── The reference harness: one unit case ──────────────────────────────────


def restored(case):
    st = dict(case["state"])
    st["t_sched"] = [tuple(x) for x in st["t_sched"]]
    st["sent"] = [tuple(x) for x in st.get("sent", ())]
    return ver.VerifierSession.restored(
        k_d2v=bytes.fromhex(case["k_d2v"]), k_v2d=bytes.fromhex(case["k_v2d"]),
        policy=ver.VerifierPolicy.from_obj(case["policy"]), **st)


def state_obj(s: ver.VerifierSession) -> dict:
    return {"b": s.b, "t_a": s.t_a, "a_b": s.a_b % (1 << 32), "e_b": s.e_b,
            "t_sched": [list(x) for x in s.t_sched],
            "pending_t": None if s.pending_t is None else list(s.pending_t),
            "confirmed_wo_notice": s.confirmed_wo_notice,
            "start_verified": s.start_verified, "f_used": s.f_used,
            "confirmed": s.confirmed, "buffering": s.buffering,
            "state_notices": [list(x) for x in s.state_notices],
            "verdicts": [v[1] for v in s.verdicts], "wants": s.wants()}


def run_case(case) -> dict:
    """Replay one unit case: each page is judged at its arrival; a page
    with `d_hi` first gets a fresh mapping whose only bound makes D_hi at
    that arrival exactly `d_hi` (C64); otherwise the case's `bounds`
    stand. Returns {outcomes, state}."""
    s = restored(case)
    for kind, v, ref in case.get("bounds", ()):
        (s.mapping.add_lower if kind == "lower" else s.mapping.add_upper)(
            v, ref)
    outs = []
    for arrival, d_hi, page in case["pages"]:
        if d_hi is not None:
            s.mapping = ver.TimeMapping(s.p.drift_ppm)
            s.set_d_hi(arrival, d_hi)
        if case.get("unbuffer"):
            s.buffering = None
        outs.extend(o.to_obj() for o in s.on_page(bytes.fromhex(page),
                                                  arrival))
    return {"outcomes": outs, "state": state_obj(s)}


def case(name, covers, state, pages, *, policy=POLICY, bounds=(),
         unbuffer=False):
    c = {"name": name, "covers": covers, "k_d2v": hx(K), "k_v2d": hx(KV),
         "policy": policy.to_obj(), "carriage": ver.ANT.to_obj(),
         "state": state, "bounds": [list(b) for b in bounds],
         "pages": [[a, d, hx(p)] for a, d, p in pages]}
    if unbuffer:
        c["unbuffer"] = True
    c["expect"] = run_case(c)
    return c


def base_state(**kw):
    st = {"slot": 0, "equipment": pv.CLASS_TRAINER, "b": 1000, "t_a": 1000,
          "a_b": 50_000, "e_b": 4, "t_sched": [[0, 0]]}
    st.update(kw)
    return st


def ckpt(tick, code, acc, epoch, slot=0):
    return pv.checkpoint_page(K, pv.CheckpointInput(slot, tick, code,
                                                    acc % (1 << 32), epoch))


def notice(mi):
    return pv.notice_page(K, mi)


def at_tick(t):
    """D_hi for a page judged when L is tick `t`."""
    return t * 128 + 64


def flip(page, i, bit=1):
    p = bytearray(page)
    p[i] ^= bit
    return bytes(p)


def with_tag(page, n):
    return bytes(page[:4]) + n.to_bytes(4, "little")


# ── candidates.json ───────────────────────────────────────────────────────


def candidate_cases() -> list:
    out = []
    out.append(case(
        "first-checkpoint-at-start-notice-tick", "12.2.1 start notice sets "
        "b = t0 - 2^c; the first checkpoint verifies on its first candidate "
        "with the opening statement as energy base; nothing charged",
        base_state(t_sched=[[0, 3]], start_verified=False,
                   any_checkpoint=False),
        [(T0, at_tick(1010), notice(pv.TChangeInput(0, 1016, 3, 0, 0, 0))),
         (T0 + 16 * US, at_tick(1017), ckpt(1016, 3, 54_000, 4))]))
    out.append(case(
        "index-limit-31", "12.2.1 step 2: n = 31 intervals yields a "
        "candidate", base_state(), [(T0, at_tick(1031),
                                     ckpt(1031, 0, 65_500, 4))]))
    out.append(case(
        "index-limit-32-reanchor", "12.2.1 step 2: n = 32 yields none; "
        "nothing evaluated; 12.2.3 re-anchor and buffer, no charge",
        base_state(), [(T0, at_tick(1032), ckpt(1032, 0, 66_000, 4))]))
    out.append(case(
        "tick-later-than-L", "12.2.1 step 2: t > L, no candidate, no charge",
        base_state(), [(T0, at_tick(1009), ckpt(1010, 0, 51_000, 4))]))
    out.append(case(
        "second-epoch-candidate", "12.2.1 step 3: two epoch changes between "
        "checkpoints verify on e2, no charge", base_state(),
        [(T0, at_tick(1004), ckpt(1004, 0, 52_000, 6))]))
    out.append(case(
        "set-t-unconfirmed", "12.2.1 step 1: c then c'; verified under the "
        "new T clears 'unconfirmed' (12.1.10 event 2)",
        base_state(pending_t=[5, 2], sent=[[5, "set_t", T0]],
                   next_counter=6),
        [(T0, at_tick(1020), ckpt(1004, 2, 52_000, 4))]))
    bad = flip(ckpt(1008, 2, 50_100, 4), 4)
    out.append(case(
        "eight-evaluations-in-order", "12.2.1: C = 2 x 2 x 2 = 8, T "
        "outermost, then epoch, then accumulator; one charge",
        base_state(t_a=990, t_sched=[[0, 1]], pending_t=[3, 2],
                   sent=[[3, "set_t", T0]], next_counter=4),
        [(T0, at_tick(1016), bad)]))
    out.append(case(
        "zero-increase-first", "12.2.1 step 4: A1 includes zero (a coast)",
        base_state(), [(T0, at_tick(1001), ckpt(1001, 0, 50_000, 4))]))
    out.append(case(
        "2400-w-2-s-first", "12.2.1: a 2 s interval at 2,400 W verifies on "
        "its first candidate (the bound never removes A1)", base_state(),
        [(T0, at_tick(1001), ckpt(1001, 0, 54_800, 4))]))
    out.append(case(
        "64-s-gap-1100-w-wrap", "12.2.1: a 64 s gap averaging 1,100 W "
        "verifies on the wrap candidate A2 (1,500 W bound past 60 s)",
        base_state(t_sched=[[0, 1]]),
        [(T0, at_tick(1032), ckpt(1032, 1, 50_000 + 70_400, 4))]))
    out.append(case(
        "bound-prunes-wrap", "12.2.1: a 4 s gap; A2 would be 16 kW and is "
        "not tried", base_state(),
        [(T0, at_tick(1002), flip(ckpt(1002, 0, 51_000, 4), 5))]))
    out.append(case(
        "two-wraps-88-s", "12.2.3: 88 s at the 1,500 W bound reaches "
        "131,072 J: re-anchor before any evaluation",
        base_state(t_sched=[[0, 1]]),
        [(T0, at_tick(1044), ckpt(1044, 1, 60_000, 4))]))
    out.append(case(
        "two-wraps-84-s-evaluated", "12.2.3: 84 s is below the two-wrap "
        "test: evaluated", base_state(t_sched=[[0, 1]]),
        [(T0, at_tick(1042), ckpt(1042, 1, 60_000, 4))]))
    out.append(case(
        "replay-one-index-wrap-later", "12.1.9: the full tick is in the MAC; "
        "a page for tick 1000 judged as 1032 fails",
        base_state(b=1010, t_a=1010, a_b=55_000),
        [(T0, at_tick(1032), ckpt(1000, 0, 50_000, 4))]))
    sub = bytearray(ckpt(1001, 0, 50_100, 4))
    sub[1] |= 0x40
    out.append(case(
        "cross-slot-substitution", "a slot 0 page relabelled slot 1 fails",
        base_state(slot=1), [(T0, at_tick(1001), bytes(sub))]))
    out.append(case(
        "state-notice-raises-epoch-base", "12.2.1 notices: a verified state "
        "notice raises e_b for ticks at or after its effective tick",
        base_state(state_notices=[[5, 1003]]),
        [(T0, at_tick(1004), ckpt(1004, 0, 51_000, 5))]))
    forged = ckpt(1002, 0, 50_000, 4)
    out.append(case(
        "duplicates-and-two-failures", "12.2.2: a byte-identical copy of a "
        "verified or failed page costs nothing; 12.2.3: two wholly failed "
        "pages in a row re-anchor",
        base_state(),
        [(T0, at_tick(1001), ckpt(1001, 0, 50_500, 4)),
         (T0, at_tick(1001), ckpt(1001, 0, 50_500, 4)),
         (T0, at_tick(1002), with_tag(forged, 1)),
         (T0, at_tick(1002), with_tag(forged, 1)),
         (T0, at_tick(1002), with_tag(forged, 2)),
         (T0, at_tick(1002), with_tag(forged, 3))]))
    out.append(case(
        "f-exhausted", "12.2.2: F wholly failed pages end the session with "
        "'verification denied' (F = 4 here)",
        base_state(),
        [(T0, at_tick(1002), with_tag(forged, 10 + i)) for i in range(4)],
        policy=dataclasses.replace(POLICY, F=4), unbuffer=True))
    out.append(case(
        "wide-mapping-tightens", "12.2.3: a mapping as wide as the index "
        "span is not a reason to re-anchor: tighten with a keepalive "
        "(V8: no checkpoint is evaluated meanwhile)",
        base_state(),
        [(T0 + 100 * US, None, ckpt(1001, 0, 50_500, 4))],
        bounds=[("lower", T0 - 1000 * ver.US_PER_TICK - 80 * US, T0),
                ("upper", T0 - 1000 * ver.US_PER_TICK, T0)]))
    return out


# ── notices.json ──────────────────────────────────────────────────────────


def notice_cases() -> list:
    out = []
    out.append(case(
        "state-late-copy-own-epoch", "12.2.1: state epoch in "
        "[e_b - 32, e_b + 31]; a verified notice asks for a statement "
        "(12.2.4)", base_state(e_b=40),
        [(T0, at_tick(1000), notice(pv.StateInput(0, 990, 9)))]))
    out.append(case(
        "state-eff-tick-eight-ahead", "12.2.1: effective tick in "
        "(L + 8 - 2^14, L + 8]", base_state(),
        [(T0, at_tick(1000), notice(pv.StateInput(0, 1008, 5)))]))
    out.append(case(
        "state-eff-tick-nine-ahead-fails", "12.2.1: L + 9 resolves 2^14 "
        "earlier and fails", base_state(b=20000, t_a=20000),
        [(T0, at_tick(20000), notice(pv.StateInput(0, 20009, 5)))]))
    out.append(case(
        "state-flipped-field-fails", "a flipped notice field fails its MAC",
        base_state(), [(T0, at_tick(1001),
                        flip(notice(pv.StateInput(0, 1001, 5)), 2))]))
    out.append(case(
        "delayed-t-change-and-start-never-confirm", "12.2.1: a delayed "
        "T-change notice for an earlier set T and the start notice never "
        "confirm a pending set T",
        base_state(pending_t=[9, 1], start_verified=False,
                   sent=[[4, "set_t", T0], [9, "set_t", T0]],
                   next_counter=10),
        [(T0, at_tick(1001), notice(pv.TChangeInput(0, 1004, 1, 0, 0, 4))),
         (T0, at_tick(1001), notice(pv.TChangeInput(0, 1004, 0, 0, 0, 0)))]))
    out.append(case(
        "t-change-refusal", "12.1.10: a refused set T leaves T unchanged and "
        "confirms the counter",
        base_state(pending_t=[9, 0], t_sched=[[0, 2]],
                   sent=[[9, "set_t", T0]], next_counter=10),
        [(T0, at_tick(1001), notice(pv.TChangeInput(0, 1004, 2, 1, 0, 9)))]))
    out.append(case(
        "t-change-granted-schedule", "12.1.10: a granted T takes effect at "
        "its effective tick; old-T checkpoints before it, new-T after",
        base_state(pending_t=[9, 2], sent=[[9, "set_t", T0]],
                   next_counter=10),
        [(T0, at_tick(1001), notice(pv.TChangeInput(0, 1004, 2, 0, 0, 9))),
         (T0, at_tick(1002), ckpt(1002, 0, 50_800, 4)),
         (T0, at_tick(1004), ckpt(1004, 2, 51_600, 4))]))
    out.append(case(
        "confirmed-without-notice-counter", "12.2.1: the counter of a set T "
        "confirmed by a checkpoint stays a candidate until a T-change "
        "notice verifies", base_state(confirmed_wo_notice=6,
                                      sent=[[6, "set_t", T0]],
                                      next_counter=7),
        [(T0, at_tick(1001), notice(pv.TChangeInput(0, 1004, 0, 0, 0, 6)))]))
    out.append(case(
        "terminal-f-dev-denied", "12.1.9: a verified terminal notice with "
        "reason 1 is 'verification denied'", base_state(),
        [(T0, at_tick(1001), notice(pv.TChangeInput(
            0, 1000, 0, 0, 1, pv.COUNTER_TERMINAL)))]))
    out.append(case(
        "terminal-idle-no-finding", "12.1.9: reason 2 ends the session with "
        "no finding", base_state(),
        [(T0, at_tick(1001), notice(pv.TChangeInput(
            0, 1000, 0, 0, 2, pv.COUNTER_TERMINAL)))]))
    reserved = bytearray(notice(pv.TChangeInput(0, 1001, 0, 0, 3,
                                                pv.COUNTER_TERMINAL)))
    reserved[1] |= 0x01
    out.append(case(
        "terminal-reserved-end-reason", "12.1.13: a reserved end_reason is "
        "not evaluated and costs nothing", base_state(),
        [(T0, at_tick(1001), bytes(reserved))]))
    d = 1000 * 128 + 10
    out.append(case(
        "echo-after-the-next-keepalive", "12.2.1: an echo for keepalive k "
        "that arrives after k + 1 was sent still verifies",
        base_state(sent=[[1, "keepalive", T0], [2, "keepalive", T0 + 5]],
                   next_counter=3),
        [(T0 + 100_000, at_tick(1001), notice(pv.EchoInput(0, 1, d)))]))
    out.append(case(
        "echo-replayed-later-counter", "12.2.1: counter bits select among "
        "the last eight sent; a replayed echo fails",
        base_state(sent=[[c, "keepalive", T0] for c in range(1, 11)],
                   next_counter=11),
        [(T0, at_tick(1001), notice(pv.EchoInput(0, 1, 1000 * 128)))]))
    out.append(case(
        "echo-for-set-t-not-evaluated", "12.2.1: an echo naming a set T's "
        "counter is not evaluated", base_state(sent=[[1, "set_t", T0]],
                                               next_counter=2),
        [(T0, at_tick(1001), notice(pv.EchoInput(0, 1, 1000 * 128)))]))
    dc = 1003 * 128 + 5
    out.append(case(
        "final-waits-for-close-echo", "12.2.1: the final page is evaluated "
        "only after the close's echo verifies, at most two evaluations",
        base_state(sent=[[3, "close", T0]], next_counter=4, close_counter=3),
        [(T0 + 10, at_tick(1003),
          notice(pv.FinalInput(0, 3, dc, 51_500, 4))),
         (T0 + 20, None, notice(pv.EchoInput(0, 3, dc)))]))
    return out


# ── mapping.json ──────────────────────────────────────────────────────────


def mapping_cases() -> list:
    def run(ops, ppm=POLICY.drift_ppm):
        m = ver.TimeMapping(ppm)
        res = []
        for op in ops:
            if op[0] == "lower":
                res.append(m.add_lower(op[1], op[2]))
            elif op[0] == "upper":
                res.append(m.add_upper(op[1], op[2]))
            else:
                res.append([m.lo(op[1]), m.hi(op[1]), m.d_hi(op[1]),
                            m.d_lo(op[1]), m.empty])
        return res

    cases = [
        ("drift-widens-both-ways", "12.2.5: a bound widens by the drift "
         "bound as it ages, before and after its reference",
         [["lower", 100, T0], ["query", T0], ["query", T0 + 10 * US],
          ["query", T0 - 10 * US]]),
        ("dominated-bounds", "a bound another bound dominates at every "
         "time is dropped", [["upper", 1000, T0], ["upper", 900, T0 + 1000],
                             ["upper", 950, T0 + 2 * US],
                             ["query", T0 + US]]),
        ("empty-is-a-fault", "12.2.5: an empty interval is 'clock out of "
         "policy', not a reset", [["upper", 0, T0], ["lower", -10, T0],
                                  ["lower", 10, T0], ["query", T0]]),
        ("empty-after-ageing", "two bounds 100 s apart contradict once "
         "their gap exceeds what the drift bound allows",
         [["upper", 0, T0], ["lower", 49_000, T0 + 100 * US],
          ["lower", 51_000, T0 + 100 * US], ["query", T0 + 100 * US]]),
        ("d-hi-and-d-lo", "D_hi(S) = (S - lo(S)) / 15625, the upper edge "
         "the candidate generator uses",
         [["lower", T0 - 1000 * ver.US_PER_TICK, T0],
          ["upper", T0 - 1000 * ver.US_PER_TICK + 300_000, T0],
          ["query", T0 + 4 * US]]),
    ]
    return [{"name": n, "covers": c, "drift_ppm": POLICY.drift_ppm,
             "ops": ops, "expect": run(ops)} for n, c, ops in cases]


# ── sessions.json ─────────────────────────────────────────────────────────


def _is_t_change(p):
    return p[0] == pv.PAGE_SESSION and p[1] & 0x80 and \
        (p[1] >> 4) & 3 == pv.NOTICE_T_CHANGE


def _is_state(p):
    return p[0] == pv.PAGE_SESSION and p[1] & 0x80 and \
        (p[1] >> 4) & 3 == pv.NOTICE_STATE


def _scenario(name, covers, seconds, *, close=True, setup=None,
              carriage="0x0B", seed=1, t_code=3, **kw):
    """Capture one session's INPUTS from the rig with the real session layer
    (SessionLayer with the literal SessionParams above, deterministic
    published keys), then check that replaying them reproduces the live
    verifier's summary."""
    names = iter(range(16))
    hooks = session_layer.SessionLayer(
        session_layer.SessionParams(**SESSION_PARAMS[carriage]),
        ephemeral=lambda slot, at: session_layer.session_key(
            "device-ephemeral-%d" % next(names)))
    # R142: the capture recipe is pinned to the transport set 2 was
    # captured under (4b-device's, before R131), so --capture --check
    # reproduces the frozen inputs.
    r = rig.Rig(deterministic_keys=True, policy=POLICY, hooks=hooks,
                carriage=carriage, seed=seed, t_code=t_code,
                transport=session_layer.PreR131Transport, **kw)
    r.open()
    if setup is not None:
        setup(r)
    r.run(seconds)
    s = r.dv.sessions[-1]
    if close and s.state == "active":
        r.close(s)
        r.run(90)
    if len(r.dv.sessions) != 1:
        raise RuntimeError("scenario %s reopened; vectors hold one session"
                           % name)
    vec = {"name": name, "covers": covers,
           "policy": POLICY.to_obj(), "carriage": ver.ANT.to_obj(),
           "capture": {"rig_carriage": carriage, "seed": seed,
                       "requested_t": t_code, "seconds": seconds,
                       "session_params": SESSION_PARAMS[carriage]},
           "certificate": hx(r.cert.encode()),
           "serving": hx(r.serving.encode()),
           "verifier_key": "verifier-ephemeral-0",
           "context_hash": hx(s.context_hash),
           "requested_t": s.requested_t,
           "events": [_event_obj(e) for e in r.events]}
    expect = replay(vec)
    if _summary(s, expect["summary_end"]) != expect["summary"]:
        raise RuntimeError("scenario %s: the replay differs from the live "
                           "session" % name)
    return vec


def derive(vec) -> dict:
    """A session vector with its expectations re-derived from its stored
    inputs alone (what --check does: no rig, no device, no session layer)."""
    out = {k: v for k, v in vec.items() if k != "expect"}
    expect = replay(out)
    out["expect"] = {"outcomes": expect["outcomes"],
                     "summary": expect["summary"]}
    return out


def _event_obj(e):
    kind = e[0]
    if kind == "control":
        return {"op": "control", "at": e[1], "sub_op": e[2], "t_code": e[3],
                "counter": e[4]}
    if kind in ("open_sent",):
        return {"op": kind, "at": e[1]}
    if kind in ("fetch_sent", "fetch_failed"):
        return {"op": kind, "at": e[1], "nonce": e[2]}
    return {"op": kind, "at": e[1], "data": e[2]}


def _summary(s, end):
    out = s.summary(end)
    out.pop("mapping")
    out["ride_total"] = s.ride_total()
    return out


def replay(vec):
    """The reference replay of a session vector: feed the stored inputs to a
    fresh VerifierSession and collect, per event, the outcomes it produced,
    and the summary."""
    cert = pv.Certificate.decode(bytes.fromhex(vec["certificate"]))
    serving = pv.ChannelId.decode(bytes.fromhex(vec["serving"]))
    evs = vec["events"]
    policy = ver.VerifierPolicy.from_obj(vec["policy"])
    ctx = bytes.fromhex(vec["context_hash"])
    req = vec["requested_t"]
    key = g1.vector_key(vec["verifier_key"])
    v = ver.VerifierSession(cert=cert, serving=serving, verifier_d=key,
                            context_hash=ctx, requested_t=req, policy=policy)
    per = []
    end = 0
    for e in evs:
        at = e["at"]
        end = max(end, at)
        op = e["op"]
        res = None
        v.poll(at)
        if op == "open_sent":
            v.open_sent(at)
        elif op == "opening":
            res = v.on_opening_statement(bytes.fromhex(e["data"]), at)
        elif op == "page":
            res = v.on_page(bytes.fromhex(e["data"]), at)
        elif op == "control":
            sent = v.control(e["sub_op"], e["t_code"], at)
            if sent.counter != e["counter"]:
                raise AssertionError("counter %d != %d" % (sent.counter,
                                                           e["counter"]))
        elif op == "fetch_sent":
            v.fetch_sent(bytes.fromhex(e["nonce"]), at)
        elif op == "fetch_failed":
            v.fetch_failed(bytes.fromhex(e["nonce"]), at)
        elif op == "statement":
            res = v.on_statement(bytes.fromhex(e["data"]), at)
        elif op == "close":
            v.on_close_object(bytes.fromhex(e["data"]), at)
        else:
            raise ValueError("unknown event %r" % op)
        per.append(None if res is None else
                   [[o.kind, o.result, o.evaluations, o.charged]
                    for o in res])
    return {"outcomes": per, "summary": _summary(v, end),
            "summary_end": end}


def session_vectors() -> list:
    out = []
    out.append(_scenario(
        "honest-t16-loss-and-crossings", "an honest ride at T = 16 s with 7 % "
        "scattered loss and a channel crossing: nothing charged, final page "
        "and close verified, release sent", 420, seed=1, t_code=3,
        loss=rig.Loss(seed=1, scattered=0.07, crossings=True)))
    out.append(_scenario(
        "long-opening-t2-start-notice", "a 70 s opening at T = 2 s: the "
        "start notice places the first checkpoint, no re-anchor", 240,
        seed=11, t_code=0, prov_every=lambda t: 10 if t < 90 else 4,
        loss=rig.Loss(seed=11, scattered=0.06)))

    def drop_t_change(r):
        r.tamper = lambda p, a: None if _is_t_change(p) else p
    out.append(_scenario(
        "start-notice-dropped-one-re-anchor", "every start notice lost: one "
        "tighten, one re-anchor, buffered pages replayed, no loop", 240,
        seed=11, t_code=0, prov_every=lambda t: 10 if t < 90 else 4,
        loss=rig.Loss(seed=11, scattered=0.06), setup=drop_t_change))

    def set_t(r):
        def go():
            s = r.dv.sessions[-1]
            r.tamper = lambda p, a: None if _is_t_change(p) else p
            r.control(s, pv.SUBOP_SET_T, 1)
        r.at_time(150, go)
    out.append(_scenario(
        "set-t-every-notice-dropped", "set T with every T-change notice "
        "lost: confirmed by a checkpoint under the new T (event 2)", 300,
        seed=18, t_code=3, loss=rig.Loss(seed=18, scattered=0.06),
        setup=set_t))

    def epochs(r):
        r.tamper = lambda p, a: None if _is_state(p) else p
        r.at_time(201, lambda: r.device.change(r.at, left_gain=10100))
        r.at_time(204, lambda: r.device.change(r.at, left_gain=10200))
    out.append(_scenario(
        "two-epochs-notices-dropped", "two epoch changes inside one interval "
        "with every state notice lost: the second epoch candidate, a "
        "statement fetched for the unannounced epoch", 300, seed=16,
        t_code=3, loss=rig.Loss(seed=16), setup=epochs))

    out.append(_scenario(
        "stall-35-s-t2", "a relay holding pages for 35 s at T = 2 s: every "
        "queued checkpoint verifies", 200, seed=13, t_code=0,
        loss=rig.Loss(seed=13, scattered=0.06),
        relay=rig.Relay(holds=((120, 155),))))

    out.append(_scenario(
        "two-wraps-dropout", "a 100 s dropout at 1,600 W: the gap could hold "
        "two wraps, the verifier re-anchors and recovers", 420, seed=15,
        t_code=3, power=lambda t: 1600,
        loss=rig.Loss(seed=15, scattered=0.05, clusters=((200, 100, 1.0),))))

    def flood(r):
        import random
        rng = random.Random(77)

        def go():
            s = r.dv.sessions[-1]
            code = s.t_at(s.b)
            lt = s.latest_tick(r.server_us())
            idx = ((lt if lt > s.b else s.b + (1 << code)) >> code) & 31
            page = bytes([pv.PAGE_SESSION, (s.slot << 6)
                          | ((s.e_b & 1) << 5) | idx]) + \
                bytes(rng.randrange(256) for _ in range(6))
            r.downlink.append((r.at, page))
        for k in range(300):
            r.at_time(100 + k, go)
    out.append(_scenario(
        "forged-flood-denied", "forged checkpoints that the generator must "
        "evaluate: each charged once, F reached, 'verification denied'; no "
        "forged page verifies", 420, close=False, seed=30, t_code=3,
        loss=rig.Loss(seed=30, scattered=0.06), setup=flood))

    out.append(_scenario(
        "slow-clock-out-of-policy", "a device clock 3,000 ppm slow empties "
        "the mapping: 'clock out of policy'", 900, close=False, seed=38,
        t_code=3, device_ppm=-3000,
        loss=rig.Loss(seed=38, scattered=0.06)))

    def set_t_dropout(r):
        r.at_time(150, lambda: r.control(r.dv.sessions[-1],
                                         pv.SUBOP_SET_T, 0))
    out.append(_scenario(
        "set-t-across-a-dropout-r75", "R75: T 16 s to 2 s with every notice "
        "of the grant lost in a 72 s dropout: the verifier re-anchors, the "
        "new T is confirmed by a checkpoint, nothing is charged", 400,
        seed=61, t_code=3, setup=set_t_dropout,
        loss=rig.Loss(seed=61, scattered=0.05, clusters=((152, 72, 1.0),))))

    def calibrations(r):
        for k in range(300):
            r.at_time(120 + k, lambda: r.device.calibrate(r.at, 2,
                                                          over_air=True))
    out.append(_scenario(
        "over-air-calibration-r76-r77", "R76/R77: calibration requests at "
        "1 Hz for 5 min against a device that coalesces state notices and "
        "limits calibrations to one per 10 s: nothing charged", 480,
        seed=50, t_code=3, setup=calibrations, calibration_limit_s=10,
        loss=rig.Loss(seed=50, scattered=0.08)))
    return out


# ── files ─────────────────────────────────────────────────────────────────


def stored_sessions() -> list:
    path = os.path.join(OUT_DIR, "sessions.json")
    if not os.path.exists(path):
        raise RuntimeError("sessions.json holds the session inputs; capture "
                           "them with --capture")
    return json.loads(read_text(path))["sessions"]


def build_all(capture: bool = False) -> dict:
    sessions = session_vectors() if capture else stored_sessions()
    files = {
        "candidates.json": {"set": SET, "name": "candidates",
                            "cases": candidate_cases()},
        "notices.json": {"set": SET, "name": "notices",
                         "cases": notice_cases()},
        "mapping.json": {"set": SET, "name": "mapping",
                         "cases": mapping_cases()},
        "sessions.json": {"set": SET, "name": "sessions",
                          "sessions": [derive(v) for v in sessions]},
    }
    return {name: json.dumps(obj, indent=1, sort_keys=True) + "\n"
            for name, obj in files.items()}


def _norm(text: str) -> str:
    return text.replace("\r\n", "\n")


def digest(text: str) -> str:
    return hashlib.sha256(_norm(text).encode("utf-8")).hexdigest()


def read_text(path: str) -> str:
    with open(path, "rb") as f:
        return _norm(f.read().decode("utf-8"))


def frozen_digests() -> dict:
    out = {}
    for line in read_text(FROZEN).splitlines():
        if line and not line.startswith("#"):
            h, name = line.split(None, 1)
            out[name.strip()] = h
    return out


def write_frozen() -> None:
    lines = ["# Vector set 2, frozen by provenance package 4b-verifier. "
             "SHA-256 of each file",
             "# with line endings normalised to LF. A change to any frozen "
             "byte needs the owner.",
             "# Regenerate only with: python tools/gen_provenance_set2.py "
             "--freeze"]
    for name in FILES + ("README.md",):
        lines.append("%s  %s" % (digest(read_text(os.path.join(OUT_DIR,
                                                                name))),
                                 name))
    with open(FROZEN, "wb") as f:
        f.write(("\n".join(lines) + "\n").encode("utf-8"))


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--freeze", action="store_true",
                    help="rewrite set2/FROZEN from the files on disk (an "
                    "owner decision once the set is frozen)")
    ap.add_argument("--capture", action="store_true",
                    help="capture the session INPUTS again from the rig and "
                    "the session layer (an owner decision once frozen); "
                    "otherwise sessions.json's stored inputs are used and "
                    "only the expectations are derived")
    args = ap.parse_args(argv)
    if args.freeze:
        write_frozen()
        return 0
    files = build_all(capture=args.capture)
    if args.check:
        stale = [n for n, t in files.items()
                 if not os.path.exists(os.path.join(OUT_DIR, n)) or
                 read_text(os.path.join(OUT_DIR, n)) != t]
        if stale:
            print("stale: tools/vectors/provenance/set2/%s (run python "
                  "tools/gen_provenance_set2.py)" % ", ".join(stale))
            return 1
        return 0
    os.makedirs(OUT_DIR, exist_ok=True)
    for name, text in files.items():
        with open(os.path.join(OUT_DIR, name), "wb") as f:
            f.write(text.encode("utf-8"))
    print("wrote %d files to tools/vectors/provenance/set2/" % len(files))
    return 0


if __name__ == "__main__":
    sys.exit(main())
