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


def ble(c, address="C0FFEE000001", window=A.WINDOW_APP, request=True):
    c.open_window(window)
    ctl = A.BleController(c, address, bonded=False)
    assert ctl.pair() >= 0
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

    def test_observer_private_query(self):
        c = make("suspension")
        app = ble(c)
        app.send({"opcode": A.OP_ADD_CONTROLLER, "role": A.ROLE_OBSERVER,
                  "transport": A.TRANSPORT_RADIANT, "k_slot": KEY2.hex()})
        slot = app.last["cp"]["slot"]
        obs = A.RadiantController(KEY2, slot, c.device_type, c.devnum, c.clock,
                                  component=c)
        obs.send(REQUEST)
        query = bytes([0, 0xFF, 0xFF, 0x7F, 0x01, 0x01, 0x40]).hex()
        self.assertEqual(run(c, obs, {"opcode": A.OP_QUERY, "query": query}),
                         (A.REJECTED, A.R_NOT_PERMITTED))
        public = bytes([0xFF, 0xFF, 0xFF, 0xFF, 1, 52, 1]).hex()
        self.assertEqual(run(c, obs, {"opcode": A.OP_QUERY, "query": public})[0],
                         A.COMPLETED)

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
        app = ble(c)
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

    def test_override_timeout(self):
        c = make("suspension")
        rider = radiant(c)
        c.params[A.P_OVERRIDE_TIMEOUT] = 5
        c.mode = A.MODE_AUTOMATIC
        run(c, rider, {"opcode": A.OP_STEP, "request_sequence": 1, "steps": 1})
        c.advance(5001)
        self.assertEqual(events(c, A.EV_OVERRIDE_ENDED)[-1][4], 0)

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
        app = ble(c)                                  # 1 config app
        app.send({"opcode": A.OP_ADD_CONTROLLER, "role": A.ROLE_HEAD_UNIT,
                  "transport": A.TRANSPORT_RADIANT, "k_slot": KEY2.hex()})
        self.assertEqual(app.last["cp"]["result"], A.CP_SUCCESS)
        app.send({"opcode": A.OP_ADD_CONTROLLER, "role": A.ROLE_HEAD_UNIT,
                  "transport": A.TRANSPORT_RADIANT, "k_slot": KEY3.hex()})
        self.assertEqual(app.last["cp"]["result"], A.CP_FAILED)    # 28
        self.assertEqual(c.room_for(A.ROLE_RIDER), 2)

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
        self.assertEqual(len({t.page for t in out[1:]}), 1)


class SleepPowerTests(unittest.TestCase):
    def test_session_through_sleep_and_power_loss(self):
        c = make("aero")
        ctl = radiant(c)
        sid = c.session_id
        c.sleep()
        c.wake()
        self.assertEqual(c.session_id, sid)
        self.assertEqual(run(c, ctl, {"opcode": A.OP_LOCK})[0], A.EXECUTING)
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
        app.send({"opcode": A.OP_SET_PARAMETER, "parameter": 18, "value": 1})
        self.assertEqual(app.result(A.OP_SET_PARAMETER)[0], A.REJECTED)

    def test_get_parameter_over_radiant_is_tagged(self):
        c = make("suspension")
        app = ble(c)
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
        app.send({"opcode": 0x2D})
        self.assertEqual(app.last["cp"]["result"], A.CP_NOT_SUPPORTED)
        self.assertEqual(app.result(0x2D), (A.REJECTED, A.R_NOT_SUPPORTED))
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
    return ctl


def press(ctl, control, action, press_id, age_10ms=0):
    return ctl.send({"opcode": A.OP_INPUT, "request_sequence": 0,
                     "control_id": control, "function": 0, "action": action,
                     "press_id": press_id, "press_age_10ms": age_10ms})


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

    def test_teach(self):
        c, ctl = self.gc()
        other = lever(c, KEY2)
        c.local_teach(0)
        self.assertEqual(c.mode, A.MODE_SETUP)
        n = press(other, 0, A.ACT_PRESSED, 1)
        self.assertEqual(other.results[n], (A.BLOCKED, A.R_MODE))
        c.local_teach(1)
        press(ctl, 0, A.ACT_PRESSED, 1)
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
        self.assertEqual(c.target, 33)

    def test_battery_refuses_increases(self):
        c = make("fan", battery=50, low_battery=60)
        ctl = radiant(c)
        self.assertEqual(run(c, ctl, {"opcode": A.OP_MOVE_TO, "target": 40}),
                         (A.BLOCKED, A.R_BATTERY))

    def test_always_stationary(self):
        c = make("fan")
        self.assertEqual(c.activity, A.STATIONARY)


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


