#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The owner rulings of 2026-12-19 in the reference model (ant_component.py),
beside radiant/tests/act/src/test_act_rulings.c and
radiant/tests/act_motion/src/test_motion.c:

- the motion in flight when a lock, a degrading fault or a low battery
  arrives: the kind's choice for the least damage (a shift finishes), and in
  the end the manufacturer's (motion_policy);
- page 48 trust: a new session id is a candidate until a tagged answer under
  it confirms it; a command refused *stale session* is resent only then;
- the communication-loss keep-alive: any role that may command motion while
  riding keeps *safe position after T* from firing;
- RadiantController's persist hook reserves counter blocks before use.
"""

from __future__ import annotations

import importlib.util
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent


def _load(name):
    if name in sys.modules:
        return sys.modules[name]
    spec = importlib.util.spec_from_file_location(name, HERE / (name + ".py"))
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


A = _load("ant_component")
KEY = bytes(range(16))
REQUEST = {"opcode": A.OP_REQUEST_CONTROL, "description_revision": 0xFF,
           "battery": 90, "battery_status": 0}
STEP = {"opcode": A.OP_STEP, "request_sequence": 1, "steps": 1}


def make(kind, **cfg):
    return A.make_component(kind, clock=A.FakeClock(1000.0), **cfg)


def paired(c, role=None, request=True, **kw):
    if role is None:
        c.open_window(A.WINDOW_REMOTE)
        index = c.pair_radiant(KEY)
    else:
        index = c.pair_radiant(KEY, route=A.ROUTE_APP, role=role)
    assert index >= 0, index
    ctl = A.RadiantController(KEY, index, c.device_type, c.devnum, c.clock,
                              component=c, **kw)
    if request:
        n = ctl.send(REQUEST)
        assert ctl.results[n][0] == A.COMPLETED, ctl.results[n]
    return ctl


def drain(c, n=16):
    """The component's next messages, heard by nobody."""
    return [c.radiant_message() for _ in range(n)]


def page48(c, sid=None):
    c.wake48 = True
    for _ in range(64):
        tx = c.radiant_message()
        if tx.page == A.PAGE_DISCOVERY:
            page = bytearray(tx.packets[0])
            if sid is not None:
                page[2:6] = sid.to_bytes(4, "little")
            return bytes(page)
    raise AssertionError("no page 48")


def forged_stale(c, ctl, counter):
    return A.encode_page(0, {"state": A.REJECTED, "slot": ctl.slot,
                             "procedure": counter & 0xFFFF,
                             "reason": A.R_STALE_SESSION,
                             "progress": 0xFF, "remaining": 0xFF,
                             "seq": c.seq, "reason_class": A.CR_NONE},
                         page=A.PAGE_STATUS)


class MotionInFlightTests(unittest.TestCase):
    """Ruling 1: least damage, per kind; the manufacturer may override."""

    def shift_then(self, event, policy=None):
        c = make("gear_changer", gear_count=11, gear=4)
        if policy is not None:
            c.motion_policy = policy
        ctl = paired(c)
        n = ctl.send({"opcode": A.OP_GC_SET_GEAR, "gear": 7})
        c.advance(10)
        self.assertIsNotNone(c.motion)
        event(c)
        c.advance(2000)
        return c, ctl, n

    def test_a_shift_finishes_under_lock_fault_and_low_battery(self):
        for name, event in (("lock", lambda c: c.lock_now()),
                            ("fault", lambda c: c.raise_fault(severity=2)),
                            ("battery", lambda c: c.set_battery(1))):
            with self.subTest(name):
                c, ctl, n = self.shift_then(event)
                self.assertEqual(c.gear, 7)
                self.assertEqual(ctl.result(n)[0], A.COMPLETED)

    def test_the_manufacturer_may_stop_a_shift(self):
        seen = []

        def stop(component, proc, reason, kind_default):
            seen.append((reason, kind_default))
            return False

        c, ctl, n = self.shift_then(lambda c: c.lock_now(), stop)
        self.assertEqual(seen, [(A.R_LOCKED, True)])
        self.assertLess(c.gear, 7)
        self.assertEqual(ctl.result(n), (A.FAILED, A.R_LOCKED))

    def test_a_tire_change_stops(self):
        """A tire change stops under the lock or a fault: a pressure held is
        safe, one driven on through a fault is not."""
        c = make("tire")
        self.assertFalse(c.motion_survives(None, A.R_FAULT))
        self.assertFalse(c.motion_survives(None, A.R_LOCKED))


