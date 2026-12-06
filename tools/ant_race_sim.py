#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""A simulated race for the reference race server (provenance package
4c-server): model devices on a lossy ANT carriage, the REAL relay
(tools/ant_race_relay.py) on a simulated link, an untrusted network hop
between relay and server that can delay, drop, duplicate, reorder, hold and
rewrite records, the REAL scorer (tools/ant_race_scorer.py) and the REAL
race server (tools/ant_race_server.py).

    python -m unittest tools.test_ant_race_server

Test infrastructure, not a deliverable: package 4c-cases drives its race
acceptance cases through it. It imports the device model, the session layer
and the rig's seeded loss generators; the server never does.

Time: one world clock, a 32,768 Hz count `T`. The server's monotonic clock
in microseconds is 10^9 + T x 10^6 / 32768. A device counts its own
hardware clock from its boot, running fast by `ppm`. Every rider has one
channel; messages go out every channel period, a provenance slot every
`prov_every` messages (0x0B: one in four), a legacy power page in the
others.
"""

from __future__ import annotations

import collections
import dataclasses
import os
import random
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_pages  # noqa: E402
import ant_provenance as pv  # noqa: E402
import ant_provenance_model as model  # noqa: E402
import ant_provenance_rig as rig  # noqa: E402
import ant_provenance_session as session  # noqa: E402
import ant_provenance_trust as trust  # noqa: E402
import ant_race_relay as relay  # noqa: E402
import ant_race_scorer as scorer  # noqa: E402
import ant_race_server as srv  # noqa: E402
import gen_provenance_vectors as g1  # noqa: E402

HZ = model.SECOND
Loss = rig.Loss
UNIX_AT_ZERO = 1_796_000_000
POWER_PERIOD = model.POWER_PERIOD
FEC_PERIOD = model.FEC_PERIOD


def server_us(T: int) -> int:
    return 10 ** 9 + T * 15625 // 512


def counts(seconds: float) -> int:
    return int(round(seconds * HZ))


# ── Identities ─────────────────────────────────────────────────────────────


def dev_identity(boot_counter=12):
    """The vector device (published development keys): demo mode only."""
    ident = g1.identity()
    return dataclasses.replace(ident, boot_counter=boot_counter)


@dataclasses.dataclass
class Pki:
    """A root, batch and device certificates made at run time from fresh
    random keys (never published, so a competition chain can pass)."""

    mfr: int
    root_d: int
    batch: pv.Certificate
    batch_d: int
    policy: trust.Policy

    def device(self, serving=g1.SERVING, sibling=g1.SIBLING,
               equipment=pv.CLASS_TRAINER, boot_counter=12, device_d=None,
               serial=0x1234, issue_day=g1.ISSUE_DAY):
        d = device_d or pv.p256.generate_private_key()
        cert = pv.Certificate(
            assurance=0, issuer_key_id=pv.key_id(self.batch.public_key),
            manufacturer_id=self.mfr, model=0x0102, hw_revision=3,
            profiles=0b100 if equipment == pv.CLASS_WEIGHT_SCALE else 0b011,
            serial=serial, issue_date=issue_day,
            equipment_type=equipment,
            public_key=pv.compressed_of(d)).signed_by(self.batch_d)
        return model.DeviceIdentity(d, cert, serving, sibling, g1.FIRMWARE,
                                    boot_counter)

    def context(self, now=UNIX_AT_ZERO, mode=trust.MODE_COMPETITION,
                revoke=()):
        """`revoke`: [(kind, effective unix s, identifier)] in one list,
        sequence 1, signed by the root."""
        ctx = trust.TrustContext(mode, policy=self.policy,
                                 extra_batches=(self.batch,), now=now)
        if revoke:
            lst = pv.RevocationList(
                self.mfr, 1, now, pv.key_id(pv.compressed_of(self.root_d)),
                tuple(pv.RevocationEntry(k, e, i) for k, e, i in revoke)
            ).signed_by(self.root_d)
            ctx.apply_revocations([lst.encode()], now=now)
        return ctx


def make_pki(mfr=0x0123, classes=(pv.CLASS_TRAINER, pv.CLASS_POWER_METER),
             vouch_rules=None, root_not_after=0xFFFFFFFF,
             min_sequence=0, firmware_blocklist=(), min_assurance=0) -> Pki:
    root_d = pv.p256.generate_private_key()
    batch_d = pv.p256.generate_private_key()
    batch = pv.Certificate(
        assurance=0, issuer_key_id=pv.key_id(pv.compressed_of(root_d)),
        manufacturer_id=mfr, model=0, hw_revision=0,
        profiles=0b111 if pv.CLASS_WEIGHT_SCALE in classes else 0b011,
        serial=2, issue_date=g1.ISSUE_DAY, equipment_type=0,
        public_key=pv.compressed_of(batch_d), batch=True).signed_by(root_d)
    pin = trust.RootPin(mfr, pv.compressed_of(root_d), 0, root_not_after, True,
                        "run-time test root")
    kw = {}
    if vouch_rules is not None:
        kw["vouch_rules"] = vouch_rules
    policy = trust.Policy("race-sim", "1", (pin,), classes=tuple(classes),
                          revocation_min_sequence=((mfr, min_sequence),),
                          firmware_blocklist=tuple(firmware_blocklist),
                          min_assurance=min_assurance, **kw)
    return Pki(mfr, root_d, batch, batch_d, policy)


def demo_context(now=UNIX_AT_ZERO):
    """Demo mode trusting the vector root (published keys): every chain is
    "valid development signature" and nothing is eligible on the chain."""
    root = pv.compressed_of(g1.vector_key("root"))
    pin = trust.RootPin(255, root, 0, 0xFFFFFFFF, True, "vector root")
    policy = trust.Policy("race-sim-demo", "1", (pin,))
    return trust.TrustContext(trust.MODE_DEMO, policy=policy,
                              extra_batches=(g1.batch_certificate(),),
                              now=now)


# ── The untrusted network hop ──────────────────────────────────────────────


class Hop:
    """One direction between relay and server. Every line is delayed by
    `delay_s` (plus up to `jitter_s`); `drop`, `dup` and `reorder` are
    probabilities; `holds` [(start s, end s)] deliver everything sent in the
    span at its end; `tamper(line, t_s)` returns the lines to deliver
    instead (a hostile relay). Delivery keeps send order unless reordered."""

    def __init__(self, rng, delay_s=0.02, jitter_s=0.0, drop=0.0, dup=0.0,
                 reorder=0.0, holds=(), tamper=None):
        self.rng = rng
        self.delay_s, self.jitter_s = delay_s, jitter_s
        self.drop, self.dup, self.reorder = drop, dup, reorder
        self.holds = holds
        self.tamper = tamper
        self.q = []
        self.n = 0
        self.last_due = 0

    def push(self, t_s: float, line: str) -> None:
        lines = [line] if self.tamper is None else self.tamper(line, t_s)
        for ln in lines:
            if self.drop and self.rng.random() < self.drop:
                continue
            copies = 2 if self.dup and self.rng.random() < self.dup else 1
            for _ in range(copies):
                due = t_s + self.delay_s + self.rng.random() * self.jitter_s
                for a, b in self.holds:
                    if a <= t_s < b:
                        due = max(due, b + self.delay_s)
                if self.reorder and self.rng.random() < self.reorder:
                    due += self.rng.random() * 2.0
                else:
                    due = max(due, self.last_due)
                    self.last_due = due
                self.n += 1
                self.q.append((due, self.n, ln))

    def due(self, t_s: float) -> list:
        self.q.sort()
        out = []
        while self.q and self.q[0][0] <= t_s:
            out.append(self.q.pop(0)[2])
        return out

    def clear(self) -> None:
        self.q = []


# ── The simulated link ─────────────────────────────────────────────────────


class SimLink(relay.Link):
    """The rider's dongle as a slave on one channel: one acknowledged
    transfer in flight, one attempt per channel period, the frame or its ACK
    lost by the air's loss model; LINK_ATTEMPTS writes, then "failed"."""

    def __init__(self, channel: pv.Channel):
        super().__init__()
        self.channel = channel
        self.q = collections.deque()
        self.delivered = []

    def send_acked(self, ch, frame, done) -> None:
        if ch != self.channel:
            done(relay.FAILED)
            return
        self.q.append([bytes(frame), done, 0])

    def attempt(self, device_rx, lost, t_s: float) -> None:
        if not self.q:
            return
        head = self.q[0]
        head[2] += 1
        if not lost(t_s):
            device_rx(head[0])
            self.delivered.append(head[0])
            if not lost(t_s):
                self.q.popleft()
                head[1](relay.ACKED)
                return
        if head[2] >= relay.LINK_ATTEMPTS:
            self.q.popleft()
            head[1](relay.FAILED)


