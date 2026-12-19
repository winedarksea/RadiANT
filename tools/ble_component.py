#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""BLE conformance run against an Equipment Component's GATT service
(docs/radiant-actuator.md section 23), from a PC with Bleak.

    # Bleak is optional and goes into a git-ignored folder, never into the
    # NCS toolchain (as archive/spikes/act_latency/tools/act_phone.py):
    python -m pip install --target build/pydeps bleak

    # Open the component's app pairing window first (its button), then:
    python tools/ble_component.py --address C0:FF:EE:12:34:56

    # No hardware: an in-process component (tools/ec_reference.py) behind a
    # Bleak look-alike runs the same checks, for every kind or one device
    python tools/ble_component.py --self-test
    python tools/ble_component.py --self-test --reference tire-reservoir

The device is chosen **by address only** (--address is required). A scan by
the service UUID alone once connected to a real trainer on this bench: the
address is what names the device under test.

Checks, in order (each PASS, FAIL or SKIP with the reason):

 1. service       the Equipment Component Service is present
 2. feature       Feature (Read Long): the fixed part, kind, profile
                  version 1, whole 7-byte declaration records (23.7)
 3. unencrypted   a Control Point write on the unencrypted link is refused
                  (Insufficient Encryption or Authentication); SKIP if the
                  link came up already encrypted (a bond Windows still
                  holds: remove the device in Settings and run again)
 4. display       on that link, a read of the kind's Data and a
                  subscription to Status (asked before check 3) are
                  refused (Insufficient Encryption or Authentication):
                  display needs level 2 (10.2, 23.3). FAIL if taken on a
                  link check 3 proved unencrypted; SKIP if the link came
                  up already encrypted
 5. bonding       LE Secure Connections bonding inside the app window
                  (Bleak pair(); Bleak cannot show the pairing method, so
                  this is "bonded and encrypted", LESC by the component's
                  own refusal of legacy pairing), at --level (2 by
                  default; 4 for a component that declares level 4)
 5a. data         on the bonded link, the kind's Data characteristic reads
                  and decodes (23.2)

Feature alone is readable before pairing, for discovery; the other reads
and every subscription need level 2 (10.2, owner ruling 2026-12-19: a
display-only head unit holds a level-2 link). A component built with level
4 for everything (CONFIG_RADIANT_BLE_ECOMP_L4_ALL) refuses even Feature:
the run then says so, bonds first (check 5, which needs --level 4), reads
Feature and Data on the bonded link, and skips checks 3 and 4. The
subscriptions are made after bonding in either case.
 6. control point Request Control: indication 0x80 / success, then Status
 7. status        the Status notification decodes as procedure record 1
                  with the request opcode, a terminal state
 8. cp query      Get Parameter 6 (default maximum age): success with
                  page 51 bytes in the response
 9. cp unknown    an unassigned opcode (0x1F) is *Op Code not supported*
10. racp report   opcode 1, operator all: Event notifications (page 34
                  bytes 1-7), then Success or No records
11. racp first/last/ge/le  opcode 1 with operators 5, 6, 3, 2
12. racp number   opcode 4: the count equals the records of check 10
13. racp abort    opcode 3: Success
14. racp delete   opcode 2: refused, *Op Code not supported* (23.6). On a
                  device it asks to delete records past the last one (a
                  filter no record matches), so a non-conforming device
                  that takes it deletes nothing; operator *all* only with
                  --racp-delete-all (the self-test uses it)

Exit status 0 only if no check failed. Codecs come from
tools/ant_component.py.

