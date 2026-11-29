#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Device session layer for provenance: OPEN_SESSION admission, SESSION_CTL,
checkpoints, notices, the signed close, T change, and the latch's session
inputs (docs/radiant-security.md 12.1.7 to 12.1.11, 12.3.6, 12.3.7;
package 4b-device).

    python -m unittest tools.test_ant_provenance_session   (from the repo root)

It plugs into the frozen device model (tools/ant_provenance_model.py, vector
set 1) through `SessionHooks` and the Transport's queue_* / close_accepted /
submit_close / release_slot / end_open methods. It edits nothing there.

WHAT IT DECIDES (device side only; the verifier's rules are 4b-verifier's):

  * 12.1.10 admission: the lowest free slot (free = no session, no close
    being signed or held, no terminal notice still being sent); granted
    T = max(requested, floor), raised to the smallest code whose checkpoint
    load fits the budget, SLOTS_FULL when code 3 does not fit. A query
    (`admit` changes nothing). Floor and budget are `SessionParams`
    (provisional, 12.5): FE-C floor code 1 and 4/16 page/s, 0x0B floor
    code 0 and 9/16 page/s. The load of a session is 8 >> c sixteenths of a
    page per second (1 / 2^(c+1)).
  * 12.1.10 session control: counter rules 1 to 7 (one candidate in a window
    of 8, one MAC evaluation, the keyless duplicate rule with stored
    replies, F_dev, a close never refused, rule 6's drop, rule 7's release)
    and the three sub-ops with their replies (time echo; echo, final page and
    signed close; T-change notice). The spare sub-op and the keepalive limit
    are the transport's (dropped before this layer sees the frame).
  * 12.1.9 checkpoints, computed whole at the latch for every open session
    at a tick divisible by 2^c from the first checkpoint tick on; state
    notices at the latch where a new epoch is first seen; the start notice
    when the opening statement's first pass ends; terminal notices at
    F_dev, the 300 s idle timeout and the 8 h lifetime.
  * 12.1.10 deterministic T change: a granted set T takes effect at the
    first boundary of the new T after the request; a close cancels one not
    yet in effect.
  * 12.1.8 / 12.1.11 the close: latched at acceptance with no wait; echo,
    final page and signed close carry that device time and that energy; the
    manifest is the state in effect at acceptance; vouch since open and the
    dev_norm range (with its unavailable flag) are kept from the opening
    statement's manifest on.
  * latch rule 2's input: `sessions_open` is true while a session exists
    (opening or open).

THE API FOR THE VERIFIER CROSS-CHECK (stable; 4b-verifier drives it):

  `run_script(script) -> dict`, JSON in, JSON out. `script` holds:

    "session_params": SessionParams fields (optional; default the 0x0B
                      provisional values, `SessionParams()`),
    "params":         ModelParams fields to override (optional),
    "state":          a measurement state as gen_provenance_vectors'
                      state_to_obj writes it (optional; default
                      gen_provenance_vectors.trainer_state()),
    "update_period":  U in counts (optional; default FE-C 8192),
    "sibling":        false for a device with no sibling channel (optional),
    "ephemeral":      device-ephemeral key names, one per accepted open, in
                      order (optional; names from SESSION_KEY_NAMES),
    "verifiers":      {"A": {"key": name, "t_code": c, "context": hex15}},
    "events":         time-ordered list; `at` is the 32,768 Hz count:
      {"op": "open", "verifier": "A", "tid": t, "gap": counts}
                      the 16 OPEN_SESSION frames, frame i at at + i * gap
                      (gap default 0); later events must not be earlier;
      {"op": "ctl", "verifier": "A", "sub_op": s, "counter": n, "tid": t,
       "t_code": c, "tag": hex8, "slot": s}
                      a SESSION_CTL frame under that verifier's K_v2d; `tag`
                      (a forgery) and `slot` override the computed ones. The
                      runner hands the verifier the opening statement the
                      device signed (the bytes it transmits) before its
                      first ctl;
      {"op": "frame", "frame": hex16}          any raw inbound 0xF6 frame;
      {"op": "offer", "ok": bool}              one provenance slot;
      {"op": "offers", "count": k, "period": p, "ok": bool}
                      k slots at at, at + p, ... (period default 8192);
      {"op": "update", "value": v, "dt": d, "end": e}, {"op": "transmit"},
      {"op": "change", "fields": {...}}, {"op": "calibrate", "method": m,
       "over_air": b}, {"op": "dev_norm", "value": v}, {"op": "advance"}
                      as in vector set 1 (tools/vectors/provenance/set1).

  The result:

    "offers":   [[at, page hex or null]] every provenance slot offered, in
                order. A slot offered with ok false is listed with the page
                the device tried (it stays pending). Loss on the air is the
                verifier's to apply: drop entries before feeding them in;
    "log":      [[at, event, detail]] the session layer's decisions (events
                below), for asserting what the device did with each frame;
    "sessions": {"A": {"slot", "t_code", "open_hash", "k_d2v", "k_v2d",
                "opening": statement object hex}} for each verifier whose
                open was accepted.

  Log events: opened, start, checkpoint, checkpoint_refused, state,
  accepted (keepalive / set_t / close), failed, dropped, duplicate,
  duplicate_suppressed, t_change, terminal, closed, released, keys_destroyed,
  close_expired. Each detail is JSON (ints, strings, lists).

  For Python callers: `SessionBench` (a device plus this layer, with rx /
  offer / update helpers) and `VerifierClient` (the verifier end of one
  session: open frames, opening-statement check, control frames, expected
  pages). `run_script` is built on them.

