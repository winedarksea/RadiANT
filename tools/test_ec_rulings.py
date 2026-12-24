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
- RadiantController's persist hook reserves counter blocks before use;
- the fourth batch (R10-R16): strength page 1 in a pairing window, the tire
  at rest after a failed change and its leak effort, *request present* is
  an outstanding change, communication loss holds what the rider chose,
  STOP and CANCEL never freeze a motion part way, the first press after a
  restart is delivered, a lost battery reading reports low and refuses
  nothing; and the triage fixes (aero basis and jam, dropper reason 29);
- rulings 22-24 and the accepted follow-ups: no fault in the battery part
  that is not the battery's, no press of unknown fate sent again, the
  powered dropper's STOP keeps, an estimated aero element unknown from the
  first boot, page 60 held over a standby step, the room kept checked on
  Set Controller Role, and RACP *within range* on events not supported;
- review d55671e7 findings 01, 02, 07 and 08: the aero fallback under STOP,
  the fault rule on a STOP's return, the settled position carried through
  a return (aero and the powered dropper), and the tire's leak effort on a
  real sensor and through a pause to cool.
- owner ruling 43 (2026-12-19): a low battery is a warning the rider may
  override; a critical one keeps the element at its fallback, refuses the
  rider's moves, and keeps *at fallback* through any command, STOP
  included; a lost reading is not critical; the component acts on a level
  when it is reached, not at every reading;
- owner ruling 83 (2026-12-22): after a communication-loss fallback the
  component's own automation, moving it away, ends *at fallback*; the timer
  still waits for a controller whose role may command motion;
- owner rulings 88 and 89 (2026-12-22): a move made at the component (the
  aero element's button and lock control, the fan's knob) ends *at
  fallback* as its automation's does, and both end it after a battery-only
  fallback too, once the battery is no longer critical.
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
        paired(c)               # the rider's, heard once: the one to lose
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


STOP = {"opcode": A.OP_STOP}


def move(ctl, target):
    return ctl.send({"opcode": A.OP_MOVE_TO, "target": target})


class StrengthPageOneTests(unittest.TestCase):
    """R10: page 1 up to three messages late only in a pairing window."""

    class Page60(A.Section28Hooks):
        def __init__(self, window):
            self.win = {"state": "taking"} if window else None
            self.msg = 0

        def pick(self, component, n):
            self.msg += 1
            return bytes([60] + [0] * 7) if self.msg % 2 == 0 else None

    def worst_gap(self, window):
        c = make("strength")
        c.s28 = self.Page60(window)
        gap = worst = 0
        for n in range(1, 400):
            page = c._pick(n)[0]
            gap = 0 if page[0] == 1 else gap + 1
            worst = max(worst, gap)
        return worst

    def test_outside_a_window_two(self):
        self.assertEqual(self.worst_gap(False), 2)

    def test_inside_a_window_three(self):
        self.assertLessEqual(self.worst_gap(True), 3)


class TireRestTests(unittest.TestCase):
    """R11: no target restored, no endless retry; the leak effort."""

    @staticmethod
    def ref(name, **kw):
        return _load("ec_reference").build(name, clock=A.FakeClock(1000.0),
                                           **kw)

    def test_leak_effort_zero_stops_at_once(self):
        c = self.ref("tire-reservoir")
        c.leak_effort_ms = 0.0
        ctl = paired(c)
        n = ctl.send({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 4000})
        c.advance(1000)
        c.leak_rate = 150.0
        c.advance(100)
        self.assertEqual(ctl.result(n), (A.FAILED, A.R_LEAK))
        self.assertIn(A.EV_TIRE_PUNCTURE,
                      [A.decode_page(0, e)["code"] for e in c.event_ring])
        self.assertIsNone(c.target)
        self.assertFalse(c.target_set)
        c.advance(60000)
        self.assertIsNone(c.motion if c.motion is None or c.motion.terminal
                          else c.motion.state)     # Maintain does not retry

    def test_low_battery_holds_the_pressure(self):
        c = self.ref("tire-reservoir")
        ctl = paired(c)
        ctl.send({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 4000})
        c.advance(500)
        c.set_battery(1)
        self.assertEqual(c.target, int(round(c.pressure)))

    def test_validity_follows_5_3(self):
        c = self.ref("tire-reservoir")
        self.assertEqual(c.validity(), A.V_VALID)
        c.measure(valid=False)
        self.assertEqual(c.validity(), A.V_UNAVAILABLE)
        c.raise_fault(*A.TIRE_FAULT_SENSOR)
        self.assertEqual(c.validity(), A.V_FAULTED)


class RequestPresentTests(unittest.TestCase):
    """R12: set only while a requested change is outstanding."""

    def test_clears_when_the_move_ends(self):
        for kind, cmd in (("aero", {"opcode": A.OP_MOVE_TO, "target": 50}),
                          ("suspension", {"opcode": A.OP_SET_POSITION,
                                          "semantic": 2})):
            with self.subTest(kind):
                c = make(kind)
                ctl = paired(c)
                ctl.send(cmd)
                c.advance(10)
                p1 = A.decode_page(c.kind, c.page1())
                self.assertEqual(p1["request_present"], 1)
                c.advance(3000)
                p1 = A.decode_page(c.kind, c.page1())
                self.assertEqual(p1["request_present"], 0)


class CommLossHoldsTests(unittest.TestCase):
    """R13: a released passive post stays released at T."""

    def test_released_post_stays_released(self):
        c = make("dropper", comm_loss=A.COMM_SAFE_AFTER_T, comm_loss_t_s=2)
        ctl = paired(c)
        n = ctl.send({"opcode": A.OP_DROPPER_RELEASE,
                      "release_kind": A.REL_LATCHED, "argument": 0xFFFF})
        self.assertEqual(ctl.result(n)[0], A.EXECUTING)
        c.advance(5000)
        self.assertNotEqual(c.release, 0)
        self.assertIs(c.release_proc.state, A.EXECUTING)


class StopPolicyTests(unittest.TestCase):
    """R14: STOP never leaves a motion part way by default."""

    def test_aero_move_returns(self):
        c = make("aero")
        ctl = paired(c)
        move(ctl, 100)
        c.advance(500)
        ctl.send(STOP)
        self.assertEqual(c.motion.slot, A.COMPONENT)
        self.assertEqual(c.target, 0)
        c.advance(2000)
        self.assertEqual(c.position, 0.0)
        self.assertIsNone(c.target)

    def test_aero_lock_motion_finishes(self):
        c = make("aero")
        ctl = paired(c)
        move(ctl, 100)
        c.advance(1500)
        ctl.send({"opcode": A.OP_LOCK})
        c.advance(300)
        self.assertEqual(c.lock, A.LOCK_MOVING)
        ctl.send(STOP)
        c.advance(2000)
        self.assertIn(c.lock, (A.LOCK_VERIFIED, A.LOCK_NOT_VERIFIED))

    def test_aero_keep_on_the_lock_unlocks(self):
        c = make("aero")
        c.stop_policy = lambda comp, proc, default: A.STOP_KEEP
        ctl = paired(c)
        move(ctl, 100)
        c.advance(1500)
        ctl.send({"opcode": A.OP_LOCK})
        c.advance(300)
        at = c.position
        ctl.send(STOP)
        c.advance(2000)
        self.assertEqual(c.lock, A.LOCK_UNLOCKED)
        self.assertFalse(c.locked)
        self.assertEqual(c.position, at)

    def test_aero_finish_return_on_the_lock_returns(self):
        c = make("aero")
        c.stop_policy = lambda comp, proc, default: A.STOP_FINISH_RETURN
        ctl = paired(c)
        move(ctl, 100)
        c.advance(1500)
        ctl.send({"opcode": A.OP_LOCK})
        c.advance(300)
        ctl.send(STOP)
        self.assertEqual(c.lock, A.LOCK_UNLOCKED)
        self.assertEqual(c.target, 100, "back, not on to the lock position")
        c.advance(3000)
        self.assertEqual(c.position, 100.0)

    def test_suspension_returns(self):
        c = make("suspension")
        ctl = paired(c)
        start = c.setting
        n = ctl.send({"opcode": A.OP_SET_POSITION, "semantic": 2})
        c.advance(50)
        ctl.send(STOP)
        self.assertEqual(ctl.result(n)[0], A.CANCELLED)
        c.advance(1000)
        self.assertEqual(c.setting, start)

    def test_suspension_finish_then_return(self):
        c = make("suspension")
        c.stop_policy = lambda comp, proc, default: A.STOP_FINISH_RETURN
        ctl = paired(c)
        start = c.setting
        ctl.send({"opcode": A.OP_SET_POSITION, "semantic": 2})
        c.advance(50)
        ctl.send(STOP)
        c.advance(120)
        self.assertEqual(c.setting, 2)
        c.advance(1000)
        self.assertEqual(c.setting, start)

    def test_powered_dropper_keeps_or_returns(self):
        for policy, back in ((None, False), (A.STOP_RETURN, True)):
            with self.subTest(policy=policy):
                c = make("dropper", post_type=3)
                if policy is not None:
                    c.stop_policy = lambda comp, proc, d, p=policy: p
                ctl = paired(c)
                move(ctl, 0)
                c.advance(200)
                at = c.position
                ctl.send(STOP)
                c.advance(2000)
                if back:
                    self.assertEqual(c.position, 100.0)
                else:
                    self.assertEqual(c.position, at)


