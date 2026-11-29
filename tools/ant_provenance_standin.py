#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""A MINIMAL device session stand-in for testing the verifier (package
4b-verifier). NOT the device session model: package 4b-device writes that,
on the same seam, and replaces this module in the cross-check.

It subclasses `ant_provenance_model.SessionHooks` (the frozen device model's
session seam) and does only what a verifier test needs from a device, from
the text of section 12.1.9 and 12.1.10:

  * admission by 12.1.10 (lowest free slot; granted T = max(requested,
    floor), raised until the checkpoint load fits the budget);
  * checkpoints at every latched tick on the session's T grid from the
    start notice's tick, each a finished page computed at the latch;
  * the start notice at the end of the opening statement's first pass, its
    effective tick the session's first checkpoint tick;
  * a state notice at the latch where a new epoch is first seen;
  * SESSION_CTL: one candidate counter in a window of 8, the duplicate rule,
    F_dev, keepalive -> time echo, set T -> T-change notice (granted or
    refused, effective at the first boundary of the new T), close -> latch,
    echo, final page and the signed close, rule 7's release;
  * the 300 s idle timeout and the 8 h lifetime with a terminal notice.

Fault hooks for attack tests (`clock_skew_c64`, `forge`) are explicit
fields, off by default. Times are the model's 32,768 Hz counts.
"""

from __future__ import annotations

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_model as model  # noqa: E402

IDLE = 300 * model.SECOND
LIFETIME = 8 * 3600 * model.SECOND


class Slot:
    def __init__(self):
        self.state = "free"            # free, opening, open, held, ending
        self.keys = None
        self.t_code = None
        self.open_hash = None
        self.first_tick = None         # the start notice's tick
        self.pending_t = None          # (eff tick, new code)
        self.n_last = 0
        self.accepted = False
        self.last_payload = None
        self.stored = []               # stored reply pages
        self.f_dev = 0
        self.idle_at = None
        self.life_at = None
        self.epoch = None
        self.close_counter = None
        self.vouch_since_open = 0
        self.dn_low = None
        self.dn_high = None
        self.dn_unavail = 0


class StandinSessions(model.SessionHooks):
    """See the module docstring. `floor_t_code` and `budget16` are the
    carriage's provisional admission inputs (0x0B: 2 s and 9/16 pages per
    second); `ephemeral` an optional callable(slot) -> private scalar, for
    reproducible vectors."""

    def __init__(self, *, floor_t_code=0, budget16=9, f_dev=64,
                 ephemeral=None):
        self.floor = floor_t_code
        self.budget16 = budget16
        self.f_dev_cap = f_dev
        self.ephemeral = ephemeral
        self.slots = {0: Slot(), 1: Slot()}
        self.log = []

    # ── admission ──────────────────────────────────────────────────────────

    def _load(self, skip=None) -> int:
        return sum(8 >> s.t_code for i, s in self.slots.items()
                   if i != skip and s.state in ("opening", "open"))

    def admit(self, device, req, at):
        free = [i for i, s in self.slots.items() if s.state == "free"
                and not device.transport.slot_busy(i)]
        load = self._load()
        granted = max(req.t_code, self.floor)
        while granted < 3 and load + (8 >> granted) > self.budget16:
            granted += 1
        if not free or load + (8 >> granted) > self.budget16:
            return None
        return free[0], granted

    def ephemeral_key(self, device, slot, at):
        if self.ephemeral is not None:
            return self.ephemeral(slot)
        return pv.p256.generate_private_key()

    def session_opened(self, device, slot, statement, open_hash, keys, req,
                       at):
        s = self.slots[slot] = Slot()
        s.state = "opening"
        s.keys = keys
        s.t_code = statement.t_code
        s.open_hash = open_hash
        s.idle_at = at + IDLE
        s.life_at = at + LIFETIME
        s.epoch = statement.manifest.settings.epoch
        s.vouch_since_open = statement.manifest.vouch
        self._dev_norm(s, device.state.dev_norm)

    def slot_state(self, device, slot):
        st = self.slots[slot].state
        return "free" if st == "ending" else st

    def first_pass_done(self, device, slot, at):
        s = self.slots[slot]
        if s.state != "opening":
            return
        s.state = "open"
        step = 1 << s.t_code
        s.first_tick = -(-device.next_n // step) * step
        self._notice(device, slot, "start", pv.TChangeInput(
            slot, s.first_tick, s.t_code, 0, pv.END_NONE, 0), at)

    def close_expired(self, device, slot, at):
        self.slots[slot] = Slot()

    def sessions_open(self, device):
        return any(s.state in ("opening", "open") for s in self.slots.values())

    # ── timers ────────────────────────────────────────────────────────────

    def deadlines(self, device):
        out = []
        for s in self.slots.values():
            if s.state in ("opening", "open"):
                out.append(min(s.idle_at, s.life_at))
        return out

    def on_timer(self, device, at):
        for i, s in self.slots.items():
            if s.state in ("opening", "open") and min(s.idle_at,
                                                      s.life_at) <= at:
                reason = pv.END_IDLE if s.idle_at <= at else pv.END_LIFETIME
                self._terminal(device, i, reason, at)

    def _terminal(self, device, slot, reason, at):
        s = self.slots[slot]
        self._notice(device, slot, "terminal", pv.TChangeInput(
            slot, device.last_latched.tick, s.t_code, 0, reason,
            pv.COUNTER_TERMINAL), at)
        device.transport.end_open(slot, at)
        s.state = "free"
        self.log.append((at, "terminal", slot, reason))

    # ── the latch: checkpoints and state notices ───────────────────────────

    def on_latch(self, device, latched):
        for i, s in self.slots.items():
            if s.state not in ("opening", "open"):
                continue
            # R67: state notices are raised from the opening's signing.
            if latched.epoch != s.epoch:
                s.epoch = latched.epoch
                self._notice(device, i, "state", pv.StateInput(
                    i, latched.settings.first_affected_tick, latched.epoch),
                    latched.at)
            if s.state != "open":
                continue
            if s.pending_t is not None and latched.tick >= s.pending_t[0]:
                s.t_code = s.pending_t[1]
                s.pending_t = None
            if latched.tick < s.first_tick or \
                    latched.tick % (1 << s.t_code):
                continue
            mi = pv.CheckpointInput(i, latched.tick, s.t_code,
                                    latched.energy, latched.epoch)
            device.transport.queue_checkpoint(
                i, pv.checkpoint_page(s.keys.k_d2v, mi), latched.at)

    def on_state_change(self, device, at):
        for s in self.slots.values():
            if s.state in ("opening", "open"):
                s.vouch_since_open |= device.state.vouch
                self._dev_norm(s, device.state.dev_norm)

    def _dev_norm(self, s, value):
        if value == pv.DEV_NORM_UNAVAILABLE:
            s.dn_unavail = 1
            return
        s.dn_low = value if s.dn_low is None else min(s.dn_low, value)
        s.dn_high = value if s.dn_high is None else max(s.dn_high, value)

    def _notice(self, device, slot, kind, mi, at):
        page = pv.notice_page(self.slots[slot].keys.k_d2v, mi)
        device.transport.queue_notice(slot, kind, page, at)
        return page

    # ── SESSION_CTL (12.1.10) ──────────────────────────────────────────────

    def is_duplicate(self, device, ctl, at):
        s = self.slots[ctl.slot]
        return s.accepted and ctl.payload() == s.last_payload

    def session_ctl(self, device, frame, ctl, at):
        s = self.slots[ctl.slot]
        payload = ctl.payload()
        if s.accepted and payload == s.last_payload:
            if s.stored:
                device.transport.queue_duplicate_reply(ctl.slot, s.stored, at)
            return
        if s.state == "held":
            # Rule 7: only the release (close, exactly the close's counter
            # plus one, no window) is evaluated.
            if ctl.sub_op != pv.SUBOP_CLOSE or s.keys is None:
                return
            n = s.close_counter + 1
            if n % 8 != ctl.counter_bits:
                return
            if self._mac_ok(s, ctl, n):
                device.transport.release_slot(ctl.slot, at)
                self.slots[ctl.slot] = Slot()
                self.log.append((at, "released", ctl.slot))
            else:
                s.f_dev += 1
                if s.f_dev >= self.f_dev_cap:
                    s.keys = None
            return
        n = s.n_last + 1 + ((ctl.counter_bits - (s.n_last + 1)) % 8)
        if n > s.n_last + 8:
            return
        if not self._mac_ok(s, ctl, n):
            s.f_dev += 1
            self.log.append((at, "ctl failed", ctl.slot, s.f_dev))
            if s.f_dev >= self.f_dev_cap:
                self._terminal(device, ctl.slot, pv.END_F_DEV, at)
            return
        s.n_last = n
        s.accepted = True
        s.last_payload = payload
        s.idle_at = at + IDLE
        dt = device.device_time(at)
        if ctl.sub_op == pv.SUBOP_KEEPALIVE:
            s.stored = [self._notice(device, ctl.slot, "echo",
                                     pv.EchoInput(ctl.slot, n, dt), at)]
        elif ctl.sub_op == pv.SUBOP_SET_T:
            self._set_t(device, s, ctl, n, at)
        else:
            self._close(device, s, ctl.slot, n, at)

    def _mac_ok(self, s, ctl, n) -> bool:
        good = pv.SessionCtl.build(s.keys.k_v2d, pv.ControlInput(
            ctl.sub_op, ctl.slot, ctl.t_code, n))
        return good.tag == ctl.tag

    def _set_t(self, device, s, ctl, n, at):
        new = ctl.t_code
        load = self._load(skip=ctl.slot)
        tick = model.c64(at) >> 7
        granted = new >= self.floor and load + (8 >> new) <= self.budget16
        code = new if granted else s.t_code
        step = 1 << code
        eff = (tick // step + 1) * step
        if granted:
            s.pending_t = (eff, new)
        mi = pv.TChangeInput(ctl.slot, eff, code, 0 if granted else 1,
                             pv.END_NONE, n)
        s.stored = [self._notice(device, ctl.slot, "t_change", mi, at)]

    def _close(self, device, s, slot, n, at):
        # R71: the close's own latch raises no checkpoint and no state
        # notice for the closing session.
        s.state = "closing"
        device.latch_crossed(at, "close")
        lt = device.state_manifest(at)
        dt = device.device_time(at)
        echo = self._notice(device, slot, "echo", pv.EchoInput(slot, n, dt),
                            at)
        final = self._notice(device, slot, "final", pv.FinalInput(
            slot, n, dt, lt.energy, lt.epoch), at)
        s.stored = [echo, final]
        s.pending_t = None
        s.close_counter = n
        device.transport.close_accepted(slot, at)
        low = pv.DEV_NORM_UNAVAILABLE if s.dn_low is None else s.dn_low
        high = pv.DEV_NORM_UNAVAILABLE if s.dn_high is None else s.dn_high
        tail = pv.CloseTail(slot, dt, low, high,
                            1 if (s.dn_unavail or s.dn_low is None) else 0,
                            s.vouch_since_open | lt.vouch)
        st = device.signer.sign_close(lt, lt.energy, s.open_hash, tail)
        device.transport.submit_close(slot, st.encode(), at)
        s.state = "held"
        self.log.append((at, "closed", slot, n))