Python interface: ``conformance(client, kind=None, sleep=asyncio.sleep)``
returns ``[Check]``; ``ModelBleakClient(component, address)`` is a Bleak
client look-alike on an in-process component (the self-test and the tests
use it); ``main(argv)``.
"""

from __future__ import annotations

import argparse
import asyncio
import dataclasses
import os
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(HERE))

import ant_component as A  # noqa: E402

# Third-party packages (bleak) for the host tools: pip --target into the
# build tree, which .gitignore's build*/ already ignores and
# scripts/check_license.py does not walk. RADIANT_PYDEPS overrides.
PYDEPS = Path(os.environ.get("RADIANT_PYDEPS", ROOT / "build" / "pydeps"))

SERVICE = A.uuid(A.CHAR_SERVICE).lower()
FEATURE = A.uuid(A.CHAR_FEATURE).lower()
CONTROL_POINT = A.uuid(A.CHAR_CONTROL_POINT).lower()
STATUS = A.uuid(A.CHAR_STATUS).lower()
EVENT = A.uuid(A.CHAR_EVENT).lower()
# The SIG RACP: a 16-bit SIG UUID, not a RadiANT alias.
RACP = "00002a52-0000-1000-8000-00805f9b34fb"
UNASSIGNED_OPCODE = 0x1F
ANSWER_WAIT_S = 3.0
FEATURE_FIXED_LEN = sum(w for _n, w in A.FEATURE_FIXED)

ATT_REFUSALS = {A.ATT_INSUFFICIENT_ENCRYPTION: "Insufficient Encryption",
                A.ATT_INSUFFICIENT_AUTHENTICATION: "Insufficient Authentication"}


def data_uuid(kind):
    return A.uuid(A.DATA_CHARS[kind]).lower()


def char_of(uuid: str):
    """The alias of a UUID of this service, or RACP."""
    u = str(uuid).lower()
    if u == RACP:
        return A.CHAR_RACP
    for alias in [A.CHAR_SERVICE, A.CHAR_FEATURE, A.CHAR_CONTROL_POINT,
                  A.CHAR_STATUS, A.CHAR_EVENT, A.CHAR_CONTROLLER_CALL,
                  A.CHAR_STRENGTH_ATTEMPT, A.CHAR_STRENGTH_SET,
                  A.CHAR_STRENGTH_LIVE, *A.DATA_CHARS.values()]:
        if A.uuid(alias).lower() == u:
            return alias
    return None


def load_bleak():
    """The bleak module, from build/pydeps if it is there."""
    if PYDEPS.is_dir() and str(PYDEPS) not in sys.path:
        sys.path.insert(0, str(PYDEPS))
    try:
        import bleak
    except ImportError as exc:
        raise SystemExit(
            "bleak is not installed. Run:\n  python -m pip install --target "
            f"{PYDEPS} bleak") from exc
    return bleak


@dataclasses.dataclass
class Check:
    name: str
    ok: bool | None          # None: skipped
    detail: str = ""

    def line(self):
        word = "SKIP" if self.ok is None else "PASS" if self.ok else "FAIL"
        return f"{word:4}  {self.name}" + (f": {self.detail}" if self.detail
                                           else "")


class Inbox:
    """Notifications and indications per characteristic, in order."""

    def __init__(self):
        self.items = {}

    def handler(self, char):
        def on(_sender, data):
            self.items.setdefault(char, []).append(bytes(data))
        return on

    def take(self, char):
        got = self.items.get(char, [])
        self.items[char] = []
        return got


# An ATT error code in a backend's message: "Protocol Error 0x0F: ..."
# (WinRT), "ATT error: 0x0f" (BlueZ). Exactly two hex digits, so 0x0F5 or a
# handle 0x050F is not one.
_ATT_CODE_RE = re.compile(r"(?<![0-9a-z])0x([0-9a-f]{2})(?![0-9a-z])", re.I)


def att_code(exc) -> int | None:
    """The ATT error code a Bleak error carries: its own attribute, else
    the code its message names after "error", else a refusal named in
    words (WinRT and BlueZ put it in the message)."""
    code = getattr(exc, "att_code", None)
    if isinstance(code, int):
        return code
    text = str(exc)
    low = text.lower()
    at = low.find("error")
    if at >= 0:
        m = _ATT_CODE_RE.search(text, at)
        if m:
            return int(m.group(1), 16)
    for code, name in ATT_REFUSALS.items():
        if re.search(r"\b" + re.escape(name.lower()) + r"\b", low):
            return code
    return None


async def _wait(inbox, char, sleep, until, timeout=ANSWER_WAIT_S, step=0.05):
    """Collect `char`'s values until `until(values)` or the timeout."""
    got = []
    t = 0.0
    while True:
        got += inbox.take(char)
        if until(got) or t >= timeout:
            return got
        await sleep(step)
        t += step