# ── A rider ────────────────────────────────────────────────────────────────


@dataclasses.dataclass
class RiderSpec:
    eid: str
    identity: object = None
    state: object = None
    power: object = None               # callable(t_s) -> watts
    carriage: str = "0x0B"             # or "fec"
    loss: object = None                # air loss (rig.Loss)
    up: dict = dataclasses.field(default_factory=dict)     # relay->server
    down: dict = dataclasses.field(default_factory=dict)   # server->relay
    legacy: dict = dataclasses.field(default_factory=dict)  # relay->scorer
    method: str | None = None
    feed: object = None                # srv.FeedInput
    kept_cert: bool = False
    ppm: int = 0
    boot_s: float = 0.0
    connect_s: float = 1.0
    declared: object = None            # pv.Channel scored, default serving
    session_params: object = None
    prov_every: int | None = None
    calibration_limit_s: float | None = 10.0
    token: bytes | None = None
    provenance_carriage: str = "ant"


class Rider:
    def __init__(self, world: "World", spec: RiderSpec, rng):
        self.w = world
        self.spec = spec
        self.rng = rng
        self.identity = spec.identity or dev_identity()
        self.state_template = spec.state
        self.period = POWER_PERIOD if spec.carriage == "0x0B" else FEC_PERIOD
        self.prov_every = spec.prov_every or (4 if spec.carriage == "0x0B"
                                              else 5)
        ch = self.identity.serving
        self.channel = pv.Channel(ch.devnum, ch.devtype, ch.txtype)
        self.loss = spec.loss or Loss(seed=rng.randrange(1 << 30))
        self.power = spec.power or (lambda t: 250)
        self.token = spec.token or bytes(rng.randrange(256)
                                         for _ in range(16))
        self.up = Hop(rng, **spec.up)
        self.down = Hop(rng, **spec.down)
        self.legacy_hop = Hop(rng, **spec.legacy)
        self.link = SimLink(self.channel)
        self.relay = relay.Relay(self.token, self.link, self._to_server,
                                 self._to_scorer, clock=self._relay_ms)
        self.conn = None
        self.conn_n = 0
        self.legacy_conn = None
        self.connected = False
        self.boot_T = counts(spec.boot_s)
        self.next_T = self.boot_T + self.period
        self.msg = 0
        self.evt = 0
        self.acc = 0
        self.injected_pages = []       # (T, page) rider-side injections
        self.air_injected = []         # (T, frame) straight to the device
        self.sent_pages = []
        self.device = None
        self.hooks = None
        self._boot(self.identity)

    # clocks
    def t_s(self, T=None) -> float:
        return (self.w.T if T is None else T) / HZ

    def device_at(self, T=None) -> int:
        T = self.w.T if T is None else T
        return (T - self.boot_T) * (10 ** 6 + self.spec.ppm) // 10 ** 6

    def _relay_ms(self) -> int:
        return server_us(self.w.T) // 1000 + 777

    def _boot(self, identity) -> None:
        ble = self.spec.provenance_carriage == "ble"
        if self.spec.session_params is not None:
            params = self.spec.session_params
        elif ble:
            params = session.SessionParams(floor_t_code=0, budget16=16)
        else:
            params = (session.SessionParams.power() if self.spec.carriage == "0x0B"
                      else session.SessionParams.fec())
        self.hooks = session.SessionLayer(params)
        st = self.state_template() if callable(self.state_template) else \
            (self.state_template or g1.trainer_state())
        cls = model.Device if self.spec.calibration_limit_s is None else \
            type("Limited", (rig.CalibrationLimitedDevice,),
                 {"limit": int(self.spec.calibration_limit_s * HZ)})
        self.device = cls(identity, st, update_period=self.period,
                          hooks=self.hooks,
                          transport_factory=session.SessionTransport,
                          one_second_ticks=ble)
        self.identity = identity

    def reboot(self) -> None:
        """A reboot: a new device instance, boot counter one higher, the
        accumulator from zero (12.2.6)."""
        self.boot_T = self.w.T
        self.next_T = self.boot_T + self.period
        self._boot(dataclasses.replace(
            self.identity, boot_counter=self.identity.boot_counter + 1))

    # connections
    def connect(self) -> None:
        self.conn_n += 1
        self.conn = "%s#%d" % (self.spec.eid, self.conn_n)
        self.legacy_conn = self.conn + "L"
        self.connected = True
        self.up.clear()
        self.down.clear()
        self.relay.hello_server()
        self.relay.hello_scorer()

    def disconnect(self) -> None:
        if not self.connected:
            return
        self.connected = False
        self.w.server.disconnect(self.conn, self.w.now)
        self.up.clear()
        self.down.clear()
        self.link.q.clear()

    def _to_server(self, line: str) -> None:
        if self.connected:
            self.up.push(self.t_s(), line)

    def _to_scorer(self, line: str) -> None:
        if self.connected:
            self.legacy_hop.push(self.t_s(), line)

    # one channel message
    def step(self) -> None:
        T = self.next_T
        self.next_T += self.period
        at = self.device_at(T)
        t = self.t_s(T)
        dev = self.device
        while self.air_injected and self.air_injected[0][0] <= T:
            dev.receive(self.air_injected.pop(0)[1], at)
        self.link.attempt(lambda f: dev.receive(f, at), self.loss.lost, t)
        watts = int(self.power(t))
        # The update covers the device time since the previous step: the
        # period at ppm 0, and never an overlap when the clock runs slow.
        dev.update(at, watts, at - self.device_at(T - self.period))
        dev.transmit(at)
        self.msg += 1
        page = None
        if self.msg % self.prov_every == 0:
            page = dev.claim(at)
            dev.sent(True, at)
        if page is None:
            page = self.legacy_page(watts)
        self.sent_pages.append((T, page))
        if not self.loss.lost(t):
            self.link.on_broadcast(self.channel, page)
        while self.injected_pages and self.injected_pages[0][0] <= T:
            self.link.on_broadcast(self.channel, self.injected_pages.pop(0)[1])

    def legacy_page(self, watts: int) -> bytes:
        self.evt = (self.evt + 1) & 0xFF
        self.acc = (self.acc + watts) & 0xFFFF
        if self.spec.carriage == "0x0B":
            return ant_pages.encode_power_std(self.evt, 90, self.acc,
                                              min(watts, 0xFFFE))
        inst = min(watts, 0xFFE)
        return bytes([0x19, self.evt, 90, self.acc & 0xFF, self.acc >> 8,
                      inst & 0xFF, (inst >> 8) & 0x0F, 0x30])

    # helpers for tests
    def latched(self, tick):
        return self.device.latched.get(tick)


