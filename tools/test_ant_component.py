#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Tests of tools/ant_component.py: every reference vector through the one
encoder, the crypto and carriage helpers, and the state machines' rules
(actuator Parts 2-3, the stable parts of section 28, the kinds' documents)."""

from __future__ import annotations

import importlib.util
import json
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent


def _load(name):
    if name in sys.modules:
        return sys.modules[name]
    spec = importlib.util.spec_from_file_location(name, HERE / (name + ".py"))
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


A = _load("ant_component")
VECTORS = ROOT / "tests" / "vectors" / "ecomp"
KEY1 = bytes(range(16))
KEY2 = bytes(range(16, 32))
KEY3 = bytes(range(32, 48))
REQUEST = {"opcode": A.OP_REQUEST_CONTROL, "description_revision": 0xFF,
           "battery": 90, "battery_status": 0}


def make(kind, **cfg):
    return A.make_component(kind, clock=A.FakeClock(1000.0), **cfg)


def radiant(c, key=KEY1, window=A.WINDOW_REMOTE, request=True):
    """Pair a RadiANT controller in a window and start its session."""
    c.open_window(window)
    index = c.pair_radiant(key)
    assert index >= 0, index
    ctl = A.RadiantController(key, index, c.device_type, c.devnum, c.clock,
                              component=c)
    if request:
        n = ctl.send(REQUEST)
        assert ctl.results[n][0] == A.COMPLETED, ctl.results[n]
    return ctl


def ble(c, address="C0FFEE000001", window=A.WINDOW_APP, request=True,
        level=2):
    """Bond a BLE app; level 4 for one that adds controllers (10.2: Add
    Controller carries a key and needs level 4 always)."""
    c.open_window(window)
    ctl = A.BleController(c, address, bonded=False)
    assert ctl.pair(level=level) >= 0
    if request:
        ctl.send(REQUEST)
    return ctl


def run(c, ctl, fields, **kw):
    """Send one command; return (state, reason)."""
    n = ctl.send(fields, **kw)
    return ctl.result(n)


def events(c, code):
    return [p for p in c.event_ring if p[3] == code]


# --------------------------------------------------------------------------
# Codecs
# --------------------------------------------------------------------------

class VectorTests(unittest.TestCase):
    def test_every_vector_round_trips(self):
        files = sorted(VECTORS.glob("*.json"))
        self.assertTrue(files)
        total = 0
        for path in files:
            doc = json.loads(path.read_text(encoding="utf-8"))
            kind = A.KIND_BY_DEVICE_TYPE.get(int(doc["device_type"], 16), 0) \
                if doc.get("device_type") else 0
            for vec in doc["vectors"]:
                with self.subTest(file=path.name, vector=vec["name"]):
                    self.assertEqual(A.check_vector(kind, vec), [])
                total += 1
        self.assertGreaterEqual(total, 238)

    def test_checker_uses_this_module(self):
        checker = _load("check_ecomp_vectors")
        self.assertEqual(checker.main(), 0)


class CryptoTests(unittest.TestCase):
    def test_x25519_rfc7748(self):
        k = bytes.fromhex("a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a"
                          "2244ba449ac4")
        u = bytes.fromhex("e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a9"
                          "03a6d0ab1c4c")
        self.assertEqual(A.x25519(k, u).hex(), "c3da55379de9c6908e94ea4df28d08"
                         "4f32eccf03491c71f754b4075577a28552")
        a = bytes.fromhex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177"
                          "fba51db92c2a")
        b = bytes.fromhex("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f"
                          "8b27ff88e0eb")
        shared = "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742"
        self.assertEqual(A.x25519(a, A.x25519_public(b)).hex(), shared)
        self.assertEqual(A.x25519(b, A.x25519_public(a)).hex(), shared)

    def test_k_slot_is_symmetric(self):
        a, b = bytes([1] * 32), bytes([2] * 32)
        pa, pb = A.x25519_public(a), A.x25519_public(b)
        self.assertEqual(A.k_slot_exchange(a, pb), A.k_slot_exchange(b, pa))

    def test_command_burst_verifies_and_rejects_a_flip(self):
        ks = A.k_session(KEY1, 0x12345678, 0x1234)
        burst = A.encode_command_burst(ks, 0x73, 0x1234, 0x12345678, 2, 0, 9, 0,
                                       bytes([A.OP_STOP]))
        self.assertTrue(A.verify_command_burst(ks, 0x73, 0x1234, 0x12345678,
                                               burst))
        bad = bytearray(burst)
        bad[8] ^= 1
        self.assertFalse(A.verify_command_burst(ks, 0x73, 0x1234, 0x12345678,
                                                bytes(bad)))


class CarriageTests(unittest.TestCase):
    def test_burst_split_and_reassembly(self):
        data = bytes(range(24))
        parts = A.burst_split(data)
        self.assertEqual([p[0] for p in parts], [0, 1, 2])
        asm = A.BurstAssembler()
        got = [asm.feed(*p) for p in parts]
        self.assertEqual(got[-1], data)
        asm2 = A.BurstAssembler()
        asm2.feed(*parts[0])
        self.assertIsNone(asm2.feed(*parts[2]))     # out of sequence: dropped

    def test_ri_counter_and_press_ids(self):
        self.assertEqual(A.ri_full_counter(5, 4), 5)
        self.assertEqual(A.ri_full_counter(5, 5), 5 + 4096)
        self.assertEqual(A.ri_full_counter(0, 0xFFF), 0x1000)
        self.assertTrue(A.press_is_new(1, 0))
        self.assertFalse(A.press_is_new(0, 0))
        self.assertFalse(A.press_is_new(200, 10))
        self.assertTrue(A.press_is_new(0, None))
        self.assertEqual(A.ri_press_id(1, A.ACT_PRESSED, 4, None), 5)
        self.assertEqual(A.ri_press_id(0, A.ACT_RELEASED, 5, 4), 4)
        self.assertEqual(A.ri_press_id(2, A.ACT_RELEASED, 5, None), 6)

    def test_ri_press_ids_with_no_open_press(self):
        """14.4: P's own 2 bits mean P on *released* and *held*, and 4 ahead
        of it on *pressed*. The other values mean 1-3 ahead on all three."""
        for p in (0, 1, 5, 6, 7, 128, 253, 255):
            for ahead in range(1, 4):
                q = (p + ahead) & 0xFF
                for action in (A.ACT_PRESSED, A.ACT_RELEASED, A.ACT_HELD):
                    self.assertEqual(A.ri_press_id(q & 3, action, p, None), q)
            self.assertEqual(A.ri_press_id(p & 3, A.ACT_PRESSED, p, None),
                             (p + 4) & 0xFF)
            self.assertEqual(A.ri_press_id(p & 3, A.ACT_RELEASED, p, None), p)
            self.assertEqual(A.ri_press_id(p & 3, A.ACT_HELD, p, None), p)
            # another press open (its bits differ): the same reading
            self.assertEqual(A.ri_press_id(p & 3, A.ACT_RELEASED, p,
                                           (p - 1) & 0xFF), p)
        for low2 in range(4):                     # a new session: no P
            for action in (A.ACT_PRESSED, A.ACT_RELEASED, A.ACT_HELD):
                self.assertEqual(A.ri_press_id(low2, action, None, None), low2)

    def test_age_codes(self):
        self.assertEqual(A.max_age_ms(7, 1000), 640)
        self.assertEqual(A.max_age_ms(0, 1000), 1000)
        self.assertEqual(A.age_so_far_byte(10.1), 2)
        self.assertEqual(A.age_so_far_byte(9999), 0xFC)
        self.assertEqual(A.ri_age_code(150), 2)
        self.assertEqual(A.ri_age_code(5000), 15)

    def test_rounding(self):
        self.assertEqual(A.round_up_target(1, 3), 33)
        self.assertEqual(A.round_up_target(34, 3), 66)
        self.assertEqual(A.round_up_target(0, 3), 0)
        self.assertEqual(A.round_up_target(5, 0, 20), 20)
        self.assertEqual(A.round_up_target(50, 0, 20), 50)

    def test_pairing_frames(self):
        pub = bytes(range(32))
        asm = A.KeySetAssembler(A.PAGE_PAIRING_REPLY)
        got = None
        for i in range(6):
            got = asm.feed(A.encode_key_frame(A.PAGE_PAIRING_REPLY, i, pub)) or got
        self.assertEqual(got, pub)
        beacon = A.encode_pairing_beacon({"kind": 7, "window": 1, "has_ble": 0,
                                          "position": 0, "room": 3,
                                          "remaining_s": 10})
        d = A.decode_pairing_beacon(beacon)
        self.assertEqual((d["frame"], d["kind"], d["room"]), ("beacon", 7, 3))


# --------------------------------------------------------------------------
# The common model
# --------------------------------------------------------------------------

class SessionTests(unittest.TestCase):
    def test_request_control_first(self):
        c = make("suspension")
        ctl = radiant(c, request=False)
        self.assertEqual(run(c, ctl, {"opcode": A.OP_SET_POSITION,
                                      "semantic": 2}),
                         (A.REJECTED, A.R_STALE_SESSION))
        n = ctl.send(REQUEST)
        self.assertEqual(ctl.results[n][0], A.COMPLETED)

    def test_request_control_needs_the_description(self):
        c = make("gear_changer", gear_count=11)
        ctl = radiant(c, request=False)
        n = ctl.send(dict(REQUEST, description_revision=3))
        self.assertEqual(ctl.results[n], (A.REJECTED, A.R_NOT_CONFIGURED))
        for rec in ([0, 3, 2 << 2 | 2, 0, 1, 0, 1], [1, 0, 0x10, 1, 0x11, 0xFF,
                                                     0xFF],
                    [7, 1, 2, 3, 4, 0xFF, 0xFF]):
            ctl.send({"opcode": A.OP_DESCRIBE, "record": rec[0], "b1": rec[1],
                      "b2": rec[2], "b3": rec[3], "b4": rec[4], "b5": rec[5],
                      "b6": rec[6]})
        n = ctl.send(dict(REQUEST, description_revision=3))
        self.assertEqual(ctl.results[n][0], A.COMPLETED)
        self.assertEqual(c.slots[ctl.slot].control_function(0), A.FN_HARDER)

    def test_stale_session_byte(self):
        c = make("suspension")
        ctl = radiant(c)
        good = ctl.session_id
        ctl.session_id ^= 0xFF
        burst = ctl.command({"opcode": A.OP_SET_POSITION, "semantic": 2})
        ctl.session_id = good
        c.radiant_receive(burst)
        tx = c.radiant_message()
        self.assertEqual(tx.page, A.PAGE_DISCOVERY)           # page 48 next
        tx = c.radiant_message()
        f = A.decode_page(0, tx.packets[0])
        self.assertEqual((f["state"], f["reason"], len(tx.packets)),
                         (A.REJECTED, A.R_STALE_SESSION, 1))
        self.assertEqual(c.failed_total, 0)

    def test_bad_tags_counted_no_lockout(self):
        c = make("suspension")
        ctl = radiant(c)
        burst = bytearray(ctl.command({"opcode": A.OP_SET_POSITION,
                                       "semantic": 2}))
        burst[20] ^= 0xFF
        for _ in range(5):
            c.radiant_receive(bytes(burst))
        self.assertEqual((c.failed_total, c.slots[ctl.slot].failed_tags), (5, 5))
        self.assertEqual(run(c, ctl, {"opcode": A.OP_SET_POSITION,
                                      "semantic": 2})[0], A.EXECUTING)
        pages = c.page53_failed()
        self.assertEqual(A.decode_page(1, pages[0])["failed"], 5)

    def test_unknown_slot_counts_in_total(self):
        c = make("suspension")
        ctl = radiant(c)
        ctl.slot = 9
        ctl.send({"opcode": A.OP_STOP})
        self.assertEqual(c.failed_total, 1)

    def test_repeat_and_replay(self):
        c = make("suspension")
        ctl = radiant(c)
        n = ctl.send({"opcode": A.OP_STEP, "request_sequence": 1, "steps": 1})
        c.advance(200)
        self.assertEqual(c.setting, 1)
        ctl.retransmit(n)
        ctl.pump()
        self.assertEqual(c.setting, 1)                    # never re-executed
        self.assertEqual(ctl.results[n][0], A.COMPLETED)
        for _ in range(5):
            ctl.send({"opcode": A.OP_STOP})
        c.radiant_receive(ctl.command({"opcode": A.OP_STEP,
                                       "request_sequence": 2, "steps": 1},
                                      counter=n))
        self.assertFalse(c.tagged_q)                       # silently dropped
        self.assertEqual(c.setting, 1)

    def test_rate_cap(self):
        c = make("suspension")
        ctl = radiant(c)
        frame = bytearray(ctl.command({"opcode": A.OP_STOP}))
        frame[20] ^= 1
        for _ in range(A.RATE_CAP + 3):
            c.radiant_receive(bytes(frame))
        self.assertEqual(c.rate_capped, 4)                 # 1 used by REQUEST
        c.clock.advance(1001)
        c.radiant_receive(bytes(frame))
        self.assertEqual(c.rate_capped, 4)

    def test_expiry_counts_age_so_far(self):
        c = make("suspension")
        ctl = radiant(c)
        counter = ctl.counter
        ctl.command({"opcode": A.OP_SET_POSITION, "semantic": 2},
                    max_age_code=5, counter=counter)             # 160 ms
        c.clock.advance(170)
        burst = ctl.retransmit(counter)
        ctl.pump()
        self.assertEqual(ctl.results[counter], (A.EXPIRED, 0))
        self.assertIsNotNone(burst)

    def test_retransmit_stops_at_2_52_s(self):
        c = make("suspension")
        ctl = radiant(c)
        counter = ctl.counter
        ctl.command({"opcode": A.OP_STOP}, counter=counter)
        c.clock.advance(2600)
        self.assertIsNone(ctl.retransmit(counter))


class PermissionTests(unittest.TestCase):
    def test_rider_cannot_configure(self):
        c = make("suspension")
        ctl = radiant(c)
        self.assertEqual(run(c, ctl, {"opcode": A.OP_SET_PARAMETER,
                                      "parameter": 16, "value": 2}),
                         (A.REJECTED, A.R_NOT_PERMITTED))

    def test_config_app_motion_not_while_riding(self):
        c = make("suspension")
        app = ble(c)
        c.stationary_until = None
        c.set_sensor(True)
        app.send({"opcode": A.OP_SET_POSITION, "semantic": 2})
        self.assertEqual(app.result(A.OP_SET_POSITION),
                         (A.BLOCKED, A.R_NOT_STATIONARY))
        self.assertEqual(app.last["cp"]["result"], A.CP_FAILED)

    def test_unknown_counts_as_active(self):
        c = make("suspension")
        self.assertEqual(c.activity, A.UNKNOWN)
        c.confirm_stationary()
        self.assertEqual(c.activity, A.STATIONARY)
        c.clock.advance(60001)
        self.assertEqual(c.activity, A.UNKNOWN)
        c.confirm_stationary()
        c.set_sensor(True)
        self.assertEqual(c.activity, A.ACTIVE)

    def test_service_tool_motion_needs_service_mode(self):
        c = make("suspension")
        app = ble(c)
        app.send({"opcode": A.OP_SET_ROLE, "slot": 0, "role": A.ROLE_SERVICE})
        app.send({"opcode": A.OP_SET_POSITION, "semantic": 2})
        self.assertEqual(app.result(A.OP_SET_POSITION), (A.BLOCKED, A.R_MODE))
        app.send({"opcode": A.OP_SET_MODE, "mode": A.MODE_SERVICE})
        app.send({"opcode": A.OP_SET_POSITION, "semantic": 2})
        self.assertEqual(app.result(A.OP_SET_POSITION)[0], A.EXECUTING)

    def _tire(self):
        """A tire that a rider fills, as (component, rider, fill)."""
        c = make("tire", pressure=3000)
        c.params[16], c.params[17] = 1500, 5000
        rider = radiant(c, KEY2)
        return c, rider, lambda: rider.send(
            {"opcode": A.OP_TIRE_SET_PRESSURE, "target": 4900})

    def _only_stops(self, c, app, rider, fill, refused):
        """`app` may not move the tire, but its STOP and its CANCEL end the
        rider's fill (section 8)."""
        for opcode in (A.OP_STOP, A.OP_CANCEL):
            n = fill()
            self.assertEqual(rider.result(n)[0], A.EXECUTING)
            for move in ({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 3100},
                         {"opcode": A.OP_STEP, "request_sequence": 1,
                          "steps": 1}):
                app.send(move)
                self.assertEqual(app.result(move["opcode"]),
                                 (A.BLOCKED, refused))
            app.send({"opcode": opcode})
            self.assertEqual(app.result(opcode)[0], A.COMPLETED)
            self.assertEqual(rider.result(n), (A.CANCELLED, A.R_NONE))

    def test_config_app_stops_its_long_fill(self):
        """As on a board, 2026-12-27: a fill outlasts the 60 s of
        *stationary*, and the app that started it stops it."""
        for opcode in (A.OP_STOP, A.OP_CANCEL):
            c, _rider, _fill = self._tire()
            app = ble(c)
            c.confirm_stationary()
            app.send({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 4900})
            c.advance(61000, step=100)
            self.assertEqual(c.activity, A.UNKNOWN)
            self.assertEqual(app.result(A.OP_TIRE_SET_PRESSURE)[0], A.EXECUTING)
            app.send({"opcode": opcode})
            self.assertEqual(app.result(opcode)[0], A.COMPLETED)
            self.assertIsNone(c.motion)
            self.assertLess(c.pressure, 4500)

    def test_config_app_stops_while_riding(self):
        for sensor, activity in ((None, A.UNKNOWN), (True, A.ACTIVE)):
            c, rider, fill = self._tire()
            app = ble(c)
            c.stationary_until = None
            c.set_sensor(sensor)
            self.assertEqual(c.activity, activity)
            self._only_stops(c, app, rider, fill, A.R_NOT_STATIONARY)

    def test_service_tool_stops_outside_service_mode(self):
        c, rider, fill = self._tire()
        app = ble(c)
        app.send({"opcode": A.OP_SET_ROLE, "slot": 1,
                  "role": A.ROLE_SERVICE})
        self._only_stops(c, app, rider, fill, A.R_MODE)

    def test_stop_and_cancel_in_teach(self):
        for opcode in (A.OP_STOP, A.OP_CANCEL):
            c, rider, fill = self._tire()
            n = fill()
            c.local_teach(0)
            self.assertEqual(run(c, rider, {"opcode": A.OP_TIRE_SET_PRESSURE,
                                            "target": 3100}),
                             (A.BLOCKED, A.R_MODE))
            self.assertEqual(run(c, rider, {"opcode": opcode})[0], A.COMPLETED)
            self.assertEqual(rider.result(n), (A.CANCELLED, A.R_NONE))
            self.assertIsNotNone(c.teach)

    def test_observer_cannot_stop(self):
        c, rider, fill = self._tire()
        app = ble(c)
        app.send({"opcode": A.OP_SET_ROLE, "slot": 1,
                  "role": A.ROLE_OBSERVER})
        n = fill()
        for opcode in (A.OP_STOP, A.OP_CANCEL):
            app.send({"opcode": opcode})
            self.assertEqual(app.result(opcode),
                             (A.REJECTED, A.R_NOT_PERMITTED))
        self.assertEqual(rider.result(n)[0], A.EXECUTING)

    def test_observer_private_query(self):
        c = make("suspension")
        app = ble(c, level=4)
        app.send({"opcode": A.OP_ADD_CONTROLLER, "role": A.ROLE_OBSERVER,
                  "transport": A.TRANSPORT_RADIANT, "k_slot": KEY2.hex()})
        slot = app.last["cp"]["slot"]
        obs = A.RadiantController(KEY2, slot, c.device_type, c.devnum, c.clock,
                                  component=c)
        obs.send(REQUEST)
        query = bytes([0, 0xFF, 0xFF, 0x7F, 0x01, 0x01, 0x40]).hex()
        self.assertEqual(run(c, obs, {"opcode": A.OP_QUERY, "query": query}),
                         (A.REJECTED, A.R_NOT_PERMITTED))

    def test_configuration_is_exclusive(self):
        c = make("suspension")
        app1 = ble(c, "C0FFEE000001")
        app2 = ble(c, "C0FFEE000002")
        app1.send({"opcode": A.OP_SET_PARAMETER, "parameter": 16, "value": 1})
        app2.send({"opcode": A.OP_SET_PARAMETER, "parameter": 16, "value": 2})
        self.assertEqual(app2.result(A.OP_SET_PARAMETER),
                         (A.REJECTED, A.R_CONFIG_HELD))
        self.assertEqual(app2.last["cp"]["result"], A.CP_NOT_PERMITTED)
        c.clock.advance(30001)
        c.confirm_stationary()
        app2.send({"opcode": A.OP_SET_PARAMETER, "parameter": 16, "value": 2})
        self.assertEqual(app2.result(A.OP_SET_PARAMETER)[0], A.COMPLETED)


class OverrideTests(unittest.TestCase):
    def test_rider_overrides_automation_and_blocks_head_unit(self):
        c = make("suspension")
        rider = radiant(c)
        app = ble(c, level=4)
        app.send({"opcode": A.OP_ADD_CONTROLLER, "role": A.ROLE_HEAD_UNIT,
                  "transport": A.TRANSPORT_RADIANT, "k_slot": KEY2.hex()})
        head = A.RadiantController(KEY2, app.last["cp"]["slot"], c.device_type,
                                   c.devnum, c.clock, component=c)
        head.send(REQUEST)
        head.send({"opcode": A.OP_SET_MODE, "mode": A.MODE_AUTOMATIC})
        self.assertEqual(c.mode, A.MODE_AUTOMATIC)
        run(c, rider, {"opcode": A.OP_STEP, "request_sequence": 1, "steps": 1})
        self.assertEqual(len(events(c, A.EV_OVERRIDE_STARTED)), 1)
        self.assertEqual(c.kind_page(1)[4] >> 4 & 1, 1)
        self.assertEqual(run(c, head, {"opcode": A.OP_SET_POSITION,
                                       "semantic": 3}),
                         (A.BLOCKED, A.R_OVERRIDDEN))
        self.assertFalse(c.automatic_change(3, A.DR_TERRAIN))
        run(c, rider, {"opcode": A.OP_SET_MODE, "mode": A.MODE_MANUAL})
        ended = events(c, A.EV_OVERRIDE_ENDED)
        self.assertEqual(ended[-1][4], 1)
        c.advance(200)
        self.assertEqual(run(c, head, {"opcode": A.OP_SET_POSITION,
                                       "semantic": 3})[0], A.EXECUTING)

    def test_override_lets_stop_and_cancel_through(self):
        c = make("suspension")
        rider = radiant(c)
        app = ble(c)
        app.send({"opcode": A.OP_SET_ROLE, "slot": 1, "role": A.ROLE_HEAD_UNIT})
        c.mode = A.MODE_AUTOMATIC
        for semantic, opcode in ((3, A.OP_STOP), (2, A.OP_CANCEL)):
            n = rider.send({"opcode": A.OP_SET_POSITION, "semantic": semantic})
            self.assertEqual(rider.result(n)[0], A.EXECUTING)
            app.send({"opcode": A.OP_SET_POSITION, "semantic": 1})
            self.assertEqual(app.result(A.OP_SET_POSITION),
                             (A.BLOCKED, A.R_OVERRIDDEN))
            app.send({"opcode": opcode})
            self.assertEqual(app.result(opcode)[0], A.COMPLETED)
            self.assertEqual(rider.result(n), (A.CANCELLED, A.R_NONE))
            c.advance(1000)

    def test_override_timeout(self):
        c = make("suspension")
        rider = radiant(c)
        c.params[A.P_OVERRIDE_TIMEOUT] = 5
        c.mode = A.MODE_AUTOMATIC
        run(c, rider, {"opcode": A.OP_STEP, "request_sequence": 1, "steps": 1})
        c.advance(5001)
        self.assertEqual(events(c, A.EV_OVERRIDE_ENDED)[-1][4], 0)

    # A rider's STOP, CANCEL, a tire's HOLD and a mapped stop: only one that
    # ended something starts an override (section 8 rule 1, ruling 49).

    MAPPED = {"opcode": A.OP_INPUT, "control_id": 3, "function": 1,
              "action": A.ACT_PRESSED, "press_age_10ms": 0}

    def stop(self, c, rider, how, n):
        if how is not None:
            return rider.send({"opcode": how})
        c.input_map[0] = bytes([rider.slot, 3, 0xFF, A.A_STOP, 0xFF])
        rider.send(dict(self.MAPPED, request_sequence=n, press_id=n))

    def test_a_riders_stop_overrides_the_automation(self):
        for kind, value, wait, hows in (
                ("fan", 100, 1000, (A.OP_STOP, A.OP_CANCEL, None)),
                ("aero", 100, 300, (A.OP_STOP, A.OP_CANCEL, None)),
                ("gear_changer", 9, 100, (A.OP_STOP, A.OP_CANCEL, None))):
            for how in hows:
                for resume in (False, True):
                    with self.subTest(kind=kind, how=how, resume=resume):
                        c = make(kind, **({"gear_count": 11}
                                          if kind == "gear_changer" else {}))
                        c.resume_after_override = resume
                        c.params[A.P_OVERRIDE_TIMEOUT] = 60
                        rider = radiant(c)
                        c.mode = A.MODE_AUTOMATIC
                        if kind == "aero":
                            c.inputs(True)
                        self.assertTrue(c.automatic_change(value, 5))
                        c.advance(wait)
                        self.stop(c, rider, how, 1)
                        self.assertEqual(
                            len(events(c, A.EV_OVERRIDE_STARTED)), 1)
                        self.assertEqual(c.mode, A.MODE_MANUAL)
                        c.advance(20000)
                        self.assertFalse(c.automatic_change(value, 5))
                        c.advance(41000)
                        self.assertFalse(c._override_active())
                        self.assertEqual(c.mode, A.MODE_AUTOMATIC if resume
                                         else A.MODE_MANUAL)

    def test_a_riders_stop_that_ended_nothing(self):
        for kind, value, hows in (
                ("fan", 0, (A.OP_STOP, A.OP_CANCEL, None)),
                ("fan", 100, (A.OP_CANCEL,)),
                ("suspension", 3, (A.OP_STOP, A.OP_CANCEL, None)),
                ("aero", 100, (A.OP_STOP, A.OP_CANCEL, None)),
                ("gear_changer", 9, (A.OP_STOP, A.OP_CANCEL, None))):
            for how in hows:
                with self.subTest(kind=kind, value=value, how=how):
                    c = make(kind, **({"gear_count": 11}
                                      if kind == "gear_changer" else {}))
                    c.params[A.P_OVERRIDE_TIMEOUT] = 60
                    rider = radiant(c)
                    c.mode = A.MODE_AUTOMATIC
                    if kind == "aero":
                        c.inputs(True)
                    c.automatic_change(value, 5)
                    c.advance(20000)
                    self.stop(c, rider, how, 1)
                    self.assertIsNone(c.override)
                    self.assertEqual(c.mode, A.MODE_AUTOMATIC)
                    self.assertLess(getattr(c, "target_rank", 0), A.RANK_RIDER)
                    # but it renews one that is active
                    rider.send({"opcode": A.OP_GC_SET_GEAR, "gear": 5}
                               if kind == "gear_changer" else
                               {"opcode": A.OP_SET_POSITION, "semantic": 1}
                               if kind == "suspension" else
                               {"opcode": A.OP_MOVE_TO, "target": 50})
                    self.assertIsNotNone(c.override)
                    c.advance(40000)
                    self.stop(c, rider, how, 2)
                    c.advance(40000)
                    self.assertTrue(c._override_active())

    def test_a_riders_stop_ends_a_head_units_change(self):
        for how in (A.OP_STOP, A.OP_CANCEL, None):
            with self.subTest(how=how):
                c = make("suspension")
                rider = radiant(c)
                app = ble(c)
                app.send({"opcode": A.OP_SET_ROLE, "slot": 1,
                          "role": A.ROLE_HEAD_UNIT})
                c.mode = A.MODE_AUTOMATIC
                app.send({"opcode": A.OP_SET_POSITION, "semantic": 2})
                self.stop(c, rider, how, 1)
                self.assertEqual(app.result(A.OP_SET_POSITION)[0], A.CANCELLED)
                self.assertIsNotNone(c.override)
                self.assertFalse(c.automatic_change(3, A.DR_TERRAIN))

    def test_a_riders_stop_in_teach_holds_the_automation_off(self):
        c = make("aero")
        rider = radiant(c)
        c.mode = A.MODE_AUTOMATIC
        c.inputs(True)
        self.assertTrue(c.automatic_change(100, 5))
        c.advance(300)
        c.local_teach(0)
        rider.send({"opcode": A.OP_STOP})
        c.local_teach(3)
        self.assertEqual(c.mode, A.MODE_MANUAL)
        self.assertTrue(c._override_active())
        self.assertFalse(c.automatic_change(100, 5))

    # A tire's Maintain serves the pressure the rider chose, so a rider's
    # command does not end it (future-components 5.6, 5.7).

    def maintained(self, c, target):
        """Maintain is on, nothing is overridden, and it keeps `target`."""
        self.assertEqual((c.mode, c.override, c.target),
                         (A.TIRE_MAINTAIN, None, target))
        c.advance(5000)
        self.assertEqual(round(c.pressure), target)
        c.measure(target - 100)
        c.advance(100)
        self.assertEqual((c.motion.slot, c.target), (A.COMPONENT, target))
        c.advance(9000)
        self.assertEqual(round(c.pressure), target)

    def tire(self):
        c = make("tire", pressure=3000)
        c.params[16], c.params[17] = 1500, 5000
        c.params[(29, 1)] = 3400
        rider = radiant(c)
        rider.send({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 3000})
        rider.send({"opcode": A.OP_SET_MODE, "mode": A.TIRE_MAINTAIN})
        return c, rider

    def test_a_tires_hold_and_maintain(self):
        for how in (A.OP_HOLD, A.OP_CANCEL, A.OP_STOP):
            for when in ("rest", "top-up", "change"):
                with self.subTest(how=how, when=when):
                    c, rider = self.tire()
                    if when == "change":
                        rider.send({"opcode": A.OP_TIRE_SET_PRESSURE,
                                    "target": 4000})
                        c.advance(5000)
                    else:
                        c.measure(2970 if when == "rest" else 2900)
                        c.advance(100 if when == "rest" else 2000)
                    self.assertEqual(c.motion is None or c.motion.terminal,
                                     when == "rest")
                    rider.send({"opcode": how})
                    self.assertNotIn(c.target, (3000, 4000))
                    self.maintained(c, round(c.pressure))

    def test_maintain_takes_the_riders_pressure(self):
        for command, target in (
                ({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 3300}, 3300),
                ({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 2700}, 2700),
                ({"opcode": A.OP_STEP, "request_sequence": 1, "steps": 1},
                 3100),
                ({"opcode": A.OP_STEP, "request_sequence": 1, "steps": -1},
                 2900),
                ({"opcode": A.OP_APPLY_PRESET, "preset": 1}, 3400)):
            with self.subTest(command=command):
                c, rider = self.tire()
                c.measure(2960)
                self.assertEqual(run(c, rider, command)[0], A.EXECUTING)
                c.advance(30000)
                self.maintained(c, target)

    def test_override_and_maintain(self):
        c, rider = self.tire()
        c.resume_after_override = True
        head = ble(c)
        head.send({"opcode": A.OP_SET_ROLE, "slot": 1,
                   "role": A.ROLE_HEAD_UNIT})
        head.send({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 3200})
        rider.send({"opcode": A.OP_HOLD})
        self.assertIsNotNone(c.override)
        self.assertEqual(c.mode, A.TIRE_MAINTAIN)
        head.send({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 3500})
        self.assertEqual(head.result(A.OP_TIRE_SET_PRESSURE),
                         (A.BLOCKED, A.R_OVERRIDDEN))
        rider.send({"opcode": A.OP_APPLY_PRESET, "preset": 1})
        c.advance(30000)
        self.maintained(c, 3400)
        rider.send({"opcode": A.OP_SET_MODE, "mode": A.MODE_MANUAL})
        self.assertEqual(c.mode, A.MODE_MANUAL)

    def test_fan_local_controls_override_ten_minutes(self):
        c = make("fan", steps=3)
        app = ble(c)
        app.send({"opcode": A.OP_SET_ROLE, "slot": 0, "role": A.ROLE_HEAD_UNIT})
        app.send({"opcode": A.OP_MOVE_TO, "target": 30})
        c.advance(10000)
        c.local_speed(100)
        app.send({"opcode": A.OP_MOVE_TO, "target": 10})
        self.assertEqual(app.result(A.OP_MOVE_TO), (A.BLOCKED, A.R_OVERRIDDEN))
        c.advance(600000, step=1000)
        app.send({"opcode": A.OP_MOVE_TO, "target": 10})
        self.assertEqual(app.result(A.OP_MOVE_TO)[0], A.EXECUTING)