# --------------------------------------------------------------------------
# Section 28: the stable frames, and the hooks for the rest
# --------------------------------------------------------------------------

class Section28FrameTests(unittest.TestCase):
    def test_selectors(self):
        pub = bytes(range(32))
        kinds = [A.decode_pairing_frame(A.encode_key_frame(60, 3, pub))["frame"],
                 A.decode_pairing_frame(A.encode_key_frame(61, 0, pub))["frame"],
                 A.decode_pairing_frame(A.encode_root_frame(2, bytes(24)))["frame"],
                 A.decode_pairing_frame(A.encode_pairing_result(0, 1, 5))["frame"]]
        self.assertEqual(kinds, ["key", "key", "root", "result"])
        with self.assertRaises(ValueError):
            A.encode_key_frame(60, 0, pub)
        with self.assertRaises(ValueError):
            A.encode_key_frame(61, 6, pub)

    def test_bad_key_set_check(self):
        pub = bytes(range(32))
        asm = A.KeySetAssembler(61)
        frames = [bytearray(A.encode_key_frame(61, i, pub)) for i in range(6)]
        frames[5][7] ^= 1
        got = [asm.feed(bytes(f)) for f in frames]
        self.assertIs(got[-1], False)

    def test_subpage3_layout(self):
        data = A.encode_page(0, {"subpage": 3, "w": 4, "message_index": 70000},
                             page=49)
        self.assertEqual(data.hex(), "3103047011010000")
        self.assertEqual(A.decode_page(0, data)["message_index"], 70000)

    def test_beacon_from_state(self):
        c = make("gear_changer", table_size=4, gear_count=11)
        c.open_window(A.WINDOW_REMOTE)
        d = A.decode_pairing_frame(c.pairing_beacon())
        self.assertEqual((d["kind"], d["window"], d["room"], d["x_auth"]),
                         (A.KIND_GEAR_CHANGER, A.WINDOW_REMOTE, 3, 0))


class Section28HookTests(unittest.TestCase):
    def test_off_by_default(self):
        c = make("tire")
        c.open_window(A.WINDOW_REMOTE)
        pages = [c.radiant_message().packets[0] for _ in range(700)]
        self.assertFalse([p for p in pages if p[0] == 60])
        self.assertFalse([p for p in pages if p[0] == 49 and p[1] == 3])
        self.assertTrue(all(p[7] == 0xFF for p in pages if p[0] == 1))
        self.assertEqual(A.decode_page(c.kind, c.page49(1))["x_auth"], 0)
        c.radiant_receive(A.encode_key_frame(61, 0, bytes(32)))
        self.assertEqual(c.pair_counts["ignored"], 1)

    def test_a_hook_drives_the_component(self):
        class Hooks(A.Section28Hooks):
            def __init__(self):
                self.opened = self.closed = 0
                self.got = []

            def window_opened(self, c):
                self.opened += 1

            def window_closed(self, c):
                self.closed += 1

            def pick(self, c, n):
                return c.pairing_beacon() if c.window and n % 2 else None

            def receive(self, c, data):
                self.got.append(data)

            def keeps_awake(self, c):
                return c.window != A.WINDOW_CLOSED

            def x_auth_declared(self, c):
                return True

            def page1_byte7(self, c, page):
                return 0x5A

            def subpage3(self, c):
                return {"w": 4, "message_index": 9}

        hooks = Hooks()
        c = make("dropper", section28=hooks)
        self.assertEqual(c.radiant_message().packets[0][0], 48)
        self.assertEqual(bytes(c.radiant_message().packets[0][:2]), b"\x31\x03")
        c.open_window(A.WINDOW_REMOTE)
        c.awake_until = c.now - 1
        self.assertFalse(c.standby)
        pages = [c.radiant_message().packets[0] for _ in range(20)]
        self.assertGreaterEqual(sum(1 for p in pages if p[0] == 60), 8)
        self.assertTrue(all(p[7] == 0x5A for p in pages if p[0] == 1))
        self.assertEqual(A.decode_page(c.kind, c.page49(1))["x_auth"], 1)
        c.radiant_receive(A.encode_key_frame(61, 0, bytes(32)))
        self.assertEqual(len(hooks.got), 1)
        self.assertGreaterEqual(c.pair_radiant(KEY1), 0)
        self.assertEqual((hooks.opened, hooks.closed), (1, 1))


if __name__ == "__main__":
    unittest.main()