class FirstPressTests(unittest.TestCase):
    """R15 as owner ruling 23 (2026-12-19) left it: a press made after a
    restart goes at once; a press whose fate is unknown is never sent
    again (a lost tap over a double shift)."""

    def gc(self):
        c = make("gear_changer", gear_count=11, gear=4)
        c.confirm_stationary()
        return c, _load("test_ant_component").lever(c)

    def test_input_opens_the_session(self):
        c, ctl = self.gc()
        c.power_loss()
        ctl.hear(page48(c))
        self.assertEqual(ctl.session_id, c.session_id)
        c.radiant_receive(ctl.ri(0, A.ACT_PRESSED, 1))
        c.radiant_receive(ctl.ri(0, A.ACT_RELEASED, 1, 50))
        c.advance(300)
        self.assertNotEqual(c.gear, 4)

    def test_press_of_unknown_fate_is_not_sent_again(self):
        """Changed by ruling 23: the press sent under the old id and never
        answered was held and resent once the new id was confirmed (R15).
        Its fate is unknown, so it now fails with *restart* at once, as
        every procedure of the old session does, and nothing goes again;
        the rider presses again."""
        c, ctl = self.gc()
        c.power_loss()
        p = ctl.counter
        c.radiant_receive(ctl.ri(0, A.ACT_PRESSED, 1))     # old session
        r = ctl.counter
        c.radiant_receive(ctl.ri(0, A.ACT_RELEASED, 1, 50))
        c.advance(300)
        self.assertEqual(c.gear, 4)
        ctl.hear(page48(c))
        self.assertEqual(ctl.held, [])
        self.assertEqual(ctl.results[p], (A.FAILED, A.R_RESTART))
        self.assertEqual(ctl.results[r], (A.FAILED, A.R_RESTART))
        ctl.send(REQUEST)                       # confirms: nothing goes
        c.advance(300)
        self.assertEqual(c.gear, 4)
        # the rider presses again: one shift
        c.radiant_receive(ctl.ri(0, A.ACT_PRESSED, 2))
        c.radiant_receive(ctl.ri(0, A.ACT_RELEASED, 2, 50))
        c.advance(300)
        self.assertEqual(c.gear, 5)

    def test_a_press_that_ran_never_runs_twice(self):
        """The case ruling 23 closes: the press ran, the component
        restarted before its answer was heard. Under R15 it ran again
        within 1 s of the confirmation; now it runs once."""
        c, ctl = self.gc()
        c.radiant_receive(ctl.ri(0, A.ACT_PRESSED, 1))
        c.radiant_receive(ctl.ri(0, A.ACT_RELEASED, 1, 50))
        drain(c)                                # its answers are lost
        c.advance(300)
        self.assertEqual(c.gear, 5)
        c.power_loss()
        ctl.hear(page48(c))
        ctl.send(REQUEST)
        c.advance(300)
        self.assertEqual(c.gear, 5)             # once

    def test_a_refusal_naming_a_press_is_ignored(self):
        """A page 35 frame has no session byte (14.4), so an untagged
        *rejected: stale session* naming its counter is not about it."""
        c, ctl = self.gc()
        n = ctl.counter
        ctl.ri(0, A.ACT_PRESSED, 1)             # never heard
        ctl.hear(forged_stale(c, ctl, n))
        self.assertEqual(ctl.stale, [])

    def test_an_input_refused_stale_is_resent(self):
        """Known not to have run: an INPUT command (page 32) refused
        *stale session* under another id goes again under the confirmed
        id, within its age (section 6)."""
        c, ctl = self.gc()
        c.power_loss()
        n = ctl.counter
        c.radiant_receive(ctl.command({
            "opcode": A.OP_INPUT, "control_id": 0, "function": A.FN_HARDER,
            "action": A.ACT_PRESSED, "press_id": 1, "press_age_10ms": 0},
            max_age_code=10))
        stale = p48 = None
        for tx in drain(c, 40):
            if tx.page == A.PAGE_DISCOVERY and p48 is None:
                p48 = tx.packets[0]
            if tx.page == A.PAGE_STATUS and len(tx.packets) == 1:
                stale = tx.packets[0]
        ctl.hear(stale)
        ctl.hear(p48)
        self.assertIn(n, ctl.held)
        ctl.send(REQUEST)
        self.assertNotIn(n, ctl.held)
        self.assertNotIn(n, ctl.outstanding)    # resent under a new counter
        self.assertEqual(max(ctl.outstanding), ctl.counter - 1)


class BatteryUnknownTests(unittest.TestCase):
    """R16: a lost reading reports low and refuses nothing."""

    def test_reports_low_and_keeps_working(self):
        c = make("suspension")
        ctl = paired(c)
        c.battery_unavailable()
        page = c.common_page(82)
        self.assertEqual((page[6], page[7]), (0xFF, 0xCF))
        self.assertIn(A.BATTERY_FAULT_NO_READING,
                      [tuple(f) for f in c.faults])
        self.assertFalse(c.fault_bit)
        n = ctl.send({"opcode": A.OP_SET_POSITION, "semantic": 2})
        self.assertEqual(ctl.result(n)[0], A.EXECUTING)
        # a CLEAR_FAULT takes the notice; the next lost reading brings it
        # back (the reading is still lost), and only one
        c.clear_faults()
        c.battery_unavailable()
        c.battery_unavailable()
        self.assertEqual(c.faults, [A.BATTERY_FAULT_NO_READING])
        c.set_battery(60)
        self.assertEqual(c.common_page(82)[7], 0xFF)
        self.assertEqual(c.faults, [])