class StopEffectTests(unittest.TestCase):
    """What a STOP, a CANCEL and a tire's HOLD leave behind now that every
    role that may command motion is obeyed (sections 8, 9 and 16.6)."""

    STOPS = (A.OP_STOP, A.OP_CANCEL)

    def lower(self, c, role=A.ROLE_CONFIG_APP):
        """A controller of a lower rank than the rider."""
        app = ble(c)
        if role != A.ROLE_CONFIG_APP:
            app.send({"opcode": A.OP_SET_ROLE, "slot": 1, "role": role})
        return app

    def ends(self, ctl, opcode):
        self.assertIn(run(ctl.component, ctl, {"opcode": opcode})[0],
                      (A.EXECUTING, A.COMPLETED))

    def bit(self, c):
        return A.decode_page(c.kind, c.page1())["at_fallback"]

    # --- a fan's CANCEL ---

    def test_fan_cancel_does_not_undo_a_stop(self):
        for role in (A.ROLE_CONFIG_APP, A.ROLE_HEAD_UNIT):
            c = make("fan")
            rider = radiant(c)
            other = self.lower(c, role)
            rider.send({"opcode": A.OP_MOVE_TO, "target": 100})
            c.advance(5000)
            n = rider.send({"opcode": A.OP_STOP})
            c.advance(300)
            self.assertGreater(c.speed, 90)
            self.ends(other, A.OP_CANCEL)
            self.assertEqual(c.requested, 0)
            c.advance(6000)
            self.assertEqual(c.speed, 0)
            self.assertEqual(rider.result(n)[0], A.COMPLETED)

    def test_fan_cancel_keeps_the_speed_reached(self):
        c = make("fan")
        rider = radiant(c)
        n = rider.send({"opcode": A.OP_MOVE_TO, "target": 100})
        c.advance(1500)
        rider.send({"opcode": A.OP_CANCEL})
        self.assertEqual(rider.result(n), (A.CANCELLED, A.R_NONE))
        self.assertTrue(40 <= c.requested <= 60, c.requested)

    # --- a communication-loss fallback ended part way ---

    def falling(self, kind, move, **cfg):
        """`kind` in its communication-loss fallback, with an app."""
        c = make(kind, comm_loss=A.COMM_SAFE_AFTER_T, comm_loss_t_s=5, **cfg)
        rider = radiant(c)
        app = self.lower(c)
        c.stationary_until = None
        if kind == "dropper" and not c.powered:
            c.position = 40.0           # with nothing that moves it
        rider.send(move)
        for _ in range(3000):
            if c.at_fallback:
                break
            c.advance(5)
        self.assertEqual((self.bit(c), c.motion.slot), (1, A.COMPONENT))
        return c, rider, app

    def fallbacks(self, c):
        return len(events(c, A.EV_FALLBACK))

    def test_stop_ends_a_fallback_and_its_report(self):
        for kind, move, cfg, at in (
                ("suspension", {"opcode": A.OP_SET_POSITION, "semantic": 2},
                 {}, lambda c: c.setting),
                ("dropper", {"opcode": A.OP_SET_POSITION, "semantic": 0},
                 {"post_type": 3}, lambda c: c.position),
                ("dropper", {"opcode": A.OP_KEEP_ALIVE, "procedure": 0},
                 {}, lambda c: c.release)):
            for opcode in self.STOPS:
                with self.subTest(kind=kind, cfg=cfg, opcode=opcode):
                    c, rider, app = self.falling(kind, move, **cfg)
                    seq = c.seq
                    self.ends(app, opcode)
                    self.assertIsNone(c.motion)
                    self.assertEqual(self.bit(c), 0)
                    self.assertNotEqual(c.seq, seq)
                    was = at(c)
                    c.advance(20000)    # nobody heard: no second fallback
                    self.assertEqual((at(c), self.bit(c), self.fallbacks(c)),
                                     (was, 0, 1))
                    rider.send(move)    # heard: T runs again
                    c.advance(12000)
                    self.assertEqual((self.bit(c), self.fallbacks(c)), (1, 2))

    def test_critical_battery_fallback_finishes(self):
        """No STOP ends *at fallback* there, so none ends the fallback."""
        for kind, move, cfg, there in (
                ("suspension", {"opcode": A.OP_SET_POSITION, "semantic": 2},
                 {}, lambda c: c.setting == c.fallback_setting),
                ("dropper", {"opcode": A.OP_SET_POSITION, "semantic": 0},
                 {"post_type": 3}, lambda c: c.position == 100)):
            for opcode in self.STOPS:
                with self.subTest(kind=kind, opcode=opcode):
                    c, _rider, app = self.falling(kind, move, **cfg)
                    c.set_battery(3)
                    self.ends(app, opcode)
                    c.advance(5000)
                    self.assertTrue(there(c))
                    self.assertEqual(self.bit(c), 1)

    def test_no_command_ends_the_fallback_at_critical(self):
        susp = {"opcode": A.OP_SET_POSITION, "semantic": 2}
        down = {"opcode": A.OP_SET_POSITION, "semantic": 0}
        press = {"opcode": A.OP_INPUT, "request_sequence": 1, "control_id": 0,
                 "function": A.FN_PRIMARY, "action": A.ACT_PRESSED,
                 "press_id": 1, "press_age_10ms": 0}
        done, blocked = (A.COMPLETED, 0), (A.BLOCKED, A.R_BATTERY)
        for kind, move, command, result in (
                ("suspension", susp, {"opcode": A.OP_LOCK}, done),
                ("dropper", down, {"opcode": A.OP_LOCK}, done),
                ("dropper", down, {"opcode": A.OP_HOLD}, done),
                ("dropper", down, {"opcode": A.OP_DROPPER_RELEASE,
                                   "release_kind": A.REL_LATCHED,
                                   "argument": 0xFFFF}, blocked),
                ("dropper", down, press, blocked)):
            for who in ("rider", "app"):
                with self.subTest(kind=kind, command=command, who=who):
                    c, rider, app = self.falling(
                        kind, move, **({"post_type": 3} if kind == "dropper"
                                       else {}))
                    c.set_battery(3)
                    c.confirm_stationary()
                    self.assertEqual(run(c, rider if who == "rider" else app,
                                         command), result)
                    self.assertIsNotNone(c.motion)
                    c.advance(5000)
                    self.assertEqual(
                        c.setting if kind == "suspension" else c.position,
                        c.fallback_setting if kind == "suspension" else 100)
                    self.assertEqual((self.bit(c), c.locked),
                                     (1, command["opcode"] == A.OP_LOCK))

    def test_a_passive_release_ends_at_critical(self):
        for opcode in self.STOPS + (A.OP_HOLD, A.OP_LOCK):
            with self.subTest(opcode=opcode):
                c, _rider, app = self.falling(
                    "dropper", {"opcode": A.OP_KEEP_ALIVE, "procedure": 0})
                c.set_battery(3)
                c.confirm_stationary()
                self.ends(app, opcode)
                self.assertEqual((c.release, c.motion), (0, None))

    def test_aero_fallback_still_finishes(self):
        c, _rider, app = self.falling("aero", {"opcode": A.OP_MOVE_TO,
                                               "target": 100})
        self.ends(app, A.OP_STOP)
        c.advance(5000)
        self.assertEqual((c.position, self.bit(c)), (0, 1))

    # --- teach (16.6) ---

    def halted(self, c, ctl, opcode, at):
        """The STOP ends the motion where it is, and nothing starts, not
        when teach ends either."""
        self.ends(ctl, opcode)
        self.assertIsNone(c.motion)
        was = at()
        c.advance(3000)
        self.assertEqual(at(), was)
        c.local_teach(3)
        self.assertIsNone(c.teach)
        self.assertEqual(c.mode, A.MODE_MANUAL)
        c.advance(3000)
        self.assertEqual(at(), was)
        return was

    def test_stop_in_teach_starts_no_return(self):
        for opcode in self.STOPS:
            for returning in (False, True):
                with self.subTest(opcode=opcode, returning=returning):
                    c = make("aero")
                    rider = radiant(c)
                    n = rider.send({"opcode": A.OP_MOVE_TO, "target": 100})
                    c.advance(500)
                    if returning:
                        self.ends(rider, A.OP_STOP)
                        c.advance(100)
                    c.local_teach(0)
                    was = self.halted(c, rider, opcode, lambda: c.position)
                    self.assertTrue(0 < was < 100, was)
                    self.assertEqual(rider.result(n),
                                     (A.CANCELLED, A.R_NONE))

    def test_stop_in_teach_whatever_the_maker_chose(self):
        for kind, cfg, move, at in (
                ("aero", {}, {"opcode": A.OP_MOVE_TO, "target": 100},
                 "position"),
                ("dropper", {"post_type": 3},
                 {"opcode": A.OP_SET_POSITION, "semantic": 0}, "position"),
                ("suspension", {}, {"opcode": A.OP_SET_POSITION,
                                    "semantic": 2}, "setting")):
            for policy in (A.STOP_RETURN, A.STOP_FINISH_RETURN):
                with self.subTest(kind=kind, policy=policy):
                    c = make(kind, **cfg)
                    c.stop_policy = lambda comp, proc, d, p=policy: p
                    rider = radiant(c)
                    rider.send(move)
                    c.advance(100)
                    self.assertIsNotNone(c.motion)
                    c.local_teach(0)
                    self.halted(c, rider, A.OP_STOP, lambda: getattr(c, at))

    def test_stop_in_teach_ends_a_stops_own_move(self):
        """The makers' other way: the move that a STOP started before."""
        for kind, cfg, move, at in (
                ("dropper", {"post_type": 3},
                 {"opcode": A.OP_SET_POSITION, "semantic": 0}, "position"),
                ("suspension", {}, {"opcode": A.OP_SET_POSITION,
                                    "semantic": 2}, "setting")):
            with self.subTest(kind=kind):
                c = make(kind, **cfg)
                rider = radiant(c)
                rider.send(move)
                c.advance(100)
                c.stop_policy = lambda comp, proc, d: A.STOP_FINISH_RETURN
                self.ends(rider, A.OP_STOP)
                c.stop_policy = None
                self.assertEqual(c.motion.slot, A.COMPONENT)
                c.local_teach(0)
                self.halted(c, rider, A.OP_STOP, lambda: getattr(c, at))

    def test_lock_motion_finishes_in_teach(self):
        c = make("aero")
        rider = radiant(c)
        rider.send({"opcode": A.OP_MOVE_TO, "target": 100})
        c.advance(3000)
        rider.send({"opcode": A.OP_LOCK})
        c.advance(100)
        c.local_teach(0)
        self.ends(rider, A.OP_STOP)
        c.advance(3000)
        self.assertEqual((c.position, c.locked), (0, True))

    def test_a_lock_in_teach_starts_no_move(self):
        lock = {"opcode": A.OP_LOCK}
        for how in ("away", "there", "under way", "local"):
            with self.subTest(how=how):
                c = make("aero")
                rider = radiant(c)
                if how != "there":
                    rider.send({"opcode": A.OP_MOVE_TO, "target": 100})
                    c.advance(3000)
                if how == "under way":
                    rider.send(lock)
                    c.advance(100)
                c.local_teach(0)
                if how == "local":
                    c.lock_now()
                else:
                    self.assertEqual(run(c, rider, lock)[0],
                                     {"away": A.BLOCKED, "there": A.COMPLETED}
                                     .get(how, A.EXECUTING))
                c.advance(3000)
                self.assertEqual((c.position, c.locked),
                                 (100, False) if how == "away" else (0, True))
                c.local_teach(3)
                rider.send(lock)
                c.advance(3000)
                self.assertEqual((c.position, c.locked), (0, True))

    def test_fallback_waits_for_teach(self):
        for kind, cfg, moves, at, there in (
                ("suspension", {}, {"opcode": A.OP_SET_POSITION,
                                    "semantic": 2}, "setting", 0),
                ("dropper", {"post_type": 3}, {"opcode": A.OP_SET_POSITION,
                                               "semantic": 0},
                 "position", 100),
                ("aero", {}, {"opcode": A.OP_MOVE_TO, "target": 100},
                 "position", 0),
                ("fan", {}, {"opcode": A.OP_MOVE_TO, "target": 100},
                 "speed", 0)):
            for heard in (False, True):
                with self.subTest(kind=kind, heard=heard):
                    c = make(kind, comm_loss=A.COMM_SAFE_AFTER_T,
                             comm_loss_t_s=5, **cfg)
                    rider = radiant(c)
                    rider.send(moves)
                    c.advance(4000)
                    was = getattr(c, at)
                    self.assertNotEqual(was, there)
                    c.local_teach(0)
                    c.advance(29000)
                    self.assertEqual((getattr(c, at), self.bit(c),
                                      self.fallbacks(c)), (was, 0, 0))
                    if heard:           # the link is back: nothing falls
                        rider.send(moves)
                    c.advance(4000)
                    self.assertIsNone(c.teach)
                    c.advance(0 if heard else 5000)
                    self.assertEqual((getattr(c, at), self.bit(c)),
                                     (was, 0) if heard else (there, 1))

    def test_battery_and_input_fallbacks_wait_for_teach(self):
        for cause, over in (("low", False), ("critical", False),
                            ("inputs", False), ("low", True),
                            ("inputs", True)):
            with self.subTest(cause=cause, over=over):
                c = make("aero")
                radiant(c).send({"opcode": A.OP_MOVE_TO, "target": 100})
                c.advance(3000)
                c.mode = A.MODE_AUTOMATIC
                c.inputs(True)
                c.local_teach(0)
                if cause == "inputs":
                    c.inputs(False)
                else:
                    c.set_battery(8 if cause == "low" else 3)
                c.advance(3000)
                self.assertEqual((c.position, self.fallbacks(c)), (100, 0))
                if over:
                    c.inputs(True)
                    c.set_battery(80)
                c.local_teach(3)
                c.advance(3000)
                self.assertEqual((c.position, self.fallbacks(c)),
                                 (100, 0) if over else (0, 1))

    def test_no_controller_holds_the_fallback_off(self):
        c = make("suspension", comm_loss=A.COMM_SAFE_AFTER_T, comm_loss_t_s=5)
        radiant(c).send({"opcode": A.OP_SET_POSITION, "semantic": 2})
        app = self.lower(c)
        c.advance(1000)
        c.local_teach(0)
        for i in range(16):
            c.advance(2500)
            if c.teach is None:
                break
            c.confirm_stationary()
            for step in (1,) if i % 2 else (3, 0):
                app.send({"opcode": A.OP_TEACH, "step": step})
        self.assertIsNone(c.teach)
        self.assertGreater(i, 8)
        c.advance(500)
        self.assertEqual((c.setting, self.bit(c)), (0, 1))

    def test_automation_waits_for_teach(self):
        for kind, value in (("suspension", 2), ("aero", 100), ("fan", 100),
                            ("gear_changer", 5)):
            with self.subTest(kind=kind):
                c = make(kind, **({"gear_count": 11}
                                  if kind == "gear_changer" else {}))
                if kind == "aero":
                    c.inputs(True)
                c.local_teach(0)
                c.mode = A.MODE_AUTOMATIC       # SET_MODE, an override's end
                self.assertFalse(c.automatic_change(value, 5))
                c.local_teach(3)
                self.assertTrue(c.automatic_change(value, 5))

    # --- *at fallback* and an app's commands (section 9) ---

    def test_commands_and_the_at_fallback_report(self):
        susp = {"opcode": A.OP_SET_POSITION, "semantic": 2}
        down = {"opcode": A.OP_SET_POSITION, "semantic": 0}
        lock = {"opcode": A.OP_LOCK}
        hold = {"opcode": A.OP_HOLD}
        keep = {"opcode": A.OP_KEEP_ALIVE, "procedure": 0}
        full = {"opcode": A.OP_MOVE_TO, "target": 100}
        home = {"opcode": A.OP_MOVE_TO, "target": 0}
        up = {"opcode": A.OP_SET_POSITION, "semantic": 1}
        far = {"opcode": A.OP_MOVE_TO, "target": 101}
        for kind, cfg, move, command, bit in (
                ("suspension", {}, susp, lock, 0),
                ("suspension", {}, susp, susp, 0),
                ("suspension", {}, susp, down, 1),      # open: the fallback
                ("dropper", {"post_type": 3}, down, hold, 0),
                ("dropper", {"post_type": 3}, down, lock, 0),
                ("dropper", {"post_type": 3}, down, down, 0),
                ("dropper", {"post_type": 3}, down, up, 1),
                ("dropper", {"post_type": 3}, down, far, 1),
                ("dropper", {}, keep, hold, 0),
                ("dropper", {}, keep, lock, 0),
                ("dropper", {}, keep, down, 0),
                ("dropper", {}, keep, up, 1),
                ("aero", {}, full, full, 0),
                ("aero", {}, full, home, 1),
                ("aero", {}, full, far, 1),
                ("aero", {}, full, lock, 1),
                ("aero", {"lock_position": 100}, full, lock, 0),
                ("fan", {}, full, full, 0),
                ("fan", {}, full, home, 1)):
            with self.subTest(kind=kind, cfg=cfg, command=command):
                c, _rider, app = self.falling(kind, move, **cfg)
                c.confirm_stationary()
                app.send(command)
                self.assertEqual(self.bit(c), bit)
                if bit and kind != "fan" and command not in (far, lock):
                    self.ends(app, A.OP_STOP)   # on its way there: stopped
                    self.assertEqual(self.bit(c), 0)

    # --- whose target it is (section 8, rule 2) ---

    KINDS = (("suspension", {}, {"opcode": A.OP_SET_POSITION}, "semantic",
              (2, 3)),
             ("dropper", {"post_type": 3}, {"opcode": A.OP_SET_POSITION},
              "semantic", (0, 1)),
             ("aero", {}, {"opcode": A.OP_MOVE_TO}, "target", (100, 50)),
             ("fan", {}, {"opcode": A.OP_MOVE_TO}, "target", (0, 50)),
             ("tire", {"pressure": 3000},
              {"opcode": A.OP_TIRE_SET_PRESSURE}, "target", (3300, 3600)),
             ("gear_changer", {"gear_count": 11},
              {"opcode": A.OP_GC_SET_GEAR}, "gear", (5, 6)))

    def moved(self, kind, cfg, base, key, values, role):
        c = make(kind, **cfg)
        if kind == "tire":
            c.params[16], c.params[17] = 1500, 5000
        rider = radiant(c)
        other = self.lower(c, role)

        def move(value):
            n = rider.send(dict(base, **{key: value}))
            self.assertIn(rider.result(n)[0],
                          (A.ACCEPTED, A.EXECUTING, A.COMPLETED))
        return c, rider, other, move

    def test_stop_that_ended_nothing_sets_no_target(self):
        for role in (A.ROLE_CONFIG_APP, A.ROLE_HEAD_UNIT):
            for args in self.KINDS:
                for opcode in self.STOPS + ((A.OP_HOLD,) if args[0] == "tire"
                                            else ()):
                    with self.subTest(kind=args[0], role=role, opcode=opcode):
                        c, _r, other, move = self.moved(*args, role=role)
                        move(args[4][0])
                        c.advance(20000, step=50)
                        self.assertIsNone(c.motion)
                        self.ends(other, opcode)
                        move(args[4][1])
                        self.assertIsNone(c.override)

    def test_stop_that_ended_something_does(self):
        for args in self.KINDS:
            for opcode in self.STOPS:
                with self.subTest(kind=args[0], opcode=opcode):
                    c, _r, other, move = self.moved(
                        *args, role=A.ROLE_HEAD_UNIT)
                    first, second = args[4] if args[0] != "fan" else (50, 60)
                    move(first)
                    c.advance(20)
                    self.assertIsNotNone(c.motion)
                    self.ends(other, opcode)
                    c.advance(5000)
                    move(second)
                    self.assertIsNotNone(c.override)

    def test_a_stop_that_changed_nothing_sets_no_target(self):
        """There is a motion, but the STOP leaves it as it is."""
        c = make("fan")                             # already stopping
        rider = radiant(c)
        head = self.lower(c, A.ROLE_HEAD_UNIT)
        rider.send({"opcode": A.OP_MOVE_TO, "target": 100})
        c.advance(5000)
        rider.send({"opcode": A.OP_STOP})
        for opcode in self.STOPS:
            c.advance(100)
            self.ends(head, opcode)
        rider.send({"opcode": A.OP_MOVE_TO, "target": 100})
        self.assertIsNone(c.override)
        c = make("aero")                            # a STOP's return
        rider = radiant(c)
        head = self.lower(c, A.ROLE_HEAD_UNIT)
        rider.send({"opcode": A.OP_MOVE_TO, "target": 100})
        c.advance(500)
        rider.send({"opcode": A.OP_STOP})
        self.ends(head, A.OP_STOP)
        rider.send({"opcode": A.OP_MOVE_TO, "target": 100})
        self.assertIsNone(c.override)

    # --- a tire's HOLD is its CANCEL (future-components 5.6) ---

    def test_tire_hold_is_always_obeyed(self):
        def tire(role):
            c = make("tire", pressure=3000)
            c.params[16], c.params[17] = 1500, 5000
            rider = radiant(c)
            app = self.lower(c, role)
            c.stationary_until = None
            n = rider.send({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 4900})
            self.assertEqual(rider.result(n)[0], A.EXECUTING)
            return c, rider, app, n

        for role in (A.ROLE_CONFIG_APP, A.ROLE_SERVICE, A.ROLE_HEAD_UNIT):
            for teach in (False, True):
                with self.subTest(role=role, teach=teach):
                    c, rider, app, n = tire(role)
                    if teach:
                        c.local_teach(0)
                    self.ends(app, A.OP_HOLD)
                    self.assertEqual(rider.result(n),
                                     (A.CANCELLED, A.R_NONE))
        c, rider, app, n = tire(A.ROLE_OBSERVER)
        app.send({"opcode": A.OP_HOLD})
        self.assertEqual(app.result(A.OP_HOLD),
                         (A.REJECTED, A.R_NOT_PERMITTED))
        self.assertEqual(rider.result(n)[0], A.EXECUTING)

    def test_no_other_kinds_hold(self):
        c = make("dropper")
        rider = radiant(c)
        app = self.lower(c)
        c.stationary_until = None
        n = rider.send({"opcode": A.OP_DROPPER_RELEASE})
        app.send({"opcode": A.OP_HOLD})
        self.assertEqual(app.result(A.OP_HOLD),
                         (A.BLOCKED, A.R_NOT_STATIONARY))
        self.assertEqual(rider.result(n)[0], A.EXECUTING)


class TableTests(unittest.TestCase):
    def test_full_table_refuses_and_never_evicts(self):
        c = make("suspension", table_size=2)
        radiant(c, KEY1)
        radiant(c, KEY2)
        c.open_window(A.WINDOW_REMOTE)
        self.assertEqual(c.pair_radiant(KEY3), -A.R_CONTROLLERS_FULL)
        self.assertEqual(events(c, A.EV_PAIRING_REFUSED)[-1][5],
                         A.R_CONTROLLERS_FULL)
        self.assertEqual([s.k_slot for s in c.used_slots()], [KEY1, KEY2])

    def test_open_pairing_keeps_two_and_evicts_lru(self):
        c = make("fan", table_size=4, policy=A.POLICY_OPEN,
                 open_role=A.ROLE_HEAD_UNIT)
        c.pair_radiant(KEY1, route=A.ROUTE_OPEN)
        c.clock.advance(10)
        b = c.pair_radiant(KEY2, route=A.ROUTE_OPEN)
        c.clock.advance(10)
        c.pair_radiant(KEY3, route=A.ROUTE_OPEN)
        opens = [s for s in c.used_slots() if s.route == A.ROUTE_OPEN]
        self.assertEqual(len(opens), 2)
        self.assertNotIn(KEY1, [s.k_slot for s in opens])        # LRU went
        radiant(c, bytes(16))
        radiant(c, bytes([9] * 16))
        self.assertEqual(len(c.used_slots()), 4)
        self.assertGreaterEqual(b, 0)

    def test_room_kept_by_role(self):
        c = make("gear_changer", table_size=4, gear_count=11)
        app = ble(c, level=4)                                  # 1 config app
        app.send({"opcode": A.OP_ADD_CONTROLLER, "role": A.ROLE_HEAD_UNIT,
                  "transport": A.TRANSPORT_RADIANT, "k_slot": KEY2.hex()})
        self.assertEqual(app.last["cp"]["result"], A.CP_SUCCESS)
        app.send({"opcode": A.OP_ADD_CONTROLLER, "role": A.ROLE_HEAD_UNIT,
                  "transport": A.TRANSPORT_RADIANT, "k_slot": KEY3.hex()})
        self.assertEqual(app.last["cp"]["result"], A.CP_FAILED)    # 28
        self.assertEqual(c.room_for(A.ROLE_RIDER), 2)

    def test_the_same_key_is_one_slot(self):
        c = make("suspension")
        app = ble(c, level=4)
        add = {"opcode": A.OP_ADD_CONTROLLER, "role": A.ROLE_RIDER,
               "transport": A.TRANSPORT_RADIANT, "k_slot": KEY2.hex()}
        app.send(add)
        slot = app.last["cp"]["slot"]
        c.slots[slot].identity = 0x44332211         # its record 7
        app.send(dict(add, role=A.ROLE_HEAD_UNIT))
        self.assertEqual(app.last["cp"]["slot"], slot)
        self.assertEqual(c.slots[slot].role, A.ROLE_HEAD_UNIT)
        self.assertEqual(c.slots[slot].identity, 0x44332211)
        self.assertEqual(len(c.used_slots()), 2)
        app.send(dict(add, k_slot=KEY3.hex()))
        self.assertEqual(len(c.used_slots()), 3)

    def test_possession_grants_the_window_role(self):
        c = make("suspension")
        ble(c, "C0FFEE000001")
        ble(c, "C0FFEE000002")
        roles = [s.role for s in c.used_slots()]
        self.assertEqual(roles, [A.ROLE_CONFIG_APP, A.ROLE_CONFIG_APP])

    def test_no_window_no_pairing(self):
        c = make("suspension")
        self.assertEqual(c.pair_radiant(KEY1), -A.R_NOT_PERMITTED)


class RotationTests(unittest.TestCase):
    def test_page33_tagged_then_broadcast_twice(self):
        c = make("suspension")
        ctl = radiant(c)
        burst = ctl.command({"opcode": A.OP_SET_POSITION, "semantic": 2})
        c.radiant_receive(burst)
        txs = [c.radiant_message() for _ in range(5)]
        self.assertEqual((txs[0].page, txs[0].tagged_to), (33, ctl.slot))
        self.assertEqual(sum(1 for t in txs[1:] if t.page == 33 and
                             t.tagged_to is None), 2)

    def test_event_twice_within_eight(self):
        c = make("suspension")
        for _ in range(10):
            c.radiant_message()
        c.log_event(A.EV_CALIBRATION, [0, 0])
        pages = [c.radiant_message().page for _ in range(8)]
        self.assertEqual(pages.count(34), 2)

    def test_discovery_one_in_64(self):
        c = make("tire")
        pages = [c.radiant_message().packets[0] for _ in range(640)]
        disc = [p for p in pages[1:] if p[0] in (48, 49, 57)]
        self.assertEqual(len(disc), 10)
        idx48 = [i for i, p in enumerate(pages) if p[0] == 48]
        self.assertTrue(all(b - a <= 128 for a, b in zip(idx48, idx48[1:])))
        self.assertTrue(any(p[0] == 57 for p in pages))
        self.assertEqual(sum(1 for p in pages[:121] if p[0] == 80), 2)

    def test_event_ring_holds_sixteen(self):
        c = make("suspension")
        for i in range(20):
            c.log_event(A.EV_CALIBRATION, [i, 0])
        self.assertEqual(len(c.event_ring), A.EVENT_RING)

    def test_seq_changes_with_the_state(self):
        c = make("suspension")
        ctl = radiant(c)
        seq = c.seq
        run(c, ctl, {"opcode": A.OP_SET_POSITION, "semantic": 2})
        self.assertNotEqual(c.seq, seq)

    def test_standby_grid(self):
        c = make("dropper")
        c.awake_until = c.now - 1
        out = [c.radiant_slot() for _ in range(60)]
        self.assertEqual(sum(1 for t in out if t is not None), 2)
        c.wake()
        out = [c.radiant_slot() for _ in range(30)]
        self.assertTrue(all(t is not None for t in out))


class PowerOnAwakeTests(unittest.TestCase):
    """radiant-shifting.md 5.1: awake 5 minutes from power-on, 30 from an
    accepted command (owner decision 2026-12-26)."""
    POWER_ON_MS = 5 * 60 * 1000
    WAKE_MS = 30 * 60 * 1000

    def _ends_after(self, c, ms):
        c.clock.advance(ms - 1)
        self.assertFalse(c.standby)
        c.clock.advance(1)
        self.assertTrue(c.standby)

    def test_no_command_ends_in_standby(self):
        c = make("gear_changer")
        self.assertTrue(all(c.radiant_slot() for _ in range(60)))
        self._ends_after(c, self.POWER_ON_MS)
        out = [c.radiant_slot() for _ in range(60)]
        self.assertEqual(sum(1 for t in out if t is not None), 2)
        c.power_loss()
        self._ends_after(c, self.POWER_ON_MS)

    def test_a_command_has_its_30_minutes(self):
        c = make("gear_changer", gear_count=11, gear=4)
        c.clock.advance(60000)
        r = radiant(c)
        run(c, r, dict(opcode=A.OP_GC_SET_GEAR, gear=5))
        start = c.awake_until - self.WAKE_MS
        self.assertGreaterEqual(start, 60000)
        self._ends_after(c, c.awake_until - c.now)
        c.wake()
        self._ends_after(c, self.WAKE_MS)

    def test_a_window_at_the_end_of_the_power_on_time(self):
        c = make("gear_changer")
        c.clock.advance(self.POWER_ON_MS - 1000)
        c.open_window()
        c.clock.advance(2000)
        self.assertFalse(c.standby)


