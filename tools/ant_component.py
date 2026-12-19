#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Reference model of the Equipment Component Service: codecs and state machines.

The normative text is docs/radiant-actuator.md Part 3 (the common model, the
dropper and the suspension), docs/radiant-future-components.md (brake 3.12,
aero 4.11, tire 5.14, fan 12.15), docs/radiant-strength.md and
docs/radiant-shifting.md. The byte-exact vectors are tests/vectors/ecomp/*.json;
tools/check_ecomp_vectors.py and tools/test_ant_component.py run them through
this module. Standard library only (the crypto is tools/radiant_crypto.py).

Two layers:

1. **Codecs** (pure functions):

   - ``encode_page(kind, fields) -> bytes`` / ``decode_page(kind, data) -> dict``
     for every RadiANT page of every kind (the common pages 33-35, 48-57 and
     70, and each kind's pages 1-15). ``kind`` is a KIND_* number (0 = the
     common pages only). Tagged forms: ``encode_command_burst``,
     ``encode_tagged_page``, ``encode_ri`` and their ``verify_*`` partners.
   - ``encode_control_point(kind, fields)`` / ``decode_control_point(kind,
     body)``, ``encode_cp_response`` / ``decode_cp_response``,
     ``encode_status`` / ``decode_status``, ``encode_event_char``,
     ``encode_racp`` / ``decode_racp``, ``encode_feature`` /
     ``decode_feature``, ``encode_data(name, fields)`` / ``decode_data(name,
     value)`` for each kind's Data characteristic, the strength record
     packing ``pack_strength_record`` / ``StrengthRecordAssembler``, and
     ``encode_adv_service_data`` / ``encode_controller_call``.
   - The RadiANT tag: ``x25519``, ``k_slot_from_dh``, ``k_open``,
     ``key_id``, ``k_session``, ``b0``.
   - The burst carriage: ``burst_split(data) -> [(seq, last, payload)]`` and
     ``BurstAssembler``.

2. **State machines**, driven by an injected clock so every run is
   deterministic:

   - ``Component`` is a device with both radios. ``make_component(kind_name,
     clock=..., **config)`` builds one of the reference kinds (dropper,
     suspension, brake, aero, tire, fan, strength, gear_changer); each kind is
     a ``Component`` subclass that adds its own pages, Data characteristic and
     commands.
   - ``RadiantController`` and ``BleController`` are the controller sides:
     they number, tag and retransmit commands, and believe only tagged answers.

The simulator API (Phase 2b drives a device with it)
----------------------------------------------------

Time: ``clock = FakeClock(start_ms)``; ``clock.advance(ms)``. A component
reads ``clock.now`` (ms, a float) and never sleeps. After moving the clock,
call ``component.tick()`` (``component.advance(ms)`` does both, in steps).

RadiANT (the component is the channel master):

- ``component.radiant_message() -> RadiantTx``: the next broadcast message,
  one per channel period. ``RadiantTx.packets`` is a list of 8-byte packets
  (one for an ordinary page, two for a tagged page 33 or a tagged answer:
  an ANT burst), ``.page`` the page number, ``.tagged_to`` the slot or None.
  ``component.radiant_slot()`` is the same on the standby grid (dropper,
  suspension, gear changer): it returns None in a slot that standby leaves
  out, and repeats the page for 30 slots unless something new is due.
- ``component.radiant_receive(data) -> None``: what a controller sent in a
  reply slot: a 24-byte page 32 burst (or its three packets joined), an
  8-byte page 35 frame, or an 8-byte page 70.
- Pairing (the channel and beacon bytes are designed elsewhere, so this is a
  hook): ``component.open_window(WINDOW_REMOTE | WINDOW_APP)``, then
  ``component.pair_radiant(k_slot, identity=..., route=ROUTE_WINDOW)`` returns
  the slot or a refusal reason.

BLE:

- ``conn = component.ble_connect(address, bonded=False, encrypted=False,
  level=1)``; ``component.ble_pair(conn)`` inside a window makes a bond and a
  slot; ``component.ble_disconnect(conn)``.
- ``component.ble_write(conn, CHAR_CONTROL_POINT | CHAR_RACP, value)``
  returns the ATT outcome (``ATT_OK`` or an ATT error code); the indications
  and notifications go to ``component.ble_out``, a list of ``BleTx(conn,
  char, value)``. ``conn`` is None for a notification to every subscriber.
- ``component.ble_read(char) -> bytes`` (Feature, the kind's Data).
- ``component.advertising() -> bytes``: the service data.

Recording: every byte the component sends or takes is appended to
``component.trace`` as a ``TraceRecord(t, radio, direction, what, data)``.
Hooks for the parts designed elsewhere (Phase 2c): ``x_auth`` (a callable
``(page_bytes) -> int`` for page 1 byte 7, default 0xFF), ``encode_pairing_beacon``
and ``decode_pairing_beacon`` (raise NotImplementedError), and
``Component.app_route_remote`` (None).

Local actions at the component (a button, a dial, a teach step) are methods:
``confirm_stationary()``, ``local_teach(step)``, and each kind's own
(``local_speed`` on the fan, ``set_sensor`` for activity sources, and so on).
"""

from __future__ import annotations

import collections
import dataclasses
import importlib.util
import random
import sys
from pathlib import Path

_HERE = Path(__file__).resolve().parent


def _load_crypto():
    name = "radiant_crypto"
    if name in sys.modules:
        return sys.modules[name]
    spec = importlib.util.spec_from_file_location(name, _HERE / "radiant_crypto.py")
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


CRYPTO = _load_crypto()

# ==========================================================================
# The field dictionary: numbers of the common model (actuator Part 3)
# ==========================================================================

KIND_COMMON = 0
KIND_DROPPER = 1
KIND_SUSPENSION = 2
KIND_BRAKE = 3
KIND_AERO = 4
KIND_TIRE = 5
KIND_STRENGTH = 6
KIND_GEAR_CHANGER = 7
KIND_FAN = 8

KIND_NAMES = {
    KIND_COMMON: "common", KIND_DROPPER: "dropper", KIND_SUSPENSION: "suspension",
    KIND_BRAKE: "brake", KIND_AERO: "aero", KIND_TIRE: "tire",
    KIND_STRENGTH: "strength", KIND_GEAR_CHANGER: "shifting", KIND_FAN: "fan",
}
KIND_BY_NAME = {v: k for k, v in KIND_NAMES.items()}
KIND_BY_NAME["gear_changer"] = KIND_GEAR_CHANGER

DEVICE_TYPES = {
    KIND_DROPPER: 0x73, KIND_SUSPENSION: 0x74, KIND_BRAKE: 0x63,
    KIND_AERO: 0x64, KIND_TIRE: 0x65, KIND_STRENGTH: 0x66,
    KIND_GEAR_CHANGER: 0x67, KIND_FAN: 0x62,
}
KIND_BY_DEVICE_TYPE = {v: k for k, v in DEVICE_TYPES.items()}

# Channel (13.1). The standby grid: 273 counts awake, every 30th slot asleep.
RF_CHANNEL = 57
TRANSMISSION_TYPE = 0x05
PERIOD_AWAKE = 273
PERIOD_STANDBY = 8190
STANDBY_EVERY = 30
CHANNEL_PERIODS = {
    KIND_DROPPER: PERIOD_AWAKE, KIND_SUSPENSION: PERIOD_AWAKE,
    KIND_GEAR_CHANGER: PERIOD_AWAKE, KIND_BRAKE: 4096, KIND_AERO: 4096,
    KIND_TIRE: 4096, KIND_STRENGTH: 4096, KIND_FAN: 8192,
}
STANDBY_GRID_KINDS = (KIND_DROPPER, KIND_SUSPENSION, KIND_GEAR_CHANGER)


def period_ms(counts: int) -> float:
    return counts * 1000.0 / 32768.0


# Pages (13.2)
PAGE_COMMAND = 32
PAGE_STATUS = 33
PAGE_EVENT = 34
PAGE_INPUT = 35
PAGE_DISCOVERY = 48
PAGE_DISCOVERY_2 = 49
PAGE_DESCRIPTOR = 50
PAGE_VALUE = 51
PAGE_SESSIONS = 52
PAGE_FAULTS = 53
PAGE_USAGE = 54
PAGE_COORDINATION = 55
PAGE_STATISTICS = 56
PAGE_DECLARATION = 57
PAGE_REQUEST = 70
PAGE_MANUFACTURER = 80
PAGE_PRODUCT = 81
PAGE_BATTERY = 82

# Lifecycle states (7, 15.4)
ACCEPTED, PENDING, EXECUTING, COMPLETED, CANCELLED, SUPERSEDED, EXPIRED, \
    BLOCKED, REJECTED, FAILED, PARTIAL = range(11)
STATE_NONE = 15
TERMINAL = frozenset((COMPLETED, CANCELLED, SUPERSEDED, EXPIRED, BLOCKED,
                      REJECTED, FAILED, PARTIAL))
STATE_NAMES = ("accepted", "pending", "executing", "completed", "cancelled",
               "superseded", "expired", "blocked", "rejected", "failed",
               "partially completed")

# Completion basis (12.8)
BASIS_MEASURED, BASIS_ESTIMATED, BASIS_ASSUMED, BASIS_ALREADY = 0, 1, 2, 3
BASIS_UNKNOWN = 3   # in a 2-bit position-basis field

# Reason codes (15.5)
R_NONE = 0
R_STALE_SESSION = 1
R_NOT_PERMITTED = 2
R_OUT_OF_RANGE = 3
R_MODE = 4
R_OVERRIDDEN = 5
R_BATTERY = 6
R_FAULT = 7
R_TIMEOUT = 8
R_MEMBER_MISSING = 9
R_RESTART = 10
R_NOT_SUPPORTED = 11
R_DIRECTION = 12
R_NOT_CONFIGURED = 13
R_MEASUREMENT_STALE = 14
R_RESERVOIR_EMPTY = 15
R_LEAK = 16
R_SENSOR = 17
R_TOO_HOT = 18
R_WAIT_WHEEL_SPEED = 19
R_WAIT_MEMBER = 20
R_AT_LIMIT = 21
R_PROTECTION = 22
R_POSITION_UNKNOWN = 23
R_BUSY = 24
R_REVERSED = 25
R_LOCKED = 26
R_NOT_STATIONARY = 27
R_CONTROLLERS_FULL = 28
R_INVALID_PARAMETER = 29
R_CONFIG_HELD = 30
R_WAIT_CONDITION = 31
R_SET_IN_PROGRESS = 64   # strength's kind reason

# Control Point result codes (15.3)
CP_SUCCESS = 0x01
CP_NOT_SUPPORTED = 0x02
CP_INVALID_PARAMETER = 0x03
CP_FAILED = 0x04
CP_NOT_PERMITTED = 0x05
CP_RESPONSE = 0x80

# Roles (15.6)
ROLE_RIDER, ROLE_COORDINATOR, ROLE_HEAD_UNIT, ROLE_CONFIG_APP, \
    ROLE_SERVICE, ROLE_OBSERVER = range(6)
ROLE_NONE = 0xFF

# Modes (12.7)
MODE_MANUAL, MODE_AUTOMATIC, MODE_TRANSPORT, MODE_SERVICE, MODE_DEGRADED, \
    MODE_SETUP, MODE_STORAGE = range(7)
MODE_MANUFACTURER = 14
MODE_UNKNOWN = 15

# Decision reasons (12.7)
DR_OTHER, DR_SEQUENTIAL, DR_COMPENSATING, DR_CADENCE, DR_GRADIENT, DR_SPEED, \
    DR_PROTECTION, DR_BRAKING, DR_CORNERING, DR_CROSSWIND, DR_TEMPERATURE, \
    DR_OPERATOR, DR_INPUT_LOST, DR_BATTERY, DR_FAULT, DR_LOCK, DR_HEART_RATE, \
    DR_POWER, DR_SCHEDULE, DR_TERRAIN, DR_PEDALLING = range(21)
DR_NONE = 0xFF

# Command reason classes (12.7)
CR_OPERATOR, CR_PRESET, CR_AUTOMATION, CR_SERVICE, CR_FORWARDED = 0, 1, 2, 3, 4
CR_MANUFACTURER = 14
CR_NONE = 15

# Activity state (12.9, page 52)
STATIONARY, ACTIVE, UNKNOWN = 0, 1, 2

# Communication-loss behaviour (9, page 49 subpage 1 byte 5)
COMM_HOLD, COMM_SAFE_AFTER_T, COMM_END_MOMENTARY = 0, 1, 2
COMM_NOT_APPLICABLE = 14

# Pairing (page 49 subpage 1, page 52 byte 6)
POLICY_WINDOWED, POLICY_OPEN, POLICY_APP_ONLY = 0, 1, 2
WINDOW_CLOSED, WINDOW_REMOTE, WINDOW_APP = 0, 1, 2
ROUTE_WINDOW, ROUTE_OPEN, ROUTE_APP = 0, 1, 2
TRANSPORT_RADIANT, TRANSPORT_BLE = 0, 1

# Latency classes (page 49 subpage 1 byte 4)
LATENCY_A, LATENCY_B, LATENCY_C, LATENCY_D = 0, 1, 2, 3
LATENCY_NO_COMMAND = 14
LATENCY_ABSENT = 15

# Opcodes (15.1)
OP_REQUEST_CONTROL = 0x00
OP_RELEASE_CONTROL = 0x01
OP_DESCRIBE = 0x02
OP_QUERY = 0x03
OP_KEEP_ALIVE = 0x04
OP_STOP = 0x05
OP_CANCEL = 0x06
OP_SET_MODE = 0x07
OP_INPUT = 0x08
OP_APPLY_PRESET = 0x09
OP_RESTORE_PREVIOUS = 0x0A
OP_LOCK = 0x0B
OP_UNLOCK = 0x0C
OP_CLEAR_FAULT = 0x0D
OP_CALIBRATE = 0x0E
OP_RESET_COUNTERS = 0x0F
OP_GET_DESCRIPTOR = 0x20
OP_GET_PARAMETER = 0x21
OP_SET_PARAMETER = 0x22
OP_ADD_CONTROLLER = 0x23
OP_REMOVE_CONTROLLER = 0x24
OP_SET_ROLE = 0x25
OP_OPEN_WINDOW = 0x26
OP_TEACH = 0x27
OP_MOVE_TO = 0x28
OP_SET_POSITION = 0x29
OP_STEP = 0x2A
OP_TOGGLE = 0x2B
OP_HOLD = 0x2C

# Kind opcodes (0x10-0x1F, local to each kind)
OP_DROPPER_RELEASE = 0x10
OP_BRAKE_SET_ABS_MODE = 0x10
OP_TIRE_SET_PRESSURE = 0x10
OP_FAN_SET_OSCILLATION = 0x10
OP_STRENGTH_START_SET = 0x10
OP_STRENGTH_END_SET = 0x11
OP_STRENGTH_SET_EXERCISE = 0x12
OP_STRENGTH_RECORD_LOAD = 0x13
OP_STRENGTH_SET_TYPE = 0x14
OP_STRENGTH_TARE = 0x15
OP_GC_SHIFT = 0x10
OP_GC_SET_GEAR = 0x11
OP_GC_TOGGLE = 0x12
OP_GC_RECOVER = 0x13
OP_GC_TRIM = 0x14

# Command classes (8, 15.2)
CLS_SESSION = "session"
CLS_MOTION = "motion"
CLS_MODE = "mode"
CLS_CONFIG = "configuration"
CLS_SERVICE = "service"
CLS_CONTROLLERS = "controllers"
CLS_QUERY = "query"
CLS_INPUT = "input"

COMMON_CLASSES = {
    OP_REQUEST_CONTROL: CLS_SESSION, OP_RELEASE_CONTROL: CLS_SESSION,
    OP_DESCRIBE: CLS_SESSION, OP_QUERY: CLS_QUERY, OP_KEEP_ALIVE: CLS_MOTION,
    OP_STOP: CLS_MOTION, OP_CANCEL: CLS_MOTION, OP_SET_MODE: CLS_MODE,
    OP_INPUT: CLS_INPUT, OP_APPLY_PRESET: CLS_MODE,
    OP_RESTORE_PREVIOUS: CLS_MODE, OP_LOCK: CLS_MODE, OP_UNLOCK: CLS_CONFIG,
    OP_CLEAR_FAULT: CLS_SERVICE, OP_CALIBRATE: CLS_SERVICE,
    OP_RESET_COUNTERS: CLS_SERVICE, OP_GET_DESCRIPTOR: CLS_QUERY,
    OP_GET_PARAMETER: CLS_QUERY, OP_SET_PARAMETER: CLS_CONFIG,
    OP_ADD_CONTROLLER: CLS_CONTROLLERS, OP_REMOVE_CONTROLLER: CLS_CONTROLLERS,
    OP_SET_ROLE: CLS_CONTROLLERS, OP_OPEN_WINDOW: CLS_CONTROLLERS,
    OP_TEACH: CLS_CONFIG, OP_MOVE_TO: CLS_MOTION, OP_SET_POSITION: CLS_MOTION,
    OP_STEP: CLS_MOTION, OP_TOGGLE: CLS_MOTION, OP_HOLD: CLS_MOTION,
}

# Events (17)
EV_RECORD_END = 0
EV_PROCEDURE_ENDED = 1
EV_AUTOMATIC_CHANGE = 2
EV_FAULT_RAISED = 3
EV_FAULT_CLEARED = 4
EV_MODE_CHANGED = 5
EV_CONTROLLER_ADDED = 6
EV_CONTROLLER_REMOVED = 7
EV_PAIRING_REFUSED = 8
EV_CALIBRATION = 9
EV_LOCK_CHANGED = 10
EV_FALLBACK = 11
EV_OVERRIDE_STARTED = 12
EV_OVERRIDE_ENDED = 13
EV_INPUT_MAP_CHANGED = 14
EV_SESSION_STARTED = 15
EVENT_RING = 16

# Common feature bits (4)
FB_POSITION_SENSING = 1 << 0
FB_AUTOMATIC = 1 << 1
FB_PARAMETERS = 1 << 2
FB_POWERED = 1 << 3
FB_PRESETS = 1 << 4
FB_GROUP = 1 << 5
FB_HISTORY = 1 << 6
FB_STATISTICS = 1 << 7

# Common parameters (19.3)
P_OVERRIDE_TIMEOUT = 1
P_COMM_LOSS_T = 2
P_COMM_LOSS_BEHAVIOUR = 3
P_PAIRING_POLICY = 4
P_STATIONARY_HOLD = 5
P_DEFAULT_MAX_AGE = 6
P_LISTEN_TIMEOUT = 7
P_GROUP_ID = 8
P_INPUT_MAP = 9
P_RESOLVED = 10

# Parameter types (19.1)
T_U8, T_S8, T_U16, T_S16, T_U24, T_U32, T_ENUM, T_BOOL, T_BYTES = range(9)
TYPE_LENGTH = {T_U8: 1, T_S8: 1, T_U16: 2, T_S16: 2, T_U24: 3, T_U32: 4,
               T_ENUM: 1, T_BOOL: 1}
TYPE_SIGNED = (T_S8, T_S16)
# Set Parameter classes (descriptor flags bits 4-6)
SETCLS_CONFIG, SETCLS_MODE, SETCLS_SERVICE, SETCLS_MOTION = 0, 1, 2, 3
SETCLS_TO_CLASS = {SETCLS_CONFIG: CLS_CONFIG, SETCLS_MODE: CLS_MODE,
                   SETCLS_SERVICE: CLS_SERVICE, SETCLS_MOTION: CLS_MOTION}
# Units (19.1)
U_NONE, U_PCT, U_S, U_100MS, U_10MS, U_MS, U_MM, U_01MM, U_001MM, U_HPA, \
    U_01HPA_S, U_01C, U_001C, U_N, U_CMS, U_DEG, U_COUNT = range(17)

# Common declarations (21)
D_POSITION = 1
D_ACTIVITY_SOURCES = 2
D_QUANTITIES = 3
D_POWER_SOURCE = 4
D_WAKE = 17          # the standby-grid kinds' wake-and-hold declaration

# Input class (16)
ACT_RELEASED, ACT_PRESSED, ACT_HELD = 0, 1, 2
FN_UNASSIGNED = 0x00
FN_AUX_FIRST, FN_AUX_LAST = 0x01, 0x08
FN_PRIMARY = 0x09
FN_INCREASE = 0x0A
FN_DECREASE = 0x0B
FN_MODE = 0x0C
FN_HARDER, FN_EASIER, FN_FRONT_HARDER, FN_FRONT_EASIER, FN_FRONT_TOGGLE, \
    FN_ADJUST = range(0x10, 0x16)
PAT_PRESS, PAT_LONG, PAT_DOUBLE, PAT_CHORD = 0, 1, 2, 3
SEL_CONTROL, SEL_FUNCTION = 0, 1
A_NOTHING, A_STEP, A_GOTO, A_TOGGLE, A_TRIM, A_MODE, A_PRESET, A_STOP, \
    A_MOMENTARY, A_FRONT_TOGGLE = range(10)
A_MANUFACTURER = 14
SLOT_ANY = 15

# RACP (SIG values, 22, 23.6)
RACP_REPORT, RACP_DELETE, RACP_ABORT, RACP_REPORT_NUMBER = 1, 2, 3, 4
RACP_NUMBER_RESPONSE, RACP_RESPONSE = 5, 6
RACP_OP_NULL, RACP_OP_ALL, RACP_OP_LE, RACP_OP_GE, RACP_OP_RANGE, \
    RACP_OP_FIRST, RACP_OP_LAST = range(7)
RACP_SUCCESS, RACP_OPCODE_NOT_SUPPORTED, RACP_INVALID_OPERATOR, \
    RACP_OPERATOR_NOT_SUPPORTED, RACP_INVALID_OPERAND, RACP_NO_RECORDS, \
    RACP_ABORT_FAILED, RACP_NOT_COMPLETED, RACP_OPERAND_NOT_SUPPORTED = range(1, 10)
FILTER_EVENT = 0x01
FILTER_ATTEMPT = 0x10
FILTER_SET = 0x11
REQ_DATA_PAGE = 1
REQ_RECORDS = 0x40

# GATT (23.1)
UUID_BASE = "CCA4{:04X}-D02F-4955-9D18-249D5C55801B"
CHAR_SERVICE = 0x0001
CHAR_FEATURE = 0x0002
CHAR_CONTROL_POINT = 0x0003
CHAR_STATUS = 0x0004
CHAR_EVENT = 0x0005
CHAR_CONTROLLER_CALL = 0x0007
CHAR_RACP = 0x2A52
DATA_CHARS = {
    KIND_DROPPER: 0x0110, KIND_SUSPENSION: 0x0120, KIND_BRAKE: 0x0130,
    KIND_AERO: 0x0140, KIND_TIRE: 0x0150, KIND_STRENGTH: 0x0160,
    KIND_GEAR_CHANGER: 0x0170, KIND_FAN: 0x0180,
}
CHAR_STRENGTH_ATTEMPT = 0x0161
CHAR_STRENGTH_SET = 0x0162
CHAR_STRENGTH_LIVE = 0x0163
DATA_NAMES = {
    KIND_DROPPER: "Seatpost Data", KIND_SUSPENSION: "Suspension Data",
    KIND_BRAKE: "Brake Data", KIND_AERO: "Aero Element Data",
    KIND_TIRE: "Tire Data", KIND_STRENGTH: "Strength Data",
    KIND_GEAR_CHANGER: "Gear Changer Data", KIND_FAN: "Fan Data",
}
CHAR_NAMES = {CHAR_FEATURE: "Equipment Component Feature",
              CHAR_CONTROL_POINT: "Equipment Component Control Point",
              CHAR_STATUS: "Equipment Component Status",
              CHAR_EVENT: "Equipment Component Event",
              CHAR_RACP: "Record Access Control Point",
              CHAR_STRENGTH_ATTEMPT: "Strength Attempt Data",
              CHAR_STRENGTH_SET: "Strength Set Data",
              CHAR_STRENGTH_LIVE: "Strength Live Data"}
CHAR_NAMES.update({DATA_CHARS[k]: v for k, v in DATA_NAMES.items()})

ATT_OK = 0
ATT_INSUFFICIENT_ENCRYPTION = 0x0F
ATT_INSUFFICIENT_AUTHENTICATION = 0x05
ATT_CCCD_IMPROPER = 0xFD
ATT_PROCEDURE_IN_PROGRESS = 0xFE


def uuid(alias: int) -> str:
    """The full 128-bit UUID of a RadiANT alias (23.1)."""
    return UUID_BASE.format(alias)


# The quantity dictionary (12.6; strength 4.3; shifting 5.2): id -> signed.
QUANTITIES = {
    1: ("wheel speed", False), 2: ("brake applied", False),
    3: ("lean angle", True), 4: ("apparent wind yaw", True),
    5: ("apparent wind speed", False), 6: ("gradient", True),
    7: ("air temperature", True), 8: ("lever position", False),
    9: ("brake line pressure", False), 10: ("brake force", True),
    11: ("brake torque", True), 12: ("deceleration", True),
    13: ("rotor temperature", True), 14: ("pad remaining", False),
    15: ("ambient pressure", False), 16: ("actuator current", False),
    17: ("actuator temperature", True), 18: ("position", True),
    19: ("velocity", True), 20: ("force left", False),
    21: ("force right", False), 22: ("force total", False),
    23: ("flywheel inertia", False), 24: ("flywheel angular velocity", False),
    25: ("position right", True), 26: ("heard gear", False),
    27: ("cadence", False),
}


def quantity_signed(qid: int) -> bool:
    return QUANTITIES.get(qid, ("", False))[1]


# Validity of a measurement record (12.6 byte 4 bits 0-1)
VALID, PROVISIONAL, STALE, INVALID = 0, 1, 2, 3
SRC_OWN, SRC_HEARD, SRC_MODEL = 0, 1, 3

# ==========================================================================
# Field layouts and the bit packer
# ==========================================================================


class F:
    """A field: `width` bits at bit `bit` of byte `byte`, little-endian."""
    __slots__ = ("name", "byte", "bit", "width", "signed")

    def __init__(self, name, byte, bit=0, width=8, signed=False):
        self.name, self.byte, self.bit, self.width = name, byte, bit, width
        self.signed = signed

    @property
    def nbytes(self):
        return (self.bit + self.width + 7) // 8


class K:
    """A constant (a page selector or reserved bits that must read as given)."""
    __slots__ = ("byte", "bit", "width", "value")
    name = None

    def __init__(self, byte, bit, width, value):
        self.byte, self.bit, self.width, self.value = byte, bit, width, value

    @property
    def nbytes(self):
        return (self.bit + self.width + 7) // 8


def f(name, byte, bit=0, width=8, signed=False):
    return F(name, byte, bit, width, signed)


def s(name, byte, width=8):
    return F(name, byte, 0, width, True)


def k(byte, bit, width, value):
    return K(byte, bit, width, value)


def pack(layout, fields, length=8, first=None, strict=True):
    """Pack `fields` by `layout`. Bytes no item touches are 0xFF (reserved);
    the bits a touched byte leaves are 0. `first` is byte 0 when given."""
    out = bytearray([0xFF] * length)
    touched = set()
    for item in layout:
        touched.update(range(item.byte, item.byte + item.nbytes))
    for byte in touched:
        out[byte] = 0
    if first is not None:
        out[0] = first
    for item in layout:
        if isinstance(item, K):
            value = item.value
        else:
            if item.name not in fields:
                if strict:
                    raise KeyError("missing field %r" % item.name)
                continue
            value = int(fields[item.name])
            if value < 0:
                value += 1 << item.width
            if not 0 <= value < (1 << item.width):
                raise ValueError("field %r = %r does not fit %d bits"
                                 % (item.name, fields[item.name], item.width))
        n = item.nbytes
        word = int.from_bytes(out[item.byte:item.byte + n], "little")
        word |= value << item.bit
        out[item.byte:item.byte + n] = word.to_bytes(n, "little")
    return bytes(out)


def unpack(layout, data):
    """The fields of `layout` read from `data`. Constants are not returned."""
    out = {}
    for item in layout:
        if isinstance(item, K):
            continue
        n = item.nbytes
        word = int.from_bytes(bytes(data[item.byte:item.byte + n]), "little")
        value = (word >> item.bit) & ((1 << item.width) - 1)
        if item.signed and value >> (item.width - 1):
            value -= 1 << item.width
        out[item.name] = value
    return out


def layout_names(layout):
    return [item.name for item in layout if isinstance(item, F)]


def le(value: int, width: int) -> bytes:
    if value < 0:
        value += 1 << (8 * width)
    return int(value).to_bytes(width, "little")


def from_le(data, signed=False) -> int:
    return int.from_bytes(bytes(data), "little", signed=signed)


# --------------------------------------------------------------------------
# Common page layouts (actuator 14.3, 17-22)
# --------------------------------------------------------------------------

SEQ_MODE = [f("seq", 1, 0, 4), f("mode", 1, 4, 4)]
LAST = [f("last_state", 5, 0, 4), f("last_slot", 5, 4, 4)]

PAGE33 = [f("state", 1, 0, 4), f("slot", 1, 4, 4), f("procedure", 2, 0, 16),
          f("reason", 4), f("progress", 5), f("remaining", 6),
          f("seq", 7, 0, 4), f("reason_class", 7, 4, 4)]
PAGE34 = [f("event", 1, 0, 16), f("code", 3)]          # + data, bytes 4-7
PAGE48 = [f("kind", 1), f("session_id", 2, 0, 32), f("config_rev", 6),
          f("state_rev", 7)]
PAGE49 = {
    0: [k(1, 0, 8, 0), f("features", 2, 0, 32), f("profile_version", 6),
        f("table_size", 7)],
    1: [k(1, 0, 8, 1), f("pairing_policy", 2, 0, 2), f("button_window", 2, 2, 1),
        f("app_route", 2, 3, 1), f("ble_level4", 2, 4, 1), f("has_ble", 2, 5, 1),
        f("has_radiant", 2, 6, 1), k(2, 7, 1, 0), f("open_role", 3),
        f("latency_radiant", 4, 0, 4), f("latency_ble", 4, 4, 4),
        f("comm_loss", 5), f("t_s", 6, 0, 16)],
    2: [k(1, 0, 8, 2), f("set_00", 2, 0, 16), f("set_10", 4, 0, 16),
        f("set_20", 6, 0, 16)],
}
PAGE50_FORM = [f("parameter", 1), k(2, 0, 8, 0), f("type", 3),
               f("writable", 4, 0, 1), f("list", 4, 1, 1),
               f("stationary", 4, 2, 1), f("persists", 4, 3, 1),
               f("set_class", 4, 4, 3), k(4, 7, 1, 0), f("unit", 5),
               f("list_length", 6), f("value_length", 7)]
PAGE50_VALUE = [f("parameter", 1), f("subpage", 2)]    # + data, bytes 3-7
PAGE50_NAME = [f("parameter", 1), f("subpage", 2), f("entry", 3)]  # + 4-7
PAGE51 = [f("parameter", 1), f("index", 2)]           # + data, bytes 3-7
PAGE52_SUMMARY = [k(1, 0, 8, 0xFF), f("activity", 2), f("used", 3),
                  f("total", 4), f("authority", 5), f("window", 6)]
PAGE52_ROW = [f("row", 1), f("role", 2, 0, 4), f("transport", 2, 4, 1),
              f("session_active", 2, 5, 1), f("description_held", 2, 6, 1),
              k(2, 7, 1, 0), f("key_id_lo", 3, 0, 16), f("battery", 5),
              f("battery_status", 6), f("description_rev", 7)]
PAGE53 = {
    0: [k(1, 0, 4, 0), k(1, 4, 4, 0), f("index", 2, 0, 4), f("count", 2, 4, 4),
        f("severity", 3), f("part", 4), f("failure", 5), f("maker_code", 6)],
    1: [k(1, 0, 4, 0), k(1, 4, 4, 1), f("slot", 2), f("failed", 3, 0, 24),
        f("rate_capped", 6)],
}
PAGE54 = {
    0: [k(1, 0, 8, 0), f("operating_h", 2, 0, 16), f("motions", 4, 0, 24)],
    1: [k(1, 0, 8, 1), f("days_since_service", 2, 0, 16),
        f("service_interval", 4, 0, 16), f("days_since_calibration", 6, 0, 16)],
}
PAGE55 = {
    0: [k(1, 0, 8, 0), f("group_id", 2), f("index", 3), f("members", 4),
        f("primary", 5, 0, 1), k(5, 1, 7, 0)],
    1: [k(1, 0, 8, 1), f("preset", 2), f("active", 3, 0, 1),
        f("defined", 3, 1, 1), k(3, 2, 6, 0)],      # + data, bytes 4-7
}
PAGE56 = [f("statistic", 1), f("index", 2), f("value", 3, 0, 32)]
PAGE70 = {
    REQ_DATA_PAGE: [f("serial", 1, 0, 16), f("descriptor_1", 3),
                    f("descriptor_2", 4), f("times", 5, 0, 7),
                    f("acknowledged", 5, 7, 1), f("page", 6), k(7, 0, 8, 1)],
    REQ_RECORDS: [f("operand", 1, 0, 16), f("racp_opcode", 3), f("operator", 4),
                  f("times", 5, 0, 7), f("acknowledged", 5, 7, 1),
                  f("filter_type", 6), k(7, 0, 8, 0x40)],
}
# Page 57 common declarations (future-components 2.12, actuator 21)
DECL_COMMON = {
    1: [k(1, 0, 8, 1), f("scheme", 2), f("position", 3)],
    2: [k(1, 0, 8, 2), f("own_wheel", 2, 0, 1), f("own_imu", 2, 1, 1),
        f("bound_speed", 2, 2, 1), f("confirm_action", 2, 3, 1),
        k(2, 4, 4, 0), f("hold_s", 3, 0, 16)],
    3: [k(1, 0, 8, 3), f("index", 2), f("count", 3), f("q0", 4), f("q1", 5),
        f("q2", 6), f("q3", 7)],
    4: [k(1, 0, 8, 4), f("source", 2), f("page82", 3, 0, 1), k(3, 1, 7, 0)],
}
WAKE_17 = [k(1, 0, 8, 17), f("wake_sources", 2), f("awake_10s", 3),
           f("keepalive_10ms", 4), f("max_waiting", 5), f("standby_5ms", 6)]


def record_layout(style="1a"):
    """The measurement record of 12.6 without its value field (the value's
    signedness depends on the quantity id). Phase 1a's vectors name the flag
    fields used/triggered/age_ms, Phase 1b's used_now/triggered_last/age."""
    if style == "1a":
        names = ("used", "triggered", "age_ms")
    else:
        names = ("used_now", "triggered_last", "age")
    return [f("quantity", 1), f("validity", 4, 0, 2), f("source", 4, 2, 2),
            f("calibration", 4, 4, 2), f(names[0], 4, 6, 1),
            f(names[1], 4, 7, 1), f(names[2], 5, 0, 16), f("seq", 7, 0, 4),
            k(7, 4, 4, 0)]


def record_value_field(qid):
    return F("value", 2, 0, 16, quantity_signed(qid))


# --------------------------------------------------------------------------
# The kinds' page layouts
# --------------------------------------------------------------------------

RECORD = "record"     # a page that is a measurement record

KIND_PAGES = {
    KIND_DROPPER: {
        1: SEQ_MODE + [f("position", 2), f("requested", 3),
                       f("release", 4, 0, 3), f("moving", 4, 3, 1),
                       f("fault", 4, 4, 1), f("override", 4, 5, 1),
                       f("request_present", 4, 6, 1), f("locked", 4, 7, 1)]
        + LAST + [f("basis", 6, 0, 2), f("at_fallback", 6, 2, 1),
                  k(6, 3, 5, 0)],
        2: [f("seq", 1, 0, 4), k(1, 4, 4, 0), f("height", 2, 0, 16),
            f("travel", 4, 0, 16), f("release_count", 6),
            f("decision_reason", 7)],
        3: RECORD,
    },
    KIND_SUSPENSION: {
        1: SEQ_MODE + [f("setting", 2), f("requested", 3),
                       f("basis", 4, 0, 2), f("changing", 4, 2, 1),
                       f("fault", 4, 3, 1), f("override", 4, 4, 1),
                       f("at_fallback", 4, 5, 1),
                       f("request_present", 4, 6, 1), f("locked", 4, 7, 1)]
        + LAST + [f("decision_reason", 6)],
        2: [f("seq", 1, 0, 4), k(1, 4, 4, 0), f("travel_pct", 2),
            f("travel", 3, 0, 16), f("total", 5, 0, 16)],
        3: RECORD,
    },
    KIND_BRAKE: {
        1: [f("seq", 1, 0, 4), f("demand", 1, 4, 2), f("engagement", 1, 6, 2),
            f("count", 2, 0, 16), f("change_age", 4), f("effort", 5),
            f("abs", 6, 0, 3), f("fault", 6, 3, 1),
            f("calibration_needed", 6, 4, 1), k(6, 5, 3, 0)],
        2: [f("seq", 1, 0, 4), f("category", 1, 4, 4), f("abs_mode", 2),
            f("episodes", 3, 0, 16), f("cycles", 5, 0, 16),
            f("wheel_lift", 7)],
        3: [f("application", 1, 0, 16), f("start", 3, 0, 24),
            f("duration", 6, 0, 16)],
        4: [f("application_lo", 1), f("peak_effort", 2), f("episodes", 3),
            f("entry_speed", 4, 0, 16), f("exit_speed", 6, 0, 16)],
        5: [f("application_lo", 1), f("distance", 2, 0, 16),
            f("work", 4, 0, 16)],
        6: RECORD,
    },
    KIND_AERO: {
        1: SEQ_MODE + [f("requested", 2), f("position", 3),
                       f("basis", 4, 0, 2), f("moving", 4, 2, 1),
                       f("fault", 4, 3, 1), f("override", 4, 4, 1),
                       f("at_fallback", 4, 5, 1),
                       f("request_present", 4, 6, 1), k(4, 7, 1, 0),
                       f("lock", 5, 0, 3), f("last_state", 5, 3, 4),
                       k(5, 7, 1, 0), f("decision_reason", 6)],
        2: RECORD,
    },
    KIND_TIRE: {
        1: [f("seq", 1, 0, 4), f("activity", 1, 4, 4),
            f("pressure", 2, 0, 16), f("target", 4, 0, 16),
            f("validity", 6, 0, 2), f("target_set", 6, 2, 1),
            f("fault", 6, 3, 1), f("locked", 6, 4, 1), f("mode", 6, 5, 3)],
        2: [f("seq", 1, 0, 4), f("source", 1, 4, 4), f("verified", 2, 0, 16),
            f("verified_age", 4)] + LAST + [f("limits_set", 6, 0, 1),
                                            k(6, 1, 7, 0),
                                            f("measurement_age", 7)],
        3: [f("seq", 1, 0, 4), k(1, 4, 4, 0), f("floor", 2, 0, 16),
            f("ceiling", 4, 0, 16), f("tolerance", 6, 0, 16)],
        4: [f("seq", 1, 0, 4), k(1, 4, 4, 0), f("level", 2),
            f("reservoir_pressure", 3, 0, 16), f("cartridges", 5),
            f("capacity", 6, 0, 16)],
        5: [f("seq", 1, 0, 4), k(1, 4, 4, 0), s("temperature", 2, 16),
            s("rate", 4, 16), s("leak_rate", 6, 16)],
        6: RECORD,
    },
    KIND_FAN: {
        1: SEQ_MODE + [f("requested", 2), f("speed", 3),
                       f("basis", 4, 0, 2), f("changing", 4, 2, 1),
                       f("fault", 4, 3, 1), f("override", 4, 4, 1),
                       f("at_fallback", 4, 5, 1),
                       f("request_present", 4, 6, 1),
                       f("oscillating", 4, 7, 1), f("last_state", 5, 0, 4),
                       k(5, 4, 4, 0), f("decision_reason", 6)],
        2: RECORD,
    },
    KIND_STRENGTH: {
        1: [f("seq", 1, 0, 4), f("phase", 1, 4, 4), f("last_attempt_lo", 2),
            f("set_lo", 3), f("reps", 4), f("set_in_progress", 5, 0, 1),
            f("load_engaged", 5, 1, 1), f("fault", 5, 2, 1),
            f("calibrating", 5, 3, 1), f("last_not_counted", 5, 4, 1),
            f("attempt_finalized", 5, 5, 1), f("set_started", 5, 6, 1),
            k(5, 7, 1, 0), f("velocity_loss", 6)],
        2: [f("attempt_id", 1, 0, 16), f("set_id", 3, 0, 16),
            f("partial", 5, 0, 1), f("assisted", 5, 1, 1), f("failed", 5, 2, 1),
            f("not_counted", 5, 3, 1), f("side", 5, 4, 2), f("stored", 5, 6, 1),
            f("hold", 5, 7, 1), f("mcv", 6, 0, 16)],
        3: [f("attempt_lo", 1), f("peak_velocity", 2, 0, 16),
            f("rom", 4, 0, 16), f("mpv", 6, 0, 16)],
        4: [f("attempt_lo", 1), f("concentric_ms", 2, 0, 16),
            f("eccentric_ms", 4, 0, 16), f("isometric_10ms", 6, 0, 16)],
        5: [f("attempt_lo", 1), f("mean_power", 2, 0, 16),
            f("peak_power", 4, 0, 16), f("peak_force", 6, 0, 16)],
        6: [f("attempt_lo", 1), f("load_concentric", 2, 0, 16),
            f("load_left", 4, 0, 16), f("load_eccentric", 6, 0, 16)],
        7: [f("attempt_lo", 1), f("time_to_peak_ms", 2, 0, 16),
            f("mean_eccentric_velocity", 4, 0, 16), f("balance", 6)],
        8: RECORD,
        9: [f("set_id", 1, 0, 16), f("first_attempt_id", 3, 0, 16),
            f("attempts", 5), f("reps", 6), f("end_reason", 7)],
        10: [f("set_lo", 1), f("start_age_100ms", 2, 0, 24),
             f("duration_ms", 5, 0, 24)],
        11: [f("set_lo", 1), f("rest_s", 2, 0, 16), f("set_flags", 4, 0, 7),
             k(4, 7, 1, 0), f("velocity_loss", 5), f("set_index", 6)],
        12: [f("set_lo", 1), f("category", 2, 0, 16), f("subtype", 4, 0, 16),
             f("load", 6, 0, 16)],
        13: [f("set_lo", 1), f("fastest_mcv", 2, 0, 16),
             f("mean_mcv", 4, 0, 16), f("fastest_attempt_lo", 6)],
        15: [f("attempt_lo", 1), f("mean_eccentric_power", 2, 0, 16),
             f("peak_eccentric_power", 4, 0, 16), f("mean_force", 6, 0, 16)],
    },
    KIND_GEAR_CHANGER: {
        1: [f("seq", 1, 0, 4), f("mode", 1, 4, 4), f("gear", 2),
            f("requested_gear", 3), f("gear_count", 4), f("basis", 5, 0, 2),
            f("moving", 5, 2, 1), f("fault", 5, 3, 1),
            f("rider_override", 5, 4, 1), f("request_present", 5, 5, 1),
            f("hold_active", 5, 6, 1), k(5, 7, 1, 0),
            f("shift_count", 6, 0, 4), f("last_procedure", 6, 4, 4)],
        2: [f("seq", 1, 0, 4), f("automatic_seen", 1, 4, 1), k(1, 5, 3, 0),
            s("trim", 2), f("refused_easier", 3), f("refused_harder", 4),
            f("failed", 5), f("decision_reason", 6), f("source", 7, 0, 4),
            k(7, 4, 4, 0)],
        3: RECORD,
    },
}
RECORD_STYLE = {KIND_STRENGTH: "1b", KIND_GEAR_CHANGER: "1b"}

KIND_DECLARATIONS = {
    KIND_DROPPER: {
        16: [f("type", 2), f("default_release", 3), f("travel", 4, 0, 16),
             f("max_release", 6, 0, 16)],
        17: WAKE_17[1:],
    },
    KIND_SUSPENSION: {
        16: [f("type", 2), f("settings", 3), f("power_loss", 4, 0, 2),
             f("fallback_hold", 4, 2, 1), k(4, 3, 5, 0),
             f("fallback_setting", 5), f("total_travel", 6, 0, 16)],
        17: WAKE_17[1:],
        18: [f("index", 2), f("count", 3), f("semantic", 4), f("rank", 5)],
    },
    KIND_BRAKE: {
        16: [f("demand_source", 2), f("engagement_source", 3),
             f("effort_source", 4), f("refresh_10ms", 5)],
        17: [f("quantity", 2), f("full_scale", 3, 0, 16)],
    },
    KIND_AERO: {
        16: [f("type", 2), f("feedback", 3, 0, 2), f("power_loss", 3, 2, 2),
             f("discrete", 3, 4, 1), f("fallback_hold", 3, 5, 1),
             f("lock_where_it_is", 3, 6, 1), f("home_lowest", 3, 7, 1),
             f("resolution", 4), f("fallback_position", 5),
             f("lock_position", 6)],
        17: [f("rises", 2), f("falls", 3)],
        18: [f("home_to_full_ms", 2, 0, 16), f("full_to_home_ms", 4, 0, 16)],
        19: [f("index", 2), f("count", 3), f("position", 4), f("semantic", 5)],
        20: [f("triggers", 2)],
    },
    KIND_TIRE: {
        16: [f("inflation_source", 2), f("deflation_method", 3),
             f("valves_closed", 4, 0, 1), f("static_only", 4, 1, 1),
             k(4, 2, 6, 0), f("min_wheel_speed", 5), f("settle_ms", 6, 0, 16)],
        17: [f("inflate_rate", 2, 0, 16), f("deflate_rate", 4, 0, 16),
             f("inflate_per_km", 6, 0, 16)],
        18: [f("accuracy_fixed", 2, 0, 16), f("accuracy_pct", 4),
             f("resolution", 5), f("min_tolerance", 6, 0, 16)],
        19: [f("floor", 2, 0, 16), f("ceiling", 4, 0, 16)],
    },
    KIND_FAN: {
        16: [f("feedback", 2, 0, 2), k(2, 2, 2, 0), f("stepped", 2, 4, 1),
             k(2, 5, 3, 0), f("steps", 3), f("lowest", 4)],
        17: [f("spin_up_ms", 2, 0, 16), f("spin_down_ms", 4, 0, 16)],
    },
    KIND_STRENGTH: {
        16: [f("method", 2), f("mount", 3), f("axis", 4), f("power_basis", 5)],
        17: [f("sample_rate_hz", 2, 0, 16), f("velocity_accuracy", 4, 0, 16)],
        18: [f("max_load", 2, 0, 16), f("max_force", 4, 0, 16)],
        19: [f("display_unit", 2)],
        20: [f("reference", 2)],
        21: [f("start_threshold", 2, 0, 16), f("pause_ms", 4, 0, 16),
             f("partial_rom_pct", 6)],
        22: [f("basis", 2), f("where", 3), f("source", 4)],
        23: [f("max_rate", 2), f("stored_sets", 4, 0, 16),
             f("stored_attempts", 6, 0, 16)],
    },
    KIND_GEAR_CHANGER: {
        16: [f("type", 2), f("capabilities", 3, 0, 6), k(3, 6, 2, 0),
             f("max_gears", 4), f("max_per_command", 5),
             f("shift_time_ms", 6, 0, 16)],
        17: WAKE_17[1:],
        18: [f("gear", 2), f("entries", 3), f("value_kind", 4),
             f("value", 5, 0, 16)],
        19: [f("steps", 2), f("step_size", 3, 0, 16)],
    },
}


# --------------------------------------------------------------------------
# Page codec
# --------------------------------------------------------------------------

def _record_layout_for(kind, qid):
    return record_layout(RECORD_STYLE.get(kind, "1a")) + [record_value_field(qid)]


def _with_data(raw, start, data_hex, length=None):
    data = bytes.fromhex(data_hex) if isinstance(data_hex, str) else bytes(data_hex)
    out = bytearray(raw)
    out[start:start + len(data)] = data
    return bytes(out)


def parameter_length(kind, pid):
    """Value length of a parameter, from the kinds' parameter tables."""
    spec = parameter_spec(kind, pid)
    return spec[1] if spec else 5


def encode_page(kind: int, fields: dict, page=None) -> bytes:
    """One RadiANT page from its fields. `page` (or `fields["page_number"]`)
    names the page; page 70's own `page` field is the page it asks for;
    pages 49, 50, 52, 53, 54, 55, 57 and 70 also need their selector
    (subpage, row, record_type, id, command_type). Pages 34, 50 (value and
    name subpages), 51 and 55 (preset) carry their value bytes as `data`
    (hex). The tagged forms (32, tagged 33, 35) have encoders of their own."""
    if page is None:
        page = fields["page_number"]
    if page == PAGE_STATUS:
        return pack(PAGE33, fields, first=page)
    if page == PAGE_EVENT:
        raw = pack(PAGE34, fields, first=page)
        return _with_data(raw, 4, fields.get("data", "FFFFFFFF"))
    if page == PAGE_DISCOVERY:
        return pack(PAGE48, fields, first=page)
    if page == PAGE_DISCOVERY_2:
        return pack(PAGE49[fields["subpage"]], fields, first=page)
    if page == PAGE_DESCRIPTOR:
        sub = fields["subpage"]
        if sub == 0:
            return pack(PAGE50_FORM, fields, first=page)
        if 0x10 <= sub <= 0x13:
            raw = pack(PAGE50_NAME, fields, first=page)
            return _with_data(raw, 4, fields.get("data", "00000000"))
        raw = pack(PAGE50_VALUE, fields, first=page)
        return _with_data(raw, 3, fields.get("data", ""))
    if page == PAGE_VALUE:
        raw = pack(PAGE51, fields, first=page)
        return _with_data(raw, 3, fields.get("data", ""))
    if page == PAGE_SESSIONS:
        if fields.get("row", 0xFF) == 0xFF:
            return pack(PAGE52_SUMMARY, fields, first=page)
        return pack(PAGE52_ROW, fields, first=page)
    if page == PAGE_FAULTS:
        return pack(PAGE53[fields["record_type"]], fields, first=page)
    if page == PAGE_USAGE:
        return pack(PAGE54[fields["record"]], fields, first=page)
    if page == PAGE_COORDINATION:
        raw = pack(PAGE55[fields["record"]], fields, first=page)
        if fields["record"] == 1:
            raw = _with_data(raw, 4, fields.get("data", ""))
        return raw
    if page == PAGE_STATISTICS:
        return pack(PAGE56, fields, first=page)
    if page == PAGE_REQUEST:
        return pack(PAGE70[fields["command_type"]], fields, first=page)
    if page == PAGE_DECLARATION:
        did = fields["id"]
        if did < 16:
            return pack(DECL_COMMON[did], fields, first=page)
        layout = [k(1, 0, 8, did)] + KIND_DECLARATIONS[kind][did]
        return pack(layout, fields, first=page)
    table = KIND_PAGES.get(kind, {})
    layout = table.get(page)
    if layout is None:
        raise ValueError("no layout for page %d of kind %d" % (page, kind))
    if layout is RECORD:
        layout = _record_layout_for(kind, fields["quantity"])
    return pack(layout, fields, first=page)


def decode_page(kind: int, data: bytes) -> dict:
    """The fields of one RadiANT page (8 bytes), or of a tagged form (16 or
    24 bytes, decoded without its tag check). The page number is
    `page_number` (page 70's `page` is the page it asks for). Unknown pages
    give {"page_number": n, "raw": hex}."""
    data = bytes(data)
    page = data[0]
    out = {"page_number": page}
    if page == PAGE_COMMAND and len(data) == 24:
        out.update(decode_command_burst(kind, data))
        return out
    if page == PAGE_STATUS:
        out.update(unpack(PAGE33, data))
        if len(data) == 16:
            out["tag"] = data[8:16].hex().upper()
        return out
    if page == PAGE_INPUT:
        out.update(decode_ri(data))
        return out
    if page == PAGE_EVENT:
        out.update(unpack(PAGE34, data))
        out["data"] = data[4:8].hex().upper()
        return out
    if page == PAGE_DISCOVERY:
        out.update(unpack(PAGE48, data))
        return out
    if page == PAGE_DISCOVERY_2:
        sub = data[1]
        out["subpage"] = sub
        if sub in PAGE49:
            out.update(unpack(PAGE49[sub], data))
        else:
            out["raw"] = data.hex().upper()
        return out
    if page == PAGE_DESCRIPTOR:
        sub = data[2]
        if sub == 0:
            out.update(unpack(PAGE50_FORM, data))
            out["subpage"] = 0
        elif 0x10 <= sub <= 0x13:
            out.update(unpack(PAGE50_NAME, data))
            out["data"] = data[4:8].hex().upper()
        else:
            out.update(unpack(PAGE50_VALUE, data))
            n = parameter_length(kind, data[1])
            out["data"] = data[3:3 + n].hex().upper()
        return out
    if page == PAGE_VALUE:
        out.update(unpack(PAGE51, data))
        n = parameter_length(kind, data[1])
        out["data"] = data[3:3 + n].hex().upper()
        return out
    if page == PAGE_SESSIONS:
        if data[1] == 0xFF:
            out["row"] = 0xFF
            out.update(unpack(PAGE52_SUMMARY, data))
        else:
            out.update(unpack(PAGE52_ROW, data))
        return out
    if page == PAGE_FAULTS:
        rtype = data[1] >> 4
        out["record_type"] = rtype
        if rtype in PAGE53:
            out.update(unpack(PAGE53[rtype], data))
        return out
    if page == PAGE_USAGE:
        out["record"] = data[1]
        if data[1] in PAGE54:
            out.update(unpack(PAGE54[data[1]], data))
        return out
    if page == PAGE_COORDINATION:
        out["record"] = data[1]
        if data[1] in PAGE55:
            out.update(unpack(PAGE55[data[1]], data))
            if data[1] == 1:
                out["data"] = data[4:8].hex().upper()
        return out
    if page == PAGE_STATISTICS:
        out.update(unpack(PAGE56, data))
        return out
    if page == PAGE_REQUEST:
        ctype = data[7]
        out["command_type"] = ctype
        if ctype in PAGE70:
            out.update(unpack(PAGE70[ctype], data))
        return out
    if page == PAGE_DECLARATION:
        did = data[1]
        out["id"] = did
        if did < 16 and did in DECL_COMMON:
            out.update(unpack(DECL_COMMON[did], data))
        elif did in KIND_DECLARATIONS.get(kind, {}):
            out.update(unpack(KIND_DECLARATIONS[kind][did], data))
        else:
            out["raw"] = data.hex().upper()
        return out
    layout = KIND_PAGES.get(kind, {}).get(page)
    if layout is None:
        out["raw"] = data.hex().upper()
        return out
    if layout is RECORD:
        layout = _record_layout_for(kind, data[1])
    out.update(unpack(layout, data))
    return out


# ==========================================================================
# The RadiANT tag (10.1, 14.2)
# ==========================================================================

DOM_ACT = 0x08
DIR_TO_COMPONENT, DIR_TO_CONTROLLER = 0, 1
LABEL_SLOT = b"RADIANT-act-slot\x00"
LABEL_OPEN = b"RADIANT-act-open"
LABEL_ACT = "act"

_P25519 = 2 ** 255 - 19
_A24 = 121665


def x25519(scalar: bytes, u: bytes) -> bytes:
    """RFC 7748 X25519 (Montgomery ladder, constant structure, pure Python)."""
    kb = bytearray(scalar)
    kb[0] &= 248
    kb[31] &= 127
    kb[31] |= 64
    kk = int.from_bytes(kb, "little")
    x1 = int.from_bytes(bytes(u), "little") & ((1 << 255) - 1)
    x2, z2, x3, z3, swap = 1, 0, x1, 1, 0
    p = _P25519
    for t in range(254, -1, -1):
        bit = (kk >> t) & 1
        swap ^= bit
        if swap:
            x2, x3, z2, z3 = x3, x2, z3, z2
        swap = bit
        a = (x2 + z2) % p
        aa = a * a % p
        b = (x2 - z2) % p
        bb = b * b % p
        e = (aa - bb) % p
        c = (x3 + z3) % p
        d = (x3 - z3) % p
        da = d * a % p
        cb = c * b % p
        x3 = (da + cb) * (da + cb) % p
        z3 = x1 * (da - cb) * (da - cb) % p
        x2 = aa * bb % p
        z2 = e * (aa + _A24 * e) % p
    if swap:
        x2, z2 = x3, z3
    return (x2 * pow(z2, p - 2, p) % p).to_bytes(32, "little")


def x25519_public(scalar: bytes) -> bytes:
    return x25519(scalar, (9).to_bytes(32, "little"))


def k_slot_from_dh(shared: bytes, pub1: bytes, pub2: bytes) -> bytes:
    """K_slot = CMAC_PRK("RADIANT-act-slot\\0" || PK_lo || PK_hi), PRK =
    CMAC(0^128, DH); the keys ordered by unsigned byte-wise comparison, lower
    first, as enrol_order() does (10.1)."""
    lo, hi = sorted((bytes(pub1), bytes(pub2)))
    prk = CRYPTO.cmac(bytes(16), bytes(shared))
    return CRYPTO.cmac(prk, LABEL_SLOT + lo + hi)


def k_slot_exchange(own_scalar: bytes, peer_pub: bytes) -> bytes:
    """One side of the window's X25519 exchange: its K_slot."""
    shared = x25519(own_scalar, peer_pub)
    return k_slot_from_dh(shared, x25519_public(own_scalar), peer_pub)


def k_open() -> bytes:
    """The published open-pairing slot key (14.2)."""
    return CRYPTO.cmac(bytes(16), LABEL_OPEN)


def key_id(k_slot: bytes) -> int:
    """Bytes 0-3 of CMAC(K_slot, "id") as a uint32 LE (10.3, page 52)."""
    return from_le(CRYPTO.cmac(bytes(k_slot), b"id")[:4])


def k_session(k_slot: bytes, session_id: int, devnum: int) -> bytes:
    """K_sess = radiant_sec_kdf(K_slot, "act", session_id, devnum)."""
    return CRYPTO.kdf(bytes(k_slot), LABEL_ACT, session_id, devnum)


def b0(direction, device_type, devnum, session_id, slot, counter, age) -> bytes:
    """The 16-byte B0 block of 10.1."""
    return (bytes([DOM_ACT, direction, device_type]) + le(devnum, 2)
            + le(session_id, 4) + bytes([slot]) + le(counter & 0xFFFFFFFF, 4)
            + le(age, 2))


def tag(k_sess, direction, device_type, devnum, session_id, slot, counter,
        age, message, length=8) -> bytes:
    block = b0(direction, device_type, devnum, session_id, slot, counter, age)
    return CRYPTO.cmac(bytes(k_sess), block + bytes(message))[:length]


# --------------------------------------------------------------------------
# Page 32: the command burst (14.1)
# --------------------------------------------------------------------------

MAX_AGE_SO_FAR = 0xFC          # 2.52 s
AGE_UNIT_MS = 10


def max_age_ms(code: int, default_ms: float) -> float:
    """The maximum age a 4-bit code stands for (0 = the default)."""
    if code == 0:
        return default_ms
    return 10.0 * (1 << (code - 1))


def max_age_code(ms: float) -> int:
    """The smallest code whose age is at least `ms` (0 is never chosen)."""
    for code in range(1, 16):
        if 10.0 * (1 << (code - 1)) >= ms:
            return code
    return 15


def age_so_far_byte(ms: float) -> int:
    """uint8 in 10 ms, rounded up, saturating at 0xFC."""
    if ms <= 0:
        return 0
    return min(MAX_AGE_SO_FAR, -(-int(round(ms * 1000)) // 10000))


def command_head(slot, max_age, session_id, counter, age) -> bytes:
    return (bytes([PAGE_COMMAND, (slot & 0x0F) | ((max_age & 0x0F) << 4),
                   session_id & 0xFF]) + le(counter & 0xFFFFFFFF, 4)
            + bytes([age]))


def pad_body(body: bytes) -> bytes:
    body = bytes(body)
    if not 1 <= len(body) <= 8:
        raise ValueError("a command body is 1-8 bytes, got %d" % len(body))
    return body + b"\xFF" * (8 - len(body))


def encode_command_burst(k_sess, device_type, devnum, session_id, slot,
                         max_age, counter, age, body) -> bytes:
    """The 24 bytes of a page 32 burst: head, body, 64-bit tag."""
    first = command_head(slot, max_age, session_id, counter, age) + pad_body(body)
    return first + tag(k_sess, DIR_TO_COMPONENT, device_type, devnum,
                       session_id, slot, counter, age, first)


def decode_command_burst(kind, data) -> dict:
    data = bytes(data)
    return {"slot": data[1] & 0x0F, "max_age_code": data[1] >> 4,
            "session_check": data[2], "counter": from_le(data[3:7]),
            "age": data[7], "body": radiant_body(kind, data[8:16]).hex().upper(),
            "tag": data[16:24].hex().upper()}


def verify_command_burst(k_sess, device_type, devnum, session_id, data) -> bool:
    data = bytes(data)
    want = tag(k_sess, DIR_TO_COMPONENT, device_type, devnum, session_id,
               data[1] & 0x0F, from_le(data[3:7]), data[7], data[:16])
    return want == data[16:24]


# --------------------------------------------------------------------------
# Page 33 tagged (and any tagged page): a 2-packet burst (14.3)
# --------------------------------------------------------------------------

def encode_tagged_page(k_sess, device_type, devnum, session_id, slot, counter,
                       page_bytes) -> bytes:
    page_bytes = bytes(page_bytes)
    return page_bytes + tag(k_sess, DIR_TO_CONTROLLER, device_type, devnum,
                            session_id, slot, counter, 0, page_bytes)


def verify_tagged_page(k_sess, device_type, devnum, session_id, slot, counter,
                       data) -> bool:
    data = bytes(data)
    return tag(k_sess, DIR_TO_CONTROLLER, device_type, devnum, session_id, slot,
               counter, 0, data[:8]) == data[8:16]


# --------------------------------------------------------------------------
# Page 35: Input, one frame (14.4)
# --------------------------------------------------------------------------

def ri_age_code(ms: float) -> int:
    """100 ms steps, rounded up, 15 = 1.5 s or more."""
    if ms <= 0:
        return 0
    return min(15, -(-int(round(ms * 1000)) // 100000))


def ri_head(control_id, action, press_id, counter, age_code) -> bytes:
    if action == 3 or not 0 <= action <= 3:
        pass  # sent as given; the component refuses action 3
    word = (counter & 0xFFF) | ((age_code & 0xF) << 12)
    return bytes([PAGE_INPUT, (control_id & 0x0F) | ((action & 3) << 4)
                  | ((press_id & 3) << 6)]) + le(word, 2)


def encode_ri(k_sess, device_type, devnum, session_id, slot, control_id,
              action, press_id, counter, age_code) -> bytes:
    head = ri_head(control_id, action, press_id, counter, age_code)
    return head + tag(k_sess, DIR_TO_COMPONENT, device_type, devnum,
                      session_id, slot, counter, age_code, head, 4)


def decode_ri(data) -> dict:
    data = bytes(data)
    word = from_le(data[2:4])
    return {"control_id": data[1] & 0x0F, "action": (data[1] >> 4) & 3,
            "press_lo": data[1] >> 6, "counter_lo": word & 0xFFF,
            "age_code": word >> 12, "tag": data[4:8].hex().upper()}


def ri_full_counter(low12: int, last: int) -> int:
    """The smallest counter above `last` whose low 12 bits are `low12`: 1 to
    4096 above it (14.4)."""
    base = (last + 1) & ~0xFFF
    cand = base | low12
    if cand <= last:
        cand += 0x1000
    return cand


def press_is_new(q: int, newest) -> bool:
    """16.2: q is new when (q - P) mod 256 is 1-127; anything is new with no P."""
    if newest is None:
        return True
    return 1 <= (q - newest) % 256 <= 127


def ri_press_id(low2: int, action: int, newest, open_press):
    """Extend 2 bits to 8 (14.4). *pressed* takes the first id 1-4 ahead of
    P with those bits; *held* and *released* the open press when its bits
    match, otherwise the first id 1-4 ahead of P."""
    if action != ACT_PRESSED and open_press is not None and open_press & 3 == low2:
        return open_press
    p = -1 if newest is None else newest
    for d in range(1, 5):
        if (p + d) & 3 == low2:
            return (p + d) & 0xFF
    raise AssertionError("unreachable")


# --------------------------------------------------------------------------
# The burst carriage: split and reassembly
# --------------------------------------------------------------------------

def burst_split(data: bytes):
    """The ANT burst packets of `data`: (sequence, last, payload) with the
    sequence 0 for the first packet and 1, 2, 3, 1, ... after it."""
    data = bytes(data)
    if not data or len(data) % 8:
        raise ValueError("a burst is whole 8-byte packets")
    count = len(data) // 8
    out = []
    for i in range(count):
        seq = 0 if i == 0 else 1 + (i - 1) % 3
        out.append((seq, i == count - 1, data[8 * i:8 * i + 8]))
    return out


class BurstAssembler:
    """Joins burst packets. A packet out of sequence drops what was held; a
    complete burst is returned by feed() when its last packet arrives."""

    def __init__(self):
        self.parts = []
        self.expect = 0

    def feed(self, seq, last, payload):
        if seq == 0:
            self.parts, self.expect = [], 1
        elif seq != self.expect or not self.parts:
            self.parts, self.expect = [], 0
            return None
        else:
            self.expect = 1 + seq % 3
        self.parts.append(bytes(payload))
        if last:
            data, self.parts, self.expect = b"".join(self.parts), [], 0
            return data
        return None


# ==========================================================================
# Control Point bodies (15.1) and the kinds' commands
# ==========================================================================

# (name, bytes, signed, optional): parameters after the opcode.
def P(name, width=1, signed=False, optional=False):
    return (name, width, signed, optional)


REASON = P("reason", optional=True)

CP_COMMON = {
    OP_REQUEST_CONTROL: [P("description_revision"), P("battery"),
                         P("battery_status")],
    OP_RELEASE_CONTROL: [],
    OP_DESCRIBE: [P("record"), P("b1"), P("b2"), P("b3"), P("b4"), P("b5"),
                  P("b6")],
    OP_QUERY: [P("query", 7)],
    OP_KEEP_ALIVE: [P("procedure", 2)],
    OP_STOP: [REASON],
    OP_CANCEL: [REASON],
    OP_SET_MODE: [P("mode"), REASON],
    OP_INPUT: [P("request_sequence"), P("control_id"), P("function"),
               P("action"), P("press_id"), P("press_age_10ms")],
    OP_APPLY_PRESET: [P("preset"), REASON],
    OP_RESTORE_PREVIOUS: [REASON],
    OP_LOCK: [REASON],
    OP_UNLOCK: [],
    OP_CLEAR_FAULT: [],
    OP_CALIBRATE: [P("routine")],
    OP_RESET_COUNTERS: [P("group")],
    OP_GET_DESCRIPTOR: [P("parameter"), P("subpage", optional=True),
                        P("entry", optional=True)],
    OP_REMOVE_CONTROLLER: [P("slot")],
    OP_SET_ROLE: [P("slot"), P("role")],
    OP_OPEN_WINDOW: [P("window")],
    OP_TEACH: [P("step"), P("action", optional=True),
               P("value", optional=True)],
    OP_MOVE_TO: [P("target"), REASON],
    OP_SET_POSITION: [P("semantic"), REASON],
    OP_STEP: [P("request_sequence"), P("steps", 1, True), REASON],
    OP_TOGGLE: [P("request_sequence"), REASON],
    OP_HOLD: [REASON],
}
CP_KIND = {
    KIND_DROPPER: {OP_DROPPER_RELEASE: [P("release_kind"), P("argument", 2),
                                        REASON]},
    KIND_BRAKE: {OP_BRAKE_SET_ABS_MODE: [P("abs_mode"), REASON]},
    KIND_TIRE: {OP_TIRE_SET_PRESSURE: [P("target", 2), REASON]},
    KIND_FAN: {OP_FAN_SET_OSCILLATION: [P("on"), REASON]},
    KIND_STRENGTH: {
        OP_STRENGTH_START_SET: [P("target_reps")],
        OP_STRENGTH_END_SET: [],
        OP_STRENGTH_SET_EXERCISE: [P("category", 2), P("subtype", 2)],
        OP_STRENGTH_RECORD_LOAD: [P("total", 2), P("left", 2),
                                  P("first_attempt_id", 2)],
        OP_STRENGTH_SET_TYPE: [P("set_flags")],
        OP_STRENGTH_TARE: [],
    },
    KIND_GEAR_CHANGER: {
        OP_GC_SHIFT: [P("request_sequence"), P("n", 1, True)],
        OP_GC_SET_GEAR: [P("gear")],
        OP_GC_TOGGLE: [P("request_sequence")],
        OP_GC_RECOVER: [],
        OP_GC_TRIM: [P("request_sequence"), P("n", 1, True)],
    },
}
# The kinds' response parameters on Success (15.3; strength 4.7)
CP_RESPONSES = {
    KIND_STRENGTH: {OP_STRENGTH_START_SET: [P("set_id", 2)],
                    OP_STRENGTH_RECORD_LOAD: [P("first_attempt_id", 2)]},
}


def cp_layout(kind, opcode):
    if 0x10 <= opcode <= 0x1F:
        return CP_KIND.get(kind, {}).get(opcode)
    return CP_COMMON.get(opcode)


def encode_control_point(kind: int, fields: dict) -> bytes:
    """A Control Point body (the BLE write; bytes 8-15 of page 32 without
    the 0xFF padding). Optional trailing parameters are left out when absent."""
    opcode = fields["opcode"]
    out = bytearray([opcode])
    if opcode == OP_SET_PARAMETER:
        pid = fields["parameter"]
        out.append(pid)
        spec = parameter_spec(kind, pid)
        if "index" in fields:
            out.append(fields["index"])
        width = fields.get("value_length") or (spec[1] if spec else 1)
        out += le(fields["value"], width)
        return bytes(out)
    if opcode == OP_GET_PARAMETER:
        out.append(fields["parameter"])
        if "index" in fields:
            out.append(fields["index"])
        return bytes(out)
    if opcode == OP_ADD_CONTROLLER:
        out += bytes([fields["role"], fields["transport"]])
        if fields["transport"] == TRANSPORT_RADIANT:
            out += bytes.fromhex(fields["k_slot"])
        else:
            out += bytes([fields["address_type"]])
            out += bytes.fromhex(fields["address"])
            out += bytes.fromhex(fields.get("oob_confirm", "00" * 16))
            out += bytes.fromhex(fields.get("oob_random", "00" * 16))
        return bytes(out)
    layout = cp_layout(kind, opcode)
    if layout is None:
        raise ValueError("no Control Point layout for opcode 0x%02X" % opcode)
    for name, width, _signed, _optional in layout:
        if name not in fields:
            break
        value = fields[name]
        if isinstance(value, str):
            out += bytes.fromhex(value)
        else:
            out += le(value, width)
    return bytes(out)


def decode_control_point(kind: int, body: bytes, radiant=False) -> dict:
    """The fields of a Control Point body. `radiant` reads a page 32 body:
    a trailing optional parameter that is 0xFF is absent there (15.1)."""
    body = bytes(body)
    opcode = body[0]
    out = {"opcode": opcode}
    rest = body[1:]
    if opcode == OP_SET_PARAMETER:
        pid = rest[0]
        out["parameter"] = pid
        spec = parameter_spec(kind, pid)
        pos = 1
        if spec and spec[2]:          # a list: the index follows the id
            out["index"] = rest[1]
            pos = 2
        width = spec[1] if spec else len(rest) - pos
        out["value"] = from_le(rest[pos:pos + width],
                               signed=bool(spec and spec[0] in TYPE_SIGNED))
        out["value_length"] = width
        return out
    if opcode == OP_GET_PARAMETER:
        out["parameter"] = rest[0]
        spec = parameter_spec(kind, rest[0])
        if len(rest) > 1 and (spec is None or spec[2]) and not (
                radiant and rest[1] == 0xFF):
            out["index"] = rest[1]
        return out
    if opcode == OP_ADD_CONTROLLER:
        out["role"], out["transport"] = rest[0], rest[1]
        if rest[1] == TRANSPORT_RADIANT:
            out["k_slot"] = rest[2:18].hex().upper()
        else:
            out["address_type"] = rest[2]
            out["address"] = rest[3:9].hex().upper()
            out["oob_confirm"] = rest[9:25].hex().upper()
            out["oob_random"] = rest[25:41].hex().upper()
        return out
    layout = cp_layout(kind, opcode)
    if layout is None:
        out["raw"] = rest.hex().upper()
        return out
    pos = 0
    for name, width, signed, _optional in layout:
        if pos + width > len(rest):
            break
        chunk = rest[pos:pos + width]
        out[name] = chunk.hex().upper() if name == "query" else from_le(chunk, signed)
        pos += width
    if radiant:
        for name, width, signed, optional in reversed(layout):
            if not optional or name not in out:
                break
            if out[name] in (0xFF, -1):
                del out[name]
            else:
                break
    return out


def radiant_body(kind, params8) -> bytes:
    """The body carried in bytes 8-15 of page 32, its padding removed."""
    params8 = bytes(params8)
    fields = decode_control_point(kind, params8, radiant=True)
    return encode_control_point(kind, fields) if "raw" not in fields \
        else params8.rstrip(b"\xFF") or params8[:1]


def encode_cp_response(request_opcode, result, response=b"") -> bytes:
    return bytes([CP_RESPONSE, request_opcode, result]) + bytes(response)


def decode_cp_response(kind, value) -> dict:
    value = bytes(value)
    out = {"request_opcode": value[1], "result": value[2]}
    rest = value[3:]
    if not rest:
        return out
    layout = CP_RESPONSES.get(kind, {}).get(value[1])
    if layout:
        pos = 0
        for name, width, signed, _o in layout:
            out[name] = from_le(rest[pos:pos + width], signed)
            pos += width
    elif value[1] == OP_ADD_CONTROLLER:
        out["slot"] = rest[0]
    else:
        out["response"] = rest.hex().upper()
    return out


# --------------------------------------------------------------------------
# Status (23.4), Event (23.5), RACP (23.6), Feature (23.7), advertising (23.8)
# --------------------------------------------------------------------------

ST_PROCEDURE, ST_FAULTS, ST_SESSIONS, ST_MODE, ST_REVISIONS = 1, 2, 3, 4, 5
STATUS_LAYOUTS = {
    ST_PROCEDURE: [("slot", 1), ("procedure", 2), ("request_opcode", 1),
                   ("state", 1), ("reason", 1), ("progress", 1),
                   ("remaining", 1)],
    ST_FAULTS: [("count_index", 1), ("severity", 1), ("part", 1),
                ("failure", 1), ("maker_code", 1)],
    ST_SESSIONS: [("activity", 1), ("used", 1), ("total", 1),
                  ("authority", 1), ("window", 1)],
    ST_MODE: [("mode", 1), ("lock", 1), ("slot", 1)],
    ST_REVISIONS: [("session_id", 4), ("config_rev", 1), ("state_rev", 1)],
}


def _fixed(layout, fields) -> bytes:
    return b"".join(le(fields[name], width) for name, width in layout)


def _read_fixed(layout, data, pos=0):
    out = {}
    for name, width in layout:
        out[name] = from_le(data[pos:pos + width])
        pos += width
    return out, pos


def encode_status(fields) -> bytes:
    code = fields["code"]
    return bytes([code]) + _fixed(STATUS_LAYOUTS[code], fields)


def decode_status(value) -> dict:
    value = bytes(value)
    out = {"code": value[0]}
    if value[0] in STATUS_LAYOUTS:
        fields, _ = _read_fixed(STATUS_LAYOUTS[value[0]], value, 1)
        out.update(fields)
    return out


def encode_event_char(page34: bytes) -> bytes:
    """The Event characteristic: page 34 bytes 1-7."""
    return bytes(page34[1:8])


def encode_racp(fields) -> bytes:
    """An RACP value: a request (1-4), or the device's 5 and 6 indications."""
    op = fields["opcode"]
    if op == RACP_RESPONSE:
        return bytes([op, 0, fields["request_opcode"], fields["response_code"]])
    if op == RACP_NUMBER_RESPONSE:
        return bytes([op, 0]) + le(fields["count"], 2)
    out = bytearray([op, fields.get("operator", 0)])
    if "filter_type" in fields:
        out.append(fields["filter_type"])
        if "operand" in fields:
            out += le(fields["operand"], 2)
        if "operand_2" in fields:
            out += le(fields["operand_2"], 2)
    return bytes(out)


def decode_racp(value) -> dict:
    value = bytes(value)
    op = value[0]
    out = {"opcode": op}
    if op == RACP_RESPONSE:
        out.update(request_opcode=value[2], response_code=value[3])
        return out
    if op == RACP_NUMBER_RESPONSE:
        out["count"] = from_le(value[2:4])
        return out
    out["operator"] = value[1] if len(value) > 1 else 0
    if len(value) > 2:
        out["filter_type"] = value[2]
    if len(value) >= 5:
        out["operand"] = from_le(value[3:5])
    if len(value) >= 7:
        out["operand_2"] = from_le(value[5:7])
    return out


FEATURE_FIXED = [("kind", 1), ("profile_version", 1), ("features", 4),
                 ("session_id", 4), ("config_rev", 1), ("state_rev", 1),
                 ("policy", 1), ("open_role", 1), ("latency", 1),
                 ("comm_loss", 1), ("t_s", 2), ("set_00", 2), ("set_10", 2),
                 ("set_20", 2), ("table_size", 1)]


def encode_feature(fields, declarations=()) -> bytes:
    """Feature (Read Long): the fixed part, then declaration records of 7
    bytes each (page 57 bytes 1-7)."""
    out = _fixed(FEATURE_FIXED, fields)
    for record in declarations:
        out += bytes(record)[1:8]
    return out


def decode_feature(value) -> dict:
    value = bytes(value)
    out, pos = _read_fixed(FEATURE_FIXED, value)
    out["declarations"] = [bytes([PAGE_DECLARATION]) + value[i:i + 7]
                           for i in range(pos, len(value) - 6, 7)]
    return out


ADV_REMOTE_WINDOW = 1 << 0
ADV_HAS_RADIANT = 1 << 1
ADV_APP_WINDOW = 1 << 2


def encode_adv_service_data(kind, flags, position) -> bytes:
    """Service data under the service UUID (23.8): kind, flags, position."""
    return bytes([kind, flags]) + le(position, 2)


def decode_adv_service_data(value) -> dict:
    value = bytes(value)
    return {"kind": value[0], "flags": value[1], "position": from_le(value[2:4])}


def encode_controller_call(role) -> bytes:
    """A controller asking to pair: one byte under alias 0x0007, its role."""
    return bytes([role])


# Hooks for Phase 2c (not designed here).
def encode_pairing_beacon(*_args, **_kwargs):
    raise NotImplementedError("the RadiANT pairing channel and beacon bytes "
                              "are designed in Phase 2c")


def decode_pairing_beacon(*_args, **_kwargs):
    raise NotImplementedError("the RadiANT pairing channel and beacon bytes "
                              "are designed in Phase 2c")


# --------------------------------------------------------------------------
# The kinds' Data characteristics (23.2; each kind's section)
# --------------------------------------------------------------------------

RECORDS_GROUP = "records"

DATA_LAYOUTS = {
    # name: (fixed [(field, bytes, signed)], {flag bit: group})
    "Seatpost Data": (
        [("mode", 1), ("position", 1), ("requested", 1), ("status", 1),
         ("last_procedure", 1), ("basis", 1), ("height", 2), ("travel", 2),
         ("release_count", 1), ("decision_reason", 1)],
        {0: RECORDS_GROUP}),
    "Suspension Data": (
        [("mode", 1), ("setting", 1), ("requested", 1), ("status", 1),
         ("last_procedure", 1), ("decision_reason", 1)],
        {0: [("travel_pct", 1), ("travel", 2), ("total", 2)],
         1: RECORDS_GROUP}),
    "Brake Data": (
        [("signals", 1), ("count", 2), ("change_age", 1), ("effort", 1),
         ("status", 1)],
        {0: [("category", 1), ("abs_mode", 1), ("episodes", 2), ("cycles", 2),
             ("wheel_lift", 1)],
         1: [("application", 2), ("start", 3), ("duration", 2),
             ("peak_effort", 1), ("abs_episodes", 1), ("entry_speed", 2),
             ("exit_speed", 2)],
         2: [("distance", 2), ("work", 2)],
         3: RECORDS_GROUP}),
    "Aero Element Data": (
        [("mode", 1), ("requested", 1), ("position", 1), ("status", 1),
         ("lock_and_last", 1)],
        {0: [("decision_reason", 1)], 1: RECORDS_GROUP}),
    "Tire Data": (
        [("activity", 1), ("pressure", 2), ("target", 2), ("status", 1),
         ("source", 1), ("verified", 2), ("verified_age", 1),
         ("last_procedure", 1), ("limits", 1), ("measurement_age", 1),
         ("floor", 2), ("ceiling", 2), ("tolerance", 2)],
        {0: [("level", 1), ("reservoir_pressure", 2), ("cartridges", 1),
             ("capacity", 2)],
         1: [("temperature", 2, True), ("rate", 2, True),
             ("leak_rate", 2, True)],
         2: RECORDS_GROUP}),
    "Fan Data": (
        [("mode", 1), ("requested", 1), ("speed", 1), ("status", 1),
         ("last_state", 1)],
        {0: [("decision_reason", 1)], 1: RECORDS_GROUP}),
}
DATA_RECORD_STYLE = {"Gear Changer Data": "1b"}


def _put(items, fields, prefix=""):
    out = b""
    for item in items:
        name, width = item[0], item[1]
        out += le(fields[prefix + name], width)
    return out


def _get(items, data, pos, prefix=""):
    out = {}
    for item in items:
        name, width = item[0], item[1]
        signed = len(item) > 2 and item[2]
        out[prefix + name] = from_le(data[pos:pos + width], signed)
        pos += width
    return out, pos


def encode_records_group(records, style="1a") -> bytes:
    out = bytes([len(records)])
    for rec in records:
        page = pack(record_layout(style) + [record_value_field(rec["quantity"])],
                    dict(rec, seq=0), first=0)
        out += page[1:7]
    return out


def decode_records_group(data, pos, style="1a"):
    count = data[pos]
    pos += 1
    records = []
    for _ in range(count):
        page = bytes([0]) + bytes(data[pos:pos + 6]) + b"\x00"
        rec = unpack(record_layout(style) + [record_value_field(page[1])], page)
        del rec["seq"]
        records.append(rec)
        pos += 6
    return records, pos


GEAR_DATA_FIXED = [f("more_data", 0, 0, 1), f("counters_present", 0, 1, 1),
                   f("records_present", 0, 2, 1), k(0, 3, 13, 0),
                   f("mode", 2, 0, 4), k(2, 4, 4, 0), f("gear", 3),
                   f("requested_gear", 4), f("gear_count", 5),
                   f("state", 6, 0, 7), k(6, 7, 1, 0), f("shift_count", 7, 0, 4),
                   f("last_procedure", 7, 4, 4)]
GEAR_DATA_COUNTERS = [f("counters.automatic_seen", 0, 0, 1), k(0, 1, 7, 0),
                      s("counters.trim", 1), f("counters.refused_easier", 2),
                      f("counters.refused_harder", 3), f("counters.failed", 4),
                      f("counters.decision_reason", 5), f("counters.source", 6, 0, 4),
                      k(6, 4, 4, 0)]
STRENGTH_DATA = [f("more_data", 0, 0, 1), k(0, 1, 15, 0), f("phase", 2, 0, 4),
                 k(2, 4, 4, 0), f("last_attempt_id", 3, 0, 16),
                 f("set_id", 5, 0, 16), f("reps", 7), f("state", 8, 0, 7),
                 k(8, 7, 1, 0), f("velocity_loss", 9)]


def encode_data(name: str, fields: dict) -> bytes:
    """A kind's Data characteristic value (one notification)."""
    if name == "Gear Changer Data":
        out = pack(GEAR_DATA_FIXED, fields)
        if fields.get("counters_present"):
            out += pack(GEAR_DATA_COUNTERS, fields, 7)
        if fields.get("records_present"):
            out += encode_records_group(fields.get("records", []), "1b")
        return out
    if name == "Strength Data":
        return pack(STRENGTH_DATA, fields, 10)
    fixed, groups = DATA_LAYOUTS[name]
    flags = fields["flags"]
    out = le(flags, 2) + _put(fixed, fields)
    for bit in range(16):
        if flags >> bit & 1:
            group = groups.get(bit)
            if group is None:
                raise ValueError("flag bit %d has no group in %s" % (bit, name))
            if group is RECORDS_GROUP:
                out += encode_records_group(fields.get("records", []))
            else:
                out += _put(group, fields)
    return out


def decode_data(name: str, value: bytes) -> dict:
    """The fields of a Data notification. A flag bit this decoder does not
    know stops the parse there and keeps what it has (12.2)."""
    value = bytes(value)
    if name == "Gear Changer Data":
        out = unpack(GEAR_DATA_FIXED, value)
        pos = 8
        if out["counters_present"]:
            out.update(unpack(GEAR_DATA_COUNTERS, value[pos:pos + 7]))
            pos += 7
        if out["records_present"]:
            out["records"], pos = decode_records_group(value, pos, "1b")
        return out
    if name == "Strength Data":
        return unpack(STRENGTH_DATA, value)
    fixed, groups = DATA_LAYOUTS[name]
    out = {"flags": from_le(value[0:2])}
    fields, pos = _get(fixed, value, 2)
    out.update(fields)
    for bit in range(16):
        if out["flags"] >> bit & 1:
            group = groups.get(bit)
            if group is None:
                out["unknown_flag"] = bit
                break
            if group is RECORDS_GROUP:
                out["records"], pos = decode_records_group(value, pos)
            else:
                fields, pos = _get(group, value, pos)
                out.update(fields)
    return out


# Strength Attempt and Set Data (strength 6.2)
ATTEMPT_GROUPS = [
    (6, "head", [("flags", 1), ("mcv", 2)]),
    (7, "motion", [("peak_velocity", 2), ("rom", 2), ("mpv", 2)]),
    (8, "timing", [("concentric_ms", 2), ("eccentric_ms", 2),
                   ("isometric_10ms", 2)]),
    (9, "power", [("mean_power", 2), ("peak_power", 2), ("peak_force", 2)]),
    (10, "eccentric", [("mean_eccentric_power", 2),
                       ("peak_eccentric_power", 2), ("mean_force", 2)]),
    (11, "load", [("load_concentric", 2), ("load_left", 2),
                  ("load_eccentric", 2)]),
    (12, "extra", [("time_to_peak_ms", 2), ("mean_eccentric_velocity", 2),
                   ("balance", 1)]),
    (13, "session", [("session_id", 4)]),
]
SET_GROUPS = [
    (6, "close", [("first_attempt_id", 2), ("attempts", 1), ("reps", 1),
                  ("end_reason", 1)]),
    (7, "time", [("start_age_100ms", 3), ("duration_ms", 3)]),
    (8, "result", [("rest_s", 2), ("set_flags", 1), ("velocity_loss", 1),
                   ("set_index", 1)]),
    (9, "exercise", [("category", 2), ("subtype", 2), ("load", 2)]),
    (10, "velocity", [("fastest_mcv", 2), ("mean_mcv", 2),
                      ("fastest_attempt_id", 2)]),
    (13, "session", [("session_id", 4)]),
]


def _group_len(items):
    return sum(w for _n, w in items)


def encode_strength_notification(attempt: bool, fields: dict) -> bytes:
    """One Attempt or Set Data notification from its fields (`groups` names
    the groups in it, `index`, `more_data`, `stored`, `record_id`, and
    `set_id` for an attempt)."""
    table = ATTEMPT_GROUPS if attempt else SET_GROUPS
    by_name = {name: (bit, items) for bit, name, items in table}
    bits = 0
    body = b""
    for name in fields.get("groups", []):
        bit, items = by_name[name]
        bits |= 1 << bit
        body += _put(items, fields, name + ".")
    flags = (fields.get("more_data", 0) | fields.get("stored", 0) << 1
             | (fields.get("index", 0) & 0xF) << 2 | bits
             | (1 << 14 if "extension" in fields else 0))
    head = le(flags, 2) + le(fields["record_id"], 2)
    if attempt:
        head += le(fields["set_id"], 2)
    out = head + body
    if "extension" in fields:
        ext = bytes.fromhex(fields["extension"])
        out += bytes([len(ext)]) + ext
    return out


def decode_strength_notification(attempt: bool, value: bytes) -> dict:
    value = bytes(value)
    table = ATTEMPT_GROUPS if attempt else SET_GROUPS
    flags = from_le(value[0:2])
    out = {"more_data": flags & 1, "stored": flags >> 1 & 1,
           "index": flags >> 2 & 0xF, "record_id": from_le(value[2:4])}
    pos = 4
    if attempt:
        out["set_id"] = from_le(value[4:6])
        pos = 6
    groups = []
    for bit, name, items in table:
        if flags >> bit & 1:
            fields, pos = _get(items, value, pos, name + ".")
            out.update(fields)
            groups.append(name)
    out["groups"] = groups
    if flags >> 14 & 1:
        n = value[pos]
        out["extension"] = value[pos + 1:pos + 1 + n].hex().upper()
    return out


def pack_strength_record(attempt: bool, fields: dict, mtu=23,
                         stored=False) -> list:
    """Split one record into notifications at `mtu` (strength 6.2 packing):
    the head (close) group and the session group in notification 0, then the
    other groups greedily in flag-bit order, whole groups only."""
    table = ATTEMPT_GROUPS if attempt else SET_GROUPS
    header = 6 if attempt else 4
    room = mtu - 3 - header
    first_name = "head" if attempt else "close"
    present = [(bit, name, items) for bit, name, items in table
               if name in fields.get("groups", [])]
    notes = [[]]
    used = 0
    for name in (first_name, "session"):
        for bit, n, items in present:
            if n == name:
                notes[0].append(n)
                used += _group_len(items)
    for bit, name, items in present:
        if name in (first_name, "session"):
            continue
        size = _group_len(items)
        if used + size > room:
            notes.append([])
            used = 0
        notes[-1].append(name)
        used += size
    order = {name: bit for bit, name, _ in table}
    out = []
    for i, names in enumerate(notes):
        names.sort(key=lambda n: order[n])
        sub = {key: val for key, val in fields.items()
               if "." not in key or key.split(".")[0] in names}
        sub.update(groups=names, index=i, more_data=int(i < len(notes) - 1),
                   stored=int(stored))
        if "extension" in fields and i != len(notes) - 1:
            sub.pop("extension", None)
        out.append(encode_strength_notification(attempt, sub))
    return out


class StrengthRecordAssembler:
    """Reassembles Attempt or Set Data notifications (strength 6.2): a
    record is complete when More Data 0 has arrived and no index was
    skipped; a record whose last notification has not come within 2 s, or
    before a notification of another record, closes as incomplete."""

    def __init__(self, attempt: bool, clock=None):
        self.attempt = attempt
        self.clock = clock
        self.current = None
        self.done = []       # (fields, complete, missing indexes)

    def _close(self, complete):
        cur = self.current
        if cur is None:
            return
        seen = sorted(cur["indexes"])
        last = max(seen)
        missing = [i for i in range(last + 1) if i not in seen]
        self.done.append((cur["fields"], complete and not missing, missing))
        self.current = None

    def feed(self, value: bytes, now_ms=None):
        note = decode_strength_notification(self.attempt, value)
        now = now_ms if now_ms is not None else (self.clock.now if self.clock else 0)
        key = (note["record_id"], note["stored"])
        if self.current is not None and (
                self.current["key"] != key or now - self.current["t"] > 2000):
            self._close(False)
        if self.current is None:
            self.current = {"key": key, "t": now, "indexes": set(),
                            "fields": {"record_id": note["record_id"],
                                       "stored": note["stored"], "groups": []}}
            if self.attempt:
                self.current["fields"]["set_id"] = note["set_id"]
        cur = self.current
        cur["indexes"].add(note["index"])
        for key2, val in note.items():
            if key2 == "groups":
                cur["fields"]["groups"] += val
            elif "." in key2 or key2 == "extension":
                cur["fields"][key2] = val
        if not note["more_data"]:
            self._close(True)
        return self.done[-1] if self.done and self.current is None else None

    def expire(self, now_ms):
        if self.current is not None and now_ms - self.current["t"] > 2000:
            self._close(False)


def encode_strength_live(fields) -> bytes:
    """Strength Live Data (6.2): flags, sequence, set and attempt low bytes,
    sample count, interval, samples."""
    flags = fields["flags"]
    out = bytes([flags]) + le(fields["sequence"], 2) + bytes(
        [fields["set_lo"], fields["attempt_lo"], len(fields["samples"])])
    out += le(fields["interval_01ms"], 2)
    sides = 2 if flags & 1 else 1
    for sample in fields["samples"]:
        for side in range(sides):
            part = sample[side]
            if flags & 2:
                out += le(part["position"], 2)
            if flags & 4:
                out += le(part["velocity"], 2)
            if flags & 8:
                out += le(part["force"], 2)
    return out


def decode_strength_live(value) -> dict:
    value = bytes(value)
    flags = value[0]
    out = {"flags": flags, "sequence": from_le(value[1:3]), "set_lo": value[3],
           "attempt_lo": value[4], "interval_01ms": from_le(value[6:8])}
    n = value[5]
    pos = 8
    sides = 2 if flags & 1 else 1
    samples = []
    for _ in range(n):
        sample = []
        for _side in range(sides):
            part = {}
            if flags & 2:
                part["position"] = from_le(value[pos:pos + 2], True)
                pos += 2
            if flags & 4:
                part["velocity"] = from_le(value[pos:pos + 2], True)
                pos += 2
            if flags & 8:
                part["force"] = from_le(value[pos:pos + 2])
                pos += 2
            sample.append(part)
        samples.append(sample)
    out["samples"] = samples
    return out


# --------------------------------------------------------------------------
# Rounding (actuator 12.14; fan 12.3)
# --------------------------------------------------------------------------

def round_up_target(target: int, steps: int = 0, lowest=None) -> int:
    """The value a stepped or floored component accepts for a percentage:
    step = ceil(N x % / 100) read back as floor(step x 100 / N); a target
    from 1 % to the lowest running value becomes that value; 0 stays 0."""
    if target == 0:
        return 0
    if steps:
        step = -(-steps * target // 100)
        return step * 100 // steps
    if lowest is not None and lowest != 0xFD and target < lowest:
        return lowest
    return target


def percent_to_step(target: int, steps: int) -> int:
    return -(-steps * target // 100)


# --------------------------------------------------------------------------
# Parameter definitions (19.3 and each kind's table)
# --------------------------------------------------------------------------

@dataclasses.dataclass
class ParamDef:
    """One parameter: its page 50 descriptor and its rules."""
    pid: int
    type: int
    unit: int = U_NONE
    writable: bool = True
    is_list: bool = False
    stationary: bool = True
    persists: bool = True
    set_class: int = SETCLS_CONFIG
    list_length: int = 0
    value_length: int = 0
    minimum: object = None
    maximum: object = None
    step: object = None
    default: object = None
    name: str = ""
    enum_names: dict = dataclasses.field(default_factory=dict)

    def __post_init__(self):
        if not self.value_length:
            self.value_length = TYPE_LENGTH.get(self.type, 5)

    @property
    def signed(self):
        return self.type in TYPE_SIGNED


def _pd(pid, ptype, unit=U_NONE, **kw):
    return ParamDef(pid, ptype, unit, **kw)


COMMON_PARAMS = {
    P_OVERRIDE_TIMEOUT: _pd(1, T_U16, U_S, minimum=0, maximum=0xFFFC,
                            default=0, name="override timeout",
                            stationary=False),
    P_COMM_LOSS_T: _pd(2, T_U16, U_S, minimum=1, maximum=0xFFFC, default=30,
                       name="comm loss T"),
    P_COMM_LOSS_BEHAVIOUR: _pd(3, T_ENUM, minimum=0, maximum=2, default=0,
                               name="comm loss",
                               enum_names={0: "hold", 1: "safe after T",
                                           2: "end momentary"}),
    P_PAIRING_POLICY: _pd(4, T_ENUM, minimum=0, maximum=2, default=0,
                          name="pairing policy",
                          enum_names={0: "windowed", 1: "open", 2: "app only"}),
    P_STATIONARY_HOLD: _pd(5, T_U16, U_S, minimum=1, maximum=3600, default=60,
                           name="stationary hold"),
    P_DEFAULT_MAX_AGE: _pd(6, T_U16, U_10MS, minimum=1, maximum=0xFFFC,
                           default=100, name="default max age"),
    P_LISTEN_TIMEOUT: _pd(7, T_U16, U_10MS, minimum=1, maximum=0xFFFC,
                          default=200, name="input timeout"),
    P_GROUP_ID: _pd(8, T_U8, minimum=0, maximum=0xFF, default=0xFF,
                    name="group id"),
    P_INPUT_MAP: _pd(9, T_BYTES, is_list=True, list_length=16, value_length=5,
                     name="input map", stationary=True),
    P_RESOLVED: _pd(10, T_BYTES, writable=False, is_list=True,
                    list_length=15 * 16, value_length=4, name="resolved"),
}

KIND_PARAMS = {
    KIND_DROPPER: {
        16: _pd(16, T_ENUM, minimum=0, maximum=4, default=0,
                name="default release"),
        17: _pd(17, T_U16, U_100MS, minimum=1, maximum=600, default=20,
                name="timed release"),
        18: _pd(18, T_U16, U_100MS, minimum=0, maximum=0xFFFC, default=0,
                name="max release time"),
        19: _pd(19, T_U8, U_10MS, minimum=1, maximum=250, default=30,
                name="settle time"),
    },
    KIND_SUSPENSION: {
        16: _pd(16, T_U8, minimum=0, maximum=0xFC, default=2,
                name="toggle setting"),
    },
    KIND_BRAKE: {
        16: _pd(16, T_U8, U_PCT, minimum=0, maximum=100, default=10,
                name="engagement threshold"),
        17: _pd(17, T_U16, U_MM, minimum=500, maximum=3500, default=2100,
                name="wheel circumference"),
        18: _pd(18, T_U8, U_10MS, minimum=1, maximum=100, default=10,
                name="refresh interval"),
        19: _pd(19, T_U16, U_001MM, minimum=0, maximum=0xFFFC, default=100,
                name="pad wear warning"),
        20: _pd(20, T_S16, U_01C, minimum=0, maximum=3000, default=2000,
                name="over-temperature"),
        21: _pd(21, T_ENUM, minimum=0, maximum=3, default=1, writable=False,
                name="ABS mode", enum_names={0: "Off", 1: "Road", 2: "Trail",
                                             3: "Wet"}),
    },
    KIND_AERO: {
        16: _pd(16, T_U16, U_100MS, minimum=0, maximum=600, default=50,
                name="minimum dwell"),
        17: _pd(17, T_U8, minimum=1, maximum=250, default=30,
                name="max moves per minute"),
    },
    KIND_TIRE: {
        **{pid: _pd(pid, T_U16, U_HPA, minimum=0, maximum=0xFFFC, default=None,
                    name=name)
           for pid, name in ((16, "installation floor"),
                             (17, "installation ceiling"),
                             (18, "operating floor"), (19, "operating ceiling"))},
        **{20: _pd(20, T_U16, U_HPA, minimum=1, maximum=2000, default=100,
                   name="step up", stationary=False),
           21: _pd(21, T_U16, U_HPA, minimum=1, maximum=2000, default=100,
                   name="step down", stationary=False),
           22: _pd(22, T_U16, U_HPA, minimum=1, maximum=1000, default=50,
                   name="tolerance"),
           23: _pd(23, T_U8, U_S, minimum=1, maximum=250, default=10,
                   name="step basis age", stationary=False),
           24: _pd(24, T_U16, U_HPA, minimum=1, maximum=0xFFFC, default=2000,
                   name="max change per command"),
           25: _pd(25, T_U16, U_S, minimum=0, maximum=0xFFFC, default=0,
                   name="execution limit"),
           26: _pd(26, T_U16, U_HPA, minimum=1, maximum=1000, default=50,
                   name="maintain band"),
           27: _pd(27, T_S16, minimum=1, maximum=0x7FFF, default=1000,
                   name="leak threshold"),
           28: _pd(28, T_S16, U_01HPA_S, minimum=0, maximum=0x7FFF, default=0,
                   name="deflation ceiling"),
           29: _pd(29, T_U16, U_HPA, is_list=True, list_length=15, minimum=0,
                   maximum=0xFFFC, name="preset pressure",
                   stationary=False)}},
    KIND_FAN: {
        16: _pd(16, T_U8, U_PCT, minimum=1, maximum=100, default=10,
                name="step size", stationary=False),
    },
    KIND_STRENGTH: {
        16: _pd(16, T_U16, U_S, minimum=0, maximum=3600, default=30,
                name="rest timeout", stationary=False),
        17: _pd(17, T_U8, U_PCT, minimum=0, maximum=100, default=80,
                name="partial ROM", stationary=False),
        18: _pd(18, T_U8, U_PCT, minimum=0, maximum=100, default=0,
                name="VL stop", stationary=False),
        19: _pd(19, T_U16, minimum=0, maximum=0xFFFC, default=100,
                name="start threshold", stationary=False),
        20: _pd(20, T_U16, U_MS, minimum=0, maximum=0xFFFC, default=200,
                name="pause criterion", stationary=False),
    },
    KIND_GEAR_CHANGER: {
        16: _pd(16, T_U8, minimum=1, maximum=252, default=None,
                name="gear count"),
        17: _pd(17, T_BYTES, is_list=True, list_length=252, value_length=5,
                name="gear table"),
        18: _pd(18, T_S8, minimum=-127, maximum=127, default=0,
                name="trim offset", stationary=False, set_class=SETCLS_MODE),
        19: _pd(19, T_U8, U_10MS, minimum=20, maximum=200, default=50,
                name="hold delay"),
        20: _pd(20, T_U8, U_10MS, minimum=1, maximum=100, default=20,
                name="repeat interval"),
        21: _pd(21, T_U8, minimum=1, maximum=252, default=3,
                name="max shifts per hold"),
        22: _pd(22, T_U8, U_10MS, minimum=2, maximum=20, default=6,
                name="chord window"),
        23: _pd(23, T_U8, minimum=0, maximum=1, default=1, name="auto chord"),
        24: _pd(24, T_U8, U_10MS, minimum=20, maximum=200, default=50,
                name="long press time"),
        25: _pd(25, T_U8, U_10MS, minimum=10, maximum=100, default=30,
                name="double press window"),
        26: _pd(26, T_U8, U_PCT, minimum=1, maximum=50, default=10,
                name="low battery"),
    },
}
# A fan's override timeout defaults to 10 minutes (12.3).
FAN_OVERRIDE_TIMEOUT_S = 600


def param_def(kind, pid):
    if pid < 16:
        return COMMON_PARAMS.get(pid)
    return KIND_PARAMS.get(kind, {}).get(pid)


def parameter_spec(kind, pid):
    """(type, value length, is a list) of a parameter, or None."""
    pd = param_def(kind, pid)
    if pd is None:
        return None
    return (pd.type, pd.value_length, pd.is_list)


def encode_cp_response_fields(kind, fields) -> bytes:
    """A Control Point response from its fields (the vectors' form)."""
    response = b""
    layout = CP_RESPONSES.get(kind, {}).get(fields["request_opcode"])
    if fields["result"] == CP_SUCCESS and layout:
        response = b"".join(le(fields[n], w) for n, w, _s, _o in layout
                            if n in fields)
    elif "response" in fields:
        response = bytes.fromhex(fields["response"])
    elif "slot" in fields:
        response = bytes([fields["slot"]])
    return encode_cp_response(fields["request_opcode"], fields["result"],
                              response)


# --------------------------------------------------------------------------
# Reference vectors (tests/vectors/ecomp): one encoder and one decoder
# --------------------------------------------------------------------------

def _tag_inputs(fields):
    key = bytes.fromhex(fields["k_slot"])
    ks = k_session(key, fields["session_id"], fields["devnum"])
    return ks, int(fields["device_type"], 16)


def encode_vector(kind: int, vec: dict) -> bytes:
    """The bytes a vector's fields encode to, by this module's codecs."""
    fields = vec["fields"]
    if "crypto" in vec:
        what = vec["crypto"]
        if what == "K_open":
            return CRYPTO.cmac(bytes(16), fields["message"].encode("ascii"))
        if what == "K_sess":
            return k_session(bytes.fromhex(fields["k_slot"]),
                             fields["session_id"], fields["devnum"])
        if what == "key id":
            return le(key_id(bytes.fromhex(fields["k_slot"])), 4)
        if what == "B0":
            return b0(fields["direction"], int(fields["device_type"], 16),
                      fields["devnum"], fields["session_id"], fields["slot"],
                      fields["counter"], fields["age"])
        raise ValueError("unknown crypto vector %r" % what)
    if "page" in vec:
        page = vec["page"]
        raw_len = len(vec["hex"]) // 2
        if page == PAGE_COMMAND:
            ks, dt = _tag_inputs(fields)
            return encode_command_burst(
                ks, dt, fields["devnum"], fields["session_id"], fields["slot"],
                fields["max_age_code"], fields["counter"], fields["age"],
                bytes.fromhex(fields["body"]))
        if page == PAGE_STATUS and raw_len == 16:
            ks, dt = _tag_inputs(fields)
            page_bytes = encode_page(kind, fields, page)
            return encode_tagged_page(ks, dt, fields["devnum"],
                                      fields["session_id"], fields["slot"],
                                      fields["counter"], page_bytes)
        if page == PAGE_INPUT:
            ks, dt = _tag_inputs(fields)
            return encode_ri(ks, dt, fields["devnum"], fields["session_id"],
                             fields["slot"], fields["control_id"],
                             fields["action"], fields["press_id"],
                             fields["counter"], fields["age_code"])
        return encode_page(kind, fields, page)
    name = vec["gatt"]
    if name == "Control Point":
        return encode_control_point(kind, fields)
    if name == "Control Point response":
        return encode_cp_response_fields(kind, fields)
    if name == "Equipment Component Status":
        return encode_status(fields)
    if name == "Record Access Control Point":
        return encode_racp(fields)
    if name in ("Strength Attempt Data", "Strength Set Data"):
        return encode_strength_notification(name == "Strength Attempt Data",
                                            fields)
    if name == "Strength Live Data":
        return encode_strength_live(fields)
    return encode_data(name, fields)


def decode_vector(kind: int, vec: dict) -> dict:
    """The fields this module decodes from a vector's bytes (a superset of
    the vector's own fields when the two agree). Tagged forms are verified
    with the vector's key: `tag_ok` says whether the tag checked."""
    raw = bytes.fromhex(vec["hex"])
    fields = vec["fields"]
    if "crypto" in vec:
        return dict(fields)
    if "page" in vec:
        out = decode_page(kind, raw)
        page = vec["page"]
        if page == PAGE_COMMAND:
            ks, dt = _tag_inputs(fields)
            out["tag_ok"] = verify_command_burst(ks, dt, fields["devnum"],
                                                 fields["session_id"], raw)
        elif page == PAGE_STATUS and len(raw) == 16:
            ks, dt = _tag_inputs(fields)
            out["tag_ok"] = verify_tagged_page(
                ks, dt, fields["devnum"], fields["session_id"], out["slot"],
                fields["counter"], raw)
        elif page == PAGE_INPUT:
            ks, dt = _tag_inputs(fields)
            counter = fields["counter"]
            press = fields["press_id"]
            head = ri_head(out["control_id"], out["action"], press, counter,
                           out["age_code"])
            out["tag_ok"] = head + tag(ks, DIR_TO_COMPONENT, dt,
                                       fields["devnum"], fields["session_id"],
                                       fields["slot"], counter,
                                       out["age_code"], head, 4) == raw
        return out
    name = vec["gatt"]
    if name == "Control Point":
        return decode_control_point(kind, raw)
    if name == "Control Point response":
        return decode_cp_response(kind, raw)
    if name == "Equipment Component Status":
        return decode_status(raw)
    if name == "Record Access Control Point":
        return decode_racp(raw)
    if name in ("Strength Attempt Data", "Strength Set Data"):
        return decode_strength_notification(name == "Strength Attempt Data", raw)
    if name == "Strength Live Data":
        return decode_strength_live(raw)
    return decode_data(name, raw)


VECTOR_ALIASES = {"press_id": None, "counter": None, "k_slot": None,
                  "session_id": None, "devnum": None, "device_type": None,
                  "slot": None, "tag": None}


def check_vector(kind: int, vec: dict) -> list:
    """Every disagreement between a vector and this module: the bytes its
    fields encode to, the fields its bytes decode to, and the MTU and
    rounding rules a vector may carry. An empty list means it agrees."""
    errors = []
    raw = bytes.fromhex(vec["hex"])
    try:
        out = encode_vector(kind, vec)
    except (KeyError, ValueError) as error:
        return ["encode: %s" % error]
    if out != raw:
        errors.append("encodes to %s" % out.hex().upper())
    try:
        got = decode_vector(kind, vec)
    except (KeyError, ValueError, IndexError) as error:
        return errors + ["decode: %s" % error]
    if got.get("tag_ok") is False:
        errors.append("tag does not verify")
    tagged = "page" in vec and vec["page"] in (PAGE_COMMAND, PAGE_INPUT) or (
        vec.get("page") == PAGE_STATUS and len(raw) == 16)
    for key, want in vec["fields"].items():
        if tagged and key in VECTOR_ALIASES:
            continue
        if key in ("max_age_code", "age") and vec.get("page") == PAGE_COMMAND:
            pass
        if key == "body" and vec.get("page") == PAGE_COMMAND:
            if got.get("body") != want:
                errors.append("decodes body %r, vector %r" % (got.get("body"), want))
            continue
        if key == "value_length" and "value_length" not in got:
            continue
        if got.get(key) != want:
            errors.append("decodes %s = %r, vector %r" % (key, got.get(key), want))
    if "gatt" in vec and vec["gatt"] not in ("Control Point",
                                              "Record Access Control Point"):
        if len(raw) > vec.get("mtu", 23) - 3:
            errors.append("longer than one notification at the MTU")
    spec = vec.get("rounding")
    if spec is not None:
        want = round_up_target(spec["target"], spec.get("steps", 0),
                               spec.get("lowest"))
        if vec["fields"].get("requested") != want:
            errors.append("rounding: target %d gives requested %d, not %r"
                          % (spec["target"], want, vec["fields"].get("requested")))
    if vec.get("page") == 1 and raw[7] != 0xFF:
        errors.append("page 1 byte 7 is not 0xFF")
    return errors


# ==== END OF CODECS ====