class PageFortyEightTrustTests(unittest.TestCase):
    """Ruling 2: forged page 48 and refusal no longer run a command twice;
    a genuine restart still resends, after Request Control."""

    def test_forged_page48_does_not_run_a_step_twice(self):
        c = make("suspension")
        ctl = paired(c)
        real = ctl.session_id
        n = ctl.counter
        c.radiant_receive(ctl.command(STEP))
        drain(c)                                   # its answer is lost
        c.advance(300)
        self.assertEqual(c.setting, 1)
        self.assertNotIn(n, ctl.results)
        ctl.hear(forged_stale(c, ctl, n))
        ctl.hear(page48(c, real ^ 0x5A5A5A5A))     # a forged id
        self.assertFalse(ctl.confirmed)
        self.assertIn(n, ctl.held)
        self.assertIsNone(ctl.retransmit(n))
        ctl.hear(page48(c))                        # the real id back
        self.assertEqual(ctl.session_id, real)
        ctl.send(REQUEST)                          # tagged: confirmed
        self.assertTrue(ctl.confirmed)
        self.assertEqual(ctl.held, [])
        self.assertIn(n, ctl.outstanding)          # asked under its counter
        ctl.retransmit(n)
        ctl.pump()
        c.advance(300)
        self.assertEqual(c.setting, 1)             # ran once
        self.assertEqual(ctl.result(n)[0], A.COMPLETED)

    def test_answered_command_is_not_marked_stale(self):
        c = make("suspension")
        ctl = paired(c)
        n = ctl.send(STEP)
        ctl.hear(forged_stale(c, ctl, n))
        self.assertEqual(ctl.stale, [])

    def test_restart_resends_after_request_control(self):
        c = make("suspension")
        ctl = paired(c)
        c.power_loss()
        n = ctl.counter
        c.radiant_receive(ctl.command(STEP))
        stale = p48 = None
        for tx in drain(c, 40):
            if tx.page == A.PAGE_DISCOVERY and p48 is None:
                p48 = tx.packets[0]
            if tx.page == A.PAGE_STATUS and len(tx.packets) == 1:
                stale = tx.packets[0]
        self.assertIsNotNone(stale)
        ctl.hear(stale)
        ctl.hear(p48)
        self.assertEqual(ctl.session_id, c.session_id)
        self.assertIn(n, ctl.held)
        c.advance(300)
        self.assertEqual(c.setting, 0)             # not resent yet
        ctl.send(REQUEST)
        c.advance(300)
        self.assertEqual(c.setting, 1)             # resent once confirmed
        self.assertEqual(ctl.held, [])

    def test_stale_request_control_goes_at_once(self):
        """Request Control is not held: the new session refuses everything
        before it, and its tagged answer is the confirmation."""
        c = make("suspension")
        ctl = paired(c)
        c.power_loss()
        n = ctl.counter
        c.radiant_receive(ctl.command(REQUEST))
        stale = p48 = None
        for tx in drain(c, 40):
            if tx.page == A.PAGE_DISCOVERY and p48 is None:
                p48 = tx.packets[0]
            if tx.page == A.PAGE_STATUS and len(tx.packets) == 1:
                stale = tx.packets[0]
        ctl.hear(stale)
        ctl.hear(p48)
        ctl.pump()
        self.assertTrue(ctl.confirmed)
        self.assertEqual(ctl.held, [])
        self.assertNotIn(n, ctl.outstanding)
        self.assertEqual(ctl.results[ctl.counter - 1][0], A.COMPLETED)


class KeepAliveTests(unittest.TestCase):
    """Ruling 3: any role that may command motion while riding."""

    def falls_back(self, role):
        c = make("aero", comm_loss=A.COMM_SAFE_AFTER_T, comm_loss_t_s=2)
        ctl = paired(c, role=role)
        fell = False
        for _ in range(8):
            ctl.send({"opcode": A.OP_QUERY, "command_type": 1,
                      "serial": 0xFFFF, "descriptor_1": 0xFF,
                      "descriptor_2": 0xFF, "page": 1, "times": 1})
            c.advance(1000)
            fell = fell or c.at_fallback
        return fell

    def test_roles(self):
        for role, falls in ((A.ROLE_RIDER, False), (A.ROLE_HEAD_UNIT, False),
                            (A.ROLE_COORDINATOR, False),
                            (A.ROLE_CONFIG_APP, True),
                            (A.ROLE_SERVICE, True)):
            with self.subTest(role=role):
                self.assertEqual(self.falls_back(role), falls)


class PersistTests(unittest.TestCase):
    """B1: a block of counters is stored before any of it is used."""

    def test_blocks_reserved_before_use(self):
        stored = []
        c = make("suspension")
        ctl = paired(c, request=False, persist=stored.append)
        first = ctl.counter
        for _ in range(A.RadiantController.RESERVE_BLOCK + 1):
            ctl.command({"opcode": A.OP_STOP})
        self.assertEqual(stored, [first + 64, first + 128])
        self.assertTrue(all(n < stored[-1] for n in ctl.outstanding))

    def test_a_failed_store_uses_no_counter(self):
        def fail(end):
            raise OSError("disk full")

        c = make("suspension")
        ctl = paired(c, request=False, persist=fail)
        first = ctl.counter
        with self.assertRaises(OSError):
            ctl.command({"opcode": A.OP_STOP})
        self.assertEqual(ctl.counter, first)
        self.assertEqual(ctl.outstanding, {})


if __name__ == "__main__":
    unittest.main()