class TriageTests(unittest.TestCase):
    def test_aero_basis_unknown_before_reference(self):
        c = make("aero", feedback=1)
        c.power_loss()
        self.assertEqual(A.decode_page(c.kind, c.page1())["basis"],
                         A.BASIS_UNKNOWN)
        c.reference_done()
        self.assertEqual(A.decode_page(c.kind, c.page1())["basis"],
                         A.BASIS_ESTIMATED)

    def test_aero_jam_cleared_by_clear_fault(self):
        c = make("aero")
        ctl = paired(c)
        move(ctl, 100)
        c.advance(100)
        c.jam_now()
        self.assertTrue(c.jam)
        service = paired(c, role=A.ROLE_SERVICE)
        service.send({"opcode": A.OP_CLEAR_FAULT})
        self.assertFalse(c.jam)
        n = move(ctl, 100)
        c.advance(2000)
        self.assertEqual(ctl.result(n)[0], A.COMPLETED)

    def test_dropper_reserved_release_kind(self):
        c = make("dropper")
        ctl = paired(c)
        n = ctl.send({"opcode": A.OP_DROPPER_RELEASE, "release_kind": 7,
                      "argument": 0xFFFF})
        self.assertEqual(ctl.result(n), (A.REJECTED, A.R_INVALID_PARAMETER))



class FaultPartTests(unittest.TestCase):
    """Ruling 22: a fault is filed under its own part; part 1 is the
    battery or supply only (future components 2.14)."""

    def test_aero_jam_is_mechanism_jammed(self):
        c = make("aero")
        c.jam_now()
        self.assertEqual([tuple(f[:3]) for f in c.faults], [(2, 5, 5)])

    def test_gear_changer_impact_is_mechanism_disconnected(self):
        self.assertEqual(A.GC_FAULT_IMPACT, (2, 5, 3, 0xFF))
        c = make("gear_changer", gear_count=11, gear=4)
        c.impact()
        self.assertIn(A.GC_FAULT_IMPACT, [tuple(f) for f in c.faults])

    def test_only_battery_faults_name_part_one(self):
        """Every fault tuple the model raises, against the 2.14 table:
        severity 0-2, part 0-10, failure 0-10, and part 1 (battery or
        supply) only for the battery's own fault."""
        records = {"battery": A.BATTERY_FAULT_NO_READING[:3],
                   "tire sensor": A.TIRE_FAULT_SENSOR,
                   "tire leak": A.TIRE_FAULT_LEAK,
                   "impact": A.GC_FAULT_IMPACT[:3],
                   "brake engagement sensor": (1, 4, 3)}
        c = make("aero")
        c.jam_now()
        records["aero jam"] = tuple(c.faults[0][:3])
        for name, (sev, part, fail) in records.items():
            with self.subTest(name):
                self.assertIn(sev, (0, 1, 2))
                self.assertLessEqual(part, 10)
                self.assertLessEqual(fail, 10)
                self.assertEqual(part == 1, name == "battery")


class DropperStopTests(unittest.TestCase):
    """Ruling 24: the powered post's STOP keeps where it is."""

    def test_powered_stop_default_is_keep(self):
        c = make("dropper", post_type=3)
        ctl = paired(c)
        move(ctl, 0)
        c.advance(100)
        proc = c.motion
        self.assertIsNotNone(proc)
        self.assertEqual(c.stop_default(proc), A.STOP_KEEP)


class AeroColdBootTests(unittest.TestCase):
    """Accepted follow-up: an estimated element reports its basis unknown
    from the first boot, not only after a restart."""

    def basis(self, c):
        return A.decode_page(c.kind, c.page1())["basis"]

    def test_estimated_unknown_from_boot(self):
        c = make("aero", feedback=1)
        self.assertEqual(self.basis(c), A.BASIS_UNKNOWN)
        c.reference_done()
        self.assertEqual(self.basis(c), A.BASIS_ESTIMATED)

    def test_measured_and_open_loop_unchanged(self):
        self.assertEqual(self.basis(make("aero", feedback=2)),
                         A.BASIS_MEASURED)
        self.assertEqual(self.basis(make("aero", feedback=0)),
                         A.BASIS_ASSUMED)


class PageSixtyHoldTests(unittest.TestCase):
    """Accepted follow-up (28.1.1): page 60 is held over a standby step,
    so a search at 8190 counts (one slot in 30) meets frame 0 whichever
    slot of the step it lands on."""

    def test_every_phase_meets_frame_zero(self):
        for phase in (0, 1, 13, 29):
            with self.subTest(phase=phase):
                c = make("gear_changer", gear_count=11, gear=4)
                c.open_window(A.WINDOW_REMOTE)
                seen = []
                for i in range(30 * 40):
                    tx = c.radiant_slot()
                    c.advance(1000.0 * 273 / 32768)
                    if i % 30 == phase and tx is not None and \
                            tx.page == A.PAGE_PAIRING:
                        seen.append(A.decode_pairing_beacon(
                            tx.packets[0]).get("frame"))
                self.assertIn("beacon", seen)

    def test_a_frame_repeats_over_the_step(self):
        c = make("gear_changer", gear_count=11, gear=4)
        c.open_window(A.WINDOW_REMOTE)
        runs = []
        last = None
        for _ in range(30 * 20):
            tx = c.radiant_slot()
            c.advance(1000.0 * 273 / 32768)
            page = bytes(tx.packets[0]) if tx is not None else None
            if page is not None and page[0] == A.PAGE_PAIRING:
                if page == last:
                    runs[-1] += 1
                else:
                    runs.append(1)
            last = page
        self.assertTrue(runs)
        self.assertEqual(max(runs), 30)


class SetRoleRoomTests(unittest.TestCase):
    """Accepted follow-up (12.20): the room kept by role holds on Set
    Controller Role too."""

    def fill(self, c, app=False):
        """Riders until one slot is left for an app; with `app`, an app
        slot too and the last slot free."""
        n = 0
        while c.room_for(A.ROLE_CONFIG_APP) > (2 if app else 1):
            assert c.pair_radiant(bytes([0x30 + n]) * 16, route=A.ROUTE_APP,
                                  role=A.ROLE_RIDER) >= 0
            n += 1
        if app:
            assert c.pair_radiant(bytes([0x77]) * 16, route=A.ROUTE_APP,
                                  role=A.ROLE_CONFIG_APP) >= 0

    def test_refused_when_it_takes_the_app_room(self):
        c = make("gear_changer", gear_count=11, gear=4)
        self.fill(c)
        self.assertEqual(c.room_for(A.ROLE_CONFIG_APP), 1)
        app = paired(c, role=A.ROLE_CONFIG_APP)
        n = app.send({"opcode": A.OP_SET_ROLE, "slot": app.slot,
                      "role": A.ROLE_COORDINATOR})
        self.assertEqual(app.result(n), (A.REJECTED, A.R_CONTROLLERS_FULL))
        self.assertEqual(c.slots[app.slot].role, A.ROLE_CONFIG_APP)

    def test_allowed_when_an_app_holds_its_room(self):
        c = make("gear_changer", gear_count=11, gear=4)
        self.fill(c, app=True)
        self.assertEqual(c.room_for(A.ROLE_CONFIG_APP), 1)
        app = paired(c, role=A.ROLE_CONFIG_APP)
        n = app.send({"opcode": A.OP_SET_ROLE, "slot": app.slot,
                      "role": A.ROLE_COORDINATOR})
        self.assertEqual(app.result(n)[0], A.COMPLETED)
        self.assertEqual(c.slots[app.slot].role, A.ROLE_COORDINATOR)


class RacpRangeTests(unittest.TestCase):
    """Accepted follow-up: *within range* on the event store is Operator
    Not Supported (0x04) on BLE, Report and Report Number alike."""

    def test_within_range_not_supported(self):
        ble = _load("test_ant_component").ble
        c = make("suspension")
        app = ble(c)
        for opcode in (A.RACP_REPORT, A.RACP_REPORT_NUMBER):
            with self.subTest(opcode=opcode):
                c.ble_out.clear()
                c.ble_write(app.conn, A.CHAR_RACP, A.encode_racp({
                    "opcode": opcode, "operator": A.RACP_OP_RANGE,
                    "filter_type": A.FILTER_EVENT, "operand": 0,
                    "operand_2": 10}))
                self.assertEqual([t.char for t in c.ble_out], [A.CHAR_RACP])
                got = A.decode_racp(c.ble_out[-1].value)
                self.assertEqual((got["opcode"], got["response_code"]),
                                 (A.RACP_RESPONSE,
                                  A.RACP_OPERATOR_NOT_SUPPORTED))
        self.assertEqual(A.RACP_OPERATOR_NOT_SUPPORTED, 0x04)


