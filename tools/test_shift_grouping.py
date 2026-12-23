#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Grouping a rear and a front gear changer by buttons
(docs/radiant-shifting.md 3.6.1, owner ruling 20) on the reference model:
the front's configuration window, the rear as a controller's pairer
(tools/ant_section28.py RadiantPairer), Request Control, Set Controller Role to
bike coordinator, and only then the old slot's removal by itself under its own
key (owner ruling 105: confirm the new one first).

The C side is apps/equipment/src/eq_gpair.c with its ztests in
apps/equipment/tests/fwd. The component model needs no change for it: these
cases pin what the rear relies on (a configuration app may set its own role
and remove any slot; a rider may not; every slot may remove itself), and the
room kept for an app: the component refuses a Set Controller Role that would
take it (12.20), so the rear takes any window with room and, refused, gives its
old slot the app's role until the new one is made (the old slot is never removed
before that), or removes its own new slot and ends *table full* (2026-12-19
follow-up; the old room-2 rule is gone)."""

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


def make():
    return A.make_component("gear_changer", clock=A.FakeClock(1000.0),
                            gear_count=2)


def run(ctl, fields):
    return ctl.result(ctl.send(fields))


def controlled(c, old):
    """The old slot's own controller, when it answers its key; else None."""
    ctl = A.RadiantController(old[0], old[1], c.device_type, c.devnum,
                              c.clock, component=c, counter=old[2])
    got = run(ctl, REQUEST)              # None: not our key any more
    return ctl if got is not None and got[0] == A.COMPLETED else None


def set_role(slot, role):
    return {"opcode": A.OP_SET_ROLE, "slot": slot, "role": role}


def group(c, seed=7, old=None, limit=600, lose_role=False, lent=None):
    """The rear's pairing action on `c`'s open app window, then the join.
    `old`: (k_slot, slot, first counter) of the grouping it replaces.
    `lose_role`: Set Role never arrives. `lent`: called when the old slot has the
    app's role; the rear stops then.
    Returns (state, slot, k_slot, removed)."""
    p = S28.RadiantPairer(c.clock, A.WINDOW_APP, kind=A.KIND_GEAR_CHANGER,
                          seed=seed)
    p.candidate(c.devnum)
    for _ in range(limit):
        page = c.radiant_message().packets[0]
        c.clock.advance(c.observer_period_ms())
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
    role = {"opcode": A.OP_SET_ROLE, "slot": p.slot,
            "role": A.ROLE_COORDINATOR}
    if lose_role:
        run(ctl, {"opcode": A.OP_REMOVE_CONTROLLER, "slot": p.slot})
        return "failed", None, None, False
    got = run(ctl, role)
    if (got is not None and got[:2] == (A.REJECTED, A.R_CONTROLLERS_FULL)
            and old is not None and controlled(c, old) is not None):
        # the old slot takes the place kept for an app
        got = run(ctl, set_role(old[1], A.ROLE_CONFIG_APP))
        assert got[0] == A.COMPLETED, got
        if lent is not None:
            lent(p.slot)
            run(ctl, {"opcode": A.OP_REMOVE_CONTROLLER, "slot": p.slot})
            return "failed", None, None, False
        got = run(ctl, role)
    if got is not None and (got[0], got[1]) == (A.REJECTED,
                                                A.R_CONTROLLERS_FULL):
        # the room kept for an app: give the slot back (eq_gpair.c
        # STEP_REMOVE_SELF), the pairer's table is full
        run(ctl, {"opcode": A.OP_REMOVE_CONTROLLER, "slot": p.slot})
        return "table full", None, None, removed
    if got is None or got[0] != A.COMPLETED:
        return "failed", None, None, removed
    if old is not None and not removed:
        old_ctl = controlled(c, old)
        if old_ctl is not None:
            got = run(old_ctl, {"opcode": A.OP_REMOVE_CONTROLLER,
                                "slot": old[1]})
            removed = got is not None and got[0] == A.COMPLETED
    return "grouped", p.slot, p.k_slot, removed