async def _bond(client, add, pair_level):
    try:
        bonded = await client.pair(protection_level=pair_level)
        add(Check("bonding", bool(bonded) is not False,
                  "bonded, encrypted" if bonded is not False else
                  "pair() returned False (is the app window open?)"))
        return bonded is not False
    except Exception as exc:               # noqa: BLE001
        add(Check("bonding", False, f"{exc} (is the app window open? "
                  f"level {pair_level}: a component that needs level 4 "
                  f"refuses a lower bond)"))
        return False


async def _stop_notify(client, uuid):
    """Undo a subscription a non-conforming component took on the
    unencrypted link (nothing to undo on a refusal)."""
    try:
        await client.stop_notify(uuid)
    except Exception:                      # noqa: BLE001 - never subscribed
        pass


# In check 3's list: the operation was taken (not refused).
TAKEN = "taken"


def _display_check(display, link_open):
    """Check 3 from [(what, TAKEN or the refusal's ATT code, None when the
    error named none)]: on a link the Control Point write proved
    unencrypted, anything taken is a FAIL; on a link that came up
    encrypted the check cannot be made (SKIP)."""
    taken = [w for w, code in display if code == TAKEN]
    wrong = [f"{w}: refused, but not by encryption ("
             + ("no ATT code" if code is None else f"0x{code:02X}") + ")"
             for w, code in display
             if code != TAKEN and code not in ATT_REFUSALS]
    if taken and not link_open:
        return Check("display", None, f"{', '.join(taken)} taken: the link "
                     "was already encrypted (as check 4)")
    if taken:
        return Check("display", False, f"{', '.join(taken)} taken on the "
                     "unencrypted link: display needs level 2 (10.2)")
    return Check("display", not wrong, "; ".join(wrong) or ", ".join(
        f"{w} {ATT_REFUSALS[code]}" for w, code in display))