class ReviewD55671e7AeroTests(unittest.TestCase):
    """Review d55671e7 findings 01 and 08 (aero, and the dropper's optional
    return): a STOP never reverses the fallback, a STOP's return obeys the
    fault rule unless it goes to the safe position, and a return carries
    the last settled position through a move that supersedes it."""

    def test_stop_lets_a_low_battery_fallback_finish(self):
        for policy in (None, A.STOP_RETURN, A.STOP_FINISH_RETURN):
            with self.subTest(policy=policy):
                c = make("aero")
                if policy is not None:
                    c.stop_policy = lambda comp, proc, d, p=policy: p
                ctl = paired(c)
                move(ctl, 100)
                c.advance(1500)
                self.assertEqual(c.position, 100.0)
                c.set_battery(5)
                self.assertTrue(c.motion.data.get("fallback"))
                self.assertEqual(c.target, 0)
                c.advance(400)
                ctl.send(STOP)
                self.assertEqual(c.target, 0, "the fallback goes on")
                c.advance(2000)
                self.assertEqual(c.position, 0.0)
                self.assertTrue(c.battery_low())

    def test_keep_stops_the_fallback_where_it_is(self):
        c = make("aero")
        c.stop_policy = lambda comp, proc, default: A.STOP_KEEP
        ctl = paired(c)
        move(ctl, 100)
        c.advance(1500)
        c.set_battery(5)
        c.advance(400)
        at = c.position
        ctl.send(STOP)
        c.advance(2000)
        self.assertEqual(c.position, at)

    def test_fault_ends_a_stop_return_away_from_the_safe_position(self):
        c = make("aero")
        ctl = paired(c)
        move(ctl, 80)
        c.advance(1500)
        move(ctl, 0)
        c.advance(200)
        ctl.send(STOP)
        ret = c.motion
        self.assertEqual((ret.slot, c.target), (A.COMPONENT, 80))
        self.assertFalse(ret.data.get("fallback"))
        c.advance(50)
        c.raise_fault(2, 4, 1)
        at = c.position
        self.assertIsNone(c.target)
        self.assertEqual(ret.state, A.FAILED)
        c.advance(2000)
        self.assertEqual(c.position, at, "no drive on through the fault")

    def test_fault_keeps_a_stop_return_to_the_safe_position(self):
        c = make("aero")                # fallback position 0
        ctl = paired(c)
        move(ctl, 100)
        c.advance(300)
        ctl.send(STOP)
        self.assertEqual(c.target, 0)
        c.advance(50)
        c.raise_fault(2, 4, 1)
        self.assertEqual(c.target, 0, "the safe position: it goes on")
        c.advance(2000)
        self.assertEqual(c.position, 0.0)

    def test_an_automatic_move_elsewhere_stops_on_a_fault(self):
        c = make("aero")
        c.mode = A.MODE_AUTOMATIC
        c.hear_input(1, 100)
        self.assertTrue(c.automatic_change(60, 5))
        c.advance(200)
        proc = c.motion
        self.assertFalse(c.motion_survives(proc, A.R_FAULT))
        c.raise_fault(2, 4, 1)
        self.assertEqual(proc.state, A.FAILED)

    def test_stop_after_an_interrupted_return_goes_to_the_settled_one(self):
        c = make("aero")
        ctl = paired(c)
        move(ctl, 100)
        c.advance(400)
        ctl.send(STOP)                  # back towards 0 from 40
        c.advance(100)
        move(ctl, 90)                   # supersedes the return at 30
        c.advance(100)
        ctl.send(STOP)
        self.assertEqual(c.target, 0, "the last settled position")
        c.advance(2000)
        self.assertEqual(c.position, 0.0)

    def test_finish_return_carries_the_settled_one(self):
        c = make("aero")
        c.stop_policy = lambda comp, proc, d: (
            A.STOP_FINISH if proc.data.get("return") else A.STOP_FINISH_RETURN)
        ctl = paired(c)
        move(ctl, 50)
        c.advance(300)
        ctl.send(STOP)                  # on to 50, then back to 0
        c.advance(500)
        self.assertEqual(c.target, 0)
        c.advance(100)
        move(ctl, 90)
        c.advance(50)
        c.stop_policy = lambda comp, proc, d: A.STOP_RETURN
        ctl.send(STOP)
        self.assertEqual(c.target, 0)

    def test_powered_dropper_return_carries_the_settled_one(self):
        c = make("dropper", post_type=3)
        c.stop_policy = lambda comp, proc, d: A.STOP_RETURN
        ctl = paired(c)
        self.assertEqual(c.position, 100.0)
        move(ctl, 0)
        c.advance(300)
        ctl.send(STOP)                  # back up to 100
        self.assertEqual(c.target, 100)
        c.advance(50)
        move(ctl, 20)
        c.advance(50)
        ctl.send(STOP)
        self.assertEqual(c.target, 100, "the last settled height")
        c.advance(5000)
        self.assertEqual(c.position, 100.0)

    def test_powered_dropper_keep_default_unchanged(self):
        c = make("dropper", post_type=3)
        ctl = paired(c)
        move(ctl, 0)
        c.advance(300)
        at = c.position
        ctl.send(STOP)
        c.advance(3000)
        self.assertEqual(c.position, at)


