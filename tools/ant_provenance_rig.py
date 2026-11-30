#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""A test rig for the provenance verifier (package 4b-verifier): a model
device with a session layer, a lossy ANT carriage, a rider-side relay that
can delay, hold, drop, inject and replay, and a minimal server driver around
the verifier session (tools/ant_provenance_verifier.py).

    python -m unittest tools.test_ant_provenance_verifier_rig

The session layer is package 4b-device's `SessionLayer`
(tools/ant_provenance_session.py), the real one, so these tests are the
cross-check of the verifier against it. `hooks` takes any other
`ant_provenance_model.SessionHooks` subclass with the same seam.

Time: the device's 32,768 Hz count (`at`) drives the loop, one step per
channel message; the server's monotonic clock in microseconds is derived
from it with an optional device clock error (`device_ppm`: the device clock
runs fast by that much). Loss is seeded, so every run is reproducible.

The driver is NOT the race server (package 4c-server): it does what the
verifier needs and section 12 requires of a server (send the open, a
keepalive at once and every 120 s, repeats after a lost echo, at most six
ahead, fetch what the verifier wants, RESEND missing frames, close and
release), with no race logic.
"""

from __future__ import annotations

import os
import random
import sys
from dataclasses import dataclass, field

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_model as model  # noqa: E402
import ant_provenance_session as session  # noqa: E402
import ant_provenance_verifier as ver  # noqa: E402
import gen_provenance_vectors as g1  # noqa: E402

S = model.SECOND
POWER_PERIOD = model.POWER_PERIOD        # 0x0B, 8182 counts
FEC_PERIOD = model.FEC_PERIOD            # FE-C, 8192 counts
CROSSING_S = 204.6                       # a 0x0B / FE-C pair's beat (ADR 0024)


# ── Loss ────────────────────────────────────────────────────────────────────


@dataclass
class Loss:
    """Seeded loss, the three generators of the plan's loss gate:

      * `scattered`: each frame lost with this probability (5 to 8 % in
        this room);
      * `crossings`: clustered loss at channel crossings (ADR 0024): every
        204.6 s a window of `crossing_s` seconds in which each frame is lost
        with probability `crossing_p`, and one run of `crossing_run`
        consecutive frames lost outright (the measured eight in a row);
      * `clusters`: [(start s, duration s, probability)], e.g. a sprint end
        and a coast.

    It applies to device pages, request frames and their ACKs alike."""

    seed: int = 1
    scattered: float = 0.0
    crossings: bool = False
    crossing_s: float = 3.0
    crossing_p: float = 0.6
    crossing_run: int = 8
    crossing_phase_s: float = 37.0
    clusters: tuple = ()

    def __post_init__(self):
        self.rng = random.Random(self.seed)
        self.run_left = 0
        self.run_window = None

    def lost(self, t_s: float) -> bool:
        p = self.scattered
        if self.crossings:
            k = int((t_s - self.crossing_phase_s) // CROSSING_S)
            start = self.crossing_phase_s + k * CROSSING_S
            if k >= 0 and start <= t_s < start + self.crossing_s:
                if self.run_window != k:
                    self.run_window = k
                    self.run_left = self.crossing_run
                if self.run_left > 0:
                    self.run_left -= 1
                    return True
                p = max(p, self.crossing_p)
        for start, dur, prob in self.clusters:
            if start <= t_s < start + dur:
                p = max(p, prob)
        return self.rng.random() < p


# ── The relay (untrusted, rider side) ──────────────────────────────────────


@dataclass
class Relay:
    """Delays in seconds each way; `holds` [(start s, end s)]: pages sent
    in that span arrive at its end, in order (a stalled relay)."""

    up_s: float = 0.02
    down_s: float = 0.02
    holds: tuple = ()

    def arrival(self, t_s: float) -> float:
        for start, end in self.holds:
            if start <= t_s < end:
                return end + self.down_s
        return t_s + self.down_s


# ── The rig ────────────────────────────────────────────────────────────────


@dataclass
class ServerOpen:
    session: ver.VerifierSession
    tid: int
    issued: int


class CalibrationLimitedDevice(model.Device):
    """R77 (section 12.1.8 epoch rule 2) on top of the frozen model, which
    does not have it: a calibration that arrives within `limit` counts of
    the last one the device performed is answered with that calibration's
    stored result. It performs nothing, changes no setting and bumps no
    epoch. The frozen module is not edited."""

    limit = 10 * S
    last_calibration = None
    refused_calibrations = 0

    def calibrate(self, at, method, *, over_air, persisted=True):
        if self.last_calibration is not None and \
                at - self.last_calibration < self.limit:
            self.advance(at)
            self.refused_calibrations += 1
            return
        self.last_calibration = at
        super().calibrate(at, method, over_air=over_air, persisted=persisted)


class Rig:
    """One device, one relay, one server with up to two verifier sessions
    for the device (an entrant's budget R shared)."""

    def __init__(self, *, seed=1, t_code=3, carriage="0x0B", loss=None,
                 relay=None, hooks=None, device_ppm=0, policy=None,
                 power=None, state=None, prov_every=None, keepalive_s=120,
                 pen_keepalives=3, deterministic_keys=False,
                 identity=None, cls=pv.CLASS_TRAINER,
                 calibration_limit_s=None, release_settle_s=10,
                 transport=None):
        self.rng = random.Random(seed ^ 0x5EED)
        self.t_code = t_code
        self.period = POWER_PERIOD if carriage == "0x0B" else FEC_PERIOD
        # One provenance slot every `prov_every` messages: an int, or a
        # callable(t_s) for a share that changes (FE-C under commands).
        every = prov_every or (4 if carriage == "0x0B" else 5)
        self.prov_every = every if callable(every) else (lambda t_s: every)
        self.prov_count = 0
        self.loss = loss or Loss(seed=seed)
        self.relay = relay or Relay()
        self.policy = policy or ver.VerifierPolicy()
        self.power = power or (lambda t_s: 250)
        self.device_ppm = device_ppm
        self.keepalive_s = keepalive_s
        self.pen_keepalives = pen_keepalives
        self.release_settle_s = release_settle_s
        self.deterministic = deterministic_keys
        params = (session.SessionParams.power() if carriage == "0x0B"
                  else session.SessionParams.fec())
        eph = None
        if deterministic_keys:
            # Published keys of the session module, one per accepted open.
            names = iter(range(16))
            eph = lambda slot, at: session.session_key(
                "device-ephemeral-%d" % next(names))
        self.hooks = hooks or session.SessionLayer(params, ephemeral=eph)
        ident = identity or g1.identity()
        self.cert = ident.certificate
        self.serving = ident.serving
        st = state or g1.trainer_state()
        if calibration_limit_s is None:
            device_cls = model.Device
        else:
            device_cls = type("Limited", (CalibrationLimitedDevice,),
                              {"limit": int(calibration_limit_s * S)})
        # `transport`: the device's Transport class (default the session
        # layer's SessionTransport; set 2's capture pins PreR131Transport,
        # ruling R142).
        self.device = device_cls(ident, st, update_period=self.period,
                                 hooks=self.hooks,
                                 transport_factory=transport or
                                 session.SessionTransport)
        self.budget = ver.EntrantBudget(self.policy.R)
        self.dv = ver.DeviceVerifier(self.budget)
        self.at = 0
        self.msg = 0
        self.tid = 0
        self.uplink = []                 # frames waiting to be issued
        self.relay_q = []                # [frame, at the relay, attempts]
        self.unreported = []             # ACK reports still travelling
        self.last_issue = 0
        self.downlink = []               # (arrival at, page)
        self.injected = []               # (at, page) attacker pages
        self.tamper = None               # callable(page, at) -> page | None
        self.uplink_tamper = None        # callable(frame, at) -> [frames]
        self.uplink_injected = []        # (at, frame) straight to the device
        self.objects = {}                # (kind, toggle) -> {index: frame}
        self.object_seen = {}            # (kind, toggle) -> last frame at
        self.resent = {}                 # (kind, toggle) -> RESEND count
        self.opens = []                  # ServerOpen
        self.fetch = None                # (session, nonce, tid, issued)
        self.fetch_after = 0
        self.fetch_issued = False
        self.outcomes = []               # (at, Outcome)
        self.sent_pages = []             # (at, page or None) on the air
        self.statuses = []
        self.events = []                 # the verifier's input record
        self.ka_due = {}                 # session -> next keepalive at
        self.ka_wait = {}                # session -> (counter, sent at, n)
        self.schedule = []               # (at, callable)
        self.closing = {}                # session -> close requested at
        self.released = set()
        self.close_seen = {}             # session -> close verified at

    # ── clocks ─────────────────────────────────────────────────────────────

    def t_s(self, at=None) -> float:
        return (self.at if at is None else at) / S

    def server_us(self, at=None) -> int:
        """The server's monotonic clock at device count `at`. With
        `device_ppm` the device clock runs fast by that much."""
        at = self.at if at is None else at
        return 10 ** 9 + at * 10 ** 12 // (32768 * (10 ** 6
                                                    + self.device_ppm))

    def count_of_s(self, t_s: float) -> int:
        return int(round(t_s * S))

    # ── server actions ─────────────────────────────────────────────────────

    def _next_tid(self) -> int:
        self.tid = (self.tid + 1) % 16
        return self.tid

    def send_frames(self, frames, tag=None):
        for f in frames:
            self.uplink.append((bytes(f), tag))

    def open(self, t_code=None, verifier_d=None, context=None):
        """Open a session: a fresh verifier key and context hash."""
        t_code = self.t_code if t_code is None else t_code
        if verifier_d is None:
            verifier_d = (g1.vector_key("verifier-ephemeral-%d"
                                        % len(self.opens))
                          if self.deterministic else
                          pv.p256.generate_private_key())
        if context is None:
            context = bytes(self.rng.randrange(256) for _ in range(15))
        s = ver.VerifierSession(cert=self.cert, serving=self.serving,
                                verifier_d=verifier_d, context_hash=context,
                                requested_t=t_code, policy=self.policy,
                                budget=self.budget)
        self.dv.add(s)
        tid = self._next_tid()
        req = pv.OpenSession(pv.raw_of(verifier_d), t_code, context)
        frames = pv.split_request(pv.OP_OPEN_SESSION, tid, req.payload())
        self.send_frames(frames[:-1])
        self.send_frames(frames[-1:], ("open_last", s))
        self.opens.append(ServerOpen(s, tid, self.at))
        return s

    def control(self, s, sub_op, t_code=0):
        sent = s.control(sub_op, t_code, self.server_us())
        self.events.append(("control", self.server_us(), sub_op, t_code,
                            sent.counter))
        self._send_ctl(s, sent.payload)
        return sent

    def _send_ctl(self, s, payload):
        frame = pv.split_request(pv.OP_SESSION_CTL, self._next_tid(),
                                 payload)[0]
        self.send_frames([frame])

    def keepalive(self, s):
        """A new keepalive if the counter rules allow, else a repeat of the
        pending frame (12.1.10: at most six ahead)."""
        if s.can_advance():
            sent = self.control(s, pv.SUBOP_KEEPALIVE)
            self.ka_wait[s] = (sent.counter, self.at, 0)
        else:
            p = s.pending_frame()
            if p is not None:
                self._send_ctl(s, s.repeat(p.counter, self.server_us()))
                self.ka_wait[s] = (p.counter, self.at, 0)

    def _fetch(self, s):
        nonce = bytes(self.rng.randrange(256) for _ in range(16))
        tid = self._next_tid()
        frames = pv.split_request(pv.OP_GET_STATEMENT, tid,
                                  pv.get_statement_payload(nonce))
        self.send_frames(frames[:-1])
        self.send_frames(frames[-1:], ("fetch_last", s, nonce))
        self.fetch = (s, nonce, tid, self.at)
        self.fetch_issued = False

    def at_time(self, t_s, fn):
        self.schedule.append((self.count_of_s(t_s), fn))
        self.schedule.sort(key=lambda x: x[0])

    def inject(self, t_s, page):
        self.injected.append((self.count_of_s(t_s), bytes(page)))
        self.injected.sort(key=lambda x: x[0])

    # ── the loop ───────────────────────────────────────────────────────────

    def run(self, seconds: float):
        end = self.at + self.count_of_s(seconds)
        while self.at + self.period <= end:
            self.step()

    def step(self):
        self.msg += 1
        self.at += self.period
        at = self.at
        while self.schedule and self.schedule[0][0] <= at:
            _, fn = self.schedule.pop(0)
            fn()
        self._uplink(at)
        watts = self.power(self.t_s(at))
        self.device.update(at, watts, self.period)
        self.device.transmit(at)
        self.prov_count += 1
        if self.prov_count >= self.prov_every(self.t_s(at)):
            self.prov_count = 0
            page = self.device.claim(at)
            self.device.sent(True, at)
            if page is not None and not self.loss.lost(self.t_s(at)):
                arr = self.count_of_s(self.relay.arrival(self.t_s(at)))
                self.downlink.append((max(arr, at), page))
            self.sent_pages.append((at, page))
        while self.injected and self.injected[0][0] <= at:
            self.downlink.append(self.injected.pop(0))
        self.downlink.sort(key=lambda x: x[0])
        while self.downlink and self.downlink[0][0] <= at:
            arr, page = self.downlink.pop(0)
            self._host_rx(page, arr)
        self._drive(at)

    def _uplink(self, at):
        """The server issues request frames to the relay (a frame's first
        send is its issue, 12.4.2); each reaches the relay `up_s` later,
        and the relay sends one acknowledged frame per channel period,
        retrying a lost frame or a lost ACK. The last frame of a
        multi-frame request is issued once the relay has reported the
        earlier ones acknowledged (`down_s` after the ACK), so the bracket
        it anchors is tight, or 2 s after the one before it, so that a
        slow relay still delivers the whole request inside the device's
        10 s reassembly window (12.3.4)."""
        while self.uplink:
            frame, tag = self.uplink[0]
            last = tag is not None and tag[0] in ("open_last", "fetch_last")
            if last and (self.relay_q or self.unreported) and \
                    at < self.last_issue + 2 * S:
                break
            self.uplink.pop(0)
            self.last_issue = at
            self.relay_q.append([frame, at + self.count_of_s(self.relay.up_s),
                                 0])
            if last and tag[0] == "open_last":
                tag[1].open_sent(self.server_us(at))
                self.events.append(("open_sent", self.server_us(at)))
            elif last:
                self.fetch_issued = True
                tag[1].fetch_sent(tag[2], self.server_us(at))
                self.events.append(("fetch_sent", self.server_us(at),
                                    tag[2].hex()))
        self.unreported = [r for r in self.unreported if r > at]
        while self.uplink_injected and self.uplink_injected[0][0] <= at:
            self.device.receive(self.uplink_injected.pop(0)[1], at)
        if not self.relay_q or self.relay_q[0][1] > at:
            return
        head = self.relay_q[0]
        head[2] += 1
        t = self.t_s(at)
        if not self.loss.lost(t):
            frames = [head[0]]
            if self.uplink_tamper is not None:
                frames = self.uplink_tamper(head[0], at)
            for f in frames:
                self.device.receive(f, at)
            if not self.loss.lost(t):
                self.relay_q.pop(0)
                self.unreported.append(at + self.count_of_s(
                    self.relay.down_s))
                return
        if head[2] > 400:
            self.relay_q.pop(0)

    @property
    def inflight(self):
        """Something is still on its way to the device."""
        return self.relay_q[0] if self.relay_q else None

    # ── host side ──────────────────────────────────────────────────────────

    def _host_rx(self, page, arr):
        if self.tamper is not None:
            page = self.tamper(page, arr)
            if page is None:
                return
        now = self.server_us(arr)
        if page[0] == pv.PAGE_SESSION:
            self.events.append(("page", now, page.hex()))
            for o in self.dv.on_page(page, now):
                self.outcomes.append((arr, o))
            return
        f = pv.decode_response_frame(page)
        if f.kind == pv.KIND_STATUS:
            self._status(pv.StatusFrame.decode(page), arr)
            return
        key = (f.kind, f.toggle)
        parts = self.objects.setdefault(key, {})
        if f.index in parts and parts[f.index] != page:
            # Same kind and toggle, different bytes: a new object (the
            # toggle alternates), so the stale partial one is dropped.
            parts.clear()
            self.resent.pop(key, None)
        parts[f.index] = page
        self.object_seen[key] = arr
        try:
            kind, toggle, subtype, obj = pv.join_object(parts.values())
        except pv.MalformedError:
            return
        del self.objects[key]
        self.object_seen.pop(key, None)
        self.resent.pop(key, None)
        self._object(kind, subtype, obj, now)

    def _object(self, kind, subtype, obj, now):
        if kind == pv.KIND_STATEMENT and subtype == pv.STATEMENT_OPEN:
            for o in self.opens:
                if o.session.state == "opening":
                    self.events.append(("opening", now, obj.hex()))
                    out = o.session.on_opening_statement(obj, now)
                    self.outcomes.extend((self.at, x) for x in out)
                    if o.session.state == "active":
                        self.ka_due[o.session] = self.at
            return
        if kind == pv.KIND_STATEMENT and subtype == pv.STATEMENT_PLAIN:
            for s in self.dv.sessions:
                if s.fetch_inflight is not None:
                    self.events.append(("statement", now, obj.hex()))
                    out = s.on_statement(obj, now)
                    self.outcomes.extend((self.at, x) for x in out)
            return
        if kind == pv.KIND_CLOSE:
            for s in self.dv.sessions:
                if s.close_counter is not None and s.close is None:
                    self.events.append(("close", now, obj.hex()))
                    s.on_close_object(obj, now)
                    if s.close is not None:
                        break

    def _status(self, st, arr):
        self.statuses.append((arr, st.status, st.request_op_byte, st.detail))
        tid = st.request_op_byte & 0x0F
        op = st.request_op_byte >> 4
        if op == pv.OP_GET_STATEMENT and self.fetch is not None and \
                self.fetch[2] == tid:
            s, nonce = self.fetch[0], self.fetch[1]
            s.fetch_failed(nonce, self.server_us(arr))
            self.events.append(("fetch_failed", self.server_us(arr),
                                nonce.hex()))
            self.fetch = None
            wait = st.detail if st.status == pv.STATUS_RATE_LIMITED else 3
            self.fetch_after = arr + wait * S
        if op == pv.OP_RESEND and st.status == pv.STATUS_NOT_SUPPORTED and \
                st.detail == pv.DETAIL_NOT_HELD:
            for o in self.opens:
                if o.session.state == "opening":
                    # The opening statement is gone: abandon, open again.
                    o.session.state = "ended"
                    self.objects = {k: v for k, v in self.objects.items()
                                    if k[0] != pv.KIND_STATEMENT}
                    self.object_seen = {k: v for k, v in
                                        self.object_seen.items()
                                        if k[0] != pv.KIND_STATEMENT}
                    self.at_time(self.t_s() + 2, lambda: self.open())
        if op == pv.OP_OPEN_SESSION:
            for o in self.opens:
                if o.tid == tid and o.session.state == "opening":
                    o.session.state = "ended"
                    self.at_time(self.t_s() + 2, lambda: self.open())

    # ── the driver ─────────────────────────────────────────────────────────

    def _drive(self, at):
        if self.uplink or self.inflight is not None:
            busy = True
        else:
            busy = False
        for s in list(self.dv.sessions):
            if s.state != "active":
                continue
            w = s.wants()
            if w["keepalive"] and not busy and s not in self.ka_wait:
                self.keepalive(s)
                busy = True
            if w["fetch"] and self.fetch is None and not busy and \
                    at >= self.fetch_after:
                self._fetch(s)
                busy = True
            if s in self.closing:
                continue
            wait = self.ka_wait.get(s)
            if wait is not None and s.confirmed >= wait[0]:
                self.ka_wait.pop(s)
                wait = None
            if wait is not None and at - wait[1] > 3 * S and not busy:
                counter, _, n = wait
                if n < 2 and counter == s.next_counter - 1:
                    self._send_ctl(s, s.repeat(counter, self.server_us()))
                    self.ka_wait[s] = (counter, at, n + 1)
                else:
                    self.ka_wait.pop(s)
                    self.keepalive(s)
                busy = True
            due = self.ka_due.get(s)
            if due is not None and at >= due and not busy and \
                    s not in self.ka_wait:
                self.keepalive(s)
                busy = True
                n_sent = sum(1 for x in s.sent.values()
                             if x.kind == "keepalive")
                gap = 5 if n_sent < self.pen_keepalives else self.keepalive_s
                self.ka_due[s] = at + gap * S
        # The verifier owns the fetch timeout (VerifierSession.poll); the
        # rig forgets its fetch once the verifier no longer has it in
        # flight, and never before the fetch was issued (security L5).
        for s in self.dv.sessions:
            f = s.fetch_inflight
            s.poll(self.server_us())
            if f is not None and s.fetch_inflight is None:
                self.events.append(("fetch_failed", self.server_us(),
                                    f["nonce"].hex()))
        if self.fetch is not None and self.fetch_issued:
            s, nonce = self.fetch[0], self.fetch[1]
            f = s.fetch_inflight
            if f is None or f["nonce"] != nonce:
                self.fetch = None
        self._repairs(at, busy)
        self._close_follow_up(at)

    def _repairs(self, at, busy):
        """RESEND what an object is missing once its first pass is over (a
        first pass sends each frame once; loss is repaired by RESEND,
        12.3.5): when its last frame was seen and nothing came for 10 s, or
        when nothing came for 20 s. At most four RESENDs per object (the
        device's cap; a held close is exempt but four suffice here)."""
        if busy:
            return
        for key, seen in list(self.object_seen.items()):
            kind, toggle = key
            parts = self.objects[key]
            count = None
            if 0 in parts:
                length = pv.decode_response_frame(parts[0]).data[0]
                count = pv.object_frame_count(length)
            done = count is not None and (count - 1) in parts
            if not ((done and at - seen >= 10 * S) or at - seen >= 20 * S):
                continue
            mask = 0
            for i in range(count or 32):
                if i not in parts:
                    mask |= 1 << i
            n = self.resent.get(key, 0)
            if not mask or n >= 4:
                continue
            self.resent[key] = n + 1
            if kind == pv.KIND_CLOSE:
                slot = next((s.slot for s in self.dv.sessions
                             if s.close_counter is not None and
                             s.close is None), 0)
                rs = pv.Resend(kind, toggle, slot, mask)
            elif kind == pv.KIND_STATEMENT and any(
                    o.session.state == "opening" for o in self.opens):
                used = {x.slot for x in self.dv.sessions
                        if x.state == "active"}
                slot = 0 if 0 not in used else 1
                rs = pv.Resend(kind, toggle, slot, mask, held_open=1)
            else:
                rs = pv.Resend(kind, toggle, 0, mask)
            self.send_frames(pv.split_request(pv.OP_RESEND, self._next_tid(),
                                              rs.payload()))
            self.object_seen[key] = at
            return

    def close(self, s):
        """Close at once (12.2.6 close at the line); the release follows
        the close object once its echo and final page have verified, or
        `release_settle_s` (10 s) after the close verified, whichever is
        first (R86): the release frees the slot and drops its queue, so an
        earlier one would lose a late final page."""
        self.closing[s] = None
        self.ka_wait.pop(s, None)

    def _close_follow_up(self, at):
        for s, when in list(self.closing.items()):
            if when is None:
                # The close waits until the counter rules allow a new one.
                if s.state == "active" and s.close_counter is None and \
                        s.can_advance():
                    self.control(s, pv.SUBOP_CLOSE)
                    self.closing[s] = at
                elif s.state == "active" and s.close_counter is None and \
                        not self.uplink and self.inflight is None:
                    p = s.pending_frame()
                    if p is not None and at % (3 * S) < self.period:
                        self._send_ctl(s, s.repeat(p.counter,
                                                   self.server_us()))
                continue
            if (s.close is not None or s.close_signed) and \
                    s not in self.released:
                seen = self.close_seen.setdefault(s, at)
                settled = s.final is not None and \
                    s.close_counter in s.echo_time
                # R86: a session that no longer judges (denied, or ended)
                # has nothing to wait for.
                if settled or not s.judging or \
                        at - seen >= self.release_settle_s * S:
                    self.released.add(s)
                    self.control(s, pv.SUBOP_CLOSE)      # the release
                elif at - when > 4 * S and not self.uplink and \
                        self.inflight is None:
                    # While waiting, repeat the close: the device answers
                    # the duplicate from its stored echo and final page
                    # (R68), so a lost one comes back before the release.
                    self._send_ctl(s, s.repeat(s.close_counter,
                                               self.server_us()))
                    self.closing[s] = at
            elif s.close is None and s.close_counter is not None and \
                    s.final is None and at - when > 4 * S and \
                    s.close_counter not in s.echo_time and \
                    s.release_counter is None and not s.close_signed and \
                    not self.uplink and self.inflight is None:
                self._send_ctl(s, s.repeat(s.close_counter,
                                           self.server_us()))
                self.closing[s] = at

    # ── helpers for tests ──────────────────────────────────────────────────

    def session(self, i=0) -> ver.VerifierSession:
        return self.dv.sessions[i]

    def charged(self) -> int:
        return sum(1 for _, o in self.outcomes if o.charged)

    def device_energy(self, tick: int) -> int:
        return self.device.latched[tick].energy