KEYS. `session_key(name)` derives a published development scalar for each
name in SESSION_KEY_NAMES; `published_public_keys()` lists them and the
module is registered in ant_provenance_devkeys.GENERATORS, so competition
mode refuses every one (12.1.3 rule 6).

Where section 12 leaves a choice, this layer takes the reading that fails
closed (a cheat can be denied verification, never given it) and marks it
"(Q<n>)"; the package report lists each with proposed section 12 wording.

PROVISIONAL VALUES (ADR 0026, section 12.5) are `SessionParams` fields:
floor T, the checkpoint budget, F_dev and _SESSIONS. The 300 s idle timeout
and the 8 h lifetime are normative, kept as fields only so tests can shrink
them. Standard library only, plus the sibling modules. Development-only:
not constant time.
"""

from __future__ import annotations

import os
import sys
from dataclasses import dataclass, field, fields

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_model as model  # noqa: E402
import radiant_p256 as p256  # noqa: E402

S = model.SECOND
TICK = model.TICK
U32 = 1 << 32
K_C = 3                       # 12.3.3: SESSION_CTL carries counter low 3
WINDOW = 8                    # 12.1.10 rule 2

FREE = "free"
OPENING = "opening"
OPEN = "open"
CLOSING = "closing"
HELD = "held"
LIVE = (OPENING, OPEN)        # a session exists


# ── Published development keys ──────────────────────────────────────────────

SESSION_KEY_NAMES = tuple(["verifier-%d" % i for i in range(16)]
                          + ["device-ephemeral-%d" % i for i in range(16)])


def session_key(name: str) -> int:
    """A fixed development scalar for this module's tests and scripts.
    Published (every name is in SESSION_KEY_NAMES), so never trusted."""
    if name not in SESSION_KEY_NAMES:
        raise ValueError("%r is not in SESSION_KEY_NAMES; a new key name "
                         "must be published there (and the devkeys table "
                         "regenerated)" % (name,))
    digest = p256.sha256(b"RadiANT pv1 session model key: "
                         + name.encode("ascii"))
    return int.from_bytes(digest, "big") % (p256.N - 1) + 1


def published_public_keys() -> dict:
    """{compressed public key: name} for every key this module publishes."""
    return {pv.compressed_of(session_key(n)): "session " + n
            for n in SESSION_KEY_NAMES}


# ── Provisional session values (12.5) ───────────────────────────────────────


@dataclass(frozen=True)
class SessionParams:
    """The session layer's provisional values (12.1.10, 12.3.11, 12.3.12,
    12.5). None is a wire field. The default is the 0x0B carriage."""

    floor_t_code: int = 0          # 0x0B 2 s; FE-C 4 s (code 1)
    budget16: int = 9              # checkpoint pages/s x 16: 0x0B 0.5625
    f_dev: int = 64                # provisional default, range 64 to 128
    sessions: int = 2              # _SESSIONS, at most 2 (one slot bit)
    idle: int = 300 * S            # normative
    lifetime: int = 8 * 3600 * S   # normative

    def __post_init__(self):
        if not 0 <= self.floor_t_code <= 3:
            raise ValueError("floor T code is 0..3")
        if self.budget16 < 1:
            raise ValueError("a checkpoint budget below 1/16 page/s admits "
                             "nothing")
        if self.f_dev < 1:
            raise ValueError("F_dev is at least 1")
        if self.sessions not in (1, 2):
            raise ValueError("_SESSIONS is 1 or 2 (the slot is one bit)")
        if self.idle <= 0 or self.lifetime <= 0:
            raise ValueError("timeouts are positive")

    @classmethod
    def fec(cls, **kw) -> "SessionParams":
        """FE-C (12.3.11): floor T 4 s, budget 0.25 page/s."""
        return cls(floor_t_code=1, budget16=4, **kw)

    @classmethod
    def power(cls, **kw) -> "SessionParams":
        """Bicycle Power (12.3.12): floor T 2 s, budget 0.5625 page/s."""
        return cls(floor_t_code=0, budget16=9, **kw)

    def to_obj(self) -> dict:
        return {f.name: getattr(self, f.name) for f in fields(self)}


def load16(t_code: int) -> int:
    """One session's checkpoint load at T code c: 1 / 2^(c+1) pages per
    second, in sixteenths (12.3.11)."""
    return 8 >> t_code


def next_grid_tick(after_tick: int, t_code: int) -> int:
    """The smallest tick > `after_tick` divisible by 2^c: the first boundary
    of T code c strictly after an instant in tick `after_tick`."""
    step = 1 << t_code
    return (after_tick // step + 1) * step


def candidate_counter(n_last: int, bits: int, k_c: int = K_C) -> int:
    """12.1.10 rule 2: the smallest n > n_last with n mod 2^k_c == bits. For
    k_c = 3 it is always within n_last + 8, so the window never refuses."""
    m = 1 << k_c
    return n_last + 1 + ((bits - (n_last + 1)) % m)


# ── One session ─────────────────────────────────────────────────────────────


@dataclass
class PendingT:
    t_code: int
    eff_tick: int
    counter: int


@dataclass
class Session:
    """A slot's session state: RAM only (12.1.7)."""

    slot: int
    state: str
    keys: pv.SessionKeys | None
    open_hash: bytes
    statement: pv.OpeningStatement
    opened_at: int
    last_accept: int
    t_code: int
    epoch_seen: int
    vouch_since_open: int
    dn_low: int | None = None          # available dev_norm values only
    dn_high: int | None = None
    dn_unavailable: int = 0
    first_tick: int | None = None
    pending: PendingT | None = None
    n_last: int = 0                    # rule 1
    accepted_any: bool = False
    last_payload: bytes | None = None  # rule 3: the last accepted frame
    last_reply: list = field(default_factory=list)
    fails: int = 0                     # rule 4, F_dev
    k_v2d: bytes | None = None         # kept alone while the close is held
    close_counter: int | None = None
    close: pv.CloseStatement | None = None

    def load(self) -> int:
        """Checkpoint load, counting a granted T not yet in effect at the
        larger of the two (Q6)."""
        out = load16(self.t_code)
        if self.pending is not None:
            out = max(out, load16(self.pending.t_code))
        return out

    def fold(self, vouch: int, dev_norm: int) -> None:
        """Vouch since open (OR) and the exact dev_norm range (12.1.11)."""
        self.vouch_since_open |= vouch
        if dev_norm == pv.DEV_NORM_UNAVAILABLE:
            self.dn_unavailable = 1
            return
        self.dn_low = dev_norm if self.dn_low is None else \
            min(self.dn_low, dev_norm)
        self.dn_high = dev_norm if self.dn_high is None else \
            max(self.dn_high, dev_norm)

    def close_tail(self, device_time: int) -> pv.CloseTail:
        low = pv.DEV_NORM_UNAVAILABLE if self.dn_low is None else self.dn_low
        high = pv.DEV_NORM_UNAVAILABLE if self.dn_high is None else \
            self.dn_high
        return pv.CloseTail(self.slot, device_time, low, high,
                            self.dn_unavailable, self.vouch_since_open)