class BatteryCriticalTests(unittest.TestCase):
    """Owner ruling 43 (2026-12-19): LOW warns, CRITICAL holds the
    fallback. The aero element is the kind with a battery fallback: low 10
    %, critical 5 % (the default), fallback position 0."""

    def at_fallback_after(self, level, **cfg):
        c = make("aero", **cfg)
        ctl = paired(c)
        move(ctl, 100)
        c.advance(1500)
        self.assertEqual(c.position, 100.0)
        c.set_battery(level)
        self.assertTrue(c.at_fallback)
        c.advance(1500)
        self.assertEqual(c.position, 0.0)
        return c, ctl

    def test_levels(self):
        c = make("aero")
        for level, low, critical in ((80, False, False), (10, False, False),
                                     (9, True, False), (5, True, False),
                                     (4, True, True), (0, True, True)):
            c.set_battery(level)
            self.assertEqual((c.battery_low(), c.battery_critical()),
                             (low, critical), level)
        # a maker's low threshold of 3: the derived critical threshold
        # follows it (owner ruling 45: 3 // 2 = 1); critical is always low
        c = make("aero", low_battery=3)
        c.set_battery(4)
        self.assertFalse(c.battery_critical())
        c.set_battery(2)
        self.assertTrue(c.battery_low())
        self.assertFalse(c.battery_critical())
        c.set_battery(0)
        self.assertTrue(c.battery_critical())

    def test_low_the_rider_overrides(self):
        c, ctl = self.at_fallback_after(8)
        n = move(ctl, 100)
        self.assertEqual(ctl.result(n)[0], A.EXECUTING)
        self.assertFalse(c.at_fallback)
        c.advance(1500)
        self.assertEqual(c.position, 100.0)
        # the next reading of the same level does not overrule the rider
        c.set_battery(8)
        c.advance(1500)
        self.assertEqual(c.position, 100.0)
        self.assertFalse(c.at_fallback)
        # the element's own control is the rider's too
        self.assertIsNotNone(c.local_move(50))

    def test_low_the_automation_does_not_override(self):
        c = make("aero")
        c.mode = A.MODE_AUTOMATIC
        c.inputs(True)
        c.set_battery(8)
        c.advance(60000)            # past the fallback's minimum dwell
        self.assertFalse(c.automatic_change(100, 5))    # 4.9: it stays
        c.set_battery(80)
        self.assertTrue(c.automatic_change(100, 5))

    def test_critical_refuses_and_keeps_the_fallback(self):
        c, ctl = self.at_fallback_after(3)
        n = move(ctl, 100)
        self.assertEqual(ctl.result(n), (A.BLOCKED, A.R_BATTERY))
        self.assertTrue(c.at_fallback)
        self.assertIsNone(c.local_move(100))
        c.advance(1500)
        self.assertEqual(c.position, 0.0)

    def test_stop_under_critical_keeps_at_fallback(self):
        c, ctl = self.at_fallback_after(3)
        n = ctl.send(STOP)
        self.assertEqual(ctl.result(n)[0], A.COMPLETED)
        self.assertTrue(c.at_fallback)
        self.assertEqual(A.decode_page(c.kind, c.page1())["at_fallback"], 1)
        # under LOW the same STOP is the rider's: at fallback ends
        c, ctl = self.at_fallback_after(8)
        ctl.send(STOP)
        self.assertFalse(c.at_fallback)

    def test_recovery_from_critical(self):
        c, ctl = self.at_fallback_after(3)
        c.set_battery(8)                # back to LOW: nothing moves
        self.assertTrue(c.at_fallback)
        n = move(ctl, 100)
        self.assertEqual(ctl.result(n)[0], A.EXECUTING)
        self.assertFalse(c.at_fallback)
        c.advance(1500)
        self.assertEqual(c.position, 100.0)
        c.set_battery(3)                # critical again: the fallback again
        self.assertTrue(c.at_fallback)
        c.advance(1500)
        self.assertEqual(c.position, 0.0)

    def test_low_to_critical_ends_the_override(self):
        c, ctl = self.at_fallback_after(8)
        n = move(ctl, 100)
        c.advance(300)
        c.set_battery(3)
        self.assertEqual(ctl.result(n), (A.FAILED, A.R_BATTERY))
        self.assertTrue(c.at_fallback)
        self.assertTrue(c.motion.data.get("fallback"))
        c.advance(1500)
        self.assertEqual(c.position, 0.0)

    def test_lost_reading_is_not_critical(self):
        c, ctl = self.at_fallback_after(3)
        c.battery_unavailable()
        self.assertFalse(c.battery_critical())
        self.assertFalse(c.battery_low())
        self.assertEqual(c.common_page(82)[7], 0xCF)   # reported low
        n = move(ctl, 100)
        self.assertEqual(ctl.result(n)[0], A.EXECUTING)
        self.assertFalse(c.at_fallback)
        # a level heard again acts on it as reached
        c.advance(1500)
        c.set_battery(3)
        self.assertTrue(c.at_fallback)

    def test_fallback_in_flight_under_critical(self):
        # the default and a manufacturer's RETURN: it finishes
        for policy in (None, A.STOP_RETURN):
            with self.subTest(policy=policy):
                c = make("aero")
                if policy is not None:
                    c.stop_policy = lambda comp, proc, d, p=policy: p
                ctl = paired(c)
                move(ctl, 100)
                c.advance(1500)
                c.set_battery(3)
                c.advance(400)
                ctl.send(STOP)
                c.advance(2000)
                self.assertEqual(c.position, 0.0)
                self.assertTrue(c.at_fallback)
        # KEEP (ruling 42): it stops where it is, and stays at fallback
        c = make("aero")
        c.stop_policy = lambda comp, proc, default: A.STOP_KEEP
        ctl = paired(c)
        move(ctl, 100)
        c.advance(1500)
        c.set_battery(3)
        c.advance(400)
        at = c.position
        ctl.send(STOP)
        c.advance(2000)
        self.assertEqual(c.position, at)
        self.assertTrue(c.at_fallback)
        n = move(ctl, 100)
        self.assertEqual(ctl.result(n), (A.BLOCKED, A.R_BATTERY))

    def test_tire_holds_when_the_level_is_reached(self):
        c = TireRestTests.ref("tire-reservoir")
        ctl = paired(c)
        ctl.send({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 4000})
        c.advance(500)
        c.set_battery(8)
        held = int(round(c.pressure))
        self.assertEqual(c.target, held)
        c.measure(held - 300)
        c.set_battery(8)                # the same level: nothing again
        self.assertEqual(c.target, held)
        c.set_battery(3)                # critical: HOLD again
        self.assertEqual(c.target, held - 300)


