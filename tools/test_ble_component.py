#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""tools/ble_component.py without hardware or Bleak: a fake `bleak` module
whose client is ModelBleakClient on an in-process reference component
(tools/ec_reference.py). The hardware path (main --address) runs against
it, and a component that breaks a rule fails the check for that rule."""

from __future__ import annotations

import asyncio
import contextlib
import io
import sys
import types
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import ant_component as A  # noqa: E402
import ble_component as B  # noqa: E402
import ec_reference as R  # noqa: E402

ADDRESS = "C0:FF:EE:12:34:56"


def model(reference="aero-panel"):
    c = R.build(reference, clock=A.FakeClock(1000.0))
    c.confirm_stationary()
    c.open_window(A.WINDOW_APP)
    c.log_event(A.EV_CALIBRATION, [0, 0])
    return c


def fake_bleak(component, address=ADDRESS):
    """A `bleak` module: the scanner finds the component at `address` only,
    and refuses any scan that is not by address."""
    mod = types.ModuleType("bleak")
    calls = []

    class Device:
        def __init__(self, addr):
            self.address = addr

    class BleakScanner:
        @staticmethod
        async def find_device_by_address(addr, timeout=10.0, **_kw):
            calls.append(("address", addr))
            return Device(addr) if addr.upper() == address.upper() else None

        @staticmethod
        async def discover(*_a, **_kw):
            raise AssertionError("a scan not by address")

        @staticmethod
        async def find_device_by_filter(*_a, **_kw):
            raise AssertionError("a scan not by address")

    def BleakClient(device, **kw):
        assert isinstance(device, Device), "connect by the found device"
        client = B.ModelBleakClient(component, device.address)
        real = client.write_gatt_char

        async def write(uuid, data, response=True):
            await real(uuid, data, response)
            component.advance(20.0)
            client._deliver()
        client.write_gatt_char = write
        return client

    mod.BleakScanner = BleakScanner
    mod.BleakClient = BleakClient
    mod.calls = calls
    return mod


class WithFakeBleak(unittest.TestCase):
    def setUp(self):
        self._saved = sys.modules.get("bleak")

    def tearDown(self):
        if self._saved is None:
            sys.modules.pop("bleak", None)
        else:
            sys.modules["bleak"] = self._saved

    def run_main(self, *argv):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code = B.main(list(argv))
        return code, out.getvalue()

    def test_device_path_passes(self):
        c = model()
        sys.modules["bleak"] = fake = fake_bleak(c)
        code, text = self.run_main("--address", ADDRESS, "--kind", "aero")
        self.assertEqual(code, 0, text)
        self.assertEqual(fake.calls, [("address", ADDRESS)])
        self.assertNotIn("FAIL", text)
        self.assertIn("PASS  bonding", text)

    def test_wrong_address_is_not_found(self):
        sys.modules["bleak"] = fake_bleak(model())
        code, text = self.run_main("--address", "AA:BB:CC:DD:EE:FF",
                                   "--timeout", "1")
        self.assertEqual(code, 1)
        self.assertIn("not found", text)

    def test_address_is_required(self):
        with contextlib.redirect_stderr(io.StringIO()), \
                self.assertRaises(SystemExit):
            B.main([])

    def test_wrong_kind_fails_feature(self):
        sys.modules["bleak"] = fake_bleak(model("tire-reservoir"))
        code, text = self.run_main("--address", ADDRESS, "--kind", "aero")
        self.assertEqual(code, 1)
        self.assertIn("FAIL  feature", text)


class Checks(unittest.TestCase):
    def run_checks(self, c, kind=None, client_hook=None, pair_level=2,
                   **kw):
        async def go():
            client = B.ModelBleakClient(c, ADDRESS)
            if client_hook is not None:
                client_hook(client)
            async with client:
                return await B.conformance(client, kind=kind,
                                           sleep=client.sleep,
                                           pair_level=pair_level, **kw)
        return {x.name: x for x in asyncio.run(go())}

    def test_delete_by_default_matches_no_record(self):
        """B8: on a device the delete check names records past the last,
        so one that wrongly takes it deletes nothing; operator all only
        when asked."""
        for delete_all in (False, True):
            c = model()
            c.log_event(A.EV_CALIBRATION, [1, 0])
            sent = []
            real = c._racp

            def spy(conn, slot, value, real=real, sent=sent):
                if value[0] == A.RACP_DELETE:
                    sent.append(A.decode_racp(value))
                return real(conn, slot, value)
            c._racp = spy
            checks = self.run_checks(c, racp_delete_all=delete_all)
            self.assertTrue(checks["racp delete"].ok)
            self.assertEqual(len(sent), 1)
            if delete_all:
                self.assertEqual(sent[0]["operator"], A.RACP_OP_ALL)
            else:
                self.assertEqual(sent[0]["operator"], A.RACP_OP_GE)
                # past both events the report check saw
                self.assertGreater(sent[0]["operand"], 1)

    def test_feature_read_failure_is_a_fail(self):
        """B9: a backend error reading Feature is a FAIL, not a crash."""
        def hook(client):
            real = client.read_gatt_char

            async def read(uuid):
                if str(uuid).lower() == B.FEATURE:
                    raise OSError("GATT read failed")
                return await real(uuid)
            client.read_gatt_char = read
        checks = self.run_checks(model(), client_hook=hook)
        self.assertFalse(checks["feature"].ok)
        self.assertIn("read failed", checks["feature"].detail)

    def test_request_control_write_failure_is_a_fail(self):
        """B9: the Request Control write after bonding refused is a FAIL."""
        def hook(client):
            real = client.write_gatt_char

            async def write(uuid, data, response=True):
                if client.paired_once and str(uuid).lower() == \
                        B.CONTROL_POINT:
                    raise OSError("write failed")
                return await real(uuid, data, response)
            real_pair = client.pair
            client.paired_once = False

            async def pair(**kw):
                got = await real_pair(**kw)
                client.paired_once = True
                return got
            client.write_gatt_char = write
            client.pair = pair
        checks = self.run_checks(model(), client_hook=hook)
        self.assertFalse(checks["control point"].ok)
        self.assertNotIn("racp report", checks)

    def test_pair_returning_none_is_bonded(self):
        """Bleak's pair() on Windows returns None, not True: the bond held
        (no exception), so the check passes as its text says."""
        def hook(client):
            real_pair = client.pair

            async def pair(**kw):
                await real_pair(**kw)
                return None
            client.pair = pair
        checks = self.run_checks(model(), client_hook=hook)
        self.assertTrue(checks["bonding"].ok)
        self.assertEqual(checks["bonding"].detail, "bonded, encrypted")
        self.assertTrue(checks["control point"].ok)

    def test_pair_returning_false_fails_bonding(self):
        def hook(client):
            async def pair(**kw):
                return False
            client.pair = pair
        checks = self.run_checks(model(), client_hook=hook)
        self.assertFalse(checks["bonding"].ok)
        self.assertNotIn("control point", checks)

    def test_level4_for_everything_bonds_first(self):
        """CONFIG_RADIANT_BLE_ECOMP_L4_ALL (10.2): Feature is refused open,
        the run bonds at level 4 first and every check passes."""
        c = model("brake-hydraulic-abs")
        c.ble_l4_all = c.ble_level4 = True
        checks = self.run_checks(c, pair_level=4)
        self.assertIsNone(checks["open read"].ok)
        self.assertIsNone(checks["unencrypted"].ok)
        bad = [x.line() for x in checks.values() if x.ok is False]
        self.assertEqual(bad, [])
        self.assertTrue(checks["control point"].ok)

    def test_level4_for_everything_refuses_a_level2_bond(self):
        c = model("brake-hydraulic-abs")
        c.ble_l4_all = c.ble_level4 = True
        checks = self.run_checks(c, pair_level=2)
        self.assertFalse(checks["bonding"].ok)
        self.assertNotIn("feature", checks)

    def test_declared_level4_needs_a_level4_bond(self):
        c = model()
        c.ble_level4 = True
        self.assertFalse(self.run_checks(c)["control point"].ok)
        c = model()
        c.ble_level4 = True
        checks = self.run_checks(c, pair_level=4)
        self.assertEqual([x.line() for x in checks.values()
                          if x.ok is not True], [])

    def test_every_kind_passes(self):
        for ref in ("dropper-powered", "brake-hydraulic-abs", "tire-reservoir",
                    "strength-machine", "shift-rear-primary",
                    "shift-front-other-maker", "shift-hub",
                    "fan-three-speed"):
            with self.subTest(ref):
                checks = self.run_checks(model(ref))
                self.assertEqual(len(checks), 18)
                bad = [x.line() for x in checks.values() if x.ok is not True]
                self.assertEqual(bad, [])

    def test_display_refused_on_the_unencrypted_link(self):
        """10.2 (owner ruling 2026-12-19): Feature is open, a Data read and
        a Status subscription on the unencrypted link are refused."""
        checks = self.run_checks(model())
        self.assertTrue(checks["display"].ok)
        self.assertIn("Insufficient Encryption", checks["display"].detail)
        self.assertTrue(checks["data"].ok)

    def test_open_display_is_a_fail(self):
        """A component that serves display on the unencrypted link (the
        rule before the ruling) fails check 4."""
        c = model()
        real = c.ble_level_needed

        def open_display(char, op, opcode=None):
            if op != A.ACCESS_WRITE:
                return 1
            return real(char, op, opcode)
        c.ble_level_needed = open_display
        checks = self.run_checks(c)
        self.assertIs(checks["display"].ok, False)
        self.assertIn("Data read", checks["display"].detail)
        self.assertIn("Status subscription", checks["display"].detail)
        self.assertTrue(checks["unencrypted"].ok)

    def test_display_on_an_encrypted_link_is_skipped(self):
        """The link came up encrypted (a bond the host kept): nothing is
        refused, and check 4 cannot be made."""
        c = model()
        real = c.ble_connect

        def encrypted(address, **kw):
            kw.update(encrypted=True, level=2)
            return real(address, **kw)
        c.ble_connect = encrypted
        checks = self.run_checks(c)
        self.assertIsNone(checks["display"].ok)
        self.assertIsNone(checks["unencrypted"].ok)

    def test_unencrypted_write_taken_is_not_a_pass(self):
        c = model()
        real = c.ble_write

        def lax(conn, char, value):
            c.conns[conn].encrypted = True
            c.conns[conn].level = 2
            return real(conn, char, value)
        c.ble_write = lax
        checks = self.run_checks(c)
        self.assertIsNot(checks["unencrypted"].ok, True)

    def test_delete_taken_fails(self):
        c = model()
        real = c._racp

        def deleting(conn, slot, value):
            if value[0] == A.RACP_DELETE:
                c._indicate(conn.handle, A.CHAR_RACP, A.encode_racp({
                    "opcode": A.RACP_RESPONSE, "request_opcode": A.RACP_DELETE,
                    "response_code": A.RACP_SUCCESS}))
                return A.ATT_OK
            return real(conn, slot, value)
        c._racp = deleting
        checks = self.run_checks(c)
        self.assertFalse(checks["racp delete"].ok)
        self.assertTrue(checks["racp report"].ok)

    def test_truncated_feature_fails(self):
        c = model()
        c.feature_value = lambda: bytes(10)
        self.assertFalse(self.run_checks(c)["feature"].ok)

    def test_no_window_fails_bonding(self):
        c = model()
        c._close_window()
        checks = self.run_checks(c)
        self.assertFalse(checks["bonding"].ok)
        self.assertNotIn("control point", checks)

    def test_no_service(self):
        c = model()
        c.has_ble = False
        checks = self.run_checks(c)
        self.assertFalse(checks["service"].ok)
        self.assertEqual(len(checks), 1)

    def test_att_code_from_bleak_messages(self):
        self.assertEqual(B.att_code(Exception(
            "Could not write value: Protocol Error 0x0F: Insufficient "
            "Encryption")), A.ATT_INSUFFICIENT_ENCRYPTION)
        self.assertEqual(B.att_code(Exception("Insufficient Authentication")),
                         A.ATT_INSUFFICIENT_AUTHENTICATION)
        self.assertIsNone(B.att_code(Exception("timeout")))
        # B10: parsed, not a substring
        self.assertEqual(B.att_code(Exception(
            "org.bluez.Error.Failed: ATT error: 0x05")),
            A.ATT_INSUFFICIENT_AUTHENTICATION)
        self.assertEqual(B.att_code(Exception(
            "write to handle 0x0F55 failed: error 0x0e")), 0x0E)
        self.assertIsNone(B.att_code(Exception("timeout after 0x0f05 ms")))
        e = Exception("Protocol Error 0x0F")
        e.att_code = 0x05
        self.assertEqual(B.att_code(e), 0x05)

    def test_uuids(self):
        self.assertEqual(B.char_of(B.CONTROL_POINT), A.CHAR_CONTROL_POINT)
        self.assertEqual(B.char_of(B.RACP.upper()), A.CHAR_RACP)
        self.assertEqual(B.char_of(B.data_uuid(A.KIND_FAN)),
                         A.DATA_CHARS[A.KIND_FAN])
        self.assertTrue(B.SERVICE.startswith("cca40001-"))


class SelfTest(unittest.TestCase):
    def test_self_test(self):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code = B.main(["--self-test"])
        self.assertEqual(code, 0, out.getvalue())
        self.assertEqual(out.getvalue().count("18/18 not failed"), 8)


if __name__ == "__main__":
    unittest.main()
