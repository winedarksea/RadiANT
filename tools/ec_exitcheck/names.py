# SPDX-License-Identifier: Apache-2.0
"""The capitalised names the traces use, resolved from the specification.

The traces name values by the reference model's constants. This exit check
may not read that model, so each name is resolved here from the spec table
it must come from; a name no spec table gives is reported. The second item
of each entry is where the value is defined.
"""

# Lifecycle states, A 7 / 15.4
STATES = {"ACCEPTED": 0, "PENDING": 1, "EXECUTING": 2, "COMPLETED": 3, "CANCELLED": 4,
          "SUPERSEDED": 5, "EXPIRED": 6, "BLOCKED": 7, "REJECTED": 8, "FAILED": 9,
          "PARTIAL": 10, "NONE": 15}
TERMINAL = {3, 4, 5, 6, 7, 8, 9, 10}

COMMON = {
    # reasons, A 15.5
    "R_NONE": (0, "A 15.5"), "R_STALE_SESSION": (1, "A 15.5"), "R_NOT_PERMITTED": (2, "A 15.5"),
    "R_OUT_OF_RANGE": (3, "A 15.5"), "R_MODE": (4, "A 15.5"), "R_OVERRIDDEN": (5, "A 15.5"),
    "R_BATTERY": (6, "A 15.5"), "R_FAULT": (7, "A 15.5"), "R_TIMEOUT": (8, "A 15.5"),
    "R_MEMBER_MISSING": (9, "A 15.5"), "R_RESTART": (10, "A 15.5"), "R_NOT_SUPPORTED": (11, "A 15.5"),
    "R_DIRECTION": (12, "A 15.5"), "R_NOT_CONFIGURED": (13, "A 15.5"),
    "R_MEASUREMENT_STALE": (14, "A 15.5"), "R_RESERVOIR_EMPTY": (15, "A 15.5"), "R_LEAK": (16, "A 15.5"),
    "R_SENSOR": (17, "A 15.5"), "R_TOO_HOT": (18, "A 15.5"), "R_WAIT_WHEEL_SPEED": (19, "A 15.5"),
    "R_WAIT_MEMBER": (20, "A 15.5"), "R_AT_LIMIT": (21, "A 15.5"), "R_PROTECTION": (22, "A 15.5"),
    "R_POSITION_UNKNOWN": (23, "A 15.5"), "R_BUSY": (24, "A 15.5"), "R_REVERSED": (25, "A 15.5"),
    "R_LOCKED": (26, "A 15.5"), "R_NOT_STATIONARY": (27, "A 15.5"), "R_CONTROLLERS_FULL": (28, "A 15.5"),
    "R_INVALID_PARAMETER": (29, "A 15.5"), "R_CONFIG_HELD": (30, "A 15.5"), "R_WAIT_CONDITION": (31, "A 15.5"),
    # completion basis, A 12.8
    "BASIS_MEASURED": (0, "A 12.8"), "BASIS_ESTIMATED": (1, "A 12.8"), "BASIS_ASSUMED": (2, "A 12.8"),
    "BASIS_ALREADY": (3, "A 12.8"),
    # common opcodes, A 15.1
    "OP_REQUEST_CONTROL": (0x00, "A 15.1"), "OP_RELEASE_CONTROL": (0x01, "A 15.1"),
    "OP_DESCRIBE": (0x02, "A 15.1"), "OP_QUERY": (0x03, "A 15.1"), "OP_KEEP_ALIVE": (0x04, "A 15.1"),
    "OP_STOP": (0x05, "A 15.1"), "OP_CANCEL": (0x06, "A 15.1"), "OP_SET_MODE": (0x07, "A 15.1"),
    "OP_INPUT": (0x08, "A 15.1"), "OP_APPLY_PRESET": (0x09, "A 15.1"), "OP_RESTORE_PREVIOUS": (0x0A, "A 15.1"),
    "OP_LOCK": (0x0B, "A 15.1"), "OP_UNLOCK": (0x0C, "A 15.1"), "OP_CLEAR_FAULT": (0x0D, "A 15.1"),
    "OP_CALIBRATE": (0x0E, "A 15.1"), "OP_RESET_COUNTERS": (0x0F, "A 15.1"),
    "OP_GET_DESCRIPTOR": (0x20, "A 15.1"), "OP_GET_PARAMETER": (0x21, "A 15.1"),
    "OP_SET_PARAMETER": (0x22, "A 15.1"), "OP_ADD_CONTROLLER": (0x23, "A 15.1"),
    "OP_REMOVE_CONTROLLER": (0x24, "A 15.1"), "OP_SET_ROLE": (0x25, "A 15.1"),
    "OP_OPEN_WINDOW": (0x26, "A 15.1"), "OP_TEACH": (0x27, "A 15.1"), "OP_MOVE_TO": (0x28, "A 15.1"),
    "OP_SET_POSITION": (0x29, "A 15.1"), "OP_STEP": (0x2A, "A 15.1"), "OP_TOGGLE": (0x2B, "A 15.1"),
    "OP_HOLD": (0x2C, "A 15.1"),
    # kind opcodes (kind-local, A 15.1 second table)
    "OP_DROPPER_RELEASE": (0x10, "A 24.3"), "OP_BRAKE_SET_ABS_MODE": (0x10, "FC 3.12"),
    "OP_TIRE_SET_PRESSURE": (0x10, "FC 5.14"), "OP_FAN_SET_OSCILLATION": (0x10, "FC 12.15"),
    "OP_GC_SHIFT": (0x10, "SH 5.4"), "OP_GC_SET_GEAR": (0x11, "SH 5.4"), "OP_GC_TOGGLE": (0x12, "SH 5.4"),
    "OP_GC_RECOVER": (0x13, "SH 5.4"), "OP_GC_TRIM": (0x14, "SH 5.4"),
    # Control Point result codes, A 15.3
    "CP_SUCCESS": (1, "A 15.3"), "CP_NOT_SUPPORTED": (2, "A 15.3"), "CP_INVALID_PARAMETER": (3, "A 15.3"),
    "CP_OPERATION_FAILED": (4, "A 15.3"), "CP_NOT_PERMITTED": (5, "A 15.3"),
    # Status record codes, A 23.4
    "ST_PROCEDURE": (1, "A 23.4"), "ST_FAULTS": (2, "A 23.4"), "ST_SESSIONS": (3, "A 23.4"),
    "ST_MODE": (4, "A 23.4"), "ST_REVISIONS": (5, "A 23.4"),
    # common events, A 17
    "EV_TRANSFER_END": (0, "A 17"), "EV_PROCEDURE_ENDED": (1, "A 17"), "EV_AUTOMATIC_CHANGE": (2, "A 17"),
    "EV_FAULT_RAISED": (3, "A 17"), "EV_FAULT_CLEARED": (4, "A 17"), "EV_MODE_CHANGED": (5, "A 17"),
    "EV_CONTROLLER_ADDED": (6, "A 17"), "EV_CONTROLLER_REMOVED": (7, "A 17"),
    "EV_PAIRING_REFUSED": (8, "A 17"), "EV_CALIBRATION": (9, "A 17"), "EV_LOCK_CHANGED": (10, "A 17"),
    "EV_FALLBACK": (11, "A 17"), "EV_OVERRIDE_STARTED": (12, "A 17"), "EV_OVERRIDE_ENDED": (13, "A 17"),
    "EV_INPUT_MAP_CHANGED": (14, "A 17"), "EV_SESSION_STARTED": (15, "A 17"),
    # kind events
    "EV_RELEASE_ENDED": (16, "A 24.4"), "EV_BRAKE_SUMMARY": (16, "FC 3.12"), "EV_ABS_EPISODE": (17, "FC 3.12"),
    "EV_GC_NO_ACTION": (16, "SH 5.4"), "EV_GC_BUSY": (17, "SH 5.4"), "EV_GC_PROTECTION": (18, "SH 5.4"),
    # modes, A 12.7; the tire's maintain is mode 1 (FC 5.14)
    "MODE_MANUAL": (0, "A 12.7"), "MODE_AUTOMATIC": (1, "A 12.7"), "MODE_TRANSPORT": (2, "A 12.7"),
    "MODE_SERVICE": (3, "A 12.7"), "MODE_DEGRADED": (4, "A 12.7"), "MODE_SETUP": (5, "A 12.7"),
    "MODE_STORAGE": (6, "A 12.7"), "TIRE_MAINTAIN": (1, "FC 5.14"),
    # decision reasons, A 12.7
    "DR_OTHER": (0, "A 12.7"), "DR_SPEED": (5, "A 12.7"), "DR_INPUT_LOST": (12, "A 12.7"),
    "DR_BATTERY": (13, "A 12.7"), "DR_FAULT": (14, "A 12.7"), "DR_LOCK": (15, "A 12.7"),
    # roles, A 15.6
    "ROLE_RIDER_REMOTE": (0, "A 15.6"), "ROLE_COORDINATOR": (1, "A 15.6"), "ROLE_HEAD_UNIT": (2, "A 15.6"),
    "ROLE_CONFIG_APP": (3, "A 15.6"), "ROLE_SERVICE_TOOL": (4, "A 15.6"), "ROLE_OBSERVER": (5, "A 15.6"),
    # windows, A 15.1 opcode 0x26 / page 52 byte 6
    "WINDOW_REMOTE": (1, "A 15.1 0x26"), "WINDOW_APP": (2, "A 15.1 0x26"),
    # communication-loss behaviour, A 18.2
    "COMM_HOLD": (0, "A 18.2"), "COMM_SAFE_AFTER_T": (1, "A 18.2"), "COMM_END_MOMENTARY": (2, "A 18.2"),
    # kinds, A 12.1
    "KIND_DROPPER": (1, "A 12.1"), "KIND_SUSPENSION": (2, "A 12.1"), "KIND_BRAKE": (3, "A 12.1"),
    "KIND_AERO": (4, "A 12.1"), "KIND_TIRE": (5, "A 12.1"), "KIND_STRENGTH": (6, "A 12.1"),
    "KIND_GEAR_CHANGER": (7, "A 12.1"), "KIND_FAN": (8, "A 12.1"),
    # dropper release kinds, A 24.3
    "REL_LATCHED": (0, "A 24.3"), "REL_MOMENTARY": (1, "A 24.3"), "REL_TIMED": (2, "A 24.3"),
    "REL_TARGETED": (3, "A 24.3"), "REL_CONDITIONAL": (4, "A 24.3"),
    # suspension semantic ids, A 25.1 declaration 18
    "SEM_OPEN": (0, "A 25.1"), "SEM_SUPPORT": (1, "A 25.1"), "SEM_FIRM": (2, "A 25.1"), "SEM_LOCK": (3, "A 25.1"),
    # aero lock states, FC 4.5 / 4.8
    "LOCK_UNLOCKED": (0, "FC 4.5"), "LOCK_REQUESTED": (1, "FC 4.5"), "LOCK_MOVING": (2, "FC 4.5"),
    "LOCK_VERIFIED": (3, "FC 4.5"), "LOCK_NOT_VERIFIED": (4, "FC 4.5"), "LOCK_FAILED": (5, "FC 4.5"),
    # INPUT actions, A 15.1 / 16.2
    "ACT_RELEASED": (0, "A 16.2"), "ACT_PRESSED": (1, "A 16.2"), "ACT_HELD": (2, "A 16.2"),
    # function ids, A 16.1 / SH 3.4
    "FN_UNASSIGNED": (0x00, "A 16.1"), "FN_PRIMARY": (0x09, "A 16.1"), "FN_INCREASE": (0x0A, "A 16.1"),
    "FN_DECREASE": (0x0B, "A 16.1"), "FN_HARDER": (0x10, "SH 3.4"), "FN_EASIER": (0x11, "SH 3.4"),
    "FN_FRONT_HARDER": (0x12, "SH 3.4"), "FN_FRONT_EASIER": (0x13, "SH 3.4"),
    "FN_FRONT_TOGGLE": (0x14, "SH 3.4"), "FN_ADJUST": (0x15, "SH 3.4"),
    # gear changer type, SH 5.3 declaration 16
    "GC_OTHER": (0, "SH 5.3"), "GC_REAR": (1, "SH 5.3"), "GC_FRONT": (2, "SH 5.3"), "GC_HUB": (3, "SH 5.3"),
    # strength set end reasons, ST 3.4
    "SET_END_REST_TIMEOUT": (0, "ST 3.4"), "SET_END_CONTROLLER": (1, "ST 3.4"), "SET_END_LOCAL": (9, "ST 3.4"),
}


class Unresolved(Exception):
    pass


def resolve(v, unresolved=None):
    """Resolve a trace value: a name in capitals becomes its spec value."""
    if isinstance(v, str) and v in STATES:
        return STATES[v]
    if isinstance(v, str) and v in COMMON:
        return COMMON[v][0]
    if isinstance(v, str) and v.isupper() and "_" in v:
        if unresolved is not None:
            unresolved.add(v)
        raise Unresolved(v)
    return v