class BatteryWarnsAllKindsTests(unittest.TestCase):
    """Owner ruling 44 (2026-12-19): the low-battery override extends to
    every motor kind. LOW is a warning: the rider's commands are taken and
    a rider's motion in flight goes on. CRITICAL refuses ordinary moves
    (*blocked: battery*) and ends one in flight; a move to the safe state
    always passes. The maker's automation is still refused at LOW. Low 10
    %, critical 5 % (half of low)."""

    def test_dropper(self):
        c = make("dropper", post_type=3)
        ctl = paired(c)
        c.set_battery(9)
        n = move(ctl, 20)
        self.assertEqual(ctl.result(n)[0], A.EXECUTING)
        c.advance(50)
        c.set_battery(8)
        self.assertEqual(ctl.result(n)[0], A.EXECUTING)
        c.set_battery(3)
        self.assertEqual(ctl.result(n), (A.FAILED, A.R_BATTERY))
        n = move(ctl, 50)
        self.assertEqual(ctl.result(n), (A.BLOCKED, A.R_BATTERY))
        n = move(ctl, 100)                  # extended: the safe state
        self.assertEqual(ctl.result(n)[0], A.EXECUTING)

    def test_suspension(self):
        c = make("suspension")
        ctl = paired(c)
        c.set_battery(9)
        n = ctl.send({"opcode": A.OP_SET_POSITION, "semantic": 2})
        self.assertEqual(ctl.result(n)[0], A.EXECUTING)
        c.set_battery(7)
        self.assertEqual(ctl.result(n)[0], A.EXECUTING)
        c.set_battery(3)
        self.assertEqual(ctl.result(n), (A.FAILED, A.R_BATTERY))
        n = ctl.send({"opcode": A.OP_SET_POSITION, "semantic": 1})
        self.assertEqual(ctl.result(n), (A.BLOCKED, A.R_BATTERY))
        # the fallback setting (open) is the safe state
        n = ctl.send({"opcode": A.OP_SET_POSITION,
                      "semantic": c.fallback_setting})
        self.assertNotEqual(ctl.result(n)[0], A.BLOCKED)

    def test_suspension_automation_waits_at_low(self):
        c = make("suspension")
        c.mode = A.MODE_AUTOMATIC
        c.set_battery(8)
        self.assertFalse(c.automatic_change(2, 19))
        c.set_battery(80)
        self.assertTrue(c.automatic_change(2, 19))

    def test_fan(self):
        c = make("fan")
        ctl = paired(c)
        move(ctl, 40)
        c.advance(3000)
        c.set_battery(8)
        n = move(ctl, 80)
        self.assertEqual(ctl.result(n)[0], A.EXECUTING)
        self.assertEqual(c.requested, 80)
        c.set_battery(4)
        self.assertEqual(ctl.result(n), (A.FAILED, A.R_BATTERY))
        n = move(ctl, 90)
        self.assertEqual(ctl.result(n), (A.BLOCKED, A.R_BATTERY))
        n = move(ctl, 20)                   # a decrease: toward safe
        self.assertEqual(ctl.result(n)[0], A.EXECUTING)

    def test_fan_automation_increase_refused_at_low(self):
        c = make("fan")
        c.mode = A.MODE_AUTOMATIC
        c.set_battery(8)
        self.assertFalse(c.automatic_change(50, 16))
        self.assertEqual(c.requested, 0)
        c.set_battery(80)
        self.assertTrue(c.automatic_change(50, 16))

    def test_tire_hold_then_rider_override(self):
        c = TireRestTests.ref("tire-reservoir")
        ctl = paired(c)
        n = ctl.send({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 4000})
        c.advance(1000)
        c.set_battery(8)                    # low: the HOLD, once
        self.assertEqual(ctl.result(n), (A.FAILED, A.R_BATTERY))
        self.assertEqual(c.target, int(round(c.pressure)))
        n = ctl.send({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 4000})
        self.assertEqual(ctl.result(n)[0], A.EXECUTING)
        self.assertEqual(c.target, 4000)
        c.advance(500)
        c.set_battery(8)
        self.assertEqual(ctl.result(n)[0], A.EXECUTING)
        c.set_battery(3)                    # critical: the HOLD again
        self.assertEqual(ctl.result(n), (A.FAILED, A.R_BATTERY))
        n = ctl.send({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 4000})
        self.assertEqual(ctl.result(n), (A.BLOCKED, A.R_BATTERY))
        n = ctl.send({"opcode": A.OP_HOLD})
        self.assertEqual(ctl.result(n)[0], A.COMPLETED)

    def test_shifting(self):
        c = make("gear_changer", gear_count=11, gear=4)
        ctl = paired(c)
        c.set_battery(8)
        n = ctl.send({"opcode": A.OP_GC_SET_GEAR, "gear": 6})
        self.assertEqual(ctl.result(n)[0], A.EXECUTING)
        c.advance(10)
        c.set_battery(3)                    # a shift in progress finishes
        c.advance(2000)
        self.assertEqual(c.gear, 6)
        self.assertEqual(ctl.result(n)[0], A.COMPLETED)
        n = ctl.send({"opcode": A.OP_GC_SET_GEAR, "gear": 7})
        self.assertEqual(ctl.result(n), (A.BLOCKED, A.R_BATTERY))
        c.set_battery(8)
        c.mode = A.MODE_AUTOMATIC
        self.assertFalse(c.automatic_change(7, 1))   # low: it waits
        c.set_battery(80)
        self.assertTrue(c.automatic_change(7, 1))

    def test_aero_rider_move_in_flight_at_low_finishes(self):
        # owner ruling 47: as every other kind, the rider's move goes on;
        # the rider has overridden the fallback, which does not run for
        # this crossing, then or when the move ends
        c = make("aero")
        ctl = paired(c)
        n = move(ctl, 100)
        c.advance(300)
        self.assertEqual(ctl.result(n)[0], A.EXECUTING)
        c.set_battery(8)
        self.assertEqual(ctl.result(n)[0], A.EXECUTING)
        self.assertFalse(c.at_fallback)
        c.advance(1500)
        self.assertEqual(ctl.result(n)[0], A.COMPLETED)
        self.assertEqual(c.position, 100.0)
        self.assertFalse(c.at_fallback)
        c.set_battery(8)                    # the same level: nothing again
        c.advance(1500)
        self.assertEqual(c.position, 100.0)
        # the element's own control is the rider's too
        c = make("aero")
        self.assertIsNotNone(c.local_move(100))
        c.advance(300)
        c.set_battery(8)
        self.assertFalse(c.at_fallback)
        c.advance(1500)
        self.assertEqual(c.position, 100.0)
        # critical still ends the rider's move and runs the fallback
        c = make("aero")
        ctl = paired(c)
        n = move(ctl, 100)
        c.advance(300)
        c.set_battery(8)
        c.advance(300)
        c.set_battery(3)
        self.assertEqual(ctl.result(n), (A.FAILED, A.R_BATTERY))
        self.assertTrue(c.at_fallback)
        c.advance(1500)
        self.assertEqual(c.position, 0.0)

    def test_aero_no_rider_move_the_fallback_runs(self):
        # at rest: the fallback runs at LOW (ruling 43)
        c, ctl = BatteryCriticalTests().at_fallback_after(8)
        self.assertTrue(c.at_fallback)
        # the maker's automation in flight is no rider's move: it ends and
        # the fallback runs
        c = make("aero")
        c.mode = A.MODE_AUTOMATIC
        c.inputs(True)
        self.assertTrue(c.automatic_change(100, 5))
        auto = c.motion
        c.advance(300)
        c.set_battery(8)
        self.assertTrue(auto.terminal)
        self.assertTrue(c.at_fallback)
        self.assertTrue(c.motion.data.get("fallback"))
        c.advance(1500)
        self.assertEqual(c.position, 0.0)

    def test_aero_safe_state_under_critical(self):
        c, ctl = BatteryCriticalTests().at_fallback_after(3)
        n = move(ctl, c.fallback_position)
        self.assertNotEqual(ctl.result(n)[0], A.BLOCKED)
        self.assertTrue(c.at_fallback)
        self.assertIsNotNone(c.local_move(c.fallback_position))
        n = move(ctl, 40)
        self.assertEqual(ctl.result(n), (A.BLOCKED, A.R_BATTERY))