class SleepPowerTests(unittest.TestCase):
    def test_session_through_sleep_and_power_loss(self):
        c = make("aero")
        ctl = radiant(c)
        sid = c.session_id
        c.sleep()
        c.wake()
        self.assertEqual(c.session_id, sid)
        self.assertIn(run(c, ctl, {"opcode": A.OP_LOCK})[0],
                      (A.EXECUTING, A.COMPLETED))
        c.wake(retained=False)
        self.assertNotEqual(c.session_id, sid)
        self.assertEqual(events(c, A.EV_SESSION_STARTED)[-1][4], 3)
        c.advance(2000)
        c.mode = A.MODE_AUTOMATIC
        c.power_loss()
        self.assertTrue(c.locked)
        self.assertEqual(c.mode, A.MODE_MANUAL)


class ParameterTests(unittest.TestCase):
    def test_descriptor_and_value(self):
        c = make("gear_changer", gear_count=11)
        pages = c.page50_all(19)
        form = A.decode_page(c.kind, pages[0])
        self.assertEqual((form["type"], form["unit"]), (A.T_U8, A.U_10MS))
        self.assertEqual(A.decode_page(c.kind, pages[4])["data"][:2], "32")
        self.assertEqual(A.decode_page(c.kind, c.page51(16))["data"][:2], "0B")

    def test_set_parameter_rules(self):
        c = make("gear_changer", gear_count=11)
        app = ble(c)
        app.send({"opcode": A.OP_SET_PARAMETER, "parameter": 19, "value": 5})
        self.assertEqual(app.result(A.OP_SET_PARAMETER),
                         (A.REJECTED, A.R_OUT_OF_RANGE))
        app.send({"opcode": A.OP_SET_PARAMETER, "parameter": 10, "index": 0,
                  "value": 0})
        self.assertEqual(app.result(A.OP_SET_PARAMETER),
                         (A.REJECTED, A.R_NOT_SUPPORTED))
        c.stationary_until = None
        app.send({"opcode": A.OP_SET_PARAMETER, "parameter": 19, "value": 60})
        self.assertEqual(app.result(A.OP_SET_PARAMETER),
                         (A.BLOCKED, A.R_NOT_STATIONARY))

    def test_get_parameter_over_radiant_is_tagged(self):
        c = make("suspension")
        app = ble(c, level=4)
        app.send({"opcode": A.OP_ADD_CONTROLLER, "role": A.ROLE_HEAD_UNIT,
                  "transport": A.TRANSPORT_RADIANT, "k_slot": KEY2.hex()})
        head = A.RadiantController(KEY2, app.last["cp"]["slot"], c.device_type,
                                   c.devnum, c.clock, component=c)
        head.send(REQUEST)
        c.radiant_receive(head.command({"opcode": A.OP_GET_PARAMETER,
                                        "parameter": 16}))
        tx = c.radiant_message()
        self.assertEqual((tx.page, tx.tagged_to, len(tx.packets)),
                         (51, head.slot, 2))


class FaultTests(unittest.TestCase):
    def test_fault_degrades_and_clears(self):
        c = make("suspension")
        rider = radiant(c)
        c.raise_fault(severity=2, part=1, failure=1)
        self.assertEqual(c.mode, A.MODE_DEGRADED)
        self.assertEqual(c.kind_page(1)[4] >> 3 & 1, 1)
        self.assertEqual(run(c, rider, {"opcode": A.OP_SET_POSITION,
                                        "semantic": 2}), (A.BLOCKED, A.R_FAULT))
        self.assertEqual(len(c.page53_faults()), 1)
        app = ble(c)
        app.send({"opcode": A.OP_SET_ROLE, "slot": 1, "role": A.ROLE_SERVICE})
        app.send({"opcode": A.OP_CLEAR_FAULT})
        self.assertEqual(c.faults, [])
        self.assertEqual(len(events(c, A.EV_FAULT_CLEARED)), 1)


class BleTests(unittest.TestCase):
    def test_security_levels(self):
        c = make("suspension", ble_level4=True)
        conn = c.ble_connect("AA", bonded=False)
        self.assertEqual(c.ble_write(conn, A.CHAR_CONTROL_POINT, b"\x05"),
                         A.ATT_INSUFFICIENT_ENCRYPTION)
        c.open_window(A.WINDOW_APP)
        c.ble_pair(conn, level=2)
        self.assertEqual(c.ble_write(conn, A.CHAR_CONTROL_POINT, b"\x05"),
                         A.ATT_INSUFFICIENT_AUTHENTICATION)

    def test_result_codes_and_status(self):
        c = make("suspension")
        app = ble(c)
        mark = len(c.ble_out)
        self.assertEqual(c.ble_write(app.conn, A.CHAR_CONTROL_POINT,
                                     bytes([0x2D])), A.ATT_OK)
        cp = [t for t in c.ble_out[mark:] if t.char == A.CHAR_CONTROL_POINT]
        self.assertEqual(cp[-1].value[:3], bytes([0x80, 0x2D,
                                                  A.CP_NOT_SUPPORTED]))
        app.send({"opcode": A.OP_SET_POSITION, "semantic": 9})
        self.assertEqual(app.last["cp"]["result"], A.CP_INVALID_PARAMETER)

    def test_relative_repeat_answered_not_rerun(self):
        c = make("suspension")
        app = ble(c)
        app.write({"opcode": A.OP_STEP, "request_sequence": 7, "steps": 1})
        app.write({"opcode": A.OP_STEP, "request_sequence": 7, "steps": 1})
        c.advance(500)
        self.assertEqual(c.setting, 1)

    def test_removed_controller_loses_its_bond(self):
        c = make("suspension")
        app = ble(c, "C0FFEE000001")
        ble(c, "C0FFEE000002")
        app.send({"opcode": A.OP_REMOVE_CONTROLLER, "slot": 1})
        reconnect = c.ble_connect("C0FFEE000002", bonded=True, encrypted=True,
                                  level=2)
        self.assertEqual(c.ble_write(reconnect, A.CHAR_CONTROL_POINT, b"\x05"),
                         A.ATT_INSUFFICIENT_ENCRYPTION)

    def test_feature_and_advertising(self):
        c = make("fan")
        f = A.decode_feature(c.ble_read(A.CHAR_FEATURE))
        self.assertEqual((f["kind"], f["session_id"]), (A.KIND_FAN, c.session_id))
        c.open_window(A.WINDOW_REMOTE)
        adv = A.decode_adv_service_data(c.advertising())
        self.assertTrue(adv["flags"] & A.ADV_REMOTE_WINDOW)

    def test_racp_events_to_the_requester(self):
        c = make("suspension")
        app = ble(c)
        c.ble_out.clear()
        c.ble_write(app.conn, A.CHAR_RACP, A.encode_racp({
            "opcode": A.RACP_REPORT, "operator": A.RACP_OP_ALL,
            "filter_type": A.FILTER_EVENT}))
        notes = [t for t in c.ble_out if t.char == A.CHAR_EVENT]
        self.assertTrue(notes and all(t.conn == app.conn for t in notes))
        self.assertEqual(A.decode_racp(c.ble_out[-1].value)["response_code"],
                         A.RACP_SUCCESS)

    def test_racp_invalid_operator(self):
        """23.6, the SIG RACP: an operator the opcode does not take (Null
        or an RFU value on a report, anything but Null on Abort) is
        answered Invalid Operator (0x03), and nothing is sent."""
        c = make("suspension")
        app = ble(c)
        for opcode, operator in ((A.RACP_REPORT, A.RACP_OP_NULL),
                                 (A.RACP_REPORT, 7),
                                 (A.RACP_REPORT_NUMBER, 0xFF),
                                 (A.RACP_ABORT, A.RACP_OP_ALL)):
            with self.subTest(opcode=opcode, operator=operator):
                c.ble_out.clear()
                self.assertEqual(c.ble_write(app.conn, A.CHAR_RACP,
                                             bytes([opcode, operator])),
                                 A.ATT_OK)
                self.assertEqual([t.char for t in c.ble_out], [A.CHAR_RACP])
                got = A.decode_racp(c.ble_out[-1].value)
                self.assertEqual((got["opcode"], got["request_opcode"],
                                  got["response_code"]),
                                 (A.RACP_RESPONSE, opcode,
                                  A.RACP_INVALID_OPERATOR))
                self.assertEqual(A.RACP_INVALID_OPERATOR, 0x03)
        # the valid ones still answer
        self.assertTrue(A.racp_operator_valid(A.RACP_ABORT, A.RACP_OP_NULL))
        for op in range(A.RACP_OP_ALL, A.RACP_OP_LAST + 1):
            self.assertTrue(A.racp_operator_valid(A.RACP_REPORT, op))


# --------------------------------------------------------------------------
# The Input class (16) and teaching
# --------------------------------------------------------------------------