async def conformance(client, kind=None, sleep=asyncio.sleep,
                      pair_level=2, racp_delete_all=False):
    """The checks of the module doc against a connected Bleak client.
    `racp_delete_all`: check 14 with operator *all*; otherwise with a
    filter past the last record, which deletes nothing on a device that
    wrongly takes it."""
    checks = []
    add = checks.append

    services = getattr(client, "services", None)
    has = services is not None and services.get_service(SERVICE) is not None
    add(Check("service", has, "" if has else
              f"no service {SERVICE}: not an Equipment Component"))
    if not has:
        return checks

    l4_all = False
    try:
        raw = bytes(await client.read_gatt_char(FEATURE))
    except Exception as exc:               # noqa: BLE001 - backend errors
        code = att_code(exc)
        if code not in ATT_REFUSALS:
            add(Check("feature", False, f"read failed: {exc}"))
            return checks
        # 10.2: the maker's level 4 for everything refuses even Feature
        l4_all = True
        add(Check("open read", None, f"Feature refused before bonding "
                  f"({ATT_REFUSALS[code]}): level 4 for all access, "
                  f"bonding first"))
        if not await _bond(client, add, pair_level):
            return checks
        raw = bytes(await client.read_gatt_char(FEATURE))
    feat = None
    try:
        feat = A.decode_feature(raw)
        problems = []
        if len(raw) < FEATURE_FIXED_LEN:
            problems.append(f"{len(raw)} bytes, the fixed part is "
                            f"{FEATURE_FIXED_LEN}")
        if (len(raw) - FEATURE_FIXED_LEN) % 7:
            problems.append("declarations not whole 7-byte records")
        if feat["kind"] not in A.KIND_CLASSES:
            problems.append(f"kind {feat['kind']}")
        if feat["profile_version"] != 1:
            problems.append(f"profile version {feat['profile_version']}")
        if kind is not None and feat["kind"] != kind:
            problems.append(f"kind {feat['kind']}, expected {kind}")
        add(Check("feature", not problems, "; ".join(problems) or
                  f"kind {A.KIND_NAMES.get(feat['kind'])}, "
                  f"{len(feat['declarations'])} declaration(s), session id "
                  f"{feat['session_id']:08X}, table {feat['table_size']}"))
    except Exception as exc:               # noqa: BLE001 - a bad value
        add(Check("feature", False, f"{raw.hex()}: {exc}"))
    kind = kind if kind is not None else (feat or {}).get("kind")
    if kind not in A.DATA_CHARS:
        return checks

    inbox = Inbox()
    rc = A.encode_control_point(kind, {
        "opcode": A.OP_REQUEST_CONTROL, "description_revision": 0xFF,
        "battery": 0xFD, "battery_status": 0xFF})
    if l4_all:
        add(Check("display", None, "bonded before the first read"))
        add(Check("unencrypted", None, "bonded before the first read"))
    else:
        # 10.2: display needs level 2; Feature alone was open. Asked first,
        # judged after the Control Point write below tells whether the link
        # really is unencrypted.
        display = []
        for what, call in (
                ("Data read", lambda: client.read_gatt_char(data_uuid(kind))),
                ("Status subscription", lambda: client.start_notify(
                    STATUS, inbox.handler(A.CHAR_STATUS)))):
            try:
                await call()
                display.append((what, TAKEN))
            except Exception as exc:       # noqa: BLE001 - backend errors
                display.append((what, att_code(exc)))
        await _stop_notify(client, STATUS)
        try:
            await client.write_gatt_char(CONTROL_POINT, rc, response=True)
            link_open = False
            add(Check("unencrypted", None, "the write was taken: the link "
                      "was already encrypted (a stale bond? remove the "
                      "device in Windows Settings and run again)"))
        except Exception as exc:           # noqa: BLE001 - backend errors
            code = att_code(exc)
            link_open = code in ATT_REFUSALS
            add(Check("unencrypted", link_open,
                      ATT_REFUSALS.get(code, f"refused, but not by "
                                       f"encryption: {exc}")))
        add(_display_check(display, link_open))
        if not await _bond(client, add, pair_level):
            return checks

    try:
        value = bytes(await client.read_gatt_char(data_uuid(kind)))
        fields = A.decode_data(A.DATA_NAMES[kind], value)
        add(Check("data", True, f"{A.DATA_NAMES[kind]}: {len(value)} bytes, "
                  f"{len(fields)} field(s)"))
    except Exception as exc:               # noqa: BLE001
        add(Check("data", False, str(exc)))

    # after bonding: every subscription needs level 2 (10.2), level 4
    # under level 4 for everything
    for uuid, char in ((CONTROL_POINT, A.CHAR_CONTROL_POINT),
                       (STATUS, A.CHAR_STATUS), (EVENT, A.CHAR_EVENT),
                       (RACP, A.CHAR_RACP)):
        await client.start_notify(uuid, inbox.handler(char))
    inbox.take(A.CHAR_CONTROL_POINT)
    inbox.take(A.CHAR_STATUS)

    try:
        await client.write_gatt_char(CONTROL_POINT, rc, response=True)
    except Exception as exc:               # noqa: BLE001 - backend errors
        add(Check("control point", False, f"Request Control write "
                  f"refused after bonding: {exc} (bonded at level "
                  f"{pair_level}: a component that declares level 4 takes "
                  f"commands at level 4 only, --level 4)"))
        return checks
    cp = await _wait(inbox, A.CHAR_CONTROL_POINT, sleep, lambda g: g)
    ok = bool(cp) and cp[0][:3] == bytes([A.CP_RESPONSE, A.OP_REQUEST_CONTROL,
                                          A.CP_SUCCESS])
    add(Check("control point", ok, cp[0].hex().upper() if cp else
              "no indication"))
    st = await _wait(inbox, A.CHAR_STATUS, sleep, lambda g: any(
        x[0] == A.ST_PROCEDURE and A.decode_status(x)["state"] in A.TERMINAL
        for x in g))
    procs = [A.decode_status(x) for x in st if x[0] == A.ST_PROCEDURE]
    good = [p for p in procs if p["request_opcode"] == A.OP_REQUEST_CONTROL
            and p["state"] in A.TERMINAL]
    add(Check("status", bool(good), (
        f"procedure {good[-1]['procedure']}: "
        f"{A.STATE_NAMES[good[-1]['state']]}") if good else
        f"{len(st)} notification(s), none ends Request Control"))

    await client.write_gatt_char(CONTROL_POINT, A.encode_control_point(
        kind, {"opcode": A.OP_GET_PARAMETER,
               "parameter": A.P_DEFAULT_MAX_AGE}), response=True)
    cp = await _wait(inbox, A.CHAR_CONTROL_POINT, sleep, lambda g: g)
    ok = bool(cp) and cp[0][:3] == bytes([
        A.CP_RESPONSE, A.OP_GET_PARAMETER, A.CP_SUCCESS]) and \
        cp[0][3:4] == bytes([A.P_DEFAULT_MAX_AGE])
    add(Check("cp query", ok, cp[0].hex().upper() if cp else "no indication"))
    inbox.take(A.CHAR_STATUS)

    await client.write_gatt_char(CONTROL_POINT, bytes([UNASSIGNED_OPCODE]),
                                 response=True)
    cp = await _wait(inbox, A.CHAR_CONTROL_POINT, sleep, lambda g: g)
    ok = bool(cp) and cp[0][:3] == bytes([A.CP_RESPONSE, UNASSIGNED_OPCODE,
                                          A.CP_NOT_SUPPORTED])
    add(Check("cp unknown", ok, cp[0].hex().upper() if cp else
              "no indication"))
    inbox.take(A.CHAR_STATUS)

    async def racp(fields):
        inbox.take(A.CHAR_EVENT)
        await client.write_gatt_char(RACP, A.encode_racp(fields),
                                     response=True)
        answer = await _wait(inbox, A.CHAR_RACP, sleep, lambda g: g)
        await sleep(0.1)                     # notifications before it
        events = inbox.take(A.CHAR_EVENT)
        return (A.decode_racp(answer[0]) if answer else None), events

    def response_ok(resp, opcode, codes):
        return resp is not None and resp["opcode"] == A.RACP_RESPONSE and \
            resp["request_opcode"] == opcode and resp["response_code"] in codes

    resp, events = await racp({"opcode": A.RACP_REPORT,
                               "operator": A.RACP_OP_ALL})
    numbers = []
    for e in events:
        numbers.append(A.decode_page(0, bytes([A.PAGE_EVENT]) + e)["event"])
    want = A.RACP_SUCCESS if events else A.RACP_NO_RECORDS
    add(Check("racp report", response_ok(resp, A.RACP_REPORT, (want,)) and
              all(len(e) == 7 for e in events),
              f"{len(events)} event(s), response {resp}"))

    for name, operator, operand, expect in (
            ("racp first", A.RACP_OP_FIRST, None, numbers[:1]),
            ("racp last", A.RACP_OP_LAST, None, numbers[-1:]),
            ("racp ge", A.RACP_OP_GE, numbers[-1] if numbers else 0,
             numbers[-1:]),
            ("racp le", A.RACP_OP_LE, numbers[0] if numbers else 0,
             numbers[:1])):
        f = {"opcode": A.RACP_REPORT, "operator": operator,
             "filter_type": A.FILTER_EVENT}
        if operand is not None:
            f["operand"] = operand
        resp, got = await racp(f)
        got_n = [A.decode_page(0, bytes([A.PAGE_EVENT]) + e)["event"]
                 for e in got]
        add(Check(name, response_ok(resp, A.RACP_REPORT, (
            A.RACP_SUCCESS if expect else A.RACP_NO_RECORDS,)) and
            got_n == expect, f"events {got_n}, expected {expect}"))

    inbox.take(A.CHAR_RACP)
    await client.write_gatt_char(RACP, A.encode_racp(
        {"opcode": A.RACP_REPORT_NUMBER, "operator": A.RACP_OP_ALL}),
        response=True)
    ans = await _wait(inbox, A.CHAR_RACP, sleep, lambda g: g)
    n = A.decode_racp(ans[0]) if ans else None
    add(Check("racp number", n is not None and
              n["opcode"] == A.RACP_NUMBER_RESPONSE and
              n["count"] == len(numbers),
              f"{n}, {len(numbers)} record(s) reported"))

    resp, _ = await racp({"opcode": A.RACP_ABORT, "operator": A.RACP_OP_NULL})
    add(Check("racp abort", response_ok(resp, A.RACP_ABORT,
                                        (A.RACP_SUCCESS,)), str(resp)))

    if not racp_delete_all and numbers and max(numbers) >= 0xFFFF:
        add(Check("racp delete", None, "no record number past the last "
                  "(0xFFFF): skipped; --racp-delete-all to run it"))
        return checks
    if racp_delete_all:
        delete = {"opcode": A.RACP_DELETE, "operator": A.RACP_OP_ALL}
    else:
        # past the last record: nothing matches, nothing could go
        delete = {"opcode": A.RACP_DELETE, "operator": A.RACP_OP_GE,
                  "filter_type": A.FILTER_EVENT,
                  "operand": (max(numbers) + 1) if numbers else 0xFFFF}
    resp, got = await racp(delete)
    add(Check("racp delete", response_ok(resp, A.RACP_DELETE, (
        A.RACP_OPCODE_NOT_SUPPORTED,)) and not got, str(resp)))
    return checks


