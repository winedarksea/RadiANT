#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Grouping a rear and a front gear changer by buttons
(docs/radiant-shifting.md 3.6.1, owner ruling 20) on the reference model:
the front's configuration window, the rear as a controller's pairer
(tools/ant_section28.py RadiantPairer), Request Control, the old slot's
removal under its own key, and Set Controller Role to bike coordinator.

The C side is apps/equipment/src/eq_gpair.c with its ztests in
apps/equipment/tests/fwd. The component model needs no change for it: these
cases pin what the rear relies on (a configuration app may set its own role
and remove any slot; a rider may not), and the room rule the rear applies
on page 60 byte 6."""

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
S28 = _load("ant_section28")

REQUEST = {"opcode": A.OP_REQUEST_CONTROL, "description_revision": 0xFF,
           "battery": 0xFF, "battery_status": 0xFF}
MIN_ROOM = 2                     # eq_gpair.h EQ_GPAIR_MIN_ROOM


def make():
    return A.make_component("gear_changer", clock=A.FakeClock(1000.0),
                            gear_count=2)


def run(ctl, fields):
    return ctl.result(ctl.send(fields))


def group(c, seed=7, old=None, limit=600):
    """The rear's pairing action on `c`'s open app window, then the join.
    `old`: (k_slot, slot, first counter) of the grouping it replaces.
    Returns (state, slot, k_slot, removed)."""
    p = S28.RadiantPairer(c.clock, A.WINDOW_APP, kind=A.KIND_GEAR_CHANGER,
                          seed=seed)
    p.candidate(c.devnum)
    for _ in range(limit):
        page = c.radiant_message().packets[0]
        c.clock.advance(c.observer_period_ms())
        if p.state == "matching" and page[0] == A.PAGE_PAIRING:
            frame = A.decode_pairing_frame(page)
            if frame["frame"] == "beacon" and \
                    frame["window"] == A.WINDOW_APP and \
                    0 < frame["room"] < MIN_ROOM:
                return "table full", None, None, False
        p.hear(c.devnum, page)
        reply = p.next_reply()
        if reply is not None:
            c.radiant_receive(reply)
            p.acked(True)
        p.tick()
        if p.state in ("confirming", "failed", "table full"):
            break
    if p.state != "confirming":
        return p.state, None, None, False
    ctl = A.RadiantController(p.k_slot, p.slot, c.device_type, c.devnum,
                              c.clock, component=c)
    p.request_sent(c.session_id, ctl.counter)
    got = run(ctl, REQUEST)
    if got is None:
        return "failed", None, None, False
    p.answered(got[0] == A.COMPLETED)
    removed = False
    if old is not None:
        old_ctl = A.RadiantController(old[0], old[1], c.device_type,
                                      c.devnum, c.clock, component=c,
                                      counter=old[2])
        got = run(old_ctl, REQUEST)      # None: not our key any more
        if got is not None and got[0] == A.COMPLETED:
            got = run(ctl, {"opcode": A.OP_REMOVE_CONTROLLER,
                            "slot": old[1]})
            removed = got is not None and got[0] == A.COMPLETED
    got = run(ctl, {"opcode": A.OP_SET_ROLE, "slot": p.slot,
                    "role": A.ROLE_COORDINATOR})
    if got is None or got[0] != A.COMPLETED:
        return "failed", None, None, removed
    return "grouped", p.slot, p.k_slot, removed


def fill_riders(c, until_room):
    n = 0
    while c.room_for(A.ROLE_CONFIG_APP) > until_room:
        c.open_window(A.WINDOW_REMOTE)    # a window takes one
        assert c.pair_radiant(bytes([0x30 + n]) * 16) >= 0
        n += 1
    return n


class GroupingTests(unittest.TestCase):
    def test_grouping_makes_a_coordinator_and_keeps_the_app_room(self):
        c = make()
        c.open_window(A.WINDOW_APP)
        state, slot, key, _ = group(c)
        self.assertEqual(state, "grouped")
        s = c.slots[slot]
        self.assertEqual((s.role, s.pending), (A.ROLE_COORDINATOR, False))
        self.assertEqual(s.k_slot, key)
        self.assertGreaterEqual(c.room_for(A.ROLE_CONFIG_APP), 1)

    def test_a_rider_cannot_make_itself_a_coordinator(self):
        """Why the front opens its configuration window, not a remote one:
        Set Controller Role is the Controllers class (actuator 8)."""
        c = make()
        c.open_window(A.WINDOW_REMOTE)
        index = c.pair_radiant(bytes(range(16)))
        ctl = A.RadiantController(bytes(range(16)), index, c.device_type,
                                  c.devnum, c.clock, component=c)
        self.assertEqual(run(ctl, REQUEST)[0], A.COMPLETED)
        got = run(ctl, {"opcode": A.OP_SET_ROLE, "slot": index,
                        "role": A.ROLE_COORDINATOR})
        self.assertNotEqual(got[0], A.COMPLETED)
        self.assertEqual(c.slots[index].role, A.ROLE_RIDER)

    def test_room_one_would_take_the_app_room(self):
        """Page 60 byte 6 counts the room for an app. With 1 left and no app
        slot, a slot that becomes a coordinator takes the room kept for the
        app (12.20), and the component does not check it on Set Role:
        hence the rear's rule of room 2 (OWNER-PENDING in 3.6.1)."""
        c = make()
        fill_riders(c, until_room=1)
        c.open_window(A.WINDOW_APP)
        index = c.pair_radiant(bytes([0x99]) * 16)
        self.assertGreaterEqual(index, 0)
        ctl = A.RadiantController(bytes([0x99]) * 16, index, c.device_type,
                                  c.devnum, c.clock, component=c)
        self.assertEqual(run(ctl, REQUEST)[0], A.COMPLETED)
        got = run(ctl, {"opcode": A.OP_SET_ROLE, "slot": index,
                        "role": A.ROLE_COORDINATOR})
        self.assertEqual(got[0], A.COMPLETED)        # not checked
        self.assertEqual(c.room_for(A.ROLE_CONFIG_APP), 0)

    def test_room_one_is_table_full_for_the_rear(self):
        c = make()
        riders = fill_riders(c, until_room=1)
        c.open_window(A.WINDOW_APP)
        state, _, _, _ = group(c)
        self.assertEqual(state, "table full")
        self.assertEqual(len(c.used_slots()), riders)

    def test_regroup_removes_the_old_slot_under_its_own_key(self):
        c = make()
        c.open_window(A.WINDOW_APP)
        state, first, key1, _ = group(c, seed=1)
        self.assertEqual(state, "grouped")
        c.open_window(A.WINDOW_APP)
        state, second, _, removed = group(c, seed=2,
                                          old=(key1, first, 1000))
        self.assertEqual(state, "grouped")
        self.assertTrue(removed)
        self.assertIsNone(c.slots[first])
        self.assertEqual(c.slots[second].role, A.ROLE_COORDINATOR)

    def test_regroup_leaves_a_slot_held_by_another_key(self):
        c = make()
        c.open_window(A.WINDOW_REMOTE)
        lever = c.pair_radiant(bytes([0x55]) * 16)
        c.open_window(A.WINDOW_APP)
        state, slot, _, removed = group(c, old=(bytes([0xAA]) * 16, lever,
                                                500))
        self.assertEqual(state, "grouped")
        self.assertFalse(removed)
        self.assertEqual(c.slots[lever].role, A.ROLE_RIDER)
        self.assertEqual(c.slots[slot].role, A.ROLE_COORDINATOR)


if __name__ == "__main__":
    unittest.main()