def lever(c, key=KEY1, side=2, controls=((0, A.FN_HARDER), (1, A.FN_EASIER))):
    """A described RadiANT lever with a session."""
    ctl = radiant(c, key, request=False)
    flat = [x for pair in controls for x in pair]
    if len(flat) % 6:
        flat += [0xFF] * (6 - len(flat) % 6)
    ctl.send({"opcode": A.OP_DESCRIBE, "record": 0, "b1": 1,
              "b2": side | len(controls) << 2, "b3": 0, "b4": 1, "b5": 0,
              "b6": 1})
    for r in range(len(flat) // 6):
        chunk = flat[6 * r:6 * r + 6]
        ctl.send({"opcode": A.OP_DESCRIBE, "record": r + 1, "b1": chunk[0],
                  "b2": chunk[1], "b3": chunk[2], "b4": chunk[3], "b5": chunk[4],
                  "b6": chunk[5]})
    ctl.send({"opcode": A.OP_DESCRIBE, "record": 7, "b1": key[0], "b2": 2,
              "b3": 3, "b4": 4, "b5": 0xFF, "b6": 0xFF})
    n = ctl.send(dict(REQUEST, description_revision=1))
    assert ctl.results[n][0] == A.COMPLETED, ctl.results[n]
    ctl.functions = dict(controls)
    return ctl


def press(ctl, control, action, press_id, age_10ms=0, function=None):
    """An Input; the function is the one the lever described."""
    if function is None:
        function = ctl.functions.get(control, A.FN_UNASSIGNED)
    return ctl.send({"opcode": A.OP_INPUT, "request_sequence": 0,
                     "control_id": control, "function": function,
                     "action": action, "press_id": press_id,
                     "press_age_10ms": age_10ms})


class InputTests(unittest.TestCase):
    def gc(self, **kw):
        c = make("gear_changer", gear_count=11, gear=4, **kw)
        c.confirm_stationary()
        return c, lever(c)

    def test_press_shifts_once_and_repeats_are_used(self):
        c, ctl = self.gc()
        press(ctl, 0, A.ACT_PRESSED, 1)
        press(ctl, 0, A.ACT_RELEASED, 1)
        c.advance(200)
        self.assertEqual(c.gear, 5)
        press(ctl, 0, A.ACT_PRESSED, 1)           # a used press id
        c.advance(200)
        self.assertEqual(c.gear, 5)

    def test_held_without_gesture_is_ignored(self):
        c, ctl = self.gc()
        n = press(ctl, 0, A.ACT_HELD, 3)
        self.assertEqual(ctl.results[n], (A.COMPLETED, A.BASIS_ALREADY))
        c.advance(200)
        self.assertEqual(c.gear, 4)

    def test_lost_press_released_is_one_tap(self):
        c, ctl = self.gc()
        press(ctl, 1, A.ACT_RELEASED, 1, age_10ms=8)
        c.advance(200)
        self.assertEqual(c.gear, 3)
        press(ctl, 1, A.ACT_PRESSED, 1)            # its late press: used
        c.advance(200)
        self.assertEqual(c.gear, 3)

    def test_hold_repeat_needs_fresh_helds(self):
        c, ctl = self.gc()
        press(ctl, 0, A.ACT_PRESSED, 1)
        for _ in range(12):                         # 1.2 s of keep-alives
            c.advance(100)
            press(ctl, 0, A.ACT_HELD, 1)
        press(ctl, 0, A.ACT_RELEASED, 1)
        c.advance(300)
        self.assertGreater(c.gear, 5)              # repeats while held

    def test_lost_release_gives_at_most_one_more_step(self):
        c, ctl = self.gc()
        press(ctl, 0, A.ACT_PRESSED, 1)
        c.advance(100)
        press(ctl, 0, A.ACT_HELD, 1)
        gear = c.gear
        c.advance(3000)                             # released lost
        self.assertLessEqual(c.gear, max(gear, 5) + 1)

    def test_input_map_most_exact_wins(self):
        c, ctl = self.gc()
        c.input_map[0] = bytes([A.SLOT_ANY | 1 << 4, A.FN_HARDER, 0xFF,
                                A.A_STEP, 2])
        c.input_map[1] = bytes([ctl.slot | 0 << 4, 0, 0xFF, A.A_STEP, 0xFF])
        press(ctl, 0, A.ACT_PRESSED, 1)
        c.advance(300)
        self.assertEqual(c.gear, 3)                  # the slot's control entry

    def test_chord(self):
        c, ctl = self.gc()
        c.input_map[0] = bytes([ctl.slot | A.PAT_CHORD << 6, 0, 0xF1, A.A_GOTO,
                                0])
        press(ctl, 0, A.ACT_PRESSED, 1)
        c.advance(20)
        press(ctl, 1, A.ACT_PRESSED, 1)
        c.advance(500)
        self.assertEqual(c.gear, 0)

    def test_unassigned_takes_the_side(self):
        c = make("gear_changer", gear_count=11, gear=4)
        ctl = lever(c, side=1, controls=((0, A.FN_UNASSIGNED),))
        press(ctl, 0, A.ACT_PRESSED, 1)
        c.advance(200)
        self.assertEqual(c.gear, 3)                  # left is easier

    def test_invalid_action(self):
        c, ctl = self.gc()
        n = ctl.send({"opcode": A.OP_INPUT, "request_sequence": 0,
                      "control_id": 0, "function": 0, "action": 3,
                      "press_id": 1, "press_age_10ms": 0})
        self.assertEqual(ctl.results[n], (A.REJECTED, A.R_INVALID_PARAMETER))

    def test_ri_frame(self):
        c, ctl = self.gc()
        frame = ctl.ri(0, A.ACT_PRESSED, 1)
        c.radiant_receive(frame)
        c.advance(200)
        self.assertEqual(c.gear, 5)
        c.radiant_receive(frame)                      # a repeat: not rerun
        c.advance(200)
        self.assertEqual(c.gear, 5)
        bad = bytearray(ctl.ri(0, A.ACT_PRESSED, 2))
        bad[5] ^= 1
        failed = c.failed_total
        c.radiant_receive(bytes(bad))
        self.assertEqual(c.failed_total, failed + 1)

    def ri(self, c, ctl, control, action, press_id, age_ms=0.0):
        """One page 35 frame, heard: the procedure it made."""
        return c.radiant_receive(ctl.ri(control, action, press_id, age_ms))

    def test_ri_late_release_is_no_second_tap(self):
        """14.4: the keep-alives stopped, so the gesture ended; its
        *released* then comes late. One press, one shift (shifting 3.4)."""
        c, ctl = self.gc()
        self.ri(c, ctl, 0, A.ACT_PRESSED, 5)
        c.advance(400)                                # past 3 intervals
        self.assertEqual(c.gear, 5)
        self.assertFalse(c.gestures)
        p = self.ri(c, ctl, 0, A.ACT_RELEASED, 5, age_ms=400)
        self.assertEqual((p.state, p.reason), (A.COMPLETED, A.BASIS_ALREADY))
        c.advance(300)
        self.assertEqual(c.gear, 5)
        # a second *released* of the press under a new counter: the same
        self.ri(c, ctl, 0, A.ACT_RELEASED, 5, age_ms=700)
        c.advance(300)
        self.assertEqual(c.gear, 5)
        self.ri(c, ctl, 0, A.ACT_PRESSED, 6)          # the next press shifts
        self.ri(c, ctl, 0, A.ACT_RELEASED, 6, age_ms=80)
        c.advance(300)
        self.assertEqual(c.gear, 6)

    def test_ri_late_held_moves_nothing(self):
        c, ctl = self.gc()
        self.ri(c, ctl, 0, A.ACT_PRESSED, 5)
        c.advance(400)
        p = self.ri(c, ctl, 0, A.ACT_HELD, 5)
        self.assertEqual((p.state, p.reason), (A.COMPLETED, A.BASIS_ALREADY))
        self.assertEqual(p.fields["press_id"], 5 & 3)  # its P: the first id
        self.assertFalse(c.gestures)
        c.advance(1000)
        self.assertEqual(c.gear, 5)

    def test_ri_double_press_release_is_no_tap(self):
        """The second press of a double ends the gesture at once, so its own
        *released*, not late at all, finds no press open."""
        c, ctl = self.gc()
        c.input_map[0] = bytes([ctl.slot, 0, 0xFF, A.A_STEP, 1])
        c.input_map[1] = bytes([ctl.slot | A.PAT_DOUBLE << 6, 0, 0xFF,
                                A.A_GOTO, 8])
        for action, q in ((A.ACT_PRESSED, 1), (A.ACT_RELEASED, 1),
                          (A.ACT_PRESSED, 2), (A.ACT_RELEASED, 2)):
            self.ri(c, ctl, 0, action, q)
            c.advance(60)
        c.advance(2000)
        self.assertEqual(c.gear, 8)

    def test_ri_chord_late_releases_are_no_taps(self):
        c, ctl = self.gc()
        c.input_map[0] = bytes([ctl.slot | A.PAT_CHORD << 6, 0, 0xF1,
                                A.A_GOTO, 8])
        self.ri(c, ctl, 0, A.ACT_PRESSED, 1)
        c.advance(20)
        self.ri(c, ctl, 1, A.ACT_PRESSED, 1)
        c.advance(500)
        self.assertFalse(c.gestures)
        self.ri(c, ctl, 0, A.ACT_RELEASED, 1, age_ms=520)
        c.advance(300)
        self.assertEqual(c.gear, 8)
        self.ri(c, ctl, 1, A.ACT_RELEASED, 1, age_ms=500)
        c.advance(2000)
        self.assertEqual(c.gear, 8)

    def test_ri_long_press_late_release_is_no_tap(self):
        c, ctl = self.gc()
        c.input_map[0] = bytes([ctl.slot, 0, 0xFF, A.A_STEP, 1])
        c.input_map[1] = bytes([ctl.slot | A.PAT_LONG << 6, 0, 0xFF,
                                A.A_GOTO, 0])
        self.ri(c, ctl, 0, A.ACT_PRESSED, 1)
        for _ in range(5):
            c.advance(100)
            self.ri(c, ctl, 0, A.ACT_HELD, 1)
        c.advance(400)                                # keep-alives lost
        self.assertFalse(c.gestures)
        self.ri(c, ctl, 0, A.ACT_RELEASED, 1, age_ms=900)
        c.advance(2000)
        self.assertEqual(c.gear, 0)

    def test_ri_lost_press_is_still_one_tap(self):
        """A *released* whose *pressed* was lost is one tap when 0, 1 or 2
        whole presses before it were unheard too. After exactly 3 its bits
        are P's: that tap is lost (the price of the rule)."""
        for unheard, gear in ((0, 6), (1, 6), (2, 6), (3, 5)):
            with self.subTest(unheard=unheard):
                c, ctl = self.gc()
                self.ri(c, ctl, 0, A.ACT_PRESSED, 5)
                self.ri(c, ctl, 0, A.ACT_RELEASED, 5, age_ms=80)
                c.advance(300)
                self.assertEqual(c.gear, 5)
                q = 6 + unheard
                self.ri(c, ctl, 0, A.ACT_RELEASED, q, age_ms=80)
                c.advance(300)
                self.assertEqual(c.gear, gear)
                self.ri(c, ctl, 0, A.ACT_RELEASED, q, age_ms=400)
                c.advance(300)
                self.assertEqual(c.gear, gear)
                self.ri(c, ctl, 0, A.ACT_PRESSED, q + 1)   # and the next one
                self.ri(c, ctl, 0, A.ACT_RELEASED, q + 1, age_ms=80)
                c.advance(300)
                self.assertEqual(c.gear, gear + 1)

    def test_ri_press_after_three_unheard_is_heard(self):
        c, ctl = self.gc()
        self.ri(c, ctl, 0, A.ACT_PRESSED, 5)
        self.ri(c, ctl, 0, A.ACT_RELEASED, 5, age_ms=80)
        c.advance(300)
        self.ri(c, ctl, 0, A.ACT_PRESSED, 9)
        self.ri(c, ctl, 0, A.ACT_RELEASED, 9, age_ms=80)
        c.advance(300)
        self.assertEqual(c.gear, 6)

    def test_ri_first_release_of_a_session_is_a_tap(self):
        for q in range(4):
            with self.subTest(q=q):
                c, ctl = self.gc()
                self.ri(c, ctl, 0, A.ACT_RELEASED, q, age_ms=80)
                c.advance(300)
                self.assertEqual(c.gear, 5)

    # A press that waits for a pattern and whose gesture ends with nothing
    # run: its own *released* is still its one short press (shifting 3.4
    # rule 5, actuator 14.4 and 16.2).

    def undecided(self, pattern=A.PAT_LONG, chord=False, **kw):
        """A lever whose control 0 waits for `pattern`, pressed with id 5;
        its keep-alives are lost, so the gesture ends."""
        c, ctl = self.gc(**kw)
        self.wait_map(c, ctl.slot, pattern, chord)
        self.ri(c, ctl, 0, A.ACT_PRESSED, 5)
        c.advance(100)
        return c, ctl

    @staticmethod
    def wait_map(c, slot, pattern, chord=False):
        c.input_map[0] = bytes([slot, 0, 0xFF, A.A_STEP, 1])
        c.input_map[1] = bytes([slot | pattern << 6, 0, 0xFF, A.A_GOTO, 9])
        if chord:
            c.input_map[2] = bytes([slot | A.PAT_CHORD << 6, 0, 0xF1,
                                    A.A_GOTO, 8])

    def late(self, c, ctl, age_ms=400, press_id=5):
        """The late *released*, twice (two counters): the gears it moved."""
        gear = c.gear
        self.assertFalse(c.gestures)
        for _ in range(2):
            self.ri(c, ctl, 0, A.ACT_RELEASED, press_id, age_ms=age_ms)
            c.advance(500)
            self.assertFalse(c.gestures)
        return c.gear - gear

    def test_undecided_press_runs_at_its_release(self):
        for pattern in (A.PAT_LONG, A.PAT_DOUBLE):
            with self.subTest(pattern=pattern):
                c, ctl = self.undecided(pattern)
                c.advance(300)
                self.assertEqual(c.gear, 4)              # it did nothing yet
                # its *held* comes late: it moves nothing, revives nothing
                self.ri(c, ctl, 0, A.ACT_HELD, 5)
                c.advance(100)
                self.assertFalse(c.gestures)
                self.assertEqual(self.late(c, ctl), 1)
                self.ri(c, ctl, 0, A.ACT_PRESSED, 6)     # the next is a tap
                c.advance(80)
                self.ri(c, ctl, 0, A.ACT_RELEASED, 6, age_ms=80)
                c.advance(1000)
                self.assertEqual(c.gear, 6)

    def test_undecided_press_on_page_32_and_ble(self):
        for link in (lever, ble):
            with self.subTest(link=link.__name__):
                c = make("gear_changer", gear_count=11, gear=4)
                c.confirm_stationary()
                ctl = link(c) if link is lever else \
                    ble(c, window=A.WINDOW_REMOTE)
                self.wait_map(c, c.used_slots()[0].index, A.PAT_LONG)

                def send(action, sequence, age):
                    ctl.send({"opcode": A.OP_INPUT, "control_id": 0,
                              "request_sequence": sequence, "press_id": 200,
                              "function": A.FN_HARDER, "action": action,
                              "press_age_10ms": age})

                send(A.ACT_PRESSED, 1, 0)
                c.advance(400)
                self.assertFalse(c.gestures)
                self.assertEqual(c.gear, 4)
                for sequence, age in ((2, 40), (3, 60)):
                    send(A.ACT_RELEASED, sequence, age)
                    c.advance(200)
                    self.assertEqual(c.gear, 5)

    def test_undecided_press_too_old(self):
        c, ctl = self.undecided()
        c.advance(300)
        self.assertEqual(self.late(c, ctl, age_ms=1100), 0)
        # that *released* was its last word
        self.assertEqual(self.late(c, ctl), 0)

    def test_undecided_press_and_a_stop_or_a_gate(self):
        """Whatever ends or refuses motion between the press and its late
        *released*, before or after the gesture ended: nothing runs."""
        def stop(opcode):
            return lambda c, o: o.send({"opcode": opcode})

        def fault(c, _o):
            c.raise_fault(1, 0, 1, degraded=False)
            c.clear_faults()

        def lock(c, _o):
            c.lock_now()
            c.locked = False

        def mode(c, _o):
            c._set_mode(A.MODE_AUTOMATIC, A.LOCAL, A.CR_NONE)
            c._set_mode(A.MODE_MANUAL, A.LOCAL, A.CR_NONE)

        def override(c, o):
            c.target_rank = 0
            press(o, 0, A.ACT_PRESSED, 1)
            press(o, 0, A.ACT_RELEASED, 1)
            self.assertIsNotNone(c.override)

        def override_ends(c, _o):
            c._end_override(0)

        def battery(c, _o):
            c.set_battery(1)
            c.set_battery(90)

        for name, act in (("STOP", stop(A.OP_STOP)),
                          ("CANCEL", stop(A.OP_CANCEL)), ("fault", fault),
                          ("lock", lock), ("mode", mode),
                          ("battery", battery), ("override", override),
                          ("override ends", override_ends)):
            for wait in (0, 300):
                with self.subTest(what=name, ended=bool(wait)):
                    c, ctl = self.gc()
                    other = lever(c, KEY2)
                    self.wait_map(c, ctl.slot, A.PAT_LONG)
                    if act is override_ends:
                        c.override = {"slot": other.slot, "since": c.now,
                                      "auto_before": False}
                    self.ri(c, ctl, 0, A.ACT_PRESSED, 5)
                    c.advance(100 + wait)
                    act(c, other)
                    c.advance(400)
                    self.assertEqual(self.late(c, ctl), 0)

    def test_undecided_press_and_a_mapped_stop(self):
        c, ctl = self.gc()
        self.wait_map(c, ctl.slot, A.PAT_LONG)
        c.input_map[3] = bytes([ctl.slot, 1, 0xFF, A.A_STOP, 0xFF])
        self.ri(c, ctl, 0, A.ACT_PRESSED, 5)
        c.advance(400)
        self.ri(c, ctl, 1, A.ACT_PRESSED, 1)
        self.ri(c, ctl, 1, A.ACT_RELEASED, 1, age_ms=20)
        self.assertEqual(self.late(c, ctl), 0)

    def test_undecided_press_and_its_session(self):
        c, ctl = self.undecided()
        c.advance(300)
        ctl.send({"opcode": A.OP_RELEASE_CONTROL})
        ctl.send(dict(REQUEST, description_revision=1))
        self.assertEqual(self.late(c, ctl), 0)
        # a new session has no P, and nothing of the old one
        c, ctl = self.undecided()
        c.advance(300)
        c.power_loss()
        self.assertFalse(any(s.undecided for s in c.used_slots()))

    def test_undecided_press_with_a_chord_entry(self):
        """The longest chord window (200 ms) ends before 3 keep-alive
        intervals do: the press was no chord, so it runs. The other
        control's press after that is its own."""
        for window in (6, 20):
            with self.subTest(window=window):
                c, ctl = self.gc()
                c.params[22] = window
                self.wait_map(c, ctl.slot, A.PAT_LONG, chord=True)
                self.ri(c, ctl, 0, A.ACT_PRESSED, 5)
                c.advance(400)
                self.ri(c, ctl, 1, A.ACT_PRESSED, 1)
                self.ri(c, ctl, 1, A.ACT_RELEASED, 1, age_ms=20)
                c.advance(300)
                self.assertEqual(c.gear, 3)
                self.assertEqual(self.late(c, ctl), 1)

    def test_expired_wait_never_runs(self):
        """The press was answered *expired* while it waited."""
        c, ctl = self.gc()
        self.wait_map(c, ctl.slot, A.PAT_LONG)
        n = ctl.send({"opcode": A.OP_INPUT, "request_sequence": 0,
                      "control_id": 0, "function": A.FN_HARDER,
                      "action": A.ACT_PRESSED, "press_id": 5,
                      "press_age_10ms": 0}, max_age_ms=160)
        c.advance(400)
        self.assertEqual(c.slots[ctl.slot].results[n].state, A.EXPIRED)
        self.assertEqual(self.late(c, ctl), 0)

    def test_undecided_press_and_a_newer_one(self):
        """A newer press is P now; the old id is used."""
        c, ctl = self.undecided()
        c.advance(300)
        press(ctl, 0, A.ACT_PRESSED, 6)
        press(ctl, 0, A.ACT_RELEASED, 6)
        c.advance(300)
        self.assertEqual(c.gear, 5)
        press(ctl, 0, A.ACT_RELEASED, 5, age_10ms=70)
        press(ctl, 0, A.ACT_RELEASED, 6, age_10ms=30)
        c.advance(300)
        self.assertEqual(c.gear, 5)

    # A late *released* of a control with a long press entry, from the long
    # press time on: long and short can no longer be told apart, so nothing
    # runs and the lever is told *expired* (shifting 3.4 rule 5).

    def test_late_release_past_the_long_press(self):
        for path in ("undecided", "lost", "older one open"):
            for age in (400, 500, 900, 1100):
                with self.subTest(path=path, age=age):
                    c, ctl = self.gc()
                    self.wait_map(c, ctl.slot, A.PAT_LONG)
                    if path != "lost":
                        self.ri(c, ctl, 0, A.ACT_PRESSED,
                                5 if path == "undecided" else 4)
                        c.advance(400 if path == "undecided" else 100)
                    p = self.ri(c, ctl, 0, A.ACT_RELEASED, 5, age_ms=age)
                    gear = 5 if age == 400 else 4
                    if gear == 4:
                        self.assertEqual((p.state, p.reason),
                                         (A.EXPIRED, A.R_NONE))
                    c.advance(1000)
                    self.assertEqual(c.gear, gear)
                    # nothing of that press runs later
                    for again in (100, 350, 600):
                        self.ri(c, ctl, 0, A.ACT_RELEASED, 5, age_ms=again)
                        c.advance(500)
                    self.ri(c, ctl, 0, A.ACT_HELD, 5)
                    c.advance(1000)
                    self.assertEqual(c.gear, gear)
                    self.ri(c, ctl, 0, A.ACT_PRESSED, 6)   # pressed again
                    c.advance(80)
                    self.ri(c, ctl, 0, A.ACT_RELEASED, 6, age_ms=80)
                    c.advance(300)
                    self.assertEqual(c.gear, gear + 1)

    def test_late_release_frame_repeated(self):
        """The same frame again (its acknowledgement was lost): the same
        answer, and nothing runs."""
        c, ctl = self.undecided()
        c.advance(300)
        frame = ctl.ri(0, A.ACT_RELEASED, 5, 600)
        for _ in range(3):
            p = c.radiant_receive(frame)
            self.assertEqual((p.state, p.reason), (A.EXPIRED, A.R_NONE))
            c.advance(300)
        self.assertEqual(c.gear, 4)

    def test_late_release_and_the_long_press_time(self):
        """The whole press id and the 10 ms age: the limit is parameter 24,
        and the late *pressed* of that press is used."""
        for long_10ms, age, runs in ((50, 49, 1), (50, 50, 0), (80, 79, 1),
                                     (80, 80, 0), (20, 20, 0)):
            with self.subTest(long=long_10ms, age=age):
                c, ctl = self.gc()
                self.wait_map(c, ctl.slot, A.PAT_LONG)
                c.params[24] = long_10ms
                n = press(ctl, 0, A.ACT_RELEASED, 200, age_10ms=age)
                if not runs:
                    self.assertEqual(ctl.results[n], (A.EXPIRED, A.R_NONE))
                c.advance(300)
                self.assertEqual(c.gear, 4 + runs)
                press(ctl, 0, A.ACT_PRESSED, 200)
                c.advance(1500)
                self.assertEqual(c.gear, 4 + runs)

    def test_a_hold_that_began_in_standby(self):
        """A press that waited for a standby beacon makes a hold look
        shorter. The *released* tells: its press age is the long press time
        or more, and the control was heard down just before. Without the
        second a tap stays a tap: its *released* may be late (3.5)."""
        # helds, the age of the last, ms from it to the *released*, press age
        cases = ((2, 0, 60, 510, 9), (2, 0, 60, 500, 5), (2, 0, 60, 460, 5),
                 (2, 0, 150, 600, 9), (2, 0, 170, 600, 5), (2, 40, 60, 510, 5),
                 (0, 0, 60, 510, 5), (1, 0, 290, 900, 5), (3, 0, 90, 1100, 9))
        for double in (False, True):
            for helds, held_age, then, age, gear in cases:
                with self.subTest(double=double, helds=helds, then=then,
                                  age=age, held_age=held_age):
                    c, ctl = self.gc()
                    self.wait_map(c, ctl.slot, A.PAT_LONG)
                    if double:
                        c.input_map[2] = bytes([ctl.slot | A.PAT_DOUBLE << 6,
                                                0, 0xFF, A.A_GOTO, 1])
                    self.ri(c, ctl, 0, A.ACT_PRESSED, 5)
                    for h in range(helds):
                        c.advance(100)
                        self.ri(c, ctl, 0, A.ACT_HELD, 5,
                                age_ms=held_age if h == helds - 1 else 0)
                    c.advance(then)
                    self.assertEqual(c.gear, 4)
                    self.ri(c, ctl, 0, A.ACT_RELEASED, 5, age_ms=age)
                    self.ri(c, ctl, 0, A.ACT_RELEASED, 5, age_ms=1200)
                    c.advance(2000)
                    self.assertEqual(c.gear, gear)

    def test_a_late_stop_still_stops(self):
        """A press entry that stops, and a long press entry: the late
        *released* still stops, up to its maximum age."""
        for heard in (False, True):
            for age in (400, 700, 1000, 1100):
                with self.subTest(heard=heard, age=age):
                    c, ctl = self.gc()
                    self.wait_map(c, ctl.slot, A.PAT_LONG)
                    c.input_map[0] = bytes([ctl.slot, 0, 0xFF, A.A_STOP, 0xFF])
                    if heard:
                        self.ri(c, ctl, 0, A.ACT_PRESSED, 5)
                        c.advance(400)
                    ctl.send({"opcode": A.OP_GC_SET_GEAR, "gear": 9})
                    c.advance(30)
                    p = self.ri(c, ctl, 0, A.ACT_RELEASED, 5, age_ms=age)
                    self.assertEqual(p.state == A.EXPIRED, age > 1000)
                    c.advance(2000)
                    self.assertEqual(c.gear, 9 if age > 1000 else 5)

    def test_late_release_without_a_long_press(self):
        """No long press entry applies to the control: as before. And a
        press that was heard is timed here, not by the age it states: a tap
        that page 35 rounds up to 500 ms is one."""
        for case in ("no pattern", "double", "another control's", "heard"):
            with self.subTest(case=case):
                c, ctl = self.gc()
                if case != "no pattern":
                    self.wait_map(c, ctl.slot, A.PAT_DOUBLE if case == "double"
                                  else A.PAT_LONG)
                if case == "another control's":
                    e = bytearray(c.input_map[1])
                    e[1] = 1
                    c.input_map[1] = bytes(e)
                age = 900
                if case == "heard":
                    self.ri(c, ctl, 0, A.ACT_PRESSED, 5)
                    for _ in range(4):
                        c.advance(100)
                        self.ri(c, ctl, 0, A.ACT_HELD, 5)
                    c.advance(20)
                    age = 420
                self.ri(c, ctl, 0, A.ACT_RELEASED, 5, age_ms=age)
                c.advance(1000)
                self.assertEqual(c.gear, 5)

    # A *released* whose *pressed* was lost is a newer press: it ends the
    # gesture still open on its control (rule 4), so nothing of the older
    # press acts after it and nothing of it is read against the newer id.

    def test_newer_release_ends_a_waiting_press(self):
        for pattern in (A.PAT_LONG, A.PAT_DOUBLE):
            with self.subTest(pattern=pattern):
                c, ctl = self.undecided(pattern)
                self.ri(c, ctl, 0, A.ACT_RELEASED, 6, age_ms=20)
                c.advance(500)                   # past 5's keep-alives
                self.assertEqual(c.gear, 5)
                self.assertEqual(self.late(c, ctl, press_id=6), 0)

    def test_undecided_is_of_the_newest_press_only(self):
        """The mark names no press id: a gesture that is not the newest
        press's leaves none."""
        c, ctl = self.undecided()
        slot = c.slot_of(ctl.slot)
        slot.newest_press[0] = 6
        c.advance(400)
        self.assertFalse(c.gestures)
        self.assertFalse(slot.undecided)

    def test_newer_release_stops_the_long_press(self):
        for age, gear in ((20, 5), (1100, 4)):   # run, and too old to run
            with self.subTest(age=age):
                c, ctl = self.undecided()
                for _ in range(3):
                    self.ri(c, ctl, 0, A.ACT_HELD, 5)
                    c.advance(100)
                self.ri(c, ctl, 0, A.ACT_RELEASED, 6, age_ms=age)
                c.advance(1000)
                self.assertEqual(c.gear, gear)

    def test_newer_release_after_a_tap_that_waits(self):
        """The first tap of a possible double is a whole tap: it acts
        before the newer one, and no third press makes a double of it."""
        c, ctl = self.undecided(A.PAT_DOUBLE)
        self.ri(c, ctl, 0, A.ACT_RELEASED, 5, age_ms=100)
        c.advance(60)
        self.assertEqual(c.gear, 4)
        self.ri(c, ctl, 0, A.ACT_RELEASED, 6, age_ms=20)
        c.advance(60)
        self.ri(c, ctl, 0, A.ACT_PRESSED, 7)
        c.advance(60)
        self.ri(c, ctl, 0, A.ACT_RELEASED, 7, age_ms=60)
        c.advance(1500)
        self.assertEqual(c.gear, 7)

    def test_lost_press_takes_the_default_action(self):
        """A control with a pattern but no press entry keeps its default
        action (3.5), whether its *pressed* was heard or lost. An entry
        that says *nothing* moves nothing."""
        def entry(pattern, action=A.A_GOTO, value=9):
            second = 0xF1 if pattern == A.PAT_CHORD else 0xFF
            return bytes([pattern << 6, 0, second, action, value])

        cases = [("no entry", (), 1)]
        cases += [(p, (entry(p),), 1)
                  for p in (A.PAT_LONG, A.PAT_DOUBLE, A.PAT_CHORD)]
        cases += [("nothing", (entry(A.PAT_PRESS, A.A_NOTHING, 0xFF),), 0),
                  ("nothing, long", (entry(A.PAT_LONG),
                                     entry(A.PAT_PRESS, A.A_NOTHING, 0xFF)), 0)]
        for name, entries, moved in cases:
            for heard in (True, False):
                with self.subTest(entries=name, heard=heard):
                    c, ctl = self.gc()
                    for i, e in enumerate(entries):
                        c.input_map[i] = bytes([e[0] | ctl.slot]) + e[1:]
                    if heard:
                        press(ctl, 0, A.ACT_PRESSED, 1)
                    c.advance(80)
                    press(ctl, 0, A.ACT_RELEASED, 1, age_10ms=8)
                    c.advance(1000)
                    self.assertEqual(c.gear, 4 + moved)

    def test_undecided_press_in_automatic_mode(self):
        """A press starts the rider's override itself: that one does not
        clear it. An override that ended before the press does not either,
        although the press is what notices the end."""
        for before in ("automatic", "lapsed"):
            for pattern in (A.PAT_LONG, A.PAT_DOUBLE):
                with self.subTest(before=before, pattern=pattern):
                    c, ctl = self.gc()
                    self.wait_map(c, ctl.slot, pattern)
                    if before == "automatic":
                        c.mode = A.MODE_AUTOMATIC
                    else:
                        c.params[A.P_OVERRIDE_TIMEOUT] = 5
                        c.override = {"slot": ctl.slot, "since": c.now - 6000,
                                      "auto_before": False}
                    self.ri(c, ctl, 0, A.ACT_PRESSED, 5)
                    self.assertEqual(c.override is not None,
                                     before == "automatic")
                    c.advance(400)
                    self.assertEqual(self.late(c, ctl), 1)

    def test_teach(self):
        c, ctl = self.gc()
        other = lever(c, KEY2)
        c.local_teach(0)
        self.assertEqual(c.mode, A.MODE_SETUP)
        press(ctl, 0, A.ACT_PRESSED, 1)               # heard: this control
        n = press(other, 0, A.ACT_PRESSED, 1)
        self.assertEqual(other.results[n], (A.BLOCKED, A.R_MODE))
        c.local_teach(1)
        c.local_teach(2)
        self.assertEqual(c.mode, A.MODE_MANUAL)
        self.assertTrue(events(c, A.EV_INPUT_MAP_CHANGED))

    def test_teach_abandons(self):
        c, _ctl = self.gc()
        c.local_teach(0)
        c.advance(30001, step=500)
        self.assertIsNone(c.teach)
        self.assertEqual(c.mode, A.MODE_MANUAL)


# --------------------------------------------------------------------------
# The kinds
# --------------------------------------------------------------------------

def release_cause(c):
    return events(c, A.EV_RELEASE_ENDED)[-1][5]


class DropperTests(unittest.TestCase):
    def setUp(self):
        self.c = make("dropper")
        self.ctl = radiant(self.c)

    def rel(self, kind, arg=0xFFFF):
        return run(self.c, self.ctl, {"opcode": A.OP_DROPPER_RELEASE,
                                      "release_kind": kind, "argument": arg})

    def test_latched_and_hold(self):
        self.assertEqual(self.rel(A.REL_LATCHED)[0], A.EXECUTING)
        self.c.set_force(-1)
        self.c.advance(200)
        run(self.c, self.ctl, {"opcode": A.OP_HOLD})
        self.assertEqual(release_cause(self.c), A.END_COMMAND)
        self.assertLess(self.c.position, 100)

    def test_timed(self):
        self.rel(A.REL_TIMED, 5)
        self.c.advance(600)
        self.assertEqual(release_cause(self.c), A.END_TIMER)

    def test_targeted(self):
        self.c.set_force(-1)
        self.rel(A.REL_TARGETED, 0xFF00 | 50)
        self.c.advance(400)
        self.assertEqual(release_cause(self.c), A.END_TARGET)
        self.assertAlmostEqual(self.c.position, 50, delta=2)

    def test_max_release_time(self):
        self.c.params[18] = 10
        self.rel(A.REL_LATCHED)
        self.c.advance(1100)
        self.assertEqual(release_cause(self.c), A.END_MAX_TIME)

    def test_stop_reports_the_release_duration(self):
        # 24.4: event 16's duration is the release's, also when STOP ends it
        self.rel(A.REL_LATCHED)
        self.c.advance(700)
        run(self.c, self.ctl, {"opcode": A.OP_STOP})
        ev = events(self.c, A.EV_RELEASE_ENDED)[-1]
        self.assertEqual(ev[5], A.END_COMMAND)
        self.assertEqual(ev[6] | ev[7] << 8, 7)

    def test_locked_and_passive_move(self):
        run(self.c, self.ctl, {"opcode": A.OP_LOCK})
        self.assertEqual(self.rel(A.REL_LATCHED), (A.BLOCKED, A.R_LOCKED))
        c = make("dropper", position_sensing=False)
        ctl = radiant(c)
        self.assertEqual(run(c, ctl, {"opcode": A.OP_MOVE_TO, "target": 30}),
                         (A.REJECTED, A.R_NOT_SUPPORTED))


class SuspensionTests(unittest.TestCase):
    def setUp(self):
        self.c = make("suspension")
        self.ctl = radiant(self.c)

    def test_step_saturates_then_at_limit(self):
        self.assertEqual(run(self.c, self.ctl, {"opcode": A.OP_STEP,
                                                "request_sequence": 1,
                                                "steps": 9})[0], A.EXECUTING)
        self.c.advance(200)
        top = self.c.setting
        self.assertEqual(run(self.c, self.ctl, {"opcode": A.OP_STEP,
                                                "request_sequence": 2,
                                                "steps": 1}),
                         (A.BLOCKED, A.R_AT_LIMIT))
        self.assertEqual(self.c.setting, top)

    def test_invalid_setting(self):
        self.assertEqual(run(self.c, self.ctl, {"opcode": A.OP_SET_POSITION,
                                                "semantic": 9}),
                         (A.REJECTED, A.R_OUT_OF_RANGE))

    def test_new_motion_supersedes(self):
        a = self.ctl.send({"opcode": A.OP_SET_POSITION, "semantic": 2})
        self.ctl.send({"opcode": A.OP_SET_POSITION, "semantic": 3})
        self.assertEqual(self.ctl.result(a)[0], A.SUPERSEDED)

    def test_power_loss_drops_the_target(self):
        """A restart drops the change with its procedure: page 1 shows no
        change in progress that nothing would finish (actuator 9)."""
        run(self.c, self.ctl, {"opcode": A.OP_SET_POSITION, "semantic": 3})
        self.assertEqual(self.c.target, 3)
        self.c.power_loss(0)
        self.assertIsNone(self.c.target)
        p1 = self.c.kind_page(1)
        self.assertEqual(p1[3], 0xFF)
        self.assertEqual(p1[4] & 0x44, 0)
        self.c.advance(500)
        self.assertEqual(self.c.setting, 0)

    def test_automation_waits_for_a_change_in_flight(self):
        """The automation does not overtake a change in flight, whose
        completion would overwrite its setting with no event."""
        c = make("suspension")
        ctl = radiant(c, window=A.WINDOW_APP)   # not the rider: no override
        c.mode = A.MODE_AUTOMATIC
        run(c, ctl, {"opcode": A.OP_SET_POSITION, "semantic": 2})
        self.assertEqual(c.target, 2)
        self.assertFalse(c.automatic_change(1, 19))
        c.advance(500)
        self.assertEqual(c.setting, 2)
        self.assertTrue(c.automatic_change(1, 19))
        self.assertEqual(c.setting, 1)

    def test_toggle_without_open_is_not_supported(self):
        """An element without *open* has nothing to toggle (as the C)."""
        c = make("suspension", settings=((1, 0), (2, 1)), fallback_setting=1)
        st = run(c, radiant(c), {"opcode": A.OP_TOGGLE})
        self.assertEqual(st, (A.REJECTED, A.R_NOT_SUPPORTED))

    def test_element_type_and_declaration_16(self):
        """The shock declares element type 2 (25.1; ec_reference)."""
        ref = _load("ec_reference")
        shock = ref.build("suspension-shock")
        recs = {r[1]: r for r in shock.declarations()}
        self.assertEqual(recs[16], bytes.fromhex("391002030000FFFF"))
        fork = ref.build("suspension-fork")
        self.assertEqual({r[1]: r for r in fork.declarations()}[16],
                         bytes.fromhex("391001040000FFFF"))
        c = make("suspension", power_loss=1, total_travel=1500)
        self.assertEqual({r[1]: r for r in c.declarations()}[16],
                         bytes.fromhex("391001040100DC05"))

    def test_travel_page_and_data(self):
        """Feature bit 16: page 2 one message in 8, the Data travel group;
        a reading moves no SEQ."""
        c = make("suspension", travel=True, total_travel=1500)
        self.assertTrue(c.features & A.FB_SUSP_TRAVEL)
        self.assertIsNone(self.c.kind_page(2))
        self.assertEqual(c.kind_rotation(4), 2)
        self.assertEqual(c.kind_rotation(5), 1)
        seq = c.seq
        c.travel_sensor(420)
        self.assertEqual(c.seq, seq)
        p2 = c.kind_page(2)
        self.assertEqual(p2[2:7], bytes.fromhex("1CA401DC05"))
        d = c.data_value()
        self.assertEqual(d[0], 1)
        self.assertEqual(d[8:], bytes.fromhex("1CA401DC05"))
        c.travel_sensor(None)
        self.assertEqual(c.kind_page(2)[2:5], bytes.fromhex("FFFFFF"))


class BrakeTests(unittest.TestCase):
    def test_no_motion(self):
        c = make("brake")
        app = ble(c)
        app.send({"opcode": A.OP_MOVE_TO, "target": 1})
        self.assertEqual(app.last["cp"]["result"], A.CP_NOT_SUPPORTED)
        self.assertEqual(A.decode_page(c.kind, c.page49(1))["latency_radiant"],
                         A.LATENCY_NO_COMMAND)

    def test_edge_goes_out_at_once(self):
        c = make("brake")
        for _ in range(3):
            c.radiant_message()
        c.apply(True, effort=40)
        pages = [c.radiant_message().packets[0] for _ in range(3)]
        self.assertTrue(all(p[0] == 1 for p in pages))

    def test_abs_episode_event_carries_duration(self):
        # FC 3.12 event 17: episode count uint16, duration uint16 10 ms
        c = make("brake")
        c.apply(True, effort=50)
        c.abs_cycle()
        c.advance(730)
        c.abs_cycle()
        c.abs_end()
        ev = events(c, A.EV_ABS_EPISODE)[-1]
        self.assertEqual(A.from_le(ev[4:6]), 1)
        self.assertEqual(A.from_le(ev[6:8]), 73)

    def test_abs_mode_change_advances_seq(self):
        # actuator 12.5: page 1 byte 6 changed, a new snapshot
        c = make("brake")
        app = ble(c)
        seq = c.seq
        app.send({"opcode": A.OP_BRAKE_SET_ABS_MODE, "abs_mode": 2})
        self.assertEqual(c.abs_state, 1)
        self.assertNotEqual(c.seq, seq)

    def test_page2_category_follows_the_mode(self):
        # FC 3.6 page 2 byte 1 bits 4-7: the mode's category (Trail: 2)
        c = make("brake")
        c.params[21] = 2
        self.assertEqual(A.decode_page(c.kind, c.kind_page(2))["category"], 2)
        c.wheel_lift_seen()
        self.assertEqual(A.decode_page(c.kind, c.kind_page(2))["wheel_lift"], 1)

    def test_effort_full_scale_declared_with_effort(self):
        # FC 3.5: declaration 17 is conditional on effort being reported
        ids = lambda c: [A.decode_page(c.kind, r)["id"]
                         for r in c.declarations()]
        c = make("brake", effort_source=2, effort_full_scale=8000)
        self.assertIn(17, ids(c))
        d17 = [A.decode_page(c.kind, r) for r in c.declarations()
               if r[1] == 17][0]
        self.assertEqual((d17["quantity"], d17["full_scale"]), (9, 8000))
        self.assertNotIn(17, ids(make("brake", effort_source=0xFD)))


class AeroTests(unittest.TestCase):
    def setUp(self):
        self.c = make("aero")
        self.ctl = radiant(self.c)

    def test_lock_blocks_motion(self):
        run(self.c, self.ctl, {"opcode": A.OP_LOCK})
        self.c.advance(2000)
        self.assertEqual(run(self.c, self.ctl, {"opcode": A.OP_MOVE_TO,
                                                "target": 50}),
                         (A.BLOCKED, A.R_LOCKED))

    def test_automation_needs_fresh_inputs(self):
        c = self.c
        c.mode = A.MODE_AUTOMATIC
        self.assertFalse(c.automatic_change(80, A.DR_SPEED))
        c.inputs(True)
        self.assertTrue(c.automatic_change(80, A.DR_SPEED))

    def test_unlock_during_the_lock_motion_cancels_it(self):
        # OWNER-PENDING (Aero.UNLOCK_DURING_LOCK_MOTION, "cancel")
        c = make("aero", lock_position=100)
        ctl = radiant(c)
        app = radiant(c, KEY2, window=A.WINDOW_APP)
        self.assertEqual(run(c, ctl, {"opcode": A.OP_LOCK}),
                         (A.EXECUTING, A.R_NONE))
        c.advance(200)
        self.assertEqual(c.lock_state(), A.LOCK_MOVING)
        self.assertEqual(run(c, app, {"opcode": A.OP_UNLOCK})[0], A.COMPLETED)
        self.assertEqual((c.locked, c.lock_state()), (False, A.LOCK_UNLOCKED))
        self.assertIsNone(c.motion)
        at = c.position
        c.advance(2000)
        self.assertEqual((c.position, c.lock_state()), (at, A.LOCK_UNLOCKED))

    def test_local_lock_runs_the_lock_motion(self):
        c = make("aero", lock_position=100)
        # estimated feedback is unknown from the first boot (2026-12-19
        # cold-boot follow-up): the lock verifies only once referenced
        c.reference_done()
        c.lock_now()
        self.assertEqual((c.locked, c.lock_state()), (True, A.LOCK_MOVING))
        c.advance(2000)
        self.assertEqual((c.position, c.lock_state()),
                         (100.0, A.LOCK_VERIFIED))

    def test_undecided_press_and_the_lock(self):
        """A press that waited for a long press and lost its keep-alives,
        then a lock: its late *released* changes no mode."""
        for name in ("none", "LOCK", "own"):
            for wait in (0, 300):
                with self.subTest(lock=name, ended=bool(wait)):
                    c = make("aero")
                    ctl = lever(c)
                    c.input_map[0] = bytes([ctl.slot, 0, 0xFF, A.A_MODE,
                                            A.MODE_AUTOMATIC])
                    c.input_map[1] = bytes([ctl.slot | A.PAT_LONG << 6, 0,
                                            0xFF, A.A_MODE, A.MODE_SERVICE])
                    press(ctl, 0, A.ACT_PRESSED, 5)
                    c.advance(100 + wait)
                    if name == "LOCK":
                        ctl.send({"opcode": A.OP_LOCK})
                    elif name == "own":
                        c.lock_now()
                    self.assertEqual(c.locked, name != "none")
                    c.advance(400)
                    self.assertFalse(c.gestures)
                    press(ctl, 0, A.ACT_RELEASED, 5, age_10ms=45)
                    self.assertEqual(c.mode, A.MODE_AUTOMATIC if name == "none"
                                     else A.MODE_MANUAL)


class TireTests(unittest.TestCase):
    def test_not_configured(self):
        c = make("tire")
        ctl = radiant(c)
        self.assertEqual(run(c, ctl, {"opcode": A.OP_TIRE_SET_PRESSURE,
                                      "target": 3500})[0], A.BLOCKED)


class FanTests(unittest.TestCase):
    def test_rounding_up(self):
        c = make("fan", steps=3)
        ctl = radiant(c)
        run(c, ctl, {"opcode": A.OP_MOVE_TO, "target": 1})
        self.assertEqual(c.requested, 33)

    def test_battery_refuses_increases(self):
        # owner ruling 44: at critical (under 60 / 2 = 30 %); at low (50 %)
        # the rider's increase is taken
        c = make("fan", battery=20, low_battery=60)
        ctl = radiant(c)
        self.assertEqual(run(c, ctl, {"opcode": A.OP_MOVE_TO, "target": 40}),
                         (A.BLOCKED, A.R_BATTERY))
        c = make("fan", battery=50, low_battery=60)
        ctl = radiant(c)
        self.assertEqual(run(c, ctl, {"opcode": A.OP_MOVE_TO,
                                      "target": 40})[0], A.EXECUTING)

    def test_always_stationary(self):
        c = make("fan")
        self.assertEqual(c.activity, A.STATIONARY)

    def test_completion_basis_is_the_fans(self):
        """12.5: completed with its basis; an estimating fan's is
        estimated, as page 1 says."""
        for feedback, basis in ((0, A.BASIS_ASSUMED), (1, A.BASIS_ESTIMATED),
                                (2, A.BASIS_MEASURED)):
            c = make("fan", steps=3, feedback=feedback)
            ctl = radiant(c)
            run(c, ctl, {"opcode": A.OP_MOVE_TO, "target": 50})
            proc = c.motion
            c.advance(5000)
            self.assertEqual((proc.state, proc.reason),
                             (A.COMPLETED, basis))
            self.assertEqual(c.kind_page(1)[4] & 3, basis)

    def test_float_speed_short_of_target_still_completes(self):
        """0 to 66 % in steps of 1/6 % sums to a hair under 66: the
        procedure completes all the same (12.5)."""
        c = make("fan", steps=3)
        ctl = radiant(c)
        run(c, ctl, {"opcode": A.OP_MOVE_TO, "target": 50})
        proc = c.motion
        c.advance(3000)
        self.assertEqual(proc.state, A.COMPLETED)
        self.assertIsNone(c.motion)
        self.assertEqual(c.speed, 66.0)


class LeaderTests(unittest.TestCase):
    """Shifting section 9: the 0x22 leader's fill. The same cases as
    radiant/tests/act_shifting test_leader_*."""

    REAR_P1 = bytes([1, 0x00, 4, 0xFF, 12, 1, 0x23, 0xFF])
    REAR_P2 = bytes([2, 0x00, 0x82, 17, 2, 33, 0xFF, 0x01])
    FRONT_P1 = bytes([1, 0x00, 1, 0xFF, 2, 1, 0x00, 0xFF])
    FRONT_P2 = bytes([2, 0x00, 0xFF, 1, 0, 2, 0xFF, 0x03])

    def test_rear_and_its_front_member(self):
        f = A.leader_fields(A.GC_REAR, 0, self.REAR_P1, self.REAR_P2,
                            self.FRONT_P1, self.FRONT_P2)
        self.assertEqual((f["gear_rear"], f["total_rear"], f["gear_front"],
                          f["total_front"]), (4, 12, 1, 2))
        self.assertEqual((f["invalid_in_rear"], f["invalid_out_rear"],
                          f["fail_rear"], f["invalid_in_front"],
                          f["invalid_out_front"], f["fail_front"]),
                         (1, 2, 1, 1, 0, 2))
        self.assertEqual(f["trim"], 0)

    def test_without_a_member_reads_front_unknown(self):
        f = A.leader_fields(A.GC_HUB, 0, self.REAR_P1, self.REAR_P2)
        self.assertEqual((f["gear_front"], f["total_front"], f["gear_rear"]),
                         (7, 0, 4))

    def test_unknown_gears_and_counts(self):
        p1 = bytearray(self.REAR_P1)
        m1 = bytearray(self.FRONT_P1)
        p1[4], m1[2] = 0xFF, 0xFE
        f = A.leader_fields(A.GC_REAR, 0, p1, self.REAR_P2, m1)
        self.assertEqual((f["gear_rear"], f["total_rear"], f["gear_front"],
                          f["total_front"], f["fail_front"]),
                         (31, 0, 7, 2, 0))
        p1[4], m1[4], m1[2] = 32, 8, 1
        f = A.leader_fields(A.GC_REAR, 0, p1, self.REAR_P2, m1)
        self.assertEqual((f["gear_rear"], f["total_rear"], f["gear_front"],
                          f["total_front"]), (31, 0, 7, 0))

    def test_trim_is_the_leaders_own(self):
        f = A.leader_fields(A.GC_FRONT, 3, self.FRONT_P1, self.FRONT_P2,
                            self.REAR_P1, self.REAR_P2)
        self.assertEqual((f["trim"], f["max_front"], f["trim_front"],
                          f["max_rear"], f["trim_rear"], f["gear_front"],
                          f["gear_rear"]), (1, 6, 2, 0, 0, 1, 4))

    def test_from_the_gear_changer_now(self):
        c = make("gear_changer", gear_count=12, gear=4)
        f = c.leader()
        self.assertEqual((f["gear_rear"], f["total_rear"]), (4, 12))
        self.assertEqual(len(A.leader_pack(f)), 15)

    def test_events_from_auxiliary_inputs(self):
        e = bytearray([34, 5, 0, 16, 0, 2, 3, A.PAT_PRESS])
        self.assertEqual(A.leader_event(e), (0, 3))
        e[7] = A.PAT_DOUBLE
        self.assertEqual(A.leader_event(e), (1, 3))
        e[7] = A.PAT_LONG
        self.assertEqual(A.leader_event(e), (2, 3))
        e[7] = A.PAT_CHORD
        self.assertIsNone(A.leader_event(e))
        e[7], e[6] = A.PAT_PRESS, 0x10
        self.assertIsNone(A.leader_event(e))
        e[6], e[3] = 8, 17
        self.assertIsNone(A.leader_event(e))


class GearChangerTests(unittest.TestCase):
    def setUp(self):
        self.c = make("gear_changer", gear_count=11, gear=4)
        self.ctl = radiant(self.c)

    def shift(self, n, seq=1):
        return self.ctl.send({"opcode": A.OP_GC_SHIFT, "request_sequence": seq,
                              "n": n})

    def test_not_configured(self):
        c = make("gear_changer")
        ctl = radiant(c)
        self.assertEqual(run(c, ctl, {"opcode": A.OP_GC_SHIFT,
                                      "request_sequence": 1, "n": 1}),
                         (A.BLOCKED, A.R_NOT_CONFIGURED))

    def test_quick_taps_add_to_the_target(self):
        a = self.shift(1)
        self.c.advance(30)
        b = self.shift(1, 2)
        self.c.advance(500)
        self.assertEqual(self.c.gear, 6)
        self.assertEqual(self.ctl.result(a)[0], A.COMPLETED)
        self.assertEqual(self.ctl.result(b)[0], A.COMPLETED)

    def test_limits(self):
        self.c.gear = 10
        self.assertEqual(self.ctl.result(self.shift(1)),
                         (A.REJECTED, A.R_OUT_OF_RANGE))
        n = self.ctl.send({"opcode": A.OP_GC_SET_GEAR, "gear": 11})
        self.assertEqual(self.ctl.result(n), (A.REJECTED, A.R_OUT_OF_RANGE))

    def set_count(self, count):
        """3.2: a count below the current gear is accepted."""
        self.c.confirm_stationary()
        self.assertEqual(run(self.c, ble(self.c), {
            "opcode": A.OP_SET_PARAMETER, "parameter": 16, "value": count,
            "value_length": 1})[0], A.COMPLETED)

    def test_steps_from_above_the_gear_count(self):
        self.set_count(2)
        self.assertEqual(self.ctl.result(self.shift(1)),
                         (A.REJECTED, A.R_OUT_OF_RANGE))
        self.assertEqual(self.c.gear, 4)
        for seq, gear in ((2, 3), (3, 2), (4, 1)):
            n = self.shift(-1, seq)
            self.c.advance(300)
            self.assertEqual(self.ctl.result(n)[0], A.COMPLETED)
            self.assertEqual(self.c.gear, gear)
        self.assertEqual(self.ctl.result(self.shift(1, 5)),
                         (A.REJECTED, A.R_OUT_OF_RANGE))

    def test_toggle_from_above_the_gear_count(self):
        self.set_count(2)
        for seq, gear in ((1, 0), (2, 1)):
            n = self.ctl.send({"opcode": A.OP_GC_TOGGLE,
                               "request_sequence": seq})
            self.c.advance(500)
            self.assertEqual(self.ctl.result(n)[0], A.COMPLETED)
            self.assertEqual(self.c.gear, gear)

    def test_reverse_tap_cancels_waiting(self):
        self.shift(1)
        w = self.shift(1, 2)
        self.shift(-1, 3)
        self.assertEqual(self.ctl.result(w)[0], A.CANCELLED)
        self.c.advance(300)
        self.assertEqual(self.c.gear, 5)

    def test_toggle_needs_two_gears(self):
        app = ble(self.c)
        app.send({"opcode": A.OP_GC_TOGGLE})
        self.assertEqual(app.last["cp"]["result"], A.CP_NOT_SUPPORTED)

    def test_impact_and_recover(self):
        self.c.impact()
        self.assertEqual(self.ctl.result(self.shift(1)),
                         (A.BLOCKED, A.R_POSITION_UNKNOWN))
        self.ctl.send({"opcode": A.OP_GC_RECOVER})
        self.c.advance(500)
        self.assertEqual(self.ctl.result(self.shift(1, 2))[0], A.EXECUTING)

    def test_recover_keeps_an_unrelated_fault(self):
        """Review 01: RECOVER clears the impact's own fault and no other;
        the sensor fault keeps its record, the degraded mode and the motion
        gate, and the gear stays until that fault itself clears."""
        sensor = (2, 4, 3, 0xFF)
        self.c.raise_fault(*sensor)
        self.assertEqual(self.ctl.result(self.shift(1)),
                         (A.BLOCKED, A.R_FAULT))
        self.c.impact()
        self.assertEqual(len(self.c.faults), 2)
        self.ctl.send({"opcode": A.OP_GC_RECOVER})
        self.assertFalse(self.c.position_lost)
        self.assertEqual(self.c.faults, [sensor])
        self.assertEqual(self.c.mode, A.MODE_DEGRADED)
        n = self.shift(1, 2)
        self.c.advance(500)
        self.assertEqual(self.ctl.result(n), (A.BLOCKED, A.R_FAULT))
        self.assertEqual(self.c.gear, 4)
        self.assertTrue(self.c.clear_fault(sensor))
        n = self.shift(1, 3)
        self.c.advance(500)
        self.assertEqual(self.ctl.result(n)[0], A.COMPLETED)
        self.assertEqual(self.c.gear, 5)

    # Phase 4 model fixes (shifting 5.2, 5.4, 5.5, section 6)

    def test_impact_during_a_shift_counts_a_failed_shift(self):
        self.shift(1)
        self.c.impact()
        self.assertEqual(A.decode_page(A.KIND_GEAR_CHANGER,
                                       self.c.kind_page(2))["failed"], 1)

    def test_page2_trim_without_trim_is_0x82(self):
        """5.2 byte 2: 0x82, not supported, on a gear changer with no trim
        (it read 0)."""
        self.assertEqual(self.c.kind_page(2)[2], 0x82)
        c = make("gear_changer", gear_count=2, trim_steps=3, gc_type=A.GC_FRONT)
        self.assertEqual(c.kind_page(2)[2], 0x00)

    def test_page2_counters_restart_with_a_new_session(self):
        self.c.gear = 10
        self.c.refused[1] = 3
        self.c.failed_count = 2
        self.c.decision_reason = 3
        self.c.power_loss(0)
        f = A.decode_page(A.KIND_GEAR_CHANGER, self.c.kind_page(2))
        self.assertEqual((f["refused_harder"], f["failed"],
                          f["automatic_seen"]), (0, 0, 0))

    def test_reason_travels_in_a_kind_body(self):
        body = A.encode_control_point(A.KIND_GEAR_CHANGER, {
            "opcode": A.OP_GC_SHIFT, "request_sequence": 1, "n": 1,
            "reason": A.CR_FORWARDED << 4})
        self.assertEqual(body, bytes([0x10, 1, 1, 0x40]))
        f = A.decode_control_point(A.KIND_GEAR_CHANGER, body + b"\xFF" * 4,
                                   radiant=True)
        self.assertEqual(f["reason"], 0x40)

    def test_trim_parameter_is_the_trim(self):
        c = make("gear_changer", gear_count=2, trim_steps=3, gc_type=A.GC_FRONT)
        c.confirm_stationary()
        ctl = radiant(c)
        set18 = {"opcode": A.OP_SET_PARAMETER, "parameter": 18,
                 "value_length": 1}
        self.assertEqual(run(c, ctl, dict(set18, value=4)),
                         (A.REJECTED, A.R_OUT_OF_RANGE))
        self.assertEqual(run(c, ctl, dict(set18, value=2))[0], A.COMPLETED)
        self.assertEqual(c.trim, 2)
        ctl.send({"opcode": A.OP_GC_TRIM, "request_sequence": 1, "n": -1})
        self.assertEqual(c.params[18], 1)
        self.c.confirm_stationary()
        self.assertEqual(run(self.c, self.ctl, dict(set18, value=1)),
                         (A.REJECTED, A.R_NOT_SUPPORTED))

    def test_low_battery_parameter(self):
        self.c.confirm_stationary()
        app = radiant(self.c, key=bytes(range(16, 32)), window=A.WINDOW_APP)
        self.assertEqual(run(self.c, app, {
            "opcode": A.OP_SET_PARAMETER, "parameter": 26, "value": 30,
            "value_length": 1})[0], A.COMPLETED)
        # owner rulings 44 and 45: 25 % is low, a warning; critical is
        # 30 / 2 = 15 %, following parameter 26
        self.c.set_battery(25)
        self.assertEqual(self.ctl.result(self.shift(1))[0], A.EXECUTING)
        self.c.advance(500)
        self.c.set_battery(14)
        self.assertEqual(self.ctl.result(self.shift(1)),
                         (A.BLOCKED, A.R_BATTERY))

    # Phase 4 C port review (shifting 3.1, 3.6, 3.7, 3.9, 5.2)

    def test_set_gear_after_stop_is_not_cancelled_by_it(self):
        """STOP ends the move in progress; a SET_GEAR after it supersedes
        that move and runs to its gear (it used to end at the next gear,
        cancelled by the earlier STOP)."""
        self.ctl.send({"opcode": A.OP_GC_SET_GEAR, "gear": 6})
        self.c.advance(30)
        self.ctl.send({"opcode": A.OP_STOP})
        n = self.ctl.send({"opcode": A.OP_GC_SET_GEAR, "gear": 9})
        self.c.advance(1000)
        self.assertEqual(self.ctl.result(n)[0], A.COMPLETED)
        self.assertEqual(self.c.gear, 9)

    def test_lost_position_reads_0xfe(self):
        self.c.impact()
        self.assertEqual(self.c.kind_page(1)[2], 0xFE)

    def test_unconfigured_toggle_and_goto_are_blocked(self):
        c = make("gear_changer")
        ctl = radiant(c)
        self.assertEqual(run(c, ctl, {"opcode": A.OP_GC_TOGGLE,
                                      "request_sequence": 1}),
                         (A.BLOCKED, A.R_NOT_CONFIGURED))

    def test_a_rear_that_lost_its_gear_trims_neutral(self):
        c = make("gear_changer", gear_count=2, trim_steps=3, gc_type=A.GC_FRONT)
        c.hear_member(bytes([1, 0, 0xFE, 0xFF, 12, 0, 0, 0xFF]))
        self.assertIsNone(c.front_trim())
        c.hear_member(bytes([1, 0, 7, 0xFF, 12, 0, 0, 0xFF]))
        self.assertEqual(c.front_trim(), 7)

    def test_a_forward_is_asked_again_once(self):
        class Member:
            asked = 0

            def result(self, handle):
                return None

            def retransmit(self, handle):
                Member.asked += 1
                return True
        c = self.c
        proc = type("P", (), {})()
        c.forwards.append([proc, Member(), 1, c.now])
        c._set = lambda *a, **k: None
        c.advance(1500)
        self.assertEqual(Member.asked, 1)

    def test_a_step_after_stop_follows_the_stopped_move(self):
        """3.9: STOP ends the move at the next gear and what waits; a step
        that comes after it adds to that gear and runs once the move ends
        (it used to wait forever, with no target)."""
        self.ctl.send({"opcode": A.OP_GC_SET_GEAR, "gear": 8})
        self.c.advance(30)
        self.ctl.send({"opcode": A.OP_STOP})
        self.assertEqual(self.c.target, 5)
        late = self.shift(1, 2)
        self.assertEqual(self.ctl.result(late), (A.ACCEPTED, A.R_NONE))
        self.c.advance(500)
        self.assertEqual(self.ctl.result(late)[0], A.COMPLETED)
        self.assertEqual(self.c.gear, 6)
        self.assertIsNone(self.c.target)


class StrengthTests(unittest.TestCase):
    def setUp(self):
        self.c = make("strength")
        self.app = ble(self.c)

    def test_start_and_end_set(self):
        self.app.send({"opcode": A.OP_STRENGTH_START_SET, "target_reps": 5})
        self.app.send({"opcode": A.OP_STRENGTH_START_SET, "target_reps": 5})
        self.assertEqual(self.app.result(A.OP_STRENGTH_START_SET),
                         (A.BLOCKED, A.R_SET_IN_PROGRESS))
        self.app.send({"opcode": A.OP_STRENGTH_END_SET})
        self.app.send({"opcode": A.OP_STRENGTH_END_SET})
        self.assertEqual(self.app.result(A.OP_STRENGTH_END_SET),
                         (A.COMPLETED, A.BASIS_ALREADY))

    def test_schedule_keeps_page1_close(self):
        c = make("strength")
        pages = []
        for i in range(300):
            if i % 8 == 3:
                c.attempt()
            pages.append(c.radiant_message().packets[0])
        gap = 0
        for p in pages:
            gap = 0 if p[0] == 1 else gap + 1
            self.assertLessEqual(gap, 2)

    def test_rest_timeout_closes(self):
        c = self.c
        c.attempt()
        c.advance(31000, step=500)
        self.assertIsNone(c.current)


class StrengthSpecRuleTests(unittest.TestCase):
    """The rules of docs/radiant-strength.md the Phase 4 C port found the
    model short of; each case is one rule."""

    def _bits(self, *bits):
        out = A.FB_PARAMETERS | A.FB_HISTORY | (1 << 23) | (1 << 28)
        for b in bits:
            out |= 1 << b
        return out

    def test_unsupported_detail_fields_are_0xfffd(self):
        c = make("strength", features=self._bits(16, 17, 29))
        aid = c.attempt(mcv=500, peak_velocity=900, rom=600, mpv=450)
        a = c.attempts[-1]
        self.assertEqual(aid, 0)
        page3 = c._detail(a, 3)
        self.assertEqual(page3[6:8], b"\xFD\xFF")      # MPV needs bit 21
        self.assertEqual(c.detail_pages(), [3, 4])

    def test_record_load_total_sentinels_refused(self):
        import types
        c = make("strength", features=self._bits(24))
        for total, ok in ((0xFFFC, True), (0xFFFD, False), (0xFFFE, False),
                          (0xFFFF, True)):
            proc = types.SimpleNamespace(
                opcode=A.OP_STRENGTH_RECORD_LOAD,
                fields={"total": total, "left": 0xFFFD,
                        "first_attempt_id": 0})
            r = c.validate_kind(proc)
            self.assertEqual(r is None or r[0] != A.REJECTED, ok, hex(total))

    def test_page7_with_bit_20_or_21(self):
        self.assertIn(7, make("strength", features=self._bits(20))
                      .detail_pages())
        self.assertIn(7, make("strength", features=self._bits(21))
                      .detail_pages())
        self.assertNotIn(7, make("strength", features=self._bits(16))
                         .detail_pages())

    def test_page6_unknown_load_and_one_sided_left(self):
        c = make("strength", features=self._bits(24))
        c.attempt()
        self.assertEqual(c._detail(c.attempts[-1], 6)[2:8],
                         bytes.fromhex("FFFFFDFFFFFF"))

    def test_page12_load_and_13_with_bit_16(self):
        c = make("strength", features=self._bits(16, 24))
        c.attempt(mcv=500, load_concentric=1600)
        c.attempt(mcv=600, load_concentric=1800, counted=False)
        c.end_set(A.SET_END_LOCAL)
        s = c.sets[-1]
        self.assertEqual(c._set_extra_pages(s), [12, 13])
        self.assertEqual(c._set_page(s, 12)[6:8], (1600).to_bytes(2, "little"))
        self.assertEqual(c._set_extra_pages(dict(s, exercise=None)), [12, 13])
        plain = make("strength", features=self._bits())
        plain.attempt()
        plain.end_set(A.SET_END_LOCAL)
        self.assertEqual(plain._set_extra_pages(plain.sets[-1]), [])

    def test_load_varied_sets_bit_6(self):
        c = make("strength", features=self._bits(24))
        c.attempt(load_concentric=1600)
        c.attempt(load_concentric=1800)
        c.end_set(A.SET_END_LOCAL)
        self.assertEqual(c.sets[-1]["flags"] & 0x40, 0x40)

    def test_set_type_keeps_the_vref_bit(self):
        c = make("strength", features=self._bits(16), vl_first=True)
        app = ble(c)
        c.start_set()
        app.send({"opcode": A.OP_STRENGTH_SET_TYPE, "set_flags": 0x01})
        self.assertEqual(c.current["flags"], 0x21)

    def test_target_and_velocity_loss_stop_close_the_set(self):
        c = make("strength", features=self._bits(16))
        c.start_set(2)
        c.attempt()
        c.attempt()
        self.assertEqual(c.sets[-1]["end_reason"], A.SET_END_TARGET)
        c.params[18] = 20
        c.attempt(mcv=1000)
        c.attempt(mcv=700)
        self.assertEqual(c.sets[-1]["end_reason"], A.SET_END_VL_STOP)

    def test_end_set_finalizes_an_attempt_in_progress(self):
        c = make("strength", features=self._bits(16))
        c.attempt()
        c.begin_attempt()
        c.end_set(A.SET_END_COMMAND)
        a = c.attempts[-1]
        self.assertEqual((a["partial"], a["not_counted"], a["mcv"]),
                         (1, 1, 0xFFFE))
        self.assertEqual(c.sets[-1]["reps"], 1)

    def test_hold_mcv_is_not_available(self):
        c = make("strength", features=self._bits(18))
        c.attempt(hold=True)
        self.assertEqual(c.attempts[-1]["mcv"], 0xFFFE)

    def test_duration_excludes_the_rest_timeout_and_rest_follows(self):
        c = make("strength")
        c.attempt()
        c.advance(2000)
        c.attempt()
        c.advance(31000, step=500)
        s = c.sets[-1]
        self.assertEqual(s["end_reason"], A.SET_END_REST_TIMEOUT)
        self.assertEqual(s["duration"], 2000)
        c.advance(4000)
        c.start_set()
        self.assertEqual(c.current["rest_s"], 35)

    def test_declarations(self):
        c = make("strength", features=self._bits(16), max_rate=90,
                 declarations={16: {"method": 1, "mount": 1, "axis": 1,
                                    "power_basis": 2}, 20: {}, 21: {}})
        decl = dict(c.kind_declarations())
        self.assertEqual(sorted(decl), [16, 20, 21, 23])
        self.assertEqual(decl[21], {"start_threshold": 100, "pause_ms": 200,
                                    "partial_rom_pct": 80})
        self.assertEqual(decl[23]["max_rate"], 90)
        no16 = make("strength", declarations={20: {}})
        self.assertEqual([d for d, _ in no16.kind_declarations()], [23])

    def test_trimmed_attempts_are_not_resent(self):
        c = make("strength", stored_sets=8, stored_attempts=2)
        for _ in range(3):
            c.attempt()
        c.end_set(A.SET_END_LOCAL)
        self.assertEqual([a["attempt_id"] for a in c._stored_of(c.sets[-1])],
                         [1, 2])

    def test_live_record_on_page_8(self):
        c = make("strength", features=self._bits(22))
        c.live_record(19, 640)
        seen = [c.radiant_message().packets[0] for _ in range(6)]
        self.assertIn(8, [p[0] for p in seen])


class MoreKindTests(unittest.TestCase):
    def test_tire_order_of_checks(self):
        c = make("tire", pressure=3000)
        ctl = radiant(c)
        setp = lambda t: run(c, ctl, {"opcode": A.OP_TIRE_SET_PRESSURE,
                                      "target": t})
        self.assertEqual(setp(3500), (A.BLOCKED, A.R_NOT_CONFIGURED))
        c.params[16], c.params[17] = 1500, 5000
        self.assertEqual(setp(6000), (A.REJECTED, A.R_OUT_OF_RANGE))

    def test_fan_step_has_no_wrap(self):
        c = make("fan", steps=0, lowest=20)
        ctl = radiant(c)
        run(c, ctl, {"opcode": A.OP_STEP, "request_sequence": 1, "steps": 1})
        self.assertEqual(c.requested, 20)
        run(c, ctl, {"opcode": A.OP_STEP, "request_sequence": 2, "steps": -1})
        self.assertEqual(c.requested, 0)

    def test_fan_stop(self):
        c = make("fan", steps=3)
        ctl = radiant(c)
        run(c, ctl, {"opcode": A.OP_MOVE_TO, "target": 100})
        run(c, ctl, {"opcode": A.OP_STOP})
        self.assertEqual(c.requested, 0)

    def test_gear_changer_busy_bound(self):
        c = make("gear_changer", gear_count=11, gear=4)
        ctl = radiant(c)
        ns = [ctl.send({"opcode": A.OP_GC_SHIFT, "request_sequence": i + 1,
                        "n": 1}) for i in range(6)]
        self.assertIn((A.BLOCKED, A.R_BUSY), [ctl.result(n) for n in ns])
        self.assertTrue(events(c, A.EV_GC_BUSY))

    def test_dropper_momentary_needs_keepalives(self):
        c = make("dropper")
        ctl = radiant(c)
        n = ctl.send({"opcode": A.OP_DROPPER_RELEASE, "release_kind": 1,
                      "argument": 0xFFFF})
        for _ in range(3):
            c.advance(100)
            ctl.send({"opcode": A.OP_KEEP_ALIVE, "procedure": n & 0xFFFF})
        self.assertIsNotNone(c.release_proc)
        c.advance(500)
        self.assertEqual(release_cause(c), A.END_KEEPALIVE_LOST)

    def test_strength_refusals(self):
        c = make("strength")
        app = ble(c)
        app.send({"opcode": A.OP_STRENGTH_SET_TYPE, "set_flags": 0x20})
        self.assertEqual(app.result(A.OP_STRENGTH_SET_TYPE)[0], A.REJECTED)


# --------------------------------------------------------------------------
# Section 28: pairing on RadiANT and page 1 X_AUTH (tools/ant_section28.py)
# --------------------------------------------------------------------------

S28 = A.section28()


class Section28FrameTests(unittest.TestCase):
    def test_selectors(self):
        pub = bytes(range(32))
        kinds = [A.decode_pairing_frame(A.encode_key_frame(60, 3, pub))["frame"],
                 A.decode_pairing_frame(A.encode_key_frame(61, 0, pub))["frame"],
                 A.decode_pairing_frame(A.encode_root_frame(4, bytes(30)))["frame"],
                 A.decode_pairing_frame(A.encode_pairing_result(0, 1, 5))["frame"]]
        self.assertEqual(kinds, ["key", "key", "root", "result"])
        self.assertEqual(A.encode_root_frame(4, bytes(30))[1], 0x44)
        with self.assertRaises(ValueError):
            A.encode_key_frame(60, 0, pub)
        with self.assertRaises(ValueError):
            A.encode_key_frame(61, 6, pub)
        with self.assertRaises(ValueError):
            A.encode_root_frame(5, bytes(30))

    def test_bad_key_set_check(self):
        pub = bytes(range(32))
        asm = A.KeySetAssembler(61)
        frames = [bytearray(A.encode_key_frame(61, i, pub)) for i in range(6)]
        frames[5][7] ^= 1
        got = [asm.feed(bytes(f)) for f in frames]
        self.assertIs(got[-1], False)

    def test_subpage3_layout(self):
        fields = {"subpage": 3, "generation": 5, "key_epoch": 7,
                  "message_index": 70000}
        data = A.encode_page(0, fields, page=49)
        self.assertEqual(data.hex(), "3103050700701101")
        got = A.decode_page(0, data)
        self.assertEqual({k: got[k] for k in fields}, fields)

    def test_root_set_binds_its_request_control(self):
        root_set = S28.bcast_wrap(KEY1, 70, 0x1234, KEY2, 4, 99, 1000, 2)
        self.assertEqual(len(root_set), 30)
        self.assertEqual(S28.bcast_unwrap(KEY1, 0x1234, root_set, 99, 1000, 2),
                         (KEY2, 70, 4))
        for args in ((98, 1000, 2), (99, 1001, 2), (99, 1000, 3)):
            self.assertIsNone(S28.bcast_unwrap(KEY1, 0x1234, root_set, *args))
        forged = bytearray(root_set)
        forged[24] ^= 1                                  # G on the air
        self.assertIsNone(S28.bcast_unwrap(KEY1, 0x1234, bytes(forged), 99,
                                           1000, 2))
        forged = bytearray(root_set)
        forged[28] = 2                                   # W on the air
        self.assertIsNone(S28.bcast_unwrap(KEY1, 0x1234, bytes(forged), 99,
                                           1000, 2))

    def test_beacon_from_state(self):
        c = make("gear_changer", table_size=4, gear_count=11)
        c.open_window(A.WINDOW_REMOTE)
        d = A.decode_pairing_frame(c.pairing_beacon())
        self.assertEqual((d["kind"], d["window"], d["room"], d["x_auth"]),
                         (A.KIND_GEAR_CHANGER, A.WINDOW_REMOTE, 3, 0))


def step(c):
    """One message, then the clock moves one observer period."""
    tx = c.radiant_message()
    c.clock.advance(c.observer_period_ms())
    return tx


def request_control(c, pairer, ctl, fields=REQUEST):
    pairer.request_sent(c.session_id, ctl.counter)
    n = ctl.send(fields)
    return ctl.results[n]


def pair_over_air(c, pairer, others=(), confirm=True, limit=600):
    """Run a window: the pairer hears every message and answers page 61 in
    the reply slots (so do `others`); at its result it sends Request
    Control on the slot. Returns (state, controller)."""
    pairer.candidate(c.devnum)
    for p in others:
        p.candidate(c.devnum)
    ctl = None
    for _ in range(limit):
        tx = step(c)
        for p in (pairer,) + tuple(others):
            p.hear(c.devnum, tx.packets[0])
            frame = p.next_reply()
            if frame is not None:
                c.radiant_receive(frame)
                p.acked(True)
            p.tick()
        if pairer.state == "confirming" and confirm and ctl is None:
            ctl = A.RadiantController(pairer.k_slot, pairer.slot, c.device_type,
                                      c.devnum, c.clock, component=c)
            result = request_control(c, pairer, ctl)
            if result is not None:              # a verified tagged answer
                pairer.answered(result[0] == A.COMPLETED)
        if pairer.state in ("failed", "table full"):
            break
        if pairer.state == "confirming" and not confirm:
            break
        if pairer.state == "joined" and (not pairer.x_auth or pairer.k_bcast):
            break
    return pairer.state, ctl


class PairingTests(unittest.TestCase):
    def test_page60_takes_the_even_messages(self):
        c = make("fan")
        for _ in range(3):
            step(c)
        c.open_window(A.WINDOW_REMOTE)
        pages = [step(c).packets[0] for _ in range(17)]
        self.assertEqual(pages[0][0], 48)                # first: page 48
        p60 = [p for p in pages[1:] if p[0] == 60]
        self.assertEqual([p[1] for p in p60],
                         [0x06, 0x16, 0x26, 0x36, 0x06, 0x46, 0x56, 0x66])
        self.assertTrue(all(p[0] == 1 for p in pages[1::2]))

    def test_joins_after_key_confirmation(self):
        c = make("gear_changer", gear_count=11)
        c.open_window(A.WINDOW_REMOTE)
        p = S28.RadiantPairer(c.clock, A.WINDOW_REMOTE, kind=A.KIND_GEAR_CHANGER)
        state, ctl = pair_over_air(c, p)
        self.assertEqual(state, "joined")
        slot = c.slots[p.slot]
        self.assertEqual((slot.role, slot.pending), (A.ROLE_RIDER, False))
        self.assertEqual(c.pair_counts["completed"], 1)
        self.assertEqual(run(c, ctl, {"opcode": A.OP_GC_SHIFT,
                                      "request_sequence": 1, "n": 1})[0],
                         A.EXECUTING)

    def test_rejected_request_control_still_confirms(self):
        c = make("suspension")
        c.open_window(A.WINDOW_REMOTE)
        p = S28.RadiantPairer(c.clock)
        pair_over_air(c, p, confirm=False, limit=200)
        ctl = A.RadiantController(p.k_slot, p.slot, c.device_type, c.devnum,
                                  c.clock, component=c)
        got = request_control(c, p, ctl, dict(REQUEST, description_revision=3))
        self.assertEqual(got, (A.REJECTED, A.R_NOT_CONFIGURED))
        self.assertFalse(c.slots[p.slot].pending)
        for _ in range(60):
            step(c)
        self.assertIsNotNone(c.slots[p.slot])            # not freed

    def test_pending_slot_takes_request_control_only_then_is_freed(self):
        c = make("suspension", section28=S28.ComponentSection28(x_auth=True))
        c.open_window(A.WINDOW_REMOTE)
        p = S28.RadiantPairer(c.clock)
        pair_over_air(c, p, confirm=False, limit=200)
        self.assertEqual(p.state, "confirming")
        self.assertTrue(c.slots[p.slot].pending)
        ctl = A.RadiantController(p.k_slot, p.slot, c.device_type, c.devnum,
                                  c.clock, component=c)
        self.assertEqual(run(c, ctl, {"opcode": A.OP_SET_POSITION,
                                      "semantic": 2}),
                         (A.REJECTED, A.R_NOT_PERMITTED))
        self.assertEqual(c.s28.root_queue, [])            # no root to it
        gen = c.s28.generation
        for _ in range(60):
            step(c)
        self.assertIsNone(c.slots[p.slot])
        self.assertEqual(c.pair_counts["pending_freed"], 1)
        self.assertEqual(c.s28.generation, gen)           # not a removal
        p.tick()
        self.assertEqual(p.state, "failed")             # 9.5 s answer wait

    def test_two_controllers_fail_the_window(self):
        c = make("dropper")
        c.open_window(A.WINDOW_REMOTE)
        p1 = S28.RadiantPairer(c.clock, seed=1)
        p2 = S28.RadiantPairer(c.clock, seed=2)
        state, _ = pair_over_air(c, p1, others=(p2,))
        self.assertEqual(state, "failed")
        self.assertEqual(c.pair_counts["failed_two"], 1)
        self.assertEqual(c.used_slots(), [])

    def test_repeated_frame_is_not_a_second_sender(self):
        c = make("dropper")
        c.open_window(A.WINDOW_REMOTE)
        frame = A.encode_key_frame(61, 0, bytes(range(32)))
        c.radiant_receive(frame)
        c.radiant_receive(frame)
        self.assertEqual(c.pair_counts.get("failed_two", 0), 0)

    def test_partial_set_dropped_after_2_s(self):
        c = make("dropper")
        c.open_window(A.WINDOW_REMOTE)
        c.radiant_receive(A.encode_key_frame(61, 0, bytes(range(32))))
        c.advance(2100, step=50)
        self.assertEqual(c.s28.win["held"], {})
        c.radiant_receive(A.encode_key_frame(61, 0, bytes(range(1, 33))))
        self.assertEqual(c.pair_counts.get("failed_two", 0), 0)

    def test_small_order_key_is_refused(self):
        c = make("dropper")
        c.open_window(A.WINDOW_REMOTE)
        for i in range(6):
            c.radiant_receive(A.encode_key_frame(61, i, bytes(32)))
        c.advance(1100, step=50)
        self.assertEqual(c.s28.win["status"], A.PAIR_FAILED)
        self.assertEqual(c.used_slots(), [])

    def test_room_zero_is_table_full_with_no_exchange(self):
        c = make("suspension", table_size=1)
        radiant(c, KEY1)
        c.open_window(A.WINDOW_REMOTE)
        p = S28.RadiantPairer(c.clock)
        state, _ = pair_over_air(c, p)
        self.assertEqual(state, "table full")
        self.assertIsNone(p.k_slot)

    def test_no_window_excluded_after_2_5_s(self):
        c = make("suspension")
        p = S28.RadiantPairer(c.clock, A.WINDOW_REMOTE)
        p.candidate(c.devnum)
        t0 = c.clock.now
        for _ in range(30):
            if p.state != "matching":
                break
            p.hear(c.devnum, step(c).packets[0])
            p.tick()
        self.assertEqual(p.state, "searching")
        self.assertGreaterEqual(c.clock.now - t0, A.PAIR_CANDIDATE_WAIT_MS)
        self.assertLess(c.clock.now - t0, A.PAIR_CANDIDATE_WAIT_MS + 1000)
        self.assertFalse(p.candidate(c.devnum))

    def test_key_frames_keep_the_candidate(self):
        """Frame 0 lost for 8 s: the key frames say there is a window."""
        clock = A.FakeClock()
        p = S28.RadiantPairer(clock, A.WINDOW_REMOTE)
        p.candidate(5)
        for i in range(8):
            clock.now += 1000
            p.hear(5, A.encode_key_frame(60, 1 + i % 6, bytes(range(32))))
            p.tick()
            self.assertEqual(p.state, "matching")
        p.hear(5, A.encode_pairing_beacon(dict(
            kind=A.KIND_FAN, window=A.WINDOW_REMOTE, has_ble=0,
            position=0, room=2, remaining_s=50)))
        self.assertEqual(p.state, "sending")    # all six were heard already

    def test_key_frames_before_frame_0_count(self):
        """28.1.2: kept, but not those of a window before this one."""
        def run(remaining):
            clock = A.FakeClock()
            p = S28.RadiantPairer(clock, A.WINDOW_REMOTE)
            p.candidate(5)
            for i in range(1, 7):
                clock.now += 500
                p.hear(5, A.encode_key_frame(60, i, bytes(range(32))))
            clock.now += 500
            p.hear(5, A.encode_pairing_beacon(dict(
                kind=A.KIND_FAN, window=A.WINDOW_REMOTE, has_ble=0,
                position=0, room=2, remaining_s=remaining)))
            return p.state
        self.assertEqual(run(50), "sending")
        self.assertEqual(run(57), "sending")
        self.assertEqual(run(58), "keys")
        self.assertEqual(run(60), "keys")

    def test_key_frames_alone_are_left_after_10_s(self):
        clock = A.FakeClock()
        t0 = clock.now
        p = S28.RadiantPairer(clock, A.WINDOW_REMOTE)
        p.candidate(5)
        for _ in range(30):
            if p.state != "matching":
                break
            clock.now += 500
            p.hear(5, A.encode_key_frame(60, 1, bytes(range(32))))
            p.tick()
        self.assertEqual(clock.now - t0, A.PAIR_CANDIDATE_MAX_MS)
        self.assertFalse(p.candidate(5))

    def test_wrong_window_excluded_at_once(self):
        c = make("suspension")
        c.open_window(A.WINDOW_APP)
        p = S28.RadiantPairer(c.clock, A.WINDOW_REMOTE)
        p.candidate(c.devnum)
        for _ in range(12):
            page = step(c).packets[0]
            p.hear(c.devnum, page)
            if page[0] == A.PAGE_PAIRING:
                break
        self.assertEqual(page[:2], bytes([A.PAGE_PAIRING, 0x06]))
        self.assertEqual(p.state, "searching")
        self.assertIn(c.devnum, p.exclude)
        self.assertFalse(p.candidate(c.devnum))

    def test_key_id_mismatch_fails(self):
        clock = A.FakeClock()
        p = S28.RadiantPairer(clock)
        p.candidate(5)
        p.state, p.devnum, p.since = "result", 5, clock.now
        p.k_slot = KEY1
        p.hear(5, A.encode_pairing_result(A.PAIR_ACCEPTED, 1, 0xDEADBEEF))
        self.assertEqual(p.state, "failed")

    def test_incomplete_set_at_window_end_is_status_3(self):
        c = make("brake")
        c.open_window(A.WINDOW_REMOTE)
        for _ in range(int(A.WINDOW_MS / c.observer_period_ms()) + 2):
            if c.s28.win and c.s28.win["state"] == "taking":
                c.radiant_receive(A.encode_key_frame(61, 0, bytes(range(32))))
            step(c)
        self.assertEqual(c.s28.win["status"], A.PAIR_INCOMPLETE)

    def test_repairing_replaces_nothing(self):
        c = make("suspension")
        first = lever_like(c, KEY1)
        second = lever_like(c, KEY2)
        self.assertIsNotNone(c.slots[first.slot])
        self.assertIsNotNone(c.slots[second.slot])

    def test_page61_outside_a_window_is_counted(self):
        c = make("dropper")
        c.radiant_receive(A.encode_key_frame(61, 0, bytes(32)))
        self.assertEqual(c.pair_counts["ignored"], 1)

    def test_strength_pairs_too(self):
        c = make("strength")
        c.open_window(A.WINDOW_REMOTE)
        p = S28.RadiantPairer(c.clock, A.WINDOW_REMOTE)
        state, _ = pair_over_air(c, p)
        self.assertEqual(state, "joined")


def lever_like(c, key):
    """A RadiANT controller that describes itself with one identity."""
    ctl = radiant(c, key, request=False)
    ctl.send({"opcode": A.OP_DESCRIBE, "record": 0, "b1": 1, "b2": 2 | 1 << 2,
              "b3": 0, "b4": 1, "b5": 0, "b6": 1})
    ctl.send({"opcode": A.OP_DESCRIBE, "record": 1, "b1": 0, "b2": A.FN_HARDER,
              "b3": 0xFF, "b4": 0xFF, "b5": 0xFF, "b6": 0xFF})
    ctl.send({"opcode": A.OP_DESCRIBE, "record": 7, "b1": 0x11, "b2": 0x22,
              "b3": 0x33, "b4": 0x44, "b5": 0xFF, "b6": 0xFF})
    return ctl


def hear_step(c, r):
    """One message heard by receiver r at the time it was sent."""
    t = c.now
    page = step(c).packets[0]
    r.hear(page, t)
    return page


class Record7Tests(unittest.TestCase):
    def test_replaces_its_own_role_only(self):
        ident = {"opcode": A.OP_DESCRIBE, "record": 7, "b1": 0x11, "b2": 0x22,
                 "b3": 0x33, "b4": 0x44, "b5": 0xFF, "b6": 0xFF}
        c = make("tire")
        for address, window in (("C0FFEE000001", A.WINDOW_REMOTE),
                                ("C0FFEE000002", A.WINDOW_APP)):
            ble(c, address, window=window, request=False).send(dict(ident))
        self.assertEqual(sorted(s.role for s in c.used_slots()),
                         sorted((A.ROLE_RIDER, A.ROLE_CONFIG_APP)))
        ble(c, "C0FFEE000003", window=A.WINDOW_REMOTE, request=False).send(dict(ident))
        self.assertEqual(sorted(s.address.hex().upper() if isinstance(s.address, bytes)
                                else s.address for s in c.used_slots()),
                         ["C0FFEE000002", "C0FFEE000003"])

    def test_same_address_again_keeps_its_slot(self):
        ident = {"opcode": A.OP_DESCRIBE, "record": 7, "b1": 0x11, "b2": 0x22,
                 "b3": 0x33, "b4": 0x44, "b5": 0xFF, "b6": 0xFF}
        c = make("tire")
        for _ in range(3):
            ble(c, "C0FFEE000001", window=A.WINDOW_REMOTE, request=False).send(dict(ident))
            self.assertEqual([s.index for s in c.used_slots()], [0])


class XAuthTests(unittest.TestCase):
    def component(self, kind="tire", **kw):
        return make(kind, section28=S28.ComponentSection28(x_auth=True, **kw))

    def receiver(self, c, **kw):
        return S28.XAuthReceiver(c.s28.k_bcast, c.s28.generation, c.s28.w,
                                 c.devnum, c.observer_period_ms(), **kw)

    def test_off_by_default(self):
        c = make("tire")
        pages = [step(c).packets[0] for _ in range(300)]
        self.assertTrue(all(p[7] == 0xFF for p in pages if p[0] == 1))
        self.assertFalse([p for p in pages if p[0] == 49 and p[1] == 3])
        self.assertEqual(A.decode_page(c.kind, c.page49(1))["x_auth"], 0)

    def test_declared_and_anchored(self):
        c = self.component()
        first = step(c).packets[0]
        sub3 = step(c).packets[0]
        self.assertEqual((first[0], sub3[0], sub3[1]), (48, 49, 3))
        self.assertEqual(A.decode_page(c.kind, c.page49(1))["x_auth"], 1)
        page1 = next(p for p in (step(c).packets[0] for _ in range(8))
                     if p[0] == 1)
        self.assertEqual(page1[7], 0x00)                  # first window

    def test_subpage3_one_message_in_256(self):
        c = self.component()
        pages = [step(c).packets[0] for _ in range(1030)]
        sub3 = [i for i, p in enumerate(pages) if p[0] == 49 and p[1] == 3]
        self.assertEqual(len(sub3), 1 + 4)                # waking, then 4

    def test_page1_frozen_within_a_period(self):
        c = self.component("aero")
        a = c.page1()
        c.position = 80.0
        c.state_page_changed() if hasattr(c, "state_page_changed") else None
        self.assertEqual(c.page1(), a)
        c.clock.advance(c.observer_period_ms())
        self.assertNotEqual(c.page1()[:7], a[:7])

    def test_fail_closed(self):
        c = self.component()
        c.s28.flash_ok = False
        self.assertEqual(c.page1()[7], 0xFF)
        self.assertIsNone(c.s28.subpage3(c))
        ctl = radiant(c, KEY1)
        app = ble(c)
        app.send({"opcode": A.OP_REMOVE_CONTROLLER, "slot": ctl.slot})
        self.assertEqual(app.result(A.OP_REMOVE_CONTROLLER),
                         (A.FAILED, A.R_FAULT))
        self.assertIsNotNone(c.slots[ctl.slot])

    def test_listener_verifies_every_window_and_raises_its_floor(self):
        c = self.component()
        r = self.receiver(c)
        for _ in range(800):
            hear_step(c, r)
        self.assertGreater(len(r.verdicts), 50)
        self.assertTrue(all(ok for _e, _s, ok in r.verdicts))
        self.assertIsNotNone(r.floor)

    def test_routine_pages_go_in_whole_windows(self):
        c = self.component("aero")
        urgent = (33, 34, 48, 60)
        for _ in range(800):
            m = c.s28.message_index(c)
            page = step(c).packets[0]
            if page[0] != 1 and page[0] not in urgent and \
                    not (page[0] == 49 and page[1] == 3):
                self.assertEqual((m // 4) % S28.ROUTINE_EVERY,
                                 S28.ROUTINE_EVERY - 1, page.hex())

    def test_wrong_root_never_verifies(self):
        c = self.component()
        r = S28.XAuthReceiver(KEY3, c.s28.generation, 4, c.devnum,
                              c.observer_period_ms())
        for _ in range(300):
            hear_step(c, r)
        self.assertTrue(r.verdicts)
        self.assertFalse(any(ok for _e, _s, ok in r.verdicts))

    def test_replay_below_the_floor(self):
        c = self.component()
        r = self.receiver(c)
        recorded = []
        for _ in range(400):
            recorded.append(hear_step(c, r))
        floor = r.floor
        self.assertIsNotNone(floor)
        later = c.now + (S28.ANCHOR_LIFE_PERIODS + 1) * c.observer_period_ms()
        old3 = next(p for p in recorded if p[0] == 49 and p[1] == 3)
        r.hear(recorded[0], later)                       # anchor dropped
        self.assertIsNone(r.anchor)
        r.hear(old3, later)
        self.assertEqual(r.tentatives, [])               # below the floor
        before = len([v for v in r.verdicts if v[2]])
        for i, p in enumerate(recorded[:200]):
            r.hear(p, later + i * c.observer_period_ms())
        self.assertEqual(len([v for v in r.verdicts if v[2]]), before)
        self.assertEqual(r.floor, floor)

    def test_floor_needs_two_windows_in_a_row(self):
        c = self.component()
        r = self.receiver(c)
        while not r.verdicts:
            hear_step(c, r)
        self.assertIsNone(r.floor)                       # one is not enough
        while len([v for v in r.verdicts if v[2]]) < 2:
            hear_step(c, r)
        self.assertIsNotNone(r.floor)

    def test_slot_holder_anchors_only_from_a_tagged_subpage3(self):
        c = self.component()
        r = self.receiver(c, slot_holder=True)
        for _ in range(200):
            hear_step(c, r)
        self.assertEqual((r.anchor, r.tentatives, r.verdicts), (None, [], []))
        asked = c.now
        r.hear_tagged_subpage3(c.page49(3), c.now, asked)
        self.assertIsNotNone(r.anchor)
        for _ in range(200):
            hear_step(c, r)
        self.assertTrue(r.verdicts and all(ok for _e, _s, ok in r.verdicts))

    def test_new_session_new_epoch(self):
        c = self.component()
        e = c.s28.epoch
        c.wake(retained=False)
        self.assertEqual(c.s28.epoch, e + 1)
        self.assertEqual(c.s28.message_index(c), 0)

    def test_root_set_after_confirmation_and_rotation_on_removal(self):
        c = self.component("gear_changer")
        c.gear_count = 11
        c.open_window(A.WINDOW_REMOTE)
        p = S28.RadiantPairer(c.clock)
        state, ctl = pair_over_air(c, p, limit=1200)
        self.assertEqual(state, "joined")
        self.assertEqual((p.k_bcast, p.generation, p.w),
                         (c.s28.k_bcast, c.s28.generation, c.s28.w))
        old_root, old_gen = c.s28.k_bcast, c.s28.generation
        r = S28.XAuthReceiver(old_root, old_gen, 4, c.devnum,
                              c.observer_period_ms())
        for _ in range(600):
            hear_step(c, r)
        self.assertTrue(any(ok for _e, _s, ok in r.verdicts))
        n_before = len(r.verdicts)
        self.assertEqual(run(c, ctl, {"opcode": A.OP_REMOVE_CONTROLLER,
                                      "slot": p.slot})[0], A.COMPLETED)
        self.assertEqual(c.s28.generation, old_gen + 1)  # its own slot
        self.assertNotEqual(c.s28.k_bcast, old_root)
        for _ in range(1200):
            hear_step(c, r)
        self.assertTrue(r.suspended)
        self.assertFalse(any(ok for _e, _s, ok in r.verdicts[n_before:]))

    def test_any_removal_rotates_but_open_slots_do_not(self):
        c = self.component("fan", )
        ctl = radiant(c, KEY1)                           # never sent a root
        gen = c.s28.generation
        c._remove_slot(ctl.slot)
        self.assertEqual(c.s28.generation, gen + 1)
        c2 = make("fan", policy=A.POLICY_OPEN, open_role=A.ROLE_HEAD_UNIT,
                  section28=S28.ComponentSection28(x_auth=True))
        index = c2.pair_radiant(KEY2, route=A.ROUTE_OPEN)
        gen = c2.s28.generation
        c2._remove_slot(index)
        self.assertEqual(c2.s28.generation, gen)

    def test_no_root_to_an_open_slot(self):
        c = make("fan", policy=A.POLICY_OPEN, open_role=A.ROLE_HEAD_UNIT,
                 section28=S28.ComponentSection28(x_auth=True))
        index = c.pair_radiant(A.k_open() if hasattr(A, "k_open") else KEY2,
                               route=A.ROUTE_OPEN)
        slot = c.slots[index]
        ctl = A.RadiantController(slot.k_slot, index, c.device_type, c.devnum,
                                  c.clock, component=c)
        ctl.send(REQUEST)
        self.assertEqual(c.s28.root_queue, [])

    def test_stale_session_answers_limited(self):
        c = self.component("suspension")
        ctl = radiant(c)
        before = len(c.status_q)
        good = ctl.session_id
        ctl.session_id ^= 0xFF
        c.radiant_receive(ctl.command({"opcode": A.OP_STOP}))
        # the answer is held for its own clear window, not queued
        self.assertIsNotNone(c._stale)
        held = dict(c._stale)
        for _ in range(2):
            c.radiant_receive(ctl.command({"opcode": A.OP_STOP}))
        ctl.session_id = good
        self.assertEqual(len(c.status_q), before)
        self.assertEqual(c._stale, held, "one window for the three")


class Phase2bClarificationTests(unittest.TestCase):
    """The model clarifications the Phase 2b traces needed."""

    def req(self, page, d1=0xFF, d2=0xFF):
        return {"page": page, "descriptor_1": d1, "descriptor_2": d2}

    def test_clear_fault_removes_one_and_keeps_the_order(self):
        c = make("tire")
        c.raise_fault(severity=1, part=3, failure=3, degraded=False)
        c.raise_fault(severity=2, part=2, failure=2)
        self.assertEqual(c.mode, A.MODE_DEGRADED)
        recs = list(c.faults)
        self.assertTrue(c.clear_fault(recs[0]))
        self.assertEqual(c.faults, recs[1:])
        self.assertFalse(c.clear_fault(recs[0]))
        self.assertTrue(c.clear_fault(recs[1]))
        self.assertEqual(c.mode, A.MODE_MANUAL)
        self.assertEqual(len(events(c, A.EV_FAULT_CLEARED)), 2)

    def test_page57_entry_selector(self):
        c = make("aero", discrete=[(4, 0), (3, 100)])
        got = c.requested_pages(self.req(57, 19, 1))
        self.assertEqual([(p[1], p[2]) for p in got], [(19, 1)])
        self.assertEqual(len(c.requested_pages(self.req(57, 19))), 2)

    def test_no_page82_on_mains(self):
        self.assertIsNone(make("fan", battery=None).requested_pages(
            self.req(82)))

    def test_tire_reservoir_page_and_expired_target(self):
        c = make("tire", source=A.SRC_RESERVOIR)
        self.assertIn(4, [c.kind_rotation(n) for n in range(16)])
        self.assertEqual(c.kind_page(4)[0], 4)
        w = make("tire", source=A.SRC_WHEEL_PUMP, deflate=False,
                 min_wheel_speed=30, pressure=2500.0)
        w.params.update({16: 1500, 17: 6000})
        ctl = radiant(w)
        self.assertEqual(run(w, ctl, {"opcode": A.OP_TIRE_SET_PRESSURE,
                                      "target": 3000}),
                         (A.PENDING, A.R_WAIT_WHEEL_SPEED))
        w.advance(1100)
        self.assertEqual(ctl.result(ctl.counter - 1)[0], A.EXPIRED)
        self.assertIsNone(w.target)              # not 3000: nothing pursues it

    def test_brake_engagement_sensor_fault(self):
        c = make("brake", engagement_source=1)
        c.engagement_sensor(False)
        self.assertIn((1, 4, 3, 0xFF), c.faults)
        c.engagement_sensor(True)
        self.assertNotIn((1, 4, 3, 0xFF), c.faults)

    def test_gear_table_declaration(self):
        c = make("gear_changer", gear_count=3,
                 gear_table=[(1, 500), (1, 600), (1, 700)])
        recs = [r for r in c.declarations() if r[1] == 18]
        self.assertEqual([r[2] for r in recs], [0, 1, 2])
        self.assertTrue(c.features & (1 << 16))

    def test_strength_detail_pages_follow_the_feature_bits(self):
        c = make("strength", features=0)
        self.assertEqual(c.detail_pages(), [])
        c.features = 1 << 17 | 1 << 29
        self.assertEqual(c.detail_pages(), [3, 4])

    def test_strength_discovery_is_due_not_lost(self):
        c = make("strength")
        last, gaps = None, []
        for i in range(640):
            if i % 4 == 0:
                c.attempt(mcv=500)
            page = c.radiant_message().packets[0]
            c.clock.advance(A.period_ms(4096))
            if page[0] in (48, 49, 57):
                if last is not None:
                    gaps.append(i - last)
                last = i
        self.assertLessEqual(max(gaps), 65)
        self.assertGreaterEqual(len(gaps), 8)

    def test_dropper_hold_logs_cause_command(self):
        self.assertEqual(A.END_COMMAND, 0)       # not strength's set-end 1
        c = make("dropper")
        ctl = radiant(c)
        run(c, ctl, {"opcode": A.OP_DROPPER_RELEASE,
                     "release_kind": A.REL_LATCHED, "argument": 0xFFFF})
        run(c, ctl, {"opcode": A.OP_HOLD})
        self.assertEqual(events(c, A.EV_RELEASE_ENDED)[-1][5], 0)

    def test_a_chord_entry_keeps_the_press_default(self):
        c = make("gear_changer", gear_count=11, gear=4)
        c.confirm_stationary()
        ctl = lever(c)
        c.input_map[0] = bytes([ctl.slot | A.PAT_CHORD << 6, 0, 0xF1,
                                A.A_GOTO, 0])
        press(ctl, 0, A.ACT_PRESSED, 1)
        c.advance(100)                           # past the 60 ms window
        press(ctl, 0, A.ACT_RELEASED, 1)
        c.advance(300)
        self.assertEqual(c.gear, 5)              # harder, as by default


class AntPagesWrapperTests(unittest.TestCase):
    def test_kinds_agree_with_ant_component(self):
        pages = _load("ant_pages")
        for name, (kind, device_type, period) in pages.ECOMP_KINDS.items():
            self.assertEqual(A.KIND_BY_NAME[name], kind)
            self.assertEqual(A.DEVICE_TYPES[kind], device_type)
            self.assertEqual(A.CHANNEL_PERIODS[kind], period)
        self.assertEqual(pages.ECOMP_KINDS["fan"][1:],
                         (pages.FAN_DEVICE_TYPE, pages.FAN_PERIOD))

    def test_kind_lookup(self):
        pages = _load("ant_pages")
        self.assertEqual([pages.ecomp_kind(k) for k in ("tire", 0x65)], [5, 5])
        with self.assertRaises(KeyError):
            pages.ecomp_kind(0x78)


def _review_wheel():
    """A wheel-pump tire in Maintain with a 3500 hPa change waiting for
    wheel speed (review 1c41bae2, findings 10, 11, 13)."""
    c = make("tire", source=A.SRC_WHEEL_PUMP, min_wheel_speed=20)
    c.params.update({16: 1500, 17: 5000})
    app = ble(c)
    c.confirm_stationary()
    run(c, app, dict(opcode=A.OP_SET_MODE, mode=A.TIRE_MAINTAIN))
    run(c, app, dict(opcode=A.OP_TIRE_SET_PRESSURE, target=3500))
    return c


def _review_group():
    """A primary rear with a lever and a front member: the default chord
    entry of shifting 3.5 rule 5 (review 1c41bae2, finding 07)."""
    rear = make("gear_changer", primary=True, gear_count=11, gear=4)
    rider = lever(rear)
    front = make("gear_changer", gc_type=A.GC_FRONT, gear_count=2, gear=0)
    rear.attach_member(1, radiant(front, KEY2))
    return rear, rider, front


class Review1c41bae2Tests(unittest.TestCase):
    """Regressions for the findings of the 1c41bae2 review, by finding ID."""

    def test_f02_stale_resend_keeps_its_age(self):
        c = make("suspension")
        r = radiant(c)
        c.power_loss()
        r.send(dict(opcode=A.OP_STEP, request_sequence=2, steps=1), max_age_ms=10)
        c.advance(3000)
        r.send(REQUEST)
        for _ in range(150):
            tx = c.radiant_message()
            r.hear(tx)
            if tx.page == 48:
                break
        c.advance(200)
        self.assertEqual(c.setting, 0)

    def test_f03_session_command_checks_age(self):
        c = make("suspension")
        r = radiant(c)
        n = r.counter
        r.command(dict(opcode=A.OP_RELEASE_CONTROL), max_age_code=1)
        c.advance(500)
        r.retransmit(n)
        self.assertEqual(c.slots[r.slot].results[n].state, A.EXPIRED)
        self.assertTrue(c.slots[r.slot].session_active)

    def test_f10_expired_change_not_maintained(self):
        c = _review_wheel()
        original = c.motion
        c.advance(1100)
        self.assertEqual(original.state, A.EXPIRED)
        c.set_wheel_speed(30)
        c.advance(200)
        self.assertEqual(c.pressure, 3000)

    def test_f10_low_battery_blocks_top_up(self):
        c = _review_wheel()
        c.set_battery(2)
        c.measure(2900)
        c.set_wheel_speed(30)
        c.advance(200)
        self.assertEqual(c.pressure, 2900)

    def test_f11_invalid_measurement_blocks_start(self):
        c = _review_wheel()
        m = c.motion
        c.measure(valid=False)
        c.set_wheel_speed(30)
        c.advance(200)
        self.assertEqual(c.pressure, 3000)
        self.assertEqual((m.state, m.reason), (A.BLOCKED, A.R_MEASUREMENT_STALE))

    def test_f12_leak_threshold_units(self):
        c = make("tire")
        c.leak_rate = 2.0               # 120 hPa/min > 100 hPa/min default
        c.advance(2000)
        self.assertTrue(c.fault_bit)
        c = make("tire")
        c.leak_rate = 1.5               # 90 hPa/min
        c.advance(2000)
        self.assertFalse(c.fault_bit)

    def test_f13_tire_activity_pending(self):
        c = _review_wheel()
        self.assertEqual(A.decode_page(c.kind, c.page1())["activity"], 4)
        c.set_wheel_speed(30)
        c.advance(100)
        self.assertEqual(A.decode_page(c.kind, c.page1())["activity"], 1)

    def test_f13_static_verification_and_ages(self):
        c = make("tire", static_only=True, settle_ms=500)
        c.params.update({16: 1500, 17: 5000})
        run(c, radiant(c), dict(opcode=A.OP_TIRE_SET_PRESSURE, target=3500))
        c.advance(1500)
        p2 = A.decode_page(c.kind, c.kind_page(2))
        self.assertLessEqual(p2["verified"], 3000)
        self.assertEqual(p2["measurement_age"], 0)
        c.advance(25000)                # 3500 reached, settled
        p2 = A.decode_page(c.kind, c.kind_page(2))
        self.assertEqual(p2["verified"], 3500)
        c.measure()                     # a static reading, now
        c.advance(2000)
        p2 = A.decode_page(c.kind, c.kind_page(2))
        self.assertEqual(p2["measurement_age"], 8)     # 0.25 s units
        self.assertEqual(p2["verified_age"], 2)        # 1 s units

    def test_f15_fan_automatic_increase_on_low_battery(self):
        c = make("fan", battery=5)
        run(c, radiant(c), dict(opcode=A.OP_SET_MODE, mode=A.MODE_AUTOMATIC))
        self.assertFalse(c.automatic_change(80, A.DR_OTHER))
        c.advance(500)
        self.assertEqual(c.speed, 0)

    def test_f16_end_causes_per_profile(self):
        self.assertEqual((A.END_COMMAND, A.END_RELEASED_INPUT), (0, 1))
        self.assertEqual((A.SET_END_REST_TIMEOUT, A.SET_END_COMMAND,
                          A.SET_END_VL_STOP, A.SET_END_SESSION, A.SET_END_CAP,
                          A.SET_END_LOCAL), (0, 1, 3, 7, 8, 9))
        c = make("dropper")
        r = radiant(c)
        run(c, r, dict(opcode=A.OP_DROPPER_RELEASE, release_kind=A.REL_LATCHED,
                       argument=65535))
        c.advance(500)
        run(c, r, dict(opcode=A.OP_HOLD))
        self.assertEqual(events(c, A.EV_RELEASE_ENDED)[-1][5], 0)

    def test_f17_brake_peak_effort(self):
        c = make("brake")
        c.apply(True, 10)
        c.advance(100)
        c.apply(True, 75)
        c.apply(False, 0)
        self.assertEqual(events(c, A.EV_BRAKE_SUMMARY)[-1][6], 75)

    def test_f17_brake_summary_pages(self):
        c = make("brake")
        c.apply(True, 10)
        c.apply(False, 0)
        pages = [step(c) for _ in range(128)]
        self.assertTrue({3, 4, 5} <= {tx.page for tx in pages})
        p4 = next(tx for tx in pages if tx.page == 4)
        self.assertEqual(A.decode_page(c.kind, p4.packets[0])["peak_effort"], 10)

    def test_x4_position_declaration_scheme(self):
        """FC 2.12 common declaration 1: byte 2 the scheme, byte 3 the
        position in it; the beacon and the service data carry the same two
        bytes. A rear brake is scheme 1 (wheel), 2 centre rear."""
        c = make("brake", position=0x0201)
        rec = next(r for r in c.declarations() if r[1] == 1)
        self.assertEqual((rec[2], rec[3]), (1, 2))
        self.assertEqual(A.decode_adv_service_data(
            c.advertising())["position"], 0x0201)
        rec = next(r for r in make("fan").declarations() if r[1] == 1)
        self.assertEqual((rec[2], rec[3]), (0, 0), "unspecified: byte 3 is 0")

    def test_f29_aero_tire_mandatory_declarations(self):
        for kind in ("tire", "aero"):
            with self.subTest(kind=kind):
                ids = {p[1] for p in make(kind).declarations()}
                self.assertTrue({17, 18} <= ids, ids)

    def test_f01_mapped_input_ranks_as_sender(self):
        c = make("suspension")
        r, app = radiant(c), ble(c)
        c.confirm_stationary()
        c.mode = A.MODE_AUTOMATIC
        run(c, r, dict(opcode=A.OP_STEP, request_sequence=1, steps=1))
        direct = run(c, app, dict(opcode=A.OP_SET_POSITION, semantic=2))
        self.assertEqual(direct, (A.BLOCKED, A.R_OVERRIDDEN))
        mapped = run(c, app, dict(opcode=A.OP_INPUT, control_id=0,
                                  function=A.FN_INCREASE, action=A.ACT_PRESSED,
                                  press_id=1, press_age_10ms=0))
        self.assertEqual(mapped, (A.BLOCKED, A.R_OVERRIDDEN))
        c.advance(200)
        self.assertEqual(c.setting, 1)

    def test_f04_restart_drops_waiting_shifts(self):
        c = make("gear_changer", gear_count=11, gear=4)
        r = lever(c)
        for q in (1, 2):
            press(r, 0, A.ACT_PRESSED, q)
        c.power_loss()
        r.session_id = c.session_id
        r.send(REQUEST)
        press(r, 0, A.ACT_PRESSED, 1)
        c.advance(300)
        self.assertEqual(c.gear, 5)

    def test_f05_fault_ends_waiting_shifts(self):
        c = make("gear_changer", gear_count=11, gear=4)
        r = lever(c)
        for q in (1, 2):
            press(r, 0, A.ACT_PRESSED, q)
        waiting = list(c.waiting)
        c.raise_fault(severity=2)
        c.advance(300)
        self.assertLessEqual(c.gear, 5)
        self.assertEqual([(p.state, p.reason) for p in waiting],
                         [(A.BLOCKED, A.R_FAULT)])

    def test_f06_target_is_the_aggregate(self):
        c = make("gear_changer", gear_count=11, gear=4)
        r = lever(c)
        for q in (1, 2, 3):
            press(r, 0, A.ACT_PRESSED, q)
        c.advance(65)
        self.assertEqual((c.gear, c.target), (5, 7))
        press(r, 1, A.ACT_PRESSED, 1)               # a reverse tap
        self.assertEqual(c.target, 6)
        c.advance(300)
        self.assertEqual(c.gear, 6)

    def test_f07_chord_member_presses_alone(self):
        c, r, front = _review_group()
        press(r, 0, A.ACT_PRESSED, 1)
        c.advance(20)
        press(r, 0, A.ACT_RELEASED, 1)
        c.advance(200)
        self.assertEqual(c.gear, 5)
        press(r, 1, A.ACT_PRESSED, 1)
        c.advance(200)                              # window ends: rear easier
        self.assertEqual(c.gear, 4)

    def test_f07_chord_either_order(self):
        for first, second in ((1, 0), (0, 1)):
            with self.subTest(first=first):
                c, r, front = _review_group()
                press(r, first, A.ACT_PRESSED, 1)
                c.advance(20)
                press(r, second, A.ACT_PRESSED, 1)
                c.advance(200)
                front.advance(200)
                self.assertEqual((c.gear, front.gear), (4, 1))

    def test_f08_double_press(self):
        c = make("gear_changer", gear_count=11, gear=4)
        r = lever(c)
        c.input_map[0] = bytes([r.slot, 0, 255, A.A_STEP, 1])
        c.input_map[1] = bytes([r.slot | A.PAT_DOUBLE << 6, 0, 255, A.A_GOTO, 0])
        procs = []
        for q in (1, 2):
            press(r, 0, A.ACT_PRESSED, q)
            procs.append(c.gestures.get((r.slot, 0)))
            c.advance(35)
            press(r, 0, A.ACT_RELEASED, q)
            c.advance(50)
        c.advance(600)
        self.assertEqual(c.gear, 0)
        self.assertTrue(procs[0].proc.terminal)

    def test_f09_gear_count_within_hardware(self):
        c = make("gear_changer", gear_count=11, max_gears=11)
        app = ble(c)
        c.confirm_stationary()
        got = run(c, app, dict(opcode=A.OP_SET_PARAMETER, parameter=16, value=20))
        self.assertEqual(got, (A.REJECTED, A.R_OUT_OF_RANGE))
        self.assertEqual(c.count, 11)

    def test_f33_set_gear_takes_protection(self):
        c = make("gear_changer", gear_count=11, gear=4)
        r = radiant(c)
        c.protection = lambda dest: dest == 5
        got = run(c, r, dict(opcode=A.OP_GC_SET_GEAR, gear=5))
        self.assertEqual(got, (A.BLOCKED, A.R_PROTECTION))
        self.assertTrue(events(c, A.EV_GC_PROTECTION))
        c.advance(200)
        self.assertEqual(c.gear, 4)

    def test_f18_standby_steps_one_message_each(self):
        c = make("dropper")
        c.awake_until = c.now - 1
        pages = []
        for _ in range(130 * 30):
            tx = c.radiant_slot()
            if tx is not None:
                pages.append(tx.page)
            c.clock.advance(c.observer_period_ms() / 30)
        self.assertIn(48, pages[1:129])

    def test_f19_reply_index_outside_its_set(self):
        c = make("dropper")
        c.open_window()
        for i in (0, 1, 2, 3, 4, 6):
            c.radiant_receive(bytes([61, i << 4 | 5]) + bytes(6))
        self.assertIsNone(A.decode_pairing_frame(bytes([61, 0x65]) + bytes(6))
                          ["frame"])
        self.assertIsNone(A.decode_pairing_frame(bytes([60, 0x76]) + bytes(6))
                          ["frame"])
        self.assertIsNone(A.decode_pairing_frame(bytes([60, 0x54]) + bytes(6))
                          ["frame"])

    def test_f20_page_request_index_bounds(self):
        c = make("suspension")
        c.radiant_receive(bytes([70, 255, 255, 9, 16, 1, 51, 1]))
        self.assertFalse(c.public_q)
        c.radiant_receive(bytes([70, 255, 255, 9, 255, 1, 51, 1]))
        self.assertEqual(len(c.public_q), 16)

    def test_f21_truncated_writes(self):
        c = make("suspension")
        r = ble(c, window=A.WINDOW_REMOTE)
        c.ble_write(r.conn, A.CHAR_CONTROL_POINT, bytes([A.OP_SET_POSITION]))
        cp = A.decode_cp_response(c.kind, c.ble_out[-1].value)
        self.assertEqual(cp["result"], A.CP_INVALID_PARAMETER)
        c = make("suspension")
        app = ble(c)
        c.confirm_stationary()
        c.ble_write(app.conn, A.CHAR_CONTROL_POINT,
                    bytes([A.OP_SET_PARAMETER, 1, 5]))
        self.assertEqual(c.param(1), 0)
        self.assertEqual(A.decode_cp_response(c.kind, c.ble_out[-1].value)
                         ["result"], A.CP_INVALID_PARAMETER)

    def test_f22_root_after_tagged_answer(self):
        c = make("tire", section28=S28.ComponentSection28(x_auth=True))
        c.open_window()
        for _ in range(3):
            step(c)
        slot = c.pair_radiant(KEY1)
        r = A.RadiantController(KEY1, slot, c.device_type, c.devnum, c.clock,
                                component=c)
        c.radiant_receive(r.command(REQUEST))
        for _ in range(10):
            tx = step(c)
            if tx.page in (33, 60):
                self.assertEqual((tx.page, tx.tagged_to), (33, slot))
                return
        self.fail("no Request Control answer")

    def test_f30_ble_sequence_survives_reconnect(self):
        c = make("suspension")
        r = ble(c, window=A.WINDOW_REMOTE)
        run(c, r, dict(opcode=A.OP_STEP, steps=1))
        c.advance(300)
        c.ble_disconnect(r.conn)
        r = A.BleController(c, r.address)
        r.send(REQUEST)
        run(c, r, dict(opcode=A.OP_STEP, steps=1))
        c.advance(300)
        self.assertEqual(c.setting, 2)

    def test_f31_verified_answer_confirms_whatever_its_result(self):
        c = make("suspension", section28=S28.ComponentSection28(x_auth=True))
        c.open_window(A.WINDOW_REMOTE)
        p = S28.RadiantPairer(c.clock)
        pair_over_air(c, p, confirm=False, limit=200)
        ctl = A.RadiantController(p.k_slot, p.slot, c.device_type, c.devnum,
                                  c.clock, component=c)
        result = request_control(c, p, ctl, dict(REQUEST, description_revision=3))
        self.assertFalse(c.slots[p.slot].pending)
        self.assertEqual(result, (A.REJECTED, A.R_NOT_CONFIGURED))
        p.answered(result[0] == A.COMPLETED)
        self.assertEqual(p.state, "joined")

    def test_f32_stale_answer_budget_without_x_auth(self):
        c = make("tire")
        r = radiant(c)
        r.session_id ^= 1
        for _ in range(5):
            c.radiant_receive(r.command(REQUEST))
        pages = [step(c).page for _ in range(16)]
        self.assertLessEqual(pages.count(33) + pages.count(48), 4, pages)

    def test_stale_window_ends_when_x_auth_comes_on(self):
        c = make("suspension", section28=S28.ComponentSection28(x_auth=True))
        r = radiant(c)
        c.s28.flash_ok = False              # page 1 without X_AUTH
        r.session_id ^= 1
        c.radiant_receive(r.command(REQUEST))
        self.assertEqual(c.radiant_message().page, A.PAGE_DISCOVERY)
        self.assertTrue(c._stale["on"])
        c.s28.flash_ok = True               # its state is written after all
        c.radiant_message()
        self.assertIsNone(c._stale)

    def test_f23_strength_racp_range_and_delete(self):
        c = make("strength")
        app = ble(c)
        c.attempt()
        c.attempt()
        c.attempt()
        c.ble_write(app.conn, A.CHAR_RACP, A.encode_racp(dict(
            opcode=A.RACP_REPORT_NUMBER, operator=A.RACP_OP_RANGE,
            filter_type=A.FILTER_ATTEMPT, operand=0, operand_2=1)))
        self.assertEqual(A.decode_racp(c.ble_out[-1].value).get("count"), 2)
        before = len(c.ble_out)
        c.ble_write(app.conn, A.CHAR_RACP,
                    bytes([A.RACP_DELETE, A.RACP_OP_ALL, A.FILTER_ATTEMPT]))
        self.assertEqual(len(c.ble_out), before + 1)    # no records sent
        self.assertEqual(A.decode_racp(c.ble_out[-1].value)["response_code"],
                         A.RACP_OPCODE_NOT_SUPPORTED)

    def test_f24_earlier_sessions_on_ble_all_only(self):
        c = make("strength")
        app = ble(c)
        c.attempt()
        c.end_set(A.SET_END_COMMAND)
        c.power_loss()
        app = A.BleController(c, app.address)
        app.send(REQUEST)
        c.ble_write(app.conn, A.CHAR_RACP,
                    bytes([4, A.RACP_OP_ALL, A.FILTER_ATTEMPT]))
        self.assertEqual(A.decode_racp(c.ble_out[-1].value).get("count"), 1)
        c.ble_write(app.conn, A.CHAR_RACP, A.encode_racp(dict(
            opcode=A.RACP_REPORT_NUMBER, operator=A.RACP_OP_GE,
            filter_type=A.FILTER_ATTEMPT, operand=0)))
        self.assertEqual(A.decode_racp(c.ble_out[-1].value).get("count"), 0)
        self.assertEqual(A.decode_page(c.kind, c.page1())["set_started"], 0)

    def test_f25_strength_set_groups(self):
        c = make("strength")
        c.attempt()
        c.end_set(A.SET_END_COMMAND)
        notes = [A.decode_strength_notification(False, t.value) for t in c.ble_out
                 if t.char == A.CHAR_STRENGTH_SET]
        groups = {g for note in notes for g in note["groups"]}
        self.assertTrue({"time", "close", "result"} <= groups, groups)
        self.assertNotIn("session", groups)

    def test_f26_strength_statistics(self):
        c = make("strength")
        c.features |= 1 << 16        # page 13 and MCV need bit 16 (ST 4.4)
        for m in (500, 600, 800, 450):
            c.attempt(mcv=m, counted=m != 800)
        c.end_set(A.SET_END_COMMAND)
        p = A.decode_page(c.kind, c._set_page(c.sets[-1], 13))
        self.assertEqual((p["fastest_mcv"], p["fastest_attempt_lo"], p["mean_mcv"]),
                         (600, 1, 517))

    def test_f27_set_index_is_a_count(self):
        c = make("strength", stored_sets=2)
        for _ in range(5):
            c.attempt()
            c.end_set(A.SET_END_COMMAND)
        self.assertEqual(A.decode_page(c.kind, c._set_page(c.sets[-1], 11))
                         ["set_index"], 4)

    def test_f28_extension_fits_the_mtu(self):
        fields = {"record_id": 0, "set_id": 0, "groups": ["head"], "head.flags": 0,
                  "head.mcv": 500, "extension": "AB" * 13}
        notes = A.pack_strength_record(True, fields, mtu=23)
        self.assertLessEqual(max(map(len, notes)), 20)
        last = A.decode_strength_notification(True, notes[-1])
        self.assertEqual(last["extension"], "AB" * 13)

    def test_f02_outstanding_fails_on_restart(self):
        c = make("suspension")
        r = radiant(c)
        n = r.counter
        r.command(dict(opcode=A.OP_STEP, request_sequence=3, steps=1))
        c.power_loss()
        for _ in range(10):
            if r.hear(c.radiant_message()) is None and r.session_id == \
                    c.session_id:
                break
        self.assertEqual(r.results[n], (A.FAILED, A.R_RESTART))
        self.assertNotIn(n, r.outstanding)


class ExitCheckTests(unittest.TestCase):
    """The clean-room exit check's class C items: the model and traces
    disagreed with clear spec text (tools/ec_exitcheck)."""

    @staticmethod
    def ref(name):
        return _load("ec_reference").build(name, clock=A.FakeClock(1000.0))

    def test_c1_strength_velocity_loss_after_one_eligible_attempt(self):
        """ST 3.6: one counted attempt with a valid MCV is eligible, so
        the loss is 0 %, not *not available*; 0xFD without bit 16, whose
        MCV is *not supported*."""
        c = self.ref("strength-bar-imu")
        self.assertEqual(A.decode_page(c.kind, c.page1())["velocity_loss"],
                         0xFE)                        # no set yet
        c.attempt(mcv=520)
        self.assertEqual(A.decode_page(c.kind, c.page1())["velocity_loss"], 0)
        self.assertEqual(c.data_value()[-1], 0)
        c.attempt(mcv=600)
        c.attempt(mcv=450)                            # ref fastest 600
        self.assertEqual(A.decode_page(c.kind, c.page1())["velocity_loss"],
                         25)
        c.end_set(A.SET_END_LOCAL)
        self.assertEqual(A.decode_page(c.kind, c._set_page(c.sets[-1], 11))
                         ["velocity_loss"], 25)
        c.attempt(mcv=500, counted=False)             # a new set, none eligible
        self.assertEqual(A.decode_page(c.kind, c.page1())["velocity_loss"],
                         0xFE)
        g = self.ref("strength-rep-counter")          # no bit 16
        g.attempt(mcv=520)
        self.assertEqual(A.decode_page(g.kind, g.page1())["velocity_loss"],
                         0xFD)
        self.assertEqual(A.decode_page(g.kind, g._head(g.last_attempt))
                         ["mcv"], 0xFFFD)

    def test_c2_mains_declares_mains(self):
        """A 12.13, A 21 decl 4: a mains component declares source 2."""
        c = self.ref("fan-three-speed")
        decl = [A.decode_page(c.kind, p) for p in c.declarations()]
        d4 = next(d for d in decl if d["id"] == 4)
        self.assertEqual((d4["source"], d4["page82"]), (2, 0))

    def test_c3_discrete_aero_declares_its_position_count(self):
        """FC 4.3 decl 16 byte 4: the number of positions of a discrete
        element, as many as declaration 19 lists."""
        c = self.ref("aero-helmet-vent")
        recs = c.declarations()
        d16 = next(p for p in recs if p[1] == 16)
        n19 = sum(1 for p in recs if p[1] == 19)
        self.assertEqual(n19, 2)
        self.assertEqual(d16[4], n19)

    def test_c6_failed_change_leaves_a_consistent_target(self):
        """FC 2.3 rule 4, FC 5.10 bytes 4-5: target set 1 always comes with
        a target. A change that fails rests where the tire is: no target,
        and never the one before it (owner ruling 2026-12-19, FC 5.6)."""
        c = self.ref("tire-reservoir")
        ctl = radiant(c)
        c.measure(3200)
        n = ctl.send({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 4000})
        c.advance(2000)
        c.measure(valid=False)
        self.assertEqual(ctl.result(n), (A.FAILED, A.R_SENSOR))
        p1 = A.decode_page(c.kind, c.page1())
        self.assertEqual((p1["target_set"], p1["target"]), (0, 0xFFFF))
        # with an earlier target, that target does not come back
        c.measure(3200)
        c.clear_faults()
        n = ctl.send({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 3500})
        c.advance(60000)
        self.assertEqual(ctl.result(n)[0], A.COMPLETED)
        c.measure(3500)                               # a fresh reading
        n = ctl.send({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 4000})
        c.advance(1000)
        c.measure(valid=False)
        self.assertEqual(ctl.result(n), (A.FAILED, A.R_SENSOR))
        p1 = A.decode_page(c.kind, c.page1())
        self.assertEqual((p1["target_set"], p1["target"]), (0, 0xFFFF))

    def test_c7_gear_source_is_the_lever(self):
        """SH 5.2 page 2 byte 7: a gear reached by a lever tap has source
        1 (lever input); one reached by SHIFT has 2 (shift command)."""
        c = make("gear_changer", gear_count=11, gear=4)
        c.confirm_stationary()
        self.assertEqual(A.decode_page(c.kind, c.kind_page(2))["source"], 0)
        ctl = lever(c)
        press(ctl, 0, A.ACT_PRESSED, 1)
        press(ctl, 0, A.ACT_RELEASED, 1)
        c.advance(300)
        self.assertEqual(c.gear, 5)
        self.assertEqual(A.decode_page(c.kind, c.kind_page(2))["source"],
                         A.GS_LEVER)
        app = radiant(c, key=KEY2)
        app.send({"opcode": A.OP_GC_SHIFT, "request_sequence": 1, "n": 1})
        c.advance(300)
        self.assertEqual(c.gear, 6)
        self.assertEqual(A.decode_page(c.kind, c.kind_page(2))["source"],
                         A.GS_COMMAND)


class Phase3bFollowUpTests(unittest.TestCase):
    """The model fixes the Phase 3b review reported."""

    def keyed(self):
        c = make("suspension", section28=S28.ComponentSection28(x_auth=True))
        radiant(c)
        self.assertTrue(c.s28.keyed)
        return c, c.observer_period_ms()

    def test_stale_limiter_restarts_with_the_key_epoch(self):
        c, period = self.keyed()
        w4 = 4 * c.s28.w
        c.clock.advance(100 * period)
        self.assertTrue(c.s28.stale_answer_allowed(c))
        c.clock.advance(4 * period)
        c.s28._new_epoch(c)                 # the index restarts at 0
        c.clock.advance((w4 - 4) * period)
        # 4W periods since the last answer: allowed, not held until the
        # old index (100) + 4W comes round in the new epoch
        self.assertTrue(c.s28.stale_answer_allowed(c))

    def test_stale_limiter_spacing_kept_across_the_epoch(self):
        c, period = self.keyed()
        w4 = 4 * c.s28.w
        c.clock.advance(100 * period)
        self.assertTrue(c.s28.stale_answer_allowed(c))
        c.clock.advance(period)
        c.s28._new_epoch(c)
        self.assertFalse(c.s28.stale_answer_allowed(c))
        c.clock.advance((w4 - 2) * period)
        self.assertFalse(c.s28.stale_answer_allowed(c))
        c.clock.advance(period)
        self.assertTrue(c.s28.stale_answer_allowed(c))

    def test_forged_stale_refusal_does_not_run_a_step_twice(self):
        c = make("suspension")
        ctl = radiant(c)
        n = ctl.send({"opcode": A.OP_STEP, "request_sequence": 1, "steps": 1})
        c.advance(300)
        self.assertEqual(c.setting, 1)
        forged = A.encode_page(0, {"state": A.REJECTED, "slot": ctl.slot,
                                   "procedure": n & 0xFFFF,
                                   "reason": A.R_STALE_SESSION,
                                   "progress": 0xFF, "remaining": 0xFF,
                                   "seq": c.seq, "reason_class": A.CR_NONE},
                               page=A.PAGE_STATUS)
        ctl.hear(forged)
        # answered (tagged) already: the untagged refusal is not about it
        # (owner ruling 2026-12-19)
        self.assertNotIn(n, ctl.stale)
        ctl.hear(_page48(c))            # the same session id
        c.advance(300)
        self.assertEqual(c.setting, 1)            # not resent
        self.assertIn(n, ctl.outstanding)
        self.assertEqual(ctl.stale, [])

    def test_rate_cap_count_saturates_at_fc(self):
        c = make("suspension")
        ctl = radiant(c)
        frame = bytearray(ctl.command({"opcode": A.OP_STOP}))
        frame[20] ^= 1
        for _ in range(A.RATE_CAP + 0x110):
            c.radiant_receive(bytes(frame))
        self.assertEqual(c.rate_capped, 0xFC)


def _page48(c):
    """The component's next page 48 as sent."""
    c.wake48 = True
    for _ in range(64):
        tx = c.radiant_message()
        if tx.page == A.PAGE_DISCOVERY:
            return tx
    raise AssertionError("no page 48")


class Phase4ReviewTests(unittest.TestCase):
    """Regressions for the Phase 4 kind review (fan, brake, tire, dropper,
    suspension, strength and the common rule), by finding ID."""

    # --- the common rule: lock, a degrading fault, a low battery (M1/S1) --

    def _susp_moving(self, **kw):
        c = make("suspension", change_ms=1000.0, **kw)
        ctl = radiant(c)
        run(c, ctl, {"opcode": A.OP_SET_POSITION, "semantic": 2})
        m = c.motion
        self.assertEqual(m.state, A.EXECUTING)
        return c, m

    def test_m1_lock_ends_the_motion_in_flight(self):
        c, m = self._susp_moving()
        c.lock_now()
        self.assertEqual((m.state, m.reason), (A.FAILED, A.R_LOCKED))

    def test_m1_degrading_fault_ends_the_motion_a_notice_does_not(self):
        c, m = self._susp_moving()
        c.raise_fault(severity=0, part=1, failure=1)
        self.assertEqual(m.state, A.EXECUTING)
        c.raise_fault(severity=2, part=1, failure=2)
        self.assertEqual((m.state, m.reason), (A.FAILED, A.R_FAULT))

    def test_s1_low_battery_ends_the_motion(self):
        c, m = self._susp_moving(battery=90, low_battery=20)
        c.set_battery(10)       # low: a warning, it goes on (owner ruling 44)
        self.assertEqual(m.state, A.EXECUTING)
        c.set_battery(9)        # critical: under 20 / 2
        self.assertEqual((m.state, m.reason), (A.FAILED, A.R_BATTERY))

    def test_fan1_at_fallback_rearms_when_the_rider_is_heard(self):
        c = make("fan", steps=3)
        ctl = radiant(c)
        c.params[A.P_COMM_LOSS_BEHAVIOUR] = A.COMM_SAFE_AFTER_T
        c.params[A.P_COMM_LOSS_T] = 2
        run(c, ctl, {"opcode": A.OP_MOVE_TO, "target": 100})
        c.advance(3000)
        self.assertTrue(c.at_fallback)
        run(c, ctl, {"opcode": A.OP_MOVE_TO, "target": 100})
        self.assertFalse(c.at_fallback)
        c.advance(3000)
        self.assertTrue(c.at_fallback)
        self.assertEqual(len(events(c, A.EV_FALLBACK)), 2)

    # --- fan ---

    def test_fan2_a_refused_press_starts_no_override(self):
        c = make("fan", steps=3, battery=90, low_battery=60)
        app = ble(c)
        app.send({"opcode": A.OP_SET_ROLE, "slot": 0, "role": A.ROLE_HEAD_UNIT})
        app.send({"opcode": A.OP_MOVE_TO, "target": 60})
        c.advance(10000)
        c.set_battery(25)       # critical: under 60 / 2 (owner ruling 44)
        p = c.local_speed(100)
        self.assertEqual((p.state, p.reason), (A.BLOCKED, A.R_BATTERY))
        self.assertEqual(events(c, A.EV_OVERRIDE_STARTED), [])
        app.send({"opcode": A.OP_MOVE_TO, "target": 10})
        self.assertEqual(app.result(A.OP_MOVE_TO)[0], A.EXECUTING)

    def test_fan3_cancel_keeps_an_accepted_value_with_the_fans_basis(self):
        c = make("fan", steps=3, feedback=0)
        ctl = radiant(c)
        run(c, ctl, {"opcode": A.OP_MOVE_TO, "target": 100})
        c.advance(1500)
        self.assertTrue(33 < c.speed < 66, c.speed)
        self.assertEqual(run(c, ctl, {"opcode": A.OP_CANCEL}),
                         (A.COMPLETED, A.BASIS_ASSUMED))
        self.assertEqual(c.requested, 33)
        c2 = make("fan", steps=0, lowest=20)
        ctl2 = radiant(c2)
        run(c2, ctl2, {"opcode": A.OP_MOVE_TO, "target": 100})
        c2.advance(100)
        self.assertLess(c2.speed, 20)
        run(c2, ctl2, {"opcode": A.OP_CANCEL})
        self.assertEqual(c2.requested, 0)       # below the lowest: off

    def test_fan7_spin_and_automatic_changes_advance_seq(self):
        c = make("fan", steps=0)
        ctl = radiant(c)
        run(c, ctl, {"opcode": A.OP_MOVE_TO, "target": 100})
        seq = c.seq
        c.advance(200)
        self.assertNotEqual(c.seq, seq)
        c.advance(20000)
        c.mode = A.MODE_AUTOMATIC
        seq = c.seq
        self.assertTrue(c.automatic_change(50, 0))
        self.assertNotEqual(c.seq, seq)

    def test_fan8_own_completions_are_reported(self):
        c = make("fan", steps=3)
        p = c.local_speed(100)
        c.advance(10000)
        self.assertEqual(p.state, A.COMPLETED)
        ended = [e for e in events(c, A.EV_PROCEDURE_ENDED)]
        self.assertTrue(ended)

    def test_fan13_power_loss_stops_the_fan(self):
        c = make("fan", steps=3)
        ctl = radiant(c)
        run(c, ctl, {"opcode": A.OP_MOVE_TO, "target": 100})
        c.advance(10000)
        c.power_loss()
        self.assertEqual((c.speed, c.requested), (0.0, 0))

    def test_fan_fault_ends_an_increase_keeps_a_decrease(self):
        c = make("fan", steps=0)
        ctl = radiant(c)
        run(c, ctl, {"opcode": A.OP_MOVE_TO, "target": 100})
        m = c.motion
        c.advance(300)
        c.raise_fault(severity=2, part=1, failure=1)
        self.assertEqual((m.state, m.reason), (A.FAILED, A.R_FAULT))
        self.assertLessEqual(c.requested, c.speed)
        # a decrease goes on under the fault (12.6)
        c = make("fan", steps=0)
        ctl = radiant(c)
        run(c, ctl, {"opcode": A.OP_MOVE_TO, "target": 100})
        c.advance(20000)
        run(c, ctl, {"opcode": A.OP_MOVE_TO, "target": 30})
        m = c.motion
        c.advance(100)
        c.raise_fault(severity=2, part=1, failure=1)
        self.assertEqual(m.state, A.EXECUTING)
        c.advance(20000)
        self.assertEqual((m.state, c.speed), (A.COMPLETED, 30.0))

    # --- brake ---

    def _brake_service(self, **kw):
        c = make("brake", **kw)
        app = ble(c)
        app.send({"opcode": A.OP_SET_ROLE, "slot": 0, "role": A.ROLE_SERVICE})
        return c, app

    def test_brake4_calibrate_runs_the_device_hook(self):
        c, app = self._brake_service()
        self.assertEqual(run(c, app, {"opcode": A.OP_CALIBRATE, "routine": 1}),
                         (A.REJECTED, A.R_NOT_SUPPORTED))
        ran = []
        c.calibrator = lambda routine: ran.append(routine) or True
        c.set_calibration_needed(True)
        rev = c.config_rev
        self.assertEqual(run(c, app, {"opcode": A.OP_CALIBRATE, "routine": 2})[0],
                         A.COMPLETED)
        self.assertEqual((ran, c.config_rev, c.calibration_needed),
                         ([2], (rev + 1) & 0xFF, False))
        self.assertEqual(len(events(c, A.EV_CALIBRATION)), 1)
        self.assertEqual(run(c, app, {"opcode": A.OP_CALIBRATE, "routine": 3})[0],
                         A.REJECTED)
        c.calibrator = lambda routine: False
        self.assertEqual(run(c, app, {"opcode": A.OP_CALIBRATE, "routine": 1}),
                         (A.FAILED, A.R_SENSOR))

    def test_brake9_page2_counts_advance_seq(self):
        c = make("brake")
        for change in (c.abs_cycle, c.abs_cycle, c.wheel_lift_seen):
            seq = c.seq
            change()
            self.assertNotEqual(c.seq, seq, change.__name__)

    def test_brake10_effort_starts_unknown(self):
        c = make("brake")
        self.assertEqual(c.effort, 0xFF)

    # --- tire ---

    def _tire(self, **kw):
        c = make("tire", **kw)
        c.params.update({16: 1500, 17: 5000})
        ctl = radiant(c)
        c.confirm_stationary()
        return c, ctl

    def test_h1_limits_lowered_mid_change_fail_it(self):
        c, ctl = self._tire()
        run(c, ctl, {"opcode": A.OP_TIRE_SET_PRESSURE, "target": 4500})
        m = c.motion
        c.advance(500)
        self.assertEqual(m.state, A.EXECUTING)
        c.params[17] = 3500
        c.advance(100)
        self.assertEqual((m.state, m.reason), (A.FAILED, A.R_OUT_OF_RANGE))

    def test_h1_maintain_makes_no_top_up_outside_the_limits(self):
        c, ctl = self._tire()
        app = ble(c)
        run(c, app, {"opcode": A.OP_SET_MODE, "mode": A.TIRE_MAINTAIN})
        run(c, app, {"opcode": A.OP_TIRE_SET_PRESSURE, "target": 4000})
        c.advance(60000, step=50)
        self.assertAlmostEqual(c.pressure, 4000, delta=30)
        c.params[17] = 3500
        c.measure(3000)
        c.advance(5000, step=50)
        self.assertAlmostEqual(c.pressure, 3000, delta=1)

    def test_h2_h4_real_sensor(self):
        c, ctl = self._tire(simulated_sensor=False)
        self.assertEqual((c.valid, c.pressure), (False, 0.0))
        self.assertEqual(run(c, ctl, {"opcode": A.OP_TIRE_SET_PRESSURE,
                                      "target": 3500}),
                         (A.BLOCKED, A.R_MEASUREMENT_STALE))
        c.measure(3000)
        run(c, ctl, {"opcode": A.OP_TIRE_SET_PRESSURE, "target": 3500})
        m = c.motion
        c.advance(2000)
        self.assertEqual(c.pressure, 3000)          # nothing dead-reckoned
        c.measure(3500)
        c.advance(50)
        self.assertEqual(m.state, A.COMPLETED)
        run(c, ctl, {"opcode": A.OP_TIRE_SET_PRESSURE, "target": 4000})
        m = c.motion
        c.advance(11000, step=50)
        self.assertEqual((m.state, m.reason), (A.FAILED, A.R_SENSOR))
        self.assertIn(A.TIRE_FAULT_SENSOR, [f[:3] for f in c.faults])

    # A stop's setpoint is the pressure the tire comes to rest at (5.7).

    def stopped(self, how, **kw):
        """A top-up to 3200 that `how` stops at a reading of 3140."""
        c, ctl = self._tire(simulated_sensor=False, **kw)
        c.measure(3200)
        run(c, ctl, {"opcode": A.OP_TIRE_SET_PRESSURE, "target": 3200})
        run(c, ctl, {"opcode": A.OP_SET_MODE, "mode": A.TIRE_MAINTAIN})
        c.measure(3100)
        c.advance(1000)
        c.measure(3140)
        c.advance(100)
        self.assertEqual(c.motion.state, A.EXECUTING)
        if how is None:
            c.set_battery(8)
            c.set_battery(80)
        else:
            run(c, ctl, {"opcode": how})
        self.assertEqual((c.target, c.settling), (3140, True))
        return c, ctl

    def rests_at(self, c, pressure):
        before = c.motion
        for _ in range(10):
            c.measure(pressure)
            c.advance(500)
            self.assertIs(c.motion, before)
        self.assertEqual((c.target, c.settling), (pressure, False))
        c.measure(pressure - 60)
        c.advance(100)
        self.assertEqual((c.motion.slot, c.motion.state, c.target),
                         (A.COMPONENT, A.EXECUTING, pressure))

    def test_a_stop_keeps_the_pressure_at_rest(self):
        for kw in ({}, {"static_only": True, "settle_ms": 2000}):
            for how in (A.OP_HOLD, A.OP_CANCEL, A.OP_STOP, None):
                for rest in (3040, 3190):
                    with self.subTest(how=how, rest=rest, **kw):
                        c, _ = self.stopped(how, **kw)
                        c.advance(kw.get("settle_ms", A.TIRE_SETTLE_MS) - 100)
                        c.measure(3080)
                        self.assertEqual((c.target, c.settling), (3080, True))
                        self.rests_at(c, rest)

    def test_commands_while_the_pressure_settles(self):
        c, ctl = self.stopped(A.OP_STOP)
        c.advance(60000)                    # no reading: nothing starts
        self.assertIsNone(c.motion)
        self.assertTrue(c.settling)
        c, ctl = self.stopped(A.OP_STOP)
        c.measure(3080)
        run(c, ctl, {"opcode": A.OP_STOP})
        self.assertTrue(c.settling)
        run(c, ctl, {"opcode": A.OP_STEP, "request_sequence": 1, "steps": 1})
        self.assertEqual((c.target, c.settling), (3180, False))
        c, ctl = self.stopped(A.OP_STOP)
        run(c, ctl, {"opcode": A.OP_TIRE_SET_PRESSURE, "target": 3120})
        self.assertEqual((c.target, c.settling), (3120, False))

    def test_a_stop_of_a_waiting_change_does_not_settle(self):
        c, ctl = self._tire(simulated_sensor=False, source=A.SRC_WHEEL_PUMP,
                            min_wheel_speed=30)
        c.measure(3000)
        run(c, ctl, {"opcode": A.OP_TIRE_SET_PRESSURE, "target": 3300})
        self.assertEqual(c.motion.state, A.PENDING)
        c.advance(100)
        run(c, ctl, {"opcode": A.OP_STOP})
        self.assertEqual((c.target, c.settling), (3000, False))

    def test_review05_real_sensor_reservoir_empty_fails(self):
        """Review 05: an exhausted reservoir fails a measured inflation
        that still needs air (5.6), keeping the real reading."""
        c, ctl = self._tire(simulated_sensor=False, source=A.SRC_RESERVOIR)
        c.measure(3000)
        n = ctl.send({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 3500})
        c.advance(100)
        self.assertEqual(ctl.result(n)[0], A.EXECUTING)
        c.measure(3100)
        c.reservoir_empty = True
        c.advance(100)
        self.assertEqual(ctl.result(n), (A.FAILED, A.R_RESERVOIR_EMPTY))
        self.assertEqual(c.pressure, 3100)       # the reading, untouched
        self.assertTrue(c.valid)
        self.assertIsNone(c.target)              # R11: rests where it is

    def test_review05_reached_target_settles_with_reservoir_empty(self):
        """Review 05: a target already reached settles and completes on a
        static-only device though the reservoir is now empty."""
        c, ctl = self._tire(simulated_sensor=False, source=A.SRC_RESERVOIR,
                            static_only=True, settle_ms=2000)
        c.measure(3000)
        n = ctl.send({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 3500})
        c.advance(100)
        c.measure(3500)
        c.reservoir_empty = True
        c.advance(100)
        self.assertEqual(ctl.result(n)[0], A.EXECUTING)  # settling
        c.advance(2000)
        c.measure(3500)
        c.advance(100)
        self.assertEqual(ctl.result(n)[0], A.COMPLETED)

    def test_review05_deflation_ignores_reservoir_empty(self):
        c, ctl = self._tire(simulated_sensor=False, source=A.SRC_RESERVOIR)
        c.measure(4000)
        n = ctl.send({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 3500})
        c.reservoir_empty = True
        c.advance(100)
        c.measure(3800)
        c.advance(100)
        self.assertEqual(ctl.result(n)[0], A.EXECUTING)

    def test_review15_cartridge_has_the_reservoir_page(self):
        """Review 15: a single-use cartridge declares bit 19 and sends page
        4, as a reservoir does (5.9, 5.10); a deflate-only vent does not."""
        for src in (A.SRC_RESERVOIR, A.SRC_CARTRIDGE):
            with self.subTest(src=src):
                c = make("tire", source=src)
                self.assertTrue(c.default_features() & (1 << 19))
                self.assertEqual(c.kind_page(4)[0], 4)
                self.assertIn(4, [c.kind_rotation(n) for n in range(16)])
        for kw in ({"source": A.SRC_ELECTRIC_PUMP},
                   {"source": A.SRC_CARTRIDGE, "inflate": False}):
            with self.subTest(**kw):
                c = make("tire", **kw)
                self.assertFalse(c.default_features() & (1 << 19))
                self.assertIsNone(c.kind_page(4))
                self.assertNotIn(4, [c.kind_rotation(n) for n in range(16)])

    def test_m4_tolerance_below_the_minimum_refused(self):
        c, _ctl = self._tire()
        self.assertEqual(c.validate_parameter(22, c.quality[3] - 1),
                         (A.REJECTED, A.R_OUT_OF_RANGE))
        self.assertIsNone(c.validate_parameter(22, c.quality[3]))

    def test_l2_step_is_one_up_or_down(self):
        c, ctl = self._tire()
        self.assertEqual(run(c, ctl, {"opcode": A.OP_STEP,
                                      "request_sequence": 1, "steps": 2}),
                         (A.REJECTED, A.R_OUT_OF_RANGE))

    def test_l4_hold_uses_the_last_valid_pressure(self):
        c, ctl = self._tire()
        c.measure(3200)
        c.measure(valid=False)
        run(c, ctl, {"opcode": A.OP_HOLD})
        self.assertEqual(c.target, 3200)

    def test_l5_comm_loss_behaviour_is_hold_only(self):
        c, _ctl = self._tire()
        self.assertEqual(c.validate_parameter(A.P_COMM_LOSS_BEHAVIOUR,
                                              A.COMM_SAFE_AFTER_T),
                         (A.REJECTED, A.R_NOT_SUPPORTED))

    def test_l12_quality_resolution_is_the_resolution(self):
        c = make("tire", resolution=50, quality=(20, 0xFD, 10, 20))
        self.assertEqual(c.quality[2], 50)

    # --- dropper ---

    def _dropper(self, **kw):
        c = make("dropper", **kw)
        return c, radiant(c)

    def rel(self, c, ctl, kind, arg=0xFFFF):
        return run(c, ctl, {"opcode": A.OP_DROPPER_RELEASE,
                            "release_kind": kind, "argument": arg})

    def test_h3_a_release_clears_the_powered_target(self):
        c, ctl = self._dropper(post_type=3)
        run(c, ctl, {"opcode": A.OP_MOVE_TO, "target": 40})
        self.assertIsNotNone(c.target)
        self.rel(c, ctl, A.REL_LATCHED)
        self.assertIsNone(c.target)

    def test_h3_m6_unknown_position_blocks_and_reads_unknown(self):
        c, ctl = self._dropper(simulated=False)
        self.assertEqual(self.rel(c, ctl, A.REL_TARGETED, 0xFF00 | 50),
                         (A.BLOCKED, A.R_MEASUREMENT_STALE))
        page = A.decode_page(c.kind, c.page1())
        self.assertEqual(page["position"], 0xFF)
        self.assertEqual(self.rel(c, ctl, A.REL_LATCHED)[0], A.EXECUTING)
        c.measure(70)
        self.assertEqual(A.decode_page(c.kind, c.page1())["position"], 70)

    def test_m2_low_battery_ends_a_powered_lowering(self):
        c, ctl = self._dropper(post_type=3, battery=90, low_battery=20)
        run(c, ctl, {"opcode": A.OP_MOVE_TO, "target": 20})
        m = c.motion
        c.advance(50)
        c.set_battery(15)       # low: a warning, it goes on (owner ruling 44)
        self.assertEqual(m.state, A.EXECUTING)
        c.set_battery(9)        # critical: under 20 / 2
        self.assertEqual((m.state, m.reason), (A.FAILED, A.R_BATTERY))

    def test_l1_a_move_to_extended_passes_a_fault(self):
        c, ctl = self._dropper(post_type=3)
        run(c, ctl, {"opcode": A.OP_MOVE_TO, "target": 30})
        c.advance(2000)
        c.raise_fault(severity=2, part=1, failure=1)
        self.assertEqual(run(c, ctl, {"opcode": A.OP_MOVE_TO, "target": 100})[0],
                         A.EXECUTING)
        self.assertEqual(run(c, ctl, {"opcode": A.OP_MOVE_TO, "target": 50}),
                         (A.BLOCKED, A.R_FAULT))

    def test_l8_targeted_release_held_at_the_end_ends(self):
        c, ctl = self._dropper()
        c.set_force(1)                       # the spring: up
        self.rel(c, ctl, A.REL_TARGETED, 0xFF00 | 50)   # 50 % is below
        c.advance(3000)
        self.assertIsNone(c.release_proc)
        self.assertEqual(release_cause(c), A.END_CONDITION)

    def test_l9_targeted_argument_byte_2_is_0xff(self):
        c, ctl = self._dropper()
        self.assertEqual(self.rel(c, ctl, A.REL_TARGETED, 50),
                         (A.REJECTED, A.R_INVALID_PARAMETER))

    # --- suspension ---

    def test_s2_automatic_change_waits_on_low_battery(self):
        c = make("suspension", battery=10, low_battery=20)
        c.mode = A.MODE_AUTOMATIC
        self.assertFalse(c.automatic_change(2, 0))

    def test_s3_settings_and_fallback_checked(self):
        with self.assertRaises(ValueError):
            make("suspension", settings=((0, 0), (4, 1)))
        with self.assertRaises(ValueError):
            make("suspension", settings=((1, 0), (2, 1)))   # fallback 0
        make("suspension", settings=((1, 0), (0xF0, 1)), fallback_setting=1)

    # --- strength ---

    def _strength(self, *bits):
        out = A.FB_PARAMETERS | A.FB_HISTORY | (1 << 23) | (1 << 28)
        for b in bits:
            out |= 1 << b
        return make("strength", features=out)

    def test_t1_set_start_is_the_first_movement(self):
        c = self._strength()
        c.attempt()
        c.end_set(A.SET_END_COMMAND)
        end = c.now
        c.advance(5000)
        c.start_set()                        # a controller's Start Set
        c.advance(3000)
        c.begin_attempt()
        t0 = c.now
        c.advance(2000)
        c.attempt()
        cur = c.current
        self.assertEqual(cur["start"], t0)
        self.assertEqual(cur["rest_s"], int(t0 - end) // 1000)
        c.end_set(A.SET_END_COMMAND)
        self.assertEqual(cur["duration"], 2000)

    def test_t2_page33_and_set_pages_go_before_a_long_history_reply(self):
        c = self._strength()
        for _ in range(3):
            for _ in range(3):
                c.attempt()
            c.end_set(A.SET_END_COMMAND)
        for _ in range(40):
            c.radiant_message()
        reply = [(1, 1, bytes([2] + [0] * 7)) for _ in range(30)]
        c.tagged_q.extend(reply)
        c.attempt()
        c.end_set(A.SET_END_COMMAND)
        c.tagged_q.append((1, 2, bytes([A.PAGE_STATUS] + [0] * 7)))
        seen = [c._pick(c.n + 1)[0][0] for _ in range(20)]
        self.assertIn(A.PAGE_STATUS, seen[:4])
        for p in (9, 10, 11):
            self.assertIn(p, seen[:16])

    def test_t3_t4_t5_ids_and_stale_attempts(self):
        c = self._strength()
        c.attempt()
        c.begin_attempt()
        c.advance(31000, step=500)           # the rest timeout closes it
        self.assertIsNone(c.current)
        self.assertFalse(c.in_attempt)       # T4
        c.next_attempt = 0x10000
        sets = len(c.sets)
        c.attempt()                          # T5: the roll first
        self.assertEqual(len(c.sets), sets)
        self.assertEqual(c.attempts[-1]["attempt_id"], 0)
        c.next_attempt = 0x10000
        c.begin_attempt()
        sid = c.session_id
        n = len(c.attempts)
        c.end_set(A.SET_END_COMMAND)         # T3: no ID left for the partial
        self.assertEqual(c.sets[-1]["end_reason"], A.SET_END_SESSION)
        self.assertNotEqual(c.session_id, sid)
        self.assertEqual(len(c.attempts), n)

    def test_t6_a_holds_rom_is_0(self):
        c = self._strength(16, 17)
        c.attempt(hold=True, rom=400)
        self.assertEqual(c._detail_fields(c.attempts[-1], 3)["rom"], 0)

    def test_t7_eccentric_load_not_known_is_unknown(self):
        c = self._strength(24)
        c.attempt(load_concentric=1600)
        self.assertEqual(c._detail_fields(c.attempts[-1], 6)["load_eccentric"],
                         0xFFFF)

    def test_aero_fault_ends_a_move_the_lock_motion_goes_on(self):
        """The common rule on aero: a controller's move ends on a degrading
        fault; the motion to the lock position is spared (12.12)."""
        c = make("aero", lock_position=100)
        ctl = radiant(c)
        run(c, ctl, {"opcode": A.OP_MOVE_TO, "target": 50})
        m = c.motion
        c.advance(50)
        c.raise_fault(severity=2, part=1, failure=1)
        self.assertEqual((m.state, m.reason), (A.FAILED, A.R_FAULT))
        c = make("aero", lock_position=100)
        c.reference_done()      # referenced: see the cold-boot follow-up
        c.lock_now()
        lock = c.motion
        c.raise_fault(severity=2, part=1, failure=1)
        self.assertFalse(lock.terminal)
        c.advance(2000)
        self.assertEqual(c.lock_state(), A.LOCK_VERIFIED)

    def test_t8_stored_attempt_head_keeps_the_stored_bit(self):
        c = self._strength()
        c.attempt()
        self.assertEqual(c._attempt_fields(c.attempts[-1], True)["head.flags"]
                         & 0x40, 0x40)
        self.assertEqual(c._attempt_fields(c.attempts[-1])["head.flags"]
                         & 0x40, 0)


class FollowUpFxTests(unittest.TestCase):
    """The core follow-ups of wip/ec-fx: a link that removes its own slot
    is answered; a value longer than 20 bytes goes by the link's ATT_MTU;
    strength 3.5's low-byte rule holds a history reply; the procedure
    pool's referenced rule sees the dropper's release."""

    # --- 28.1.6 on BLE: the answer to a self-removal ---

    def test_self_removal_is_answered_on_its_link(self):
        c = make("suspension")
        ble(c, "C0FFEE000001")
        app = ble(c, "C0FFEE000002", window=A.WINDOW_REMOTE)
        slot = c._ble_slot("C0FFEE000002").index
        mark = len(c.ble_out)
        self.assertEqual(c.ble_write(app.conn, A.CHAR_CONTROL_POINT,
                                     A.encode_control_point(c.kind, {
                                         "opcode": A.OP_REMOVE_CONTROLLER,
                                         "slot": slot})), A.ATT_OK)
        self.assertIsNone(c._ble_slot("C0FFEE000002"))
        mine = [t for t in c.ble_out[mark:] if t.conn == app.conn]
        cp = [t for t in mine if t.char == A.CHAR_CONTROL_POINT]
        st = [t for t in mine if t.char == A.CHAR_STATUS]
        self.assertEqual(cp[0].value[:3], bytes([0x80, A.OP_REMOVE_CONTROLLER,
                                                 A.CP_SUCCESS]))
        self.assertTrue(st)

    # --- 23.2: a value longer than 20 bytes and the ATT_MTU ---

    def test_tire_data_goes_by_the_links_mtu(self):
        c = make("tire")
        a = c.ble_connect("C0FFEE000001")
        b = c.ble_connect("C0FFEE000002")
        value = c.data_value()
        self.assertEqual(len(value), 21)
        c.ble_out.clear()
        c.notify_data()
        self.assertEqual(c.ble_out, [], "ATT_MTU 23 holds 20 bytes")
        c.ble_mtu(b, 24)
        c.notify_data()
        self.assertEqual([(t.conn, t.value) for t in c.ble_out],
                         [(b, value)])
        c.ble_mtu(a, 10)                     # never below 23
        self.assertEqual(c.conns[a].mtu, A.BLE_MTU_MIN)
        self.assertTrue(c.ble_fits(a, 20))
        self.assertFalse(c.ble_fits(a, 21))

    def test_short_values_unchanged_and_long_to_one_link_dropped(self):
        c = make("suspension")
        a = c.ble_connect("C0FFEE000001")
        c.ble_out.clear()
        c._notify(None, A.CHAR_EVENT, bytes(7))
        self.assertEqual(c.ble_out[0].conn, None)    # every subscriber
        c._notify(a, A.CHAR_EVENT, bytes(22))
        self.assertEqual(len(c.ble_out), 1)
        self.assertEqual(c.ble_too_long, 1)
        c.ble_mtu(a, 25)
        c._notify(a, A.CHAR_EVENT, bytes(22))
        self.assertEqual(c.ble_out[-1].conn, a)

    # --- strength 3.5: the low byte within 64 messages ---

    def _many(self, n):
        c = make("strength", stored_attempts=400,
                 features=A.FB_PARAMETERS | A.FB_HISTORY | (1 << 23) |
                 (1 << 28) | (1 << 16) | (1 << 29))
        for _ in range(n):
            c.attempt()
            for _ in range(4):
                c.radiant_message()
        for _ in range(100):
            c.radiant_message()
        return c

    def _trace(self, c, messages):
        out = []
        for _ in range(messages):
            n = c.n + 1
            page, slot, _ = c._pick(n)
            out.append((n, c.sched["lb"].get(n), slot is not None, page))
        return out

    def _clashes(self, trace):
        seen = [(n, x) for n, x, _, _ in trace if x is not None]
        return [(m, x, n, y) for i, (m, x) in enumerate(seen)
                for n, y in seen[i + 1:]
                if n - m < A.LOW_BYTE_MSGS and x[0] == y[0] and
                x[1] != y[1] and x[1] & 0xFF == y[1] & 0xFF]

    def test_history_reply_waits_for_a_live_low_byte(self):
        c = self._many(260)
        c.attempt()                          # id 260, low byte 0x04
        live = c.attempts[-1]["attempt_id"]
        old = next(a for a in c.attempts if a["attempt_id"] == live - 256)
        c.tagged_q.extend((1, 1, p) for p in c._attempt_pages(old))
        trace = self._trace(c, 140)
        self.assertEqual(self._clashes(trace), [])
        sent = [x for _, x, tagged, _ in trace if tagged and x is not None]
        self.assertIn(("a", old["attempt_id"]), sent, "the reply never went")
        self.assertFalse(c.tagged_q)

    def test_history_reply_waits_for_the_attempt_in_progress(self):
        c = self._many(259)
        old = next(a for a in c.attempts if a["attempt_id"] == 3)
        c.begin_attempt()                    # 259 is about to finalize
        c.tagged_q.extend((1, 1, p) for p in c._attempt_pages(old))
        trace = self._trace(c, 10)
        self.assertTrue(c.tagged_q, "the stored head went with 259 coming")
        c.attempt()                          # 259
        trace += self._trace(c, 150)
        self.assertEqual(self._clashes(trace), [])
        self.assertFalse(c.tagged_q)

    def test_detail_of_a_displaced_head_is_dropped(self):
        c = self._many(10)
        old = c.attempts[3]
        c.tagged_q.extend((1, 1, p) for p in c._attempt_pages(old))
        while c.tagged_q and c.tagged_q[0][2][0] == 2:
            c._pick(c.n + 1)
        self.assertEqual(c.sched["reply"]["a"], old["attempt_id"])
        c.next_attempt = old["attempt_id"] + 256   # unforeseen, same byte
        c.attempt()
        trace = self._trace(c, 40)
        self.assertFalse(c.tagged_q, "the stale detail was not dropped")
        stored = [p for _, _, tagged, p in trace if tagged and p[0] != 34]
        self.assertEqual(stored, [], "a detail joined the wrong head")

    def test_low_byte_rule_quiet_without_collisions(self):
        c = self._many(20)
        c.tagged_q.extend((1, 1, p) for p in c._attempt_pages(c.attempts[5]))
        trace = self._trace(c, 6)
        self.assertFalse(c.tagged_q)
        self.assertEqual(self._clashes(trace), [])

    # --- the procedure pool's referenced rule ---

    def test_dropper_release_is_referenced(self):
        c = make("dropper")
        ctl = radiant(c)
        run(c, ctl, {"opcode": A.OP_DROPPER_RELEASE, "release_kind": 0,
                     "argument": 0xFFFF})
        rp = c.release_proc
        self.assertIsNotNone(rp)
        self.assertTrue(c.kind_proc_referenced(rp))
        c.motion = None
        c.last_proc = None
        for s in c.used_slots():
            s.results.clear()
            s.ble_seqs.clear()
        self.assertTrue(c.proc_referenced(rp))
        run(c, ctl, {"opcode": A.OP_HOLD})
        self.assertIsNone(c.release_proc)
        self.assertFalse(c.kind_proc_referenced(rp))
        self.assertFalse(c.proc_referenced(None))


class LostAnswerAskTests(unittest.TestCase):
    """A lost tagged answer asked for again (actuator 14.3, owner ruling 67,
    2026-12-21), as the C controller does (radiant_act_ctl_ask())."""

    STEP = {"opcode": A.OP_STEP, "request_sequence": 1, "steps": 1}

    @staticmethod
    def _broadcast(state, slot, counter):
        """An untagged page 33 (a forger's, or the component's rotation)."""
        return bytes([A.PAGE_STATUS, (state & 0x0F) | (slot << 4),
                      counter & 0xFF, (counter >> 8) & 0xFF, 0, 100, 0, 0xF0])

    def _hand(self):
        """A paired controller driven by hand: nothing reaches the component."""
        c = make("suspension")
        ctl = radiant(c)
        ctl.component = None
        return c, ctl

    def test_lost_completed_answer_asked_again(self):
        c = make("suspension")
        ctl = radiant(c)
        n = ctl.counter
        c.radiant_receive(ctl.command(self.STEP))
        lost = 0
        for _ in range(16):
            tx = c.radiant_message()
            f = A.decode_page(0, tx.packets[0])
            if len(tx.packets) == 2 and tx.page == A.PAGE_STATUS and \
                    f["procedure"] == n & 0xFFFF and f["state"] in A.TERMINAL:
                lost += 1                   # the completed burst: lost
            else:
                ctl.hear(tx)
            c.advance(250)
        self.assertEqual(lost, 1)
        self.assertEqual(c.setting, 1)
        self.assertNotEqual((ctl.results.get(n) or (None,))[0], A.COMPLETED)
        self.assertTrue(ctl.outstanding[n].get("ask"), "the broadcast marked it")
        asked = ctl.ask()
        self.assertIsNotNone(asked)
        self.assertEqual(asked[0], n)
        ctl.pump()
        self.assertEqual(ctl.results[n][0], A.COMPLETED)
        self.assertEqual(c.setting, 1)                 # answered, never run again
        for _ in range(8):
            ctl.hear(c.radiant_message())
            c.advance(250)
        self.assertIsNone(ctl.ask(), "no ask after the result")

    def test_asks_are_bounded_and_spaced(self):
        c, ctl = self._hand()
        n = ctl.counter
        ctl.command(self.STEP)                         # never delivered
        page = self._broadcast(A.COMPLETED, ctl.slot, n)
        times = []
        for _ in range(200):
            ctl.hear(page)
            asked = ctl.ask()
            if asked is not None:
                self.assertEqual(asked[0], n)
                times.append(c.clock.now)
            c.clock.advance(50)
        self.assertEqual(len(times), A.RadiantController.ASKS)
        for a, b in zip(times, times[1:]):
            self.assertGreaterEqual(b - a, A.RadiantController.ASK_GAP_MS)

    def test_ask_age_saturates_past_retransmission(self):
        c, ctl = self._hand()
        n = ctl.counter
        ctl.command(self.STEP)
        c.clock.advance(3000)
        self.assertIsNone(ctl.retransmit(n))           # past 2.52 s
        ctl.hear(self._broadcast(A.COMPLETED, ctl.slot, n))
        counter, burst = ctl.ask()
        self.assertEqual(counter, n)
        self.assertEqual(burst[7], A.MAX_AGE_SO_FAR)
        self.assertEqual(A.from_le(burst[3:7]), n)

    def test_no_ask_without_cause(self):
        c, ctl = self._hand()
        n = ctl.counter
        ctl.command(self.STEP)
        # a non-terminal state, another slot, another procedure: no mark
        ctl.hear(self._broadcast(A.EXECUTING, ctl.slot, n))
        ctl.hear(self._broadcast(A.COMPLETED, (ctl.slot + 1) & 0x0F, n))
        ctl.hear(self._broadcast(A.COMPLETED, ctl.slot, n + 1))
        self.assertIsNone(ctl.ask())
        # a terminal tagged answer already came: nothing to ask
        ctl.results[n] = (A.COMPLETED, 0)
        ctl.hear(self._broadcast(A.COMPLETED, ctl.slot, n))
        self.assertIsNone(ctl.ask())
        # sent under another session id: not asked in this one
        del ctl.results[n]
        ctl.outstanding[n]["sid"] = (ctl.session_id or 0) ^ 1
        ctl.hear(self._broadcast(A.COMPLETED, ctl.slot, n))
        self.assertIsNone(ctl.ask())
        # a page 35 press is never asked (no page 32 command to repeat)
        r = ctl.counter
        ctl.ri(0, 0, 0)
        ctl.hear(self._broadcast(A.COMPLETED, ctl.slot, r))
        self.assertIsNone(ctl.ask())


class StandbyGridPhaseTests(unittest.TestCase):
    """The standby grid heard at 8190 counts: one slot in 30, always the same
    one. Whatever the slot (all 30 phases), each page of 13.3 and 28.1 is met
    (bench 2026-12-22; apps/equipment/tests/grid is the C side). The tagged
    answers, one slot each, are taken as heard here: when they go again is
    the C core's, and tested there."""

    PHASES = A.STANDBY_EVERY

    @staticmethod
    def _slot(c):
        tx = c.radiant_slot()
        c.clock.advance(c.observer_period_ms() / A.STANDBY_EVERY)
        return tx

    def _slots(self, c, n):
        return [self._slot(c) for _ in range(n)]

    def _missed(self, slots, wanted):
        """The phases that meet no frame for which wanted(frame) is true."""
        return [ph for ph in range(self.PHASES)
                if not any(tx is not None and len(tx.packets) == 1 and
                           wanted(tx.packets[0])
                           for tx in slots[ph::self.PHASES])]

    def _pair(self, phase, x_auth):
        """A window and a pairer that hears one slot in 30. (pairer, c)"""
        c = make("gear_changer", gear_count=11,
                 section28=S28.ComponentSection28(x_auth=x_auth))
        self._slots(c, 7)
        c.open_window(A.WINDOW_REMOTE)
        p = S28.RadiantPairer(c.clock, A.WINDOW_REMOTE,
                              kind=A.KIND_GEAR_CHANGER)
        p.candidate(c.devnum)
        asked = False
        for k in range(80 * A.STANDBY_EVERY):
            tx = self._slot(c)
            if k % A.STANDBY_EVERY == phase and tx is not None and \
                    len(tx.packets) == 1:
                p.hear(c.devnum, tx.packets[0])
                frame = p.next_reply()
                if frame is not None:
                    c.radiant_receive(frame)
                    p.acked(True)
                if p.state == "confirming" and not asked:
                    asked = True
                    ctl = A.RadiantController(p.k_slot, p.slot, c.device_type,
                                              c.devnum, c.clock)
                    ctl.session_id = c.session_id
                    p.request_sent(c.session_id, ctl.counter)
                    c.radiant_receive(ctl.command(REQUEST))
                    p.answered(not c.slots[p.slot].pending)
            p.tick()
            if p.state in ("failed", "table full") or (
                    p.state == "joined" and
                    (not x_auth or p.k_bcast is not None)):
                break
        return p, c

    def test_result_heard_at_every_phase(self):
        for phase in range(self.PHASES):
            with self.subTest(phase=phase):
                p, c = self._pair(phase, x_auth=False)
                self.assertEqual(p.state, "joined")
                self.assertEqual(c.pair_counts["completed"], 1)

    def test_root_heard_at_every_phase(self):
        for phase in range(self.PHASES):
            with self.subTest(phase=phase):
                p, c = self._pair(phase, x_auth=True)
                self.assertEqual(p.state, "joined")
                self.assertEqual(p.k_bcast, c.s28.k_bcast)

    def test_page48_heard_at_every_phase(self):
        for kind in ("dropper", "suspension", "gear_changer"):
            with self.subTest(kind=kind):
                c = make(kind)
                self._slots(c, 400)
                c.wake48 = True                     # a new session, a wake
                slots = self._slots(c, 2 * A.STANDBY_EVERY)
                self.assertEqual(self._missed(slots, lambda f: f[0] == 48), [])

    def test_page33_broadcast_heard_at_every_phase(self):
        # the command at each slot of a step: its page 33 starts anywhere
        for at in range(self.PHASES):
            with self.subTest(at=at):
                c = make("suspension")
                ctl = radiant(c)
                self._slots(c, 300 + at)
                n = ctl.counter
                c.radiant_receive(ctl.command({"opcode": A.OP_SET_POSITION,
                                               "semantic": 2}))
                slots = self._slots(c, 12 * A.STANDBY_EVERY)
                tagged = [tx for tx in slots
                          if tx is not None and tx.tagged_to is not None]
                self.assertTrue(tagged)
                self.assertTrue(all(len(tx.packets) == 2 for tx in tagged))

                def completed(f, n=n):
                    return f[0] == 33 and f[1] & 0x0F == A.COMPLETED and \
                        A.from_le(f[2:4]) == n & 0xFFFF
                self.assertEqual(self._missed(slots, completed), [])

    def test_page34_heard_at_every_phase(self):
        for at in range(self.PHASES):
            with self.subTest(at=at):
                c = make("suspension")
                self._slots(c, 300 + at)
                c.log_event(A.EV_CALIBRATION, [0, 0])
                slots = self._slots(c, 10 * A.STANDBY_EVERY)
                self.assertEqual(self._missed(slots, lambda f: f[0] == 34), [])

    def test_page48_not_lost_behind_queued_pages(self):
        """13.3: page 48 at least every 128 messages, also when a page 33
        or 34 takes the very message that makes it due."""
        c = make("suspension")
        starts, last = [], None
        for m in range(600):
            if m % 64 in (62, 63):
                c.log_event(A.EV_CALIBRATION, [0, 0])
            tx = c.radiant_message()
            if tx.page == 48 and last != 48:
                starts.append(m)
            last = tx.page
        self.assertGreaterEqual(len(starts), 4)
        self.assertTrue(all(b - a <= 136 for a, b in
                            zip(starts, starts[1:])), starts)

    def test_new_state_cuts_a_step_short(self):
        """New state in the next slot, and for a whole step of its own."""
        for at in range(1, self.PHASES):
            with self.subTest(at=at):
                c = make("gear_changer", gear_count=11, gear=4)
                c.radiant_slot()
                self._slots(c, 300)
                c.wake48 = True
                self.assertEqual(self._slots(c, at)[-1].page, 48)
                c.gear = 5
                slots = self._slots(c, A.STANDBY_EVERY)
                want = bytes(c.page1())
                self.assertEqual([bytes(tx.packets[0]) for tx in slots],
                                 [want] * A.STANDBY_EVERY)

    def test_no_page60_after_its_window(self):
        """Closed at each slot of two messages: the frame held goes too."""
        for at in range(2 * self.PHASES):
            with self.subTest(at=at):
                c = make("gear_changer", gear_count=11)
                c.open_window(A.WINDOW_REMOTE)
                before = self._slots(c, 4 * A.STANDBY_EVERY + at)
                self.assertIn(60, [tx.page for tx in before])
                c.window_until = c.now
                after = self._slots(c, 6 * A.STANDBY_EVERY)
                self.assertEqual(c.window, A.WINDOW_CLOSED)
                self.assertNotIn(60, [tx.page for tx in after])


if __name__ == "__main__":
    unittest.main()