class LeftFallbackTests(unittest.TestCase):
    """Owner rulings 83, 88 and 89 (2026-12-22)."""

    def bit(self, c):
        return A.decode_page(c.kind, c.page1())["at_fallback"]

    def fallbacks(self, c):
        return [A.decode_page(0, e)["code"]
                for e in c.event_ring].count(A.EV_FALLBACK)

    def fallen(self, kind, value, **cfg):
        c = make(kind, comm_loss=A.COMM_SAFE_AFTER_T, comm_loss_t_s=5, **cfg)
        c.mode = A.MODE_AUTOMATIC
        if kind == "aero":
            c.inputs(True)
        paired(c)           # T runs only once one is heard (ruling 121)
        self.assertTrue(c.automatic_change(value, 5))
        c.advance(12000)
        self.assertEqual((self.bit(c), self.fallbacks(c)), (1, 1))
        return c

    def test_fan_never_heard_keeps_running(self):
        # ruling 91, after a power loss too
        c = make("fan", comm_loss=A.COMM_SAFE_AFTER_T, comm_loss_t_s=5)
        for _ in range(2):
            c.local_speed(100)
            c.advance(60000)
            self.assertEqual((c.speed, self.bit(c), self.fallbacks(c)),
                             (100, 0, 0))
            c.power_loss()
            self.assertEqual(c.speed, 0)
        c.local_speed(100)
        c.advance(60000)
        paired(c)                       # heard, then lost
        c.advance(12000)
        self.assertEqual((c.speed, self.bit(c), self.fallbacks(c)), (0, 1, 1))
        # heard before a power loss is not heard since power-up
        c.power_loss()
        c.local_speed(100)
        c.advance(60000)
        self.assertEqual((c.speed, self.bit(c)), (100, 0))

    def test_other_kinds_run_t_from_power_up(self):
        # while one is paired that was heard, also before the power loss
        c = make("aero", comm_loss=A.COMM_SAFE_AFTER_T, comm_loss_t_s=5)
        paired(c)
        c.power_loss()
        c.local_move(100)
        c.advance(20000)
        self.assertEqual((c.position, self.bit(c)), (0, 1))

    def test_every_kind_with_automation(self):
        for kind, attr, first, back, away in (
                ("aero", "position", 100, 0, 100),
                ("fan", "speed", 100, 0, 100),
                ("suspension", "setting", 2, 0, 2)):
            with self.subTest(kind=kind):
                c = self.fallen(kind, first)
                self.assertEqual(getattr(c, attr), back)
                self.assertTrue(c.automatic_change(away, 5))
                self.assertEqual(self.bit(c), 0)
                c.advance(20000)        # nobody heard: no second fallback
                self.assertEqual(getattr(c, attr), away)
                self.assertEqual((self.bit(c), self.fallbacks(c)), (0, 1))
                paired(c)               # a rider's remote: T runs again
                c.advance(12000)
                self.assertEqual(getattr(c, attr), back)
                self.assertEqual((self.bit(c), self.fallbacks(c)), (1, 2))

    def test_to_the_fallback_position_keeps_it(self):
        for kind in ("aero", "fan"):
            with self.subTest(kind=kind):
                c = self.fallen(kind, 100)
                self.assertTrue(c.automatic_change(0, 5))
                self.assertEqual(self.bit(c), 1)

    def test_critical_battery_and_battery_fallback(self):
        c = self.fallen("aero", 100)
        c.set_battery(3)
        paired(c)                       # ruling 43: a command keeps it
        self.assertEqual(self.bit(c), 1)
        c.advance(12000)
        c.set_battery(80)
        self.assertTrue(c.automatic_change(100, 5))
        self.assertEqual(self.bit(c), 0)
        c.advance(20000)
        self.assertEqual(c.position, 100.0)
        # a fallback for the battery alone, once it recovers (ruling 89)
        c, _ctl = BatteryCriticalTests().at_fallback_after(3)
        c.mode = A.MODE_AUTOMATIC
        c.inputs(True)
        c.advance(12000)
        for level in (3, 8):                # critical, low: it waits
            c.set_battery(level)
            self.assertFalse(c.automatic_change(100, 5))
            self.assertEqual(self.bit(c), 1)
        c.set_battery(80)
        self.assertTrue(c.automatic_change(0, 5))   # the fallback position
        self.assertEqual(self.bit(c), 1)
        c.advance(12000)
        self.assertTrue(c.automatic_change(100, 5))
        self.assertEqual(self.bit(c), 0)

    def test_local_move(self):
        # ruling 88: the aero element's button, the fan's knob
        for kind, attr, call in (("aero", "position", "local_move"),
                                 ("fan", "speed", "local_speed")):
            with self.subTest(kind=kind):
                c = self.fallen(kind, 100)
                local = getattr(c, call)
                local(0)                # where it is: the fallback
                self.assertEqual(self.bit(c), 1)
                seq = c.seq
                local(100)
                self.assertEqual(self.bit(c), 0)
                self.assertNotEqual(c.seq, seq)
                c.advance(20000)        # nobody heard: no second fallback
                self.assertEqual(getattr(c, attr), 100)
                self.assertEqual((self.bit(c), self.fallbacks(c)), (0, 1))
                paired(c)
                c.advance(12000)
                self.assertEqual(getattr(c, attr), 0)
                self.assertEqual((self.bit(c), self.fallbacks(c)), (1, 2))

    def test_local_move_refused(self):
        c = self.fallen("aero", 100)
        c.raise_fault(1, 5, 5)
        self.assertIsNone(c.local_move(100))
        self.assertEqual(self.bit(c), 1)
        c = self.fallen("fan", 100)
        c.set_battery(3)                    # critical
        self.assertEqual(c.local_speed(100).state, A.BLOCKED)
        self.assertEqual(self.bit(c), 1)

    def test_local_move_during_the_fallback(self):
        # stopped where it is on the way: the rider's choice, not the rule's
        c = make("aero")
        c.local_move(100)
        c.advance(1500)
        c.set_battery(8)
        c.advance(400)
        at = int(round(c.position / 5.0)) * 5
        self.assertTrue(0 < at < 100)
        c.position = float(at)
        self.assertIsNotNone(c.local_move(at))
        self.assertEqual(self.bit(c), 0)

    def test_local_lock(self):
        # the lock control moves it to its lock position
        for lock_position, bit in ((0, 1), (100, 0)):
            with self.subTest(lock_position=lock_position):
                c = self.fallen("aero", 100, lock_position=lock_position)
                c.lock_now()
                self.assertEqual(self.bit(c), bit)
        # a critical battery keeps it: the lock motion runs all the same
        c, _ctl = BatteryCriticalTests().at_fallback_after(
            3, lock_position=100)
        c.lock_now()
        c.advance(1500)
        self.assertEqual(c.position, 100.0)
        self.assertEqual(self.bit(c), 1)

    def test_battery_fallback_and_the_link(self):
        # the link is lost while the battery holds the element at its
        # fallback: the timer has nothing left to do, and does not stow it
        # again under the automation or the rider
        for local in (False, True):
            with self.subTest(local=local):
                c = make("aero", comm_loss=A.COMM_SAFE_AFTER_T,
                         comm_loss_t_s=5)
                c.set_battery(3)
                c.mode = A.MODE_AUTOMATIC
                c.inputs(True)
                c.advance(12000)
                c.set_battery(80)
                if local:
                    c.local_move(100)
                else:
                    self.assertTrue(c.automatic_change(100, 5))
                c.advance(20000)
                self.assertEqual(c.position, 100.0)
                self.assertEqual((self.bit(c), self.fallbacks(c)), (0, 1))
        # a controller heard less than T ago: the timer runs from there
        c = make("aero", comm_loss=A.COMM_SAFE_AFTER_T, comm_loss_t_s=60)
        paired(c)
        c.set_battery(3)
        c.advance(12000)
        c.set_battery(80)
        c.local_move(100)
        c.advance(20000)
        self.assertEqual(c.position, 100.0)
        c.advance(30000)
        self.assertEqual(c.position, 0.0)
        self.assertEqual((self.bit(c), self.fallbacks(c)), (1, 2))


class NoneToLoseTests(unittest.TestCase):
    """Owner ruling 121 (2026-12-23): with no controller paired and heard
    whose role may command motion, communication loss moves nothing."""

    KINDS = (("aero", "position", 100, 0), ("dropper", "position", 0, 100),
             ("suspension", "setting", 2, 0))

    def at(self, kind, value):
        cfg = {"powered": True} if kind == "dropper" else {}
        c = make(kind, comm_loss=A.COMM_SAFE_AFTER_T, comm_loss_t_s=5, **cfg)
        setattr(c, {"suspension": "setting"}.get(kind, "position"), value)
        return c

    def stays(self, c, attr, value):
        for _ in range(2):
            c.advance(60000)
            self.assertEqual(getattr(c, attr), value)
            self.assertFalse(c.at_fallback)
            c.power_loss()

    def test_never_paired(self):
        for kind, attr, value, safe in self.KINDS:
            with self.subTest(kind=kind):
                c = self.at(kind, value)
                self.stays(c, attr, value)
                paired(c, request=False)        # paired and not heard
                self.stays(c, attr, value)
                paired(c)
                c.advance(12000)
                self.assertEqual(getattr(c, attr), safe)
                self.assertTrue(c.at_fallback)

    def test_last_one_removed(self):
        for kind, attr, value, safe in self.KINDS:
            with self.subTest(kind=kind):
                c = self.at(kind, value)
                first, second = paired(c), paired(c)
                app = paired(c, role=A.ROLE_CONFIG_APP)
                for ctl in (first, second):
                    n = app.send({"opcode": A.OP_REMOVE_CONTROLLER,
                                  "slot": ctl.slot})
                    self.assertEqual(app.result(n)[0], A.COMPLETED)
                    c.advance(1000)
                self.stays(c, attr, value)
                # one of two removed: the other can still be lost
                c = self.at(kind, value)
                first, second = paired(c), paired(c)
                c._remove_slot(second.slot)
                c.advance(12000)
                self.assertEqual(getattr(c, attr), safe)

    def test_silent_since_before_a_power_loss(self):
        for kind, attr, value, safe in self.KINDS:
            with self.subTest(kind=kind):
                c = self.at(kind, value)
                paired(c)
                c.power_loss()
                c.advance(12000)
                self.assertEqual(getattr(c, attr), safe)

    def test_role_changed(self):
        # a remote made a configuration app is none to lose; made one that
        # rides again, only once it is heard as such
        c = self.at("aero", 100)
        index = paired(c).slot
        app = paired(c, role=A.ROLE_CONFIG_APP)
        app.send({"opcode": A.OP_SET_ROLE, "slot": index,
                  "role": A.ROLE_CONFIG_APP})
        self.stays(c, "position", 100)
        app = paired(c, role=A.ROLE_CONFIG_APP)
        app.send({"opcode": A.OP_SET_ROLE, "slot": index,
                  "role": A.ROLE_COORDINATOR})
        self.assertEqual(c.slots[index].role, A.ROLE_COORDINATOR)
        self.stays(c, "position", 100)

    def test_a_fan_still_stops(self):
        c = make("fan", comm_loss=A.COMM_SAFE_AFTER_T, comm_loss_t_s=5)
        ctl = paired(c)
        move(ctl, 100)
        c.advance(4000)
        self.assertEqual(c.speed, 100)
        c._remove_slot(ctl.slot)
        c.advance(12000)
        self.assertEqual((c.speed, c.at_fallback), (0, True))