# ==========================================================================
# A Bleak look-alike on an in-process component
# ==========================================================================

class ModelAttError(Exception):
    """An ATT error, worded as Bleak's WinRT backend words it."""

    def __init__(self, code):
        super().__init__(f"Could not write value: Protocol Error 0x{code:02X}: "
                         f"{ATT_REFUSALS.get(code, 'ATT error')}")
        self.att_code = code


class _Services:
    def __init__(self, component):
        self.component = component

    def get_service(self, uuid):
        if str(uuid).lower() == SERVICE and self.component.has_ble:
            return SERVICE
        return None


class ModelBleakClient:
    """bleak.BleakClient's calls on a tools/ant_component.py component: a
    link from `address`, writes through ble_write (an ATT error raises
    ModelAttError), notifications and indications from ble_out to the
    handlers of this link. `sleep(s)` moves the component's clock."""

    def __init__(self, component, address="C0:FF:EE:00:00:01", **_kw):
        self.component = component
        self.address = address
        self.conn = None
        self.handlers = {}
        self.seen = len(component.ble_out)
        self.services = _Services(component)

    @property
    def is_connected(self):
        return self.conn is not None

    async def connect(self, **_kw):
        bonded = self.component._ble_slot(self.address) is not None
        self.conn = self.component.ble_connect(self.address, bonded=bonded,
                                               encrypted=bonded,
                                               level=2 if bonded else 1)
        return True

    async def disconnect(self):
        if self.conn is not None:
            self.component.ble_disconnect(self.conn)
            self.conn = None
        return True

    async def __aenter__(self):
        await self.connect()
        return self

    async def __aexit__(self, *exc):
        await self.disconnect()

    def _deliver(self):
        out = self.component.ble_out
        for tx in out[self.seen:]:
            if tx.conn not in (None, self.conn):
                continue
            h = self.handlers.get(tx.char)
            if h is not None:
                h(tx.char, bytearray(tx.value))
        self.seen = len(out)

    async def read_gatt_char(self, uuid):
        att = self.component.ble_access(self.conn, char_of(uuid),
                                        A.ACCESS_READ)
        if att != A.ATT_OK:
            raise ModelAttError(att)
        return bytearray(self.component.ble_read(char_of(uuid)))

    async def write_gatt_char(self, uuid, data, response=True):
        att = self.component.ble_write(self.conn, char_of(uuid), bytes(data))
        if att != A.ATT_OK:
            raise ModelAttError(att)
        self._deliver()

    async def start_notify(self, uuid, callback, **_kw):
        att = self.component.ble_access(self.conn, char_of(uuid),
                                        A.ACCESS_SUBSCRIBE)
        if att != A.ATT_OK:
            raise ModelAttError(att)
        self.handlers[char_of(uuid)] = callback

    async def stop_notify(self, uuid):
        self.handlers.pop(char_of(uuid), None)

    async def pair(self, protection_level=None, **_kw):
        got = self.component.ble_pair(self.conn, level=protection_level or 2)
        if got < 0:
            raise ModelAttError(A.ATT_INSUFFICIENT_AUTHENTICATION)
        return True

    async def sleep(self, seconds):
        self.component.advance(seconds * 1000.0)
        self._deliver()