# ── The session layer ───────────────────────────────────────────────────────


class SessionLayer(model.SessionHooks):
    """Section 12's session layer on the device, as a SessionHooks for
    ant_provenance_model.Device. `ephemeral` supplies each accepted open's
    device-ephemeral private key: a callable (slot, at) -> int, an iterable
    of ints, or None for fresh random keys."""

    def __init__(self, params: SessionParams | None = None, ephemeral=None):
        self.p = params or SessionParams()
        if ephemeral is None:
            self._eph = lambda slot, at: p256.generate_private_key()
        elif callable(ephemeral):
            self._eph = ephemeral
        else:
            keys = iter(ephemeral)
            self._eph = lambda slot, at: next(keys)
        self.slots = {0: None, 1: None}
        self.history = []                # every session opened, in order
        self.log = []

    def _note(self, at, event, detail=None):
        self.log.append([at, event, detail])

    def live(self):
        return [s for s in self.slots.values()
                if s is not None and s.state in LIVE]

    def _load(self, exclude=None) -> int:
        return sum(s.load() for s in self.live() if s.slot != exclude)

    # ── admission (12.1.10) ────────────────────────────────────────────────

    def admit(self, device, req, at):
        """A query: (lowest free slot, granted T code) or None for
        SLOTS_FULL. A slot is free when it has no session, no close being
        signed or held and no terminal notice still being sent."""
        tr = device.transport
        free = [s for s in range(self.p.sessions)
                if self.slots[s] is None and not tr.slot_busy(s)
                and tr.opens[s] is None]
        if not free:
            return None
        load = self._load()
        granted = max(req.t_code, self.p.floor_t_code)
        while granted < 3 and load + load16(granted) > self.p.budget16:
            granted += 1
        if load + load16(granted) > self.p.budget16:
            return None
        return free[0], granted

    def ephemeral_key(self, device, slot, at):
        return self._eph(slot, at)

    def session_opened(self, device, slot, statement, open_hash, keys, req,
                       at):
        m = statement.manifest
        s = Session(slot=slot, state=OPENING, keys=keys, open_hash=open_hash,
                    statement=statement, opened_at=at, last_accept=at,
                    t_code=statement.t_code, epoch_seen=m.settings.epoch,
                    vouch_since_open=m.vouch)
        s.fold(m.vouch, m.settings.dev_norm)
        s.fold(device.state.vouch, device.state.dev_norm)
        self.slots[slot] = s
        self.history.append(s)
        self._note(at, "opened", [slot, statement.t_code,
                                  m.statement_counter])

    def first_pass_done(self, device, slot, at):
        """12.3.6: the start notice, then checkpoints. Its effective tick is
        the session's first checkpoint tick: the first boundary of the
        session's T not yet latched (one crossed but not yet latched will
        be latched while the session is open, so it carries a
        checkpoint)."""
        s = self.slots[slot]
        if s is None or s.state != OPENING:
            return
        s.state = OPEN
        step = 1 << s.t_code
        s.first_tick = -(-device.next_n // step) * step
        m = pv.TChangeInput(slot, s.first_tick % U32, s.t_code, 0,
                            pv.END_NONE, 0)
        device.transport.queue_notice(slot, "start",
                                      pv.notice_page(s.keys.k_d2v, m), at)
        self._note(at, "start", [slot, s.first_tick, s.t_code])

    def slot_state(self, device, slot):
        s = self.slots.get(slot)
        return FREE if s is None else s.state

    def sessions_open(self, device):
        """Latch rule 2: a session exists, opening or open (Q7)."""
        return bool(self.live())

    # ── timers: idle 300 s, lifetime 8 h (12.1.10) ─────────────────────────

    def _deadline(self, s: Session):
        idle = s.last_accept + self.p.idle
        life = s.opened_at + self.p.lifetime
        return (life, pv.END_LIFETIME) if life <= idle else \
            (idle, pv.END_IDLE)

    def deadlines(self, device):
        return [self._deadline(s)[0] for s in self.live()]

    def on_timer(self, device, at):
        for s in list(self.live()):
            when, reason = self._deadline(s)
            if when <= at:
                self._terminal(device, s, reason, at)

    def _terminal(self, device, s: Session, reason: int, at: int) -> None:
        """12.1.9: the terminal notice (counter 0xFFFFFFFF, refused 0, the
        session's T code, effective tick = the last tick latched) is the
        session's last message; the keys are destroyed. The slot stays
        unavailable until its last copy is sent (Transport.slot_busy)."""
        tick = device.last_latched.tick
        m = pv.TChangeInput(s.slot, tick, s.t_code, 0, reason,
                            pv.COUNTER_TERMINAL)
        device.transport.queue_notice(s.slot, "terminal",
                                      pv.notice_page(s.keys.k_d2v, m), at)
        device.transport.end_open(s.slot, at)
        self.slots[s.slot] = None
        self._note(at, "terminal", [s.slot, reason, tick])

    # ── the latch: checkpoints and state notices (12.1.9) ──────────────────

    def on_latch(self, device, latched):
        tr = device.transport
        for s in self.live():
            if latched.epoch != s.epoch_seen:
                # Raised at the latch where a new epoch is first seen (Q8).
                s.epoch_seen = latched.epoch
                eff = latched.settings.first_affected_tick
                m = pv.StateInput(s.slot, eff, latched.epoch)
                tr.queue_notice(s.slot, "state",
                                pv.notice_page(s.keys.k_d2v, m), latched.at)
                self._note(latched.at, "state", [s.slot, latched.epoch, eff])
            if s.state != OPEN:
                continue
            if s.pending is not None and latched.tick >= s.pending.eff_tick:
                s.t_code = s.pending.t_code
                s.pending = None
            c = s.t_code
            if latched.tick < s.first_tick or latched.tick % (1 << c):
                continue
            m = pv.CheckpointInput(s.slot, latched.tick, c, latched.energy,
                                   latched.epoch)
            page = pv.checkpoint_page(s.keys.k_d2v, m)
            if tr.queue_checkpoint(s.slot, page, latched.at):
                self._note(latched.at, "checkpoint",
                           [s.slot, latched.tick, c, latched.energy,
                            latched.epoch])
            else:
                self._note(latched.at, "checkpoint_refused",
                           [s.slot, latched.tick])

    def on_state_change(self, device, at):
        for s in self.live():
            s.fold(device.state.vouch, device.state.dev_norm)

    # ── session control (12.1.10) ──────────────────────────────────────────

    def is_duplicate(self, device, ctl, at):
        """Rule 3, keyless: the carried content (the five payload bytes,
        tag included; the transfer id is not content, Q4) equals the last
        accepted frame's."""
        s = self.slots.get(ctl.slot)
        return s is not None and s.accepted_any and \
            ctl.payload() == s.last_payload

    def session_ctl(self, device, frame, ctl, at):
        s = self.slots.get(ctl.slot)
        if s is None or s.state not in (OPEN, HELD):
            self._note(at, "dropped", [ctl.slot, "no open session"])
            return                                       # rule 6
        if self.is_duplicate(device, ctl, at):
            self._duplicate(device, s, at)
            return
        if s.state == HELD:
            self._held(device, s, ctl, at)
            return
        n = candidate_counter(s.n_last, ctl.counter_bits)
        if n > s.n_last + WINDOW or n >= pv.COUNTER_TERMINAL:
            # Unreachable at k_c = 3 inside 2^32 - 2 accepted frames; an
            # exhausted counter is dropped before any MAC (Q11).
            self._note(at, "dropped", [s.slot, "counter exhausted"])
            return
        if not self._verify(s.keys.k_v2d, ctl, n):
            self._fail(device, s, ctl, n, at)
            return
        s.n_last = n
        s.accepted_any = True
        s.last_payload = ctl.payload()
        s.last_accept = at
        if ctl.sub_op == pv.SUBOP_KEEPALIVE:
            self._keepalive(device, s, n, at)
        elif ctl.sub_op == pv.SUBOP_SET_T:
            self._set_t(device, s, ctl.t_code, n, at)
        else:
            self._close(device, s, n, at)

    @staticmethod
    def _verify(key: bytes, ctl: pv.SessionCtl, n: int) -> bool:
        """One MAC evaluation for the one candidate (rule 2). T_code is in
        the MAC for every sub-op (12.1.10)."""
        m = pv.ControlInput(ctl.sub_op, ctl.slot, ctl.t_code, n)
        return pv.ant_tag(key, m) == bytes(ctl.tag)

    def _fail(self, device, s: Session, ctl, n, at) -> None:
        """Rule 4: a failed verification counts against F_dev; at the cap
        the slot ends with a terminal notice (end_reason 1)."""
        s.fails += 1
        self._note(at, "failed", [s.slot, ctl.sub_op, n, s.fails])
        if s.fails >= self.p.f_dev:
            self._terminal(device, s, pv.END_F_DEV, at)

    def _duplicate(self, device, s: Session, at) -> None:
        """Rule 3: no MAC, no counter change, no charge, no idle reset; the
        stored reply is re-sent, rate-limited (12.3.10)."""
        if device.transport.queue_duplicate_reply(s.slot, s.last_reply, at):
            self._note(at, "duplicate", [s.slot, s.n_last
                                         if s.state != HELD
                                         else s.close_counter])
        else:
            self._note(at, "duplicate_suppressed", [s.slot])

    def _keepalive(self, device, s: Session, n: int, at: int) -> None:
        dt = device.device_time(at)
        page = pv.notice_page(s.keys.k_d2v, pv.EchoInput(s.slot, n, dt))
        device.transport.queue_notice(s.slot, "echo", page, at)
        s.last_reply = [page]
        self._note(at, "accepted", [s.slot, "keepalive", n, dt])

    def _set_t(self, device, s: Session, r: int, n: int, at: int) -> None:
        """Granted exactly (r at or above the floor, and the other sessions'
        load plus this one at r within the budget, Q6) or refused
        (refused = 1, granted_T_code = the current code: the latest granted,
        Q5). The effective tick is the first boundary of the answered T
        after the request (Q2). A grant replaces a pending one (Q5)."""
        now_tick = model.c64(at) >> 7
        grant = r >= self.p.floor_t_code and \
            self._load(exclude=s.slot) + load16(r) <= self.p.budget16
        if grant:
            code, refused = r, 0
            eff = next_grid_tick(now_tick, code)
            s.pending = PendingT(code, eff, n)
        else:
            code = s.pending.t_code if s.pending is not None else s.t_code
            refused = 1
            eff = next_grid_tick(now_tick, code)
        m = pv.TChangeInput(s.slot, eff % U32, code, refused, pv.END_NONE, n)
        page = pv.notice_page(s.keys.k_d2v, m)
        device.transport.queue_notice(s.slot, "t_change", page, at)
        s.last_reply = [page]
        self._note(at, "accepted", [s.slot, "set_t", n, r])
        self._note(at, "t_change", [s.slot, n, code, refused, eff])

    def _close(self, device, s: Session, n: int, at: int) -> None:
        """Rule 5 and 12.1.8 "Close": latch every crossed boundary with no
        wait, take device time and E(X) at acceptance, end the session
        (cancelling a set T not yet in effect), answer with echo and final
        page, sign the close with the state in effect at acceptance, and
        hold it. Only K_v2d and n_last stay (rule 7)."""
        tr = device.transport
        s.state = CLOSING            # no checkpoint for this slot's latches
        s.pending = None
        device.latch_crossed(at, "close")
        lt = device.state_manifest(at)
        dt = device.device_time(at)
        s.fold(device.state.vouch, device.state.dev_norm)
        tr.close_accepted(s.slot, at)
        echo = pv.notice_page(s.keys.k_d2v, pv.EchoInput(s.slot, n, dt))
        final = pv.notice_page(s.keys.k_d2v, pv.FinalInput(
            s.slot, n, dt, lt.energy, lt.epoch))
        tr.queue_notice(s.slot, "echo", echo, at)
        tr.queue_notice(s.slot, "final", final, at)
        st = device.signer.sign_close(lt, lt.energy, s.open_hash,
                                      s.close_tail(dt))
        tr.submit_close(s.slot, st.encode(), at)
        s.state = HELD
        s.close = st
        s.close_counter = n
        s.k_v2d = s.keys.k_v2d
        s.keys = None
        s.last_reply = [echo, final]
        self._note(at, "accepted", [s.slot, "close", n, dt])
        self._note(at, "closed", [s.slot, n, lt.tick, lt.energy, lt.epoch,
                                  st.manifest.statement_counter,
                                  int(st.negative)])
        # A statement waiting on latch rule 3 signs as soon as its boundary
        # is latched, by any rule (12.1.8); the close just latched it.
        device._sign_ready(at)

    def _held(self, device, s: Session, ctl, at) -> None:
        """Rules 6 and 7 for a slot whose close is held: only the release
        (a close frame at exactly the close's counter plus one, no window)
        is evaluated; an exact duplicate of the close was answered before.
        A keepalive, a set T, or a close frame whose counter bits are not
        the release's is dropped before any MAC, with no charge (Q3)."""
        n = s.close_counter + 1
        if s.k_v2d is None or ctl.sub_op != pv.SUBOP_CLOSE or \
                ctl.counter_bits != n % (1 << K_C) or \
                n >= pv.COUNTER_TERMINAL:
            self._note(at, "dropped", [s.slot, "held"])
            return
        if not self._verify(s.k_v2d, ctl, n):
            s.fails += 1
            self._note(at, "failed", [s.slot, ctl.sub_op, n, s.fails])
            if s.fails >= self.p.f_dev:
                # At the cap the held close stays and the keys go (Q10).
                s.k_v2d = None
                self._note(at, "keys_destroyed", [s.slot])
            return
        device.transport.release_slot(s.slot, at)
        self.slots[s.slot] = None
        self._note(at, "released", [s.slot, n])

    def close_expired(self, device, slot, at):
        s = self.slots.get(slot)
        if s is not None and s.state == HELD:
            self.slots[slot] = None
            self._note(at, "close_expired", [slot])


# ── The verifier end of a session (for tests and the cross-check) ──────────


class VerifierClient:
    """The minimum of a verifier needed to drive a device: the OPEN_SESSION
    request, the opening statement's check and key derivation, control
    frames, and the pages the device should send for given full values.
    Its rules for what to send and when are 4b-verifier's; this sends what
    it is told."""

    def __init__(self, verifier_d: int, t_code: int = 3,
                 context_hash: bytes = bytes(range(0xA0, 0xAF))):
        self.d = verifier_d
        self.pub_xy = pv.raw_of(verifier_d)
        self.t_code = t_code
        self.context_hash = bytes(context_hash)
        self.keys = None
        self.slot = None
        self.granted = None
        self.open_hash = None
        self.statement = None

    def request(self) -> pv.OpenSession:
        return pv.OpenSession(self.pub_xy, self.t_code, self.context_hash)

    def open_frames(self, tid: int) -> list:
        return pv.split_request(pv.OP_OPEN_SESSION, tid,
                                self.request().payload())

    def accept_opening(self, statement, identity) -> None:
        """Check the opening statement under the device certificate and
        derive K_d2v and K_v2d (12.1.6, 12.1.7)."""
        if isinstance(statement, (bytes, bytearray)):
            statement = pv.OpeningStatement.decode(statement)
        tbs = statement.tbs(identity.cert_hash, identity.serving, self.pub_xy,
                            self.context_hash)
        if not pv.verify(identity.certificate.public_key, tbs,
                         statement.signature):
            raise ValueError("opening statement does not verify")
        self.open_hash = pv.statement_hash(tbs)
        self.keys = pv.derive_session_keys(
            pv.ecdh_verifier(self.d, statement.device_eph_pub),
            self.open_hash)
        self.slot = statement.slot
        self.granted = statement.t_code
        self.statement = statement

    def control(self, sub_op: int, counter: int, tid: int = 0,
                t_code: int = 0, *, slot: int | None = None,
                tag: bytes | None = None) -> bytes:
        """A SESSION_CTL request frame. `slot` and `tag` override the
        computed ones (a frame for another slot, a forgery)."""
        slot = self.slot if slot is None else slot
        ctl = pv.SessionCtl.build(self.keys.k_v2d, pv.ControlInput(
            sub_op, slot, t_code, counter))
        if tag is not None:
            ctl = pv.SessionCtl(ctl.slot, ctl.sub_op, ctl.t_code,
                                ctl.counter_bits, bytes(tag))
        (frame,) = pv.split_request(pv.OP_SESSION_CTL, tid, ctl.payload())
        return frame

    def page(self, mac_input) -> bytes:
        """The page 0xF5 the device sends for a full MAC input."""
        return pv.session_page(self.keys.k_d2v, mac_input)


# ── A device with this layer (for tests and the cross-check) ───────────────


class SessionBench:
    """A provenance device (ant_provenance_model.Device) with SessionLayer
    as its hooks. Defaults: the vector identity and trainer state of
    tools/gen_provenance_vectors.py, U = one FE-C period, default
    ModelParams and SessionParams()."""

    def __init__(self, *, params: model.ModelParams | None = None,
                 session_params: SessionParams | None = None, state=None,
                 identity=None, update_period: int = model.FEC_PERIOD,
                 ephemeral=None):
        import gen_provenance_vectors as gen
        if ephemeral is None:
            names = iter(["device-ephemeral-%d" % i for i in range(16)])
            ephemeral = (session_key(n) for n in names)
        self.layer = SessionLayer(session_params, ephemeral)
        self.device = model.Device(
            identity or gen.identity(), state or gen.trainer_state(),
            update_period=update_period, params=params, hooks=self.layer)
        self.offers = []

    @property
    def transport(self):
        return self.device.transport

    @property
    def identity(self):
        return self.device.identity

    @property
    def log(self):
        return self.layer.log

    def rx(self, at: int, frame: bytes) -> None:
        self.device.receive(frame, at)

    def rx_all(self, at: int, frames, gap: int = 0) -> int:
        """Frames at at, at + gap, ...; returns the last frame's count."""
        t = at
        for i, f in enumerate(frames):
            t = at + i * gap
            self.device.receive(f, t)
        return t

    def offer(self, at: int, ok: bool = True):
        page = self.device.claim(at)
        self.device.sent(ok, at)
        self.offers.append([at, None if page is None else page.hex()])
        return page

    def offer_run(self, start: int, count: int,
                  period: int = model.FEC_PERIOD, ok: bool = True) -> list:
        return [self.offer(start + i * period, ok) for i in range(count)]

    def update(self, at, value, dt, end=None):
        self.device.update(at, value, dt, end)

    def connect(self, client: VerifierClient, at: int, tid: int = 1,
                period: int = model.FEC_PERIOD, updates: int | None = None,
                value: int = 200) -> int:
        """Send the open, then offer one provenance slot per `period` (with
        a measurement update of `value` W over each period, unless updates
        is 0) until the opening statement's first pass ends; hand the
        statement to the client. Returns the count after the last slot."""
        self.rx_all(at, client.open_frames(tid))
        t = at
        for _ in range(200):
            t += period
            if updates != 0:
                self.update(t, value, period)
            self.offer(t)
            st = self._opened_for(client)
            if st is not None and st.state == OPEN:
                client.accept_opening(st.statement, self.identity)
                return t
        raise RuntimeError("the open did not complete")

    def _opened_for(self, client: VerifierClient):
        """The session whose opening statement answers this client's open
        (its signed TBS names the client's key and context)."""
        for s in reversed(self.layer.history):
            tbs = s.statement.tbs(self.identity.cert_hash,
                                  self.identity.serving, client.pub_xy,
                                  client.context_hash)
            if pv.statement_hash(tbs) == s.open_hash:
                return s
        return None


# ── The scripted runner (the cross-check's entry point) ────────────────────


def run_script(script: dict) -> dict:
    """Run one scripted device session (format in the module docstring) and
    return its offers, the layer's log and the sessions' keys, all JSON."""
    import gen_provenance_vectors as gen
    sp = SessionParams(**script.get("session_params", {}))
    params = model.ModelParams(**script.get("params", {}))
    state = gen.state_from_obj(script["state"]) if "state" in script \
        else None
    identity = gen.identity(gen.SIBLING if script.get("sibling", True)
                            else pv.NO_SIBLING)
    eph = script.get("ephemeral")
    bench = SessionBench(
        params=params, session_params=sp, state=state, identity=identity,
        update_period=script.get("update_period", model.FEC_PERIOD),
        ephemeral=None if eph is None else [session_key(n) for n in eph])
    clients = {}
    for name, v in script.get("verifiers", {}).items():
        clients[name] = VerifierClient(
            session_key(v["key"]), v.get("t_code", 3),
            bytes.fromhex(v.get("context", bytes(range(0xA0, 0xAF)).hex())))
    dev = bench.device
    for ev in script["events"]:
        at, op = ev["at"], ev["op"]
        if op == "open":
            bench.rx_all(at, clients[ev["verifier"]].open_frames(ev["tid"]),
                         ev.get("gap", 0))
        elif op == "ctl":
            c = clients[ev["verifier"]]
            if c.keys is None:
                s = bench._opened_for(c)
                if s is None:
                    raise ValueError("verifier %r has no open session"
                                     % ev["verifier"])
                c.accept_opening(s.statement, bench.identity)
            tag = bytes.fromhex(ev["tag"]) if "tag" in ev else None
            bench.rx(at, c.control(ev["sub_op"], ev["counter"],
                                   ev.get("tid", 0), ev.get("t_code", 0),
                                   slot=ev.get("slot"), tag=tag))
        elif op == "frame":
            bench.rx(at, bytes.fromhex(ev["frame"]))
        elif op == "offer":
            bench.offer(at, ev.get("ok", True))
        elif op == "offers":
            bench.offer_run(at, ev["count"],
                            ev.get("period", model.FEC_PERIOD),
                            ev.get("ok", True))
        elif op == "update":
            dev.update(at, ev["value"], ev["dt"], ev.get("end"))
        elif op == "transmit":
            dev.transmit(at)
        elif op == "change":
            dev.change(at, **ev["fields"])
        elif op == "calibrate":
            dev.calibrate(at, ev["method"], over_air=ev["over_air"],
                          persisted=ev.get("persisted", True))
        elif op == "dev_norm":
            dev.dev_norm(at, ev["value"])
        elif op == "advance":
            dev.advance(at)
        else:
            raise ValueError("unknown script op %r" % op)
    sessions = {}
    for name, c in clients.items():
        s = bench._opened_for(c)
        st = c.statement or (s.statement if s is not None else None)
        if st is None:
            continue
        if c.keys is None:
            c.accept_opening(st, bench.identity)
        sessions[name] = {"slot": c.slot, "t_code": c.granted,
                          "open_hash": c.open_hash.hex(),
                          "k_d2v": c.keys.k_d2v.hex(),
                          "k_v2d": c.keys.k_v2d.hex(),
                          "opening": st.encode().hex()}
    return {"offers": bench.offers, "log": bench.log, "sessions": sessions}


if __name__ == "__main__":
    print(__doc__)
