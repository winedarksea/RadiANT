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
   - Section 28 frames: ``encode_pairing_beacon``,
     ``encode_pairing_result``, ``encode_key_frame``, ``encode_root_frame``
     (from the wrapped bytes), ``encode_pairing_frame(page, fields)``,
     ``decode_pairing_frame(data)`` (alias ``decode_pairing_beacon``; it
     selects the frame by page and byte 1: beacon, result, key or root),
     ``pairing_key_set`` / ``key_set_ok`` and ``KeySetAssembler``; page 49
     subpage 3 (``w``, ``generation``, ``key_epoch``, ``message_index``)
     through ``encode_page``. The section 28 keys (``k_p1``, ``bcast_wrap``,
     ``xauth_window_tag``) are in tools/ant_section28.py.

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
- Pairing: ``component.open_window(WINDOW_REMOTE | WINDOW_APP)``, then
  ``component.pair_radiant(k_slot, identity=..., route=ROUTE_WINDOW)`` returns
  the slot or a refusal reason as a negative number. This is the hook the
  section 28 exchange will call once it is settled (see below).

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
Section 28 (pairing on RadiANT, page 1 X_AUTH) lives in
tools/ant_section28.py, so a revision touches one file; this module calls
it through ``Section28Hooks``. A component takes ``section28=`` an
``ant_section28.ComponentSection28(x_auth=False, w=4)``; without one it
gets pairing on and X_AUTH off. The simulator side:

- A window: ``component.open_window(WINDOW_REMOTE)`` puts page 60 in the
  even messages; ``ant_section28.RadiantPairer`` is the controller (feed it
  ``candidate``/``hear``/``next_reply``/``acked``/``request_sent``/
  ``answered``/``tick``); its page 61 frames go to
  ``component.radiant_receive``. The slot is pending until the first
  Request Control on it that verifies, whatever its result.
- X_AUTH: ``ant_section28.XAuthReceiver(k_bcast, generation, w, devnum,
  period_ms, slot_holder=False)`` judges page 1 windows (28.2.7);
  ``component.s28`` holds the root, generation, W, key epoch,
  ``message_index(component)`` and ``flash_ok`` (fail closed).
- Counters: ``component.pair_counts`` (opened, completed, failed_two,
  pending_freed, ignored, rotations).

Other hooks: ``Component.app_route_remote`` (None).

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
POWER_ON_AWAKE_MS = 5 * 60 * 1000.0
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
# STOP and CANCEL meet a motion in flight (owner ruling 2026-12-19, actuator
# section 9): stay where it got to; go back to where it began at once;
# finish it; finish it, then go back.
STOP_KEEP, STOP_RETURN, STOP_FINISH, STOP_FINISH_RETURN = 0, 1, 2, 3
# Page 53's notice for a battery whose reading is lost (owner ruling
# 2026-12-19): severity 0 notice, part 1 battery or supply, failure 3 no
# signal, no maker code. A notice sets no fault bit and refuses nothing.
BATTERY_FAULT_NO_READING = (0, 1, 3, 0xFF)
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
ATT_INVALID_LENGTH = 0x0D          # Invalid Attribute Value Length

# 10.2: the operations whose security level the binding sets one by one.
ACCESS_READ, ACCESS_SUBSCRIBE, ACCESS_WRITE = 0, 1, 2

# 23.2: every link starts at ATT_MTU 23, which holds a 20-byte value. A
# longer value (the tire's 21-byte Data; the binding queues up to
# BLE_VALUE_MAX) goes only to a link whose ATT_MTU holds it, link by link;
# the others read it. One value never splits into two notifications.
BLE_MTU_MIN = 23
BLE_VALUE_MIN = BLE_MTU_MIN - 3
BLE_VALUE_MAX = 24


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
        4: [f("application_lo", 1), f("peak_effort", 2), f("abs_episodes", 3),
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
        return pack(PAGE49[fields["subpage"]], dict({"x_auth": 0}, **fields),
                    first=page)
    if page in (PAGE_PAIRING, PAGE_PAIRING_REPLY):
        return encode_pairing_frame(page, fields)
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
    if page in (PAGE_PAIRING, PAGE_PAIRING_REPLY):
        out.update(decode_pairing_beacon(data))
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
    match, otherwise the first id 0-3 ahead of P: P's own bits mean P, a
    press already accepted whose gesture has ended, so a late *released* is
    no second tap. With no P all three take the bits themselves."""
    if action != ACT_PRESSED and open_press is not None and open_press & 3 == low2:
        return open_press
    p = -1 if newest is None else newest
    first = 1 if action == ACT_PRESSED or newest is None else 0
    for d in range(first, 5):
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
        # The command reason travels as the common model carries it (SH
        # 5.4): the optional trailing parameter, as on every kind's opcode.
        # A primary's *forwarded rider input* (3.6) is that reason.
        OP_GC_SHIFT: [P("request_sequence"), P("n", 1, True), REASON],
        OP_GC_SET_GEAR: [P("gear"), REASON],
        OP_GC_TOGGLE: [P("request_sequence"), REASON],
        OP_GC_RECOVER: [REASON],
        OP_GC_TRIM: [P("request_sequence"), P("n", 1, True), REASON],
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
        if not rest:
            return dict(out, incomplete=True)
        pid = rest[0]
        out["parameter"] = pid
        spec = parameter_spec(kind, pid)
        pos = 1
        if spec and spec[2]:          # a list: the index follows the id
            if len(rest) < 2:
                return dict(out, incomplete=True)
            out["index"] = rest[1]
            pos = 2
        width = spec[1] if spec else len(rest) - pos
        if len(rest) < pos + width:
            out["incomplete"] = True  # a value shorter than its type
        elif spec and any(not radiant or b != 0xFF
                          for b in rest[pos + width:]):
            # longer than its type: more bytes on BLE, or a byte other
            # than the 0xFF padding after the value on RadiANT (15.1)
            out["incomplete"] = True
        out["value"] = from_le(rest[pos:pos + width],
                               signed=bool(spec and spec[0] in TYPE_SIGNED))
        out["value_length"] = width
        return out
    if opcode == OP_GET_PARAMETER:
        if not rest:
            return dict(out, incomplete=True)
        out["parameter"] = rest[0]
        spec = parameter_spec(kind, rest[0])
        if len(rest) > 1 and (spec is None or spec[2]) and not (
                radiant and rest[1] == 0xFF):
            out["index"] = rest[1]
        return out
    if opcode == OP_ADD_CONTROLLER:
        if len(rest) < 2 or len(rest) < (
                18 if rest[1] == TRANSPORT_RADIANT else 41):
            return dict(out, incomplete=True)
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
    for name, width, signed, optional in layout:
        if pos + width > len(rest):
            if not optional:
                out["incomplete"] = True    # a required field is missing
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


def racp_operator_valid(opcode, operator) -> bool:
    """The SIG RACP's operator rule (23.6): Abort takes Null; a report
    takes all, less or equal, greater or equal, within range, first or
    last (1-6). Anything else, RFU values included, is Invalid Operator."""
    if opcode == RACP_ABORT:
        return operator == RACP_OP_NULL
    return RACP_OP_ALL <= operator <= RACP_OP_LAST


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
    if "extension" in fields and used + 1 + len(
            bytes.fromhex(fields["extension"])) > room:
        notes.append([])        # the whole extension, last, on its own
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
        18: _pd(18, T_U8, U_10MS, minimum=25, maximum=100, default=25,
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
        # from the keep-alive interval (declaration 17 byte 4, 100 ms)
        20: _pd(20, T_U8, U_10MS, minimum=10, maximum=100, default=20,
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
# Section 28: pairing on RadiANT (pages 60 and 61) and page 1 X_AUTH
# --------------------------------------------------------------------------

PAGE_PAIRING = 60
PAGE_PAIRING_REPLY = 61
PAIR_KEY_FRAMES = 6
PAIR_BEACON_COUNT = 1 + PAIR_KEY_FRAMES      # frame 0, then the key set
PAIR_ROOT_FRAMES = 5                          # 4 wrapped, then G and W
PAIR_ROOT_SET = 6 * PAIR_ROOT_FRAMES           # 30 bytes (28.2.4)
PAIR_PARTIAL_DROP_MS = 2000.0                  # a partial page 61 set
# Result status (28.1.6): 0 accepted (the slot is pending key confirmation),
# 1 failed (two senders), 2 table full, 3 window ended with a set incomplete
PAIR_ACCEPTED, PAIR_FAILED, PAIR_TABLE_FULL, PAIR_INCOMPLETE = 0, 1, 2, 3
PAIR_PENDING_MS = 10000.0          # a pending slot unconfirmed is freed
PAIR_KEYS_WAIT_MS = 20000.0        # controller: six key frames after frame 0
PAIR_ANSWER_WAIT_MS = 9500.0       # controller: Request Control answered
PAIR_WINDOW_MS = 60000.0
PAIR_CANDIDATE_WAIT_MS = 2500.0    # no page 60 of a window from a candidate
PAIR_CANDIDATE_MAX_MS = 10000.0    # a candidate that never shows frame 0
PAIR_COLLECT_MS = 1000.0
PAIR_RESULT_MS = 3000.0
PAIR_READY_MS = 30000.0
PAIR_RESULT_WAIT_MS = 5000.0
PAIR_FRAME_RETRIES = 8
PAIR_ROOT_PASSES = 3
PAIR_FRAME_ORDER = (0, 1, 2, 3, 0, 4, 5, 6)   # page 60 frames, 28.1.1
XAUTH_W_DEFAULT = 4
STALE_MESSAGES = 4   # a stale-session window without X_AUTH (14.1 check 3)

PAGE60_BEACON = [k(1, 0, 8, 0x06), f("kind", 2), f("window", 3, 0, 2),
                 f("has_ble", 3, 2, 1), f("x_auth", 3, 3, 1), k(3, 4, 4, 0),
                 f("position", 4, 0, 16), f("room", 6), f("remaining_s", 7)]
PAGE60_RESULT = [k(1, 0, 8, 0x00), f("status", 2), f("slot", 3),
                 f("key_id", 4, 0, 32)]
PAGE49[3] = [k(1, 0, 8, 3), f("generation", 2), f("key_epoch", 3, 0, 16),
             f("message_index", 5, 0, 24)]
# Section 28.2.1: page 49 subpage 1 byte 2 bit 7 declares page 1 X_AUTH.
PAGE49[1] = [f("x_auth", 2, 7, 1) if isinstance(item, K) and item.byte == 2
             and item.bit == 7 else item for item in PAGE49[1]]
OPTIONAL_FIELDS = {"x_auth"}       # absent means 0 (vectors before 28)


def pairing_key_set(pubkey: bytes) -> bytes:
    """The 36-byte set: the X25519 public key, then CMAC(0^128, key)[0:4]."""
    pubkey = bytes(pubkey)
    return pubkey + CRYPTO.cmac(bytes(16), pubkey)[:4]


def key_set_ok(data: bytes) -> bool:
    return len(data) == 36 and pairing_key_set(data[:32]) == bytes(data)


def encode_pairing_beacon(fields) -> bytes:
    """Page 60 frame 0, the window (28.1.3)."""
    f2 = dict(fields)
    f2.setdefault("x_auth", 0)
    return pack(PAGE60_BEACON, f2, first=PAGE_PAIRING)


def encode_pairing_result(status, slot=0xFF, key=0xFFFFFFFF) -> bytes:
    """Page 60, the result frame (28.1.6)."""
    return pack(PAGE60_RESULT, {"status": status, "slot": slot,
                                "key_id": key}, first=PAGE_PAIRING)


def encode_key_frame(page, index, pubkey) -> bytes:
    """A key frame: page 60 index 1-6 (count 7), page 61 index 0-5 (count 6)."""
    data = pairing_key_set(pubkey)
    if page == PAGE_PAIRING:
        if not 1 <= index <= PAIR_KEY_FRAMES:
            raise ValueError("a page 60 key frame is index 1-6")
        chunk, count = index - 1, PAIR_BEACON_COUNT
    else:
        if not 0 <= index < PAIR_KEY_FRAMES:
            raise ValueError("a page 61 key frame is index 0-5")
        chunk, count = index, PAIR_KEY_FRAMES
    return bytes([page, index << 4 | (count - 1)]) + data[6 * chunk:6 * chunk + 6]


def encode_root_frame(index, root_set) -> bytes:
    """A root set frame: page 60, byte 1 (index << 4) | 4, bytes 2-7 the
    30-byte set's bytes 6 x index to 6 x index + 5 (28.2.4)."""
    if not 0 <= index < PAIR_ROOT_FRAMES:
        raise ValueError("a root frame is index 0-4")
    return bytes([PAGE_PAIRING, index << 4 | (PAIR_ROOT_FRAMES - 1)]) + bytes(
        root_set[6 * index:6 * index + 6])


def decode_pairing_beacon(data) -> dict:
    """Any page 60 or 61 frame: `frame` is beacon, result, key or root."""
    data = bytes(data)
    page, b1 = data[0], data[1]
    out = {"page_number": page}
    index, count = b1 >> 4, (b1 & 0x0F) + 1
    if page == PAGE_PAIRING and b1 == 0x06:
        out["frame"] = "beacon"
        out.update(unpack(PAGE60_BEACON, data))
    elif page == PAGE_PAIRING and b1 == 0x00:
        out["frame"] = "result"
        out.update(unpack(PAGE60_RESULT, data))
    # Key and root frames only with an index their set has (28.1.4-28.2.4).
    elif page == PAGE_PAIRING and count == PAIR_BEACON_COUNT and \
            1 <= index <= PAIR_KEY_FRAMES:
        out.update(frame="key", index=index, chunk=data[2:8].hex().upper())
    elif page == PAGE_PAIRING and count == PAIR_ROOT_FRAMES and \
            index < PAIR_ROOT_FRAMES:
        out.update(frame="root", index=index, chunk=data[2:8].hex().upper())
    elif page == PAGE_PAIRING_REPLY and count == PAIR_KEY_FRAMES and \
            index < PAIR_KEY_FRAMES:
        out.update(frame="key", index=index, chunk=data[2:8].hex().upper())
    else:
        out["frame"] = None
    return out


decode_pairing_frame = decode_pairing_beacon


class KeySetAssembler:
    """Collects the six chunks of a 36-byte key set (indexed, idempotent)."""

    def __init__(self, page):
        self.page = page
        self.chunks = {}

    def feed(self, data):
        frame = decode_pairing_beacon(data)
        if frame["frame"] != "key" or frame["page_number"] != self.page:
            return None
        i = frame["index"] - (1 if self.page == PAGE_PAIRING else 0)
        self.chunks[i] = bytes.fromhex(frame["chunk"])
        if len(self.chunks) == PAIR_KEY_FRAMES:
            data = b"".join(self.chunks[j] for j in range(PAIR_KEY_FRAMES))
            return data[:32] if key_set_ok(data) else False
        return None


def encode_pairing_frame(page, fields) -> bytes:
    """A page 60 or 61 frame from fields: `frame` beacon, result, key
    (index, pubkey) or root (index, and `wrapped` hex or the fields of
    the broadcast root wrap, section 28.2.4)."""
    frame = fields.get("frame")
    if frame == "beacon":
        return encode_pairing_beacon(fields)
    if frame == "result":
        return encode_pairing_result(fields["status"], fields["slot"],
                                     fields["key_id"])
    if frame == "key":
        return encode_key_frame(page, fields["index"],
                                bytes.fromhex(fields["pubkey"]))
    if frame == "root":
        if "wrapped" in fields:
            wrapped = bytes.fromhex(fields["wrapped"])
        else:
            wrapped = section28().bcast_wrap_fields(fields)
        return encode_root_frame(fields["index"], wrapped)
    raise ValueError("no pairing frame %r" % frame)


def section28():
    """tools/ant_section28.py: the section 28 keys, the pairing window and
    the page 1 X_AUTH logic, kept in one module so a revision touches one
    file. Loaded on first use (it imports this module)."""
    name = "ant_section28"
    if name not in sys.modules:
        spec = importlib.util.spec_from_file_location(
            name, _HERE / "ant_section28.py")
        module = importlib.util.module_from_spec(spec)
        module._AC = sys.modules[__name__]
        sys.modules[name] = module
        spec.loader.exec_module(module)
    return sys.modules[name]


class Section28Hooks:
    """The interface between a component and section 28. The frame codecs
    (pages 60 and 61, page 49 subpage 3) are above; the window's state
    machine and page 1 X_AUTH are tools/ant_section28.py's
    ComponentSection28, which implements these. This base class is
    section 28 switched off: no page 60, page 1 byte 7 0xFF, no subpage 3,
    page 61 frames counted and dropped."""

    def window_opened(self, component):
        """A pairing window opened (the RadiANT side may start beaconing)."""

    def window_closed(self, component):
        """The window closed, timed out or a controller joined."""

    def pick(self, component, n):
        """Page bytes to send as message n instead of the rotation, or None."""
        return None

    def receive(self, component, data):
        """A page 61 frame from a reply slot."""
        component.pair_counts["ignored"] += 1

    def tick(self, component):
        """Called from Component.tick() (timers of the window)."""

    def keeps_awake(self, component):
        """True while the window keeps the component off the standby grid."""
        return False

    def x_auth_declared(self, component):
        """Page 49 subpage 1 byte 2 bit 7 (and the beacon's x_auth bit)."""
        return False

    def page1_byte7(self, component, page):
        """Page 1 byte 7 for this message (0xFF when X_AUTH is off)."""
        return 0xFF

    def subpage3(self, component):
        """Page 49 subpage 3 fields {"w", "message_index"}, or None to leave
        subpage 3 out of the discovery cycle."""
        return None

    def note_sent(self, component, page):
        """Every page the component sent (for window bookkeeping)."""

    def routine_allowed(self, component, n):
        """False sends page 1 where a routine page would go (28.1.1: routine
        pages pause while page 60 is on; 28.2.6: whole windows)."""
        return True

    def confirm(self, component, slot):
        """A pending slot's first verified Request Control (28.1.6)."""
        slot.pending = False

    def request_control_accepted(self, component, slot, proc):
        """A RadiANT slot's Request Control was accepted (the root set
        answers it, 28.2.4)."""

    def may_remove(self, component, slot, cause):
        """False when the removal cannot be recorded (28.2.5)."""
        return True

    def slot_removed(self, component, slot, cause):
        """A slot was freed (28.2.5)."""

    def frozen_page1(self, component, page):
        """Page 1 as sent: every copy in one period the same (28.2.2)."""
        return page

    def page1_sent(self, component):
        """True when this message period has its (frozen) page 1."""
        return False

    def stale_window_index(self, component):
        """(message index, W) when stale-session windows align to page 1's
        X_AUTH windows (28.2.6), or None: any 4 consecutive messages."""
        return None

    def power_lost(self, component):
        """RAM is gone: the window, its key pair and the root sets with it."""

    def stale_answer_allowed(self, component):
        """Whether a stale-session answer may take a window now: at most
        one window in any 4W messages, W = 4 without X_AUTH (14.1)."""
        m, last = component.msg_index, component._last_stale_msg
        if last is not None and m - last < 4 * 4:
            return False
        component._last_stale_msg = m
        return True

    def session_started(self, component):
        """A new session id was drawn (the key epoch advances, 28.2.4)."""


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
        if what == "K_slot":
            return k_slot_from_dh(bytes.fromhex(fields["shared"]),
                                  bytes.fromhex(fields["pub_a"]),
                                  bytes.fromhex(fields["pub_b"]))
        if what == "K_p1":
            s28 = section28()
            if fields.get("kdf_block") and fields["kdf_block"] != \
                    CRYPTO.kdf_block("pg1", fields["key_epoch"],
                                     fields["base_devnum"]).hex().upper():
                raise ValueError("kdf_block does not match")
            return s28.k_p1(bytes.fromhex(fields["k_bcast"]),
                            fields["key_epoch"], fields["base_devnum"])
        if what == "broadcast root wrap":
            return section28().bcast_wrap_fields(fields)
        if what == "X_AUTH window tag, component":
            s28 = section28()
            key = s28.k_p1(bytes.fromhex(fields["k_bcast"]),
                           fields["key_epoch"], fields["base_devnum"])
            pages = [bytes.fromhex(x) for x in fields["pages"]]
            s28.check_byte7_chain(key, fields, pages)
            return s28.xauth_window_tag(key, fields["devnum"],
                                        fields["window_start"], pages)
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
    pairing = vec.get("page") in (PAGE_PAIRING, PAGE_PAIRING_REPLY)
    if pairing and got.get("frame") == "result" and "k_slot" in vec["fields"]:
        if key_id(bytes.fromhex(vec["fields"]["k_slot"])) != got["key_id"]:
            errors.append("key_id is not the key id of k_slot")
    for key, want in vec["fields"].items():
        if tagged and key in VECTOR_ALIASES:
            continue
        if pairing and key in ("pubkey", "k_slot", "wrapped", "generation",
                               "base_devnum", "k_bcast", "w", "session_id",
                               "counter"):
            continue
        if pairing and got.get("frame") == "root" and key == "slot":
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


# ==========================================================================
# State machines (actuator Part 2 and 3; each kind's document)
# ==========================================================================
#
# Everything below is driven by an injected clock and draws its random
# values (the session id) from a seeded random.Random, so a run is
# deterministic. A component never sleeps: the caller moves the clock and
# calls tick() (or advance()).

class FakeClock:
    """Milliseconds, as a float. advance() moves it; nothing else does."""

    def __init__(self, start_ms=0.0):
        self.now = float(start_ms)

    def advance(self, ms):
        self.now += ms
        return self.now


TraceRecord = collections.namedtuple("TraceRecord", "t radio direction what data")
RadiantTx = collections.namedtuple("RadiantTx", "packets page tagged_to")
BleTx = collections.namedtuple("BleTx", "conn char value")

LOCAL = 0xFE           # the component's own controls (events, page 52)
COMPONENT = 0xFF       # the component itself
CONFIG_QUIET_MS = 30000          # section 8 rule 5
TEACH_TIMEOUT_MS = 30000         # section 16.6 step 5
WINDOW_MS = 60000.0              # pairing window (28.1.6, guideline 5.5)
RATE_CAP = 200                   # verifications a second (10.1)
RESULTS_KEPT = 4                 # section 6
GESTURE_INTERVALS = 3            # section 9: a momentary ends after 3

# Precedence ranks (section 8): the rider remote (and the component's own
# controls, and a forwarded rider input from the primary) outrank every
# other controller; automation ranks lowest.
RANK_AUTOMATION, RANK_CONTROLLER, RANK_RIDER = 0, 1, 2
# Source of the current gear (shifting 5.2, page 2 byte 7)
GS_NONE, GS_LEVER, GS_COMMAND, GS_PRIMARY, GS_AUTOMATION, GS_LOCAL = range(6)

# The permission table (section 8). NOT_RIDING: refused unless stationary
# (blocked: not stationary); IN_SERVICE: refused outside service mode
# (blocked: mode); PUBLIC: public queries only.
YES, NO, NOT_RIDING, IN_SERVICE, PUBLIC = "yes", "no", "not riding", \
    "in service", "public"
_RIDER_ROW = {CLS_MOTION: YES, CLS_MODE: YES, CLS_CONFIG: NO,
              CLS_SERVICE: NO, CLS_CONTROLLERS: NO, CLS_QUERY: YES}
PERMISSIONS = {
    ROLE_RIDER: _RIDER_ROW,
    ROLE_COORDINATOR: _RIDER_ROW,
    ROLE_HEAD_UNIT: dict(_RIDER_ROW, **{CLS_CONFIG: NOT_RIDING}),
    ROLE_CONFIG_APP: {CLS_MOTION: NOT_RIDING, CLS_MODE: YES,
                      CLS_CONFIG: NOT_RIDING, CLS_SERVICE: NO,
                      CLS_CONTROLLERS: YES, CLS_QUERY: YES},
    ROLE_SERVICE: {CLS_MOTION: IN_SERVICE, CLS_MODE: YES, CLS_CONFIG: YES,
                   CLS_SERVICE: YES, CLS_CONTROLLERS: YES, CLS_QUERY: YES},
    ROLE_OBSERVER: {CLS_MOTION: NO, CLS_MODE: NO, CLS_CONFIG: NO,
                    CLS_SERVICE: NO, CLS_CONTROLLERS: NO, CLS_QUERY: PUBLIC},
}


def permission(role, cls):
    """The section 8 entry for a role and a class. Input ranks as Motion."""
    if cls == CLS_INPUT:
        cls = CLS_MOTION
    return PERMISSIONS.get(role, PERMISSIONS[ROLE_OBSERVER]).get(cls, NO)


def cp_result(state, reason, opcode_unknown=False):
    """The Control Point result code of a first result (section 15.3)."""
    if state in (ACCEPTED, PENDING, EXECUTING, COMPLETED):
        return CP_SUCCESS
    if state == REJECTED:
        if reason == R_NOT_SUPPORTED and opcode_unknown:
            return CP_NOT_SUPPORTED
        if reason in (R_STALE_SESSION, R_NOT_CONFIGURED, R_CONTROLLERS_FULL):
            return CP_FAILED
        if reason in (R_NOT_PERMITTED, R_CONFIG_HELD):
            return CP_NOT_PERMITTED
        return CP_INVALID_PARAMETER
    return CP_FAILED


@dataclasses.dataclass
class Procedure:
    """One command and everything that happens to it (section 6)."""
    slot: int
    number: int                  # page 33 bytes 2-3
    opcode: int
    cls: str
    transport: int
    fields: dict
    counter: int = None          # RadiANT: the full counter
    seq: int = None              # BLE: the request sequence, if relative
    conn: object = None          # BLE: the connection
    state: int = ACCEPTED
    reason: int = R_NONE
    progress: int = 0xFF
    remaining: int = 0xFF
    reason_class: int = CR_NONE
    arrived: float = 0.0
    age0_ms: float = 0.0
    max_age_ms: float = 1000.0
    rank: int = RANK_CONTROLLER
    opcode_unknown: bool = False
    response: bytes = b""
    reported: bool = False
    executed: bool = False
    # a STOP, CANCEL or mapped stop that did not end anything: it sets no
    # target_rank and starts no override (8)
    ended_nothing: bool = False
    data: dict = dataclasses.field(default_factory=dict)

    @property
    def terminal(self):
        return self.state in TERMINAL

    def age(self, now):
        return self.age0_ms + (now - self.arrived)


class Slot:
    """One row of the controller table (10.3)."""

    def __init__(self, index, role, transport, route, k_slot=None,
                 address=None, identity=None):
        self.index = index
        self.role = role
        self.transport = transport
        self.route = route
        self.k_slot = bytes(k_slot) if k_slot is not None else None
        self.address = address
        self.identity = identity
        self.key_id = key_id(self.k_slot) if self.k_slot else None
        self.k_sess = None
        self.last_used = 0.0
        self.description = {}
        self.desc_revision = None
        self.desc_held = False
        self.battery = 0xFF
        self.battery_status = 0xFF
        self.pending = False             # 28.1.6: Request Control only
        self.heard = False      # since paired, in a role that rides (9)
        self.root_gen = None             # 28.2.4: generation of root sent
        self.reset_session()

    def reset_session(self):
        self.session_active = False
        self.last_counter = None
        self.results = collections.OrderedDict()
        self.ble_seqs = collections.OrderedDict()
        self.failed_tags = 0
        self.newest_press = {}           # control -> P (16.2)
        self.undecided = set()           # controls whose P ended unacted
        self.last_heard = None

    def remember(self, key, proc, table=None):
        table = self.results if table is None else table
        table[key] = proc
        while len(table) > RESULTS_KEPT:
            table.popitem(last=False)

    @property
    def side(self):
        head = self.description.get(0)
        return head[2] & 3 if head else 0

    def control_function(self, control):
        """The function the description gave for a control (16.4)."""
        for rec in range(1, 7):
            data = self.description.get(rec)
            if not data:
                continue
            for i in (1, 3, 5):
                if data[i] == control and data[i] != 0xFF:
                    return data[i + 1]
        return FN_UNASSIGNED

    def row_id(self):
        if self.transport == TRANSPORT_RADIANT:
            return self.key_id & 0xFFFF
        return from_le(bytes.fromhex(self.address)[:2]) if self.address else 0


class BleConn:
    """A BLE link to the component, as the model sees it."""

    def __init__(self, handle, address, bonded, encrypted, level, mtu):
        self.handle = handle
        self.address = address
        self.bonded = bonded
        self.encrypted = encrypted
        self.level = level
        self.mtu = mtu
        self.subscribed = {CHAR_CONTROL_POINT, CHAR_STATUS, CHAR_EVENT,
                           CHAR_RACP}
        self.connected = True


class Gesture:
    """One press of one control of one slot (shifting 3.4)."""

    def __init__(self, slot, control, press_id, function, now, proc):
        self.slot = slot
        self.control = control
        self.press_id = press_id
        self.function = function
        self.pressed = now
        self.last_msg = now
        self.helds = []            # arrival times of unspent *held* messages
        self.steps = 0             # steps this press made (hold-repeat)
        self.last_step = None
        self.proc = proc
        self.entry = None          # the press entry acting on it
        self.waiting = None        # the pattern being decided, or None
        self.decided = False
        self.released = None
        self.chord_used = False
        self.void = False          # a stop or a gate came: never run it late
        self.held_fresh = False    # last_msg is a *held* of age 0
        self.momentary = None      # the momentary procedure it keeps alive
        self.modifier = False      # an adjust modifier is held


def _bit_set(opcodes, base):
    return sum(1 << (op - base) for op in opcodes if base <= op < base + 16)


class Component:
    """A component of one kind with both radios.

    Configuration (keyword arguments of make_component, all optional):
    devnum, seed, table_size, policy, open_role, has_ble, has_radiant,
    ble_level4, comm_loss, comm_loss_t_s, features, activity_gated,
    retains_ram, room ({role: count}), resume_after_override, battery
    (% or None for mains), low_battery, critical_battery (owner ruling 43:
    the level below which the battery is critical, likely to fail the
    action; the manufacturer's, owner ruling 45: None, the default, is half
    of low, so 5 % with the default low of 10, and follows low when it
    changes; an explicit value is clamped below low, critical_threshold),
    position (the position declaration's value, advertised)."""

    kind = KIND_COMMON
    data_name = None
    has_lock = False
    modes = (MODE_MANUAL,)
    activity_gated = True
    motion_ops = ()          # the motion verbs this kind takes
    kind_ops = {}            # kind opcode -> class
    relative_ops = (OP_STEP, OP_TOGGLE, OP_INPUT)
    teach_list = ()          # [(name, action, value)]
    latency = (LATENCY_C, LATENCY_C)
    # True: the communication-loss rule waits for the first controller heard
    # since power-up, and runs also once the last one is removed; False: T
    # runs from power-up, while one is paired that was heard before
    comm_loss_once_heard = False

    # True: mode 1 is no automation. It serves the setpoint that commands set
    # (a tire's Maintain), so a rider's command does not end it (owner ruling
    # 2026-12-27).
    auto_keeps_setpoint = False

    def __init__(self, clock=None, devnum=0x1234, seed=1, table_size=8,
                 policy=POLICY_WINDOWED, open_role=ROLE_NONE, has_ble=True,
                 has_radiant=True, ble_level4=False, comm_loss=COMM_HOLD,
                 comm_loss_t_s=30, features=None, activity_gated=None,
                 retains_ram=True, room=None, resume_after_override=False,
                 battery=80, low_battery=10, critical_battery=None,
                 position=0,
                 section28=None,
                 **kind_config):
        self.clock = clock or FakeClock()
        self.devnum = devnum
        self.device_type = DEVICE_TYPES.get(self.kind, 0)
        self.rng = random.Random(seed)
        self.table_size = table_size
        self.policy = policy
        self.open_role = open_role
        self.has_ble = has_ble
        self.has_radiant = has_radiant
        self.ble_level4 = ble_level4
        self.retains_ram = retains_ram
        self.room = dict(room or {})
        self.resume_after_override = resume_after_override
        self.battery = battery
        self.battery_unknown = False    # a battery whose reading is lost
        self.low_battery = low_battery
        self.critical_battery = critical_battery
        # the battery level the component last acted on (owner ruling 43):
        # 0 neither low nor critical, 1 low, 2 critical
        self.battery_acted = 0
        self.position_decl = position
        self.s28 = section28 if section28 is not None else \
            globals()["section28"]().ComponentSection28()
        self.pair_counts = {"ignored": 0}
        if activity_gated is not None:
            self.activity_gated = activity_gated
        self.features = self.default_features() if features is None else features
        self.kind_config = kind_config
        # NVM: the table, the persisting parameters, the lock, the input map
        self.slots = [None] * table_size
        self.params = {}
        self._load_param_defaults()
        self.params[P_COMM_LOSS_BEHAVIOUR] = comm_loss
        self.params[P_COMM_LOSS_T] = comm_loss_t_s
        self.params[P_PAIRING_POLICY] = policy
        self.input_map = [None] * COMMON_PARAMS[P_INPUT_MAP].list_length
        self.locked = False
        self.config_rev = 0
        self.state_rev = 0
        # Recording
        self.trace = []
        self.ble_out = []
        self.app_route_remote = None
        # Radio state
        self.conns = {}
        self._next_conn = 1
        self.ble_proc_id = 0
        self.msg_index = 0
        self.slot_index = 0
        self.held_page = None
        self.held_left = 0
        self.held_frame = None
        self.held_m = None
        self.sent_page1 = None
        self.awake_until = self.now + self.power_on_awake_ms()
        self.asleep = False
        self.window = WINDOW_CLOSED
        self.window_until = None
        self.events_total = 0
        self.failed_total = 0
        self.rate_capped = 0
        self._verify_times = collections.deque()
        self.mode = MODE_MANUAL
        self.mode_before_setup = None
        self.decision_reason = DR_NONE
        self.faults = []
        self.at_fallback = False        # page 1's bit
        # the kind's fallbacks that wait for teach to end (16.6)
        self.fallback_waits = set()
        # the communication-loss rule has run: not again until a controller
        # whose role may command motion is heard (owner ruling 83)
        self.comm_loss_acted = self.comm_loss_once_heard
        self.activity_source = None     # None: no fresh source
        self.stationary_until = None
        self.config_holder = None
        self.override = None            # {"slot", "since", "auto_before"}
        self.last_proc = None
        self.motion = None              # the motion procedure in progress
        self.gestures = {}              # (slot, control) -> Gesture
        self.teach = None
        self.last_rider_heard = self.clock.now
        self._session_block = None
        self._new_session(0)

    # ------------------------------------------------------------------
    # Hooks and helpers
    # ------------------------------------------------------------------

    @property
    def now(self):
        return self.clock.now

    def default_features(self):
        return FB_PARAMETERS | FB_HISTORY

    def _load_param_defaults(self):
        for table in (COMMON_PARAMS, KIND_PARAMS.get(self.kind, {})):
            for pid, pd in table.items():
                if not pd.is_list:
                    self.params[pid] = pd.default
        if self.kind == KIND_FAN:
            self.params[P_OVERRIDE_TIMEOUT] = FAN_OVERRIDE_TIMEOUT_S

    def param(self, pid):
        return self.params.get(pid)

    def _trace(self, radio, direction, what, data):
        self.trace.append(TraceRecord(self.now, radio, direction, what,
                                      bytes(data)))

    def command_set(self):
        """The opcodes this component takes (page 49 subpage 2)."""
        ops = {OP_REQUEST_CONTROL, OP_RELEASE_CONTROL, OP_DESCRIBE, OP_QUERY,
               OP_GET_DESCRIPTOR, OP_GET_PARAMETER, OP_SET_PARAMETER,
               OP_REMOVE_CONTROLLER, OP_SET_ROLE, OP_OPEN_WINDOW,
               OP_CLEAR_FAULT}
        if self.has_ble:
            ops.add(OP_ADD_CONTROLLER)
        if self.motion_ops:
            ops |= {OP_STOP, OP_CANCEL, OP_INPUT, OP_TEACH} | set(self.motion_ops)
        if len(self.modes) > 1:
            ops.add(OP_SET_MODE)
        if self.has_lock:
            ops |= {OP_LOCK, OP_UNLOCK}
        ops |= set(self.kind_ops)
        return ops

    def op_class(self, opcode, fields):
        if opcode == OP_SET_PARAMETER:
            pd = param_def(self.kind, fields.get("parameter", 0))
            return SETCLS_TO_CLASS[pd.set_class] if pd else CLS_CONFIG
        if 0x10 <= opcode <= 0x1F:
            return self.kind_ops.get(opcode, CLS_MOTION)
        return COMMON_CLASSES.get(opcode, CLS_QUERY)

    # ------------------------------------------------------------------
    # Sessions, sleep and power (section 6)
    # ------------------------------------------------------------------

    def _new_session(self, cause):
        self.session_id = self.rng.getrandbits(32)
        self.session_t0 = self.now
        self.wake493 = True
        self.event_number = 0
        self.event_ring = collections.deque(maxlen=EVENT_RING)
        self.tagged_q = collections.deque()
        self.public_q = collections.deque()
        self.status_q = collections.deque()
        self.event_q = collections.deque()
        self._stale = None
        self.wake48 = True
        self.failed_total = 0
        self.rate_capped = 0
        for slot in self.slots:
            if slot is not None:
                slot.reset_session()
                if slot.k_slot:
                    slot.k_sess = k_session(slot.k_slot, self.session_id,
                                            self.devnum)
        self.gestures = {}
        if self.teach is not None:
            self._teach_end(written=False)
        self.config_holder = None
        self._on_new_session()
        self.s28.session_started(self)
        self.log_event(EV_SESSION_STARTED, [cause])

    def _on_new_session(self):
        pass

    def sleep(self):
        """Low-power sleep: the session and the counters stay in retained
        RAM (owner ruling 2026-12-14)."""
        self.asleep = True
        self._session_block = (self.session_id, True)

    def wake(self, retained=None):
        """Wake from sleep. `retained` False (or a component that cannot
        retain RAM) draws a new session id, cause 3."""
        self.asleep = False
        if retained is None:
            retained = self.retains_ram
        self.wake493 = True
        if not retained:
            self._drop_procedures()
            self._new_session(3)
        self.wake48 = True
        self._keep_awake()

    def power_loss(self, cause=0):
        """Power loss (0), a battery swap (1) or a fault reset (2): RAM is
        gone, NVM (the table, persisting parameters, the lock) stays."""
        self._drop_procedures()
        if self.window != WINDOW_CLOSED:
            self.window = WINDOW_CLOSED     # a window is RAM: it ends unseen
            self.window_until = None
        self.s28.power_lost(self)
        self.awake_until = self.now + self.power_on_awake_ms()
        self.mode = MODE_MANUAL
        self.override = None
        self.at_fallback = False
        self.fallback_waits = set()
        self.comm_loss_acted = self.comm_loss_once_heard
        self.battery_acted = 0      # RAM: a low level read again acts again
        for pid, pd in list(COMMON_PARAMS.items()) + list(
                KIND_PARAMS.get(self.kind, {}).items()):
            if not pd.persists and not pd.is_list:
                self.params[pid] = pd.default
        self._on_power_loss()
        self._new_session(cause)

    def _on_power_loss(self):
        pass

    def _drop_procedures(self):
        self.motion = None
        self.last_proc = None

    def _keep_awake(self):
        self.awake_until = self.now + self.awake_ms()

    def awake_ms(self):
        return 30 * 60 * 1000.0

    def power_on_awake_ms(self):
        """Awake from power-on when nothing wakes it (radiant-shifting.md 5.1)."""
        return POWER_ON_AWAKE_MS

    # ------------------------------------------------------------------
    # Activity state (12.9)
    # ------------------------------------------------------------------

    @property
    def activity(self):
        if not self.activity_gated:
            return STATIONARY
        if self.activity_source is True:
            return ACTIVE
        if self.stationary_until is not None and self.now < self.stationary_until:
            return STATIONARY
        if self.activity_source is False:
            return STATIONARY
        return UNKNOWN

    def set_sensor(self, active):
        """An activity source: True active, False stationary, None no fresh
        source. *Active* ends a confirmation hold."""
        self.activity_source = active
        if active:
            self.stationary_until = None
            self._keep_awake()

    def confirm_stationary(self):
        """The confirmation action at the component (12.9)."""
        self.stationary_until = self.now + 1000.0 * self.param(P_STATIONARY_HOLD)
        self._keep_awake()

    # ------------------------------------------------------------------
    # Events (section 17) and faults (12.17)
    # ------------------------------------------------------------------

    def log_event(self, code, data=()):
        data = bytes(list(data) + [0xFF] * (4 - len(data)))[:4]
        number = self.event_number
        self.event_number = (self.event_number + 1) & 0xFFFF
        page = encode_page(0, {"event": number, "code": code,
                               "data": data.hex()}, page=PAGE_EVENT)
        self.event_ring.append(page)
        self.event_q.append([page, 2])
        self.events_total += 1
        self._notify(None, CHAR_EVENT, encode_event_char(page))
        return number

    def raise_fault(self, severity=1, part=0, failure=0, maker_code=0xFF,
                    degraded=True):
        """Add a present fault (page 53 record type 0); severity 0 is a
        notice and does not set the fault bit."""
        rec = (severity, part, failure, maker_code)
        if rec in self.faults:
            return
        self._void_undecided()
        self.faults.append(rec)
        self.faults.sort(key=lambda r: -r[0])
        self.log_event(EV_FAULT_RAISED, rec)
        if severity and degraded and self.mode != MODE_DEGRADED:
            self._set_mode(MODE_DEGRADED, COMPONENT, CR_NONE)
        self._status_record(ST_FAULTS)
        self._on_fault(rec)
        if severity and degraded:
            self._end_motion_for(R_FAULT)

    def _on_fault(self, rec):
        pass

    def clear_faults(self):
        for rec in list(self.faults):
            self.log_event(EV_FAULT_CLEARED, rec)
        self.faults = []
        if self.mode == MODE_DEGRADED:
            self._set_mode(MODE_MANUAL, COMPONENT, CR_NONE)
        self._status_record(ST_FAULTS)

    def clear_fault(self, rec):
        """One present fault goes (the component's own recovery, 2.14);
        the others stay in their order."""
        rec = tuple(rec)
        if rec not in self.faults:
            return False
        self.faults.remove(rec)
        self.log_event(EV_FAULT_CLEARED, rec)
        if self.mode == MODE_DEGRADED and not self.fault_bit:
            self._set_mode(MODE_MANUAL, COMPONENT, CR_NONE)
        self._status_record(ST_FAULTS)
        return True

    @property
    def fault_bit(self):
        return any(r[0] for r in self.faults)

    # ------------------------------------------------------------------
    # The controller table and pairing (10.2, 10.3, 12.20)
    # ------------------------------------------------------------------

    def open_window(self, window=WINDOW_REMOTE, slot=LOCAL):
        """Open a pairing window (the local action, or Open Pairing Window).
        The local action also confirms *stationary*."""
        if window not in (WINDOW_REMOTE, WINDOW_APP):
            raise ValueError("window is 1 remote or 2 app")
        self.window = window
        self.window_until = self.now + WINDOW_MS
        if self.has_radiant:
            self.s28.window_opened(self)
        if slot == LOCAL:
            self.confirm_stationary()
        self._status_record(ST_SESSIONS)

    def _close_window(self):
        self.window = WINDOW_CLOSED
        self.window_until = None
        if self.has_radiant:
            self.s28.window_closed(self)
        self._status_record(ST_SESSIONS)

    def used_slots(self):
        return [s for s in self.slots if s is not None]

    def _find_identity(self, transport, identity):
        for s in self.used_slots():
            if s.transport == transport and identity is not None and \
                    s.identity == identity:
                return s
        return None

    def _room_refuses(self, role, replacing=None):
        """Room kept by role (12.20): refuse a role that would take the
        last of the room kept for others."""
        free = sum(1 for s in self.slots if s is None) + (1 if replacing else 0)
        needed = 0
        for keep_role, count in self.room.items():
            if keep_role == role:
                continue
            have = sum(1 for s in self.used_slots()
                       if s.role == keep_role and s is not replacing)
            needed += max(0, count - have)
        return free - 1 < needed

    def _add_slot(self, role, transport, route, k_slot=None, address=None,
                  identity=None):
        """Create a slot; returns the slot or a refusal reason (int)."""
        if transport == TRANSPORT_BLE:
            # by its address: after record 7 its identity is that value
            same = self._ble_slot(address)
        else:
            same = self._find_identity(transport, identity)
        if route == ROUTE_OPEN:
            open_slots = [s for s in self.used_slots() if s.route == ROUTE_OPEN]
            limit = self.table_size - 2
            if same is None and len(open_slots) >= limit:
                victim = min(open_slots, key=lambda s: s.last_used)
                self._remove_slot(victim.index, cause=0)
        if same is None and (all(s is not None for s in self.slots) or
                             self._room_refuses(role)):
            self.log_event(EV_PAIRING_REFUSED, [role, R_CONTROLLERS_FULL,
                                                transport])
            return R_CONTROLLERS_FULL
        if same is not None:
            index = same.index
            self._remove_slot(index, cause=2)
        else:
            index = self.slots.index(None)
        # the answers that wait are the last holder's, under its key
        kept = [q for q in self.tagged_q if q[0] != index]
        self.tagged_q.clear()
        self.tagged_q.extend(kept)
        slot = Slot(index, role, transport, route, k_slot, address, identity)
        slot.last_used = self.now
        if slot.k_slot:
            slot.k_sess = k_session(slot.k_slot, self.session_id, self.devnum)
        self.slots[index] = slot
        self.state_rev = (self.state_rev + 1) & 0xFF
        self.log_event(EV_CONTROLLER_ADDED, [index, role, transport, route])
        self._status_record(ST_SESSIONS)
        return slot

    def _remove_slot(self, index, cause=0):
        slot = self.slots[index]
        if slot is None:
            return False
        if not self.s28.may_remove(self, slot, cause):
            return False                       # 28.2.5: a failed write
        self.slots[index] = None
        self._removed_keys = {index: slot.k_sess} if slot.k_sess else {}
        for key in [k for k in self.gestures if k[0] == index]:
            del self.gestures[key]
        self.input_map = [e if e is None or e[0] & 0x0F != index else None
                          for e in self.input_map]
        if slot.transport == TRANSPORT_BLE:
            for conn in self.conns.values():
                if conn.address == slot.address:
                    conn.bonded = False
        self.state_rev = (self.state_rev + 1) & 0xFF
        self.log_event(EV_CONTROLLER_REMOVED, [index, slot.role, cause])
        self._status_record(ST_SESSIONS)
        self.s28.slot_removed(self, slot, cause)
        return True

    def pair_radiant(self, k_slot, identity=None, route=ROUTE_WINDOW,
                     role=None, pending=False):
        """Give a RadiANT controller a slot (the section 28 exchange calls
        this with pending=True; a test or a simulator may call it directly):
        returns the new slot index, or a refusal reason (28 or 2) as a
        negative number."""
        role = self._pairing_role(route, role)
        if role is None:
            self.log_event(EV_PAIRING_REFUSED, [0xFF, R_NOT_PERMITTED,
                                                TRANSPORT_RADIANT])
            return -R_NOT_PERMITTED
        got = self._add_slot(role, TRANSPORT_RADIANT, route, k_slot=k_slot,
                             identity=identity)
        if isinstance(got, int):
            return -got
        got.pending = pending
        if route == ROUTE_WINDOW:
            self._close_window()
        return got.index

    def _pairing_role(self, route, role):
        if route == ROUTE_WINDOW:
            if self.window == WINDOW_CLOSED or self.now >= (self.window_until or 0):
                return None
            return ROLE_RIDER if self.window == WINDOW_REMOTE else ROLE_CONFIG_APP
        if route == ROUTE_OPEN:
            if self.param(P_PAIRING_POLICY) != POLICY_OPEN or \
                    self.open_role == ROLE_NONE:
                return None
            return self.open_role
        return role

    def slot_of(self, index):
        if 0 <= index < self.table_size:
            return self.slots[index]
        return None

    # ------------------------------------------------------------------
    # Results: page 33, Status, the Control Point response (7, 14.3, 15.3)
    # ------------------------------------------------------------------

    def proc_referenced(self, proc):
        """True while something still refers to `proc`: the motion, the
        last procedure, a slot's remembered results, a press and its
        momentary action, or the kind (kind_proc_referenced). The C core's
        procedure pool reclaims an entry nothing refers to first and a
        referenced one only when it has nothing else
        (radiant_act_proc_referenced); the model's procedures are never
        reclaimed, so this is the rule the pool keeps."""
        if proc is None:
            return False
        if proc is self.motion or proc is self.last_proc:
            return True
        for s in self.used_slots():
            if any(p is proc for p in s.results.values()) or \
                    any(p is proc for p in s.ble_seqs.values()):
                return True
        for g in self.gestures.values():
            if g.proc is proc or g.momentary is proc:
                return True
        return self.kind_proc_referenced(proc)

    def kind_proc_referenced(self, proc):
        """A procedure the kind keeps (the dropper's release)."""
        return False

    def _page33(self, proc):
        return encode_page(0, {
            "state": proc.state, "slot": proc.slot & 0x0F,
            "procedure": proc.number & 0xFFFF, "reason": proc.reason,
            "progress": proc.progress, "remaining": proc.remaining,
            "seq": self.seq, "reason_class": proc.reason_class}, page=PAGE_STATUS)

    def _report(self, proc):
        page = self._page33(proc)
        if proc.transport == TRANSPORT_RADIANT and proc.counter is not None:
            self.tagged_q.append((proc.slot, proc.counter, page))
        if proc.transport == TRANSPORT_BLE and proc.conn is not None:
            if not proc.reported:
                self._indicate(proc.conn, CHAR_CONTROL_POINT, encode_cp_response(
                    proc.opcode, cp_result(proc.state, proc.reason,
                                           proc.opcode_unknown),
                    proc.response if proc.state in (ACCEPTED, PENDING,
                                                    EXECUTING, COMPLETED)
                    else b""))
            self._notify(proc.conn, CHAR_STATUS, encode_status({
                "code": ST_PROCEDURE, "slot": proc.slot & 0xFF,
                "procedure": proc.number & 0xFFFF,
                "request_opcode": proc.opcode, "state": proc.state,
                "reason": proc.reason, "progress": proc.progress,
                "remaining": proc.remaining}))
        proc.reported = True
        self.status_q.append([page, 2])

    def _set(self, proc, state, reason=None, progress=None, remaining=None):
        """Move a procedure to a state and report it (every change)."""
        if proc.terminal:
            return
        proc.state = state
        if state == CANCELLED:
            self.stop_ended = True
        if reason is not None:
            proc.reason = reason
        if state == COMPLETED:
            proc.progress = 100 if progress is None else progress
            proc.remaining = 0 if remaining is None else remaining
        else:
            if progress is not None:
                proc.progress = progress
            if remaining is not None:
                proc.remaining = remaining
        if proc.cls not in (CLS_QUERY, CLS_SESSION):
            self.last_proc = proc
            self.state_page_changed()
        self._report(proc)
        if proc.terminal:
            if self.motion is proc:
                self.motion = None
            if proc.executed:
                self.log_event(EV_PROCEDURE_ENDED, [
                    proc.slot & 0xFF, proc.state, proc.reason, proc.opcode])

    def state_page_changed(self):
        self.seq = (self.seq + 1) & 0x0F

    seq = 0

    # ------------------------------------------------------------------
    # The common command pipeline (6, 8, 14.1, 15)
    # ------------------------------------------------------------------

    def _rank(self, slot, proc):
        if slot == LOCAL:
            return RANK_RIDER
        s = self.slot_of(slot)
        if s is None:
            return RANK_CONTROLLER
        if s.role == ROLE_RIDER:
            return RANK_RIDER
        if proc.reason_class == CR_FORWARDED and slot == getattr(
                self, "primary_slot", None) and proc.opcode in self.forwardable_ops():
            return RANK_RIDER
        return RANK_CONTROLLER

    def forwardable_ops(self):
        return ()

    def _command(self, slot_index, transport, fields, counter=None, conn=None,
                 age0_ms=0.0, max_age_ms=None, seq=None, number=None):
        """Run one command through the common checks, then the kind's
        handler. Returns the Procedure (already reported)."""
        opcode = fields["opcode"]
        if number is None:
            number = counter & 0xFFFF if counter is not None else 0
        reason = fields.get("reason")
        rclass = CR_NONE if reason in (None, 0xFF) else reason >> 4
        proc = Procedure(slot=slot_index, number=number, opcode=opcode,
                         cls=self.op_class(opcode, fields), transport=transport,
                         fields=fields, counter=counter, seq=seq, conn=conn,
                         arrived=self.now, age0_ms=age0_ms,
                         reason_class=rclass,
                         max_age_ms=max_age_ms if max_age_ms is not None
                         else 10.0 * self.param(P_DEFAULT_MAX_AGE))
        slot = self.slot_of(slot_index)
        proc.rank = self._rank(slot_index, proc)
        if slot is not None:
            slot.last_used = self.now
            slot.last_heard = self.now
            # 9: any controller whose role may command motion while
            # riding (rider remote, bike coordinator, head unit) keeps the
            # communication-loss timer alive, not the rider rank alone
            # (owner ruling 2026-12-19): a bridge driving a fan from a
            # head-unit slot holds it as a rider remote would.
            if proc.rank == RANK_RIDER or \
                    permission(slot.role, CLS_MOTION) == YES:
                self.last_rider_heard = self.now
                slot.heard = True
                # 9: *at fallback* is a current state, and the timer that
                # set it runs again from here; a critical battery keeps it
                # (owner ruling 43: no command, STOP included, overrides it)
                if not self.at_fallback:
                    self.comm_loss_acted = False
                elif not self.battery_critical():
                    self.at_fallback = False
                    self.comm_loss_acted = False
                    self.state_page_changed()
        self._keep_awake()
        if opcode not in self.command_set() or (
                opcode == OP_ADD_CONTROLLER and transport != TRANSPORT_BLE):
            proc.opcode_unknown = True
            return self._refuse(proc, REJECTED, R_NOT_SUPPORTED)
        if slot is not None and slot.pending and opcode != OP_REQUEST_CONTROL:
            return self._refuse(proc, REJECTED, R_NOT_PERMITTED)
        if proc.age(self.now) > proc.max_age_ms:         # 14.1 check 7
            # before the role, the parameters and the state: the age is
            # the last of 14.1's checks, ahead of the opcode's own
            if opcode == OP_REQUEST_CONTROL and slot is not None and \
                    slot.pending and slot.transport == TRANSPORT_RADIANT:
                self.s28.confirm(self, slot)   # whatever its result (28.1.6)
            return self._refuse(proc, EXPIRED, R_NONE)
        if proc.cls == CLS_SESSION:
            return self._session_command(slot, proc)
        if not slot.session_active:
            if proc.cls != CLS_INPUT:
                return self._refuse(proc, REJECTED, R_STALE_SESSION)
            # The first press after a restart is delivered with no added
            # latency (owner ruling 2026-12-19): an input verified under
            # this session opens the slot's control session, as Request
            # Control would, instead of waiting behind it.
            slot.session_active = True
            self._status_record(ST_SESSIONS)
        verdict = permission(slot.role, proc.cls)
        if opcode == OP_REMOVE_CONTROLLER and \
                proc.fields.get("slot") == slot_index:
            verdict = YES                       # its own slot (28.1.6)
        ends = self._ends(opcode)
        if ends and verdict != NO:
            verdict = YES   # 8, 9: obeyed in every activity state and mode
        if verdict == NO:
            return self._refuse(proc, REJECTED, R_NOT_PERMITTED)
        if verdict == PUBLIC and self._private_query(proc):
            return self._refuse(proc, REJECTED, R_NOT_PERMITTED)
        bad = self.validate(proc)
        if bad is not None:
            return self._refuse(proc, *bad)
        if verdict == NOT_RIDING and self.activity != STATIONARY:
            return self._refuse(proc, BLOCKED, R_NOT_STATIONARY)
        if verdict == IN_SERVICE and self.mode != MODE_SERVICE:
            return self._refuse(proc, BLOCKED, R_MODE)
        if proc.cls == CLS_CONFIG:
            holder = self.config_holder
            if holder and holder[0] != slot_index and \
                    self.now - holder[1] < CONFIG_QUIET_MS and \
                    self.slot_of(holder[0]) is not None and \
                    self.slot_of(holder[0]).session_active:
                return self._refuse(proc, REJECTED, R_CONFIG_HELD)
            self.config_holder = (slot_index, self.now)
        if self.teach is not None and not ends and \
                proc.cls in (CLS_MOTION, CLS_INPUT) and \
                not (proc.cls == CLS_INPUT and self._teach_capture(proc)):
            if proc.terminal:
                return proc
            return self._refuse(proc, BLOCKED, R_MODE)
        if proc.terminal:
            return proc
        if proc.cls in (CLS_MOTION, CLS_MODE) and not ends and \
                opcode != OP_KEEP_ALIVE and proc.rank < RANK_RIDER and \
                self._override_active():
            return self._refuse(proc, BLOCKED, R_OVERRIDDEN)
        if ends:
            self._void_undecided()
        self.stop_ended = False
        handler = self._handler(opcode)
        handler(proc)
        if ends:
            proc.ended_nothing = not self.stop_ended
        if proc.cls in (CLS_MOTION, CLS_MODE, CLS_INPUT) and not proc.terminal \
                or proc.state == COMPLETED and proc.cls in (CLS_MOTION, CLS_MODE):
            self._override_note(proc)
        if proc.cls == CLS_INPUT:
            self._own_press_kept(proc)
        if not proc.reported:
            self._report(proc)
        return proc

    def _ends(self, opcode):
        """STOP, CANCEL, and a tire's HOLD, which is its CANCEL (FC 5.6)."""
        return opcode in (OP_STOP, OP_CANCEL) or \
            self.kind == KIND_TIRE and opcode == OP_HOLD

    # The STOP or CANCEL in hand ended a procedure or changed where the
    # component is bound for (the procedure's ended_nothing).
    stop_ended = False

    def _refuse(self, proc, state, reason):
        proc.state = state
        proc.reason = reason
        if proc.cls not in (CLS_QUERY, CLS_SESSION):
            self.last_proc = proc
            self.state_page_changed()
        self._report(proc)
        return proc

    def _private_query(self, proc):
        if proc.opcode != OP_QUERY:
            return False
        req = self._query_request(proc.fields)
        if req.get("command_type") == REQ_RECORDS:
            return True
        page = req.get("page")
        return page == PAGE_SESSIONS and req.get("descriptor_1") != 0xFF or \
            page == PAGE_FAULTS and req.get("descriptor_1") == 1

    def validate(self, proc):
        """Parameter checks: (state, reason) to refuse, or None."""
        f = proc.fields
        op = proc.opcode
        if op == OP_STEP and f.get("steps", 1) == 0:
            return REJECTED, R_OUT_OF_RANGE
        if op == OP_INPUT and f.get("action", 0) > ACT_HELD:
            return REJECTED, R_INVALID_PARAMETER
        if op == OP_SET_MODE and f.get("mode") not in self.modes:
            return REJECTED, R_NOT_SUPPORTED
        if op == OP_OPEN_WINDOW and f.get("window") not in (WINDOW_REMOTE,
                                                             WINDOW_APP):
            return REJECTED, R_INVALID_PARAMETER
        if op == OP_SET_ROLE and (f.get("role", 0xFF) > ROLE_OBSERVER or
                                  self.slot_of(f.get("slot", 0xFF)) is None):
            return REJECTED, R_OUT_OF_RANGE
        if op == OP_REMOVE_CONTROLLER and self.slot_of(f.get("slot", 0xFF)) is None:
            return REJECTED, R_OUT_OF_RANGE
        if op == OP_ADD_CONTROLLER and f.get("role", 0xFF) > ROLE_OBSERVER:
            return REJECTED, R_OUT_OF_RANGE
        if op == OP_SET_PARAMETER:
            return self._validate_set_parameter(f)
        if op in (OP_GET_PARAMETER, OP_GET_DESCRIPTOR) and \
                param_def(self.kind, f.get("parameter", 0)) is None:
            return REJECTED, R_NOT_SUPPORTED
        if op == OP_TEACH and f.get("step", 0xFF) > 3:
            return REJECTED, R_INVALID_PARAMETER
        return self.validate_kind(proc)

    def validate_kind(self, proc):
        return None

    def _validate_set_parameter(self, f):
        pd = param_def(self.kind, f["parameter"])
        if pd is None:
            return REJECTED, R_NOT_SUPPORTED
        if not pd.writable:
            return REJECTED, R_NOT_SUPPORTED
        if f.get("incomplete"):        # not the length its type fixes (15.1)
            return REJECTED, R_INVALID_PARAMETER
        value = f["value"]
        if pd.is_list:
            if f.get("index", 0xFF) >= pd.list_length:
                return REJECTED, R_OUT_OF_RANGE
            if pd.pid == P_INPUT_MAP:
                return self._validate_map_entry(le(value, 5))
            return None
        if pd.minimum is not None and value < pd.minimum or \
                pd.maximum is not None and value > pd.maximum:
            return REJECTED, R_OUT_OF_RANGE
        return self.validate_parameter(pd.pid, value)

    def validate_parameter(self, pid, value):
        return None

    def _validate_map_entry(self, entry):
        if entry == b"\xFF" * 5:
            return None
        sel = (entry[0] >> 4) & 3
        if sel > SEL_FUNCTION or entry[3] & 0x0F in (10, 11, 12, 13, 15) or \
                entry[3] >> 4 == 15:
            return REJECTED, R_INVALID_PARAMETER
        return None

    def _handler(self, opcode):
        name = {
            OP_QUERY: "op_query", OP_KEEP_ALIVE: "op_keep_alive",
            OP_STOP: "op_stop", OP_CANCEL: "op_cancel", OP_SET_MODE: "op_set_mode",
            OP_INPUT: "op_input", OP_APPLY_PRESET: "op_apply_preset",
            OP_RESTORE_PREVIOUS: "op_restore_previous", OP_LOCK: "op_lock",
            OP_UNLOCK: "op_unlock", OP_CLEAR_FAULT: "op_clear_fault",
            OP_CALIBRATE: "op_calibrate", OP_RESET_COUNTERS: "op_reset_counters",
            OP_GET_DESCRIPTOR: "op_get_descriptor",
            OP_GET_PARAMETER: "op_get_parameter",
            OP_SET_PARAMETER: "op_set_parameter",
            OP_ADD_CONTROLLER: "op_add_controller",
            OP_REMOVE_CONTROLLER: "op_remove_controller",
            OP_SET_ROLE: "op_set_role", OP_OPEN_WINDOW: "op_open_window",
            OP_TEACH: "op_teach", OP_MOVE_TO: "op_move_to",
            OP_SET_POSITION: "op_set_position", OP_STEP: "op_step",
            OP_TOGGLE: "op_toggle", OP_HOLD: "op_hold",
        }.get(opcode)
        if name is None:
            name = "kop_%02x" % opcode
        return getattr(self, name, self._unsupported)

    def _unsupported(self, proc):
        proc.opcode_unknown = True
        self._refuse(proc, REJECTED, R_NOT_SUPPORTED)

    def _done(self, proc, basis=BASIS_MEASURED, response=b""):
        proc.response = response
        proc.executed = proc.cls in (CLS_MOTION, CLS_MODE)
        self._set(proc, COMPLETED, basis)

    # --- Session class ---

    def _session_command(self, slot, proc):
        f = proc.fields
        if proc.opcode == OP_REQUEST_CONTROL:
            if slot.pending and slot.transport == TRANSPORT_RADIANT:
                self.s28.confirm(self, slot)       # whatever its result
            rev = f.get("description_revision", 0xFF)
            if rev != 0xFF and slot.desc_revision != rev:
                return self._refuse(proc, REJECTED, R_NOT_CONFIGURED)
            slot.session_active = True
            slot.battery = f.get("battery", 0xFF)
            slot.battery_status = f.get("battery_status", 0xFF)
            self._status_record(ST_SESSIONS)
            self._done(proc)
            if slot.transport == TRANSPORT_RADIANT:
                self.s28.request_control_accepted(self, slot, proc)
        elif proc.opcode == OP_RELEASE_CONTROL:
            slot.session_active = False
            self._end_slot_activity(slot.index, cause_override=1)
            self._done(proc)
        else:                                   # Describe Controller
            rec = f.get("record", 0xFF)
            data = bytes([rec, f.get("b1", 0xFF), f.get("b2", 0xFF),
                          f.get("b3", 0xFF), f.get("b4", 0xFF),
                          f.get("b5", 0xFF), f.get("b6", 0xFF)])
            if rec not in range(8):
                return self._refuse(proc, REJECTED, R_INVALID_PARAMETER)
            if rec == 0:
                slot.description = {}
                slot.desc_held = False
            slot.description[rec] = data
            if rec == 7:
                ident = from_le(data[1:5])
                for other in self.used_slots():
                    if other is not slot and other.transport == slot.transport \
                            and other.role == slot.role \
                            and other.identity == ident and \
                            slot.transport != TRANSPORT_RADIANT:
                        self._remove_slot(other.index, cause=2)
                slot.identity = ident
            complete = rec == 7 or (slot.transport == TRANSPORT_BLE and
                                    self._desc_complete(slot))
            if complete and 0 in slot.description:
                slot.desc_revision = slot.description[0][1]
                slot.desc_held = True
                self.state_rev = (self.state_rev + 1) & 0xFF
                self._on_description(slot)
                self._done(proc)
                self._send_resolved(slot, proc)
                return proc
            self._done(proc)
        return proc

    def _desc_complete(self, slot):
        head = slot.description.get(0)
        if not head:
            return False
        count = (head[2] >> 2) & 0x1F
        need = (count + 2) // 3
        return all(r in slot.description for r in range(1, need + 1))

    def _on_description(self, slot):
        pass

    def _end_slot_activity(self, index, cause_override=1):
        if self.override and self.override["slot"] == index:
            self._end_override(cause_override)
        for key, g in list(self.gestures.items()):
            if key[0] == index:
                self._gesture_end(g, cause=0)
        slot = self.slot_of(index)
        if slot is not None:
            slot.undecided.clear()

    # --- Override (section 8 rules 1, 2 and 4; Phase 2 clarification) ---

    def _override_active(self):
        ov = self.override
        if ov is None:
            return False
        timeout = self.param(P_OVERRIDE_TIMEOUT) or 0
        if timeout and self.now - ov["since"] >= timeout * 1000.0:
            self._end_override(0)
            return False
        return True

    def _override_note(self, proc):
        """A rider-rank Motion or Mode command starts an override when it
        overrides something (automatic mode, or a lower rank's target)."""
        if proc.rank != RANK_RIDER or proc.cls not in (CLS_MOTION, CLS_MODE,
                                                       CLS_INPUT):
            if proc.cls in (CLS_MOTION, CLS_MODE) and \
                    not proc.ended_nothing:
                self.target_rank = proc.rank
            return
        if proc.opcode == OP_APPLY_PRESET and self._override_active():
            self._end_override(2)
            return
        if proc.opcode == OP_SET_MODE:
            if self._override_active():
                self._end_override(1)
            return
        # teach has put the mode aside: a STOP is obeyed there too (16.6)
        aside = self.teach is not None and self.mode == MODE_SETUP
        automatic = not self.auto_keeps_setpoint and MODE_AUTOMATIC == (
            self.mode_before_setup if aside else self.mode)
        if self._override_active():
            self.override["since"] = self.now
        elif proc.ended_nothing:
            return
        elif automatic or getattr(
                self, "target_rank", RANK_RIDER) < RANK_RIDER:
            self._void_undecided()
            self.override = {"slot": proc.slot, "since": self.now,
                             "auto_before": automatic}
            timeout = self.param(P_OVERRIDE_TIMEOUT) or 0
            self.log_event(EV_OVERRIDE_STARTED, [proc.slot & 0xFF] +
                           list(le(timeout, 2)))
            if automatic and aside:
                self.mode_before_setup = MODE_MANUAL
            elif automatic:
                self.mode = MODE_MANUAL
            self.state_page_changed()
        if not proc.ended_nothing:
            self.target_rank = RANK_RIDER

    def _end_override(self, cause):
        ov = self.override
        if ov is None:
            return
        self._void_undecided()
        self.override = None
        self.log_event(EV_OVERRIDE_ENDED, [cause])
        if ov["auto_before"] and self.resume_after_override and cause != 2:
            self.mode = MODE_AUTOMATIC
        self.state_page_changed()

    # --- Mode class ---

    def _set_mode(self, mode, slot, rclass):
        before = self.mode
        if mode == before:
            return False
        self._void_undecided()
        self.mode = mode
        self.log_event(EV_MODE_CHANGED, [before, mode, slot & 0xFF, rclass])
        self._status_record(ST_MODE)
        self.state_page_changed()
        return True

    def op_set_mode(self, proc):
        mode = proc.fields["mode"]
        if self.mode == mode:
            return self._done(proc, BASIS_ALREADY)
        if self.mode in (MODE_DEGRADED,) and self.fault_bit:
            return self._set(proc, BLOCKED, R_FAULT)
        self._set_mode(mode, proc.slot, proc.reason_class)
        self.on_mode_changed()
        self._done(proc)

    def on_mode_changed(self):
        pass

    def op_lock(self, proc):
        if self.locked:
            return self._done(proc, BASIS_ALREADY)
        self.lock_now(proc.slot)
        self._done(proc)

    def lock_now(self, slot=LOCAL):
        self.locked = True
        self.log_event(EV_LOCK_CHANGED, [self.lock_state(), slot & 0xFF])
        self._status_record(ST_MODE)
        self.state_page_changed()
        self._end_motion_for(R_LOCKED)

    def _end_motion_for(self, reason):
        """The lock, a fault that degrades the component and a low battery
        end the motion in flight (12.12, 9), *failed* with the gate's
        reason, unless the kind lets it go on (motion_survives: the motion
        to the lock position, a move to the safe state).

        Whether it goes on is "whatever is least likely to cause damage"
        (owner ruling 2026-12-19): the kind's choice, and in the end the
        manufacturer's, through `motion_policy` (radiant_act_motion_policy
        in C): None, or a callable (component, proc, reason, kind_default)
        returning True to let the motion go on."""
        self._void_undecided()
        m = self.motion
        if m is None or m.terminal:
            return
        keep = bool(self.motion_survives(m, reason))
        if self.motion_policy is not None:
            keep = bool(self.motion_policy(self, m, reason, keep))
        if keep:
            return
        stop = getattr(self, "stop_motion", None)
        if stop is not None:
            stop()
        m = self.motion
        if m is not None and not m.terminal:
            self._set(m, FAILED, reason)
        # while *at fallback* is set, a motion is on its way there (a move
        # elsewhere clears it): this one did not arrive (9)
        if self.left_fallback():
            self.state_page_changed()

    def motion_survives(self, proc, reason):
        # a low battery is a warning (owner ruling 44), so a rider's motion
        # goes on until critical
        return reason == R_BATTERY and proc.slot != COMPONENT and \
            self.battery_warns()

    # The manufacturer's override of motion_survives (see _end_motion_for).
    motion_policy = None

    def lock_state(self):
        return 1 if self.locked else 0

    def op_unlock(self, proc):
        if not self.locked:
            return self._done(proc, BASIS_ALREADY)
        if self.activity != STATIONARY:
            return self._set(proc, BLOCKED, R_NOT_STATIONARY)
        self.locked = False
        self.log_event(EV_LOCK_CHANGED, [self.lock_state(), proc.slot & 0xFF])
        self._status_record(ST_MODE)
        self.state_page_changed()
        self._done(proc)

    def op_apply_preset(self, proc):
        self._set(proc, REJECTED, R_NOT_SUPPORTED)

    def op_restore_previous(self, proc):
        self._set(proc, REJECTED, R_NOT_SUPPORTED)

    # --- Service class ---

    def op_clear_fault(self, proc):
        if not self.faults:
            return self._done(proc, BASIS_ALREADY)
        self.clear_faults()
        self._done(proc)

    def op_calibrate(self, proc):
        self.config_rev = (self.config_rev + 1) & 0xFF
        self.log_event(EV_CALIBRATION, [proc.fields.get("routine", 0), 0])
        self._done(proc)

    def op_reset_counters(self, proc):
        self.reset_counters(proc.fields.get("group", 0xFF))
        self._done(proc)

    def reset_counters(self, group):
        pass

    # --- Controllers class ---

    def op_add_controller(self, proc):
        f = proc.fields
        same = None
        if f["transport"] == TRANSPORT_RADIANT:
            # by the key itself: after record 7 the identity is that value
            same = next((s for s in self.used_slots()
                         if s.k_slot == bytes.fromhex(f["k_slot"]) and
                         s.route != ROUTE_OPEN), None)
        if same is not None:
            # added before: it stays, with its counters
            got = same if self._set_role(same, f["role"]) else R_CONTROLLERS_FULL
        elif f["transport"] == TRANSPORT_RADIANT:
            got = self._add_slot(f["role"], TRANSPORT_RADIANT, ROUTE_APP,
                                 k_slot=bytes.fromhex(f["k_slot"]),
                                 identity=f["k_slot"])
        else:
            got = self._add_slot(f["role"], TRANSPORT_BLE, ROUTE_APP,
                                 address=f["address"], identity=f["address"])
        if isinstance(got, int):
            return self._set(proc, REJECTED, got)
        self._done(proc, response=bytes([got.index]))

    def op_remove_controller(self, proc):
        if not self._remove_slot(proc.fields["slot"], cause=0):
            return self._set(proc, FAILED, R_FAULT)
        self._done(proc)

    def op_set_role(self, proc):
        if not self._set_role(self.slot_of(proc.fields["slot"]),
                              proc.fields["role"]):
            return self._set(proc, REJECTED, R_CONTROLLERS_FULL)
        self._done(proc)

    def _set_role(self, s, role):
        # The room kept by role (12.20) holds here too: a new role may not
        # leave less free than the other roles keep (follow-up accepted
        # 2026-12-19). The slot is counted as its new role.
        if role != s.role and self._room_refuses(role, replacing=s):
            return False
        if permission(s.role, CLS_MOTION) != YES:
            s.heard = False         # not yet as one that may move it
        s.role = role
        self.state_rev = (self.state_rev + 1) & 0xFF
        return True

    def op_open_window(self, proc):
        self.open_window(proc.fields["window"], slot=proc.slot)
        self._done(proc)

    # --- Parameters (19) ---

    def param_value_bytes(self, pid, index=None):
        pd = param_def(self.kind, pid)
        if pid == P_INPUT_MAP:
            entry = self.input_map[index]
            return entry if entry is not None else b"\xFF" * 5
        if pid == P_RESOLVED:
            return self.resolved(index // 16, index % 16)
        if pd.is_list:
            return self.list_param_bytes(pid, index)
        value = self.params.get(pid)
        if value is None:
            return b"\xFF" * pd.value_length
        return le(value, pd.value_length)

    def list_param_bytes(self, pid, index):
        pd = param_def(self.kind, pid)
        return b"\xFF" * pd.value_length

    def page50(self, pid, subpage, entry=0xFF):
        pd = param_def(self.kind, pid)
        if subpage == 0:
            return encode_page(self.kind, {
                "parameter": pid, "subpage": 0, "type": pd.type,
                "writable": int(pd.writable), "list": int(pd.is_list),
                "stationary": int(pd.stationary), "persists": int(pd.persists),
                "set_class": pd.set_class, "unit": pd.unit,
                "list_length": pd.list_length, "value_length": pd.value_length},
                page=PAGE_DESCRIPTOR)
        if 1 <= subpage <= 4:
            value = (pd.minimum, pd.maximum, pd.step, pd.default)[subpage - 1]
            if pid == P_OVERRIDE_TIMEOUT and subpage == 4:
                value = self.params.get(P_OVERRIDE_TIMEOUT)
            data = b"" if value is None or pd.type == T_BYTES else \
                le(value, pd.value_length)
            data = (data + b"\xFF" * 5)[:5]
            return encode_page(self.kind, {"parameter": pid, "subpage": subpage,
                                           "data": data.hex()},
                               page=PAGE_DESCRIPTOR)
        name = (pd.name if entry == 0xFF else pd.enum_names.get(entry, "")
                ).encode()[:16]
        n = subpage - 0x10
        chunk = (name[4 * n:4 * n + 4] + b"\x00" * 4)[:4]
        return encode_page(self.kind, {"parameter": pid, "subpage": subpage,
                                       "entry": entry, "data": chunk.hex()},
                           page=PAGE_DESCRIPTOR)

    def page50_all(self, pid, entry=0xFF):
        pd = param_def(self.kind, pid)
        pages = [self.page50(pid, sub) for sub in range(5)]
        name = pd.name.encode()[:16]
        for n in range((len(name) + 3) // 4):
            pages.append(self.page50(pid, 0x10 + n, 0xFF))
        return pages

    def page51(self, pid, index=None):
        pd = param_def(self.kind, pid)
        data = self.param_value_bytes(pid, index)
        return encode_page(self.kind, {
            "parameter": pid, "index": 0xFF if not pd.is_list else index,
            "data": (bytes(data) + b"\xFF" * 5)[:5].hex()}, page=PAGE_VALUE)

    def op_get_descriptor(self, proc):
        f = proc.fields
        sub = f.get("subpage", 0xFF)
        pages = self.page50_all(f["parameter"]) if sub == 0xFF else \
            [self.page50(f["parameter"], sub, f.get("entry", 0xFF))]
        self._answer_pages(proc, pages)

    def op_get_parameter(self, proc):
        f = proc.fields
        pd = param_def(self.kind, f["parameter"])
        if pd.is_list:
            index = f.get("index")
            if index is None:
                pages = [self.page51(pd.pid, i) for i in range(pd.list_length)]
            elif index >= pd.list_length:
                return self._set(proc, REJECTED, R_OUT_OF_RANGE)
            else:
                pages = [self.page51(pd.pid, index)]
        else:
            pages = [self.page51(pd.pid)]
        self._answer_pages(proc, pages)

    def op_set_parameter(self, proc):
        f = proc.fields
        pd = param_def(self.kind, f["parameter"])
        if pd.stationary and self.activity != STATIONARY:
            return self._set(proc, BLOCKED, R_NOT_STATIONARY)
        if pd.pid == P_INPUT_MAP:
            entry = le(f["value"], 5)
            self.input_map[f["index"]] = None if entry == b"\xFF" * 5 else entry
            self.state_rev = (self.state_rev + 1) & 0xFF
            self.log_event(EV_INPUT_MAP_CHANGED, [f["index"], 0, proc.slot])
            self._done(proc)
            return
        if pd.is_list:
            self.set_list_param(pd.pid, f["index"], f["value"])
        else:
            self.params[pd.pid] = f["value"]
        if pd.pid == P_PAIRING_POLICY:
            self.policy = f["value"]
        self.config_rev = (self.config_rev + 1) & 0xFF
        self.on_parameter(pd.pid)
        self._done(proc)

    def set_list_param(self, pid, index, value):
        self.params[(pid, index)] = value

    def on_parameter(self, pid):
        pass

    # --- Query (22) ---

    def _query_request(self, fields):
        raw = fields.get("query", "")
        data = bytes([PAGE_REQUEST]) + (bytes.fromhex(raw) if isinstance(
            raw, str) else bytes(raw))
        data = (data + b"\xFF" * 8)[:8]
        return decode_page(self.kind, data)

    def op_query(self, proc):
        req = self._query_request(proc.fields)
        if req.get("command_type") == REQ_RECORDS:
            return self._records_request(proc, req)
        pages = self.requested_pages(req, private=True)
        if pages is None:
            return self._set(proc, REJECTED, R_NOT_SUPPORTED)
        times = max(1, req.get("times", 1))
        self._answer_pages(proc, pages * times if proc.transport ==
                           TRANSPORT_RADIANT else pages, whole=True)

    def _answer_pages(self, proc, pages, whole=False):
        """The answer to a query: tagged pages on RadiANT; on BLE the CP
        response with bytes 1-7 (whole: bytes 0-7) of each page, one
        indication per page."""
        if proc.transport == TRANSPORT_RADIANT:
            for page in pages:
                self.tagged_q.append((proc.slot, proc.counter, page))
            proc.state = COMPLETED
            proc.reason = BASIS_MEASURED
            proc.reported = True
            return
        if proc.conn is not None:
            for page in pages:
                body = page if whole else page[1:8]
                self._indicate(proc.conn, CHAR_CONTROL_POINT,
                               encode_cp_response(proc.opcode, CP_SUCCESS, body))
            proc.reported = True
            proc.state = COMPLETED
            self._notify(proc.conn, CHAR_STATUS, encode_status({
                "code": ST_PROCEDURE, "slot": proc.slot, "procedure": proc.number,
                "request_opcode": proc.opcode, "state": COMPLETED, "reason": 0,
                "progress": 100, "remaining": 0}))

    def requested_pages(self, req, private=False):
        """The pages a page 70 data request asks for, or None."""
        page = req.get("page")
        d1, d2 = req.get("descriptor_1", 0xFF), req.get("descriptor_2", 0xFF)
        if page == PAGE_DISCOVERY:
            return [self.page48()]
        if page == PAGE_DISCOVERY_2:
            if d1 == 3:                     # tagged to a slot holder (28.2.3)
                return [self.page49(3)] if private and \
                    self.s28.subpage3(self) else None
            return [self.page49(d1)] if d1 in (0, 1, 2) else None
        if page == PAGE_DESCRIPTOR:
            if param_def(self.kind, d1) is None:
                return None
            return self.page50_all(d1) if d2 == 0xFF else [self.page50(d1, d2)]
        if page == PAGE_VALUE:
            pd = param_def(self.kind, d1)
            if pd is None:
                return None
            if pd.is_list:
                if d2 != 0xFF and d2 >= pd.list_length:
                    return None             # as Get Parameter: no such entry
                rng = range(pd.list_length) if d2 == 0xFF else [d2]
                return [self.page51(d1, i) for i in rng]
            return [self.page51(d1)]
        if page == PAGE_SESSIONS:
            if d1 == 0xFF:
                return [self.page52()]
            if not private or self.slot_of(d1) is None:
                return None
            return [self.page52(d1)]
        if page == PAGE_FAULTS:
            if d1 == 1:
                if not private:
                    return None
                return self.page53_failed()
            return self.page53_faults() or [self.page53_faults(empty=True)]
        if page == PAGE_DECLARATION:
            recs = self.declarations()
            if d1 != 0xFF:
                recs = [r for r in recs if r[1] == d1]
                # Descriptor byte 2 names one entry of a list declaration
                # (future-components 2.12): byte 2 of each record is its
                # entry index. A declaration with one record has no entry.
                if d2 != 0xFF and len(recs) > 1:
                    recs = [r for r in recs if r[2] == d2]
            return recs or None
        if page == PAGE_BATTERY and self.battery is None:
            return None                     # mains: no page 82 (fc 12.6)
        if page in (PAGE_MANUFACTURER, PAGE_PRODUCT, PAGE_BATTERY):
            return [self.common_page(page)]
        if page is not None and page < 32:
            got = self.kind_page(page)
            return [got] if got else None
        return None

    def _records_request(self, proc, req):
        if req.get("racp_opcode") == RACP_ABORT:
            return self._done(proc)
        ftype = req.get("filter_type", FILTER_EVENT)
        if ftype != FILTER_EVENT:
            return self.kind_records_request(proc, req)
        # RadiANT keeps its empty answer for an operator with no case
        pages = self._select_events(req.get("operator", RACP_OP_ALL),
                                    req.get("operand")) or []
        if req.get("racp_opcode") == RACP_REPORT_NUMBER:
            count = len(pages)
            pages = []
        else:
            count = len(pages)
        code = RACP_SUCCESS if count or req.get("racp_opcode") == \
            RACP_REPORT_NUMBER else RACP_NO_RECORDS
        end = self._end_of_transfer(req.get("racp_opcode", RACP_REPORT), code,
                                    count)
        self._answer_pages(proc, pages + [end], whole=True)

    def kind_records_request(self, proc, req):
        self._set(proc, REJECTED, R_NOT_SUPPORTED)

    def _end_of_transfer(self, racp_opcode, code, count):
        """Event 0 end of a record transfer: sent with the answer, not kept
        in the ring."""
        number = self.event_number
        self.event_number = (self.event_number + 1) & 0xFFFF
        return encode_page(0, {"event": number, "code": EV_RECORD_END,
                               "data": bytes([racp_opcode, code]
                                             + list(le(count, 2))).hex()},
                           page=PAGE_EVENT)

    def _select_events(self, operator, operand):
        ring = list(self.event_ring)
        if operator == RACP_OP_ALL:
            return ring
        if operator == RACP_OP_FIRST:
            return ring[:1]
        if operator == RACP_OP_LAST:
            return ring[-1:]
        if operator == RACP_OP_GE:
            return [p for p in ring if from_le(p[1:3]) >= (operand or 0)]
        if operator == RACP_OP_LE:
            return [p for p in ring if from_le(p[1:3]) <= (operand or 0)]
        return None         # no case (within range): Operator Not Supported

    # --- Teach (16.6) ---

    def op_teach(self, proc):
        f = proc.fields
        step = f["step"]
        if step == 0:
            self._teach_open(proc.slot)
        elif self.teach is None:
            return self._set(proc, BLOCKED, R_MODE)
        elif step == 1:
            if "action" in f:
                self.teach["choice"] = (None, f["action"], f.get("value", 0xFF))
                self._teach_stepped(proc.slot)
            else:
                self._teach_choose_next(proc.slot)
        elif step == 2:
            if not self._teach_confirm(proc.slot):
                return self._set(proc, BLOCKED, R_NOT_CONFIGURED)
        else:
            self._teach_end(written=False)
        self._done(proc)

    def local_teach(self, step):
        """The teach actions at the component: 0 open, 1 choose (a short
        action: the next item of the kind's list), 2 confirm (a long
        action), 3 abandon. Returns what is shown."""
        if step == 0:
            self._teach_open(LOCAL)
        elif self.teach is None:
            return None
        elif step == 1:
            self._teach_choose_next(LOCAL)
        elif step == 2:
            self._teach_confirm(LOCAL)
        else:
            self._teach_end(written=False)
        return self.teach

    def _teach_choose_next(self, slot):
        t = self.teach
        t["index"] = (t["index"] + 1) % len(self.teach_list)
        t["choice"] = self.teach_list[t["index"]]
        self._teach_stepped(slot)

    # When the last step of teach was made: kept outside `teach`, so opening
    # it again over the air does not restart the 30 s either.
    teach_t = 0.0

    def _teach_stepped(self, slot):
        """A step restarts the 30 s. One that came over the air does not
        while a fallback waits for teach to end: no controller can hold it
        off (16.6)."""
        if slot == LOCAL or not (self.fallback_waits or
                                 self._comm_loss_ready()):
            self.teach_t = self.now

    def _teach_open(self, slot):
        self.teach = {"index": -1, "choice": None, "heard": None}
        self._teach_stepped(slot)
        if self.mode != MODE_SETUP:
            self.mode_before_setup = self.mode
            self._set_mode(MODE_SETUP, slot, CR_NONE)

    def _teach_capture(self, proc):
        """An input while teach is open: the first press is heard; a second
        control of the same controller replaces it. Inputs of other slots
        are blocked: mode."""
        f = proc.fields
        t = self.teach
        if f.get("action") != ACT_PRESSED:
            self._done(proc, BASIS_ALREADY)
            return True
        if t["heard"] is not None and t["heard"][0] != proc.slot:
            return False
        t["heard"] = (proc.slot, f["control_id"])
        self._teach_stepped(proc.slot)
        self._done(proc, BASIS_ALREADY)
        return True

    def _teach_confirm(self, slot):
        t = self.teach
        if t is None or t["heard"] is None or t["choice"] is None:
            return False
        _name, action, value = t["choice"]
        src_slot, control = t["heard"]
        entry = bytes([(src_slot & 0x0F) | SEL_CONTROL << 4 | PAT_PRESS << 6,
                       control, 0xFF, action & 0xFF, value & 0xFF])
        index = None
        for i, e in enumerate(self.input_map):
            if e is not None and e[0] == entry[0] and e[1] == control:
                index = i
                break
        if index is None:
            if None not in self.input_map:
                return False
            index = self.input_map.index(None)
        self.input_map[index] = entry
        self.state_rev = (self.state_rev + 1) & 0xFF
        self.log_event(EV_INPUT_MAP_CHANGED, [index, 1, slot & 0xFF])
        self._teach_end(written=True)
        return True

    def _teach_end(self, written):
        self.teach = None
        if self.mode == MODE_SETUP:
            self._set_mode(self.mode_before_setup or MODE_MANUAL, COMPONENT,
                           CR_NONE)

    # ------------------------------------------------------------------
    # The input map and the Input class (16)
    # ------------------------------------------------------------------

    def map_entries(self, slot, control, function):
        """The input map entries for an input, most exact first, each as
        (index, pattern, entry bytes): a slot's control id, then a slot's
        function, then a function from any controller."""
        found = {0: [], 1: [], 2: []}
        for i, e in enumerate(self.input_map):
            if e is None:
                continue
            eslot, sel = e[0] & 0x0F, (e[0] >> 4) & 3
            if sel == SEL_CONTROL and e[1] == control and eslot == slot:
                found[0].append((i, e[0] >> 6, e))
            elif sel == SEL_FUNCTION and e[1] == function and function != \
                    FN_UNASSIGNED:
                if eslot == slot:
                    found[1].append((i, e[0] >> 6, e))
                elif eslot == SLOT_ANY:
                    found[2].append((i, e[0] >> 6, e))
        for rank in (0, 1, 2):
            if found[rank]:
                return found[rank]
        return []

    def default_action(self, slot, control, function):
        """The kind's default map (16.1): (action, value) or None."""
        if function == FN_INCREASE:
            return (A_STEP, 1)
        if function == FN_DECREASE:
            return (A_STEP, 0xFF)
        return None

    def resolve(self, slot, control, function):
        """(press action, value, patterns, source) for a control (16.5)."""
        entries = self.map_entries(slot, control, function)
        patterns = 0
        press = None
        for _i, pattern, e in entries:
            patterns |= 1 << pattern
            if pattern == PAT_PRESS and press is None:
                press = (e[3], e[4])
        if entries:
            return press, patterns, 1
        default = self.default_action(slot, control, function)
        if default is not None:
            return (default[0], default[1]), 1, 0
        return None, 0, 2

    def resolved(self, slot, control):
        s = self.slot_of(slot)
        function = s.control_function(control) if s else FN_UNASSIGNED
        press, patterns, source = self.resolve(slot, control, function)
        if press is None:
            return bytes([0xFF, 0xFF, patterns, source])
        return bytes([press[0], press[1], patterns, source])

    def _send_resolved(self, slot, proc):
        """After a description: the slot's resolved rows, tagged, as page
        51 answers (16.5)."""
        if slot.transport != TRANSPORT_RADIANT or proc.counter is None:
            return
        head = slot.description.get(0)
        controls = []
        for rec in range(1, 7):
            data = slot.description.get(rec)
            if data:
                controls += [data[i] for i in (1, 3, 5) if data[i] != 0xFF]
        for control in controls[:((head[2] >> 2) & 0x1F) if head else 0]:
            self.tagged_q.append((slot.index, proc.counter,
                                  self.page51(P_RESOLVED,
                                              slot.index * 16 + control)))

    def keepalive_ms(self):
        return 100.0

    def input_timing(self):
        """(hold delay, repeat interval, max per hold, chord window, long
        press, double window) in ms; the gear changer's parameters 19-25,
        and their defaults on every other kind."""
        p = self.params
        get = lambda pid, d: (p.get(pid) if self.kind == KIND_GEAR_CHANGER
                              and p.get(pid) is not None else d)
        return (10.0 * get(19, 50), 10.0 * get(20, 20), get(21, 3),
                10.0 * get(22, 6), 10.0 * get(24, 50), 10.0 * get(25, 30))

    def op_input(self, proc):
        f = proc.fields
        slot = proc.slot
        s = self.slot_of(slot)
        control, action, q = f["control_id"], f["action"], f["press_id"]
        function = f.get("function", s.control_function(control) if s else 0)
        key = (slot, control)
        newest = s.newest_press.get(control) if s else None
        g = self.gestures.get(key)
        if action == ACT_PRESSED:
            if not press_is_new(q, newest):
                return self._done(proc, BASIS_ALREADY)     # rule 3: counted
            s.newest_press[control] = q
            s.undecided.discard(control)
            if g is not None and self._double_second(g, proc):
                return
            if g is not None:
                self._gesture_end(g, cause=0)                # rule 4
            g = Gesture(slot, control, q, function, self.now, proc)
            self.gestures[key] = g
            self._gesture_start(g, proc)
            return
        if action == ACT_HELD:
            if g is None or g.press_id != q or g.released is not None:
                return self._done(proc, BASIS_ALREADY)       # rule 3
            g.last_msg = self.now
            g.held_fresh = proc.age(self.now) == 0
            g.helds.append(self.now)
            if g.momentary is not None:
                self.keep_momentary(g.momentary)
            return self._done(proc, BASIS_ALREADY)
        # released
        if g is not None and g.press_id == q:
            long_press = self._was_long(g, proc)
            g.last_msg = self.now
            g.released = self.now
            self._gesture_released(g, proc, long_press)
            return
        press_age = 10.0 * f.get("press_age_10ms", 0)
        # P, when its gesture ended undecided (_tick_gestures), is as good as
        # never seen, once: this is its last word, run or too old
        unacted = newest is not None and q == newest and control in s.undecided
        if unacted:
            s.undecided.discard(control)
        fresh = press_is_new(q, newest)
        if fresh and g is not None:
            self._gesture_newer(g)
        if (fresh or unacted) and press_age >= self.input_timing()[4] and \
                any(p == PAT_LONG for _i, p, _e in
                    self.map_entries(slot, control, function)) and \
                not (press_age <= proc.max_age_ms and
                     self._late_stop(slot, control, function)):
            # long or short can no longer be told: nothing runs, now or
            # later, and the lever is told (rule 5)
            s.undecided.discard(control)
            s.newest_press[control] = q
            return self._set(proc, EXPIRED, R_NONE)
        if (fresh or unacted) and press_age <= proc.max_age_ms:
            s.undecided.discard(control)
            s.newest_press[control] = q                      # rule 5
            g = Gesture(slot, control, q, function, self.now - press_age, proc)
            g.released = self.now
            self._short_press(g, proc)
            return
        self._done(proc, BASIS_ALREADY)

    def _void_undecided(self):
        """A stop, a lock, a fault, a mode or an override came, or a battery
        level that ends motion: no press that is still undecided, or ended
        so, runs at its late *released*. (The other rules are unchanged: an
        open gesture still acts by its own release or timer.)"""
        for g in self.gestures.values():
            g.void = True
        for s in self.used_slots():
            s.undecided.clear()

    def _own_press_kept(self, proc):
        """The press `proc` starts a rider override itself, or is what
        notices that one has run out: its own command does not void it."""
        for g in self.gestures.values():
            if g.proc is proc:
                g.void = False

    def _gesture_newer(self, g):
        """A *released* whose *pressed* was lost names a press newer than the
        one open on its control, which is over (3.4 rule 4). A first tap
        that waits for its double is whole: it acts now, before the newer
        one."""
        tap = g.waiting is not None and g.waiting.get("released_at") is not None
        if tap:
            g.waiting = None
            self._act(g, g.proc, g.entry)
        self._gesture_end(g, cause=1 if tap else 0)

    def _double_second(self, g, proc):
        """A press inside the double press window of a released first press
        (shifting 3.5, parameter 25): the double entry acts on the first
        press's procedure and the second press is used up."""
        w = g.waiting
        if w is None or not w["double"] or w.get("released_at") is None or \
                self.now - w["released_at"] >= self.input_timing()[5]:
            return False
        e = next(e for _i, p, e in w["entries"] if p == PAT_DOUBLE)
        g.waiting = None
        self._gesture_end(g, cause=1)
        self._act(g, g.proc, (e[3], e[4], e[3] >> 4))
        self._done(proc, BASIS_ALREADY)
        return True

    def _patterns_for(self, g):
        entries = self.map_entries(g.slot, g.control, g.function)
        return entries

    def _gesture_start(self, g, proc):
        entries = self._patterns_for(g)
        patterns = {p for _i, p, _e in entries}
        press = next((e for _i, p, e in entries if p == PAT_PRESS), None)
        g.entry = (press[3], press[4], press[3] >> 4) if press else None
        if press is None:
            # A chord, long or double entry adds a pattern; the press
            # itself keeps its default action (shifting 3.5)
            d = self.default_action(g.slot, g.control, g.function)
            g.entry = (d[0], d[1], 0) if d else None
        if g.entry and g.entry[0] & 0x0F == A_TRIM and g.entry[1] == 0:
            g.modifier = True                       # the adjust modifier
            return self._done(proc, BASIS_ALREADY)
        chord = self._chord_partner(g, entries)
        if chord == "done":
            return
        if chord is None:
            chord = self._chord_naming(g)   # the second control of an entry
        if patterns - {PAT_PRESS} or chord:
            g.waiting = {"long": PAT_LONG in patterns,
                         "double": PAT_DOUBLE in patterns,
                         "chord": chord, "entries": entries}
            self._set(proc, PENDING, R_WAIT_CONDITION)
            return
        self._act(g, proc, g.entry)

    def _chord_partner(self, g, entries):
        """A chord entry naming this control: if its partner is held now
        and pressed inside the window, the chord fires ('done'); otherwise
        the press waits for the partner (the entry)."""
        window = self.input_timing()[3]
        for _i, pattern, e in entries:
            if pattern != PAT_CHORD:
                continue
            partner_slot = g.slot if e[2] >> 4 == 15 else e[2] >> 4
            partner = (partner_slot, e[2] & 0x0F)
            other = self.gestures.get(partner)
            if other is not None and other.released is None and \
                    not other.chord_used and self.now - other.pressed <= window:
                g.chord_used = other.chord_used = True
                if other.waiting is not None:
                    other.waiting = None
                    self._done(other.proc, BASIS_ALREADY)
                self._act(g, g.proc, (e[3], e[4], e[3] >> 4), chord=True)
                return "done"
            return e
        # the partner's own chord entry may name this control
        for (pslot, pcontrol), other in self.gestures.items():
            if other is g or other.waiting is None or not other.waiting["chord"]:
                continue
            e = other.waiting["chord"]
            partner_slot = other.slot if e[2] >> 4 == 15 else e[2] >> 4
            if (partner_slot, e[2] & 0x0F) == (g.slot, g.control) and \
                    other.released is None and self.now - other.pressed <= window:
                g.chord_used = other.chord_used = True
                other.waiting = None
                self._act(other, other.proc, (e[3], e[4], e[3] >> 4), chord=True)
                self._done(g.proc, BASIS_ALREADY)
                return "done"
        return None

    def _chord_naming(self, g):
        """A chord entry that names this control as its second control: a
        press on it waits for the chord window too (shifting 3.5 rule 5)."""
        for e in self.input_map:
            if e is None or e[0] >> 6 != PAT_CHORD or (e[0] >> 4) & 3 != \
                    SEL_CONTROL:
                continue
            partner_slot = e[0] & 0x0F if e[2] >> 4 == 15 else e[2] >> 4
            if (partner_slot, e[2] & 0x0F) == (g.slot, g.control):
                return e
        return None

    def _was_long(self, g, proc):
        """The *released* of an open press that still waits for its long
        press says that the press was one. The time since its *pressed* came
        can be too short: that one may have waited for a standby beacon. Its
        press age is not enough either: the *released* of a tap can come late
        too. So the control must have been heard down just before (3.5)."""
        if g.waiting is None or not g.waiting["long"] or \
                g.released is not None or not g.held_fresh or \
                self.now - g.last_msg > 1.5 * self.keepalive_ms():
            return False
        least = 10.0 * proc.fields.get("press_age_10ms", 0)
        if proc.transport == TRANSPORT_RADIANT:
            least -= 100.0      # page 35 rounds the age up to the next 100 ms
        return least >= self.input_timing()[4]

    def _gesture_released(self, g, proc, long_press=False):
        if g.chord_used:
            self._done(proc, BASIS_ALREADY)
            self._gesture_end(g, cause=1)
            return
        if long_press:
            e = next(e for _i, p, e in g.waiting["entries"] if p == PAT_LONG)
            g.waiting = None
            # it is over already
            self._act(g, g.proc, (e[3], e[4], e[3] >> 4), short=True)
            self._done(proc, BASIS_ALREADY)
            self._gesture_end(g, cause=1)
            return
        if g.waiting is not None:
            w = g.waiting
            if w["double"]:
                w["released_at"] = self.now
                self._done(proc, BASIS_ALREADY)
                return                       # decided in tick()
            g.waiting = None
            self._act(g, g.proc, g.entry)
            self._done(proc, BASIS_ALREADY)
            self._gesture_end(g, cause=1)
            return
        self._done(proc, BASIS_ALREADY)
        self._gesture_end(g, cause=1)

    def _short_entry(self, slot, control, function):
        """What one short press of a control does: the press entry's action,
        or the default one with no such entry, as _gesture_start resolves a
        press that was heard."""
        entries = self.map_entries(slot, control, function)
        press = next((e for _i, p, e in entries if p == PAT_PRESS), None)
        if press is not None:
            return (press[3], press[4], press[3] >> 4)
        d = self.default_action(slot, control, function)
        return (d[0], d[1], 0) if d else None

    def _late_stop(self, slot, control, function):
        """The short press stops the motion. That one runs all the same: a
        stop that comes late does less harm than one that does not come."""
        entry = self._short_entry(slot, control, function)
        return entry is not None and entry[0] & 0x0F == A_STOP

    def _short_press(self, g, proc):
        """Rule 5: a *released* for a press never seen is one short press."""
        entry = self._short_entry(g.slot, g.control, g.function)
        if entry and entry[0] & 0x0F == A_MOMENTARY:
            return self._done(proc, BASIS_ALREADY)
        self._act(g, proc, entry, short=True)

    def _gesture_end(self, g, cause):
        key = (g.slot, g.control)
        if self.gestures.get(key) is g:
            del self.gestures[key]
        if g.momentary is not None:
            self.end_momentary(g.momentary, cause)
            g.momentary = None

    def _act(self, g, proc, entry, short=False, chord=False):
        """Run a map entry's action on a procedure (16.3 byte 3)."""
        if entry is None:
            self.input_without_action(g, proc)
            return
        action, value, target = entry[0] & 0x0F, entry[1], entry[2]
        if self._input_overridden(proc, action):
            return self._set(proc, BLOCKED, R_OVERRIDDEN)
        if target not in (0, None):
            return self.forward_action(g, proc, action, value, target)
        if action == A_NOTHING:
            self.input_without_action(g, proc)
            return
        if action == A_MOMENTARY:
            if short:
                return self._done(proc, BASIS_ALREADY)
            g.momentary = proc
            return self.start_momentary(proc)
        if any(other.modifier and other.slot == g.slot and other.released is None
               for other in self.gestures.values()) and action == A_STEP:
            action, value = A_TRIM, value
        self.run_action(proc, action, value, g=g)
        if action == A_STEP and not short:
            g.steps = 1
            g.last_step = self.now

    def _input_overridden(self, proc, action):
        """An input ranks as its sender (section 8): the action it resolves
        to is refused during a rider override like a direct command of a
        lower rank. Stop and no action are not refused."""
        return action not in (A_NOTHING, A_STOP) and \
            proc.rank < RANK_RIDER and self._override_active()

    def input_without_action(self, g, proc):
        self._done(proc, BASIS_ALREADY)

    def forward_action(self, g, proc, action, value, target):
        self._set(proc, FAILED, R_MEMBER_MISSING)

    def run_action(self, proc, action, value, g=None):
        """An input's action on this component (the kind does the work)."""
        sval = value - 256 if value >= 128 else value
        if action == A_STEP:
            return self.do_step(proc, sval)
        if action == A_GOTO:
            return self.do_goto(proc, value)
        if action == A_TOGGLE:
            return self.do_toggle(proc)
        if action == A_TRIM:
            return self.do_trim(proc, sval)
        if action == A_MODE:
            if value not in self.modes:
                return self._set(proc, REJECTED, R_NOT_SUPPORTED)
            if self._set_mode(value, proc.slot, proc.reason_class):
                self.on_mode_changed()
            return self._done(proc)
        if action == A_PRESET:
            proc.fields = dict(proc.fields, preset=value)
            return self.op_apply_preset(proc)
        if action == A_STOP:
            self._void_undecided()
            self.stop_ended = False
            self.op_stop(proc)
            # as the command: it is done at once, so noted here
            proc.ended_nothing = not self.stop_ended
            self._override_note(proc)
            return
        if action == A_FRONT_TOGGLE:
            return self.do_front_toggle(proc)
        self._set(proc, REJECTED, R_NOT_SUPPORTED)

    def do_step(self, proc, n):
        self._set(proc, REJECTED, R_NOT_SUPPORTED)

    def do_goto(self, proc, value):
        self._set(proc, REJECTED, R_NOT_SUPPORTED)

    def do_toggle(self, proc):
        self._set(proc, REJECTED, R_NOT_SUPPORTED)

    def do_trim(self, proc, n):
        self._set(proc, REJECTED, R_NOT_SUPPORTED)

    def do_front_toggle(self, proc):
        self._set(proc, REJECTED, R_NOT_SUPPORTED)

    def start_momentary(self, proc):
        self._set(proc, REJECTED, R_NOT_SUPPORTED)

    def keep_momentary(self, proc):
        pass

    def end_momentary(self, proc, cause):
        pass

    def _tick_gestures(self):
        hold_delay, repeat, max_per_hold, chord_w, long_t, double_w = \
            self.input_timing()
        gone = GESTURE_INTERVALS * self.keepalive_ms()
        for g in list(self.gestures.values()):
            w = g.waiting
            if w is not None:
                if w.get("released_at") is not None:
                    if self.now - w["released_at"] >= double_w:
                        g.waiting = None
                        self._act(g, g.proc, g.entry)
                        self._gesture_end(g, cause=1)
                    continue
                if w["long"] and g.released is None and \
                        self.now - g.pressed >= long_t:
                    e = next(e for _i, p, e in w["entries"] if p == PAT_LONG)
                    g.waiting = None
                    self._act(g, g.proc, (e[3], e[4], e[3] >> 4))
                    g.entry = None
                    continue
                if w["chord"] and not w["long"] and not w["double"] and \
                        self.now - g.pressed >= chord_w:
                    g.waiting = None
                    self._act(g, g.proc, g.entry)
                    continue
            if g.released is None and self.now - g.last_msg >= gone:
                # still waiting for a long or a double press: it did nothing.
                # A chord can no longer take it: the longest chord window
                # (200 ms) is shorter than `gone`. The mark is read against
                # P, so only P may leave it.
                if w is not None and not g.void:
                    s = self.slot_of(g.slot)
                    if s is not None and g.control < 16 and \
                            s.newest_press.get(g.control) == g.press_id:
                        s.undecided.add(g.control)
                self._gesture_end(g, cause=2)
                continue
            # hold-repeat (shifting 3.5 rule 2): a press entry's step
            if g.entry and g.entry[0] & 0x0F == A_STEP and g.waiting is None \
                    and g.released is None and g.steps and \
                    g.steps < max_per_hold and \
                    self.now - g.pressed >= hold_delay and \
                    self.now - g.last_step >= repeat and self.can_repeat():
                fresh = [t for t in g.helds if t > g.last_step]
                if fresh:
                    g.helds = [t for t in g.helds if t > fresh[0]]
                    g.steps += 1
                    g.last_step = self.now
                    value = g.entry[1]
                    self.repeat_step(g, value - 256 if value >= 128 else value)

    def can_repeat(self):
        return self.motion is None

    def repeat_step(self, g, n):
        """A hold-repeat step: an internal procedure of the press's slot."""
        proc = Procedure(slot=g.slot, number=g.proc.number, opcode=OP_INPUT,
                         cls=CLS_INPUT, transport=g.proc.transport,
                         fields=dict(g.proc.fields), arrived=self.now,
                         max_age_ms=g.proc.max_age_ms, rank=g.proc.rank,
                         reported=True)
        if self._input_overridden(proc, A_STEP):
            return
        self.do_step(proc, n)

    # ------------------------------------------------------------------
    # Communication loss (9), battery (12.13)
    # ------------------------------------------------------------------

    def _comm_loss_due(self):
        """*Safe position after T* is declared, and T has passed with no
        controller whose role may command motion heard. With none paired
        and heard there is none to lose, and nothing moves (owner rulings
        115 and 121); but a fan stops when its last one is removed."""
        t = self.param(P_COMM_LOSS_T)
        return self.param(P_COMM_LOSS_BEHAVIOUR) == COMM_SAFE_AFTER_T and \
            t is not None and t != 0xFFFF and \
            self.now - self.last_rider_heard >= 1000.0 * t and \
            (self.comm_loss_once_heard or
             any(s.heard and permission(s.role, CLS_MOTION) == YES
                 for s in self.used_slots()))

    def _comm_loss_ready(self):
        """The communication-loss fallback is due and has not run (9)."""
        return not self.at_fallback and not self.comm_loss_acted and \
            not self.locked and self._comm_loss_due()

    def _tick_comm_loss(self):
        if self.teach is not None or not self._comm_loss_ready():
            return                      # 16.6: in teach it waits
        self.at_fallback = True
        self.comm_loss_acted = True
        self.log_event(EV_FALLBACK, [0, COMM_SAFE_AFTER_T])
        self.fallback()
        self.state_page_changed()

    def fallback_finishes(self):
        """At its fallback, or on the way there, under a critical battery:
        the bit stays, so no command ends the move part way, not STOP, HOLD
        or LOCK (9, owner rulings 2026-12-27)."""
        return self.at_fallback and self.battery_critical()

    def left_fallback(self):
        """Called when a command, the component's own automation or the
        rider's control at the component moves it away from its fallback, or
        ends the move there part way: it is no longer *at fallback* (9;
        owner rulings 83, 88 and 89, 2026-12-22). A critical
        battery keeps the bit (ruling 43). The communication-loss rule does
        not run a second time for the same silence. True when the bit
        cleared."""
        if not self.at_fallback or self.battery_critical():
            return False
        self.at_fallback = False
        if self._comm_loss_due():
            # T ran out while the battery held it at its fallback: there
            # was nothing left to do, and there is not now
            self.comm_loss_acted = True
        return True

    def fallback(self):
        pass

    def set_battery(self, percent):
        if self.battery_unknown:
            self.battery_unknown = False
            self.clear_fault(BATTERY_FAULT_NO_READING)
        self.battery = percent
        # owner ruling 43: the component acts when the battery becomes low
        # and again when it becomes critical, not at every reading, so a
        # rider who overrode a low-battery fallback is not overruled by the
        # next reading of the same level; a level that recovers acts again
        # when it falls
        level = 2 if self.battery_critical() else \
            1 if self.battery_low() else 0
        acted = self.battery_acted
        self.battery_acted = level
        if level > acted:
            self._end_motion_for(R_BATTERY)
            self.on_low_battery()

    def battery_unavailable(self):
        """The battery's reading is lost while the component runs (its
        sensor failed): owner ruling 2026-12-19. The component keeps
        working and refuses nothing for it (the low-battery rule of 9 and
        12.13 does not fire: the level is unknown, not low), but reports a
        LOW battery so a head unit prompts "check battery": page 82 with
        the level unknown and the battery status *low*, and a notice on
        page 53 (battery, no signal) that says why. A level heard again
        ends it. Only a battery-powered component calls it: one that never
        heard a level (a sensor dead at boot) becomes battery-powered."""
        # again while unknown: the notice back if a CLEAR_FAULT took it
        # (the reading is still lost), else nothing (raise_fault keeps one)
        self.battery_unknown = True
        self.battery = 0xFF
        self.battery_acted = 0      # unknown is neither low nor critical
        self.raise_fault(*BATTERY_FAULT_NO_READING[:3], degraded=False)

    def battery_low(self):
        return self.battery is not None and self.battery < self.low_battery

    def critical_threshold(self):
        """Owner ruling 45: the critical threshold in force, %. The
        manufacturer's critical_battery, clamped below low_battery (to low
        - 1, and to 1 when low is 1): clamped, not refused, because low can
        change at run time (parameter 26). None (not set): low // 2, at
        least 1 when low is at least 1, read at each use so it follows a
        changed low."""
        low = self.low_battery
        if self.critical_battery is None:
            return 1 if low == 1 else low // 2
        top = low - 1 if low > 1 else low
        return min(self.critical_battery, top)

    def battery_critical(self):
        """Owner ruling 43: a battery so low it is likely to fail the
        action (common page 82's *critical*), below critical_threshold()
        and always low too. A lost reading (0xFF) is neither: ruling 4."""
        return self.battery_low() and self.battery < self.critical_threshold()

    def battery_warns(self):
        """Owner ruling 44: low but not critical, the warning level. Every
        kind takes the rider's moves; the maker's automation is refused."""
        return self.battery_low() and not self.battery_critical()

    def on_low_battery(self):
        pass

    # ------------------------------------------------------------------
    # Time
    # ------------------------------------------------------------------

    def tick(self):
        """Run everything that is due at clock.now."""
        if self.window != WINDOW_CLOSED and self.now >= self.window_until:
            self._close_window()
        if self.teach is not None and self.now - self.teach_t >= TEACH_TIMEOUT_MS:
            self._teach_end(written=False)
        self._override_active()
        self._tick_gestures()
        self._tick_comm_loss()
        self.s28.tick(self)
        # 14.1: a command past its maximum age expires before the kind's
        # tick could start it
        self._expire_waiting()
        self.tick_kind()

    def tick_kind(self):
        pass

    def _expire_waiting(self):
        """Step 7 of 14.1: a pending command older than its maximum age
        (age so far at arrival plus its wait) ends *expired*."""
        for proc in self.pending_procedures():
            if proc.state == PENDING and proc.age(self.now) > proc.max_age_ms:
                self.on_expire(proc)
                self._set(proc, EXPIRED, R_NONE)

    def pending_procedures(self):
        return [g.proc for g in self.gestures.values()
                if g.waiting is not None and not g.proc.terminal]

    def on_expire(self, proc):
        for g in self.gestures.values():
            if g.proc is proc:
                g.waiting = None

    def advance(self, ms, step=5.0):
        """Move the clock by `ms` in steps of `step`, ticking each step."""
        end = self.now + ms
        while self.now < end:
            self.clock.advance(min(step, end - self.now))
            self.tick()

    # ------------------------------------------------------------------
    # Section 28.1: the beacon's room and frame 0 from the component's
    # state (the window's state machine is in tools/ant_section28.py)
    # ------------------------------------------------------------------

    def room_for(self, role):
        """Slots still free for a role after the room kept by role."""
        free = sum(1 for s in self.slots if s is None)
        needed = 0
        for keep_role, count in self.room.items():
            if keep_role != role:
                have = sum(1 for s in self.used_slots() if s.role == keep_role)
                needed += max(0, count - have)
        return max(0, free - needed)

    def _pairing_role_now(self):
        return ROLE_RIDER if self.window == WINDOW_REMOTE else ROLE_CONFIG_APP

    def pairing_beacon(self):
        left = 0 if self.window_until is None else max(
            0, int((self.window_until - self.now) // 1000))
        return encode_pairing_beacon({
            "kind": self.kind, "window": self.window,
            "has_ble": int(self.has_ble),
            "x_auth": int(bool(self.s28.x_auth_declared(self))),
            "position": self.position_decl & 0xFFFF,
            "room": min(0xFF, self.room_for(self._pairing_role_now())),
            "remaining_s": min(0xFF, left)})

    def observer_period_ms(self):
        """The period an observer counts messages by (the standby grid's
        for the kinds that sleep on it)."""
        if self.kind in STANDBY_GRID_KINDS:
            return period_ms(PERIOD_STANDBY)
        return period_ms(CHANNEL_PERIODS.get(self.kind, 8192))

    # ------------------------------------------------------------------
    # RadiANT: receive (14)
    # ------------------------------------------------------------------

    def _rate_ok(self):
        while self._verify_times and self.now - self._verify_times[0] >= 1000.0:
            self._verify_times.popleft()
        if len(self._verify_times) >= RATE_CAP:
            self.rate_capped = min(0xFC, self.rate_capped + 1)  # 20.2
            return False
        self._verify_times.append(self.now)
        return True

    def radiant_receive(self, data):
        """A frame from a controller in a reply slot (14.1, 14.4, 22)."""
        data = bytes(data)
        self._trace("radiant", "rx", data[0] if data else None, data)
        if not self.has_radiant or not data:
            return None
        if len(data) == 24 and data[0] == PAGE_COMMAND:
            return self._rx_command(data)
        if len(data) == 8 and data[0] == PAGE_INPUT:
            return self._rx_ri(data)
        if len(data) == 8 and data[0] == PAGE_PAIRING_REPLY:
            return self.s28.receive(self, data)
        if len(data) == 8 and data[0] == PAGE_REQUEST:
            req = decode_page(self.kind, data)
            if req.get("command_type") != REQ_DATA_PAGE:
                return None               # a bare record request is ignored
            pages = self.requested_pages(req, private=False) or []
            for _ in range(max(1, req.get("times", 1))):
                for page in pages:
                    self.public_q.append(page)
        return None

    def _rx_command(self, data):
        index = data[1] & 0x0F
        slot = self.slot_of(index)
        if slot is None or slot.transport != TRANSPORT_RADIANT:
            self.failed_total = min(0xFFFFFC, self.failed_total + 1)
            return None
        counter = from_le(data[3:7])
        if data[2] != self.session_id & 0xFF:
            if not self.s28.stale_answer_allowed(self):
                return None                 # 28.2.6: one window in 4W
            page = encode_page(0, {"state": REJECTED, "slot": index,
                                   "procedure": counter & 0xFFFF,
                                   "reason": R_STALE_SESSION, "progress": 0xFF,
                                   "remaining": 0xFF, "seq": self.seq,
                                   "reason_class": CR_NONE}, page=PAGE_STATUS)
            # one whole clear window of page 48 and this answer (14.1
            # check 3, 28.2.6): see _stale_pick
            self._stale = {"page": page, "on": False, "left": STALE_MESSAGES,
                           "end": 0, "i": 0}
            return None
        if not self._rate_ok():
            return None
        if not verify_command_burst(slot.k_sess, self.device_type, self.devnum,
                                    self.session_id, data):
            slot.failed_tags = min(0xFFFFFC, slot.failed_tags + 1)
            self.failed_total = min(0xFFFFFC, self.failed_total + 1)
            return None
        if counter in slot.results:
            proc = slot.results[counter]
            self.tagged_q.append((index, counter, self._page33(proc)))
            return proc
        if slot.last_counter is not None and counter <= slot.last_counter:
            return None
        slot.last_counter = counter
        age0 = 2520.0 if data[7] >= MAX_AGE_SO_FAR else 10.0 * data[7]
        default = 10.0 * self.param(P_DEFAULT_MAX_AGE)
        fields = decode_control_point(self.kind, data[8:16], radiant=True)
        proc = self._command(index, TRANSPORT_RADIANT, fields, counter=counter,
                             age0_ms=age0,
                             max_age_ms=max_age_ms(data[1] >> 4, default))
        slot.remember(counter, proc)
        return proc

    def ri_max_age_ms(self):
        return max(1000.0, 4 * self.standby_interval_ms())

    def standby_interval_ms(self):
        return 250.0

    def _rx_ri(self, data):
        if not self._rate_ok():
            return None
        head = decode_ri(data)
        for slot in self.used_slots():
            if slot.transport != TRANSPORT_RADIANT or \
                    permission(slot.role, CLS_INPUT) == NO:
                continue
            for counter in list(slot.results):
                if counter & 0xFFF == head["counter_lo"] and encode_ri(
                        slot.k_sess, self.device_type, self.devnum,
                        self.session_id, slot.index, head["control_id"],
                        head["action"], head["press_lo"], counter,
                        head["age_code"]) == data:
                    proc = slot.results[counter]
                    self.tagged_q.append((slot.index, counter, self._page33(proc)))
                    return proc
            last = -1 if slot.last_counter is None else slot.last_counter
            counter = ri_full_counter(head["counter_lo"], last)
            if encode_ri(slot.k_sess, self.device_type, self.devnum,
                         self.session_id, slot.index, head["control_id"],
                         head["action"], head["press_lo"], counter,
                         head["age_code"]) != data:
                continue
            return self._ri_accepted(slot, head, counter)
        self.failed_total = min(0xFFFFFC, self.failed_total + 1)
        return None

    def _ri_accepted(self, slot, head, counter):
        slot.last_counter = counter
        control, action = head["control_id"], head["action"]
        g = self.gestures.get((slot.index, control))
        open_press = g.press_id if g is not None else None
        press = ri_press_id(head["press_lo"], action,
                            slot.newest_press.get(control), open_press)
        age = 100.0 * head["age_code"]
        fields = {"opcode": OP_INPUT, "request_sequence": counter & 0xFF,
                  "control_id": control,
                  "function": slot.control_function(control),
                  "action": action, "press_id": press,
                  "press_age_10ms": min(0xFC, int(age // 10)) if
                  action == ACT_RELEASED else 0}
        proc = self._command(slot.index, TRANSPORT_RADIANT, fields,
                             counter=counter,
                             age0_ms=0.0 if action == ACT_RELEASED else age,
                             max_age_ms=self.ri_max_age_ms())
        slot.remember(counter, proc)
        return proc

    # ------------------------------------------------------------------
    # RadiANT: transmit (13.3)
    # ------------------------------------------------------------------

    def page48(self):
        return encode_page(self.kind, {"kind": self.kind,
                                       "session_id": self.session_id,
                                       "config_rev": self.config_rev,
                                       "state_rev": self.state_rev},
                           page=PAGE_DISCOVERY)

    def policy_fields(self):
        return {"pairing_policy": self.param(P_PAIRING_POLICY),
                "button_window": 1, "app_route": int(self.has_ble),
                "ble_level4": int(self.ble_level4), "has_ble": int(self.has_ble),
                "has_radiant": int(self.has_radiant),
                "x_auth": int(bool(self.s28.x_auth_declared(self))),
                "open_role": self.open_role,
                "latency_radiant": self.latency[0] if self.has_radiant
                else LATENCY_ABSENT,
                "latency_ble": self.latency[1] if self.has_ble else LATENCY_ABSENT,
                "comm_loss": self.comm_loss_declared(),
                "t_s": self.param(P_COMM_LOSS_T)
                if self.param(P_COMM_LOSS_BEHAVIOUR) == COMM_SAFE_AFTER_T
                else 0xFFFF}

    def comm_loss_declared(self):
        return self.param(P_COMM_LOSS_BEHAVIOUR)

    def command_bitmaps(self):
        ops = self.command_set()
        return _bit_set(ops, 0), _bit_set(ops, 0x10), _bit_set(ops, 0x20)

    def page49(self, sub):
        if sub == 0:
            f = {"features": self.features, "profile_version": 1,
                 "table_size": self.table_size}
        elif sub == 1:
            f = self.policy_fields()
        elif sub == 3:
            f = dict(self.s28.subpage3(self))
        else:
            a, b, c = self.command_bitmaps()
            f = {"set_00": a, "set_10": b, "set_20": c}
        f["subpage"] = sub
        return encode_page(self.kind, f, page=PAGE_DISCOVERY_2)

    def authority_slot(self):
        if self.override is not None:
            return self.override["slot"] & 0xFF
        if self.motion is not None:
            return self.motion.slot & 0xFF
        return 0xFF

    def page52(self, row=0xFF):
        if row == 0xFF:
            return encode_page(self.kind, {
                "row": 0xFF, "activity": self.activity,
                "used": len(self.used_slots()), "total": self.table_size,
                "authority": self.authority_slot(), "window": self.window},
                page=PAGE_SESSIONS)
        s = self.slots[row]
        return encode_page(self.kind, {
            "row": row, "role": s.role, "transport": s.transport,
            "session_active": int(s.session_active),
            "description_held": int(s.desc_held), "key_id_lo": s.row_id(),
            "battery": s.battery, "battery_status": s.battery_status,
            "description_rev": 0xFF if s.desc_revision is None
            else s.desc_revision}, page=PAGE_SESSIONS)

    def page53_faults(self, empty=False):
        if empty:
            return encode_page(self.kind, {"record_type": 0, "index": 0,
                                           "count": 0, "severity": 0xFF,
                                           "part": 0xFF, "failure": 0xFF,
                                           "maker_code": 0xFF},
                               page=PAGE_FAULTS)
        return [encode_page(self.kind, {
            "record_type": 0, "index": i, "count": len(self.faults),
            "severity": r[0], "part": r[1], "failure": r[2],
            "maker_code": r[3]}, page=PAGE_FAULTS)
            for i, r in enumerate(self.faults[:15])]

    def page53_failed(self):
        pages = [encode_page(self.kind, {"record_type": 1, "slot": 0xFF,
                                         "failed": self.failed_total,
                                         "rate_capped": self.rate_capped},
                             page=PAGE_FAULTS)]
        for s in self.used_slots():
            if s.transport == TRANSPORT_RADIANT:
                # byte 6 is the total row's only: 0xFF in a slot row (20.2)
                pages.append(encode_page(self.kind, {
                    "record_type": 1, "slot": s.index, "failed": s.failed_tags,
                    "rate_capped": 0xFF}, page=PAGE_FAULTS))
        return pages

    def declarations(self):
        """The page 57 records, common then the kind's."""
        # FC 2.12: bytes 2-3 the scheme, then the position in it; the
        # beacon and the service data carry the same two bytes (LE)
        recs = [encode_page(self.kind,
                            {"id": 1, "scheme": self.position_decl & 0xFF,
                             "position": (self.position_decl >> 8) & 0xFF},
                            page=PAGE_DECLARATION),
                # A 12.13, A 21 decl 4: battery None is a mains component,
                # which declares mains (2), not unknown
                encode_page(self.kind, {"id": 4, "source": 2 if
                                        self.battery is None else 1,
                                        "page82": int(self.battery is not None)},
                            page=PAGE_DECLARATION)]
        if self.activity_gated:
            recs.append(encode_page(self.kind, {
                "id": 2, "own_wheel": 0, "own_imu": 0, "bound_speed": 0,
                "confirm_action": 1, "hold_s": self.param(P_STATIONARY_HOLD)},
                page=PAGE_DECLARATION))
        for did, fields in self.kind_declarations():
            recs.append(encode_page(self.kind, dict(fields, id=did),
                                    page=PAGE_DECLARATION))
        return recs

    def kind_declarations(self):
        return []

    def common_page(self, page):
        if page == PAGE_MANUFACTURER:
            return bytes([80, 0xFF, 0xFF, 1, 0xFF, 0x00, 0x01, 0x00])
        if page == PAGE_PRODUCT:
            return bytes([81, 0xFF, 0xFF, 1]) + le(self.devnum, 4)
        level = 0xFF if self.battery is None else self.battery
        # A lost reading: the level unknown, the status *low* (bits 4-6 of
        # byte 7, common page 82's 4), so a display says "check battery".
        status = 0xCF if self.battery_unknown else 0xFF
        return bytes([82, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, level, status])

    def kind_page(self, page):
        """A kind page's bytes (the state page and its extended pages)."""
        return None

    def kind_rotation(self, n):
        """The kind page for message n: page 1 most messages."""
        return 1

    def page1(self):
        page = bytearray(self.kind_page(1))
        page[7] = self.s28.page1_byte7(self, bytes(page)) & 0xFF
        return self.s28.frozen_page1(self, bytes(page))
        return bytes(page)

    def _cadence_page(self, n):
        m = n % 121
        return {20: 80, 80: 80, 40: 81, 100: 81, 60: 82, 110: 82}.get(m)

    def _discovery_page(self):
        k = self.discovery_count
        self.discovery_count += 1
        if k % 2 == 0:
            return self.page48()
        if k % 4 == 3 and self.s28.subpage3(self):
            return self.page49(3)          # one message in 256 (28.2.3)
        cycle = [self.page49(0), self.page49(1), self.page49(2)] + \
            self.declarations()
        i = self.discovery_cycle % len(cycle)
        self.discovery_cycle += 1
        return cycle[i]

    discovery_count = 0
    discovery_cycle = 0
    _removed_keys = {}
    _last_stale_msg = None
    _stale = None
    _discovery_due = 0
    _cadence_due = None
    _fault_due = False

    def _pick(self, n):
        """The page of message n and the slot it is tagged to, if any."""
        if self.wake48:
            self.wake48 = False
            return self.page48(), None, None
        if self.wake493:
            self.wake493 = False
            if self.s28.subpage3(self):
                return self.page49(3), None, None
        got = self.s28.pick(self, n)
        if got is not None:
            return got, None, None
        self._pick_due(n)           # due, whatever goes in this message
        if self.tagged_q:
            slot, counter, page = self.tagged_q.popleft()
            return page, slot, counter
        if self.public_q:
            return self.public_q.popleft(), None, None
        for q in (self.status_q, self.event_q):
            if q:
                item = q[0]
                item[1] -= 1
                if item[1] <= 0:
                    q.popleft()
                return item[0], None, None
        if not self.s28.routine_allowed(self, n):
            return self.page1(), None, None   # due pages wait (28.2.6)
        if self._discovery_due:
            self._discovery_due -= 1
            return self._discovery_page(), None, None
        if self._cadence_due:
            page = self._cadence_due.popleft()
            if page != PAGE_BATTERY or self.battery is not None:
                return self.common_page(page), None, None
        if self.faults and n % 32 == 15:
            return self.page53_faults()[(n // 32) % len(self.faults)], None, None
        page = self.kind_rotation(n)
        data = self.page1() if page == 1 else self.kind_page(page)
        return data, None, None

    def _pick_due(self, n):
        """What message n makes due in _pick's schedule (a discovery page
        each 64 messages, the cadence pages), for a kind that sends its
        own page in n's place and keeps these for later (the brake's page
        1 while applied)."""
        if n % 64 == 63:
            self._discovery_due += 1
        cad = self._cadence_page(n)
        if cad is not None:
            if self._cadence_due is None:
                self._cadence_due = collections.deque()
            if self._cadence_due.count(cad) < 2:    # one cycle's worth owed
                self._cadence_due.append(cad)

    def _stale_pick(self):
        """A stale-session answer's whole clear window (14.1 check 3,
        28.2.6): page 48 and the answer alternate, nothing else, for W
        message periods starting at a window boundary with X_AUTH, else
        for 4 consecutive messages. X_AUTH that comes on inside those 4
        ends them ("end" is still 0), as in the C core."""
        st = self._stale
        if st is None:
            return None
        aligned = self.s28.stale_window_index(self)
        if aligned is not None:
            m, w = aligned
            if not st["on"]:
                if m % w:
                    return None
                st["on"], st["end"] = True, m + w
            elif m >= st["end"] or m < st["end"] - w:
                self._stale = None
                return None
        else:
            if st["left"] <= 0:
                self._stale = None
                return None
            st["on"] = True
            st["left"] -= 1
        page = self.page48() if st["i"] % 2 == 0 else st["page"]
        st["i"] += 1
        return page

    def radiant_message(self):
        """The next message of the broadcast (one per channel period)."""
        self.tick()
        n = self.msg_index
        self.msg_index += 1
        stale = self._stale_pick()
        if stale is not None:
            page, slot, counter = stale, None, None
        else:
            page, slot, counter = self._pick(n)
        if slot is not None:
            return self._tagged_tx(slot, counter, page) or \
                self.radiant_message()
        return self._send_page(page)

    def _send_page(self, page):
        self.s28.note_sent(self, page)
        self._trace("radiant", "tx", page[0], page)
        return RadiantTx([page], page[0], None)

    def _tagged_tx(self, slot, counter, page):
        """The page and its tag packet, or None with no key left for it."""
        s = self.slot_of(slot)
        k_sess = s.k_sess if s is not None else \
            self._removed_keys.get(slot)       # its own removal's answer
        if k_sess is None:
            return None
        packets = [page[:8], encode_tagged_page(
            k_sess, self.device_type, self.devnum, self.session_id, slot,
            counter, page[:8])[8:16]]
        self.s28.note_sent(self, page)
        for p in packets:
            self._trace("radiant", "tx", page[0], p)
        return RadiantTx(packets, page[0], slot)

    @property
    def standby(self):
        if self.s28.keeps_awake(self):
            return False
        return self.now >= self.awake_until

    def page60_over(self):
        """What page 60 carries has changed (the window ended, its result is
        out, the root was replaced): the frame held is stale."""
        if self.held_page == PAGE_PAIRING:
            self.held_page, self.held_left = None, 0

    def _step_over(self):
        """What ends the step of the page held before its 30 slots are over."""
        if self.wake48:
            return True
        if self.held_page == PAGE_PAIRING:
            return False            # a key set needs each of its frames whole
        stale = self._stale is not None and self._stale["on"]
        if self.held_page < 32:     # the state gives way to anything queued
            return bool(self.public_q or self.status_q or self.event_q or
                        stale)
        index = self.s28.stale_window_index(self)
        if index is not None:       # X_AUTH: a message is one index period
            if index[0] != self.held_m:
                return True
            if self.s28.page1_sent(self):
                return False
        if stale:
            return False            # a clear window: nothing else goes in it
        # new state goes out in the next slot (radiant-shifting.md 5.1)
        return bytes(self.kind_page(1)) != self.sent_page1

    def _hold(self, tx):
        index = self.s28.stale_window_index(self)
        self.held_page, self.held_left = tx.page, STANDBY_EVERY - 1
        self.held_m = index[0] if index is not None else None
        self.held_frame = tx.packets[0]
        return tx

    def radiant_slot(self):
        """One slot of the standby grid (dropper, suspension, gear changer):
        None in a slot that standby leaves out. A message is a step of 30
        slots: its page goes out in each of them, so a receiver at 8190
        counts meets it whichever slot it listens to. A tagged answer takes
        one slot out of the step; new state does not wait for its end."""
        self.tick()
        i = self.slot_index
        self.slot_index += 1
        if self.standby and i % STANDBY_EVERY:
            if self.held_left > 0:          # the hold counts physical slots:
                self.held_left -= 1         # one message per 30-slot step
            return None
        while self.tagged_q:
            slot, counter, page = self.tagged_q.popleft()
            tx = self._tagged_tx(slot, counter, page)
            if tx is not None:
                return tx
        over = self.held_page is None or self.held_left <= 0 or \
            self._step_over()
        stale = self._stale is not None and self._stale["on"]
        if over and self.held_page is not None and self.held_page >= 32 and \
                self.held_left > 0 and not self.wake48 and not stale:
            raw = bytes(self.kind_page(1))
            if raw != self.sent_page1:      # cut short by new state
                self.sent_page1 = raw
                page = self.page1()
                self._trace("radiant", "tx", page[0], page)
                return self._hold(RadiantTx([page], page[0], None))
        if not over:
            self.held_left -= 1
            if self.held_page >= 32:
                return self._send_page(self.held_frame)   # the same frame
            page = None if self.held_page == 1 else \
                self.kind_page(self.held_page)
            if not page:
                self.sent_page1 = bytes(self.kind_page(1))
                page = self.page1()
            self._trace("radiant", "tx", page[0], page)
            return RadiantTx([page], page[0], None)
        tx = self.radiant_message()
        if tx.tagged_to is not None:
            return tx                       # a kind's own tagged page
        if tx.page == 1:
            self.sent_page1 = bytes(self.kind_page(1))
        return self._hold(tx)

    # ------------------------------------------------------------------
    # BLE (10.2, 23)
    # ------------------------------------------------------------------

    def ble_connect(self, address, bonded=False, encrypted=False, level=1,
                    mtu=23):
        """A link from `address`; a bonded peer whose slot exists is
        encrypted at once (its bond is in the table)."""
        handle = self._next_conn
        self._next_conn += 1
        slot = self._ble_slot(address)
        if bonded and slot is None:
            bonded = encrypted = False
            level = 1
        conn = BleConn(handle, address, bonded, encrypted, level, mtu)
        self.conns[handle] = conn
        return handle

    def _ble_slot(self, address):
        for s in self.used_slots():
            if s.transport == TRANSPORT_BLE and s.address == address:
                return s
        return None

    def ble_pair(self, conn, level=2, role=None):
        """Bond on `conn` (LE Secure Connections). Inside a window the slot
        takes the window's role; under open pairing the declared role.
        Returns the slot index or a negative refusal reason."""
        c = self.conns[conn]
        route = ROUTE_WINDOW if self.window != WINDOW_CLOSED else ROUTE_OPEN
        role = self._pairing_role(route, role)
        # 10.2: with level 4 for everything, a bond below it is refused
        # (and deleted) like a legacy one
        if role is None or (self.ble_l4_all and level < 4):
            self.log_event(EV_PAIRING_REFUSED, [0xFF, R_NOT_PERMITTED,
                                                TRANSPORT_BLE])
            return -R_NOT_PERMITTED
        got = self._add_slot(role, TRANSPORT_BLE, route, address=c.address,
                             identity=c.address)
        if isinstance(got, int):
            return -got
        c.bonded = c.encrypted = True
        c.level = level
        if route == ROUTE_WINDOW:
            self._close_window()
        return got.index

    def ble_disconnect(self, conn):
        c = self.conns.pop(conn, None)
        if c is None:
            return
        slot = self._ble_slot(c.address)
        if slot is not None:
            for g in list(self.gestures.values()):
                if g.slot == slot.index and g.momentary is not None:
                    self.end_momentary(g.momentary, 7)
                    g.momentary = None
            self.on_link_lost(slot.index)

    def on_link_lost(self, slot):
        pass

    def _indicate(self, conn, char, value):
        self._ble_send(conn, char, bytes(value))

    def _notify(self, conn, char, value):
        self._ble_send(conn, char, bytes(value))

    ble_too_long = 0

    def ble_fits(self, conn, n):
        """True when `n` bytes fit one notification on `conn` (23.2)."""
        c = self.conns.get(conn)
        return c is not None and n + 3 <= c.mtu

    def ble_mtu(self, conn, mtu):
        """The link's ATT_MTU after an exchange."""
        c = self.conns.get(conn)
        if c is not None:
            c.mtu = max(BLE_MTU_MIN, mtu)

    def _ble_send(self, conn, char, value):
        """23.2: a value every link holds goes as it is (to `conn`, or to
        every subscriber when None); a longer one to every subscriber goes
        link by link to the links whose ATT_MTU holds it, and one to a link
        that cannot hold it is not sent."""
        if len(value) > BLE_VALUE_MIN:
            if conn is None:
                for h in sorted(self.conns):
                    if self.ble_fits(h, len(value)):
                        self.ble_out.append(BleTx(h, char, value))
                self._trace("ble", "tx", char, value)
                return
            if conn in self.conns and not self.ble_fits(conn, len(value)):
                self.ble_too_long += 1
                return
        self.ble_out.append(BleTx(conn, char, value))
        self._trace("ble", "tx", char, value)

    def _status_record(self, code):
        if code == ST_SESSIONS:
            f = {"activity": self.activity, "used": len(self.used_slots()),
                 "total": self.table_size, "authority": self.authority_slot(),
                 "window": self.window}
        elif code == ST_MODE:
            f = {"mode": self.mode, "lock": self.lock_state(),
                 "slot": self.authority_slot()}
        elif code == ST_REVISIONS:
            f = {"session_id": self.session_id, "config_rev": self.config_rev,
                 "state_rev": self.state_rev}
        elif code == ST_FAULTS:
            r = self.faults[0] if self.faults else (0xFF, 0xFF, 0xFF, 0xFF)
            f = {"count_index": len(self.faults) << 4, "severity": r[0],
                 "part": r[1], "failure": r[2], "maker_code": r[3]}
        else:
            return
        f["code"] = code
        if getattr(self, "trace", None) is not None:
            self._notify(None, CHAR_STATUS, encode_status(f))

    def ble_write(self, conn, char, value):
        """A write to the Control Point or RACP: the ATT outcome."""
        c = self.conns.get(conn)
        value = bytes(value)
        self._trace("ble", "rx", char, value)
        if c is None or not self.has_ble:
            return ATT_INSUFFICIENT_ENCRYPTION
        if not c.encrypted or c.level < 2:
            return ATT_INSUFFICIENT_ENCRYPTION
        if c.level < self.ble_level_needed(char, ACCESS_WRITE,
                                           value[0] if value else None):
            return ATT_INSUFFICIENT_AUTHENTICATION
        if char not in c.subscribed:
            return ATT_CCCD_IMPROPER
        slot = self._ble_slot(c.address)
        if char == CHAR_RACP:
            return self._racp(c, slot, value)
        if char != CHAR_CONTROL_POINT:
            return ATT_INSUFFICIENT_ENCRYPTION
        if not value:
            return ATT_INVALID_LENGTH
        fields = decode_control_point(self.kind, value)
        if slot is None:
            self._indicate(conn, CHAR_CONTROL_POINT, encode_cp_response(
                fields["opcode"], CP_NOT_PERMITTED))
            return ATT_OK
        if fields.get("incomplete"):           # a required field is missing
            self._indicate(conn, CHAR_CONTROL_POINT, encode_cp_response(
                fields["opcode"], CP_INVALID_PARAMETER))
            return ATT_OK
        seq = fields.get("request_sequence") if fields["opcode"] in \
            self.relative_ops else None
        if seq is not None and (fields["opcode"], seq) in slot.ble_seqs:
            proc = slot.ble_seqs[(fields["opcode"], seq)]
            proc.reported = False
            proc.conn = conn
            self._report(proc)                     # a repeat is answered
            return ATT_OK
        self.ble_proc_id = (self.ble_proc_id + 1) & 0xFFFF
        proc = self._command(slot.index, TRANSPORT_BLE, fields, conn=conn,
                             seq=seq, number=self.ble_proc_id)
        if seq is not None:
            slot.remember((fields["opcode"], seq), proc, slot.ble_seqs)
        return ATT_OK

    def _racp(self, c, slot, value):
        req = decode_racp(value)
        if slot is None or not c.bonded:
            self._indicate(c.handle, CHAR_RACP, encode_racp({
                "opcode": RACP_RESPONSE, "request_opcode": req["opcode"],
                "response_code": RACP_OPCODE_NOT_SUPPORTED}))
            return ATT_OK
        ftype = req.get("filter_type", FILTER_EVENT)
        if req["opcode"] not in (RACP_REPORT, RACP_ABORT, RACP_REPORT_NUMBER):
            code = RACP_OPCODE_NOT_SUPPORTED       # delete among them (23.6)
        elif not racp_operator_valid(req["opcode"], req.get("operator", 0)):
            code = RACP_INVALID_OPERATOR           # SIG 0x03
        elif req["opcode"] == RACP_ABORT:
            code = RACP_SUCCESS
        elif ftype == FILTER_EVENT and self._select_events(
                req.get("operator", RACP_OP_ALL), req.get("operand")) is None:
            # a valid operator the event store has no case for (within
            # range): Operator Not Supported, not an empty answer
            code = RACP_OPERATOR_NOT_SUPPORTED     # SIG 0x04
        elif ftype == FILTER_EVENT:
            pages = self._select_events(req.get("operator", RACP_OP_ALL),
                                        req.get("operand"))
            if req["opcode"] == RACP_REPORT_NUMBER:
                self._indicate(c.handle, CHAR_RACP, encode_racp({
                    "opcode": RACP_NUMBER_RESPONSE, "count": len(pages)}))
                return ATT_OK
            for page in pages:
                self._notify(c.handle, CHAR_EVENT, encode_event_char(page))
            code = RACP_SUCCESS if pages else RACP_NO_RECORDS
        else:
            code = self.kind_racp(c, req)
            if code is None:
                return ATT_OK
        self._indicate(c.handle, CHAR_RACP, encode_racp({
            "opcode": RACP_RESPONSE, "request_opcode": req["opcode"],
            "response_code": code}))
        return ATT_OK

    def kind_racp(self, c, req):
        return RACP_OPERAND_NOT_SUPPORTED

    def feature_value(self):
        a, b, c = self.command_bitmaps()
        pol = self.policy_fields()
        policy = (pol["pairing_policy"] | pol["button_window"] << 2 |
                  pol["app_route"] << 3 | pol["ble_level4"] << 4 |
                  pol["has_ble"] << 5 | pol["has_radiant"] << 6 |
                  pol["x_auth"] << 7)
        return encode_feature({
            "kind": self.kind, "profile_version": 1, "features": self.features,
            "session_id": self.session_id, "config_rev": self.config_rev,
            "state_rev": self.state_rev, "policy": policy,
            "open_role": self.open_role,
            "latency": pol["latency_radiant"] | pol["latency_ble"] << 4,
            "comm_loss": pol["comm_loss"], "t_s": pol["t_s"], "set_00": a,
            "set_10": b, "set_20": c, "table_size": self.table_size},
            self.declarations())

    def data_value(self):
        return b""

    # 10.2, owner ruling 2026-12-19: the maker's option of level 4 for
    # every read, subscription and write (CONFIG_RADIANT_BLE_ECOMP_L4_ALL).
    ble_l4_all = False

    def ble_level_needed(self, char, op, opcode=None):
        """The security level an operation needs (10.2): 1 open, 2
        encrypted, 4 authenticated LE Secure Connections. Feature is open,
        for discovery before pairing; display (the other reads and every
        subscription) needs 2, the level of a display-only head unit's
        link (owner ruling 2026-12-19; 23.3 for the CCCDs); the Control
        Point and RACP writes 2, or 4 where the component declares it;
        Add Controller, which carries a key, 4 always."""
        if self.ble_l4_all:
            return 4
        if op == ACCESS_WRITE:
            if char == CHAR_CONTROL_POINT and opcode == OP_ADD_CONTROLLER:
                return 4
            return 4 if self.ble_level4 else 2
        return 1 if char == CHAR_FEATURE else 2

    def ble_access(self, conn, char, op):
        """The ATT outcome of the security floor alone for a read or a
        subscription on `conn` (a write's is ble_write's gate)."""
        need = self.ble_level_needed(char, op)
        c = self.conns.get(conn)
        level = c.level if c is not None and c.encrypted else 1
        if need <= 1:
            return ATT_OK
        if level < 2:
            return ATT_INSUFFICIENT_ENCRYPTION
        if level < need:
            return ATT_INSUFFICIENT_AUTHENTICATION
        return ATT_OK

    def ble_read(self, char):
        if char == CHAR_FEATURE:
            return self.feature_value()
        return self.data_value()

    def notify_data(self):
        """Send the kind's Data characteristic to every subscriber."""
        if self.has_ble and self.data_name:
            self._notify(None, DATA_CHARS.get(self.kind, 0), self.data_value())

    def advertising(self):
        flags = (ADV_REMOTE_WINDOW if self.window == WINDOW_REMOTE else 0) | \
            (ADV_HAS_RADIANT if self.has_radiant else 0) | \
            (ADV_APP_WINDOW if self.window == WINDOW_APP else 0)
        return encode_adv_service_data(self.kind, flags, self.position_decl)

    # Common page-1 helpers
    def last_byte(self):
        p = self.last_proc
        if p is None:
            return STATE_NONE, 15
        return p.state, p.slot & 0x0F if p.slot < 15 else 15

    @property
    def override_bit(self):
        return int(self._override_active())


# --------------------------------------------------------------------------
# Shared motion rules for the kinds that move
# --------------------------------------------------------------------------

class _Moving(Component):
    """A component whose motion commands run one at a time (section 6)."""

    def motion_gate(self, proc, powered=True, to_safe=False, lock_motion=False):
        """The common refusals of a motion: (state, reason) or None."""
        if self.locked and not lock_motion:
            return BLOCKED, R_LOCKED
        if self.mode in (MODE_TRANSPORT, MODE_STORAGE, MODE_SETUP) or \
                self.teach is not None:     # also when the mode has moved on
            return BLOCKED, R_MODE
        if self.mode == MODE_SERVICE and self._role(proc) != ROLE_SERVICE:
            return BLOCKED, R_MODE
        if self.fault_bit and not to_safe:
            return BLOCKED, R_FAULT
        # owner ruling 44: a low battery is a warning, a critical one
        # refuses; the maker's automation checks low itself
        if powered and not to_safe and self.battery_critical():
            return BLOCKED, R_BATTERY
        return None

    def _role(self, proc):
        s = self.slot_of(proc.slot)
        return s.role if s is not None else ROLE_RIDER

    def _gate_or_refuse(self, proc, **kw):
        bad = self.motion_gate(proc, **kw)
        if bad is not None:
            self._set(proc, *bad)
            return True
        return False

    def _supersede_motion(self, proc):
        old = self.motion
        if old is not None and old is not proc and not old.terminal:
            self._set(old, SUPERSEDED, R_NONE)
        self.motion = proc
        proc.executed = True

    def pending_procedures(self):
        out = Component.pending_procedures(self)
        if self.motion is not None and self.motion.state == PENDING:
            out.append(self.motion)
        return out

    def op_stop(self, proc):
        """Always obeyed after authentication and role. What it does to the
        motion in flight is the kind's STOP policy (owner ruling 2026-12-19,
        actuator section 9): never left part way by default. The kind's
        default (stop_default) can be overridden by the manufacturer
        (`stop_policy`, radiant_act_stop_policy in C): None, or a callable
        (component, proc, kind_default) returning one of STOP_KEEP,
        STOP_RETURN, STOP_FINISH, STOP_FINISH_RETURN."""
        m = self.motion
        if m is not None and not m.terminal:
            policy = self.stop_default(m)
            if self.fallback_finishes():
                policy = STOP_FINISH    # 9: nothing ends *at fallback* now
            if self.stop_policy is not None:
                policy = self.stop_policy(self, m, policy)
            if not self.stop_as(m, policy):
                self.stop_motion()
                self._set(self.motion, CANCELLED, R_NONE)
            # a fallback, or a command's move there, ended part way: not
            # *at fallback* (9)
            if m.terminal and self.left_fallback():
                self.state_page_changed()
        self._done(proc)

    def op_cancel(self, proc):
        self.op_stop(proc)

    def stop_motion(self):
        pass

    # The manufacturer's override of stop_default (see op_stop).
    stop_policy = None

    def stop_default(self, proc):
        """The kind's STOP policy for the motion `proc` (see op_stop)."""
        return STOP_KEEP

    def stop_as(self, proc, policy):
        """Carry out `policy` on the motion `proc`; False: stop it where it
        is (stop_motion) and end it *cancelled*, the core's own."""
        return False

    def _own_motion(self, opcode, fields=None):
        """A motion procedure of the component's own (a STOP's return, a
        move that finishes for nobody): slot COMPONENT, reported."""
        return Procedure(COMPONENT, 0, opcode, CLS_MOTION, TRANSPORT_RADIANT,
                         dict(fields or {}), arrived=self.now, reported=True)


def _remaining_s(ms):
    if ms is None:
        return 0xFF
    return min(0xFC, int(-(-ms // 1000)))


# --------------------------------------------------------------------------
# Dropper seatpost (actuator section 24)
# --------------------------------------------------------------------------

REL_LATCHED, REL_MOMENTARY, REL_TIMED, REL_TARGETED, REL_CONDITIONAL = range(5)
REL_DEFAULT = 0xFF
COND_SETTLED, COND_EXTENDED, COND_LOWERED = 0, 1, 2
END_COMMAND, END_RELEASED_INPUT, END_KEEPALIVE_LOST, END_TIMER, END_TARGET, \
    END_CONDITION, END_MAX_TIME, END_LINK_LOST = range(8)
EV_RELEASE_ENDED = 16


class Dropper(_Moving):
    """A dropper post. post_type 1 hydraulic or 2 mechanical (release only,
    the rider's weight or the spring moves it), 3 powered. `force` is what
    moves a released passive post: -1 the rider's weight (down), +1 the
    spring (up), 0 nothing."""

    kind = KIND_DROPPER
    data_name = "Seatpost Data"
    has_lock = True
    modes = (MODE_MANUAL, MODE_TRANSPORT, MODE_SERVICE)
    motion_ops = (OP_KEEP_ALIVE, OP_HOLD, OP_SET_POSITION, OP_MOVE_TO)
    kind_ops = {OP_DROPPER_RELEASE: CLS_MOTION}
    teach_list = (("release", A_MOMENTARY, 0xFF),)
    latency = (LATENCY_B, LATENCY_C)

    def __init__(self, post_type=1, position_sensing=True, travel=1500,
                 max_release=0, default_release=REL_LATCHED, rate_pct_ms=0.2,
                 simulated=True, **kw):
        self.post_type = post_type
        self.sensing = position_sensing
        # The model simulates the post (its dead reckoning is the
        # position). False on a sensing post: the position is known only
        # from measure(), unknown until the first reading (24.2).
        self.simulated = simulated
        self.known = simulated or not position_sensing
        self.travel = travel
        self.rate = rate_pct_ms
        self.position = 100.0
        self.target = None
        self.force = 1
        self.release = 0
        self.release_proc = None
        self.release_count = 0
        self.settled_since = None
        super().__init__(**kw)
        self.params[16] = default_release
        self.params[18] = max_release

    @property
    def powered(self):
        return self.post_type == 3

    def kind_proc_referenced(self, proc):
        # the release in progress: its procedure ends it (24.3), so the
        # pool must never take it while the post is released
        return proc is self.release_proc

    def default_features(self):
        f = FB_PARAMETERS | FB_HISTORY | (1 << 16) | (1 << 17) | (1 << 18) | \
            (1 << 20)
        if self.sensing:
            f |= FB_POSITION_SENSING | (1 << 19)
        if self.powered:
            f |= FB_POWERED
        return f

    def standby_interval_ms(self):
        return 250.0

    def kind_declarations(self):
        return [(16, {"type": self.post_type,
                      "default_release": self.params.get(16, 0),
                      "travel": self.travel,
                      "max_release": self.params.get(18, 0)}),
                (17, {"wake_sources": 0b10011, "awake_10s": 180,
                      "keepalive_10ms": 10, "max_waiting": 0xFF,
                      "standby_5ms": 50})]

    def default_action(self, slot, control, function):
        if function == FN_PRIMARY:
            return (A_MOMENTARY, 0xFF)
        return Component.default_action(self, slot, control, function)

    def validate_kind(self, proc):
        f = proc.fields
        if proc.opcode == OP_DROPPER_RELEASE:
            rk = f.get("release_kind", REL_DEFAULT)
            if rk == REL_DEFAULT:
                rk = self.params.get(16, REL_LATCHED)
            if rk > REL_CONDITIONAL:
                # a reserved enumeration value (15.3): invalid parameter
                return REJECTED, R_INVALID_PARAMETER
            arg = f.get("argument", 0xFFFF)
            if rk == REL_TARGETED:
                if not self.sensing:
                    return REJECTED, R_NOT_SUPPORTED
                if arg & 0xFF > 100:
                    return REJECTED, R_OUT_OF_RANGE
            if rk == REL_CONDITIONAL and arg & 0xFF not in (0, 1, 2):
                return REJECTED, R_NOT_SUPPORTED
            # 24.3: a targeted or conditional argument is byte 1; byte 2
            # is 0xFF
            if rk in (REL_TARGETED, REL_CONDITIONAL) and arg >> 8 != 0xFF:
                return REJECTED, R_INVALID_PARAMETER
        if proc.opcode == OP_SET_POSITION and f["semantic"] not in (0, 1):
            return REJECTED, R_NOT_SUPPORTED
        if proc.opcode == OP_MOVE_TO:
            if not self.powered and not self.sensing:
                return REJECTED, R_NOT_SUPPORTED
            if f["target"] > 100:
                return REJECTED, R_OUT_OF_RANGE
        return None

    # --- releases (section 9, 24.3) ---

    def kop_10(self, proc):
        f = proc.fields
        rk = f.get("release_kind", REL_DEFAULT)
        if rk == REL_DEFAULT:
            rk = self.params.get(16, REL_LATCHED)
        arg = f.get("argument", 0xFFFF)
        self._release(proc, rk, arg)

    def _reckons(self):
        """Dead reckoning moves the position: a simulated post, or one with
        no position sensing (its basis is *assumed*)."""
        return self.simulated or not self.sensing

    def _sent_to(self, target):
        """The post is sent from where it is, or is going, to `target`
        (None: wherever the weight or the spring takes it): not to its
        fallback, extended, so it is no longer *at fallback* (9)."""
        before = self.position if self.target is None else self.target
        if target != 100 and (target is None or
                              abs(before - target) >= 0.5) and \
                self.left_fallback():
            self.state_page_changed()

    def _release(self, proc, rk, arg):
        if self._gate_or_refuse(proc, powered=False, to_safe=True):
            return
        m = self.motion
        if self.powered and m is not None and not m.terminal and \
                m is not self.release_proc and self.fallback_finishes():
            # it would end the motor's move to the fallback part way (9)
            return self._set(proc, BLOCKED, R_BATTERY)
        # a target or an end needs the position (24.2)
        if not self.known and (rk == REL_TARGETED or rk == REL_CONDITIONAL
                               and arg & 0xFF != COND_SETTLED):
            return self._set(proc, BLOCKED, R_MEASUREMENT_STALE)
        self._sent_to(arg & 0xFF if rk == REL_TARGETED else
                      100 if rk == REL_CONDITIONAL and
                      arg & 0xFF == COND_EXTENDED else None)
        data = proc.data
        data["kind"] = rk
        self.target = None              # a release supersedes a move
        if rk == REL_TIMED:
            data["until"] = self.now + 100.0 * (
                arg if arg not in (0xFFFF, None) else self.params.get(17, 20))
        elif rk == REL_TARGETED:
            data["target"] = arg & 0xFF
            data["above"] = self.position > data["target"]
            self.target = data["target"]
        elif rk == REL_CONDITIONAL:
            data["condition"] = arg & 0xFF
        data["keepalive"] = self.now
        data["start"] = self.now
        if self.release_proc is not None and not self.release_proc.terminal:
            self._set(self.release_proc, SUPERSEDED, R_NONE)
        if self.motion is not None and self.motion is not self.release_proc \
                and not self.motion.terminal:
            self._set(self.motion, SUPERSEDED, R_NONE)
        if self.release == 0:
            self.release_count = (self.release_count + 1) & 0xFF
        self.release = rk + 1
        self.release_proc = proc
        self.motion = proc
        proc.executed = True
        self.settled_since = self.now
        self._set(proc, EXECUTING, R_NONE, progress=0xFD,
                  remaining=_remaining_s(data["until"] - self.now)
                  if rk == REL_TIMED else 0xFF)

    def _end_release(self, cause, slot=None):
        proc = self.release_proc
        if proc is None:
            return
        duration = int((self.now - proc.data["start"]) // 100)
        self.release = 0
        self.release_proc = None
        self.target = None
        self.log_event(EV_RELEASE_ENDED, [proc.slot & 0xFF if slot is None
                                          else slot, cause] +
                       list(le(min(0xFFFF, duration), 2)))
        if self.motion is proc:
            self.motion = None
        if not proc.terminal:
            self._set(proc, COMPLETED, BASIS_MEASURED if self.sensing
                      else BASIS_ASSUMED)
        self.state_page_changed()

    def start_momentary(self, proc):
        self._release(proc, REL_MOMENTARY, 0xFFFF)

    def keep_momentary(self, proc):
        proc.data["keepalive"] = self.now

    def end_momentary(self, proc, cause):
        if self.release_proc is proc:
            self._end_release(cause)

    def op_keep_alive(self, proc):
        number = proc.fields.get("procedure")
        rp = self.release_proc
        if rp is None or rp.number != number or rp.slot != proc.slot:
            return self._done(proc, BASIS_ALREADY)
        rp.data["keepalive"] = self.now
        self._done(proc)

    def op_hold(self, proc):
        if self.release_proc is not None:
            self._end_release(END_COMMAND, proc.slot)
        elif self.motion is not None and not self.motion.terminal:
            if self.fallback_finishes():
                return self.op_stop(proc)   # as a STOP: it finishes (9)
            self.target = None
            self._set(self.motion, CANCELLED, R_NONE)
        else:
            return self._done(proc, BASIS_ALREADY)
        if self.left_fallback():
            self.state_page_changed()       # ended part way (9)
        self._done(proc)

    def motion_survives(self, proc, reason):
        """The common rule (12.12, 9): a release is no powered motion and
        goes to the safe state, so a fault or a low battery leaves it; a
        powered move to extended (the safe state) goes on too. The lock
        ends both, but not a powered fallback under a critical battery
        (owner ruling 2026-12-27). Default for the least damage (owner ruling 2026-12-19):
        any other powered move stops, since a post held where it is cannot
        hurt and a drive pushed on through a fault can. A low battery is a
        warning (owner ruling 44): the rider's move goes on, and stops when
        the battery becomes critical; the post's own moves keep the rule
        above."""
        if reason == R_LOCKED:
            return proc is not self.release_proc and self.fallback_finishes()
        if proc is self.release_proc:
            return True
        if reason == R_BATTERY and proc.slot != COMPONENT and \
                self.battery_warns():
            return True
        return self.target == 100

    def measure(self, pct):
        """The position sensor's reading, % (a real sensing post)."""
        v = float(min(100, pct))
        if not self.known or v != self.position:
            self.settled_since = self.now
            self.state_page_changed()
        self.position = v
        self.known = True

    def stop_motion(self):
        if self.release_proc is not None and self.release_proc is self.motion:
            proc = self.release_proc
            self.release_proc = None
            self.release = 0
            # 24.4: event 16 carries the release's duration (it was 0 here)
            duration = int((self.now - proc.data["start"]) // 100)
            self.log_event(EV_RELEASE_ENDED, [proc.slot & 0xFF, END_COMMAND] +
                           list(le(min(0xFFFF, duration), 2)))
        self.target = None

    def on_link_lost(self, slot):
        rp = self.release_proc
        if rp is not None and rp.slot == slot and rp.data.get("kind") == \
                REL_MOMENTARY:
            self._end_release(END_LINK_LOST)

    # --- positions ---

    def op_set_position(self, proc):
        semantic = proc.fields["semantic"]
        target = 0 if semantic == 0 else 100
        if self.powered:
            return self._move(proc, target)
        self._release(proc, REL_CONDITIONAL,
                      COND_LOWERED if semantic == 0 else COND_EXTENDED)

    def op_move_to(self, proc):
        target = proc.fields["target"]
        if self.powered:
            return self._move(proc, target)
        self._release(proc, REL_TARGETED, target)

    def do_goto(self, proc, value):
        proc.fields = dict(proc.fields, semantic=value)
        if value not in (0, 1):
            return self._set(proc, REJECTED, R_NOT_SUPPORTED)
        self.op_set_position(proc)

    def _move(self, proc, target):
        # 9: a move to the safe state (extended) is obeyed on a fault or a
        # low battery
        if self._gate_or_refuse(proc, to_safe=target == 100):
            return
        if not self.known:
            return self._set(proc, BLOCKED, R_MEASUREMENT_STALE)
        self._sent_to(target)
        if self.release_proc is not None:
            self._end_release(END_COMMAND, proc.slot)
        start = self._from(proc)
        self._supersede_motion(proc)
        self.target = target
        if abs(self.position - target) < 0.5:
            self.target = None
            return self._done(proc, BASIS_ALREADY)
        proc.data["from"] = start
        self._set(proc, EXECUTING, R_NONE, progress=0,
                  remaining=_remaining_s(abs(self.position - target) / self.rate))

    def _from(self, proc):
        """Where a powered move begins, for a STOP's return (actuator 9):
        the start of the move it supersedes, else the position now."""
        old = self.motion
        if old is not None and old is not proc and not old.terminal and \
                old.data.get("from") is not None:
            return old.data["from"]
        return int(round(self.position))

    # --- STOP and CANCEL (owner ruling 2026-12-19, actuator 9) ---

    def stop_default(self, proc):
        """A release ends where the post is, as letting go of a lever does
        (the core's stop). A powered move stays where it got to: every
        height is a rideable height, and a post that moved again after a
        STOP would surprise the rider (owner ruling 24, 2026-12-19: KEEP;
        a maker may override it, as with every kind). A STOP's own move
        finishes, but not in teach (16.6)."""
        if proc.data.get("return") and self.teach is None:
            return STOP_FINISH
        return STOP_KEEP

    def stop_as(self, proc, policy):
        if proc is self.release_proc or not self.powered or \
                policy == STOP_KEEP:
            return False
        if policy == STOP_FINISH:
            return True
        start, target = proc.data.get("from"), self.target
        self.stop_motion()
        self._set(proc, CANCELLED, R_NONE)
        if self.teach is not None:
            return True                 # 16.6: no move starts in teach
        if policy == STOP_RETURN and start is not None:
            self._own_move(start, origin=start)
        elif policy == STOP_FINISH_RETURN and target is not None:
            self._own_move(target, then=start, origin=start)
        return True

    def _own_move(self, target, then=None, origin=None):
        """A STOP's own powered move (slot COMPONENT): to `target`, then
        (if given) back to `then`. No gate: the move it replaces passed it,
        and the gate's own rule ends a motion it closes on. `origin` is
        where the move it replaces began, the last settled height: a return
        is no settling, so a move that supersedes it, and a STOP of that,
        still go back there (actuator 9, review d55671e7 08)."""
        if abs(self.position - target) < 0.5:
            if then is not None:
                self._own_move(then, origin=origin)
            return
        proc = self._own_motion(OP_MOVE_TO, {"target": target})
        self._supersede_motion(proc)
        self.target = target
        proc.data.update({"from": origin if origin is not None
                          else int(round(self.position)), "then": then,
                          "return": True})
        self._set(proc, EXECUTING, R_NONE, progress=0,
                  remaining=_remaining_s(abs(self.position - target) / self.rate))

    def fallback(self):
        """Safe position after T: a post extends."""
        if self.powered:
            proc = Procedure(COMPONENT, 0, OP_SET_POSITION, CLS_MOTION,
                             TRANSPORT_RADIANT, {"semantic": 1},
                             arrived=self.now, reported=True)
            self._move(proc, 100)
        elif self.release == 0:
            proc = Procedure(COMPONENT, 0, OP_DROPPER_RELEASE, CLS_MOTION,
                             TRANSPORT_RADIANT, {}, arrived=self.now,
                             reported=True)
            self._release(proc, REL_CONDITIONAL, COND_EXTENDED)

    def set_force(self, force):
        """What moves a released passive post: -1 weight, +1 spring, 0."""
        self.force = force
        self.settled_since = self.now

    def tick_kind(self):
        dt = self.now - getattr(self, "_last_tick", self.now)
        self._last_tick = self.now
        rp = self.release_proc
        if rp is not None and not self.powered and self.force and dt > 0 \
                and self._reckons():
            before = self.position
            self.position = min(100.0, max(0.0, self.position +
                                           self.force * self.rate * dt))
            if self.position != before:
                self.settled_since = self.now
        if rp is not None:
            d = rp.data
            kind = d["kind"]
            if kind == REL_MOMENTARY and self.now - d["keepalive"] >= \
                    GESTURE_INTERVALS * self.keepalive_ms() and not any(
                        g.momentary is rp for g in self.gestures.values()):
                self._end_release(END_KEEPALIVE_LOST)
            elif kind == REL_TIMED and self.now >= d["until"]:
                self._end_release(END_TIMER)
            elif kind == REL_TARGETED and (
                    (self.position <= d["target"]) == d["above"] or
                    abs(self.position - d["target"]) < 0.5):
                self._end_release(END_TARGET)
            elif kind == REL_TARGETED and (
                    self.force > 0 and self.position >= 100.0 or
                    self.force < 0 and self.position <= 0.0) and \
                    self._condition(COND_SETTLED):
                # settled at the end the force holds it against, away from
                # the target: the release ends there (it never would), cause
                # 5 *condition met* (the post settled; triage 2026-12-19)
                self._end_release(END_CONDITION)
            elif kind == REL_CONDITIONAL and self._condition(d["condition"]):
                self._end_release(END_CONDITION)
            elif kind == REL_LATCHED and self.params.get(18) and \
                    self.now - d["start"] >= 100.0 * self.params[18]:
                self._end_release(END_MAX_TIME)
        m = self.motion
        if self.powered and m is not None and m.state == EXECUTING and \
                self.target is not None:
            # a real sensing post arrives on a reading
            step = self.rate * dt if self._reckons() else 0.5
            if abs(self.target - self.position) <= step or (
                    not self._reckons() and
                    abs(self.target - self.position) < 0.5):
                self.position = float(self.target)
                self.target = None
                self._set(m, COMPLETED, BASIS_MEASURED if self.sensing
                          else BASIS_ASSUMED)
                if m.data.get("then") is not None:
                    self._own_move(m.data["then"], origin=m.data.get("from"))
            elif self._reckons():
                self.position += step if self.target > self.position else -step

    def _condition(self, cond):
        if cond == COND_EXTENDED:
            return self.position >= 100.0
        if cond == COND_LOWERED:
            return self.position <= 0.0
        settle = 10.0 * self.params.get(19, 30)
        return self.settled_since is not None and \
            self.now - self.settled_since >= settle

    def reset_counters(self, group):
        self.release_count = 0

    def _status_byte(self):
        moving = int(self.release_proc is not None and self.force != 0 and
                     0 < self.position < 100 or (self.powered and
                                                 self.target is not None))
        return (self.release & 7) | moving << 3 | int(self.fault_bit) << 4 | \
            self.override_bit << 5 | int(self.target is not None) << 6 | \
            int(self.locked) << 7

    def _basis(self):
        if not self.known:
            return BASIS_UNKNOWN                # 24.2
        if self.sensing:
            return BASIS_MEASURED
        return BASIS_ASSUMED if not self.release else BASIS_UNKNOWN

    def kind_page(self, page):
        last_state, last_slot = self.last_byte()
        pos = int(round(self.position)) if self.known and (
            self.sensing or not self.release) else 0xFF
        if page == 1:
            return encode_page(self.kind, {
                "seq": self.seq, "mode": self.mode, "position": pos,
                "requested": self.target if self.target is not None else 0xFF,
                "release": self.release, "moving": self._status_byte() >> 3 & 1,
                "fault": int(self.fault_bit), "override": self.override_bit,
                "request_present": int(self.target is not None),
                "locked": int(self.locked), "last_state": last_state,
                "last_slot": last_slot, "basis": self._basis(),
                "at_fallback": int(self.at_fallback)}, page=1)
        if page == 2:
            return encode_page(self.kind, {
                "seq": self.seq,
                "height": 0xFFFD if not self.sensing else 0xFFFF
                if not self.known else int(self.position * self.travel / 100),
                "travel": self.travel, "release_count": self.release_count,
                "decision_reason": self.decision_reason}, page=2)
        return None

    def kind_rotation(self, n):
        return 2 if n % 8 == 4 else 1

    def data_value(self):
        p1 = self.kind_page(1)
        p2 = self.kind_page(2)
        return encode_data("Seatpost Data", {
            "flags": 0, "mode": self.mode, "position": p1[2],
            "requested": p1[3], "status": p1[4], "last_procedure": p1[5],
            "basis": p1[6], "height": from_le(p2[2:4]),
            "travel": self.travel, "release_count": self.release_count,
            "decision_reason": self.decision_reason})


# --------------------------------------------------------------------------
# Suspension (actuator section 25)
# --------------------------------------------------------------------------

SEM_OPEN, SEM_SUPPORT, SEM_FIRM, SEM_LOCK = 0, 1, 2, 3
FB_SUSP_TRAVEL = 1 << 16          # 25.1: the travel page (page 2)


class Suspension(_Moving):
    """A suspension element with settings (semantic id, firmness rank)."""

    kind = KIND_SUSPENSION
    data_name = "Suspension Data"
    has_lock = True
    modes = (MODE_MANUAL, MODE_AUTOMATIC, MODE_TRANSPORT, MODE_SERVICE)
    motion_ops = (OP_SET_POSITION, OP_STEP, OP_TOGGLE)
    teach_list = (("firmer", A_STEP, 1), ("softer", A_STEP, 0xFF),
                  ("toggle", A_TOGGLE, 0xFF))
    latency = (LATENCY_B, LATENCY_C)

    def __init__(self, settings=((0, 0), (1, 1), (2, 2), (3, 3)),
                 fallback_setting=SEM_OPEN, change_ms=150.0, element_type=1,
                 power_loss=0, total_travel=0xFFFF, travel=False, **kw):
        self.settings = list(settings)          # [(semantic, rank)]
        # 25.1 row 18: ids 0-3, 16-31, 0xF0-0xFC; the fallback one of them
        for sem, _rank in self.settings:
            if not (sem <= 3 or 16 <= sem <= 31 or 0xF0 <= sem <= 0xFC):
                raise ValueError("setting %d is no semantic id" % sem)
        if fallback_setting not in [s for s, _r in self.settings]:
            raise ValueError("fallback setting %d is not a setting"
                             % fallback_setting)
        self.fallback_setting = fallback_setting
        self.change_ms = change_ms
        self.element_type = element_type        # declaration 16 byte 2
        self.power_loss_behaviour = power_loss  # declaration 16 byte 4
        self.total_travel = total_travel        # 0.1 mm, 0xFFFF unknown
        self.travel = travel                    # bit 16: page 2, Data bit 0
        self.travel_in_use = None               # 0.1 mm, None unknown
        self.setting = self.settings[0][0]
        self.target = None
        super().__init__(**kw)

    def default_features(self):
        return FB_PARAMETERS | FB_HISTORY | FB_AUTOMATIC | \
            (FB_SUSP_TRAVEL if self.travel else 0)

    def kind_declarations(self):
        out = [(16, {"type": self.element_type, "settings": len(self.settings),
                     "power_loss": self.power_loss_behaviour, "fallback_hold": 0,
                     "fallback_setting": self.fallback_setting,
                     "total_travel": self.total_travel}),
               (17, {"wake_sources": 0b10011, "awake_10s": 180,
                     "keepalive_10ms": 10, "max_waiting": 0xFF,
                     "standby_5ms": 50})]
        for i, (sem, rank) in enumerate(self.settings):
            out.append((18, {"index": i, "count": len(self.settings),
                             "semantic": sem, "rank": rank}))
        return out

    def default_action(self, slot, control, function):
        if function == FN_PRIMARY:
            return (A_TOGGLE, 0xFF)
        return Component.default_action(self, slot, control, function)

    def _by_rank(self):
        return [sem for sem, _r in sorted(self.settings, key=lambda x: x[1])]

    def validate_kind(self, proc):
        if proc.opcode == OP_SET_POSITION and proc.fields["semantic"] not in \
                [s for s, _r in self.settings]:
            return REJECTED, R_OUT_OF_RANGE
        return None

    def _change(self, proc, target):
        # owner ruling 44: a change to the fallback setting, the safe
        # state, passes a critical battery
        if self._gate_or_refuse(
                proc, powered=target != self.fallback_setting):
            return
        base = self.target if self.target is not None else self.setting
        if target not in (base, self.fallback_setting) and \
                self.left_fallback():
            self.state_page_changed()       # 9: it goes elsewhere
        self._supersede_motion(proc)
        if target == self.setting:
            self.target = None
            return self._done(proc, BASIS_ALREADY)
        self.target = target
        proc.data["t0"] = self.now
        self._set(proc, EXECUTING, R_NONE, progress=0,
                  remaining=_remaining_s(self.change_ms))

    def op_set_position(self, proc):
        self._change(proc, proc.fields["semantic"])

    def do_goto(self, proc, value):
        if value not in [s for s, _r in self.settings]:
            return self._set(proc, REJECTED, R_OUT_OF_RANGE)
        self._change(proc, value)

    def op_step(self, proc):
        self.do_step(proc, proc.fields["steps"])

    def do_step(self, proc, n):
        """STEP(n) by firmness rank, saturating at the ends; with no
        setting left that way, blocked: at limit (25.3)."""
        order = self._by_rank()
        base = self.target if self.target is not None else self.setting
        i = order.index(base)
        j = max(0, min(len(order) - 1, i + n))
        if j == i:
            return self._set(proc, BLOCKED, R_AT_LIMIT)
        self._change(proc, order[j])

    def toggle_setting(self):
        value = self.params.get(16)
        sems = [s for s, _r in self.settings]
        if value in sems and value != SEM_OPEN:
            return value
        below = [s for s in self._by_rank() if s not in (SEM_LOCK, SEM_OPEN)]
        return below[-1] if below else self._by_rank()[-1]

    def op_toggle(self, proc):
        self.do_toggle(proc)

    def do_toggle(self, proc):
        if SEM_OPEN not in [s for s, _r in self.settings]:
            # nothing to toggle between without *open* (as the C)
            return self._set(proc, REJECTED, R_NOT_SUPPORTED)
        base = self.target if self.target is not None else self.setting
        self._change(proc, self.toggle_setting() if base == SEM_OPEN
                     else SEM_OPEN)

    def stop_motion(self):
        self.target = None

    # --- STOP and CANCEL (owner ruling 2026-12-19, actuator 9) ---

    def stop_default(self, proc):
        """A damper left between two settings is in none the rider chose.
        The setting changes only when a change completes (a product
        applies it to the valve then), so a change stopped leaves the damper
        at the setting it began from: RETURN, which KEEP is the same as
        here. A STOP's own change finishes, but not in teach (16.6)."""
        return STOP_FINISH if proc.data.get("return") and \
            self.teach is None else STOP_RETURN

    def stop_as(self, proc, policy):
        """KEEP and RETURN are one here (the reported setting is the one the
        change began from until it completes): the core's stop."""
        if policy == STOP_FINISH:
            return True
        if policy != STOP_FINISH_RETURN or self.target is None or \
                self.teach is not None:     # 16.6: no move starts in teach
            return False
        target, start, t0 = self.target, self.setting, proc.data["t0"]
        self.stop_motion()
        self._set(proc, CANCELLED, R_NONE)
        self._own_change(target, t0, then=start)
        return True

    def _own_change(self, target, t0, then=None):
        """A STOP's own change (slot COMPONENT), from `t0`; then back."""
        proc = self._own_motion(OP_SET_POSITION)
        self._supersede_motion(proc)
        self.target = target
        proc.data.update({"t0": t0, "then": then, "return": True})
        proc.state = EXECUTING

    def _drop_procedures(self):
        """A restart drops the change in progress with its procedure: the
        target goes too, or page 1 would show *changing* with nothing left
        to finish it (actuator 9; the gear changer's rule)."""
        _Moving._drop_procedures(self)
        self.target = None

    def travel_sensor(self, travel):
        """The travel sensor (bit 16): travel in use, 0.1 mm, or None.
        A measurement, not a state change: SEQ stays."""
        self.travel_in_use = travel

    def travel_fields(self):
        t, total = self.travel_in_use, self.total_travel
        pct = 0xFF if t is None or total in (0, 0xFFFF) else \
            min(100, t * 100 // total)
        return {"travel_pct": pct, "travel": 0xFFFF if t is None else t,
                "total": total}

    def automatic_change(self, setting, reason):
        """The maker's automation (mode automatic): blocked by the lock and
        by a rider override. Returns True if it changed."""
        if self.mode != MODE_AUTOMATIC or self.teach is not None or \
                self.locked or \
                self._override_active() or setting == self.setting or \
                self.target is not None or self.battery_low():
            # a change in flight is not overtaken: its completion would
            # overwrite the automation's setting with no event; and a
            # setting change is powered (9: blocked below the threshold)
            return False
        before = self.setting
        self.setting = setting
        if setting != self.fallback_setting:
            self.left_fallback()                    # owner ruling 83
        self.decision_reason = reason
        self.target_rank = RANK_AUTOMATION
        self.log_event(EV_AUTOMATIC_CHANGE, [reason, before, setting])
        self.state_page_changed()
        return True

    def motion_survives(self, proc, reason):
        """The common rule (12.12, 9): the element's own fallback to its
        safe setting goes on under a fault or a low battery. Default for the
        least damage (owner ruling 2026-12-19): a commanded change stops,
        since a damper between two settings is still rideable and a faulty
        valve drive pushed on is not. A low battery is a warning (owner
        ruling 44): a commanded change goes on, and stops when the battery
        becomes critical. The lock ends either, but not a fallback under a
        critical battery (owner ruling 2026-12-27)."""
        if reason == R_BATTERY and self.battery_warns():
            return True
        if reason == R_LOCKED:
            return self.fallback_finishes()
        return proc.slot == COMPONENT and reason in (R_FAULT, R_BATTERY)

    def fallback(self):
        proc = Procedure(COMPONENT, 0, OP_SET_POSITION, CLS_MOTION,
                         TRANSPORT_RADIANT, {}, arrived=self.now, reported=True)
        self._supersede_motion(proc)
        self.target = self.fallback_setting
        proc.data["t0"] = self.now
        proc.state = EXECUTING

    def tick_kind(self):
        m = self.motion
        if m is not None and m.state == EXECUTING and self.target is not None \
                and self.now - m.data["t0"] >= self.change_ms:
            self.setting = self.target
            self.target = None
            self.state_page_changed()
            if m.slot == COMPONENT:
                self.motion = None
                then = m.data.get("then")
                if then is not None and then != self.setting:
                    self._own_change(then, self.now)
            else:
                self._set(m, COMPLETED, BASIS_ASSUMED)

    def kind_page(self, page):
        last_state, last_slot = self.last_byte()
        if page == 1:
            return encode_page(self.kind, {
                "seq": self.seq, "mode": self.mode, "setting": self.setting,
                "requested": self.target if self.target is not None else 0xFF,
                "basis": BASIS_ASSUMED, "changing": int(self.target is not None),
                "fault": int(self.fault_bit), "override": self.override_bit,
                "at_fallback": int(self.at_fallback),
                "request_present": int(self.target is not None),
                "locked": int(self.locked), "last_state": last_state,
                "last_slot": last_slot, "decision_reason": self.decision_reason},
                page=1)
        if page == 2 and self.travel:
            return encode_page(self.kind, dict(self.travel_fields(),
                                               seq=self.seq), page=2)
        return None

    def kind_rotation(self, n):
        return 2 if self.travel and n % 8 == 4 else 1

    def data_value(self):
        p1 = self.kind_page(1)
        fields = {"flags": int(self.travel), "mode": self.mode,
                  "setting": p1[2], "requested": p1[3], "status": p1[4],
                  "last_procedure": p1[5],
                  "decision_reason": self.decision_reason}
        if self.travel:
            fields.update(self.travel_fields())
        return encode_data("Suspension Data", fields)


# --------------------------------------------------------------------------
# Brake (future-components section 3): reports, never actuates
# --------------------------------------------------------------------------

EV_BRAKE_SUMMARY, EV_ABS_EPISODE, EV_PAD_WEAR, EV_OVER_TEMPERATURE = 16, 17, 18, 19
SIG_RELEASED, SIG_APPLIED, SIG_NOT_AVAILABLE, SIG_NOT_SUPPORTED = range(4)


class Brake(Component):
    """A brake: best-effort reporting of its application signal (3.7). Its
    command set is Query, Configuration and Service, and Set ABS Mode."""

    kind = KIND_BRAKE
    data_name = "Brake Data"
    kind_ops = {OP_BRAKE_SET_ABS_MODE: CLS_MODE}
    latency = (LATENCY_NO_COMMAND, LATENCY_NO_COMMAND)
    REPEAT_AFTER_EDGE = 3
    # While applied, page 1 at least every this many messages (3.7, review
    # 10). The refresh interval's least value and default, 25 (250 ms), is
    # that many messages of the 8 Hz channel, so the declared interval is
    # one the brake meets.
    P1_EVERY = 2

    # Declaration 17 (3.10): the quantity id of each effort source (2.5:
    # lever position, line pressure, force, torque) and a full scale for a
    # device that names none (100.00 % travel, 80.00 bar, 1000 N, 100.0 N m).
    EFFORT_QUANTITY = {1: 8, 2: 9, 3: 10, 4: 11}
    EFFORT_FULL_SCALE = {1: 10000, 2: 8000, 3: 1000, 4: 1000}

    # Kind feature bit 20 (3.1, 3.10): Set ABS Mode 0 (Off) is taken.
    FB_ABS_OFF = 1 << 20

    def __init__(self, abs_fitted=True, demand_source=1, engagement_source=1,
                 effort_source=1, refresh_10ms=25, effort_full_scale=None,
                 abs_off_by_command=False, **kw):
        self.abs_fitted = abs_fitted
        # The maker's choice, off by default (owner ruling 2026-12-19):
        # off, ABS goes off only through the maker's own app.
        self.abs_off_by_command = abs_fitted and abs_off_by_command
        self.sources = (demand_source, engagement_source, effort_source)
        self.effort_full_scale = effort_full_scale
        self.refresh_10ms = refresh_10ms
        # Signals (3.3, page 1 byte 1): 0 released, 1 applied, 2 not
        # available, 3 not supported.
        self.demand = SIG_NOT_SUPPORTED if demand_source == 0xFD else 0
        self.engagement = SIG_NOT_SUPPORTED if engagement_source == 0xFD else 0
        # unknown until the sensor's first reading (3.6 byte 5)
        self.effort = 0xFD if effort_source == 0xFD else 0xFF
        self.app_signal = 0
        self.count = 0
        self.change_t = None
        self.application = None
        self.summaries = []
        self.edge_left = 0
        self.since_p1 = 0               # messages since page 1 went
        self._next_n = None             # the message index _pick expects
        self.abs_state = 1 if abs_fitted else 0
        self.episodes = 0
        self.cycles = 0
        self.wheel_lift = 0
        self.in_episode = False
        self.episode_t = None
        self.calibration_needed = False
        super().__init__(**kw)

    def default_features(self):
        return FB_PARAMETERS | FB_HISTORY | (1 << 17) | (1 << 18) | \
            ((1 << 16) if self.abs_fitted else 0) | \
            (self.FB_ABS_OFF if self.abs_off_by_command else 0)

    def command_set(self):
        ops = Component.command_set(self)
        ops |= {OP_CALIBRATE, OP_RESET_COUNTERS}
        if not self.abs_fitted:
            ops.discard(OP_BRAKE_SET_ABS_MODE)
        return ops

    def comm_loss_declared(self):
        return COMM_NOT_APPLICABLE

    def kind_declarations(self):
        out = [(16, {"demand_source": self.sources[0],
                     "engagement_source": self.sources[1],
                     "effort_source": self.sources[2],
                     "refresh_10ms": self.params.get(18, self.refresh_10ms)})]
        # 3.5: effort's full scale is conditional on effort being reported
        quantity = self.EFFORT_QUANTITY.get(self.sources[2])
        if quantity is not None:
            out.append((17, {"quantity": quantity, "full_scale":
                             self.effort_full_scale if self.effort_full_scale
                             is not None else
                             self.EFFORT_FULL_SCALE[self.sources[2]]}))
        return out

    def validate_kind(self, proc):
        f = proc.fields
        if proc.opcode == OP_BRAKE_SET_ABS_MODE and f["abs_mode"] > 3:
            return REJECTED, R_OUT_OF_RANGE
        # 3.1: Off lowers a safety margin; not offered without bit 20, and
        # refused as everything not offered is (actuator 12.2)
        if proc.opcode == OP_BRAKE_SET_ABS_MODE and f["abs_mode"] == 0 and \
                not self.abs_off_by_command:
            return REJECTED, R_NOT_SUPPORTED
        if proc.opcode == OP_CALIBRATE and f.get("routine", 0) not in (1, 2):
            return REJECTED, R_NOT_SUPPORTED
        if proc.opcode == OP_RESET_COUNTERS and f.get("group", 0xFF) not in (
                1, 0xFF):
            return REJECTED, R_NOT_SUPPORTED
        return None

    def kop_10(self, proc):
        """Set ABS Mode: refused while riding (3.12)."""
        if self.activity != STATIONARY:
            return self._set(proc, BLOCKED, R_NOT_STATIONARY)
        if self.params.get(21) == proc.fields["abs_mode"]:
            return self._done(proc, BASIS_ALREADY)
        self.params[21] = proc.fields["abs_mode"]
        self.abs_state = 4 if proc.fields["abs_mode"] == 0 else 1
        self.config_rev = (self.config_rev + 1) & 0xFF
        # Page 1 byte 6 changed: a new snapshot (actuator 12.5).
        self.state_page_changed()
        self.notify_data()
        self._done(proc)

    def reset_counters(self, group):
        self.episodes = self.cycles = self.wheel_lift = 0
        self.state_page_changed()       # page 2's counts (12.5)

    # The device's own calibration (3.12): routine (1 effort zero, 2 full
    # scale) -> True when it ran and stored its result. None: it cannot.
    calibrator = None

    def op_calibrate(self, proc):
        """Routines 1 and 2 run on the device's effort sensor, which stores
        the result. Without an effort source or a calibrator the routine is
        *rejected: not supported*; one that fails ends *failed: sensor*.
        Never a measured success for a routine not run."""
        routine = proc.fields.get("routine", 0)
        if self.sources[2] == 0xFD or self.calibrator is None:
            return self._set(proc, REJECTED, R_NOT_SUPPORTED)
        if not self.calibrator(routine):
            return self._set(proc, FAILED, R_SENSOR)
        self.config_rev = (self.config_rev + 1) & 0xFF
        self.log_event(EV_CALIBRATION, [routine, 0])
        if self.calibration_needed:
            self.calibration_needed = False
            self.state_page_changed()
            self.notify_data()
        self._done(proc)

    def set_calibration_needed(self, needed):
        """Page 1 byte 6 bit 4 (cleared by a successful Calibrate)."""
        if self.calibration_needed != needed:
            self.calibration_needed = needed
            self.state_page_changed()
            self.notify_data()

    # --- the three signals (3.3) ---

    def application_signal(self):
        """Engagement if the brake senses it and it is available, else
        demand if available (the fallback of 3.3), else None."""
        if self.engagement in (0, 1):
            return self.engagement
        if self.demand in (0, 1):
            return self.demand
        return None

    @staticmethod
    def _effort_ok(effort):
        """3.6 byte 5: 0-100 %, 0xFE not available, 0xFF unknown; any
        other value is no reading."""
        return effort is not None and (0 <= effort <= 100 or
                                       effort in (0xFE, 0xFF))

    def _signals_changed(self, effort=None):
        if self._effort_ok(effort) and self.sources[2] != 0xFD:
            self.effort = effort
        signal = self.application_signal()
        signal = 0 if signal is None else signal
        if signal == self.app_signal:
            self.state_page_changed()
            self.notify_data()
            return
        self.app_signal = signal
        self.change_t = self.now
        self.edge_left = self.REPEAT_AFTER_EDGE
        if signal:
            self.application = {"number": self.count, "start": self.now,
                                "peak": self.effort if self.effort <= 100
                                else 0, "episodes": 0}
            self.count = (self.count + 1) & 0xFFFF
        elif self.application is not None:
            a = self.application
            a["duration"] = self.now - a["start"]
            self.summaries.append([a, 2, 0])    # passes left, next page
            self.log_event(EV_BRAKE_SUMMARY, list(le(a["number"], 2)) +
                           [a["peak"], a["episodes"]])
            self.application = None
        self.state_page_changed()
        self.notify_data()

    def lever(self, pressed, effort=None):
        """The demand sensor (a lever switch or position sensor)."""
        if self.demand in (0, 1):
            self.demand = 1 if pressed else 0
        self._signals_changed(effort)

    def engage(self, engaged, effort=None):
        """The engagement sensor (line pressure, caliper force, torque)."""
        if self.engagement in (0, 1):
            self.engagement = 1 if engaged else 0
        if self.application is not None and effort is not None and \
                0 <= effort <= 100:
            self.application["peak"] = max(self.application["peak"], effort)
        self._signals_changed(effort)

    def apply(self, applied=True, effort=None):
        """Lever and brake together: both sensors see the application."""
        if self.demand in (0, 1):
            self.demand = 1 if applied else 0
        if self.engagement in (0, 1):
            self.engagement = 1 if applied else 0
        self._signals_changed(effort)
        if self.application is not None and effort is not None and \
                0 <= effort <= 100:
            self.application["peak"] = max(self.application["peak"], effort)

    def engagement_sensor(self, ok, effort_too=True):
        """The engagement sensor faults (False) or recovers (True): the
        signal is *not available* meanwhile, page 53 holds the fault, and
        the application signal falls back to demand (3.3)."""
        if self.sources[1] == 0xFD:
            return
        rec = (1, 4, 3, 0xFF)              # degraded, sensor, disconnected
        if not ok:
            self.engagement = SIG_NOT_AVAILABLE
            if effort_too and self.sources[2] != 0xFD:
                self.effort = 0xFE
            self.raise_fault(*rec, degraded=False)
        else:
            self.engagement = self.demand if self.demand in (0, 1) else 0
            # unknown until the sensor's next reading (3.6 byte 5)
            if effort_too and self.sources[2] != 0xFD and self.effort == 0xFE:
                self.effort = 0xFF
            self.clear_fault(rec)
        self._signals_changed()

    def abs_cycle(self):
        """One release-and-reapply cycle; the first starts an episode."""
        if not self.abs_fitted:
            return
        if not self.in_episode:
            self.in_episode = True
            self.episode_t = self.now
            self.abs_state = 2
            self.episodes = (self.episodes + 1) & 0xFFFF
            if self.application is not None:
                self.application["episodes"] = min(
                    0xFF, self.application["episodes"] + 1)
        self.cycles = (self.cycles + 1) & 0xFFFF
        self.state_page_changed()           # page 2's counts (12.5)

    def abs_end(self):
        """The end of control: the episode is logged (3.12 event 17: the
        episode count and the episode's duration, uint16, 10 ms; saturating
        at 0xFFFC as page 3's duration does)."""
        if not self.in_episode:
            return
        self.in_episode = False
        self.abs_state = 1
        duration = min(0xFFFC, int((self.now - self.episode_t) // 10))
        self.log_event(EV_ABS_EPISODE, list(le(self.episodes, 2)) +
                       list(le(duration, 2)))
        self.state_page_changed()

    def wheel_lift_seen(self):
        """The ABS unit saw the rear wheel lift (page 2 byte 7, wrapping)."""
        if self.abs_fitted:
            self.wheel_lift = (self.wheel_lift + 1) & 0xFF
            self.state_page_changed()       # page 2 byte 7 (12.5)

    # Page 2 byte 1 bits 4-7: the category of each of the maker's modes
    # (parameter 21's Off, Road, Trail, Wet). Off is ABS state 4 on page 1,
    # not a category, so mode 0 reads "other".
    ABS_CATEGORY = {0: 0, 1: 1, 2: 2, 3: 3}

    def _pick(self, n):
        """3.7: while applied, page 1 at least every P1_EVERY messages
        (review 10: the declared refresh interval is met whatever else is
        due); page 1 after an edge; a summary page every fourth message;
        then the common schedule."""
        # messages the core sent without this pick (a stale-session clear
        # window, 14.1) count as not page 1
        if self._next_n is not None and n > self._next_n:
            self.since_p1 = min(0xFF, self.since_p1 + n - self._next_n)
        self._next_n = n + 1
        if self.app_signal and self.since_p1 + 1 >= self.P1_EVERY:
            self._pick_due(n)           # the core's due pages go later
            got = self.page1(), None, None
        else:
            got = self._pick_page(n)
        if got[1] is None and got[0][0] == 1:
            self.since_p1 = 0
        else:
            self.since_p1 = min(0xFF, self.since_p1 + 1)
        return got

    def _pick_page(self, n):
        if self.edge_left and not (self.wake48 or self.tagged_q):
            self.edge_left -= 1
            return self.page1(), None, None
        if self.summaries and n % 4 == 2 and self.features >> 17 & 3:
            # Pages 3 and 4 with feature bit 17, page 5 with bit 18 (3.6).
            pages = [p for p, bit in ((3, 17), (4, 17), (5, 18))
                     if self.features >> bit & 1]
            item = self.summaries[0]
            a, page = item[0], pages[item[2]]
            item[2] += 1
            if item[2] >= len(pages):
                item[1] -= 1
                item[2] = 0
                if item[1] <= 0:
                    self.summaries.pop(0)
            return self._summary_page(a, page), None, None
        return Component._pick(self, n)

    def _summary_page(self, a, page):
        if page == 3:
            return encode_page(self.kind, {
                "application": a["number"], "start": int(a["start"] // 10)
                & 0xFFFFFF, "duration": min(0xFFFC, int(a["duration"] // 10))},
                page=3)
        if page == 4:       # no speed source: speeds not supported
            return encode_page(self.kind, {
                "application_lo": a["number"] & 0xFF, "peak_effort": a["peak"],
                "abs_episodes": min(0xFF, a["episodes"]), "entry_speed": 0xFFFD,
                "exit_speed": 0xFFFD}, page=4)
        return encode_page(self.kind, {
            "application_lo": a["number"] & 0xFF, "distance": 0xFFFD,
            "work": 0xFFFD}, page=5)

    def kind_page(self, page):
        if page == 1:
            age = 0xFC if self.change_t is None else min(
                0xFC, int((self.now - self.change_t) // 10))
            return encode_page(self.kind, {
                "seq": self.seq, "demand": self.demand,
                "engagement": self.engagement, "count": self.count,
                "change_age": age, "effort": self.effort,
                "abs": self.abs_state, "fault": int(self.fault_bit),
                "calibration_needed": int(self.calibration_needed)}, page=1)
        if page == 2 and self.abs_fitted:
            return encode_page(self.kind, {
                "seq": self.seq,
                "category": self.ABS_CATEGORY.get(self.params.get(21, 1), 15),
                "abs_mode": self.params.get(21, 1), "episodes": self.episodes,
                "cycles": self.cycles, "wheel_lift": self.wheel_lift}, page=2)
        return None

    def kind_rotation(self, n):
        return 2 if self.abs_fitted and n % 8 == 4 else 1

    def data_value(self):
        p1 = self.kind_page(1)
        return encode_data("Brake Data", {
            "flags": 0, "signals": p1[1] >> 4, "count": self.count,
            "change_age": p1[4], "effort": self.effort, "status": p1[6]})


# --------------------------------------------------------------------------
# Active aero (future-components section 4)
# --------------------------------------------------------------------------

LOCK_UNLOCKED, LOCK_REQUESTED, LOCK_MOVING, LOCK_VERIFIED, LOCK_NOT_VERIFIED, \
    LOCK_FAILED = range(6)


class Aero(_Moving):
    """An aero element: a position 0-100 %, continuous (`resolution` %) or
    `discrete` [(semantic, position)], a lock with states, and guards for
    the maker's automation (4.6)."""

    kind = KIND_AERO
    data_name = "Aero Element Data"
    has_lock = True
    modes = (MODE_MANUAL, MODE_AUTOMATIC, MODE_SERVICE)
    motion_ops = (OP_MOVE_TO, OP_SET_POSITION)
    latency = (LATENCY_C, LATENCY_C)

    def __init__(self, discrete=None, resolution=5, lock_position=0,
                 fallback_position=0, feedback=1, rate_pct_ms=0.1,
                 power_loss_moves_to=None, rate_home_pct_ms=None,
                 element_type=0, input_records=False,
                 effects=(0x03, 0x00), **kw):
        self.discrete = list(discrete) if discrete else None
        self.effects = effects      # declaration 17: (rises, falls) masks
        self.resolution = resolution
        self.lock_position = lock_position
        self.fallback_position = fallback_position
        self.feedback = feedback            # 0 open loop, 1 estimated, 2 measured
        self.element_type = element_type
        self.rate = rate_pct_ms             # towards 100 %
        self.rate_home = rate_home_pct_ms or rate_pct_ms   # towards home
        self.records_page = input_records   # page 2 and feature bit 16
        self.input_records = collections.OrderedDict()   # qid -> dict
        self.record_n = 0
        self.power_loss_moves_to = power_loss_moves_to
        self.position = float(fallback_position)
        self.target = None
        self.lock = LOCK_UNLOCKED
        self.lock_proc = None
        self.inputs_fresh_t = None
        self.last_auto = None
        self.auto_moves = collections.deque()
        self.jam = False
        # 4.4: an estimated position is unknown from the first boot too,
        # until the reference run (follow-up accepted 2026-12-19)
        self._no_reference = feedback != 2
        super().__init__(**kw)

    def default_features(self):
        return FB_PARAMETERS | FB_HISTORY | FB_AUTOMATIC | \
            (FB_POSITION_SENSING if self.feedback == 2 else 0) | \
            ((1 << 16) if self.records_page else 0)

    def kind_declarations(self):
        out = [(16, {"type": self.element_type, "feedback": self.feedback,
                     "power_loss": 0,
                     "discrete": int(bool(self.discrete)), "fallback_hold": 0,
                     "lock_where_it_is": 0, "home_lowest": 1,
                     # FC 4.3 decl 16 byte 4: resolution, or the number
                     # of positions of a discrete element
                     "resolution": len(self.discrete) if self.discrete
                     else self.resolution,
                     "fallback_position": self.fallback_position,
                     "lock_position": self.lock_position}),
               (17, {"rises": self.effects[0], "falls": self.effects[1]}),
               (18, {"home_to_full_ms": self._full_travel_ms(self.rate),
                     "full_to_home_ms": self._full_travel_ms(self.rate_home)})]
        for i, (sem, pos) in enumerate(self.discrete or []):
            out.append((19, {"index": i, "count": len(self.discrete),
                             "position": pos, "semantic": sem}))
        return out

    @staticmethod
    def _full_travel_ms(rate):
        """Declaration 18: a full travel at `rate` %/ms in ms, saturating,
        rounded (a rate made from a whole ms gives that ms back)."""
        return min(0xFFFF, int(round(100 / rate))) if rate > 0 else 0xFFFF

    def lock_state(self):
        return self.lock

    def motion_survives(self, proc, reason):
        """The common rule (12.12, 9) spares the one motion to the lock
        position (it passes no gate) and, under a fault or a low battery,
        the element's own move to its safe position: the fallback, or a
        STOP's return or an automatic move whose destination is the safe
        position. Default for the least damage (owner ruling 2026-12-19): a
        commanded move, an automatic one and a STOP's return elsewhere
        stop; a move to the lock or the safe position goes on, because that
        is where stopping would have to go anyway (review d55671e7 01:
        whether a move is the fallback is kept explicitly, never read from
        its slot). A low battery is a warning (owner ruling 47, as ruling
        44 for every other kind): a rider's move in flight when it becomes
        low goes on, and stops when it becomes critical."""
        if proc is self.lock_proc:
            return True
        if reason == R_BATTERY and proc.slot != COMPONENT and \
                self.battery_warns():
            return True
        if proc.slot != COMPONENT or reason not in (R_FAULT, R_BATTERY):
            return False
        return bool(proc.data.get("fallback")) or \
            proc.fields.get("target") == self.fallback_position

    def _basis(self, done=False):
        """Page 1's position basis; `done`: a completion's basis, where 3
        is *already* and an unknown position is reported *assumed*."""
        if self.lock == LOCK_NOT_VERIFIED or self.feedback == 0:
            return BASIS_ASSUMED
        if self.feedback == 1 and getattr(self, "_no_reference", False):
            # 4.4: before its reference run (triage 2026-12-19)
            return BASIS_ASSUMED if done else BASIS_UNKNOWN
        return BASIS_MEASURED if self.feedback == 2 else BASIS_ESTIMATED

    def reference_done(self):
        """The element's own reference run (4.4) finished: an estimated
        position is known again."""
        if getattr(self, "_no_reference", False):
            self._no_reference = False
            self.state_page_changed()

    def validate_kind(self, proc):
        f = proc.fields
        if proc.opcode == OP_MOVE_TO:
            if f["target"] > 100:
                return REJECTED, R_OUT_OF_RANGE
            if self.discrete and f["target"] not in [p for _s, p in self.discrete]:
                return REJECTED, R_OUT_OF_RANGE
        if proc.opcode == OP_SET_POSITION and f["semantic"] not in [
                s for s, _p in (self.discrete or [])]:
            return REJECTED, R_OUT_OF_RANGE
        return None

    def accepted_target(self, target):
        """A continuous element takes the nearest resolution step (4.9)."""
        if self.discrete or not self.resolution:
            return target
        step = self.resolution
        return min(100, int((target + step / 2.0) // step * step))

    def op_move_to(self, proc):
        self._move(proc, self.accepted_target(proc.fields["target"]))

    def op_set_position(self, proc):
        pos = dict(self.discrete)[proc.fields["semantic"]]
        self._move(proc, pos)

    def do_goto(self, proc, value):
        if not self.discrete or value not in dict(self.discrete):
            return self._set(proc, REJECTED, R_OUT_OF_RANGE)
        self._move(proc, dict(self.discrete)[value])

    def _to_safe(self, target):
        """Owner ruling 44: a move to the fallback position, the safe
        state, which a critical battery does not refuse."""
        return target == self.fallback_position

    def _move(self, proc, target, lock_motion=False):
        # A low battery is a warning (owner rulings 43, 44): the fallback
        # runs and the rider may override it; the motion gate refuses only
        # at critical, and never a move to the safe state.
        if not lock_motion and self._gate_or_refuse(
                proc, powered=not self._to_safe(target)):
            return
        self._sent_to(target)
        start = self._from(proc)
        self._supersede_motion(proc)
        proc.data["from"] = start
        self.target = target
        if abs(self.position - target) < 0.5:
            self.target = None
            if not lock_motion:
                self._done(proc, BASIS_ALREADY)
            return
        if not proc.reported or proc.state != EXECUTING:
            self._set(proc, EXECUTING, R_NONE, progress=0,
                      remaining=_remaining_s(abs(self.position - target) /
                                             self._rate_to(target)))

    def _rate_to(self, target):
        """Motion times may differ by direction (4.3, declaration 18)."""
        return self.rate if target > self.position else self.rate_home

    def _from(self, proc):
        """Where a motion begins, for a STOP's return (actuator 9): the
        start of the motion it supersedes, else the position now."""
        old = self.motion
        if old is not None and old is not proc and not old.terminal and \
                old.data.get("from") is not None:
            return old.data["from"]
        return int(round(self.position))

    # --- STOP and CANCEL (owner ruling 2026-12-19, actuator 9) ---

    def stop_default(self, proc):
        """Every position of an aero element is ride-safe (4.3), but one
        left part way is none the rider chose, and a lock left part way
        would hold the element still until a stationary unlock. So the lock
        motion finishes (the element locks), a STOP's own return finishes,
        the fallback to the safe position finishes (a STOP never reverses
        it while its cause, a low battery say, still stands: review
        d55671e7 01), and any other move goes back to where it began at
        once. In teach it stops where it is instead, and so does a return
        (stop_as, 16.6)."""
        if proc is self.lock_proc or proc.data.get("fallback") or \
                proc.data.get("return") and self.teach is None:
            return STOP_FINISH
        return STOP_RETURN

    def stop_as(self, proc, policy):
        lock = proc is self.lock_proc
        if proc.data.get("fallback") and policy != STOP_KEEP:
            # the fallback is never reversed: a manufacturer's RETURN or
            # FINISH_RETURN finishes it; its KEEP stops it where it is
            policy = STOP_FINISH
        if policy == STOP_FINISH:
            return True                 # it goes on to its end
        if policy == STOP_KEEP and not lock:
            return False
        start, target = proc.data.get("from"), self.target
        if lock:
            # The lock is given up, never left *moving to lock position*
            # with nothing moving (4.5): the element is unlocked. A lock
            # given up is not driven on to the lock position first: a
            # FINISH_RETURN there is a RETURN.
            if policy == STOP_FINISH_RETURN:
                policy = STOP_RETURN
            self.lock_proc = None
            self.locked = False
            self.lock = LOCK_UNLOCKED
            self.log_event(EV_LOCK_CHANGED, [self.lock, COMPONENT])
            self.state_page_changed()
        self.stop_motion()
        self._set(proc, CANCELLED, R_NONE)
        if self.teach is not None:
            return True                 # 16.6: no move starts in teach
        if policy == STOP_RETURN and start is not None:
            self._own_move(start, origin=start)
        elif policy == STOP_FINISH_RETURN and target is not None:
            self._own_move(target, then=start, origin=start)
        return True

    def _own_move(self, target, then=None, origin=None):
        """A STOP's own motion (slot COMPONENT): to `target`, then (if
        given) back to `then`. `origin` is where the motion it replaces
        began, the last settled position: a return is no settling, so a
        move that supersedes it, and a STOP of that, still go back there
        (actuator 9, review d55671e7 08)."""
        if abs(self.position - target) < 0.5:
            if then is not None:
                self._own_move(then, origin=origin)
            return
        proc = self._own_motion(OP_MOVE_TO, {"target": target})
        self._supersede_motion(proc)
        proc.data.update({"from": origin if origin is not None
                          else int(round(self.position)), "then": then,
                          "return": True})
        self.target = target
        proc.state = EXECUTING

    # --- input records (2.5, 4.6) ---

    def input_timeout_ms(self):
        return 10.0 * (self.params.get(P_LISTEN_TIMEOUT) or 200)

    def hear_input(self, quantity, value, source=1, age_ms=0.0, used=True):
        """An input the automation uses: its own sensor (source 0) or
        another sensor heard directly (1, section 2.13). The age counts
        from the original measurement (2.5)."""
        self.input_records[quantity] = {
            "value": value, "t": self.now - age_ms, "source": source,
            "used": used}
        if self._inputs_all_fresh():
            self.inputs(True)

    def input_validity(self, quantity):
        rec = self.input_records[quantity]
        return 0 if self.now - rec["t"] <= self.input_timeout_ms() else 2

    def _inputs_all_fresh(self):
        used = [q for q, r in self.input_records.items() if r["used"]]
        return bool(used) and all(self.input_validity(q) == 0 for q in used)

    def input_record_page(self, quantity):
        rec = self.input_records[quantity]
        value = rec["value"] if self.input_validity(quantity) != 3 else 0xFFFF
        return encode_page(self.kind, {
            "quantity": quantity, "value": value,
            "validity": self.input_validity(quantity), "source": rec["source"],
            "calibration": 3, "used": int(rec["used"]),
            "triggered": int(quantity == getattr(self, "trigger_q", None)),
            "age_ms": min(0xFFFC, int(self.now - rec["t"])),
            "seq": self.seq}, page=2)

    def kind_rotation(self, n):
        if self.records_page and self.input_records and n % 4 == 2:
            # The rotation steps through the inputs; a requested page 2
            # (page 70) shows the record the rotation last sent and does
            # not step it, so building an answer twice changes nothing.
            self.record_n += 1
            return 2
        return 1

    def op_lock(self, proc):
        if self.lock in (LOCK_VERIFIED, LOCK_NOT_VERIFIED):
            return self._done(proc, BASIS_ALREADY)
        if self.teach is not None and self.lock != LOCK_MOVING and \
                abs(self.position - self.lock_position) >= 0.5:
            # 16.6: no command starts a motion in teach
            return self._set(proc, BLOCKED, R_MODE)
        self.locked = True
        self._void_undecided()
        self._start_lock_motion(proc)

    def _start_lock_motion(self, proc):
        self.lock = LOCK_MOVING
        self.lock_proc = proc
        self.log_event(EV_LOCK_CHANGED, [self.lock, proc.slot & 0xFF])
        if abs(self.position - self.lock_position) < 0.5:
            self._sent_to(self.lock_position)
            return self._lock_reached()
        proc.executed = True
        self._move(proc, self.lock_position, lock_motion=True)

    def _lock_reached(self):
        self.lock = LOCK_NOT_VERIFIED if self.feedback == 0 or \
            getattr(self, "_no_reference", False) else LOCK_VERIFIED
        self.log_event(EV_LOCK_CHANGED, [self.lock, COMPONENT])
        proc = self.lock_proc
        self.lock_proc = None
        self.target = None
        if proc is not None and not proc.terminal and proc.slot != COMPONENT:
            proc.executed = True
            self._set(proc, COMPLETED, self._basis(done=True))
        elif proc is not None and self.motion is proc:
            self.motion = None
        self.state_page_changed()

    # OWNER-PENDING: UNLOCK while the lock motion is in progress. "cancel"
    # (recommended): UNLOCK cancels the lock motion and the state becomes
    # Unlocked; "refuse": UNLOCK is *blocked: busy* until the motion ends;
    # "continue": the motion goes on as a plain move and sets no lock
    # state. Before 2026-12-19 the model let the motion run on and end in
    # *locked, verified* with the element unlocked.
    UNLOCK_DURING_LOCK_MOTION = "cancel"

    def lock_now(self, slot=LOCAL):
        """The element's own lock control: the same lock motion as LOCK
        (4.5), so the lock state never says Unlocked while locked."""
        if self.lock in (LOCK_VERIFIED, LOCK_NOT_VERIFIED):
            return
        self.locked = True
        self._void_undecided()
        proc = Procedure(slot, 0, OP_LOCK, CLS_MODE, TRANSPORT_RADIANT, {},
                         arrived=self.now, reported=True, rank=RANK_RIDER)
        self._start_lock_motion(proc)

    def _end_lock_motion_for_unlock(self, proc):
        """UNLOCK meets the lock motion: True when UNLOCK was refused."""
        m = self.lock_proc
        if m is None or self.lock != LOCK_MOVING:
            return False
        policy = self.UNLOCK_DURING_LOCK_MOTION
        if policy == "refuse":
            self._set(proc, BLOCKED, R_BUSY)
            return True
        self.lock_proc = None
        if policy == "cancel" and self.motion is m and not m.terminal:
            self.stop_motion()
            self.left_fallback()            # ended part way (9)
            if m.slot != COMPONENT:
                self._set(m, CANCELLED, R_NONE)
            else:
                self.motion = None
        return False

    def op_unlock(self, proc):
        if self.lock == LOCK_UNLOCKED:
            return self._done(proc, BASIS_ALREADY)
        if self.activity != STATIONARY:
            return self._set(proc, BLOCKED, R_NOT_STATIONARY)
        if self._end_lock_motion_for_unlock(proc):
            return
        self.locked = False
        self.lock = LOCK_UNLOCKED
        self.log_event(EV_LOCK_CHANGED, [self.lock, proc.slot & 0xFF])
        self.state_page_changed()
        self._done(proc)

    def op_clear_fault(self, proc):
        """A jam is a fault that needs CLEAR_FAULT or a restart (2.14):
        both end it, so the element moves again."""
        if self.faults:
            self.jam = False
        Component.op_clear_fault(self, proc)

    def _on_power_loss(self):
        """Power loss is mechanical; a locked element re-locks at restart.
        Power-up: no automatic move until the inputs are fresh. A jam ends
        with the restart (2.14)."""
        self.jam = False
        if self.power_loss_moves_to is not None:
            self.position = float(self.power_loss_moves_to)
        self.target = None
        self.inputs_fresh_t = None
        self._no_reference = self.feedback != 2
        if self.locked:
            proc = Procedure(COMPONENT, 0, OP_LOCK, CLS_MODE, TRANSPORT_RADIANT,
                             {}, arrived=self.now, reported=True)
            self.lock_proc = None
            self._start_lock_motion(proc)
        else:
            self.lock = LOCK_UNLOCKED

    def inputs(self, fresh=True):
        """The automation's inputs: fresh (True) or stale (False)."""
        if fresh:
            self.fallback_waits.discard("inputs")
            if self.inputs_fresh_t is None:
                self.inputs_fresh_t = self.now
            return
        was = self.inputs_fresh_t
        self.inputs_fresh_t = None
        if was is None:
            return
        if self.teach is None:
            self._inputs_lost()
        elif MODE_AUTOMATIC in (self.mode, self.mode_before_setup):
            self.fallback_waits.add("inputs")       # 16.6

    def _inputs_lost(self):
        """In automatic mode the fallback runs (4.6 rule 1)."""
        if self.mode == MODE_AUTOMATIC and not self.locked:
            self.decision_reason = DR_INPUT_LOST
            self.log_event(EV_FALLBACK, [1, self.param(P_COMM_LOSS_BEHAVIOUR)])
            self._auto_move(self.fallback_position, DR_INPUT_LOST, guard=False,
                            fallback=True)

    def automatic_change(self, target, reason, trigger=None):
        """A change the maker's automation wants. Refused (False) when not
        automatic, locked, overridden, inputs stale, inside the minimum
        dwell, or over the moves-per-minute limit, or with a low battery
        (4.9: the element stays at its fallback; owner ruling 43 lets the
        rider override it, not the automation)."""
        if self.mode != MODE_AUTOMATIC or self.teach is not None or \
                self.locked or \
                self._override_active() or self.inputs_fresh_t is None or \
                self.battery_low():
            return False
        if not self._listed(target):
            return False                # 4.9: only a listed position
        if trigger is not None:
            self.trigger_q = trigger
        if not self._auto_move(target, reason, guard=True):
            return False
        # no longer where the fallback put it (owner ruling 83)
        if target != self.fallback_position and self.left_fallback():
            self.state_page_changed()
        return True

    def _auto_move(self, target, reason, guard, fallback=False):
        if guard:
            dwell = 100.0 * (self.params.get(16) or 0)
            if self.last_auto is not None and self.now - self.last_auto < dwell:
                return False
            while self.auto_moves and self.now - self.auto_moves[0] >= 60000:
                self.auto_moves.popleft()
            if len(self.auto_moves) >= (self.params.get(17) or 30):
                return False
        before = int(round(self.position))
        proc = Procedure(COMPONENT, 0, OP_MOVE_TO, CLS_MOTION, TRANSPORT_RADIANT,
                         {"target": target}, arrived=self.now, reported=True,
                         rank=RANK_AUTOMATION)
        start = self._from(proc)
        self._supersede_motion(proc)
        proc.data["from"] = start
        if fallback:
            proc.data["fallback"] = True    # review d55671e7 01
        self.target = target
        proc.state = EXECUTING
        self.last_auto = self.now
        self.auto_moves.append(self.now)
        self.decision_reason = reason
        self.target_rank = RANK_AUTOMATION
        self.log_event(EV_AUTOMATIC_CHANGE, [reason, before, target])
        return True

    def _listed(self, target):
        return not self.discrete or target in dict(self.discrete).values()

    def _bound_for(self):
        """Where the element is going, or is."""
        return self.position if self.target is None else self.target

    def _sent_to(self, target):
        """A command, or the rider at the element, sends it to `target`:
        away from the fallback position it is no longer *at fallback* (9,
        owner ruling 88); where it was going already changes nothing."""
        if abs(self._bound_for() - target) >= 0.5 and \
                not self._to_safe(target) and self.left_fallback():
            self.state_page_changed()

    def local_move(self, target):
        """The element's own control (a button on a helmet vent): the rank
        of the rider (actuator section 8, rule 1). None for a position a
        discrete element does not list (4.9), as for the motion gate."""
        if not self._listed(target):
            return None
        proc = Procedure(LOCAL, 0, OP_MOVE_TO, CLS_MOTION, TRANSPORT_RADIANT,
                         {"target": target}, arrived=self.now, reported=True,
                         rank=RANK_RIDER)
        bad = self.motion_gate(
            proc, powered=not self._to_safe(self.accepted_target(target)))
        if bad is not None:
            return None
        self._move(proc, self.accepted_target(target))
        self._override_note(proc)
        return proc

    def on_low_battery(self):
        """Owner rulings 43, 47: the element falls back to its safe
        position when the battery becomes low, and again when it becomes
        critical. A rider's move in flight when it becomes low has gone on
        (motion_survives): the rider has overridden the fallback, which
        does not run for this crossing, then or when the move ends."""
        m = self.motion
        if self.battery_warns() and m is not None and not m.terminal and \
                m is not self.lock_proc and m.slot != COMPONENT:
            return
        if self.teach is not None:
            self.fallback_waits.add("battery")      # 16.6
            return
        if not self.locked:
            self.at_fallback = True
            self.log_event(EV_FALLBACK, [2, self.param(P_COMM_LOSS_BEHAVIOUR)])
            self._auto_move(self.fallback_position, DR_BATTERY, guard=False,
                            fallback=True)

    def fallback(self):
        self._auto_move(self.fallback_position, DR_INPUT_LOST, guard=False,
                        fallback=True)

    def stop_motion(self):
        """The motion stops where it is. The lock motion stopped by the
        gate rule (a manufacturer's motion_policy) is *lock failed* (4.5),
        never *moving to lock position* with nothing moving."""
        if self.lock_proc is not None and self.motion is self.lock_proc and \
                self.lock == LOCK_MOVING:
            self.lock = LOCK_FAILED
            self.lock_proc = None
            self.log_event(EV_LOCK_CHANGED, [self.lock, COMPONENT])
        self.target = None

    def jam_now(self):
        """The mechanism jams: the motion fails; a lock in progress fails."""
        self.jam = True
        if self.motion is not None and not self.motion.terminal:
            m = self.motion
            if self.lock_proc is m:
                self.lock = LOCK_FAILED
                self.lock_proc = None
                self.log_event(EV_LOCK_CHANGED, [self.lock, COMPONENT])
            self.target = None
            if m.slot != COMPONENT:
                self._set(m, FAILED, R_FAULT)
            self.motion = None
        # not working, mechanism, jammed (2.14; owner ruling 22)
        self.raise_fault(severity=2, part=5, failure=5)

    def tick_kind(self):
        dt = self.now - getattr(self, "_last_tick", self.now)
        self._last_tick = self.now
        if self.input_records and self.inputs_fresh_t is not None and \
                not self._inputs_all_fresh():
            self.inputs(False)              # 4.6 rule 1: an input went stale
        if self.fallback_waits and self.teach is None:
            # what waited for teach to end, if its cause still holds (16.6)
            waits, self.fallback_waits = self.fallback_waits, set()
            if "inputs" in waits:
                self._inputs_lost()
            if "battery" in waits and self.battery_low():
                self.on_low_battery()
        m = self.motion
        if m is None or self.target is None or self.jam:
            return
        step = self._rate_to(self.target) * dt
        if abs(self.target - self.position) <= step:
            self.position = float(self.target)
            self.target = None
            self.state_page_changed()
            if self.lock_proc is m:
                return self._lock_reached()
            if m.slot == COMPONENT:
                self.motion = None
                if m.data.get("then") is not None:
                    self._own_move(m.data["then"], origin=m.data.get("from"))
            else:
                self._set(m, COMPLETED, self._basis(done=True))
        else:
            self.position += step if self.target > self.position else -step

    def _aero_page1(self, page):
        last_state, _ = self.last_byte()
        if page == 1:
            return encode_page(self.kind, {
                "seq": self.seq, "mode": self.mode,
                "requested": self.target if self.target is not None else 0xFF,
                "position": int(round(self.position)), "basis": self._basis(),
                "moving": int(self.target is not None),
                "fault": int(self.fault_bit), "override": self.override_bit,
                "at_fallback": int(self.at_fallback),
                "request_present": int(self.target is not None),
                "lock": self.lock, "last_state": last_state,
                "decision_reason": self.decision_reason}, page=1)
        return None

    def kind_page(self, page):
        if page == 2:
            if not self.input_records:
                return None
            qids = list(self.input_records)
            q = qids[(self.record_n - 1) % len(qids)]
            return self.input_record_page(q)
        return self._aero_page1(page)

    def data_value(self):
        p1 = self.kind_page(1)
        fields = {"flags": 1, "mode": self.mode, "requested": p1[2],
                  "position": p1[3], "status": p1[4], "lock_and_last": p1[5],
                  "decision_reason": self.decision_reason}
        if self.records_page and self.input_records:
            fields["flags"] |= 2
            fields["records"] = [
                unpack(_record_layout_for(self.kind, q),
                       self.input_record_page(q)) for q in self.input_records]
        return encode_data("Aero Element Data", fields)


# --------------------------------------------------------------------------
# Tire pressure actuator (future-components section 5)
# --------------------------------------------------------------------------

SRC_OTHER, SRC_WHEEL_PUMP, SRC_ELECTRIC_PUMP, SRC_RESERVOIR, SRC_CARTRIDGE = \
    range(5)
TIRE_MAINTAIN = MODE_AUTOMATIC
# Page 1 measurement validity, FC 5.3: valid, provisional (settling, or
# measured while flowing), unavailable, faulted. Staleness is page 2's age.
V_VALID, V_PROVISIONAL, V_UNAVAILABLE, V_FAULTED = 0, 1, 2, 3
# Page 53 records (severity, part, failure) of FC 2.14's table.
TIRE_FAULT_SENSOR = (2, 4, 3)    # not working, sensor, no signal
# Without a simulated sensor, the ages before the first reading: both page
# 2 ages saturate (radiant_act_tire.h RADIANT_ACT_TIRE_NO_READING_MS).
TIRE_NO_READING_MS = 252000.0
# How long the air settles after a change before a reading is one at rest, on
# a device that declares no settle time (RADIANT_ACT_TIRE_SETTLE_MS).
TIRE_SETTLE_MS = 3000
TIRE_FAULT_LEAK = (1, 0, 8)      # degraded, other, leaking
EV_TIRE_COMPLETED, EV_TIRE_LEAK, EV_TIRE_PUNCTURE = 16, 17, 18
EV_TIRE_REFUSED_BY_LIMIT, EV_TIRE_LIMITS_CHANGED = 21, 22


def _u16(v):
    """A pressure as an event's uint16 (hPa, inside 0-0xFFFC)."""
    return le(max(0, min(0xFFFC, int(round(v)))), 2)


class Tire(_Moving):
    """A tire actuator. Pressures in hPa (floats inside). `inflate` and
    `deflate` say which directions it has; rates in hPa/s."""

    kind = KIND_TIRE
    data_name = "Tire Data"
    modes = (MODE_MANUAL, TIRE_MAINTAIN, MODE_SERVICE)
    auto_keeps_setpoint = True
    motion_ops = (OP_HOLD, OP_STEP, OP_APPLY_PRESET)
    kind_ops = {OP_TIRE_SET_PRESSURE: CLS_MOTION}
    latency = (LATENCY_D, LATENCY_D)

    def __init__(self, inflate=True, deflate=True, source=SRC_ELECTRIC_PUMP,
                 hw_floor=500, hw_ceiling=8000, resolution=10,
                 inflate_rate=20.0, deflate_rate=50.0, min_wheel_speed=0xFD,
                 static_only=False, settle_ms=0xFFFD, pressure=3000.0,
                 has_lock=False, quality=(20, 0xFD, 10, 20), inflate_per_km=100,
                 simulated_sensor=True, leak_effort_s=120, **kw):
        self.inflate = inflate
        # 5.8 rule 6 (owner ruling 2026-12-19): how long the pump keeps
        # inflating against a leak it cannot outrun, s (the maker's, for
        # its battery and heat); 0 stops at once
        self.leak_effort_ms = 1000.0 * leak_effort_s
        self.inflate_per_km = inflate_per_km    # hPa/km, a wheel-driven pump
        # Declaration 18: accuracy fixed (hPa), accuracy scaling (0.1 %),
        # resolution (hPa, the one targets are taken at), minimum
        # tolerance (hPa).
        self.quality = (quality[0], quality[1], min(0xFF, resolution),
                        quality[3])
        # The model simulates the pump, valves and sensor: its dead
        # reckoning is the reading, and `pressure` the first valid one.
        # False: the pressure is known only from measure(), a change
        # completes on a reading, and one with no reading for the step
        # basis age fails *sensor* (5.6, 5.8 rule 7), as on a real device.
        self.simulated_sensor = simulated_sensor
        self.deflate = deflate
        self.source = source
        self.hw = (hw_floor, hw_ceiling)
        self.resolution = resolution
        self.rates = (inflate_rate, deflate_rate)
        self.min_wheel_speed = min_wheel_speed
        self.static_only = static_only
        self.settle_ms = settle_ms
        self.pressure = float(pressure)
        self.measured_t = 0.0
        self.valid = True
        self.wheel_speed = 0
        self.too_hot = False
        self.reservoir_empty = False
        self.target = None
        self.target_set = False
        # The target was taken from a reading before `rest_t`: it follows the
        # readings until then, and Maintain waits (_rest_at).
        self.settling = False
        self.has_lock = has_lock
        self.leak_rate = 0.0
        # The reservoir (page 4, source 3): level %, pressure hPa, capacity
        self.reservoir = {"level": 100, "reservoir_pressure": 20000,
                          "cartridges": 0xFF, "capacity": 0xFFFF}
        super().__init__(**kw)
        self.measured_t = self.now
        self.verified = self.pressure      # last static, settled reading (5.3)
        self.verified_t = self.now
        self.last_valid = self.pressure     # HOLD's target (5.6)
        if not simulated_sensor:
            # no reading yet: nothing invented; the ages saturate
            self.pressure = 0.0
            self.valid = False
            self.last_valid = None
            self.verified = 0.0
            self.measured_t = self.verified_t = self.now - TIRE_NO_READING_MS
        self.rest_t = self.now      # a reading from here on is one at rest

    def default_features(self):
        """Bits 16-31 as FC 5.12 defines them: 16 inflate, 17 deflate,
        18 maintain (inflate-capable, set_mode_ok), 19 the reservoir page
        (sent when the source is a reservoir or a cartridge), 21 lock, 23
        relative steps (STEP is always taken)."""
        return FB_PARAMETERS | FB_HISTORY | FB_POSITION_SENSING | \
            ((1 << 16) if self.inflate else 0) | ((1 << 17) if self.deflate
                                                  else 0) | \
            ((1 << 18) if self.inflate else 0) | \
            ((1 << 19) if self.has_reservoir_page() else 0) | \
            ((1 << 21) if self.has_lock else 0) | (1 << 23)

    def has_reservoir_page(self):
        """Page 4 and bit 19 (FC 5.9, 5.10): an inflating device whose
        source is a refillable reservoir or a single-use cartridge (review
        15: the cartridge was left out)."""
        return self.inflate and self.source in (SRC_RESERVOIR, SRC_CARTRIDGE)

    def kind_declarations(self):
        return [(16, {"inflation_source": self.source if self.inflate else 0xFD,
                      "deflation_method": 1 if self.deflate else 0xFD,
                      "valves_closed": 1, "static_only": int(self.static_only),
                      "min_wheel_speed": self.min_wheel_speed,
                      "settle_ms": self.settle_ms}),
                (17, {"inflate_rate": min(0xFFFC, int(round(10 * self.rates[0])))
                      if self.inflate else 0xFFFD,
                      "deflate_rate": min(0xFFFC, int(round(10 * self.rates[1])))
                      if self.deflate else 0xFFFD,
                      "inflate_per_km": self.inflate_per_km
                      if self.source == SRC_WHEEL_PUMP and self.inflate
                      else 0xFFFD}),
                (18, dict(zip(("accuracy_fixed", "accuracy_pct", "resolution",
                               "min_tolerance"), self.quality))),
                (19, {"floor": self.hw[0], "ceiling": self.hw[1]})]

    # --- measurement ---

    def measure(self, pressure=None, valid=True):
        """A reading from the component's own sensor."""
        if pressure is not None:
            self.pressure = float(pressure)
        self.valid = valid
        if valid:
            self.measured_t = self.now
            self.last_valid = self.pressure
            if self.motion is None or self.motion.state != EXECUTING:
                self._verify()
            if self.settling:
                was = self.target
                self._rest_at(self.pressure)
                if self.target != was:
                    self.state_page_changed()
        elif self.motion is not None and self.motion.state == EXECUTING:
            self._fail(self.motion, R_SENSOR)
            # FC 2.14: not working, part 4 sensor, failure 3 no signal
            self.raise_fault(*TIRE_FAULT_SENSOR)

    def _verify(self):
        self.verified = self.pressure
        self.verified_t = self.now

    def validity(self):
        """Page 1's measurement validity, FC 5.3's table: faulted with the
        sensor fault raised, unavailable with no valid reading, provisional
        while a change flows or settles, else valid. How old the reading
        is goes on page 2 (its measurement age), not here."""
        if not self.valid:
            return V_FAULTED if TIRE_FAULT_SENSOR in [
                f[:3] for f in self.faults] else V_UNAVAILABLE
        if self.tire_activity() in (1, 2, 3):
            return V_PROVISIONAL
        return V_VALID

    def tire_activity(self):
        """Page 1 byte 1 bits 4-7 (5.10): what the pump is doing."""
        m = self.motion
        if m is None or m.terminal:
            return 0
        if m.state != EXECUTING:
            return 4
        if self.target is not None and self.pressure == self.target:
            return 3                    # at the target, settling
        return 1 if self.target is not None and self.target > self.pressure \
            else 2

    def fresh(self):
        age = 1000.0 * (self.params.get(23) or 10)
        return self.valid and self.now - self.measured_t <= age

    def limits(self):
        """The effective limits: hardware, installation and operating
        intersected (5.4); None until the installation limits are set."""
        inst = (self.params.get(16), self.params.get(17))
        if None in inst:
            return None
        lo, hi = max(self.hw[0], inst[0]), min(self.hw[1], inst[1])
        op = (self.params.get(18), self.params.get(19))
        if op[0] is not None:
            lo = max(lo, op[0])
        if op[1] is not None:
            hi = min(hi, op[1])
        return lo, hi

    def validate_parameter(self, pid, value):
        """Installation limits inside hardware, operating inside
        installation (5.4)."""
        p = dict(self.params)
        p[pid] = value
        if pid in (16, 17):
            v = value
            if not self.hw[0] <= v <= self.hw[1]:
                return REJECTED, R_OUT_OF_RANGE
        if pid in (18, 19):
            lo, hi = p.get(16), p.get(17)
            if lo is None or hi is None or not lo <= value <= hi:
                return REJECTED, R_OUT_OF_RANGE
        if p.get(16) is not None and p.get(17) is not None and p[16] > p[17]:
            return REJECTED, R_OUT_OF_RANGE
        # 5.3: a tolerance below the declared minimum is refused
        if pid == 22 and value < self.quality[3]:
            return REJECTED, R_OUT_OF_RANGE
        # 5.8 rule 4: the declared communication-loss behaviour is Hold
        if pid == P_COMM_LOSS_BEHAVIOUR and value != COMM_HOLD:
            return REJECTED, R_NOT_SUPPORTED
        return None

    def target_allowed(self, target, start):
        """5.4, 5.8 rules 2 and 3: inside the effective limits and at most
        the maximum change from `start`, whoever set it."""
        lim = self.limits()
        return lim is not None and lim[0] <= target <= lim[1] and \
            abs(target - start) <= (self.params.get(24) or 0xFFFC)

    def tolerance(self):
        return self.params.get(22) or 50

    # --- commands (5.6) ---

    def kop_10(self, proc):
        self._set_pressure(proc, proc.fields["target"])

    def _set_pressure(self, proc, target):
        """The order of checks of 5.6 (check 1 is the common pipeline)."""
        lim = self.limits()
        if lim is None:
            return self._set(proc, BLOCKED, R_NOT_CONFIGURED)
        target = int(round(target / float(self.resolution))) * self.resolution
        if not lim[0] <= target <= lim[1]:
            # FC 5.14 event 21: the target and the limit it crossed
            self.log_event(EV_TIRE_REFUSED_BY_LIMIT, list(
                _u16(target) + _u16(lim[0] if target < lim[0] else lim[1])))
            return self._set(proc, REJECTED, R_OUT_OF_RANGE)
        # (from a valid pressure only: an invalid one is check 5's)
        if self.valid and abs(target - self.pressure) > \
                (self.params.get(24) or 0xFFFC):
            return self._set(proc, REJECTED, R_OUT_OF_RANGE)
        if self._gate_or_refuse(proc):
            return
        if not self.fresh():
            return self._set(proc, BLOCKED, R_MEASUREMENT_STALE)
        if abs(target - self.pressure) <= self.tolerance():
            self._supersede_motion(proc)
            self.target = float(target)
            self.target_set = True
            self.settling = False
            return self._done(proc, BASIS_ALREADY)
        up = target > self.pressure
        if up and not self.inflate or not up and not self.deflate:
            return self._set(proc, REJECTED, R_DIRECTION)
        old = self.motion
        if old is not None and not old.terminal and "prev_target" in old.data \
                and old.data.get("t_run") is None:
            prev = old.data["prev_target"]
        else:
            prev = (self.target, self.target_set)
        self._supersede_motion(proc)
        self.target = float(target)
        self.target_set = True
        self.settling = False
        proc.data.update(start=self.pressure, t_run=None, run_ms=0.0,
                         prev_target=prev)
        self._advance_state(proc)

    def _set(self, proc, state, reason=None, progress=None, remaining=None):
        """A change that never started and ends expired or blocked rests
        where the tire is (_rest): no target is put back (owner ruling
        2026-12-19, FC 5.6). After one that ran, the air settles (a
        simulated sensor's reading is exact at once)."""
        was_terminal = proc.terminal
        super()._set(proc, state, reason, progress, remaining)
        if not was_terminal and proc.data.get("t_run") is not None and \
                not self.simulated_sensor:
            self.rest_t = self.now + (self.settle_ms if self.settle_ms <
                                      0xFFFD else TIRE_SETTLE_MS)
        if not was_terminal and state in (EXPIRED, BLOCKED) and \
                "prev_target" in proc.data and proc.data.get("t_run") is None:
            proc.data.pop("prev_target")
            self._rest()

    def _rest(self):
        """After a failed or expired change or Maintain top-up the tire
        rests where it is (owner ruling 2026-12-19, FC 5.6): no target, so
        nothing restores an older one and Maintain never retries on its
        own; a new command sets the next. A low battery is HOLD's rule
        instead (on_low_battery: the target becomes the pressure)."""
        self.target, self.target_set = None, False
        self.settling = False

    def _rest_at(self, pressure):
        """A stop makes `pressure` the target. A reading taken while air
        flowed, or before it settled, is off; the target then follows the
        readings to the first one at rest (measure)."""
        self.target = round(pressure)
        self.settling = self.measured_t < self.rest_t

    def _fail(self, proc, reason):
        """A change or a Maintain top-up that fails: the tire rests where
        it is (_rest)."""
        proc.data.pop("prev_target", None)
        self._rest()
        self._set(proc, FAILED, reason)

    def _execution_limit_ms(self, proc):
        limit = self.params.get(25) or 0
        if limit:
            return 1000.0 * limit
        rate = self.rates[0] if self.target > proc.data["start"] else self.rates[1]
        return 2000.0 * abs(self.target - proc.data["start"]) / rate + 10000.0

    def _advance_state(self, proc):
        if self.source == SRC_WHEEL_PUMP and self.target > self.pressure and \
                self.wheel_speed < self.min_wheel_speed:
            if proc.state != PENDING or proc.reason != R_WAIT_WHEEL_SPEED:
                self._set(proc, PENDING, R_WAIT_WHEEL_SPEED)
            return False
        if self.too_hot:
            state = EXECUTING if proc.data.get("t_run") is not None else PENDING
            if proc.state != state or proc.reason != R_TOO_HOT:
                self._set(proc, state, R_TOO_HOT)
            return False
        if proc.state != EXECUTING or proc.reason != R_NONE:
            if proc.data.get("t_run") is None:
                if not self.fresh():          # 5.8 rule 7, at the start
                    self._set(proc, BLOCKED, R_MEASUREMENT_STALE)
                    return False
                proc.data["t_run"] = self.now
            self._set(proc, EXECUTING, R_NONE, progress=self._progress(proc),
                      remaining=self._remaining(proc))
        return True

    def _progress(self, proc):
        span = abs(self.target - proc.data["start"])
        if not span:
            return 100
        return max(0, min(100, int(100 * abs(self.pressure - proc.data["start"])
                                   / span)))

    def _remaining(self, proc):
        rate = self.rates[0] if self.target > self.pressure else self.rates[1]
        return _remaining_s(1000.0 * abs(self.target - self.pressure) / rate)

    def op_hold(self, proc):
        """Close the valves; the target becomes the last valid pressure
        (in Maintain, the setpoint), and after a change the one the tire
        comes to rest at (_rest_at). Always obeyed."""
        m = self.motion
        if m is not None and not m.terminal:
            self._set(m, CANCELLED, R_NONE)
        # 5.6: the last valid pressure
        if self.valid:
            self._rest_at(self.pressure)
        elif self.last_valid is not None:
            self._rest_at(self.last_valid)
        self._done(proc)

    def op_cancel(self, proc):
        self.op_hold(proc)

    def op_stop(self, proc):
        self.op_hold(proc)

    def op_step(self, proc):
        self.do_step(proc, proc.fields["steps"])

    def do_step(self, proc, n):
        """What STEP steps from (5.6): the setpoint in Maintain; in Manual
        the target of a change that is running or waiting, otherwise the
        current pressure if valid and fresh (else measurement stale)."""
        running = self.motion is not None and self.motion.state in (
            PENDING, EXECUTING, ACCEPTED)
        if self.mode == TIRE_MAINTAIN and self.target is not None or running:
            base = self.target
        elif self.fresh():
            base = self.pressure
        else:
            return self._set(proc, BLOCKED, R_MEASUREMENT_STALE)
        step = (self.params.get(20) or 100) if n > 0 else -(self.params.get(21)
                                                            or 100)
        if n > 0 and not self.inflate or n < 0 and not self.deflate:
            return self._set(proc, REJECTED, R_DIRECTION)
        self._set_pressure(proc, base + step * abs(n))

    def op_apply_preset(self, proc):
        value = self.params.get((29, proc.fields.get("preset", 0xFF)))
        if value is None:
            return self._set(proc, REJECTED, R_OUT_OF_RANGE)
        self._set_pressure(proc, value)

    def list_param_bytes(self, pid, index):
        value = self.params.get((pid, index))
        return le(value, 2) if value is not None else b"\xFF\xFF"

    def set_mode_ok(self, mode):
        return mode != TIRE_MAINTAIN or self.inflate

    def validate_kind(self, proc):
        if proc.opcode == OP_SET_MODE and not self.set_mode_ok(
                proc.fields["mode"]):
            return REJECTED, R_NOT_SUPPORTED
        # 5.14: STEP's n is +1 (up) or -1 (down)
        if proc.opcode == OP_STEP and proc.fields["steps"] not in (1, -1):
            return REJECTED, R_OUT_OF_RANGE
        return None

    def stop_motion(self):
        """The common rule ended the change (the lock, a fault): the tire
        rests where it is, as after a failed change (_rest)."""
        self.motion.data.pop("prev_target", None)
        self._rest()

    def motion_survives(self, proc, reason):
        """A low battery is the tire's own (on_low_battery, 5.8 rule 5: it
        stops as HOLD does); the lock and a fault end the change. Default
        for the least damage (owner ruling 2026-12-19): a change STOPS, since
        it can run for seconds and a pressure held is safe where one driven
        on through a fault (a leak, a pump) is not."""
        return reason == R_BATTERY

    def on_low_battery(self):
        m = self.motion
        if m is not None and not m.terminal:
            self._set(m, FAILED, R_BATTERY)
        self._rest_at(self.pressure)

    def set_wheel_speed(self, speed):
        self.wheel_speed = speed

    def on_parameter(self, pid):
        """FC 5.14 event 22: the installation limits changed (floor,
        ceiling; 0xFFFE one not set)."""
        if pid in (16, 17):
            lo, hi = self.params.get(16), self.params.get(17)
            self.log_event(EV_TIRE_LIMITS_CHANGED, list(
                (_u16(lo) if lo is not None else b"\xFE\xFF") +
                (_u16(hi) if hi is not None else b"\xFE\xFF")))

    def tick_kind(self):
        dt = self.now - getattr(self, "_last_tick", self.now)
        self._last_tick = self.now
        if self.leak_rate and dt > 0:
            # gauge pressure: a tire empties to ambient, never below. Only
            # a simulated sensor's: a real reading already holds the loss
            # (review d55671e7 02)
            if self.simulated_sensor:
                self.pressure = max(0.0, self.pressure -
                                    self.leak_rate * dt / 1000.0)
            # hPa/s to parameter 27's 0.1 hPa/min (5.14)
            if self.leak_rate * 600 > (self.params.get(27) or 1000):
                if not any(f[1:3] == TIRE_FAULT_LEAK[1:] for f in self.faults):
                    # FC 5.8 rule 6: a leak event (5.14 event 17) and a
                    # fault (2.14: degraded, part 0 other, failure 8
                    # leaking)
                    rate = min(0x7FFF, int(round(self.leak_rate * 600)))
                    p = max(0, min(0xFFFC, int(round(self.pressure))))
                    self.log_event(EV_TIRE_LEAK, list(le(rate, 2) + le(p, 2)))
                    self.raise_fault(*TIRE_FAULT_LEAK, degraded=False)
        m = self.motion
        if m is None or m.terminal or self.target is None:
            return self._tick_maintain()
        # 5.8 rule 6: a leak effort under way is bounded whatever else holds
        # the change (a pause to cool, a wheel pump waiting), since those
        # return before the effort's own test (review d55671e7 07)
        if self._leak_spent(m, self.rates[0]):
            return
        if m.state == PENDING and (
                self.teach is not None and m.data.get("t_run") is None or
                not self._advance_state(m)):
            return                      # 16.6: none starts in teach
        if m.state != EXECUTING:
            return
        if m.data.get("leak_t") is None and m.data.get("t_run") is not None \
                and self.now - m.data["t_run"] >= self._execution_limit_ms(m):
            # (the leak effort below has its own bound)
            return self._fail(m, R_TOO_HOT if self.too_hot else R_TIMEOUT)
        # 5.4, 5.8 rules 2 and 3: the limits as they are now, every change
        if not self.target_allowed(self.target, m.data["start"]):
            return self._fail(m, R_OUT_OF_RANGE)
        if not self._advance_state(m):
            return
        if not self.simulated_sensor:
            return self._tick_measured(m)
        up = self.target > self.pressure
        if up and self.reservoir_empty:
            return self._fail(m, R_RESERVOIR_EMPTY)
        rate = self.rates[0] if up else self.rates[1]
        if self._leak_effort(m, up, rate):
            return
        step = rate * dt / 1000.0
        if abs(self.target - self.pressure) <= step:
            self.pressure = self.target
            self.measured_t = self.now
            self.last_valid = self.pressure
            if self.static_only and m.data.get("settled") is None:
                m.data["settled"] = self.now
            if self.static_only and self.now - m.data["settled"] < self.settle_ms:
                return
            self._complete(m)
        else:
            # the simulated sensor's reading
            self.pressure += step if up else -step
            self.measured_t = self.now
            self.last_valid = self.pressure
            m.progress = self._progress(m)

    def _complete(self, m):
        self._verify()
        self._set(m, COMPLETED, BASIS_MEASURED)
        # FC 5.14 event 16: from, to
        self.log_event(EV_TIRE_COMPLETED, list(
            _u16(m.data["start"]) + _u16(self.pressure)))

    def _leak_spent(self, m, rate):
        """5.8 rule 6 (owner ruling 2026-12-19): a leak the pump cannot
        outrun. A change keeps inflating for the maker's leak effort, so
        the pressure falls more slowly and the rider has time to react,
        then stops and rests where it is, *failed: leak*, with event 18
        (puncture suspected) for the head unit's warning. The effort runs
        from the first tick the loss outran `rate` while inflation was
        still needed, on a simulated sensor and a real one alike (review
        d55671e7 02). True when the change ended."""
        if m.data.get("leak_t") is None or \
                self.now - m.data["leak_t"] < self.leak_effort_ms:
            return False
        net = max(-0x7FFF, min(0x7FFF, int(round(
            10.0 * (rate - self.leak_rate)))))
        self.log_event(EV_TIRE_PUNCTURE, list(
            _u16(self.pressure) + le(net & 0xFFFF, 2)))
        self._fail(m, R_LEAK)
        return True

    def _leak_effort(self, m, up, rate):
        """The leak effort's clock for a change that still needs inflation
        (`up`): started while the loss outruns `rate`, stopped when it does
        not. True when the effort is spent and the change ended."""
        if up and self.leak_rate >= rate:
            if m.data.get("leak_t") is None:
                m.data["leak_t"] = self.now
            return self._leak_spent(m, rate)
        m.data.pop("leak_t", None)
        return False

    def _tick_measured(self, m):
        """A change on a real sensor: nothing dead-reckoned. It completes
        on a reading within tolerance of the target (or past it), after the
        settle time on a static-only device (5.8 rule 7); a sensor silent
        for the step basis age fails it (5.6). An exhausted reservoir or
        cartridge fails it while inflation is still needed (5.6, review
        05): the reading stays as measured, and a target already reached
        settles and completes. A loss the pump cannot outrun while
        inflation is still needed has the same bounded leak effort as on a
        simulated sensor (5.8 rule 6, review d55671e7 02)."""
        if self.now - self.measured_t > 1000.0 * (self.params.get(23) or 10):
            self._fail(m, R_SENSOR)
            self.raise_fault(*TIRE_FAULT_SENSOR)
            return
        m.progress = self._progress(m)
        up = self.target > m.data["start"]
        reached = abs(self.target - self.pressure) <= self.tolerance() or (
            self.pressure >= self.target if up else self.pressure <= self.target)
        if not reached:
            if up and self.reservoir_empty:
                return self._fail(m, R_RESERVOIR_EMPTY)
            if self._leak_effort(m, up, self.rates[0]):
                return
            m.data.pop("settled", None)
            return
        m.data.pop("leak_t", None)
        if self.static_only:
            m.data.setdefault("settled", self.now)
            if self.measured_t - m.data["settled"] < self.settle_ms:
                return
        self._complete(m)

    def _tick_maintain(self):
        if self.mode != TIRE_MAINTAIN or self.target is None or \
                self.settling or self.locked:
            return
        band = self.params.get(26) or 50
        if self.pressure < self.target - band and self.inflate and self.fresh() \
                and self.target_allowed(self.target, self.pressure):
            # (5.4, 5.8 rules 2, 3: a setpoint outside the limits, or a
            # top-up over the maximum change, is not made)
            before = int(self.pressure)
            proc = Procedure(COMPONENT, 0, OP_TIRE_SET_PRESSURE, CLS_MOTION,
                             TRANSPORT_RADIANT, {}, arrived=self.now,
                             reported=True, rank=RANK_AUTOMATION)
            # The guards of any change (5.8 rules 5 and 8, 5.6). A top-up
            # is the tire's own move, so a low battery refuses it (owner
            # ruling 44: only the rider's command waits for critical).
            if self.motion_gate(proc) is not None or self.battery_low() or \
                    self.too_hot or \
                    self.reservoir_empty or self.source == SRC_WHEEL_PUMP and \
                    self.wheel_speed < self.min_wheel_speed:
                return
            target = self.target
            self.motion = proc
            proc.data.update(start=self.pressure, t_run=self.now)
            proc.state = EXECUTING
            self.target = target
            self.log_event(EV_AUTOMATIC_CHANGE, [DR_OTHER, before >> 4 & 0xFF,
                                                 int(target) >> 4 & 0xFF])

    def kind_page(self, page):
        lim = self.limits()
        last_state, last_slot = self.last_byte()
        validity = self.validity()
        if page == 1:
            return encode_page(self.kind, {
                "seq": self.seq, "activity": self.tire_activity(),
                "pressure": int(round(self.pressure)),
                "target": int(self.target) if self.target is not None else 0xFFFF,
                "validity": validity, "target_set": int(self.target_set),
                "fault": int(self.fault_bit), "locked": int(self.locked),
                "mode": self.mode if self.mode < 7 else 7}, page=1)
        if page == 2:
            # Byte 4 in 1 s, byte 7 in 0.25 s (5.10).
            verified_age = min(0xFC, int((self.now - self.verified_t) // 1000))
            age = min(0xFC, int((self.now - self.measured_t) // 250))
            return encode_page(self.kind, {
                "seq": self.seq, "source": 0,
                "verified": int(round(self.verified)),
                "verified_age": verified_age, "last_state": last_state,
                "last_slot": last_slot, "limits_set": int(lim is not None),
                "measurement_age": age}, page=2)
        if page == 3:
            # FC 5.10 page 3: 0xFFFE *not available* until the
            # installation limits are set
            return encode_page(self.kind, {
                "seq": self.seq, "floor": lim[0] if lim else 0xFFFE,
                "ceiling": lim[1] if lim else 0xFFFE,
                "tolerance": self.tolerance()}, page=3)
        if page == 4 and self.has_reservoir_page():
            return encode_page(self.kind, dict(self.reservoir, seq=self.seq),
                               page=4)
        return None

    def kind_rotation(self, n):
        if self.has_reservoir_page() and n % 16 == 8:
            return 4
        return {4: 2, 12: 3}.get(n % 16, 1)

    def data_value(self):
        p1, p2, p3 = self.kind_page(1), self.kind_page(2), self.kind_page(3)
        return encode_data("Tire Data", {
            "flags": 0, "activity": p1[1] >> 4, "pressure": from_le(p1[2:4]),
            "target": from_le(p1[4:6]), "status": p1[6], "source": p2[1] >> 4,
            "verified": from_le(p2[2:4]), "verified_age": p2[4],
            "last_procedure": p2[5], "limits": p2[6], "measurement_age": p2[7],
            "floor": from_le(p3[2:4]), "ceiling": from_le(p3[4:6]),
            "tolerance": from_le(p3[6:8])})


# --------------------------------------------------------------------------
# Fan (future-components section 12)
# --------------------------------------------------------------------------

class Fan(_Moving):
    """A fan: speed 0-100 %, `steps` running speeds (stepped) or a
    continuous fan with a `lowest` running speed; spin times in ms."""

    kind = KIND_FAN
    data_name = "Fan Data"
    modes = (MODE_MANUAL, MODE_AUTOMATIC, MODE_SERVICE)
    motion_ops = (OP_MOVE_TO, OP_STEP)
    kind_ops = {OP_FAN_SET_OSCILLATION: CLS_MODE}
    activity_gated = False
    teach_list = (("faster", A_STEP, 1), ("slower", A_STEP, 0xFF),
                  ("toggle", A_TOGGLE, 0xFF))
    latency = (LATENCY_D, LATENCY_C)
    comm_loss_once_heard = True     # owner ruling 91

    def __init__(self, steps=0, lowest=20, spin_up_ms=3000, spin_down_ms=5000,
                 feedback=0, oscillation=True, **kw):
        self.steps = steps
        self.lowest = lowest if not steps else 0xFD
        self.spin = (spin_up_ms, spin_down_ms)
        self.feedback = feedback
        self.oscillation = oscillation
        self.speed = 0.0
        self.requested = 0
        self.oscillating = False
        kw.setdefault("battery", None)
        super().__init__(**kw)

    def default_features(self):
        return FB_PARAMETERS | FB_HISTORY | FB_AUTOMATIC | (1 << 18) | \
            ((1 << 16) if self.oscillation else 0)

    def command_set(self):
        ops = _Moving.command_set(self)
        if not self.oscillation:
            ops.discard(OP_FAN_SET_OSCILLATION)
        return ops

    def kind_declarations(self):
        return [(16, {"feedback": self.feedback, "stepped": int(bool(self.steps)),
                      "steps": self.steps or 1, "lowest": self.lowest}),
                (17, {"spin_up_ms": self.spin[0], "spin_down_ms": self.spin[1]})]

    def default_action(self, slot, control, function):
        if function == FN_PRIMARY:
            return (A_TOGGLE, 0xFF)
        return Component.default_action(self, slot, control, function)

    def accepted(self, target):
        return round_up_target(target, self.steps, None if self.steps
                               else self.lowest)

    def validate_kind(self, proc):
        if proc.opcode == OP_MOVE_TO and proc.fields["target"] > 100:
            return REJECTED, R_OUT_OF_RANGE
        if proc.opcode == OP_FAN_SET_OSCILLATION and proc.fields["on"] > 1:
            return REJECTED, R_OUT_OF_RANGE
        return None

    def _go(self, proc, target, decrease_ok=False):
        # an increase is refused below the critical threshold: a low
        # battery is a warning (owner ruling 44)
        if self.battery_critical() and target > self.requested:
            return self._set(proc, BLOCKED, R_BATTERY)
        if self._gate_or_refuse(proc, powered=False, to_safe=target <= self.speed):
            return
        # no longer stopped by rule (9, owner ruling 88)
        if target not in (0, self.requested) and self.left_fallback():
            self.state_page_changed()
        self._supersede_motion(proc)
        self.requested = target
        if abs(self.speed - target) < 0.5:
            return self._done(proc, BASIS_ALREADY)
        self._set(proc, EXECUTING, R_NONE, progress=0,
                  remaining=_remaining_s(self._spin_ms(target)))

    def _spin_ms(self, target):
        rate = self.spin[0] if target > self.speed else self.spin[1]
        return abs(target - self.speed) / 100.0 * rate

    def op_move_to(self, proc):
        self._go(proc, self.accepted(proc.fields["target"]))

    def do_goto(self, proc, value):
        self._go(proc, self.accepted(min(100, value)))

    def op_step(self, proc):
        self.do_step(proc, proc.fields["steps"])

    def do_step(self, proc, n):
        """No wrap: up from 0 to the lowest running speed, down from the
        lowest to 0, the ends saturate (12.5)."""
        speed = self.requested
        for _ in range(abs(n)):
            if self.steps:
                step = percent_to_step(speed, self.steps) + (1 if n > 0 else -1)
                step = max(0, min(self.steps, step))
                speed = step * 100 // self.steps
            else:
                lowest = self.lowest if self.lowest != 0xFD else 1
                size = self.params.get(16) or 10
                if n > 0:
                    speed = lowest if speed == 0 else min(100, speed + size)
                else:
                    speed = 0 if speed <= lowest else max(lowest, speed - size)
        self._go(proc, speed)

    def do_toggle(self, proc):
        self._go(proc, 0 if self.requested else self.accepted(
            self.params.get("last_on", 50)))

    def op_toggle(self, proc):
        self.do_toggle(proc)

    def op_stop(self, proc):
        """Speed 0, always obeyed."""
        self._supersede_motion(proc)
        self.stop_ended = self.requested != 0
        self.requested = 0
        if self.speed == 0:
            return self._done(proc, BASIS_ALREADY)
        self._set(proc, EXECUTING, R_NONE, progress=0,
                  remaining=_remaining_s(self._spin_ms(0)))

    def op_cancel(self, proc):
        """The speed reached becomes the requested speed: the accepted
        value at or below it, completed with the fan's own basis. A fan on
        its way to 0 goes on: no CANCEL undoes a STOP.
        OWNER-PENDING: CANCEL basis and step (fan CANCEL item)."""
        m = self.motion
        if self.requested:
            if m is not None and not m.terminal:
                self._set(m, CANCELLED, R_NONE)
            self.requested = self.accepted_below(self.speed)
        self._done(proc, self._basis())

    def accepted_below(self, speed):
        """The highest value the fan accepts (12.3) at or below `speed`: a
        step's read-back on a stepped fan, a whole percent from the lowest
        running speed up on a continuous one, else 0."""
        whole = int(speed + 1e-9)
        if self.steps:
            for step in range(self.steps, 0, -1):
                if step * 100 // self.steps <= whole:
                    return step * 100 // self.steps
            return 0
        return whole if whole >= self.lowest else 0

    def stop_motion(self):
        """The common rule ended the motion (lock, fault, battery): the
        speed reached becomes the requested speed, as CANCEL."""
        self.requested = self.accepted_below(self.speed)

    def motion_survives(self, proc, reason):
        """A fault or a low battery refuses increases only (12.6): a
        decrease goes on. Default for the least damage (owner ruling
        2026-12-19): slowing a faulty or starved motor is safe, speeding it
        up is not; the lock stops either. A low battery is a warning
        (owner ruling 44): the rider's increase goes on, and stops when the
        battery becomes critical; the automation's, refused at low, stops
        at low."""
        if reason == R_BATTERY and proc.slot != COMPONENT and \
                self.battery_warns():
            return True
        return reason in (R_FAULT, R_BATTERY) and self.requested <= self.speed

    def _on_power_loss(self):
        """RAM is gone and an unpowered fan stops (12.13)."""
        self.speed = 0.0
        self.requested = 0
        self.oscillating = False
        self.params.pop("last_on", None)

    def kop_10(self, proc):
        on = bool(proc.fields["on"])
        if on == self.oscillating:
            return self._done(proc, BASIS_ALREADY)
        self.oscillating = on
        self.state_page_changed()
        self._done(proc)

    def local_speed(self, target):
        """The fan's own controls: rank of the rider remote (12.3)."""
        proc = Procedure(LOCAL, 0, OP_MOVE_TO, CLS_MOTION, TRANSPORT_RADIANT,
                         {"target": target}, arrived=self.now, reported=True,
                         rank=RANK_RIDER)
        self._go(proc, self.accepted(target))
        # as the common pipeline: a refused press starts no override
        if not proc.terminal or proc.state == COMPLETED:
            self._override_note(proc)
        return proc

    def fallback(self):
        proc = Procedure(COMPONENT, 0, OP_STOP, CLS_MOTION, TRANSPORT_RADIANT,
                         {}, arrived=self.now, reported=True)
        self.op_stop(proc)

    def automatic_change(self, target, reason):
        if self.mode != MODE_AUTOMATIC or self._override_active():
            return False
        before = self.requested
        proc = Procedure(COMPONENT, 0, OP_MOVE_TO, CLS_MOTION, TRANSPORT_RADIANT,
                         {}, arrived=self.now, reported=True,
                         rank=RANK_AUTOMATION)
        target = self.accepted(target)
        # The guards of _go, with the automation's battery threshold: an
        # increase on a low battery is refused (12.6; the rider's only at
        # critical, owner ruling 44).
        if self.battery_low() and target > self.requested or self.motion_gate(
                proc, powered=False, to_safe=target <= self.speed) is not None:
            return False
        self._supersede_motion(proc)
        self.requested = target
        if target:
            self.left_fallback()    # not stopped by rule (owner ruling 83)
        proc.state = EXECUTING
        self.decision_reason = reason
        self.target_rank = RANK_AUTOMATION
        self.log_event(EV_AUTOMATIC_CHANGE, [reason, before, self.requested])
        self.state_page_changed()       # page 1's requested speed (12.5)
        return True

    def tick_kind(self):
        dt = self.now - getattr(self, "_last_tick", self.now)
        self._last_tick = self.now
        if self.requested:
            self.params["last_on"] = self.requested
        m = self.motion
        # Arrived (to within the float sum's error) with nothing in
        # progress: nothing to do. With a procedure in progress it
        # completes now (12.5): a sum of float steps can stop a hair short
        # of the target, and a procedure must not wait on that forever.
        settled = abs(self.speed - self.requested) < 1e-9
        if settled and (m is None or m.terminal):
            return
        rate = 100.0 / (self.spin[0] if self.requested > self.speed
                        else self.spin[1])
        step = rate * dt
        if settled or abs(self.requested - self.speed) <= step:
            self.speed = float(self.requested)
            self.state_page_changed()
            if m is not None and not m.terminal:
                # completed with its basis (12.5): an estimating fan's is
                # estimated, an open-loop fan's assumed; the fan's own
                # (its controls, automation, fallback) are reported too
                self._set(m, COMPLETED, self._basis())
        else:
            before = (int(round(self.speed)),
                      abs(self.speed - self.requested) >= 0.5)
            self.speed += step if self.requested > self.speed else -step
            # 12.5: page 1's speed or changing bit is a new snapshot
            if (int(round(self.speed)),
                    abs(self.speed - self.requested) >= 0.5) != before:
                self.state_page_changed()

    def _basis(self):
        return BASIS_MEASURED if self.feedback == 2 else (
            BASIS_ESTIMATED if self.feedback == 1 else BASIS_ASSUMED)

    def kind_page(self, page):
        last_state, _ = self.last_byte()
        if page == 1:
            changing = abs(self.speed - self.requested) >= 0.5
            return encode_page(self.kind, {
                "seq": self.seq, "mode": self.mode, "requested": self.requested,
                "speed": int(round(self.speed)),
                "basis": self._basis(),
                "changing": int(changing), "fault": int(self.fault_bit),
                "override": self.override_bit,
                "at_fallback": int(self.at_fallback),
                "request_present": int(changing),
                "oscillating": int(self.oscillating), "last_state": last_state,
                "decision_reason": self.decision_reason}, page=1)
        return None

    def data_value(self):
        p1 = self.kind_page(1)
        return encode_data("Fan Data", {
            "flags": 1, "mode": self.mode, "requested": self.requested,
            "speed": p1[3], "status": p1[4], "last_state": p1[5] & 0x0F,
            "decision_reason": self.decision_reason})


# --------------------------------------------------------------------------
# Gear changer (radiant-shifting.md sections 3, 5, 6)
# --------------------------------------------------------------------------

GC_OTHER, GC_REAR, GC_FRONT, GC_HUB, GC_GEARBOX, GC_TWO_SPEED, GC_CVT = range(7)
EV_GC_NO_ACTION, EV_GC_BUSY, EV_GC_PROTECTION = 16, 17, 18
SIDE_LEFT, SIDE_RIGHT = 1, 2
FRONT_FUNCTIONS = (FN_FRONT_HARDER, FN_FRONT_EASIER, FN_FRONT_TOGGLE)
FORWARD_TIMEOUT_MS = 1000.0
# The impact release's fault (SH 6 rule 4): page 53 (severity, part,
# failure, maker code) as impact() has always raised it.
# RECOVER clears this one alone; any other fault stays (review 01).
# not working, mechanism, disconnected: the motor let go of the linkage
# (future components 2.14; owner ruling 22 of 2026-12-19)
GC_FAULT_IMPACT = (2, 5, 3, 0xFF)


class GearChanger(_Moving):
    """A gear changer: gears 0..count-1 (parameter 16; unset = not
    configured), a target gear that relative steps add to (3.9), waiting
    steps bounded by declaration 17 byte 5, trim, and, as a primary, the
    forwarding of inputs to the members of its group (3.6)."""

    kind = KIND_GEAR_CHANGER
    data_name = "Gear Changer Data"
    modes = (MODE_MANUAL, MODE_AUTOMATIC, MODE_SERVICE)
    motion_ops = ()
    kind_ops = {OP_GC_SHIFT: CLS_MOTION, OP_GC_SET_GEAR: CLS_MOTION,
                OP_GC_TOGGLE: CLS_MOTION, OP_GC_RECOVER: CLS_MOTION,
                OP_GC_TRIM: CLS_MODE}
    relative_ops = (OP_INPUT, OP_GC_SHIFT, OP_GC_TOGGLE, OP_GC_TRIM)
    teach_list = (("harder", A_STEP, 1), ("easier", A_STEP, 0xFF),
                  ("front toggle", A_FRONT_TOGGLE, 0xFF),
                  ("adjust", A_TRIM, 0), ("none", A_NOTHING, 0xFF))
    latency = (LATENCY_A, LATENCY_B)

    def __init__(self, gc_type=GC_REAR, max_gears=12, max_per_command=3,
                 shift_time_ms=60, max_waiting=2, trim_steps=0, primary=False,
                 accepts_routed=False, local_control=False, recover=True,
                 gear_count=None, gear=0, measured=False,
                 stationary_shift=True, gear_table=None, **kw):
        self.gc_type = gc_type
        self.stationary_shift = stationary_shift
        # Declaration 18: [(value_kind 0 teeth / 1 ratio, value)] per gear
        self.gear_table = list(gear_table) if gear_table else None
        self.max_gears = max_gears
        self.max_per_command = max_per_command
        self.shift_time = float(shift_time_ms)
        self.max_waiting = max_waiting
        self.trim_steps = trim_steps
        self.primary = primary
        self.accepts_routed = accepts_routed
        self.local_control = local_control
        self.recover = recover
        self.measured = measured
        self.gear = gear
        self.target = None
        self.waiting = collections.deque()
        self.step_t = None
        self.trim = 0
        self.shift_count = 0
        self.refused = {1: 0, -1: 0}
        self.failed_count = 0
        self.position_lost = False
        self.protection = None          # callable(gear) -> True to refuse
        self.members = {}               # group index -> controller
        self.forwards = []              # (proc, controller, counter, t)
        self.heard = None               # (rear gear, time) of the group
        self.stop_at_next = False
        self.gear_source = GS_NONE      # page 2 byte 7 (SH 5.2)
        self._notified = None           # Data bytes 2-6 last notified
        kw.setdefault("room", {ROLE_RIDER: 2, ROLE_CONFIG_APP: 1})
        super().__init__(**kw)
        self.params[16] = gear_count
        # Parameter 26 is the battery threshold of section 6 rule 2.
        self.params[26] = self.low_battery
        self.primary_slot = None

    def default_features(self):
        f = FB_PARAMETERS | FB_HISTORY | (1 << 23) | (1 << 24) | (1 << 22)
        if self.trim_steps:
            f |= 1 << 17
        if self.primary:
            f |= 1 << 19
        if self.local_control:
            f |= 1 << 20
        if self.recover:
            f |= 1 << 21
        if self.gear_table:
            f |= 1 << 16
        return f

    def command_set(self):
        ops = Component.command_set(self)
        ops |= {OP_STOP, OP_CANCEL, OP_INPUT, OP_TEACH}
        if not self.trim_steps:
            ops.discard(OP_GC_TRIM)
        if not self.recover:
            ops.discard(OP_GC_RECOVER)
        return ops

    def forwardable_ops(self):
        return (OP_GC_SHIFT, OP_GC_SET_GEAR, OP_GC_TOGGLE, OP_GC_TRIM, OP_INPUT)

    def standby_interval_ms(self):
        return 250.0

    def keepalive_ms(self):
        return 100.0

    @property
    def count(self):
        return self.params.get(16)

    def kind_declarations(self):
        caps = int(self.stationary_shift) | (int(self.local_control) << 2) | \
            (int(self.primary) << 3) | \
            (1 << 4) | (int(self.accepts_routed) << 5)
        out = [(16, {"type": self.gc_type, "capabilities": caps,
                     "max_gears": self.max_gears,
                     "max_per_command": self.max_per_command,
                     "shift_time_ms": int(self.shift_time)}),
               (17, {"wake_sources": 0b10011, "awake_10s": 180,
                     "keepalive_10ms": 10, "max_waiting": self.max_waiting,
                     "standby_5ms": 50})]
        if self.trim_steps:
            out.append((19, {"steps": self.trim_steps, "step_size": 0xFFFD}))
        for i, (vk, value) in enumerate(self.gear_table or []):
            out.append((18, {"gear": i, "entries": len(self.gear_table),
                             "value_kind": vk, "value": value}))
        return out

    # --- the default map (3.5) ---

    def default_action(self, slot, control, function):
        s = self.slot_of(slot)
        if function == FN_UNASSIGNED and s is not None:
            function = {SIDE_LEFT: FN_EASIER, SIDE_RIGHT: FN_HARDER}.get(
                s.side, FN_UNASSIGNED)
        if function == FN_HARDER:
            return (A_STEP, 1)
        if function == FN_EASIER:
            return (A_STEP, 0xFF)
        if function in FRONT_FUNCTIONS:
            front = self._front_member()
            if self.gc_type == GC_FRONT:
                return {FN_FRONT_HARDER: (A_STEP, 1),
                        FN_FRONT_EASIER: (A_STEP, 0xFF),
                        FN_FRONT_TOGGLE: (A_TOGGLE, 0xFF)}[function]
            if self.primary and front is not None:
                action = {FN_FRONT_HARDER: (A_STEP, 1),
                          FN_FRONT_EASIER: (A_STEP, 0xFF),
                          FN_FRONT_TOGGLE: (A_TOGGLE, 0xFF)}[function]
                return (action[0] | front << 4, action[1])
            return None
        if function == FN_ADJUST:
            return (A_TRIM, 0)
        return None

    def _front_member(self):
        for index, ctl in self.members.items():
            if getattr(ctl, "member_type", None) == GC_FRONT and \
                    getattr(ctl, "accepts_routed", False):
                return index
        return None

    def _gesture_start(self, g, proc):
        """A default front action names its member in the high nibble."""
        Component._gesture_start(self, g, proc)

    def _act(self, g, proc, entry, short=False, chord=False):
        if entry is not None and len(entry) == 3 and entry[0] >> 4 and \
                entry[2] == 0:
            entry = (entry[0] & 0x0F, entry[1], entry[0] >> 4)
        Component._act(self, g, proc, entry, short, chord)

    def input_without_action(self, g, proc):
        pattern = PAT_PRESS
        self.log_event(EV_GC_NO_ACTION, [g.slot & 0xFF, g.control, g.function,
                                         pattern])
        self._done(proc, BASIS_ALREADY)

    # --- validation (5.4) ---

    def validate_kind(self, proc):
        f = proc.fields
        op = proc.opcode
        if op in (OP_GC_SHIFT, OP_GC_TRIM) and f.get("n", 0) == 0:
            return REJECTED, R_OUT_OF_RANGE
        if op == OP_GC_SHIFT and abs(f["n"]) > self.max_per_command:
            return REJECTED, R_OUT_OF_RANGE
        if op == OP_GC_TRIM and abs(self.trim + f["n"]) > self.trim_steps:
            return REJECTED, R_OUT_OF_RANGE
        if op == OP_GC_SET_GEAR and self.count is not None and \
                f["gear"] >= self.count:
            return REJECTED, R_OUT_OF_RANGE
        if op == OP_GC_TOGGLE and self.count is not None and self.count != 2:
            proc.opcode_unknown = True
            return REJECTED, R_NOT_SUPPORTED
        return None

    def validate_parameter(self, pid, value):
        """Gear count and the maximum shifts per hold: 1 to declaration 16
        byte 4; the trim offset: within declaration 19 byte 2, and only with
        trim (5.5)."""
        if pid in (16, 21) and not 1 <= value <= self.max_gears:
            return REJECTED, R_OUT_OF_RANGE
        if pid == 18:
            if not self.trim_steps:
                return REJECTED, R_NOT_SUPPORTED
            if abs(value) > self.trim_steps:
                return REJECTED, R_OUT_OF_RANGE
        return None

    def on_parameter(self, pid):
        """The trim offset parameter is the trim (5.5, page 2 byte 2); the
        low-battery threshold is section 6 rule 2's."""
        if pid == 18:
            self.trim = self.params[18]
            self.state_page_changed()
        elif pid == 26:
            self.low_battery = self.params[26]

    def list_param_bytes(self, pid, index):
        """Parameter 17: a gear table entry, as declaration 18 bytes 2-6."""
        if pid == 17 and self.gear_table and index < len(self.gear_table):
            vk, value = self.gear_table[index]
            return bytes([index, len(self.gear_table), vk]) + le(value, 2)
        return Component.list_param_bytes(self, pid, index)

    def _on_new_session(self):
        """Page 2's counters and its automatic-shift flag restart at 0 only
        with a new session id (5.2, encoding rule 1)."""
        self.refused = {1: 0, -1: 0}
        self.failed_count = 0
        self.decision_reason = DR_NONE

    # --- Gear Changer Data notifications (section 10) ---

    def _maybe_notify(self):
        """Notify on a change of gear, target, mode or state bits (Data
        bytes 2-6), checked after every procedure change and every tick."""
        if not (self.has_ble and self.data_name):
            return
        value = self.data_value()
        if value[2:7] != self._notified:
            self._notified = value[2:7]
            self._notify(None, DATA_CHARS.get(self.kind, 0), value)

    def _set(self, proc, state, reason=None, progress=None, remaining=None):
        if proc.terminal:
            return
        Component._set(self, proc, state, reason, progress, remaining)
        self._maybe_notify()

    def on_mode_changed(self):
        self._maybe_notify()

    def _gc_gate(self, proc):
        if self.count is None:
            return BLOCKED, R_NOT_CONFIGURED
        if self.position_lost:
            return BLOCKED, R_POSITION_UNKNOWN
        return self.motion_gate(proc)

    # --- steps add to the target (3.9) ---

    def _past_limit(self, dest, n):
        """No gear for a step of n that ends at dest. A gear above the count
        (3.2: the count was set lower) may still be stepped towards the
        range."""
        return dest < 0 or (n >= 0 and dest >= self.count)

    def kop_10(self, proc):
        self.do_step(proc, proc.fields["n"], command=True)

    def do_step(self, proc, n, command=False):
        bad = self._gc_gate(proc)
        if bad is not None:
            return self._set(proc, *bad)
        sign = 1 if n > 0 else -1
        if self.waiting and (self.waiting[-1].data["n"] > 0) != (n > 0):
            old = self.waiting.pop()                 # a reverse tap
            self.target -= old.data["n"]
            self._set(old, CANCELLED, R_REVERSED)
            return self._done(proc, BASIS_ALREADY)
        base = self.target if self.target is not None else self.gear
        new = base + n
        if self._past_limit(new, n):
            if command:
                return self._set(proc, REJECTED, R_OUT_OF_RANGE)
            self.refused[sign] = (self.refused[sign] + 1) & 0xFF  # wrapping (5.2)
            return self._set(proc, BLOCKED, R_AT_LIMIT)
        if self.protection is not None and self.protection(new):
            self.log_event(EV_GC_PROTECTION, [proc.slot & 0xFF, new])
            return self._set(proc, BLOCKED, R_PROTECTION)
        proc.data["n"] = n
        proc.executed = True
        if self.motion is not None and not self.motion.terminal:
            if len(self.waiting) >= self.max_waiting:
                self.log_event(EV_GC_BUSY, [proc.slot & 0xFF, new])
                return self._set(proc, BLOCKED, R_BUSY)
            self.waiting.append(proc)
            self.target = new
            self._set(proc, ACCEPTED, R_NONE)
            return
        self._start(proc, new)

    def _start(self, proc, dest):
        self.motion = proc
        self.target = dest
        proc.data["dest"] = dest
        self.step_t = self.now
        self.stop_at_next = False
        self._set(proc, EXECUTING, R_NONE, progress=0, remaining=_remaining_s(
            abs(dest - self.gear) * self.shift_time))

    def kop_11(self, proc):
        """SET_GEAR: absolute; replaces the target, waiting steps end
        superseded, the move in progress finishes at a gear."""
        bad = self._gc_gate(proc)
        if bad is not None:
            return self._set(proc, *bad)
        g = proc.fields["gear"]
        if g != self.gear and self.protection is not None and \
                self.protection(g):                       # 5.4, as a step
            self.log_event(EV_GC_PROTECTION, [proc.slot & 0xFF, g])
            return self._set(proc, BLOCKED, R_PROTECTION)
        while self.waiting:
            self._set(self.waiting.popleft(), SUPERSEDED, R_NONE)
        proc.executed = True
        if self.motion is not None and not self.motion.terminal:
            self._set(self.motion, SUPERSEDED, R_NONE)
            self.motion = proc
            self.target = g
            proc.data["dest"] = g
            proc.data["n"] = 0
            # a STOP before it ended the move it superseded, not this one
            self.stop_at_next = False
            return self._set(proc, EXECUTING, R_NONE)
        if g == self.gear:
            self.target = None
            return self._done(proc, BASIS_ALREADY)
        self._start(proc, g)

    def do_goto(self, proc, value):
        if self.count is None:                  # 3.1: every shift blocked
            return self._set(proc, BLOCKED, R_NOT_CONFIGURED)
        if value >= self.count:
            return self._set(proc, REJECTED, R_OUT_OF_RANGE)
        proc.fields = dict(proc.fields, gear=value)
        self.kop_11(proc)

    def kop_12(self, proc):
        self.do_toggle(proc)

    def do_toggle(self, proc):
        if self.count is None:                  # 3.1: every shift blocked
            return self._set(proc, BLOCKED, R_NOT_CONFIGURED)
        if self.count != 2:
            return self._set(proc, REJECTED, R_NOT_SUPPORTED)
        base = self.target if self.target is not None else self.gear
        # From a gear above the count, 0 (3.2): 1 - base is no gear there.
        proc.fields = dict(proc.fields, gear=0 if base > 0 else 1)
        self.kop_11(proc)

    def kop_13(self, proc):
        """RECOVER: re-engage after an impact release."""
        if not self.position_lost:
            return self._done(proc, BASIS_ALREADY)
        self.position_lost = False
        # Only the impact's own fault goes (2.14): another fault, a sensor
        # say, keeps its record and its motion gate (review 01).
        self.clear_fault(GC_FAULT_IMPACT)
        proc.executed = True
        self._done(proc, BASIS_ESTIMATED)

    def kop_14(self, proc):
        self.do_trim(proc, proc.fields["n"])

    def do_trim(self, proc, n):
        if not self.trim_steps:
            return self._set(proc, REJECTED, R_NOT_SUPPORTED)
        if n == 0 or abs(self.trim + n) > self.trim_steps:
            return self._set(proc, REJECTED, R_OUT_OF_RANGE)
        self.trim += n
        self.params[18] = self.trim            # parameter 18 is the trim
        self.state_page_changed()
        proc.executed = True
        self._done(proc)

    def do_front_toggle(self, proc):
        if self.gc_type == GC_FRONT:
            return self.do_toggle(proc)
        front = self._front_member()
        if front is None:
            return self._set(proc, FAILED, R_MEMBER_MISSING)
        self._forward(proc, front, {"opcode": OP_GC_TOGGLE,
                                    "request_sequence": proc.number & 0xFF})

    def op_stop(self, proc):
        """STOP and CANCEL end a multi-gear shift at the next gear and every
        waiting step."""
        while self.waiting:
            self._set(self.waiting.popleft(), CANCELLED, R_NONE)
        if self.motion is not None and not self.motion.terminal:
            self.stop_at_next = True
            # the move ends at the next gear: that is the target a later
            # step adds to (3.9)
            dest = self.motion.data["dest"]
            if dest != self.gear:
                end = self.gear + (1 if dest > self.gear else -1)
                if self.target != end:
                    self.stop_ended = True
                self.target = end
        self._done(proc)

    def op_cancel(self, proc):
        self.op_stop(proc)

    def can_repeat(self):
        return (self.motion is None or self.motion.terminal) and not self.waiting

    def motion_survives(self, proc, reason):
        """A shift in motion when the lock, a fault or a low battery
        arrives finishes (owner ruling 2026-12-19, the least damage): it
        lasts a few hundred ms, and a derailleur stopped between two
        sprockets drops or skips the chain. New shifts are still refused."""
        return True

    def impact(self):
        """An impact release: a fault, basis unknown, every waiting step and
        the move in progress end failed: position unknown."""
        self.position_lost = True
        if self.motion is not None and not self.motion.terminal:
            # page 2 byte 5: a shift that started and did not reach its gear
            self.failed_count = (self.failed_count + 1) & 0xFF
        for p in list(self.waiting) + ([self.motion] if self.motion else []):
            if not p.terminal:
                self._set(p, FAILED, R_POSITION_UNKNOWN)
        self.waiting.clear()
        self.motion = None
        self.target = None
        self.raise_fault(*GC_FAULT_IMPACT)

    def _pick_next(self):
        while self.waiting:
            nxt = self.waiting.popleft()
            if nxt.age(self.now) > nxt.max_age_ms:
                self._set(nxt, EXPIRED, R_NONE)
                continue
            if nxt.rank < RANK_RIDER and self._override_active():
                self._set(nxt, BLOCKED, R_OVERRIDDEN)
                continue
            dest = self.gear + nxt.data["n"]
            if self.protection is not None and self.protection(dest):
                self.log_event(EV_GC_PROTECTION, [nxt.slot & 0xFF, dest])
                self._set(nxt, BLOCKED, R_PROTECTION)
                continue
            if self._past_limit(dest, nxt.data["n"]):
                self._set(nxt, BLOCKED, R_AT_LIMIT)
                continue
            bad = self._gc_gate(nxt)            # 3.9: checked again
            if bad is not None:
                self._set(nxt, *bad)
                continue
            self._start(nxt, dest)
            # The target stays the aggregate of what still waits (3.9).
            self.target = dest + sum(w.data["n"] for w in self.waiting)
            return
        self.target = None

    def _on_fault(self, rec):
        """A fault ends every waiting step (3.9)."""
        if rec[0]:
            while self.waiting:
                self._set(self.waiting.popleft(), BLOCKED, R_FAULT)

    def _drop_procedures(self):
        """A restart without retained state: no move, waiting step, target
        or forwarding outlives the session (actuator 9)."""
        _Moving._drop_procedures(self)
        self.waiting.clear()
        self.forwards = []
        self.target = None
        self.step_t = None
        self.stop_at_next = False

    def tick_kind(self):
        self._tick_kind()
        self._maybe_notify()

    def _tick_kind(self):
        self._tick_forwards()
        m = self.motion
        if m is None or m.terminal or self.step_t is None:
            if m is not None and m.terminal:
                self.motion = None
            return
        while self.now - self.step_t >= self.shift_time:
            dest = m.data["dest"]
            if self.gear == dest:
                break
            self.gear += 1 if dest > self.gear else -1
            self.gear_source = self._gear_source(m)
            self.shift_count = (self.shift_count + 1) & 0x0F
            self.step_t += self.shift_time
            self.state_page_changed()
            if self.stop_at_next:
                self._set(m, CANCELLED, R_NONE)
                self.motion = None
                self.step_t = None
                # a step that came after the STOP follows if still fresh
                # (3.9); with none, no target
                self._pick_next()
                return
        if self.gear == m.data["dest"]:
            basis = BASIS_MEASURED if self.measured else BASIS_ASSUMED
            self.step_t = None
            self.motion = None
            self._set(m, COMPLETED, basis)
            self._pick_next()

    def _gear_source(self, proc):
        """SH 5.2 page 2 byte 7: who asked for the gear this move reaches.
        The component's own procedure is its automation; an input is a
        lever's, or local control's from the component's own controls; a
        command the primary forwarded for a rider is the primary's; any
        other command is a shift command."""
        if proc.slot == COMPONENT:
            return GS_AUTOMATION
        if proc.reason_class == CR_FORWARDED and \
                proc.slot == self.primary_slot:
            return GS_PRIMARY
        if proc.opcode == OP_INPUT:
            return GS_LOCAL if proc.slot == LOCAL else GS_LEVER
        return GS_COMMAND

    def automatic_change(self, gear, reason):
        if self.mode != MODE_AUTOMATIC or self.teach is not None or \
                self._override_active() or \
                self.count is None or not 0 <= gear < self.count:
            return False
        # Section 6: the guards hold whoever decides (a lost position, the
        # lock, a fault, a low battery, protection).
        if self.position_lost or self.locked or self.fault_bit or \
                self.battery_low() or (self.protection is not None and
                                       self.protection(gear)):
            return False
        before = self.gear
        proc = Procedure(COMPONENT, 0, OP_GC_SET_GEAR, CLS_MOTION,
                         TRANSPORT_RADIANT, {"gear": gear}, arrived=self.now,
                         reported=True, rank=RANK_AUTOMATION)
        # An absolute change, as SET_GEAR (3.9): what waits and the move in
        # progress end superseded.
        while self.waiting:
            self._set(self.waiting.popleft(), SUPERSEDED, R_NONE)
        if self.motion is not None and not self.motion.terminal:
            self._set(self.motion, SUPERSEDED, R_NONE)
        self._start(proc, gear)
        self.decision_reason = reason
        self.target_rank = RANK_AUTOMATION
        self.log_event(EV_AUTOMATIC_CHANGE, [reason, before, gear])
        return True

    # --- the group: front trim (3.7) and forwarding (3.6) ---

    def hear_member(self, page1, age_ms=0.0):
        """Direct listening: another member's page 1 (its gear)."""
        self.heard = (bytes(page1)[2], self.now - age_ms)

    def front_trim(self):
        """The rear gear the front trims by, or None (neutral) when stale."""
        if self.heard is None or self.heard[0] >= 0xFE:
            return None                    # a rear that lost its gear: neutral
        timeout = 10.0 * (self.params.get(P_LISTEN_TIMEOUT) or 200)
        if self.now - self.heard[1] > timeout:
            return None
        return self.heard[0]

    def attach_member(self, index, controller, member_type=GC_FRONT,
                      accepts_routed=True):
        """As a primary: the controller holding a coordinator slot on member
        `index` of the group."""
        controller.member_type = member_type
        controller.accepts_routed = accepts_routed
        self.members[index] = controller
        self.maybe_auto_chord()

    def forward_action(self, g, proc, action, value, target):
        sval = value - 256 if value >= 128 else value
        if action == A_STEP:
            fields = {"opcode": OP_GC_SHIFT, "request_sequence": proc.number &
                      0xFF, "n": sval}
        elif action in (A_TOGGLE, A_FRONT_TOGGLE):
            fields = {"opcode": OP_GC_TOGGLE,
                      "request_sequence": proc.number & 0xFF}
        elif action == A_TRIM:
            fields = {"opcode": OP_GC_TRIM, "request_sequence": proc.number &
                      0xFF, "n": sval}
        elif action == A_GOTO:
            fields = {"opcode": OP_GC_SET_GEAR, "gear": value}
        else:
            return self._set(proc, REJECTED, R_NOT_SUPPORTED)
        self._forward(proc, target, fields)

    def _forward(self, proc, index, fields):
        ctl = self.members.get(index)
        if ctl is None:
            return self._set(proc, FAILED, R_MEMBER_MISSING)
        left = max(10.0, proc.max_age_ms - proc.age(self.now))
        fields = dict(fields, reason=CR_FORWARDED << 4)
        handle = ctl.send(fields, max_age_ms=left)
        if handle is None:
            return self._set(proc, FAILED, R_MEMBER_MISSING)
        proc.executed = True
        self.forwards.append([proc, ctl, handle, self.now])
        self._set(proc, PENDING, R_WAIT_MEMBER)

    def _tick_forwards(self):
        for item in list(self.forwards):
            proc, ctl, handle, t0 = item[:4]
            result = ctl.result(handle)
            if result is not None and result[0] in TERMINAL:
                self.forwards.remove(item)
                self._set(proc, result[0], result[1])
            elif self.now - t0 >= FORWARD_TIMEOUT_MS:
                if len(item) == 4:          # asked again once (3.6)
                    item.append(bool(ctl.retransmit(handle))
                                if hasattr(ctl, "retransmit") else False)
                if item[4] and self.now - t0 < 2 * FORWARD_TIMEOUT_MS:
                    continue
                self.forwards.remove(item)
                self._set(proc, FAILED, R_TIMEOUT)

    def maybe_auto_chord(self):
        """Rule 5: when the group first has a front member that accepts
        routed shifts, one harder and one easier control and no front
        function, write a chord entry naming those two controls."""
        if not self.primary or self.params.get(23, 1) != 1 or \
                self._front_member() is None or getattr(self, "_chord_done",
                                                        False):
            return False
        harder, easier, front = [], [], False
        for s in self.used_slots():
            for rec in range(1, 7):
                data = s.description.get(rec)
                if not data:
                    continue
                for i in (1, 3, 5):
                    if data[i] == 0xFF:
                        continue
                    fn = data[i + 1]
                    if fn == FN_HARDER:
                        harder.append((s.index, data[i]))
                    elif fn == FN_EASIER:
                        easier.append((s.index, data[i]))
                    elif fn in FRONT_FUNCTIONS:
                        front = True
        if front or len(harder) != 1 or len(easier) != 1:
            return False
        (s1, c1), (s2, c2) = harder[0], easier[0]
        entry = bytes([s1 | SEL_CONTROL << 4 | PAT_CHORD << 6, c1,
                       c2 | (15 if s2 == s1 else s2) << 4,
                       A_FRONT_TOGGLE | self._front_member() << 4, 0xFF])
        if None not in self.input_map:
            return False
        index = self.input_map.index(None)
        self.input_map[index] = entry
        self._chord_done = True
        self.state_rev = (self.state_rev + 1) & 0xFF
        self.log_event(EV_INPUT_MAP_CHANGED, [index, 2, COMPONENT])
        return True

    def _on_description(self, slot):
        self.maybe_auto_chord()

    def _chord_partner(self, g, entries):
        got = Component._chord_partner(self, g, entries)
        return got

    # --- pages ---

    def kind_page(self, page):
        last_state, _ = self.last_byte()
        moving = self.motion is not None and not self.motion.terminal
        if page == 1:
            return encode_page(self.kind, {
                "seq": self.seq, "mode": self.mode,
                # 5.2 byte 2: 0xFE not available (the position was lost)
                "gear": 0xFE if self.position_lost else self.gear,
                "requested_gear": self.target if self.target is not None
                else 0xFF,
                "gear_count": self.count if self.count is not None else 0xFF,
                "basis": BASIS_UNKNOWN if self.position_lost else (
                    BASIS_MEASURED if self.measured else BASIS_ASSUMED),
                "moving": int(moving), "fault": int(self.fault_bit),
                "rider_override": self.override_bit,
                "request_present": int(self.target is not None),
                "hold_active": int(any(g.released is None and g.steps
                                       for g in self.gestures.values())),
                "shift_count": self.shift_count,
                "last_procedure": last_state}, page=1)
        if page == 2:
            return encode_page(self.kind, {
                "seq": self.seq, "automatic_seen": int(
                    self.decision_reason != DR_NONE),
                # 5.2 byte 2: 0x82 (-126) when the gear changer has no trim
                "trim": self.trim if self.trim_steps else -126,
                "refused_easier": self.refused[-1],
                "refused_harder": self.refused[1],
                "failed": self.failed_count,
                "decision_reason": self.decision_reason,
                "source": self.gear_source}, page=2)
        return None

    def kind_rotation(self, n):
        return 2 if n % 8 == 4 else 1

    def data_value(self):
        p1 = self.kind_page(1)
        p2 = self.kind_page(2)
        f = unpack(KIND_PAGES[KIND_GEAR_CHANGER][1], p1)
        f2 = unpack(KIND_PAGES[KIND_GEAR_CHANGER][2], p2)
        fields = {"more_data": 0, "counters_present": 1, "records_present": 0,
                  "mode": f["mode"], "gear": f["gear"],
                  "requested_gear": f["requested_gear"],
                  "gear_count": f["gear_count"], "state": p1[5] & 0x7F,
                  "shift_count": f["shift_count"],
                  "last_procedure": f["last_procedure"]}
        fields.update({"counters." + k2: v for k2, v in f2.items()
                       if k2 != "seq"})
        return encode_data("Gear Changer Data", fields)

    def leader(self, member_p1=None, member_p2=None):
        """The stock 0x22 leader's fields (shifting section 9) from this gear
        changer's pages 1 and 2 and the other gear changer's, as heard."""
        return leader_fields(self.gc_type, self.trim_steps, self.kind_page(1),
                             self.kind_page(2), member_p1, member_p2)


LEADER_KEYS = ("gear_rear", "gear_front", "total_rear", "total_front",
               "invalid_in_rear", "invalid_out_rear", "invalid_in_front",
               "invalid_out_front", "fail_rear", "fail_front", "trim",
               "max_rear", "max_front", "trim_rear", "trim_front")


def _leader_side(p1, p2, limit):
    """One side of 0x22 page 1: (gear, total, inboard, outboard, failed).
    Gears keep the kind's numbering (0 the easiest, the innermost, 3.2); a
    count past the 0x22 field reads unknown."""
    n, g = p1[4], p1[2]
    if n in (0, 0xFF) or n > limit:
        gear, total = limit, 0
    else:
        gear, total = (g if g < n else limit), n
    if p2 is None:
        return gear, total, 0, 0, 0
    return gear, total, p2[3] & 0x0F, p2[4] & 0x0F, p2[5] & 0x0F


def leader_fields(own_type, trim_steps, own_p1, own_p2, member_p1=None,
                  member_p2=None):
    """Shifting section 9: the 0x22 page 1 and page 4 fields. The other gear
    changer is the other side (the rear when the leader is a front
    derailleur). Page 4 carries only the leader's own trim: the member's
    step count is not heard, so its side reads 0/0."""
    front = own_type == GC_FRONT
    out = dict.fromkeys(LEADER_KEYS, 0)
    out["gear_rear"], out["gear_front"] = 31, 7
    sides = ((own_p1, own_p2, "front" if front else "rear"),)
    if member_p1 is not None:
        sides += ((member_p1, member_p2, "rear" if front else "front"),)
    for p1, p2, side in sides:
        limit = 7 if side == "front" else 31
        (out["gear_" + side], out["total_" + side],
         out["invalid_in_" + side], out["invalid_out_" + side],
         out["fail_" + side]) = _leader_side(bytes(p1), p2 and bytes(p2),
                                             limit)
    if trim_steps and own_p2[2] != 0x82:
        trim = own_p2[2] - 256 if own_p2[2] >= 128 else own_p2[2]
        mx = 2 * min(trim_steps, 127)
        idx = max(0, min(mx, trim + trim_steps))
        side = "front" if front else "rear"
        out["trim"] = 1
        out["max_" + side], out["trim_" + side] = mx, idx
    return out


def leader_pack(fields):
    """The leader's fields as 15 bytes (radiant_act_shifting_leader_pack)."""
    return bytes(fields[k] for k in LEADER_KEYS)


def leader_event(page34):
    """An event page 34 of code 16 with an auxiliary function 1-8: the 0x22
    page 2 event (type 0 single, 1 double, 2 long; function set id), or
    None."""
    page34 = bytes(page34)
    if page34[0] != 34 or page34[3] != EV_GC_NO_ACTION or \
            not 1 <= page34[6] <= 8:
        return None
    kind = {PAT_PRESS: 0, PAT_DOUBLE: 1, PAT_LONG: 2}.get(page34[7])
    if kind is None:
        return None
    return kind, page34[6]


# --------------------------------------------------------------------------
# Strength (radiant-strength.md sections 3-6)
# --------------------------------------------------------------------------

EV_SET_CLOSED, EV_TARE_DONE = 16, 17
# Set-end causes (strength section 3), apart from the dropper's END_* causes.
SET_END_REST_TIMEOUT, SET_END_COMMAND, SET_END_TARGET, SET_END_VL_STOP = \
    0, 1, 2, 3
SET_END_SESSION, SET_END_CAP, SET_END_LOCAL = 7, 8, 9
ATTEMPT_CAP = 252
NA16 = 0xFFFE
NS16 = 0xFFFD
DETAIL_PAGES = (3, 4, 5, 6, 7, 15)
DETAIL_DROP_MSGS = 32
# 3.5: no two attempts (sets) share a low byte within 64 messages; a
# history reply waits for that. An attempt in progress is foreseen this
# long after its first movement (64 messages at 8 Hz). OWNER-PENDING: the
# foresight; an attempt that begins after a reply's head went is not
# foreseen (strength 3.5).
LOW_BYTE_MSGS = 64
LOW_BYTE_FORESEE_MS = 8000
SET_DETAIL_PAGES = (10, 11, 12, 13)


class Strength(Component):
    """A strength device: attempts and sets with IDs (3.5), the 8 Hz
    schedule and its guarantees (4.6), and history for a paired
    controller only."""

    kind = KIND_STRENGTH
    data_name = "Strength Data"
    activity_gated = False
    kind_ops = {OP_STRENGTH_START_SET: CLS_CONFIG,
                OP_STRENGTH_END_SET: CLS_CONFIG,
                OP_STRENGTH_SET_EXERCISE: CLS_CONFIG,
                OP_STRENGTH_RECORD_LOAD: CLS_CONFIG,
                OP_STRENGTH_SET_TYPE: CLS_CONFIG,
                OP_STRENGTH_TARE: CLS_CONFIG}
    latency = (LATENCY_D, LATENCY_D)

    def __init__(self, stored_sets=8, stored_attempts=64, two_sided=False,
                 vl_first=False, never_partial=False, max_rate=120,
                 declarations=None, **kw):
        """`declarations`: {id: fields} of 16-19 and 22 (4.5), and 20 or
        21 with {} (their fields are the device's state: the V_ref rule,
        parameters 19, 20 and 17). 23 is always declared. `vl_first`: the
        first rep is V_ref (declaration 20, set flag bit 5)."""
        self.stored_cap = (stored_sets, stored_attempts)
        self.two_sided = two_sided
        self.vl_first = vl_first
        self.never_partial = never_partial
        self.max_rate = max_rate
        self.declared = dict(declarations or {})
        super().__init__(**kw)

    def default_features(self):
        return FB_PARAMETERS | FB_HISTORY | (1 << 23) | (1 << 28)

    def _on_new_session(self):
        self.next_attempt = 0
        self.next_set = 0
        self.set_count = 0           # sets since the exercise changed (p. 11)
        if not hasattr(self, "attempts"):
            self.attempts = []       # stored attempts, every session (4.6)
            self.sets = []
        self.current = None          # the set in progress
        self.last_set = None         # the last closed set of this session
        self.last_end = None         # its close, for the next rest (p. 11)
        self.last_attempt = None
        self.phase = 0
        self.exercise = None
        self.load_told = None
        self.next_flags = 0
        self.calibrating = False
        self.in_attempt = False
        self.attempt_start = None    # its first movement (3.8)
        self.sched = {"since1": 0, "heads": [], "sets": [], "details": [],
                      "set_extra": [], "live": None, "page33": 0,
                      "lb": {}, "reply": {"a": None, "s": None}}
        self.n = 0

    def _feature(self, *bits):
        return any(self.features >> b & 1 for b in bits)

    def kind_declarations(self):
        """4.5, in id order: 16-19 and 22 as configured, 20 (with bit 16)
        and 21 from the device's state, 23 always."""
        out = []
        for did in sorted(set(self.declared) | {23}):
            if did == 20:
                if not self._feature(16):
                    continue
                fields = {"reference": int(self.vl_first)}
            elif did == 21:
                fields = {"start_threshold": self.params.get(19) or 0,
                          "pause_ms": self.params.get(20) or 0,
                          "partial_rom_pct": 0xFD if self.never_partial
                          else self.params.get(17) or 0}
            elif did == 23:
                fields = {"max_rate": self.max_rate,
                          "stored_sets": self.stored_cap[0],
                          "stored_attempts": self.stored_cap[1]}
            else:
                fields = self.declared[did]
            out.append((did, fields))
        return out

    # --- sets and attempts ---

    def validate_kind(self, proc):
        f = proc.fields
        op = proc.opcode
        if op == OP_STRENGTH_START_SET and f.get("target_reps", 0) > 252:
            return REJECTED, R_INVALID_PARAMETER
        if op == OP_STRENGTH_SET_EXERCISE:
            for v in (f["category"], f["subtype"]):
                if v in (0xFFFD, 0xFFFE):
                    return REJECTED, R_INVALID_PARAMETER
        if op == OP_STRENGTH_RECORD_LOAD:
            total, left = f["total"], f["left"]
            # 4.7: the total is 0-0xFFFC, or 0xFFFF to forget
            if total in (0xFFFD, 0xFFFE):
                return REJECTED, R_INVALID_PARAMETER
            if f["first_attempt_id"] < self.next_attempt:
                return REJECTED, R_INVALID_PARAMETER
            if left not in (0xFFFD, 0xFFFF) and (total == 0xFFFF or left > total):
                return REJECTED, R_INVALID_PARAMETER
            if not self.two_sided and left != 0xFFFD:
                return REJECTED, R_INVALID_PARAMETER
        if op == OP_STRENGTH_SET_TYPE and f["set_flags"] & 0xE0:
            return REJECTED, R_INVALID_PARAMETER
        return None

    def kop_10(self, proc):
        if self.current is not None:
            return self._set(proc, BLOCKED, R_SET_IN_PROGRESS)
        set_id = self.start_set(proc.fields.get("target_reps", 0))
        self._done(proc, response=le(set_id, 2))

    def kop_11(self, proc):
        if self.current is None:
            return self._done(proc, BASIS_ALREADY)
        self.end_set(SET_END_COMMAND)
        self._done(proc)

    def kop_12(self, proc):
        f = proc.fields
        ex = None if (f["category"], f["subtype"]) == (0xFFFF, 0xFFFF) else \
            (f["category"], f["subtype"])
        if ex != self.exercise:          # page 11: the index starts again
            self.set_count = 0
        if self.current is not None and not self.current["attempts"]:
            self.current["exercise"] = ex
            if ex != self.exercise:
                self.current["index"] = 0
                self.set_count = 1
        self.exercise = ex
        self._done(proc)

    def kop_13(self, proc):
        f = proc.fields
        self.load_told = None if f["total"] == 0xFFFF else (
            f["total"], f["left"], f["first_attempt_id"])
        self._done(proc, response=le(f["first_attempt_id"], 2))

    def kop_14(self, proc):
        flags = proc.fields["set_flags"]
        if self.current is not None:
            # bit 5 is the device's V_ref rule, not the command's (3.4)
            self.current["flags"] = (self.current["flags"] & 0x20) | flags
        else:
            self.next_flags = flags
        self._done(proc)

    def kop_15(self, proc):
        if self.current is not None:
            return self._set(proc, BLOCKED, R_SET_IN_PROGRESS)
        self.log_event(EV_TARE_DONE)
        self._done(proc)

    def start_set(self, target_reps=0):
        """A set starts (a command, or the device's own detection)."""
        if self.next_set > 0xFFFF:
            self._new_session(2)
        set_id = self.next_set
        self.next_set += 1
        # page 11: the rest since the last set of this session closed
        rest = 0xFFFF if self.last_end is None else \
            min(0xFFFC, int(self.now - self.last_end) // 1000)
        self.current = {"set_id": set_id, "attempts": [], "start": self.now,
                        "target": target_reps,
                        "flags": self.next_flags | int(self.vl_first) << 5,
                        "exercise": self.exercise, "last_t": self.now,
                        "index": self.set_count, "rest_s": rest,
                        "session_id": self.session_id}
        self.set_count += 1
        self.next_flags = 0
        self.phase = 1
        self.state_page_changed()
        self.notify_data()               # 6.1: a change of set state
        return set_id

    def set_phase(self, phase):
        """The device's phase (page 1 byte 1): Strength Data notifies."""
        if phase != self.phase:
            self.phase = phase
            self.state_page_changed()
            self.notify_data()

    def begin_attempt(self):
        """An attempt has started, now its first movement: End Set
        finalizes it (3.8)."""
        self.in_attempt = True
        self.attempt_start = self.now

    def _first_movement(self, t):
        """3.8: a set's recorded start is the first movement of its first
        attempt, whoever opened it; its rest (page 11) runs up to it."""
        cur = self.current
        if cur is None or cur["attempts"]:
            return
        cur["start"] = t
        cur["rest_s"] = 0xFFFF if self.last_end is None else \
            min(0xFFFC, max(0, int(t - self.last_end) // 1000))

    def live_record(self, quantity, value):
        """A live measurement record (4.3) for page 8: only the newest
        waits, never queued (4.6)."""
        self.sched["live"] = (quantity, value, self.now)

    def detail_pages(self):
        """The detail pages the feature bits allow (4.4: a clear bit means
        the group is never sent): 3 velocity or ROM, 4 phase timing, 5
        force or power, 6 load, 7 balance or extra velocity metrics, 15
        eccentric power or mean force."""
        bit = self._feature
        wanted = {3: bit(16, 17), 4: bit(29), 5: bit(18, 19), 6: bit(24),
                  7: bit(20, 21), 15: bit(30, 18)}
        return [p for p in DETAIL_PAGES if wanted[p]]

    def attempt(self, mcv=500, counted=True, partial=False, failed=False,
                hold=False, assisted=False, side=3, **details):
        """An attempt ends (the device's own detection). Returns its ID."""
        first = self.attempt_start if self.in_attempt else self.now
        # the roll first, so no empty set is opened only to be closed
        if self.next_attempt > 0xFFFF:
            self.end_set(SET_END_SESSION)
            self._new_session(2)
        if self.current is None:
            self.start_set()
        self.in_attempt = False
        self._first_movement(first)
        aid = self.next_attempt
        self.next_attempt += 1
        load = self.load_told if self.load_told and aid >= self.load_told[2] \
            else None
        if hold:
            # OWNER-PENDING hold MCV: 0xFFFE even without feature bit 16
            mcv = NA16
        elif not self.features >> 16 & 1:
            mcv = NS16          # page 2 bytes 6-7: without feature bit 16
        a = {"attempt_id": aid, "set_id": self.current["set_id"],
             "partial": int(partial), "assisted": int(assisted),
             "failed": int(failed), "not_counted": int(failed or not counted),
             # OWNER-PENDING one-sided side: 3 (unknown) by default
             "side": side, "hold": int(hold), "mcv": mcv, "end": self.now,
             "details": details, "load": load, "session_id": self.session_id}
        cur = self.current
        cur["attempts"].append(a)
        cur["last_t"] = self.now
        self.last_attempt = a
        self.attempts.append(a)
        self._trim_store()
        # the schedule (4.6)
        sc = self.sched
        sc["heads"].append({"a": a, "copies": 2, "deadline": self.n + 2})
        sc["details"].append({"a": a, "pages": self.detail_pages(),
                              "born": self.n, "newer": 0})
        for d in sc["details"][:-1]:
            d["newer"] += 1
        self.state_page_changed()
        self.notify_data()
        self._notify_record(True, a)
        reps = sum(1 for x in cur["attempts"] if not x["not_counted"])
        stop = self.params.get(18) or 0
        vl = self._velocity_loss(cur)
        if cur["target"] and reps >= cur["target"]:
            self.end_set(SET_END_TARGET)
        elif stop and vl <= 100 and vl >= stop:
            self.end_set(SET_END_VL_STOP)
        elif len(cur["attempts"]) >= ATTEMPT_CAP:
            self.end_set(SET_END_CAP)
        return aid

    def end_set(self, reason):
        cur = self.current
        if cur is None:
            return None
        roll = False
        if self.in_attempt and reason in (SET_END_COMMAND, SET_END_LOCAL):
            # 3.8: an attempt in progress is finalized partial, not counted,
            # in the set being closed
            if self.next_attempt > 0xFFFF:
                # OWNER-PENDING ID exhaustion at End Set: no attempt ID is
                # left for the partial, so it is dropped, the set closes
                # for a new session and the session rolls
                reason = SET_END_SESSION
                roll = True
            else:
                self._first_movement(self.attempt_start)
                self._finalize_partial(cur)
        # an attempt begun and never ended belongs to no later set
        self.in_attempt = False
        cur["end_reason"] = reason
        # 3.8: the set ends when its last attempt ends (an empty set at its
        # start): the rest timeout only confirms it, the wait is rest
        cur["duration"] = cur["last_t"] - cur["start"]
        counted = [a for a in cur["attempts"] if not a["not_counted"]]
        cur["reps"] = len(counted)
        loads = [self._total_load(a) for a in counted]
        if len(set(loads)) > 1:
            cur["flags"] |= 0x40         # 3.4 bit 6: the load varied
        self.sets.append(cur)
        self._trim_store()
        self.current = None
        self.last_set = cur
        self.last_end = cur["last_t"]
        self.phase = 0
        self.sched["sets"].append({"s": cur, "pages": [9, 10, 11],
                                   "deadline": self.n + 16})
        self.sched["set_extra"].append(
            {"s": cur, "pages": self._set_extra_pages(cur) + [9, 10, 11]})
        self.log_event(EV_SET_CLOSED, list(le(cur["set_id"], 2)) +
                       [reason, cur["reps"]])
        self.state_page_changed()
        self.notify_data()               # 6.1: a change of set state
        self._notify_record(False, cur)
        if roll:
            self._new_session(2)
        return cur["set_id"]

    def _finalize_partial(self, cur):
        """The attempt in progress at End Set: partial, not counted, MCV
        not available, every measured detail not available."""
        aid = self.next_attempt
        self.next_attempt += 1
        load = self.load_told if self.load_told and aid >= self.load_told[2] \
            else None
        mcv = NA16 if self.features >> 16 & 1 else NS16
        a = {"attempt_id": aid, "set_id": cur["set_id"], "partial": 1,
             "assisted": 0, "failed": 0, "not_counted": 1, "side": 3,
             "hold": 0, "mcv": mcv, "end": self.now, "details": {},
             "load": load, "session_id": self.session_id}
        cur["attempts"].append(a)
        cur["last_t"] = self.now
        self.last_attempt = a
        self.attempts.append(a)
        self._trim_store()
        sc = self.sched
        sc["heads"].append({"a": a, "copies": 2, "deadline": self.n + 2})
        sc["details"].append({"a": a, "pages": self.detail_pages(),
                              "born": self.n, "newer": 0})
        for d in sc["details"][:-1]:
            d["newer"] += 1
        self._notify_record(True, a)

    def _set_extra_pages(self, s):
        """4.2: page 12 with bit 24 or 25 or an exercise told for the set;
        page 13 with bit 16."""
        out = []
        if self._feature(24, 25) or s["exercise"] is not None:
            out.append(12)
        if self._feature(16):
            out.append(13)
        return out

    def _trim_store(self):
        """4.6: the oldest records go first, a set together with its
        attempts."""
        while len(self.sets) > self.stored_cap[0]:
            old = self.sets.pop(0)
            gone = {id(a) for a in old["attempts"]}
            self.attempts = [a for a in self.attempts if id(a) not in gone]
        while len(self.attempts) > self.stored_cap[1]:
            self.attempts.pop(0)

    def tick_kind(self):
        cur = self.current
        rest = self.params.get(16) or 0
        if cur is not None and rest and self.now - cur["last_t"] >= 1000.0 * rest:
            self.end_set(SET_END_REST_TIMEOUT)

    # --- pages ---

    def _head(self, a, stored=False):
        return encode_page(self.kind, dict(
            {k2: a[k2] for k2 in ("attempt_id", "set_id", "partial", "assisted",
                                  "failed", "not_counted", "side", "hold",
                                  "mcv")}, stored=int(stored)), page=2)

    # The detail fields and the feature bits each needs (4.2): a field the
    # bits leave out is *not supported*, one the device did not measure
    # this time *not available*.
    DETAIL_FIELDS = {
        3: (("peak_velocity", 16), ("rom", 17), ("mpv", 21)),
        4: (("concentric_ms", None), ("eccentric_ms", None),
            ("isometric_10ms", None)),
        5: (("mean_power", 19), ("peak_power", 19), ("peak_force", 18)),
        7: (("time_to_peak_ms", 21), ("mean_eccentric_velocity", 21),
            ("balance", 20)),
        15: (("mean_eccentric_power", 30), ("peak_eccentric_power", 30),
             ("mean_force", 18)),
    }

    def _detail_fields(self, a, page):
        d = a["details"]
        if page == 6:
            # 3.7: the total always; the left side's on a two-sided device
            # (0xFFFD one-sided, 0xFFFF a split not known); unknown, never 0
            if a["load"]:
                total, left = a["load"][0], a["load"][1]
                ecc = total
                if not self.two_sided:
                    left = NS16
            else:
                total = d.get("load_concentric", 0xFFFF)
                left = d.get("load_left", 0xFFFF) if self.two_sided else NS16
                # 3.7: not known is unknown, never inferred
                ecc = d.get("load_eccentric", 0xFFFF)
            return {"load_concentric": total, "load_left": left,
                    "load_eccentric": ecc}
        out = {}
        for name, bit in self.DETAIL_FIELDS[page]:
            narrow = name == "balance"
            if bit is not None and not self.features >> bit & 1:
                out[name] = 0xFD if narrow else NS16
            else:
                out[name] = d.get(name, 0xFE if narrow else NA16)
        if page == 3 and a["hold"] and self.features >> 17 & 1:
            out["rom"] = 0                       # 4.2: a hold's ROM is 0
        return out

    def _detail(self, a, page):
        fields = self._detail_fields(a, page)
        fields["attempt_lo"] = a["attempt_id"] & 0xFF
        return encode_page(self.kind, fields, page=page)

    @staticmethod
    def _total_load(a):
        if a["load"]:
            return a["load"][0]
        return a["details"].get("load_concentric", 0xFFFF)

    def _set_load(self, s):
        """3.7: the highest known total load among the counted attempts;
        0xFFFF unknown, 0xFFFD without feature bit 24."""
        if not self._feature(24):
            return NS16
        loads = [self._total_load(a) for a in s["attempts"]
                 if not a["not_counted"]]
        loads = [x for x in loads if x <= 0xFFFC]
        return max(loads) if loads else 0xFFFF

    def _set_page(self, s, page):
        lo = s["set_id"] & 0xFF
        if page == 9:
            first = s["attempts"][0]["attempt_id"] if s["attempts"] else 0
            return encode_page(self.kind, {
                "set_id": s["set_id"], "first_attempt_id": first,
                "attempts": len(s["attempts"]), "reps": s["reps"],
                "end_reason": s["end_reason"]}, page=9)
        if page == 10:
            return encode_page(self.kind, {
                "set_lo": lo, "start_age_100ms": min(0xFFFFFC, int(
                    (self.now - s["start"]) // 100)),
                "duration_ms": min(0xFFFFFC, int(s["duration"]))}, page=10)
        if page == 11:
            return encode_page(self.kind, {
                "set_lo": lo, "rest_s": s.get("rest_s", 0xFFFF),
                "set_flags": s["flags"],
                "velocity_loss": self._velocity_loss(s),
                "set_index": min(0xFC, s["index"])},
                page=11)
        if page == 12:
            cat, sub = s["exercise"] or (0xFFFF, 0xFFFF)
            return encode_page(self.kind, {"set_lo": lo, "category": cat,
                                           "subtype": sub,
                                           "load": self._set_load(s)},
                               page=12)
        fastest, mean = self._set_stats(s)
        return encode_page(self.kind, {
            "set_lo": lo, "fastest_mcv": fastest["mcv"] if fastest else NA16,
            "mean_mcv": mean, "fastest_attempt_lo": fastest["attempt_id"] & 0xFF
            if fastest else 0xFF}, page=13)

    def _velocity_loss(self, s):
        """Section 3.6: (V_ref - V_last) / V_ref over the eligible
        attempts, rounded once, halves up, never below 0; V_ref the
        fastest, or the first when the set says so (set flag bit 5,
        declaration 20). *Not available* (0xFE) with no set, no eligible
        attempt or V_ref of zero; 0xFD without feature bit 16."""
        if not self.features >> 16 & 1:
            return 0xFD
        if s is None:
            # OWNER-PENDING page 1 byte 6: 0xFE with no set (0xFD w/o bit 16)
            return 0xFE
        ok = self._eligible(s)
        if not ok:
            return 0xFE
        ref = ok[0] if s["flags"] >> 5 & 1 else self._set_stats(s)[0]
        v_ref, v_last = ref["mcv"], ok[-1]["mcv"]
        if v_ref == 0:
            return 0xFE
        loss = max(0, v_ref - v_last)
        return min(100, (200 * loss + v_ref) // (2 * v_ref))

    @staticmethod
    def _eligible(s):
        return [a for a in s["attempts"] if not a["not_counted"] and
                a["mcv"] is not None and a["mcv"] < NS16]

    @staticmethod
    def _set_stats(s):
        """Section 3.6: the eligible attempts are the counted ones with a
        valid MCV; the fastest is the earliest of the highest, the mean is
        rounded once, halves up."""
        ok = Strength._eligible(s)
        if not ok:
            return None, NA16
        fastest = max(ok, key=lambda a: a["mcv"])     # the first on a tie
        total = sum(a["mcv"] for a in ok)
        return fastest, (2 * total + len(ok)) // (2 * len(ok))

    def kind_page(self, page):
        if page == 1:
            a = self.last_attempt
            cur = self.current
            last = self.last_set
            reps = sum(1 for x in cur["attempts"] if not x["not_counted"]) if cur \
                else (last["reps"] if last else 0)
            return encode_page(self.kind, {
                "seq": self.seq, "phase": self.phase,
                "last_attempt_lo": a["attempt_id"] & 0xFF if a else 0xFF,
                "set_lo": ((cur or last) or {"set_id": 0xFF})["set_id"] & 0xFF,
                "reps": reps, "set_in_progress": int(cur is not None),
                "load_engaged": 0, "fault": int(self.fault_bit),
                "calibrating": int(self.calibrating),
                "last_not_counted": a["not_counted"] if a else 0,
                "attempt_finalized": int(a is not None),
                "set_started": int(self.next_set > 0),
                "velocity_loss": self._velocity_loss(cur or last)},
                page=1)
        return None

    def page1(self):
        return Component.page1(self)

    def _session_sets(self):
        return [s for s in self.sets if s["session_id"] == self.session_id]

    # --- 3.5: the low byte of an ID, never two records' within 64 ---

    @staticmethod
    def _lb_kind(page):
        """('a' or 's', the full ID or None, the low byte) of a page
        that names an attempt or a set, else None."""
        p = page[0]
        if p in (2, 9):
            i = page[1] | page[2] << 8
            return ("a" if p == 2 else "s"), i, i & 0xFF
        if p in DETAIL_PAGES:
            return "a", None, page[1]
        if p in SET_DETAIL_PAGES:
            return "s", None, page[1]
        return None

    def _lb_recent(self, n, kind, low):
        """The IDs of `kind` with this low byte sent in the 63 messages
        before message n, newest first."""
        lb = self.sched["lb"]
        return [lb[m][1] for m in sorted(lb, reverse=True)
                if n - m < LOW_BYTE_MSGS and lb[m][0] == kind and
                lb[m][1] & 0xFF == low]

    def _lb_note(self, n, page, tagged):
        """Record what message n named (the per-message history)."""
        lb = self.sched["lb"]
        for m in [m for m in lb if n - m >= LOW_BYTE_MSGS or m >= n]:
            del lb[m]
        got = self._lb_kind(page)
        if got is None:
            return
        kind, i, low = got
        if i is None:
            r = self.sched["reply"][kind] if tagged else None
            if r is not None and r & 0xFF == low:
                i = r
            else:
                recent = self._lb_recent(n, kind, low)
                i = recent[0] if recent else low
        elif tagged:
            self.sched["reply"][kind] = i
        lb[n] = (kind, i)

    def _lb_live(self, kind):
        """The live records whose pages are still to go."""
        sc = self.sched
        if kind == "a":
            ids = [h["a"]["attempt_id"] for h in sc["heads"] if h["copies"]]
            ids += [d["a"]["attempt_id"] for d in sc["details"]
                    if d["pages"] and d["newer"] < 2 and
                    self.n - d["born"] <= DETAIL_DROP_MSGS]
            if self.in_attempt and self.attempt_start is not None and \
                    self.now - self.attempt_start < LOW_BYTE_FORESEE_MS:
                ids.append(self.next_attempt)   # about to be finalized
            return ids
        ids = [x["s"]["set_id"] for x in sc["sets"] + sc["set_extra"]
               if x["pages"]]
        if self.current is not None:
            ids.append(self.current["set_id"])  # its pages go at the close
        return ids

    def _lb_hold(self, n, page):
        """The tagged page at the front of a history reply: 'wait' while
        its record shares a low byte with another sent in the last 63
        messages or about to go live (3.5: the rule only delays a history
        reply), 'drop' for a detail page whose head another record's has
        since displaced, else None."""
        got = self._lb_kind(page)
        if got is None:
            return None
        kind, i, low = got
        if i is None:
            i = self.sched["reply"][kind]
            if i is None or i & 0xFF != low:
                return "drop"
            return "drop" if any(x != i for x in self._lb_recent(
                n, kind, low)) else None
        if any(x != i for x in self._lb_recent(n, kind, low)) or \
                any(x != i and x & 0xFF == low for x in self._lb_live(kind)):
            return "wait"
        return None

    def _pick(self, n):
        page, slot, counter = self._pick_schedule(n)
        self._lb_note(n, page, slot is not None)
        return page, slot, counter

    def _pick_schedule(self, n):
        """The schedule of 4.6: page 1 never more than two messages in a
        row without it; a head page within 2 messages of its attempt; set
        pages 9-11 within 16 of the close; discovery 1 in 64; page 33
        within 4; then the fill order."""
        self.n = n
        sc = self.sched
        if n % 64 == 63:
            # 4.6: discovery is due, not lost: page 1 and a first head
            # copy may go first, so one gap can reach 65 ("at least once
            # per 64, up to one late"; triage 2026-12-19)
            sc["discovery_due"] = True
        # 4.6 (owner ruling 2026-12-19): page 60 goes first on the even
        # messages, so page 1 may be three messages in a row late only
        # while a pairing window is open; outside one (root sets on the
        # air) page 1 keeps its bound of two and page 60 waits a message
        if getattr(self.s28, "win", None) is None and sc["since1"] >= 2:
            return self._sent1()
        got = self.s28.pick(self, n)          # page 60: the even messages
        if got is not None:
            return self._other(got)
        if sc["since1"] >= 2:
            return self._sent1()
        for h in sc["heads"]:
            if h["copies"] == 2:
                return self._send_head(h)
        if self.wake48:
            self.wake48 = False
            return self._other(self.page48())
        # 4.6: a command result (page 33) within 4 and the set pages 9-11
        # within 16 even behind a long history reply: a page 33 anywhere in
        # the tagged queue goes first, then the set pages, then the reply
        if self.tagged_q:
            k = next((i for i, t in enumerate(self.tagged_q)
                      if t[2][0] == 33), None)
            if k is not None:
                item = self.tagged_q[k]
                del self.tagged_q[k]
                self.tagged_q.appendleft(item)
            elif sc["sets"]:
                return self._send_set()
            # 3.5: a history page waits (or a stale detail goes) when its
            # low byte would name two records within 64 messages
            hold = None
            while self.tagged_q and k is None:
                hold = self._lb_hold(n, self.tagged_q[0][2])
                if hold != "drop":
                    break
                self.tagged_q.popleft()
            if self.tagged_q and hold is None:
                slot, counter, page = self.tagged_q.popleft()
                sc["since1"] += 1
                return page, slot, counter
        for q in (self.status_q, self.event_q):
            if q:
                item = q[0]
                item[1] -= 1
                if item[1] <= 0:
                    q.popleft()
                return self._other(item[0])
        if sc.get("discovery_due"):
            sc["discovery_due"] = False
            return self._other(self._discovery_page())
        if sc["sets"]:
            return self._send_set()
        if self.public_q:
            return self._other(self.public_q.popleft())
        # the fill order
        for h in sc["heads"]:
            if h["copies"] > 0:
                return self._send_head(h)
        if sc["set_extra"]:
            s = sc["set_extra"][0]
            page = s["pages"].pop(0)
            if not s["pages"]:
                sc["set_extra"].pop(0)
            return self._other(self._set_page(s["s"], page))
        sc["details"] = [d for d in sc["details"] if d["pages"] and
                         d["newer"] < 2 and n - d["born"] <= DETAIL_DROP_MSGS]
        heads_left = {h["a"]["attempt_id"] for h in sc["heads"] if h["copies"]}
        for d in reversed(sc["details"]):
            if d["a"]["attempt_id"] in heads_left:
                continue
            return self._other(self._detail(d["a"], d["pages"].pop(0)))
        if sc["live"] is not None:
            qid, value, t = sc["live"]
            sc["live"] = None
            return self._other(self._live_page(qid, value, t))
        return self._sent1()

    def _live_page(self, qid, value, t):
        """Page 8 (4.3): the common record, SEQ in byte 7."""
        return encode_page(self.kind, {
            "quantity": qid, "value": value, "validity": 0, "source": 0,
            "calibration": 0, "used_now": 0, "triggered_last": 0,
            "age": min(0xFFFC, int(self.now - t)), "seq": self.seq},
            page=8)

    def _send_set(self):
        sc = self.sched
        s = sc["sets"][0]
        page = s["pages"].pop(0)
        if not s["pages"]:
            sc["sets"].pop(0)
        return self._other(self._set_page(s["s"], page))

    def _sent1(self):
        self.sched["since1"] = 0
        return self.page1(), None, None

    def _other(self, page):
        self.sched["since1"] += 1
        return page, None, None

    def _send_head(self, h):
        h["copies"] -= 1
        if h["copies"] <= 0:
            self.sched["heads"].remove(h)
        return self._other(self._head(h["a"]))

    # --- history (4.6): a paired controller only ---

    def _select(self, ftype, operator, operand, operand_2=None,
                every_session=False):
        """Records of the current session; BLE's *all* (every_session)
        also returns those of earlier sessions (6.2)."""
        recs = self.attempts if ftype == FILTER_ATTEMPT else self.sets
        key = "attempt_id" if ftype == FILTER_ATTEMPT else "set_id"
        if operator == RACP_OP_ALL and every_session:
            return list(recs)
        recs = [r for r in recs if r["session_id"] == self.session_id]
        if operator == RACP_OP_ALL:
            return list(recs)
        if operator == RACP_OP_FIRST:
            return recs[:1]
        if operator == RACP_OP_LAST:
            return recs[-1:]
        if operator == RACP_OP_GE:
            return [r for r in recs if r[key] >= operand]
        if operator == RACP_OP_LE:
            return [r for r in recs if r[key] <= operand]
        if operator == RACP_OP_RANGE and operand_2 is not None:
            return [r for r in recs if operand <= r[key] <= operand_2]
        return None

    def _stored_of(self, s):
        """The attempts of a stored set that are still stored (4.6: an
        overwritten record is never filled in)."""
        kept = {id(a) for a in self.attempts}
        return [a for a in s["attempts"] if id(a) in kept]

    def kind_records_request(self, proc, req):
        ftype = req.get("filter_type")
        if ftype not in (FILTER_ATTEMPT, FILTER_SET) or req.get("operator") \
                not in (RACP_OP_ALL, RACP_OP_GE, RACP_OP_FIRST, RACP_OP_LAST):
            return self._set(proc, REJECTED, R_NOT_SUPPORTED)
        recs = self._select(ftype, req["operator"], req.get("operand", 0))
        if req.get("racp_opcode") == RACP_REPORT_NUMBER:
            end = self._end_of_transfer(RACP_REPORT_NUMBER, RACP_SUCCESS,
                                        len(recs))
            return self._answer_pages(proc, [end], whole=True)
        pages = []
        for r in recs:
            if ftype == FILTER_ATTEMPT:
                pages += self._attempt_pages(r)
            else:
                for a in self._stored_of(r):
                    pages += self._attempt_pages(a)
                pages += [self._set_page(r, p) for p in
                          [9, 10, 11] + self._set_extra_pages(r)]
        end = self._end_of_transfer(RACP_REPORT, RACP_SUCCESS if recs else
                                    RACP_NO_RECORDS, len(recs))
        self._answer_pages(proc, pages + [end], whole=True)

    def _attempt_pages(self, a):
        return [self._head(a, stored=True)] + [self._detail(a, p)
                                               for p in self.detail_pages()]

    GROUP_OF_PAGE = {3: "motion", 4: "timing", 5: "power", 6: "load",
                     7: "extra", 15: "eccentric"}

    def _attempt_fields(self, a, stored=False):
        """6.2: Head (page 2 byte 5, the stored bit with it), the detail
        groups the feature bits allow, Session only for an earlier
        session's record."""
        fields = {"record_id": a["attempt_id"], "set_id": a["set_id"],
                  "head.flags": a["partial"] | a["assisted"] << 1 |
                  a["failed"] << 2 | a["not_counted"] << 3 | a["side"] << 4 |
                  int(stored) << 6 | a["hold"] << 7, "head.mcv": a["mcv"],
                  "session.session_id": a["session_id"]}
        groups = ["head"]
        for page in self.detail_pages():
            name = self.GROUP_OF_PAGE[page]
            groups.append(name)
            for k2, v in self._detail_fields(a, page).items():
                fields[name + "." + k2] = v
        fields["groups"] = groups + self._session_group(a)
        return fields

    def _set_fields(self, s):
        first = s["attempts"][0]["attempt_id"] if s["attempts"] else 0
        fields = {"record_id": s["set_id"],
                  "close.first_attempt_id": first,
                  "close.attempts": len(s["attempts"]),
                  "close.reps": s["reps"], "close.end_reason": s["end_reason"],
                  "time.start_age_100ms": min(0xFFFFFC, int(
                      (self.now - s["start"]) // 100)),
                  "time.duration_ms": min(0xFFFFFC, int(s["duration"])),
                  "result.rest_s": s.get("rest_s", 0xFFFF),
                  "result.set_flags": s["flags"],
                  "result.velocity_loss": self._velocity_loss(s),
                  "result.set_index": min(0xFC, s["index"]),
                  "session.session_id": s["session_id"]}
        groups = ["close", "time", "result"]
        extra = self._set_extra_pages(s)
        if 12 in extra:
            cat, sub = s["exercise"] or (0xFFFF, 0xFFFF)
            groups.append("exercise")
            fields.update({"exercise.category": cat, "exercise.subtype": sub,
                           "exercise.load": self._set_load(s)})
        if 13 in extra:
            fastest, mean = self._set_stats(s)
            groups.append("velocity")
            fields.update({
                "velocity.fastest_mcv": fastest["mcv"] if fastest else NA16,
                "velocity.mean_mcv": mean,
                "velocity.fastest_attempt_id": fastest["attempt_id"]
                if fastest else 0xFFFF})
        fields["groups"] = groups + self._session_group(s)
        return fields

    def _session_group(self, rec):
        """The Session group: only in a stored record of an earlier
        session (6.2)."""
        return ["session"] if rec["session_id"] != self.session_id else []

    def _notify_record(self, attempt, rec, conn=None, stored=False):
        if not self.has_ble:
            return
        fields = self._attempt_fields(rec, stored) if attempt else \
            self._set_fields(rec)
        char = CHAR_STRENGTH_ATTEMPT if attempt else CHAR_STRENGTH_SET
        targets = [conn] if conn is not None else [None]
        for t in targets:
            mtu = self.conns[t].mtu if t in self.conns else 23
            for note in pack_strength_record(attempt, fields, mtu, stored):
                self._notify(t, char, note)

    def kind_racp(self, c, req):
        """Stored records go to the requesting bonded link only, with the
        stored bit set."""
        ftype = req.get("filter_type", FILTER_EVENT)
        if ftype not in (FILTER_ATTEMPT, FILTER_SET):
            return RACP_OPERAND_NOT_SUPPORTED
        recs = self._select(ftype, req.get("operator", RACP_OP_ALL),
                            req.get("operand", 0), req.get("operand_2"),
                            every_session=True)
        if recs is None:
            return RACP_OPERATOR_NOT_SUPPORTED
        if req["opcode"] == RACP_REPORT_NUMBER:
            count = len(recs) if ftype == FILTER_ATTEMPT else len(recs) + sum(
                len(self._stored_of(s)) for s in recs)
            self._indicate(c.handle, CHAR_RACP, encode_racp({
                "opcode": RACP_NUMBER_RESPONSE, "count": count}))
            return None
        for r in recs:
            if ftype == FILTER_ATTEMPT:
                self._notify_record(True, r, c.handle, stored=True)
            else:
                for a in self._stored_of(r):
                    self._notify_record(True, a, c.handle, stored=True)
                self._notify_record(False, r, c.handle, stored=True)
        return RACP_SUCCESS if recs else RACP_NO_RECORDS

    def data_value(self):
        a = self.last_attempt
        cur = self.current
        last = self.last_set
        page = self.kind_page(1)
        return encode_data("Strength Data", {
            "more_data": 0, "phase": self.phase,
            "last_attempt_id": a["attempt_id"] if a else 0xFFFF,
            "set_id": (cur or last or {"set_id": 0xFFFF})["set_id"],
            "reps": page[4], "state": page[5] & 0x7F,
            "velocity_loss": page[6]})


# --------------------------------------------------------------------------
# Controllers
# --------------------------------------------------------------------------

class RadiantController:
    """A RadiANT controller of one slot: numbers and tags its commands,
    retransmits with the age so far, believes only tagged answers to its
    own procedures, and resends after *rejected: stale session* under the
    id page 48 shows, once a tagged answer under that id has confirmed it
    (owner ruling 2026-12-19: page 48 and the refusal are untagged, so a
    new id is only a candidate). Only a command the refusal says never ran
    is resent: a press (page 35) never answered when the id changes fails
    with *restart* like any other procedure and is not sent again, since it
    may have run before the restart (owner ruling 23, 2026-12-19: a lost
    tap over a double shift). Bound to a component in-process
    (`component`) or driven by hand (command() and hear()).

    `persist(end)`, if given, stores the first counter not yet reserved
    before any counter of a new block of RESERVE_BLOCK is used (actuator 6,
    radiant_act_controller.c's io.persist); an exception from it refuses
    the command and uses no counter.

    A lost tagged answer is asked for again (actuator 14.3, owner ruling
    67, 2026-12-21; radiant_act_ctl_ask() in C): a broadcast page 33 naming
    this slot and an outstanding command's procedure in a terminal state,
    while that command has no terminal tagged answer, marks it; ask() then
    sends it again under its own counter, which the component answers from
    its result (14.1 check 6) without running it. At most ASKS asks per
    command, at least ASK_GAP_MS apart, only in the session it was sent
    under; the age so far saturates at 2.52 s."""

    RESERVE_BLOCK = 64
    ASKS = 3                    # RADIANT_ACT_CTL_ASKS
    ASK_GAP_MS = 1000           # RADIANT_ACT_CTL_ASK_GAP_MS

    def __init__(self, k_slot, slot, device_type, devnum, clock, component=None,
                 counter=1, persist=None):
        self.k_slot = bytes(k_slot)
        self.slot = slot
        self.device_type = device_type
        self.devnum = devnum
        self.clock = clock
        self.component = component
        self.counter = counter
        self.reserved_end = counter         # counters below are reserved
        self.persist = persist
        self.session_id = component.session_id if component else None
        self.confirmed = False      # the session confirmed by a tagged answer
        self.outstanding = {}       # counter -> {"burst", "t0", "fields", ...}
        self.results = {}           # counter -> (state, reason)
        self.stale = []             # counters answered rejected: stale session
        self.held = []              # stale under another id: wait to confirm
        self.press = {}             # control -> last press id

    def _next_counter(self):
        """The next counter, its block reserved through persist() first."""
        if self.counter >= self.reserved_end:
            end = min(self.counter + self.RESERVE_BLOCK, 0xFFFFFFFF)
            if self.persist is not None:
                self.persist(end)
            self.reserved_end = end
        counter = self.counter
        self.counter += 1
        return counter

    def k_sess(self):
        return k_session(self.k_slot, self.session_id, self.devnum)

    def command(self, fields, max_age_code=0, counter=None):
        """The 24-byte burst of a new command (or of `counter`)."""
        if counter is None:
            counter = self._next_counter()
        body = encode_control_point(KIND_BY_DEVICE_TYPE.get(self.device_type, 0),
                                    fields)
        burst = encode_command_burst(self.k_sess(), self.device_type, self.devnum,
                                     self.session_id, self.slot, max_age_code,
                                     counter, 0, body)
        self.outstanding[counter] = {"t0": self.clock.now, "body": body,
                                     "max_age_code": max_age_code,
                                     "fields": dict(fields),
                                     "sid": self.session_id}
        return burst

    def retransmit(self, counter):
        """The same command again with its age so far; None past 2.52 s."""
        o = self.outstanding.get(counter)
        if o is None or counter in self.held:
            return None             # a held command waits for the confirmation
        age_ms = self.clock.now - o["t0"]
        age = age_so_far_byte(age_ms)
        if age >= MAX_AGE_SO_FAR:
            return None
        burst = encode_command_burst(self.k_sess(), self.device_type, self.devnum,
                                     self.session_id, self.slot,
                                     o["max_age_code"], counter, age, o["body"])
        o["sid"] = self.session_id          # sent under this id now
        if self.component is not None:
            self.component.radiant_receive(burst)
        return burst

    def ri(self, control, action, press_id, age_ms=0.0):
        """A page 35 frame (a remote that answers one beacon)."""
        counter = self._next_counter()
        frame = encode_ri(self.k_sess(), self.device_type, self.devnum,
                          self.session_id, self.slot, control, action, press_id,
                          counter, ri_age_code(age_ms))
        self.outstanding[counter] = {"t0": self.clock.now, "ri": True,
                                     "sid": self.session_id}
        return frame

    def hear(self, tx):
        """A message of the component (RadiantTx or 8/16 raw bytes)."""
        packets = tx.packets if isinstance(tx, RadiantTx) else [
            bytes(tx)[i:i + 8] for i in range(0, len(tx), 8)]
        page = packets[0]
        if page[0] == PAGE_DISCOVERY:
            sid = from_le(page[2:6])
            if self.session_id is not None and sid != self.session_id:
                # 9: what was outstanding in the old session is failed:
                # restart (a stale-session answer, held or not, is the
                # resend's below). A press never answered fails too: it may
                # have run before the restart, so it is not sent again
                # (owner ruling 23, 2026-12-19).
                for counter in list(self.outstanding):
                    if counter in self.stale:
                        continue
                    old = self.results.get(counter)
                    if old is None or old[0] not in TERMINAL:
                        self.results[counter] = (FAILED, R_RESTART)
                    self.outstanding.pop(counter)
            if sid != self.session_id:
                self.confirmed = False      # a candidate until a tagged answer
            self.session_id = sid
            for counter in list(self.stale):
                if counter in self.held:
                    continue
                o = self.outstanding.get(counter)
                if o is None or o.get("sid") == sid:
                    # The id has not changed: the untagged refusal was not
                    # about this command (or was forged). It stays
                    # outstanding, as the C controller.
                    self.stale.remove(counter)
                    continue
                # Page 48 is untagged: the resend waits for a tagged answer
                # under the new id (owner ruling 2026-12-19). Request Control
                # alone goes at once: it runs twice harmlessly, the new
                # session refuses everything else until it, and its tagged
                # answer is the confirmation.
                self.held.append(counter)
                if o.get("body", b"\xff")[0] == OP_REQUEST_CONTROL:
                    self._release(counter)
            if self.confirmed:
                self._release_held()
            return None
        if page[0] != PAGE_STATUS:
            return None
        f = decode_page(0, page)
        if len(packets) == 1:
            if f["state"] == REJECTED and f["reason"] == R_STALE_SESSION and \
                    f["slot"] == self.slot:
                # Untagged: a hint only. A command the component answered
                # (tagged) took its counter, so the refusal is not about it;
                # nor about a page 35 frame, which has no session byte to
                # refuse (14.4).
                for counter, o in self.outstanding.items():
                    if counter & 0xFFFF == f["procedure"] and \
                            not o.get("ri") and \
                            counter not in self.results and \
                            counter not in self.stale:
                        self.stale.append(counter)
            elif f["state"] in TERMINAL and f["slot"] == self.slot:
                # Untagged: when to ask, never a result. Its own tagged
                # answer may be lost for good (ask()).
                for counter, o in self.outstanding.items():
                    if counter & 0xFFFF == f["procedure"] and \
                            self._askable(counter, o):
                        o["ask"] = True
            return None
        for counter in list(self.outstanding) + list(self.results):
            if counter & 0xFFFF != f["procedure"]:
                continue
            if verify_tagged_page(self.k_sess(), self.device_type, self.devnum,
                                  self.session_id, self.slot, counter,
                                  page + packets[1]):
                # Tagged under this session's key: the session is the
                # component's own, and this command was heard under its
                # counter (a refusal naming it was not about it).
                if counter in self.stale:
                    self.stale.remove(counter)
                if counter in self.held:
                    self.held.remove(counter)
                old = self.results.get(counter)
                if old is not None and old[0] in TERMINAL and \
                        f["state"] not in TERMINAL:
                    self._confirm()
                    return None
                self.results[counter] = (f["state"], f["reason"])
                self._confirm()
                return counter
        return None

    def _askable(self, counter, o):
        """Still the component's to answer: a page 32 command sent in the
        current session, not held or stale, no terminal tagged answer."""
        old = self.results.get(counter)
        return not o.get("ri") and "body" in o and \
            counter not in self.held and counter not in self.stale and \
            self.session_id is not None and o.get("sid") == self.session_id \
            and not (old is not None and old[0] in TERMINAL)

    def ask(self):
        """The next lost tagged answer asked for again: (counter, burst),
        delivered to a bound component, or None when no ask is due. The
        oldest marked command goes first; one past its ASKS asks, or no
        longer askable, is unmarked."""
        best = None
        now = self.clock.now
        for counter in sorted(self.outstanding):
            o = self.outstanding[counter]
            if not o.get("ask"):
                continue
            if not self._askable(counter, o) or o.get("asks", 0) >= self.ASKS:
                o["ask"] = False
                continue
            if o.get("asks", 0) and now - o["ask_ms"] < self.ASK_GAP_MS:
                continue
            if best is None:
                best = counter
        if best is None:
            return None
        o = self.outstanding[best]
        o["ask"] = False
        o["asks"] = o.get("asks", 0) + 1
        o["ask_ms"] = now
        # the true age, saturating at 2.52 s: a component that never took
        # the counter refuses it as too old instead of running it late
        burst = encode_command_burst(self.k_sess(), self.device_type, self.devnum,
                                     self.session_id, self.slot,
                                     o["max_age_code"], best,
                                     age_so_far_byte(now - o["t0"]), o["body"])
        if self.component is not None:
            self.component.radiant_receive(burst)
        return best, burst

    def _confirm(self):
        """A verified tagged answer under the current id: the candidate is
        the component's session, and what was held goes."""
        if not self.confirmed:
            self.confirmed = True
            self._release_held()

    def _release_held(self):
        """The held commands, in the order they were sent: each resent under
        the confirmed id (refused under another id, so it never ran); or, if
        that is the id it was sent under, asked again under its own counter,
        which is idempotent (the component answers a counter it has seen
        with its result). That one is never resent under a new counter
        (owner ruling 23, 2026-12-19): the refusal that held it was not the
        component's, so it may have run with its answer lost; one that never
        reached the component, which has since taken a higher counter, is
        dropped there and ends unanswered."""
        for counter in sorted(self.held):
            self._release(counter)

    def _release(self, counter):
        """One held command released (see _release_held)."""
        if counter in self.held:
            self.held.remove(counter)
        if counter in self.stale:
            self.stale.remove(counter)
        o = self.outstanding.get(counter)
        if o is None:
            return
        if o.get("sid") == self.session_id:
            # asked again under its own counter (its retransmissions were
            # withheld while held): answered from the component's result
            self.retransmit(counter)
            return
        self.outstanding.pop(counter)
        self._resend(counter, o)

    def send(self, fields, max_age_ms=None):
        """Send to the bound component now; returns the counter."""
        code = 0 if max_age_ms is None else max_age_code(max_age_ms)
        counter = self.counter
        burst = self.command(fields, code)
        if self.component is not None:
            self.component.radiant_receive(burst)
            self.pump()
        return counter

    def _resend(self, old_counter, o):
        """Resend a command answered *rejected: stale session* under the
        new id (section 6): the original age and maximum age go with it
        (14.1), and one past its maximum, or past 2.52 s, is not sent. The
        refusal says it never ran (owner ruling 23)."""
        age_ms = self.clock.now - o["t0"]
        code = o["max_age_code"]
        if code and age_ms > max_age_ms(code, 0.0) or \
                age_so_far_byte(age_ms) >= MAX_AGE_SO_FAR:
            self.results[old_counter] = (EXPIRED, R_NONE)
            return None
        counter = self._next_counter()
        burst = encode_command_burst(self.k_sess(), self.device_type, self.devnum,
                                     self.session_id, self.slot, code, counter,
                                     age_so_far_byte(age_ms), o["body"])
        self.outstanding[counter] = dict(o, sid=self.session_id, ask=False,
                                         asks=0)
        if self.component is not None:
            self.component.radiant_receive(burst)
            self.pump()
        return counter

    def pump(self, messages=8):
        """Hear the component's next messages (in-process use)."""
        for _ in range(messages):
            if not (self.component.tagged_q or self.component.status_q or
                    self.component.wake48):
                break
            self.hear(self.component.radiant_message())

    def result(self, counter):
        if self.component is not None:
            self.pump()
        return self.results.get(counter)


class BleController:
    """A BLE controller bound to a component in-process: connects, writes
    the Control Point, and reads its own indications and Status. Its
    request sequence carries on across reconnects in one session of the
    component (the component keeps the slot's sequences, actuator 6)."""

    def __init__(self, component, address, bonded=True):
        self.component = component
        self.address = address
        self.conn = component.ble_connect(address, bonded=bonded,
                                          encrypted=bonded, level=2)
        self.seq = self._seqs().get(self._seq_key(), 0)
        self.seen = 0
        self.handles = {}
        self.last = {}

    def _seqs(self):
        """The last sequence per (address, session id), kept beside the
        component it was used with."""
        c = self.component
        if not hasattr(c, "_ble_ctl_seqs"):
            c._ble_ctl_seqs = {}
        return c._ble_ctl_seqs

    def _seq_key(self):
        return (self.address, self.component.session_id)

    def pair(self, level=2):
        return self.component.ble_pair(self.conn, level=level)

    def write(self, fields):
        kind = self.component.kind
        if fields["opcode"] in self.component.relative_ops and \
                "request_sequence" not in fields:
            self.seq = (self.seq + 1) & 0xFF
            self._seqs()[self._seq_key()] = self.seq
            fields = dict(fields, request_sequence=self.seq)
        return self.component.ble_write(self.conn, CHAR_CONTROL_POINT,
                                        encode_control_point(kind, fields))

    def send(self, fields, max_age_ms=None):
        opcode = fields["opcode"]
        att = self.write(fields)
        if att != ATT_OK:
            return None
        self._drain()
        return opcode

    def _drain(self):
        out = self.component.ble_out
        for tx in out[self.seen:]:
            if tx.conn != self.conn:
                continue
            if tx.char == CHAR_CONTROL_POINT:
                self.last["cp"] = decode_cp_response(self.component.kind,
                                                     tx.value)
            elif tx.char == CHAR_STATUS and tx.value[0] == ST_PROCEDURE:
                st = decode_status(tx.value)
                self.last[st["request_opcode"]] = (st["state"], st["reason"])
        self.seen = len(out)

    def result(self, opcode):
        self._drain()
        return self.last.get(opcode)


KIND_CLASSES = {
    KIND_DROPPER: Dropper, KIND_SUSPENSION: Suspension, KIND_BRAKE: Brake,
    KIND_AERO: Aero, KIND_TIRE: Tire, KIND_STRENGTH: Strength,
    KIND_GEAR_CHANGER: GearChanger, KIND_FAN: Fan,
}


def make_component(kind_name, clock=None, **config):
    """A reference component of a kind, by name ("dropper", "suspension",
    "brake", "aero", "tire", "fan", "strength", "gear_changer" or
    "shifting") or number."""
    kind = kind_name if isinstance(kind_name, int) else KIND_BY_NAME[kind_name]
    return KIND_CLASSES[kind](clock=clock or FakeClock(), **config)


