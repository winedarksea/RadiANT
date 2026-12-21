#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""An example external automation for an aero element (future-components
4.6): it sits on MQTT, outside RadiANT, reads a speed and the panel's state
from the dongle's topics, and stows the panel above one speed and deploys
it below another (hysteresis, and a minimum dwell between commands). Its
commands carry the command reason *external automation: speed* (actuator
12.7, class 2 detail 1, the byte 0x21). It sends nothing over the radio
itself: the dongle's act_ctrl (apps/dongle_thread, Phase 5a) holds the
component's slot and sends the commands.

    # A broker and a dongle with act_ctrl (needs paho-mqtt, installed as
    #   python -m pip install --target build/pydeps paho-mqtt)
    python tools/example_aero_automation.py --broker 192.168.1.10 \\
        --bridge radiant-1 --panel 0123456789abcdef \\
        --speed-uuid fedcba9876543210 --speed-field 3 --high 35 --low 28

    # No hardware, no broker: an in-process broker, a stand-in for the
    # dongle driving a reference aero panel (tools/ec_reference.py) over
    # RadiANT in-process, and a scripted ride
    python tools/example_aero_automation.py --dry-run

The rules it keeps (an external decision maker's share of 4.6):

- above --high km/h the panel goes to its "above" position (default stow,
  --stow %, 0); at or below --low km/h to its "below" position (default
  deploy, --deploy %, 100); in between nothing changes (hysteresis);
- at most one command per --dwell seconds, and one at a time (it waits for
  the result);
- nothing while the speed is stale (older than --stale s, or its sensor
  offline), not a finite number, or negative; the panel's state unknown
  (none yet, its status offline: act/state is published on change only,
  a page 1 already older than --stale when it was published, or a state
  that is not the contract's: any field the rules read missing or not a
  number), locked (any lock state but unlocked), in a rider override (page
  1 byte 4 bit 4: the rider wins), in a fault, or not in manual mode (in
  automatic mode the element's own automation decides). Fail closed: what
  it cannot read, it does not act on;
- a result of *unknown* (the command went out and nothing came back: it
  may have run) ends the wait like any terminal one. This automation's
  commands are absolute (move_to, set_position), so it may send again; a
  relative one would wait for the next act/state first (may_resend());
- the element's own guards still apply: it refuses what it must.

The broker is the trust boundary, both ways. Anyone who can publish to
``act/set`` moves the component through the dongle's slot; anyone who can
publish to the speed, ``status``, ``act/state`` or ``act/result`` topics
feeds this automation its inputs (a false speed moves the panel as surely
as a false command). Use a broker with authentication and TLS (--user,
the password from RADIANT_MQTT_PASSWORD or --password-file, --tls) and an
ACL that lets only the automation publish ``act/set`` and only the dongle
publish ``act/state``, ``act/result``, ``status`` and the bridge's sample
topics; the automation needs read access to those and nothing else.

THE MQTT CONTRACT is the ``CONTRACT`` table below, and it is the one place
it is written. Phase 5a's act_ctrl publishes and subscribes the same
topics. It follows apps/dongle_thread/src/mqtt_sink.c: everything under
``radiant/<bridge id>/<binding uuid>/``, the uuid 16 lower-case hex
digits, the bridge's samples as ``<field key>`` with the SI value as a
decimal string, per-binding liveness as ``status`` ("online"/"offline"),
and commands and results as plain text, as the bike light control's
``light/set`` and ``light/result`` (apps/dongle_thread/src/light_ctrl_cmd.h).
"""

from __future__ import annotations

import argparse
import dataclasses
import json
import math
import os
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(HERE))

import ant_component as A  # noqa: E402

PYDEPS = Path(os.environ.get("RADIANT_PYDEPS", ROOT / "build" / "pydeps"))

# ==========================================================================
# The MQTT contract (Phase 5a's act_ctrl matches it)
# ==========================================================================

CONTRACT = {
    # The bridge's existing sample topic (mqtt_sink.c): the value in SI
    # units as a decimal string ("8.333" m/s for a speed), not retained.
    "speed": "radiant/{bridge}/{speed_uuid}/{speed_field}",
    # The bridge's existing per-binding liveness: "online" / "offline",
    # retained.
    "speed_status": "radiant/{bridge}/{speed_uuid}/status",
    "component_status": "radiant/{bridge}/{uuid}/status",
    # act_ctrl: the component's state, retained JSON, published on every
    # change of its page 1: {"kind": <kind number>, "devnum": <device
    # number>, "page1": {<the kind's page 1 fields by their
    # tools/ant_component.py decode_page names, page_number left out>},
    # "age_ms": <ms since that page 1 was heard>}. For an aero element
    # page1 holds mode, requested, position, basis, moving, fault,
    # override, at_fallback, request_present, lock, last_state,
    # decision_reason. After a terminal act/result the next one waits for a
    # page 1 heard after that result (at most 2 s; then age_ms tells).
    "state": "radiant/{bridge}/{uuid}/act/state",
    # act_ctrl: a command, plain text, not retained:
    #   <command> [<arg> ...] [reason=<0-255>] [id=<1-65535>]
    # <command> is a Control Point command by its tools/
    # ant_component_control.py step name (move_to, set_position, stop,
    # lock, set_mode, apply_preset, ...), the args its parameters in
    # order as decimal numbers, reason= the command reason byte (actuator
    # 12.7; absent = none), id= a token echoed in the result.
    "set": "radiant/{bridge}/{uuid}/act/set",
    # act_ctrl: a result, plain text, not retained, one per state the
    # procedure reports:
    #   <command> <state> <reason or basis> [id=<token>]
    # <state>: accepted, pending, executing, completed, cancelled,
    # superseded, expired, blocked, rejected, failed, partial; or
    # unknown (reason 0) when the command went out and nothing came back:
    # it may have run unheard, so a relative command is not sent again
    # blindly (an absolute one may be); or, when the command never reached
    # the component (reason 0): lost (never sent), busy, no_component,
    # refused (an unparsable command).
    "result": "radiant/{bridge}/{uuid}/act/result",
}

RESULT_STATES = ("accepted", "pending", "executing", "completed", "cancelled",
                 "superseded", "expired", "blocked", "rejected", "failed",
                 "partial")
UNKNOWN_RESULT = "unknown"            # sent, never answered: it may have run
TRANSPORT_RESULTS = ("lost", "busy", "no_component", "refused")
TERMINAL_RESULTS = frozenset(RESULT_STATES[3:]) | frozenset(TRANSPORT_RESULTS) \
    | {UNKNOWN_RESULT}
# Commands that name where to go, not how far: sent twice they end in the
# same place. This automation sends only these.
ABSOLUTE_COMMANDS = frozenset({"move_to", "set_position"})
REASON_SPEED = A.CR_AUTOMATION << 4 | 1      # 0x21: external automation, speed


def topic(name, **kw) -> str:
    return CONTRACT[name].format(**kw)


def _number(v) -> bool:
    """A JSON number (bool is not one), finite."""
    return isinstance(v, (int, float)) and not isinstance(v, bool) and \
        math.isfinite(v)


def format_command(command, args=(), reason=None, token=None) -> str:
    parts = [command] + [str(int(a)) for a in args]
    if reason is not None:
        parts.append(f"reason={reason}")
    if token is not None:
        parts.append(f"id={token}")
    return " ".join(parts)


def parse_command(text: str):
    """(command, [args], reason or None, id or None); ValueError if the
    text is not a command."""
    words = text.strip().split()
    if not words or not words[0].replace("_", "").isalpha():
        raise ValueError(f"not a command: {text!r}")
    args, reason, token = [], None, None
    for w in words[1:]:
        if w.startswith("reason="):
            reason = int(w[7:])
            if not 0 <= reason <= 0xFF:
                raise ValueError("reason 0-255")
        elif w.startswith("id="):
            token = int(w[3:])
        else:
            args.append(int(w))
    return words[0], args, reason, token


def format_result(command, state, reason, token=None) -> str:
    out = f"{command} {state} {reason}"
    return out + (f" id={token}" if token is not None else "")


def parse_result(text: str):
    """(command, state, reason, id or None)."""
    words = text.strip().split()
    if len(words) < 3:
        raise ValueError(f"not a result: {text!r}")
    token = None
    for w in words[3:]:
        if w.startswith("id="):
            token = int(w[3:])
    return words[0], words[1], int(words[2]), token


def state_name(state: int) -> str:
    return "partial" if state == A.PARTIAL else A.STATE_NAMES[state]


def may_resend(command: str, state: str) -> bool:
    """After a terminal result: may the same command go again without
    first reading the component's state? Not a relative one whose result
    is *unknown*: it may have run, and would then run twice."""
    return state != UNKNOWN_RESULT or command in ABSOLUTE_COMMANDS


# ==========================================================================
# MQTT clients
# ==========================================================================

def topic_matches(pattern: str, name: str) -> bool:
    p, n = pattern.split("/"), name.split("/")
    for i, part in enumerate(p):
        if part == "#":
            return True
        if i >= len(n) or part not in ("+", n[i]):
            return False
    return len(p) == len(n)


class FakeBroker:
    """An in-process broker: topic filters with + and #, retained
    messages, delivery in publish order."""

    def __init__(self):
        self.subs = []                   # (filter, callback)
        self.retained = {}
        self.log = []                    # (topic, payload, retain)

    def publish(self, topic_, payload, retain=False):
        payload = payload.encode() if isinstance(payload, str) else bytes(payload)
        self.log.append((topic_, payload, retain))
        if retain:
            self.retained[topic_] = payload
        for pattern, cb in list(self.subs):
            if topic_matches(pattern, topic_):
                cb(topic_, payload)

    def subscribe(self, pattern, cb):
        self.subs.append((pattern, cb))
        for t, payload in list(self.retained.items()):
            if topic_matches(pattern, t):
                cb(t, payload)


class FakeClient:
    """The client interface the automation uses, on a FakeBroker."""

    def __init__(self, broker):
        self.broker = broker

    def subscribe(self, pattern, cb):
        self.broker.subscribe(pattern, cb)

    def publish(self, topic_, payload, retain=False):
        self.broker.publish(topic_, payload, retain)

    def loop(self, timeout_s):
        pass


class PahoClient:
    """The same interface on paho-mqtt (from build/pydeps if there)."""

    def __init__(self, host, port=1883, client_id="radiant-aero-example",
                 user=None, password=None, tls=False):
        if PYDEPS.is_dir() and str(PYDEPS) not in sys.path:
            sys.path.insert(0, str(PYDEPS))
        try:
            import paho.mqtt.client as mqtt
        except ImportError as exc:
            raise SystemExit("paho-mqtt is not installed. Run:\n  python -m "
                             f"pip install --target {PYDEPS} paho-mqtt") \
                from exc
        try:
            self.c = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2,
                                 client_id=client_id)
        except AttributeError:               # paho-mqtt 1.x
            self.c = mqtt.Client(client_id=client_id)
        self.subs = []
        self.c.on_message = self._on_message
        if user:
            self.c.username_pw_set(user, password)
        if tls:
            self.c.tls_set()
        self.c.connect(host, port, keepalive=30)

    def _on_message(self, _c, _u, msg):
        for pattern, cb in self.subs:
            if topic_matches(pattern, msg.topic):
                cb(msg.topic, bytes(msg.payload))

    def subscribe(self, pattern, cb):
        self.subs.append((pattern, cb))
        self.c.subscribe(pattern)

    def publish(self, topic_, payload, retain=False):
        self.c.publish(topic_, payload, qos=0, retain=retain)

    def loop(self, timeout_s):
        self.c.loop(timeout=timeout_s)


# ==========================================================================
# The automation
# ==========================================================================

@dataclasses.dataclass
class Settings:
    bridge: str
    panel: str                    # the aero element's binding uuid
    speed_uuid: str
    speed_field: str
    high_kmh: float = 35.0
    low_kmh: float = 28.0
    above: str = "stow"           # what happens above --high: stow or deploy
    stow_pct: int = 0
    deploy_pct: int = 100
    semantic: bool = False        # SET_POSITION (home 0 / deployed 1) instead
    dwell_s: float = 5.0
    stale_s: float = 3.0
    result_wait_s: float = 10.0

    def check(self):
        for name in ("bridge", "panel", "speed_uuid", "speed_field"):
            value = getattr(self, name)
            # A topic level: a wildcard or a separator would subscribe to,
            # or publish on, topics that are not this component's.
            if not value or any(ch in value for ch in "+#/\0"):
                raise ValueError(f"--{name.replace('_', '-')}: one topic "
                                 "level, no '+', '#' or '/'")
        for name in ("high_kmh", "low_kmh", "dwell_s", "stale_s",
                     "result_wait_s"):
            if not math.isfinite(getattr(self, name)):
                raise ValueError(f"{name}: a finite number")
        if self.low_kmh >= self.high_kmh:
            raise ValueError("--low must be below --high (the hysteresis)")
        if self.above not in ("stow", "deploy"):
            raise ValueError("--above: stow or deploy")
        for p in (self.stow_pct, self.deploy_pct):
            if not 0 <= p <= 100:
                raise ValueError("positions are 0-100 %")


class AeroAutomation:
    """The decision maker. `clock.now` is in ms. Feed it MQTT through the
    client; call tick() as often as convenient."""

    def __init__(self, client, settings: Settings, clock, out=print):
        settings.check()
        self.client, self.s, self.clock, self.out = client, settings, clock, out
        self.speed_kmh = None
        self.speed_t = None
        self.speed_online = True
        self.state = None
        self.state_age_ms = None      # page 1's age when act/state was sent
        self.component_online = True
        self.want = None              # "stow" / "deploy": the hysteresis memory
        self.pending = None           # (token, command text, sent at)
        self.await_state = False      # an unknown relative command: read first
        self.last_cmd_t = None
        self.token = 0
        self.sent = []                # (time, text)
        self.results = []             # (time, text)
        kw = dict(bridge=settings.bridge, uuid=settings.panel,
                  speed_uuid=settings.speed_uuid,
                  speed_field=settings.speed_field)
        self.topics = {name: topic(name, **kw) for name in CONTRACT}
        client.subscribe(self.topics["speed"], self._on_speed)
        client.subscribe(self.topics["speed_status"], self._on_speed_status)
        client.subscribe(self.topics["state"], self._on_state)
        client.subscribe(self.topics["component_status"],
                         self._on_component_status)
        client.subscribe(self.topics["result"], self._on_result)

    # --- in ---

    def _on_speed(self, _t, payload):
        try:
            mps = float(payload.decode())
        except (UnicodeDecodeError, ValueError):
            return
        if not math.isfinite(mps) or mps < 0 or \
                not math.isfinite(mps * 3.6):
            # "nan" and "inf" parse as floats: neither is a speed, and the
            # last good one goes stale rather than stand for it
            return
        self.speed_kmh = mps * 3.6
        self.speed_t = self.clock.now

    def _on_speed_status(self, _t, payload):
        self.speed_online = payload.strip() == b"online"

    def _on_component_status(self, _t, payload):
        self.component_online = payload.strip() == b"online"

    # The page 1 fields the rules read: each must be there, and a number.
    STATE_FIELDS = ("lock", "override", "fault", "mode", "position",
                    "requested", "request_present")

    def _on_state(self, _t, payload):
        """act/state. One that is not the contract's (not a JSON object,
        page1 not an object, a field the rules read missing or not a
        number, no age) leaves the state unknown: fail closed."""
        try:
            doc = json.loads(payload.decode())
        except (UnicodeDecodeError, ValueError):
            doc = None
        if not isinstance(doc, dict) or doc.get("kind") != A.KIND_AERO:
            self.state = None
            return
        page1 = doc.get("page1")
        age = doc.get("age_ms")
        if not isinstance(page1, dict) or not _number(age) or age < 0 or \
                not all(_number(page1.get(k)) for k in self.STATE_FIELDS):
            self.state = None
            return
        self.state = page1
        self.state_age_ms = age
        self.await_state = False

    def _on_result(self, _t, payload):
        try:
            command, state, reason, token = parse_result(payload.decode())
        except (UnicodeDecodeError, ValueError):
            return
        self.results.append((self.clock.now, payload.decode()))
        if self.pending and token == self.pending[0] and \
                state in TERMINAL_RESULTS:
            self.out(f"  [{self.clock.now / 1000:7.1f} s] result: "
                     f"{payload.decode()}")
            self.pending = None
            if not may_resend(command, state):
                # it may have run: nothing more until act/state says
                self.await_state = True

    # --- decide ---

    def hold_reason(self):
        """Why nothing may be commanded now, or None."""
        now = self.clock.now
        if self.speed_kmh is None or not self.speed_online or \
                now - self.speed_t > self.s.stale_s * 1000:
            return "speed stale"
        if self.state is None or not self.component_online:
            return "panel state unknown"
        if self.state_age_ms > self.s.stale_s * 1000:
            return "panel state stale"
        if self.await_state:
            return "last result unknown"
        st = self.state
        if st["lock"] != A.LOCK_UNLOCKED:
            return "locked"
        if st["override"]:
            return "rider override"
        if st["fault"]:
            return "fault"
        if st["mode"] != A.MODE_MANUAL:
            return "not in manual mode"
        return None

    def target_of(self, want):
        if self.s.semantic:
            return 0 if want == "stow" else 1
        return self.s.stow_pct if want == "stow" else self.s.deploy_pct

    def at_target(self, want):
        st = self.state
        if self.s.semantic:
            pos = self.s.stow_pct if want == "stow" else self.s.deploy_pct
        else:
            pos = self.target_of(want)
        req = st.get("requested") if st.get("request_present") else None
        here = st.get("position")
        return req == pos or (req is None and here is not None and
                              abs(here - pos) <= 1)

    def tick(self):
        """One decision; returns the command text sent, or None."""
        now = self.clock.now
        if self.pending and now - self.pending[2] > self.s.result_wait_s * 1000:
            self.out(f"  [{now / 1000:7.1f} s] no result for "
                     f"{self.pending[1]!r}")
            self.pending = None
        if self.speed_kmh is not None:
            below = "deploy" if self.s.above == "stow" else "stow"
            if self.speed_kmh > self.s.high_kmh:
                self.want = self.s.above
            elif self.speed_kmh <= self.s.low_kmh:
                self.want = below
        if self.want is None or self.pending:
            return None
        if self.hold_reason() is not None:
            return None
        if self.at_target(self.want):
            return None
        if self.last_cmd_t is not None and \
                now - self.last_cmd_t < self.s.dwell_s * 1000:
            return None
        self.token = self.token % 0xFFFF + 1
        command = "set_position" if self.s.semantic else "move_to"
        text = format_command(command, [self.target_of(self.want)],
                              REASON_SPEED, self.token)
        self.pending = (self.token, text, now)
        self.last_cmd_t = now
        self.sent.append((now, text))
        self.out(f"  [{now / 1000:7.1f} s] {self.speed_kmh:5.1f} km/h: "
                 f"{self.want} -> {text}")
        self.client.publish(self.topics["set"], text)
        return text


# ==========================================================================
# Dry run: a stand-in for the dongle's act_ctrl, and a scripted ride
# ==========================================================================

class DongleStandIn:
    """What act_ctrl does for one component, as the contract says: it holds
    a RadiANT slot on an in-process component (tools/ant_component_control
    .py over a ModelLink), takes `act/set`, publishes `act/result` for
    every state and `act/state` on each change of page 1. Also publishes
    the bridge's speed topics for the scripted ride."""

    def __init__(self, client, bridge, uuid, component):
        import ant_component_control as C
        self.C = C
        self.client, self.bridge, self.uuid = client, bridge, uuid
        self.c = component
        self.link = C.ModelLink(component)
        self.session = C.ComponentSession(self.link, component.kind,
                                          out=lambda *_: None)
        self.session.pair(scalar=bytes(range(7, 39)))
        self.state_topic = topic("state", bridge=bridge, uuid=uuid)
        self.result_topic = topic("result", bridge=bridge, uuid=uuid)
        self.last_page1 = None
        self.page1_t = None
        self.queue = []
        client.subscribe(topic("set", bridge=bridge, uuid=uuid),
                         lambda _t, p: self.queue.append(p.decode()))
        client.publish(topic("component_status", bridge=bridge, uuid=uuid),
                       "online", retain=True)

    def _publish_state(self):
        page = self.session.pages.get((1,))
        if page is None:
            return
        if page != self.last_page1:
            self.last_page1 = page
            self.page1_t = self.link.clock.now
            f = A.decode_page(self.c.kind, page)
            f.pop("page_number", None)
            f.pop("seq", None)
            self.client.publish(self.state_topic, json.dumps({
                "kind": self.c.kind, "devnum": self.c.devnum, "page1": f,
                "age_ms": 0}), retain=True)

    def _run(self, text):
        try:
            command, args, reason, token = parse_command(text)
            step = ":" + ",".join(str(a) for a in args) if args else ""
            fields = self.C.parse_step(self.c.kind, command + step).fields
            if fields is None:
                raise ValueError("not a Control Point command")
            if reason is not None:
                fields["reason"] = reason
        except ValueError:
            words = text.split()
            token = next((int(w[3:]) for w in words if w.startswith("id=")
                          and w[3:].isdigit()), None)
            self.client.publish(self.result_topic, format_result(
                words[0] if words else "?", "refused", 0, token))
            return
        r = self.session.command(fields, timeout_s=10.0)
        if not r.states:
            # sent and never answered: unknown; never sent: lost
            self.client.publish(self.result_topic, format_result(
                command, UNKNOWN_RESULT if r.counter is not None else "lost",
                0, token))
        for state, why in r.states:
            self.client.publish(self.result_topic, format_result(
                command, state_name(state), why, token))
            self._publish_state()

    def step(self, messages=2):
        for _ in range(messages):
            self.session.pump()
        self._publish_state()
        while self.queue:
            self._run(self.queue.pop(0))
            self.session.pump()
            self._publish_state()


def ride_profile(t_s):
    """km/h at t: a climb out at 20, up to 45, hovering about the
    thresholds, down to 15."""
    if t_s < 10:
        return 20.0
    if t_s < 30:
        return 20.0 + (t_s - 10) * 1.25              # to 45
    if t_s < 50:
        return 45.0
    if t_s < 70:
        return 31.0 + (3.0 if int(t_s) % 2 else -2.0)   # 29-34: in between
    if t_s < 80:
        return 45.0 - (t_s - 70) * 3.0               # to 15
    return 15.0


def dry_run(seconds=100.0, settings=None, out=print, profile=ride_profile,
            component=None):
    """A ride against a reference aero panel; returns (automation, stand-in,
    broker)."""
    import ec_reference as R
    s = settings or Settings(bridge="radiant-dry", panel="00000000000000a1",
                             speed_uuid="00000000000000b2", speed_field="3")
    broker = FakeBroker()
    c = component or R.build("aero-panel", clock=A.FakeClock(1000.0))
    c.confirm_stationary()
    dongle = DongleStandIn(FakeClient(broker), s.bridge, s.panel, c)
    clock = c.clock
    auto = AeroAutomation(FakeClient(broker), s, clock, out=out)
    speed_topic = topic("speed", bridge=s.bridge, speed_uuid=s.speed_uuid,
                        speed_field=s.speed_field)
    broker.publish(topic("speed_status", bridge=s.bridge,
                         speed_uuid=s.speed_uuid), "online", retain=True)
    start = clock.now
    next_speed = start
    while clock.now - start < seconds * 1000.0:
        t = (clock.now - start) / 1000.0
        if clock.now >= next_speed:
            broker.publish(speed_topic, f"{profile(t) / 3.6:.3f}")
            next_speed += 250.0
        dongle.step()
        auto.tick()
        dongle.step(0)
    return auto, dongle, broker


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--broker", help="MQTT broker host")
    ap.add_argument("--port", type=int, default=1883)
    ap.add_argument("--user", help="broker user name")
    ap.add_argument("--password-file",
                    help="a file holding the broker password (default: the "
                         "RADIANT_MQTT_PASSWORD environment variable; never "
                         "on the command line, where other users of the "
                         "machine can read it)")
    ap.add_argument("--tls", action="store_true", help="TLS to the broker")
    ap.add_argument("--bridge", help="the dongle's bridge id "
                    "(CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID)")
    ap.add_argument("--panel", help="the aero element's binding uuid")
    ap.add_argument("--speed-uuid", help="the speed sensor's binding uuid")
    ap.add_argument("--speed-field", default="3",
                    help="the speed's field key on the bridge")
    ap.add_argument("--high", type=float, default=35.0, help="km/h")
    ap.add_argument("--low", type=float, default=28.0, help="km/h")
    ap.add_argument("--above", default="stow", choices=("stow", "deploy"),
                    help="what happens above --high (the other below --low)")
    ap.add_argument("--stow", type=int, default=0, help="stowed position, %%")
    ap.add_argument("--deploy", type=int, default=100,
                    help="deployed position, %%")
    ap.add_argument("--semantic", action="store_true",
                    help="SET_POSITION home/deployed (a discrete element)")
    ap.add_argument("--dwell", type=float, default=5.0, help="s between commands")
    ap.add_argument("--stale", type=float, default=3.0,
                    help="s after which a speed or state is stale")
    ap.add_argument("--dry-run", action="store_true",
                    help="no broker, no radio: a scripted ride in-process")
    ap.add_argument("--seconds", type=float, default=100.0,
                    help="dry run: how long the ride is")
    args = ap.parse_args(argv)
    if args.dry_run:
        s = Settings(bridge="radiant-dry", panel="00000000000000a1",
                     speed_uuid="00000000000000b2", speed_field="3",
                     high_kmh=args.high, low_kmh=args.low, above=args.above,
                     stow_pct=args.stow, deploy_pct=args.deploy,
                     dwell_s=args.dwell, stale_s=args.stale)
        try:
            s.check()
        except ValueError as e:
            ap.error(str(e))
        auto, _dongle, _broker = dry_run(args.seconds, s)
        print(f"dry run: {len(auto.sent)} command(s) in {args.seconds:g} s")
        return 0
    for name in ("broker", "bridge", "panel", "speed_uuid"):
        if not getattr(args, name):
            ap.error(f"--{name.replace('_', '-')} is required (or --dry-run)")
    s = Settings(bridge=args.bridge, panel=args.panel.lower(),
                 speed_uuid=args.speed_uuid.lower(),
                 speed_field=args.speed_field, high_kmh=args.high,
                 low_kmh=args.low, above=args.above, stow_pct=args.stow,
                 deploy_pct=args.deploy, semantic=args.semantic,
                 dwell_s=args.dwell, stale_s=args.stale)
    try:
        s.check()
    except ValueError as e:
        ap.error(str(e))

    class Clock:
        @property
        def now(self):
            return time.monotonic() * 1000.0

    password = os.environ.get("RADIANT_MQTT_PASSWORD")
    if args.password_file:
        try:
            password = Path(args.password_file).read_text(
                encoding="utf-8").rstrip("\r\n")
        except OSError as e:
            ap.error(f"--password-file: {e}")
    if password and not args.user:
        ap.error("a password needs --user")
    client = PahoClient(args.broker, args.port, user=args.user,
                        password=password, tls=args.tls)
    auto = AeroAutomation(client, s, Clock())
    print(f"watching {auto.topics['speed']} and {auto.topics['state']}; "
          f"commands to {auto.topics['set']}")
    try:
        while True:
            client.loop(0.2)
            auto.tick()
    except KeyboardInterrupt:
        return 0


if __name__ == "__main__":
    sys.exit(main())
