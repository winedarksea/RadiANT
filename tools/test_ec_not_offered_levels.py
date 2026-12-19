#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The owner rulings of 2026-12-19 in the reference model
(tools/ant_component.py):

- not offered is one case (docs/radiant-actuator.md section 12.2), and the
  brake's *ABS off by command* (docs/radiant-future-components.md section
  3.1): Set ABS Mode 0 refused *not supported* unless the maker sets kind
  feature bit 20, in both states of that choice;
- the BLE security level per operation (actuator 10.2): display open, the
  Control Point and RACP subscriptions at level 2, their writes at 2 or at
  the declared 4, Add Controller at 4 always, and the maker's level 4 for
  everything (CONFIG_RADIANT_BLE_ECOMP_L4_ALL), which refuses a lower bond.
"""

from __future__ import annotations

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import ant_component as A  # noqa: E402


def brake(**kw):
    c = A.Brake(clock=A.FakeClock(1000.0), **kw)
    c.confirm_stationary()
    return c


def set_abs(c, mode):
    """SET_ABS_MODE from a configuration app slot on BLE: (state, reason)
    of the procedure."""
    c.open_window(A.WINDOW_APP)
    h = c.ble_connect("C0FFEE000001")
    assert c.ble_pair(h, level=2) >= 0
    att = c.ble_write(h, A.CHAR_CONTROL_POINT, A.encode_control_point(
        c.kind, {"opcode": A.OP_REQUEST_CONTROL, "description_revision": 0xFF,
                 "battery": 0xFD, "battery_status": 0xFF}))
    assert att == A.ATT_OK
    att = c.ble_write(h, A.CHAR_CONTROL_POINT, A.encode_control_point(
        c.kind, {"opcode": A.OP_BRAKE_SET_ABS_MODE, "abs_mode": mode}))
    assert att == A.ATT_OK
    p = c.last_proc
    return p.state, p.reason, c.ble_out[-1].value if c.ble_out else b""


class AbsOffByCommand(unittest.TestCase):
    def test_default_refuses_off_not_supported(self):
        c = brake()
        self.assertFalse(c.features & A.Brake.FB_ABS_OFF)
        state, reason, _ = set_abs(c, 0)
        self.assertEqual((state, reason), (A.REJECTED, A.R_NOT_SUPPORTED))
        self.assertEqual(c.abs_state, 1)            # still ready
        self.assertNotEqual(c.params.get(21), 0)

    def test_default_refusal_is_invalid_parameter_on_ble(self):
        c = brake()
        set_abs(c, 0)
        cps = [tx.value for tx in c.ble_out
               if tx.char == A.CHAR_CONTROL_POINT]
        self.assertEqual(cps[-1][:3], bytes([
            A.CP_RESPONSE, A.OP_BRAKE_SET_ABS_MODE, A.CP_INVALID_PARAMETER]))

    def test_default_takes_the_other_modes(self):
        c = brake()
        state, _, _ = set_abs(c, 2)
        self.assertEqual(state, A.COMPLETED)
        self.assertEqual(c.params[21], 2)

    def test_out_of_range_before_not_offered(self):
        c = brake()
        state, reason, _ = set_abs(c, 4)
        self.assertEqual((state, reason), (A.REJECTED, A.R_OUT_OF_RANGE))

    def test_maker_bit_takes_off(self):
        c = brake(abs_off_by_command=True)
        self.assertTrue(c.features & A.Brake.FB_ABS_OFF)
        state, _, _ = set_abs(c, 0)
        self.assertEqual(state, A.COMPLETED)
        self.assertEqual(c.abs_state, 4)            # off by rider

    def test_maker_bit_still_needs_stationary(self):
        c = brake(abs_off_by_command=True)
        c.activity_gated = True
        c.set_sensor(True)
        state, reason, _ = set_abs(c, 0)
        self.assertEqual((state, reason), (A.BLOCKED, A.R_NOT_STATIONARY))

    def test_no_abs_no_bit(self):
        c = brake(abs_fitted=False, abs_off_by_command=True)
        self.assertFalse(c.features & A.Brake.FB_ABS_OFF)
        self.assertNotIn(A.OP_BRAKE_SET_ABS_MODE, c.command_set())


class Levels(unittest.TestCase):
    def comp(self, level4=False, l4_all=False):
        c = A.Dropper(clock=A.FakeClock(1000.0), ble_level4=level4)
        c.ble_l4_all = l4_all
        return c

    def test_default_table(self):
        c = self.comp()
        data = A.DATA_CHARS[A.KIND_DROPPER]
        need = c.ble_level_needed
        # Feature alone is open (discovery); display needs level 2 (owner
        # ruling 2026-12-19, 23.3)
        self.assertEqual(need(A.CHAR_FEATURE, A.ACCESS_READ), 1)
        self.assertEqual(need(data, A.ACCESS_READ), 2)
        for ch in (A.CHAR_STATUS, A.CHAR_EVENT, data,
                   A.CHAR_CONTROL_POINT, A.CHAR_RACP):
            self.assertEqual(need(ch, A.ACCESS_SUBSCRIBE), 2)
        self.assertEqual(need(A.CHAR_CONTROL_POINT, A.ACCESS_WRITE,
                              A.OP_REQUEST_CONTROL), 2)
        self.assertEqual(need(A.CHAR_RACP, A.ACCESS_WRITE), 2)
        self.assertEqual(need(A.CHAR_CONTROL_POINT, A.ACCESS_WRITE,
                              A.OP_ADD_CONTROLLER), 4)

    def test_declared_level4_writes(self):
        c = self.comp(level4=True)
        self.assertEqual(c.ble_level_needed(A.CHAR_CONTROL_POINT,
                                            A.ACCESS_WRITE, 0x00), 4)
        self.assertEqual(c.ble_level_needed(A.CHAR_RACP, A.ACCESS_WRITE), 4)
        # display stays open, subscriptions at 2
        self.assertEqual(c.ble_level_needed(A.CHAR_FEATURE, A.ACCESS_READ), 1)
        self.assertEqual(c.ble_level_needed(A.CHAR_CONTROL_POINT,
                                            A.ACCESS_SUBSCRIBE), 2)

    def test_l4_all_everything(self):
        c = self.comp(level4=True, l4_all=True)
        for op in (A.ACCESS_READ, A.ACCESS_SUBSCRIBE, A.ACCESS_WRITE):
            for ch in (A.CHAR_FEATURE, A.CHAR_STATUS, A.CHAR_CONTROL_POINT):
                self.assertEqual(c.ble_level_needed(ch, op), 4)

    def test_display_link_at_level2_on_level4_component(self):
        """The ruling's setup: a head unit bonded at level 2 reads and
        subscribes; its command is refused, Insufficient Authentication."""
        c = self.comp(level4=True)
        c.open_window(A.WINDOW_APP)
        h = c.ble_connect("C0FFEE000002")
        self.assertGreaterEqual(c.ble_pair(h, level=2), 0)
        for ch in (A.CHAR_FEATURE, A.DATA_CHARS[A.KIND_DROPPER]):
            self.assertEqual(c.ble_access(h, ch, A.ACCESS_READ), A.ATT_OK)
        for ch in (A.CHAR_STATUS, A.CHAR_CONTROL_POINT, A.CHAR_RACP):
            self.assertEqual(c.ble_access(h, ch, A.ACCESS_SUBSCRIBE),
                             A.ATT_OK)
        self.assertEqual(c.ble_write(h, A.CHAR_CONTROL_POINT, bytes([
            A.OP_REQUEST_CONTROL, 0xFF, 0xFD, 0xFF])),
            A.ATT_INSUFFICIENT_AUTHENTICATION)

    def test_open_link_reads_feature_only(self):
        """An unencrypted link reads Feature and nothing else: the Data
        read and every subscription are Insufficient Encryption."""
        c = self.comp()
        h = c.ble_connect("C0FFEE000003")
        self.assertEqual(c.ble_access(h, A.CHAR_FEATURE, A.ACCESS_READ),
                         A.ATT_OK)
        self.assertEqual(c.ble_access(h, A.DATA_CHARS[A.KIND_DROPPER],
                                      A.ACCESS_READ),
                         A.ATT_INSUFFICIENT_ENCRYPTION)
        for ch in (A.CHAR_STATUS, A.CHAR_EVENT, A.DATA_CHARS[A.KIND_DROPPER],
                   A.CHAR_CONTROL_POINT, A.CHAR_RACP):
            self.assertEqual(c.ble_access(h, ch, A.ACCESS_SUBSCRIBE),
                             A.ATT_INSUFFICIENT_ENCRYPTION)

    def test_add_controller_needs_level4_always(self):
        c = self.comp()
        c.open_window(A.WINDOW_APP)
        h = c.ble_connect("C0FFEE000004")
        self.assertGreaterEqual(c.ble_pair(h, level=2), 0)
        body = A.encode_control_point(c.kind, {
            "opcode": A.OP_ADD_CONTROLLER, "role": 0, "transport": 0,
            "k_slot": bytes(range(16)).hex()})
        self.assertEqual(c.ble_write(h, A.CHAR_CONTROL_POINT, body),
                         A.ATT_INSUFFICIENT_AUTHENTICATION)
        # the same link's other commands are level 2 here
        self.assertEqual(c.ble_write(h, A.CHAR_CONTROL_POINT, bytes([
            A.OP_REQUEST_CONTROL, 0xFF, 0xFD, 0xFF])), A.ATT_OK)

    def test_add_controller_at_level4(self):
        c = self.comp()
        c.open_window(A.WINDOW_APP)
        h = c.ble_connect("C0FFEE000005")
        self.assertGreaterEqual(c.ble_pair(h, level=4), 0)
        c.ble_write(h, A.CHAR_CONTROL_POINT, bytes([
            A.OP_REQUEST_CONTROL, 0xFF, 0xFD, 0xFF]))
        body = A.encode_control_point(c.kind, {
            "opcode": A.OP_ADD_CONTROLLER, "role": 0, "transport": 0,
            "k_slot": bytes(range(16)).hex()})
        self.assertEqual(c.ble_write(h, A.CHAR_CONTROL_POINT, body), A.ATT_OK)
        self.assertEqual(c.last_proc.opcode, A.OP_ADD_CONTROLLER)

    def test_l4_all_refuses_a_lower_bond(self):
        c = self.comp(level4=True, l4_all=True)
        c.open_window(A.WINDOW_APP)
        h = c.ble_connect("C0FFEE000006")
        self.assertEqual(c.ble_pair(h, level=2), -A.R_NOT_PERMITTED)
        self.assertIsNone(c._ble_slot("C0FFEE000006"))
        self.assertEqual(c.ble_access(h, A.CHAR_FEATURE, A.ACCESS_READ),
                         A.ATT_INSUFFICIENT_ENCRYPTION)
        h2 = c.ble_connect("C0FFEE000007")
        self.assertGreaterEqual(c.ble_pair(h2, level=4), 0)
        self.assertEqual(c.ble_access(h2, A.CHAR_FEATURE, A.ACCESS_READ),
                         A.ATT_OK)


if __name__ == "__main__":
    unittest.main()