# ==========================================================================
# Runs
# ==========================================================================

def report(checks, out=print):
    for c in checks:
        out(c.line())
    failed = [c for c in checks if c.ok is False]
    out(f"{len(checks) - len(failed)}/{len(checks)} not failed"
        + (f"; FAILED: {', '.join(c.name for c in failed)}" if failed else ""))
    return not failed


async def run_model(reference, out=print, l4_all=False):
    """The conformance run against a reference device in-process: its app
    window opened as the button would. `l4_all`: built with level 4 for
    everything (and so declaring level 4), bonded at level 4."""
    import ec_reference as R
    c = R.build(reference, clock=A.FakeClock(1000.0))
    if l4_all:
        c.ble_l4_all = c.ble_level4 = True
    c.confirm_stationary()
    client = ModelBleakClient(c)
    async with client:
        c.open_window(A.WINDOW_APP)
        # A record for the RACP checks: one event at least.
        c.log_event(A.EV_CALIBRATION, [0, 0])
        c.log_event(A.EV_CALIBRATION, [1, 0])
        checks = await conformance(client, sleep=client.sleep,
                                   racp_delete_all=True,
                                   pair_level=4 if l4_all else 2)
    return checks


async def run_device(address, kind=None, timeout=30.0, out=print,
                     racp_delete_all=False, pair_level=2):
    """The conformance run against a real component, found by address."""
    bleak = load_bleak()
    device = await bleak.BleakScanner.find_device_by_address(address,
                                                             timeout=timeout)
    if device is None:
        out(f"{address} not found in {timeout:g} s (advertising? in range?)")
        return None
    async with bleak.BleakClient(device, timeout=timeout) as client:
        return await conformance(client, kind=kind,
                                 racp_delete_all=racp_delete_all,
                                 pair_level=pair_level)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--address", help="the component's BLE address (required "
                    "on hardware: never a UUID-only scan)")
    ap.add_argument("--kind", help="expected kind (default: Feature's)")
    ap.add_argument("--timeout", type=float, default=30.0)
    ap.add_argument("--racp-delete-all", action="store_true",
                    help="check 14 with operator all: a device that wrongly "
                         "takes it deletes its whole history (default: a "
                         "filter no record matches)")
    ap.add_argument("--level", type=int, choices=(2, 4), default=2,
                    help="the security level to bond at (4 for a "
                    "component that declares level 4)")
    ap.add_argument("--l4-all", action="store_true",
                    help="self-test: the reference built with level 4 for "
                    "everything")
    ap.add_argument("--self-test", action="store_true",
                    help="no hardware: reference components in-process")
    ap.add_argument("--reference", help="self-test: one tools/ec_reference.py "
                    "device (default one per kind)")
    args = ap.parse_args(argv)
    if args.self_test:
        names = [args.reference] if args.reference else [
            "dropper-powered", "suspension-fork", "brake-hydraulic-abs",
            "aero-panel", "tire-reservoir", "strength-machine",
            "shift-rear-primary", "fan-three-speed"]
        ok = True
        for name in names:
            print(f"== {name}")
            ok &= report(asyncio.run(run_model(name, l4_all=args.l4_all)))
        return 0 if ok else 1
    if not args.address:
        ap.error("--address is required (a UUID-only scan once hit a real "
                 "trainer on this bench)")
    kind = None
    if args.kind:
        if args.kind not in A.KIND_BY_NAME:
            ap.error("--kind: " + ", ".join(sorted(A.KIND_BY_NAME)))
        kind = A.KIND_BY_NAME[args.kind]
    checks = asyncio.run(run_device(args.address, kind, args.timeout,
                                    racp_delete_all=args.racp_delete_all,
                                    pair_level=args.level))
    if checks is None:
        return 1
    return 0 if report(checks) else 1


if __name__ == "__main__":
    sys.exit(main())