# ── The world ──────────────────────────────────────────────────────────────


class World:
    """Riders, one race server and one scorer per rider."""

    def __init__(self, specs, *, seed=1, policy=None, trust_ctx=None,
                 race=None, event=None, server_rng=None):
        self.rng = random.Random(seed)
        self.T = 0
        self.schedule = []
        self.riders = {}
        for spec in specs:
            self.riders[spec.eid] = Rider(self, spec, random.Random(
                self.rng.randrange(1 << 30)))
        self.policy = policy or srv.RacePolicy()
        self.trust = trust_ctx or demo_context()
        self.race = race or srv.RaceConfig("race-1",
                                           unix_at_zero=UNIX_AT_ZERO - 1000)
        cfgs = []
        for eid, r in self.riders.items():
            s = r.spec
            feed = s.feed or srv.FeedInput("feed-" + eid)
            declared = s.declared
            cfgs.append(srv.EntrantConfig(
                eid, r.token, r.channel, feed, declared,
                r.identity.cert_bytes if s.kept_cert else None,
                provenance_carriage=s.provenance_carriage))
        self.server = srv.RaceServer(
            self.race, cfgs, trust_ctx=self.trust, policy=self.policy,
            emit=self._emit, event=event,
            rng=server_rng or random.Random(self.rng.randrange(1 << 30)))
        self.scorers = {}
        issued = self.server.issued()
        for eid, r in self.riders.items():
            ch = r.spec.declared or r.channel
            channel = scorer.Channel(ch.dev, ch.type, ch.tt)
            cls = r.identity.certificate.equipment_type
            if r.spec.method is None and cls in scorer.METHOD_BY_CLASS:
                cfg = scorer.ScorerConfig.for_source(
                    channel, cls, eid,
                    issued, accumulated_horizon_ms=self.policy.accumulated_horizon_ms)
            elif r.spec.method is None:
                # A class with no power scoring method (class 3): scored
                # instantaneous as before R160; the server's receipt then
                # refuses SPV for the method mismatch (R171).
                cfg = scorer.ScorerConfig(
                    channel, scorer.METHOD_INSTANTANEOUS, eid, issued,
                    accumulated_horizon_ms=self.policy.accumulated_horizon_ms)
            else:
                cfg = scorer.ScorerConfig(
                    channel, r.spec.method, eid, issued,
                    accumulated_horizon_ms=self.policy.accumulated_horizon_ms)
            name = self.server.entrants[eid].cfg.feed.name
            self.scorers[eid] = scorer.Scorer(
                cfg, lambda rec, name=name: self._feed(name, rec),
                clock=lambda: server_us(self.T) // 1000)
            self.at_time(r.spec.connect_s, r.connect)

    @property
    def now(self) -> int:
        return server_us(self.T)

    def _emit(self, conn, line) -> None:
        for r in self.riders.values():
            if r.connected and r.conn == conn:
                r.down.push(r.t_s(), line)

    def _feed(self, name, rec) -> None:
        import json
        self.server.handle_feed_line(name, json.dumps(rec), self.now)

    def at_time(self, t_s: float, fn) -> None:
        self.schedule.append((counts(t_s), len(self.schedule), fn))
        self.schedule.sort()

    def run(self, seconds: float) -> None:
        end = self.T + counts(seconds)
        while True:
            nxt = min(r.next_T for r in self.riders.values())
            if self.schedule:
                nxt = min(nxt, self.schedule[0][0])
            if nxt > end:
                break
            self.T = max(self.T, nxt)
            while self.schedule and self.schedule[0][0] <= self.T:
                self.schedule.pop(0)[2]()
            for r in self.riders.values():
                if r.next_T <= self.T:
                    r.step()
            self._deliver()
            self.server.poll(self.now)
        self.T = end
        self._deliver()
        self.server.poll(self.now)

    def _deliver(self) -> None:
        for eid, r in self.riders.items():
            t = r.t_s()
            for line in r.up.due(t):
                if r.connected:
                    self.server.handle_line(r.conn, line, self.now)
            for line in r.down.due(t):
                if r.connected:
                    r.relay.handle_server_line(line)
            sc = self.scorers[eid]
            for line in r.legacy_hop.due(t):
                sc.handle_line(line, now=self.now // 1000,
                               conn=r.legacy_conn)
            sc.advance(self.now // 1000)

    def finish_feeds(self) -> None:
        for eid, sc in self.scorers.items():
            sc.finish(self.now // 1000)
            self.server.close_feed(self.server.entrants[eid].cfg.feed.name)

    # race helpers
    def gun_at(self, t_s: float) -> None:
        self.race.scheduled_gun_us = server_us(counts(t_s))
        self.at_time(t_s, lambda: self.server.gun(self.now))

    def finish_at(self, eid: str, t_s: float) -> None:
        self.race.expected_finish_us[eid] = server_us(counts(t_s))

        def cross():
            # The platform tells its scorer where the line is (R167d).
            self.scorers[eid].finish_line(self.now // 1000)
            self.server.finish(eid, self.now, self.now)
        self.at_time(t_s, cross)

    def receipt(self, eid: str) -> dict:
        return self.server.receipt(eid, self.now)

    def entrant(self, eid: str):
        return self.server.entrants[eid]

    def sessions(self, eid: str) -> list:
        return [r.vs for r in self.server.entrants[eid].sessions]