def confirmed(c, key):
    """A slot of a grouping that failed after Request Control."""
    c.open_window(A.WINDOW_APP)
    index = c.pair_radiant(key)
    ctl = A.RadiantController(key, index, c.device_type, c.devnum, c.clock,
                              component=c)
    assert run(ctl, REQUEST)[0] == A.COMPLETED
    return ctl, index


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

    def test_room_one_set_role_keeps_the_app_room(self):
        """Page 60 byte 6 counts the room for an app. With 1 left and no app
        slot, a slot that became a coordinator would take the room kept for
        the app (12.20): Set Role is refused, controllers full (2026-12-19
        follow-up; this case asserted COMPLETED, "not checked", before)."""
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
        self.assertEqual(got[:2], (A.REJECTED, A.R_CONTROLLERS_FULL))
        self.assertEqual(c.slots[index].role, A.ROLE_CONFIG_APP)

    def test_room_one_is_table_full_for_the_rear(self):
        c = make()
        riders = fill_riders(c, until_room=1)
        c.open_window(A.WINDOW_APP)
        state, _, _, _ = group(c)
        self.assertEqual(state, "table full")
        self.assertEqual(len(c.used_slots()), riders)   # its own slot gone
        self.assertEqual(c.room_for(A.ROLE_CONFIG_APP), 1)

    def test_room_one_with_an_app_present_groups(self):
        """An app slot already holds the kept room: room 1 is enough."""
        c = make()
        c.open_window(A.WINDOW_APP)
        assert c.pair_radiant(bytes([0x77]) * 16) >= 0     # the app
        fill_riders(c, until_room=1)
        c.open_window(A.WINDOW_APP)
        state, slot, _, _ = group(c)
        self.assertEqual(state, "grouped")
        self.assertEqual(c.slots[slot].role, A.ROLE_COORDINATOR)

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

    def test_a_failed_regrouping_leaves_the_old_slot(self):
        """Owner ruling 105: nothing of the old group is touched before Set
        Controller Role is answered."""
        c = make()
        c.open_window(A.WINDOW_APP)
        _, first, key1, _ = group(c, seed=1)
        c.open_window(A.WINDOW_APP)
        state, _, _, removed = group(c, seed=2, old=(key1, first, 1000),
                                     lose_role=True)
        self.assertEqual((state, removed), ("failed", False))
        self.assertEqual(len(c.used_slots()), 1)
        self.assertEqual(c.slots[first].role, A.ROLE_COORDINATOR)
        self.assertIsNotNone(controlled(c, (key1, first, 2000)))

    def test_the_old_slot_lends_its_place_for_want_of_room(self):
        c = make()
        c.open_window(A.WINDOW_APP)
        _, first, key1, _ = group(c, seed=1)
        riders = fill_riders(c, until_room=1)
        c.open_window(A.WINDOW_APP)
        state, second, _, removed = group(c, seed=2, old=(key1, first, 1000))
        self.assertEqual((state, removed), ("grouped", True))
        self.assertEqual(len(c.used_slots()), riders + 1)
        self.assertEqual(c.slots[second].role, A.ROLE_COORDINATOR)
        # its key not answered (another rear's slot): it stays, table full
        c.open_window(A.WINDOW_APP)
        state, _, _, removed = group(c, seed=3,
                                     old=(bytes([0xAA]) * 16, second, 1000))
        self.assertEqual((state, removed), ("table full", False))
        self.assertEqual(len(c.used_slots()), riders + 1)

    def test_a_lent_slot_takes_its_own_role_back(self):
        c = make()
        c.open_window(A.WINDOW_APP)
        _, first, key1, _ = group(c, seed=1)
        fill_riders(c, until_room=1)
        c.open_window(A.WINDOW_APP)
        seen = []

        def lent(new):
            seen.append((c.slots[first].role, c.slots[new].role))

        state, _, _, removed = group(c, seed=2, old=(key1, first, 1000),
                                     lent=lent)
        self.assertEqual((state, removed), ("failed", False))
        self.assertEqual(seen, [(A.ROLE_CONFIG_APP, A.ROLE_CONFIG_APP)])
        ctl = controlled(c, (key1, first, 2000))
        self.assertIsNotNone(ctl)
        self.assertEqual(run(ctl, set_role(first, A.ROLE_COORDINATOR))[0],
                         A.COMPLETED)
        self.assertEqual(c.slots[first].role, A.ROLE_COORDINATOR)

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

    # Owner ruling 100: a failed grouping cleans up after itself. What the
    # rear relies on: a slot removes itself in either role, once.

    def test_a_failed_groupings_slot_removes_itself(self):
        for made_coordinator in (False, True):
            c = make()
            ctl, index = confirmed(c, bytes([0x99]) * 16)
            if made_coordinator:
                self.assertEqual(run(ctl, {
                    "opcode": A.OP_SET_ROLE, "slot": index,
                    "role": A.ROLE_COORDINATOR})[0], A.COMPLETED)
            remove = {"opcode": A.OP_REMOVE_CONTROLLER, "slot": index}
            self.assertEqual(run(ctl, remove)[0], A.COMPLETED)
            self.assertIsNone(c.slots[index])
            # not a slot any more: silence, never an answer
            self.assertIsNone(run(ctl, remove))

    def test_a_pending_slot_refuses_its_removal(self):
        """*Not permitted* tells the rear the front frees it by itself."""
        c = make()
        c.open_window(A.WINDOW_APP)
        key = bytes([0x98]) * 16
        index = c.pair_radiant(key)
        c.slots[index].pending = True
        ctl = A.RadiantController(key, index, c.device_type, c.devnum,
                                  c.clock, component=c)
        got = run(ctl, {"opcode": A.OP_REMOVE_CONTROLLER, "slot": index})
        self.assertEqual(got[:2], (A.REJECTED, A.R_NOT_PERMITTED))
        self.assertIsNotNone(c.slots[index])


if __name__ == "__main__":
    unittest.main()