class CriticalThresholdTests(unittest.TestCase):
    """Owner ruling 45 (2026-12-19): the manufacturer sets the critical
    threshold; unset, it is half of low (rounded down, at least 1 when low
    is), following low; an explicit one is clamped below low."""

    def test_derived(self):
        for low, crit in ((10, 5), (11, 5), (3, 1), (2, 1), (1, 1), (0, 0),
                          (100, 50)):
            with self.subTest(low=low):
                c = make("aero", low_battery=low)
                self.assertIsNone(c.critical_battery)
                self.assertEqual(c.critical_threshold(), crit)

    def test_explicit_clamped(self):
        for low, given, crit in ((10, 7, 7), (10, 10, 9), (10, 50, 9),
                                 (10, 0, 0), (1, 5, 1), (0, 5, 0)):
            with self.subTest(low=low, given=given):
                c = make("aero", low_battery=low, critical_battery=given)
                self.assertEqual(c.critical_threshold(), crit)
        c = make("aero", critical_battery=0)
        c.set_battery(0)
        self.assertTrue(c.battery_low())
        self.assertFalse(c.battery_critical())

    def test_follows_parameter_26(self):
        c = make("gear_changer", gear_count=11, gear=4)
        c.params[26] = 30
        c.on_parameter(26)
        self.assertEqual(c.critical_threshold(), 15)
        ctl = paired(c)
        c.set_battery(25)
        n = ctl.send({"opcode": A.OP_GC_SET_GEAR, "gear": 6})
        self.assertEqual(ctl.result(n)[0], A.EXECUTING)
        c.advance(2000)
        c.set_battery(14)
        n = ctl.send({"opcode": A.OP_GC_SET_GEAR, "gear": 7})
        self.assertEqual(ctl.result(n), (A.BLOCKED, A.R_BATTERY))

    def test_explicit_under_parameter_26(self):
        c = make("gear_changer", gear_count=11, gear=4, critical_battery=8)
        self.assertEqual(c.critical_threshold(), 8)
        c.params[26] = 6
        c.on_parameter(26)
        self.assertEqual(c.critical_threshold(), 5)
        c.params[26] = 40
        c.on_parameter(26)
        self.assertEqual(c.critical_threshold(), 8)


class ReviewD55671e7TireTests(unittest.TestCase):
    """Review d55671e7 findings 02 and 07 (tire): the bounded leak effort
    on a real sensor, and a leak effort bounded through a pause to cool."""

    @staticmethod
    def ref(**kw):
        return _load("ec_reference").build("tire-reservoir",
                                           clock=A.FakeClock(1000.0), **kw)

    def punctures(self, c):
        return [A.decode_page(0, e)["code"]
                for e in c.event_ring].count(A.EV_TIRE_PUNCTURE)

    def test_measured_leak_effort_is_bounded(self):
        c = self.ref()
        c.simulated_sensor = False
        c.leak_effort_ms = 2000.0
        c.measure(3000)
        ctl = paired(c)
        n = ctl.send({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 3500})
        self.assertEqual(ctl.result(n)[0], A.EXECUTING)
        c.advance(100)
        c.leak_rate = 150.0
        for i in range(30):
            c.measure(3000 - 5 * i)
            c.advance(100)
            if ctl.result(n)[0] != A.EXECUTING:
                break
        self.assertEqual(ctl.result(n), (A.FAILED, A.R_LEAK))
        self.assertEqual(self.punctures(c), 1)
        self.assertIsNone(c.target)
        # the real reading stays as measured: no simulated loss on it
        self.assertEqual(c.pressure, float(3000 - 5 * i))

    def test_measured_leak_that_stops_lets_the_change_complete(self):
        c = self.ref(static_only=False)
        c.simulated_sensor = False
        c.leak_effort_ms = 2000.0
        c.measure(3000)
        ctl = paired(c)
        n = ctl.send({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 3500})
        c.advance(100)
        c.leak_rate = 150.0
        c.measure(2990)
        c.advance(1000)
        c.leak_rate = 0.0
        c.measure(3200)
        c.advance(2000)
        self.assertEqual(ctl.result(n)[0], A.EXECUTING)
        c.measure(3500)
        c.advance(100)
        self.assertEqual(ctl.result(n)[0], A.COMPLETED)
        self.assertEqual(self.punctures(c), 0)

    def test_measured_checks_kept(self):
        c = self.ref()
        c.simulated_sensor = False
        c.leak_effort_ms = 60000.0
        c.measure(3000)
        ctl = paired(c)
        n = ctl.send({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 3500})
        c.advance(100)
        c.leak_rate = 150.0
        c.measure(2990)
        c.advance(100)
        c.reservoir_empty = True
        c.advance(100)
        self.assertEqual(ctl.result(n), (A.FAILED, A.R_RESERVOIR_EMPTY))

    def test_continuous_heat_past_the_leak_effort(self):
        c = self.ref()
        c.leak_effort_ms = 2000.0
        ctl = paired(c)
        n = ctl.send({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 4000})
        c.advance(100)
        c.leak_rate = 150.0
        c.advance(100)
        self.assertIsNotNone(c.motion.data.get("leak_t"))
        c.too_hot = True
        c.advance(1000)
        self.assertEqual(ctl.result(n), (A.EXECUTING, A.R_TOO_HOT))
        c.advance(1200)
        self.assertEqual(ctl.result(n), (A.FAILED, A.R_LEAK))
        self.assertEqual(self.punctures(c), 1)
        self.assertIsNone(c.target)
        c.advance(180000)
        self.assertEqual(self.punctures(c), 1)

    def test_heat_recovered_before_the_leak_effort(self):
        c = self.ref()
        c.leak_effort_ms = 2000.0
        ctl = paired(c)
        n = ctl.send({"opcode": A.OP_TIRE_SET_PRESSURE, "target": 3500})
        c.advance(100)
        c.leak_rate = 150.0
        c.advance(100)
        c.too_hot = True
        c.advance(500)
        c.too_hot = False
        c.leak_rate = 0.0
        c.advance(100)
        self.assertEqual(ctl.result(n), (A.EXECUTING, A.R_NONE))
        self.assertIsNone(c.motion.data.get("leak_t"))
        c.advance(20000)
        self.assertEqual(ctl.result(n)[0], A.COMPLETED)
        self.assertEqual(self.punctures(c), 0)


if __name__ == "__main__":
    unittest.main()
