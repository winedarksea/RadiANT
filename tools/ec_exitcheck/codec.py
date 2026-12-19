# SPDX-License-Identifier: Apache-2.0
"""Pages and GATT values of the Equipment Component Service, from the specs.

Every structure is a table of fields, so one table both decodes and encodes.
Sources (section numbers in the comments):
  A  = docs/radiant-actuator.md
  FC = docs/radiant-future-components.md
  ST = docs/radiant-strength.md
  SH = docs/radiant-shifting.md
Field names follow the names the vector files use where they exist, so the
comparison needs no renaming table; where a trace uses another name for the
same field, ALIASES maps it.
"""

from __future__ import annotations


class Byte:
    def __init__(self, name, off, n=1, signed=False):
        self.name, self.off, self.n, self.signed = name, off, n, signed

    def get(self, b):
        return int.from_bytes(b[self.off:self.off + self.n], "little", signed=self.signed)

    def put(self, buf, v):
        if self.signed and v < 0:
            v += 1 << (8 * self.n)
        if not 0 <= v < (1 << (8 * self.n)):
            raise ValueError(f"{self.name}={v} does not fit {self.n} bytes")
        buf[self.off:self.off + self.n] = v.to_bytes(self.n, "little")


class Bits:
    def __init__(self, name, off, lo, n, signed=False):
        self.name, self.off, self.lo, self.n, self.signed = name, off, lo, n, signed

    def get(self, b):
        return (b[self.off] >> self.lo) & ((1 << self.n) - 1)

    def put(self, buf, v):
        if not 0 <= v < (1 << self.n):
            raise ValueError(f"{self.name}={v} does not fit {self.n} bits")
        buf[self.off] = (buf[self.off] & ~(((1 << self.n) - 1) << self.lo)) | (v << self.lo)


class Raw:
    """Bytes as hex (a data field whose length is the rest)."""

    def __init__(self, name, off, n):
        self.name, self.off, self.n = name, off, n

    def get(self, b):
        return bytes(b[self.off:self.off + self.n]).hex().upper()

    def put(self, buf, v):
        d = bytes.fromhex(v)
        buf[self.off:self.off + len(d)] = d


class Struct:
    """A fixed-length structure. `fixed` maps byte offsets to constants."""

    def __init__(self, length, fields, fixed=None, fill=0xFF):
        self.length, self.fields, self.fixed, self.fill = length, fields, fixed or {}, fill

    def decode(self, b):
        b = bytes(b)
        if len(b) < self.length:
            raise ValueError(f"short: {len(b)} < {self.length}")
        return {f.name: f.get(b) for f in self.fields}

    def encode(self, values):
        buf = bytearray([self.fill] * self.length)
        for f in self.fields:
            if isinstance(f, Bits):
                buf[f.off] = 0  # reserved bits are sent as 0 (A "Frozen bytes v1")
        for off, v in self.fixed.items():
            buf[off] = v
        for f in self.fields:
            if f.name not in values:
                raise KeyError(f.name)
            f.put(buf, values[f.name])
        return bytes(buf)

    def names(self):
        return [f.name for f in self.fields]


def page(num, fields, length=8):
    return Struct(length, fields, fixed={0: num})


# --- quantity dictionary (A 12.6, ST 4.3, SH 5.2) --------------------------
SIGNED_QUANTITIES = {3, 4, 6, 7, 10, 11, 12, 13, 17, 18, 19, 25}


def record_struct(page_no, value_signed):
    return page(page_no, [
        Byte("quantity", 1), Byte("value", 2, 2, value_signed),
        Bits("validity", 4, 0, 2), Bits("source", 4, 2, 2), Bits("calibration", 4, 4, 2),
        Bits("used", 4, 6, 1), Bits("triggered", 4, 7, 1),
        Byte("age", 5, 2), Bits("seq", 7, 0, 4)])


def decode_record_page(b):
    sig = b[1] in SIGNED_QUANTITIES
    return record_struct(b[0], sig).decode(b)


# --- common pages ------------------------------------------------------------
P33 = page(33, [Bits("state", 1, 0, 4), Bits("slot", 1, 4, 4), Byte("procedure", 2, 2),
                Byte("reason", 4), Byte("progress", 5), Byte("remaining", 6),
                Bits("seq", 7, 0, 4), Bits("reason_class", 7, 4, 4)])
P34 = page(34, [Byte("event", 1, 2), Byte("code", 3), Raw("data", 4, 4)])
P48 = page(48, [Byte("kind", 1), Byte("session_id", 2, 4), Byte("config_rev", 6), Byte("state_rev", 7)])
P49 = {
    0: page(49, [Byte("subpage", 1), Byte("features", 2, 4), Byte("profile_version", 6), Byte("table_size", 7)]),
    1: page(49, [Byte("subpage", 1), Bits("pairing_policy", 2, 0, 2), Bits("button_window", 2, 2, 1),
                 Bits("app_route", 2, 3, 1), Bits("ble_level4", 2, 4, 1), Bits("has_ble", 2, 5, 1),
                 Bits("has_radiant", 2, 6, 1), Bits("x_auth", 2, 7, 1), Byte("open_role", 3),
                 Bits("latency_radiant", 4, 0, 4), Bits("latency_ble", 4, 4, 4),
                 Byte("comm_loss", 5), Byte("t_s", 6, 2)]),
    2: page(49, [Byte("subpage", 1), Byte("set_00", 2, 2), Byte("set_10", 4, 2), Byte("set_20", 6, 2)]),
    3: page(49, [Byte("subpage", 1), Byte("generation", 2), Byte("key_epoch", 3, 2),
                 Byte("message_index", 5, 3)]),
}
P50_FORM = page(50, [Byte("parameter", 1), Byte("subpage", 2), Byte("type", 3),
                     Bits("writable", 4, 0, 1), Bits("list", 4, 1, 1), Bits("stationary", 4, 2, 1),
                     Bits("persists", 4, 3, 1), Bits("set_class", 4, 4, 3),
                     Byte("unit", 5), Byte("list_length", 6), Byte("value_length", 7)])
P52_SUMMARY = page(52, [Byte("row", 1), Byte("activity", 2), Byte("used", 3), Byte("total", 4),
                        Byte("authority", 5), Byte("window", 6)])
P52_SLOT = page(52, [Byte("row", 1), Bits("role", 2, 0, 4), Bits("transport", 2, 4, 1),
                     Bits("session_active", 2, 5, 1), Bits("description_held", 2, 6, 1),
                     Byte("key_id_lo", 3, 2), Byte("battery", 5), Byte("battery_status", 6),
                     Byte("description_rev", 7)])
P53_FAULT = page(53, [Bits("record_type", 1, 4, 4), Bits("index", 2, 0, 4), Bits("count", 2, 4, 4),
                      Byte("severity", 3), Byte("part", 4), Byte("failure", 5), Byte("maker_code", 6)])
P53_TAGS = page(53, [Bits("record_type", 1, 4, 4), Byte("slot", 2), Byte("failed", 3, 3),
                     Byte("rate_capped", 6)])
P70_REQ = page(70, [Byte("serial", 1, 2), Byte("descriptor_1", 3), Byte("descriptor_2", 4),
                    Bits("times", 5, 0, 7), Bits("acknowledged", 5, 7, 1), Byte("page", 6),
                    Byte("command_type", 7)])
P70_RACP = page(70, [Byte("operand", 1, 2), Byte("racp_opcode", 3), Byte("operator", 4),
                     Bits("times", 5, 0, 7), Bits("acknowledged", 5, 7, 1), Byte("filter_type", 6),
                     Byte("command_type", 7)])

# Page 57: common ids (FC 2.12, A 21)
DECL_COMMON = {
    1: [Byte("scheme", 2), Byte("position", 3)],
    2: [Bits("own_wheel", 2, 0, 1), Bits("own_imu", 2, 1, 1), Bits("bound_speed", 2, 2, 1),
        Bits("confirmation", 2, 3, 1), Byte("confirm_hold_s", 3, 2)],
    3: [Byte("index", 2), Byte("count", 3), Byte("q0", 4), Byte("q1", 5), Byte("q2", 6), Byte("q3", 7)],
    4: [Byte("source", 2), Bits("page82", 3, 0, 1)],
}
WAKE_17 = [Byte("wake_sources", 2), Byte("awake_10s", 3), Byte("keepalive_10ms", 4),
           Byte("max_waiting", 5), Byte("standby_5ms", 6)]  # SH 5.3 decl 17

DECL_KIND = {
    1: {16: [Byte("type", 2), Byte("default_release", 3), Byte("travel", 4, 2), Byte("max_release", 6, 2)],
        17: WAKE_17},
    2: {16: [Byte("type", 2), Byte("settings", 3), Bits("power_loss", 4, 0, 2), Bits("fallback_hold", 4, 2, 1),
             Byte("fallback_setting", 5), Byte("total_travel", 6, 2)],
        17: WAKE_17,
        18: [Byte("index", 2), Byte("count", 3), Byte("semantic", 4), Byte("rank", 5)]},
    3: {16: [Byte("demand_source", 2), Byte("engagement_source", 3), Byte("effort_source", 4),
             Byte("refresh_10ms", 5)],
        17: [Byte("quantity", 2), Byte("full_scale", 3, 2)]},
    4: {16: [Byte("type", 2), Bits("feedback", 3, 0, 2), Bits("power_loss", 3, 2, 2), Bits("discrete", 3, 4, 1),
             Bits("fallback_hold", 3, 5, 1), Bits("lock_where_it_is", 3, 6, 1), Bits("home_lowest", 3, 7, 1),
             Byte("resolution_or_count", 4), Byte("fallback_position", 5), Byte("lock_position", 6)],
        17: [Byte("rises", 2), Byte("falls", 3)],
        18: [Byte("home_to_full_ms", 2, 2), Byte("full_to_home_ms", 4, 2)],
        19: [Byte("index", 2), Byte("count", 3), Byte("position", 4), Byte("semantic", 5)],
        20: [Byte("triggers", 2)]},
    5: {16: [Byte("inflation_source", 2), Byte("deflation_method", 3), Bits("valves_closed", 4, 0, 1),
             Bits("static_only", 4, 1, 1), Byte("min_wheel_speed", 5), Byte("settle_ms", 6, 2)],
        17: [Byte("inflate_rate", 2, 2), Byte("deflate_rate", 4, 2), Byte("inflate_per_km", 6, 2)],
        18: [Byte("accuracy_fixed", 2, 2), Byte("accuracy_scaled", 4), Byte("resolution", 5),
             Byte("min_tolerance", 6, 2)],
        19: [Byte("floor", 2, 2), Byte("ceiling", 4, 2)]},
    6: {16: [Byte("method", 2), Byte("mount", 3), Byte("axis", 4), Byte("power_basis", 5)],
        17: [Byte("sample_rate_hz", 2, 2), Byte("velocity_accuracy", 4, 2)],
        18: [Byte("max_load", 2, 2), Byte("max_force", 4, 2)],
        19: [Byte("display_unit", 2)],
        20: [Byte("reference", 2)],
        21: [Byte("start_threshold", 2, 2), Byte("pause_ms", 4, 2), Byte("partial_rom_pct", 6)],
        22: [Byte("basis", 2), Byte("where", 3), Byte("source", 4)],
        23: [Byte("max_rate", 2), Byte("stored_sets", 4, 2), Byte("stored_attempts", 6, 2)]},
    7: {16: [Byte("type", 2), Byte("capabilities", 3), Byte("max_gears", 4), Byte("max_per_command", 5),
             Byte("shift_time_ms", 6, 2)],
        17: WAKE_17,
        18: [Byte("gear", 2), Byte("entries", 3), Byte("value_kind", 4), Byte("value", 5, 2)],
        19: [Byte("steps", 2), Byte("step_size", 3, 2)]},
    8: {16: [Bits("feedback", 2, 0, 2), Bits("stepped", 2, 4, 1), Byte("steps", 3), Byte("lowest", 4)],
        17: [Byte("stop_to_full_ms", 2, 2), Byte("full_to_stop_ms", 4, 2)]},
}


def decl_struct(kind, did):
    if did in DECL_COMMON:
        f = DECL_COMMON[did]
    else:
        f = DECL_KIND.get(kind, {}).get(did)
        if f is None:
            return None
    return page(57, [Byte("id", 1)] + f)


# --- the kinds' state pages ----------------------------------------------------
KIND_PAGES = {
    # A 24.2
    1: {1: page(1, [Bits("seq", 1, 0, 4), Bits("mode", 1, 4, 4), Byte("position", 2), Byte("requested", 3),
                    Bits("release", 4, 0, 3), Bits("moving", 4, 3, 1), Bits("fault", 4, 4, 1),
                    Bits("override", 4, 5, 1), Bits("request_present", 4, 6, 1), Bits("locked", 4, 7, 1),
                    Bits("last_state", 5, 0, 4), Bits("last_slot", 5, 4, 4),
                    Bits("basis", 6, 0, 2), Bits("at_fallback", 6, 2, 1), Byte("xauth", 7)]),
        2: page(2, [Bits("seq", 1, 0, 4), Byte("height", 2, 2), Byte("travel", 4, 2), Byte("release_count", 6),
                    Byte("decision_reason", 7)]),
        3: "record"},
    # A 25.2
    2: {1: page(1, [Bits("seq", 1, 0, 4), Bits("mode", 1, 4, 4), Byte("setting", 2), Byte("requested", 3),
                    Bits("basis", 4, 0, 2), Bits("changing", 4, 2, 1), Bits("fault", 4, 3, 1),
                    Bits("override", 4, 4, 1), Bits("at_fallback", 4, 5, 1), Bits("request_present", 4, 6, 1),
                    Bits("locked", 4, 7, 1), Bits("last_state", 5, 0, 4), Bits("last_slot", 5, 4, 4),
                    Byte("decision_reason", 6), Byte("xauth", 7)]),
        2: page(2, [Bits("seq", 1, 0, 4), Byte("travel_pct", 2), Byte("travel", 3, 2), Byte("total", 5, 2)]),
        3: "record"},
    # FC 3.6
    3: {1: page(1, [Bits("seq", 1, 0, 4), Bits("demand", 1, 4, 2), Bits("engagement", 1, 6, 2), Byte("count", 2, 2),
                    Byte("change_age", 4), Byte("effort", 5), Bits("abs", 6, 0, 3), Bits("fault", 6, 3, 1),
                    Bits("calibration_needed", 6, 4, 1), Byte("xauth", 7)]),
        2: page(2, [Bits("seq", 1, 0, 4), Bits("category", 1, 4, 4), Byte("abs_mode", 2), Byte("episodes", 3, 2),
                    Byte("cycles", 5, 2), Byte("wheel_lift", 7)]),
        3: page(3, [Byte("application", 1, 2), Byte("start", 3, 3), Byte("duration", 6, 2)]),
        4: page(4, [Byte("application_lo", 1), Byte("peak_effort", 2), Byte("abs_episodes", 3),
                    Byte("entry_speed", 4, 2), Byte("exit_speed", 6, 2)]),
        5: page(5, [Byte("application_lo", 1), Byte("distance", 2, 2), Byte("work", 4, 2)]),
        6: "record"},
    # FC 4.8
    4: {1: page(1, [Bits("seq", 1, 0, 4), Bits("mode", 1, 4, 4), Byte("requested", 2), Byte("position", 3),
                    Bits("basis", 4, 0, 2), Bits("moving", 4, 2, 1), Bits("fault", 4, 3, 1),
                    Bits("override", 4, 4, 1), Bits("at_fallback", 4, 5, 1), Bits("request_present", 4, 6, 1),
                    Bits("lock", 5, 0, 3), Bits("last_state", 5, 3, 4), Byte("decision_reason", 6),
                    Byte("xauth", 7)]),
        2: "record"},
    # FC 5.10
    5: {1: page(1, [Bits("seq", 1, 0, 4), Bits("activity", 1, 4, 4), Byte("pressure", 2, 2), Byte("target", 4, 2),
                    Bits("validity", 6, 0, 2), Bits("target_set", 6, 2, 1), Bits("fault", 6, 3, 1),
                    Bits("locked", 6, 4, 1), Bits("mode", 6, 5, 3), Byte("xauth", 7)]),
        2: page(2, [Bits("seq", 1, 0, 4), Bits("source", 1, 4, 4), Byte("verified", 2, 2), Byte("verified_age", 4),
                    Bits("last_state", 5, 0, 4), Bits("last_slot", 5, 4, 4), Bits("limits_set", 6, 0, 1),
                    Byte("measurement_age", 7)]),
        3: page(3, [Bits("seq", 1, 0, 4), Byte("floor", 2, 2), Byte("ceiling", 4, 2), Byte("tolerance", 6, 2)]),
        4: page(4, [Bits("seq", 1, 0, 4), Byte("level", 2), Byte("reservoir_pressure", 3, 2), Byte("cartridges", 5),
                    Byte("capacity", 6, 2)]),
        5: page(5, [Bits("seq", 1, 0, 4), Byte("temperature", 2, 2, True), Byte("rate", 4, 2, True),
                    Byte("leak_rate", 6, 2, True)]),
        6: "record"},
    # ST 4.2
    6: {1: page(1, [Bits("seq", 1, 0, 4), Bits("phase", 1, 4, 4), Byte("last_attempt_lo", 2), Byte("set_lo", 3),
                    Byte("reps", 4), Bits("set_in_progress", 5, 0, 1), Bits("load_engaged", 5, 1, 1),
                    Bits("fault", 5, 2, 1), Bits("calibrating", 5, 3, 1), Bits("last_not_counted", 5, 4, 1),
                    Bits("attempt_finalized", 5, 5, 1), Bits("set_started", 5, 6, 1), Byte("velocity_loss", 6),
                    Byte("xauth", 7)]),
        2: page(2, [Byte("attempt_id", 1, 2), Byte("set_id", 3, 2), Bits("partial", 5, 0, 1), Bits("assisted", 5, 1, 1),
                    Bits("failed", 5, 2, 1), Bits("not_counted", 5, 3, 1), Bits("side", 5, 4, 2),
                    Bits("stored", 5, 6, 1), Bits("hold", 5, 7, 1), Byte("mcv", 6, 2)]),
        3: page(3, [Byte("attempt_lo", 1), Byte("peak_velocity", 2, 2), Byte("rom", 4, 2), Byte("mpv", 6, 2)]),
        4: page(4, [Byte("attempt_lo", 1), Byte("concentric_ms", 2, 2), Byte("eccentric_ms", 4, 2),
                    Byte("isometric_10ms", 6, 2)]),
        5: page(5, [Byte("attempt_lo", 1), Byte("mean_power", 2, 2), Byte("peak_power", 4, 2), Byte("peak_force", 6, 2)]),
        6: page(6, [Byte("attempt_lo", 1), Byte("load_concentric", 2, 2), Byte("load_left", 4, 2),
                    Byte("load_eccentric", 6, 2)]),
        7: page(7, [Byte("attempt_lo", 1), Byte("time_to_peak_ms", 2, 2), Byte("mean_eccentric_velocity", 4, 2),
                    Byte("balance", 6)]),
        8: "record",
        9: page(9, [Byte("set_id", 1, 2), Byte("first_attempt_id", 3, 2), Byte("attempts", 5), Byte("reps", 6),
                    Byte("end_reason", 7)]),
        10: page(10, [Byte("set_lo", 1), Byte("start_age_100ms", 2, 3), Byte("duration_ms", 5, 3)]),
        11: page(11, [Byte("set_lo", 1), Byte("rest_s", 2, 2), Byte("set_flags", 4), Byte("velocity_loss", 5),
                      Byte("set_index", 6)]),
        12: page(12, [Byte("set_lo", 1), Byte("category", 2, 2), Byte("subtype", 4, 2), Byte("load", 6, 2)]),
        13: page(13, [Byte("set_lo", 1), Byte("fastest_mcv", 2, 2), Byte("mean_mcv", 4, 2), Byte("fastest_attempt_lo", 6)]),
        15: page(15, [Byte("attempt_lo", 1), Byte("mean_eccentric_power", 2, 2), Byte("peak_eccentric_power", 4, 2),
                      Byte("mean_force", 6, 2)])},
    # SH 5.2
    7: {1: page(1, [Bits("seq", 1, 0, 4), Bits("mode", 1, 4, 4), Byte("gear", 2), Byte("requested_gear", 3),
                    Byte("gear_count", 4), Bits("basis", 5, 0, 2), Bits("moving", 5, 2, 1), Bits("fault", 5, 3, 1),
                    Bits("rider_override", 5, 4, 1), Bits("request_present", 5, 5, 1), Bits("hold_active", 5, 6, 1),
                    Bits("shift_count", 6, 0, 4), Bits("last_procedure", 6, 4, 4), Byte("xauth", 7)]),
        2: page(2, [Bits("seq", 1, 0, 4), Bits("automatic_seen", 1, 4, 1), Byte("trim", 2, 1, True),
                    Byte("refused_easier", 3), Byte("refused_harder", 4), Byte("failed", 5),
                    Byte("decision_reason", 6), Bits("source", 7, 0, 4)]),
        3: "record"},
    # FC 12.8
    8: {1: page(1, [Bits("seq", 1, 0, 4), Bits("mode", 1, 4, 4), Byte("requested", 2), Byte("speed", 3),
                    Bits("basis", 4, 0, 2), Bits("changing", 4, 2, 1), Bits("fault", 4, 3, 1),
                    Bits("override", 4, 4, 1), Bits("at_fallback", 4, 5, 1), Bits("request_present", 4, 6, 1),
                    Bits("oscillating", 4, 7, 1), Bits("last_state", 5, 0, 4), Byte("decision_reason", 6),
                    Byte("xauth", 7)]),
        2: "record"},
}

# Names that the traces (not the vectors) use for the same fields.
ALIASES = {
    "age_ms": "age", "used_now": "used", "triggered_last": "triggered",
    "last_proc": "last_state",
}


def decode_page(kind, b):
    """Decode one RadiANT page of a component of `kind`. Returns (dict, sub) where
    sub is the subpage, record id, declaration id or quantity id."""
    b = bytes(b)
    n = b[0]
    if n == 33:
        return P33.decode(b), None
    if n == 34:
        return P34.decode(b), b[3]
    if n == 48:
        return P48.decode(b), None
    if n == 49:
        s = P49.get(b[1])
        return (s.decode(b) if s else {"subpage": b[1]}), b[1]
    if n == 50 and b[2] == 0:
        return P50_FORM.decode(b), 0
    if n == 51:
        return {"parameter": b[1], "index": b[2], "data": b[3:].hex().upper()}, b[1]
    if n == 52:
        return (P52_SUMMARY if b[1] == 0xFF else P52_SLOT).decode(b), b[1]
    if n == 53:
        rt = b[1] >> 4
        d = (P53_FAULT if rt == 0 else P53_TAGS).decode(b)
        return d, (d.get("index") if rt == 0 else d.get("slot"))
    if n == 57:
        s = decl_struct(kind, b[1])
        return (s.decode(b) if s else {"id": b[1]}), b[1]
    if n == 70:
        return (P70_RACP if b[7] == 0x40 else P70_REQ).decode(b), None
    if n == 60:
        return decode_p60(b), b[1]
    if n == 61:
        return {"frame": "key", "index": b[1] >> 4, "chunk": b[2:].hex().upper()}, b[1]
    kp = KIND_PAGES.get(kind, {}).get(n)
    if kp == "record":
        d = decode_record_page(b)
        return d, d["quantity"]
    if kp is not None:
        return kp.decode(b), None
    raise KeyError(f"page {n} of kind {kind}")


def encode_page(kind, n, fields, sub=None):
    if n == 33:
        return P33.encode(fields)
    if n == 34:
        return P34.encode(fields)
    if n == 48:
        return P48.encode(fields)
    if n == 49:
        return P49[fields["subpage"]].encode(fields)
    if n == 50:
        return P50_FORM.encode(fields)
    if n == 51:
        buf = bytearray(b"\xff" * 8)
        buf[0], buf[1], buf[2] = 51, fields["parameter"], fields["index"]
        d = bytes.fromhex(fields["data"])
        buf[3:3 + len(d)] = d
        return bytes(buf)
    if n == 52:
        return (P52_SUMMARY if fields["row"] == 0xFF else P52_SLOT).encode(fields)
    if n == 53:
        return (P53_FAULT if fields["record_type"] == 0 else P53_TAGS).encode(fields)
    if n == 57:
        return decl_struct(kind, fields["id"]).encode(fields)
    if n == 70:
        return (P70_RACP if fields["command_type"] == 0x40 else P70_REQ).encode(fields)
    kp = KIND_PAGES[kind][n]
    if kp == "record":
        return record_struct(n, fields["quantity"] in SIGNED_QUANTITIES).encode(fields)
    return kp.encode(fields)


# --- page 60 (A 28.1.3-28.1.6, 28.2.4) ---------------------------------------
P60_BEACON = page(60, [Byte("set", 1), Byte("kind", 2), Bits("window", 3, 0, 2), Bits("has_ble", 3, 2, 1),
                       Bits("x_auth", 3, 3, 1), Byte("position", 4, 2), Byte("room", 6), Byte("remaining_s", 7)])
P60_RESULT = page(60, [Byte("set", 1), Byte("status", 2), Byte("slot", 3), Byte("key_id", 4, 4)])


def decode_p60(b):
    if b[1] == 0x06:
        d = P60_BEACON.decode(b)
        d["frame"] = "beacon"
        return d
    if b[1] == 0x00:
        d = P60_RESULT.decode(b)
        d["frame"] = "result"
        return d
    if b[1] & 0x0F == 0x06:
        return {"frame": "key", "index": b[1] >> 4, "chunk": b[2:].hex().upper()}
    if b[1] & 0x0F == 0x04:
        return {"frame": "root", "index": b[1] >> 4, "chunk": b[2:].hex().upper()}
    return {"frame": "unknown"}


# --- GATT Data characteristics ------------------------------------------------
# A sequential layout: a list of items, each either ("name", size, signed) or
# ("bits", [(name, lo, n), ...]) for one byte of bit fields.

def _seq_decode(items, b, pos, out, prefix=""):
    for it in items:
        if it[0] == "bits":
            v = b[pos]
            for name, lo, n in it[1]:
                out[prefix + name] = (v >> lo) & ((1 << n) - 1)
            pos += 1
        else:
            name, size, signed = it
            out[prefix + name] = int.from_bytes(b[pos:pos + size], "little", signed=signed)
            pos += size
    return pos


def _seq_encode(items, vals, prefix=""):
    out = bytearray()
    for it in items:
        if it[0] == "bits":
            v = 0
            for name, lo, n in it[1]:
                v |= (vals[prefix + name] & ((1 << n) - 1)) << lo
            out.append(v)
        else:
            name, size, signed = it
            v = vals[prefix + name]
            if signed and v < 0:
                v += 1 << (8 * size)
            out += v.to_bytes(size, "little")
    return bytes(out)


def _seq_len(items):
    return sum(1 if it[0] == "bits" else it[1] for it in items)


RECORD_ITEMS = [("quantity", 1, False), ("value", 2, False),
                ("bits", [("validity", 0, 2), ("source", 2, 2), ("calibration", 4, 2),
                          ("used", 6, 1), ("triggered", 7, 1)]),
                ("age", 2, False)]

# Each Data: fixed items after the flags; groups by flag bit (in bit order).
DATA = {
    # A 24.5
    "Seatpost Data": dict(fixed=[("mode", 1, False), ("position", 1, False), ("requested", 1, False),
                                 ("status", 1, False), ("last_procedure", 1, False), ("basis", 1, False),
                                 ("height", 2, False), ("travel", 2, False), ("release_count", 1, False),
                                 ("decision_reason", 1, False)],
                          groups={0: "records"}),
    # A 25.5
    "Suspension Data": dict(fixed=[("mode", 1, False), ("setting", 1, False), ("requested", 1, False),
                                   ("status", 1, False), ("last_procedure", 1, False), ("decision_reason", 1, False)],
                            groups={0: [("travel_pct", 1, False), ("travel", 2, False), ("total", 2, False)],
                                    1: "records"}),
    # FC 3.12: the demand/engagement byte is page 1 byte 1 bits 4-7, moved to bits 0-3
    "Brake Data": dict(fixed=[("signals", 1, False), ("count", 2, False),
                              ("change_age", 1, False), ("effort", 1, False), ("status", 1, False)],
                       derive={"signals": [("demand", 0, 2), ("engagement", 2, 2)],
                               "status": [("abs", 0, 3), ("fault", 3, 1), ("calibration_needed", 4, 1)]},
                       groups={0: [("bits", [("category", 0, 4)]), ("abs_mode", 1, False), ("episodes", 2, False),
                                   ("cycles", 2, False), ("wheel_lift", 1, False)],
                               1: [("application", 2, False), ("start", 3, False), ("duration", 2, False),
                                   ("peak_effort", 1, False), ("abs_episodes", 1, False), ("entry_speed", 2, False),
                                   ("exit_speed", 2, False)],
                               2: [("distance", 2, False), ("work", 2, False)],
                               3: "records"}),
    # FC 4.11
    "Aero Element Data": dict(fixed=[("mode", 1, False), ("requested", 1, False), ("position", 1, False),
                                     ("status", 1, False), ("lock_and_last", 1, False)],
                              groups={0: [("decision_reason", 1, False)], 1: "records"}),
    # FC 5.14
    "Tire Data": dict(fixed=[("activity", 1, False), ("pressure", 2, False), ("target", 2, False),
                             ("bits", [("validity", 0, 2), ("target_set", 2, 1), ("fault", 3, 1),
                                       ("locked", 4, 1), ("mode", 5, 3)]),
                             ("source", 1, False), ("verified", 2, False), ("verified_age", 1, False),
                             ("bits", [("last_state", 0, 4), ("last_slot", 4, 4)]),
                             ("bits", [("limits_set", 0, 1)]), ("measurement_age", 1, False),
                             ("floor", 2, False), ("ceiling", 2, False), ("tolerance", 2, False)],
                      groups={0: [("level", 1, False), ("reservoir_pressure", 2, False), ("cartridges", 1, False),
                                  ("capacity", 2, False)],
                              1: [("temperature", 2, True), ("rate", 2, True), ("leak_rate", 2, True)],
                              2: "records"}),
    # FC 12.15
    "Fan Data": dict(fixed=[("mode", 1, False), ("requested", 1, False), ("speed", 1, False),
                            ("status", 1, False), ("last_state", 1, False)],
                     groups={0: [("decision_reason", 1, False)], 1: "records"}),
    # SH 10
    "Gear Changer Data": dict(flagbits=[("more_data", 0), ("counters_present", 1), ("records_present", 2)],
                              fixed=[("bits", [("mode", 0, 4)]), ("gear", 1, False), ("requested_gear", 1, False),
                                     ("gear_count", 1, False), ("state", 1, False),
                                     ("bits", [("shift_count", 0, 4), ("last_procedure", 4, 4)])],
                              groups={1: [("bits", [("automatic_seen", 0, 1)]), ("trim", 1, True),
                                          ("refused_easier", 1, False), ("refused_harder", 1, False),
                                          ("failed", 1, False), ("decision_reason", 1, False), ("source", 1, False)],
                                      2: "records"},
                              group_prefix={1: "counters."}),
    # ST 6.2
    "Strength Data": dict(flagbits=[("more_data", 0)],
                          fixed=[("bits", [("phase", 0, 4)]), ("last_attempt_id", 2, False), ("set_id", 2, False),
                                 ("reps", 1, False), ("state", 1, False), ("velocity_loss", 1, False)],
                          groups={}),
}

KIND_DATA = {1: "Seatpost Data", 2: "Suspension Data", 3: "Brake Data", 4: "Aero Element Data",
             5: "Tire Data", 6: "Strength Data", 7: "Gear Changer Data", 8: "Fan Data"}


def decode_data(name, b):
    """Decode a Data characteristic value. Stops at the first set flag bit it
    does not know (A 12.2), reporting it as `unknown_flag`."""
    spec = DATA[name]
    b = bytes(b)
    flags = int.from_bytes(b[0:2], "little")
    out = {"flags": flags}
    for fname, bit in spec.get("flagbits", []):
        out[fname] = (flags >> bit) & 1
    pos = _seq_decode(spec["fixed"], b, 2, out)
    known = set(spec["groups"]) | {bit for _, bit in spec.get("flagbits", []) if bit not in spec["groups"]}
    for bit in range(16):
        if not flags >> bit & 1:
            continue
        if bit not in spec["groups"]:
            if bit in known:
                continue
            out["unknown_flag"] = bit
            break
        g = spec["groups"][bit]
        if g == "records":
            n = b[pos]
            pos += 1
            recs = []
            for _ in range(n):
                r = {}
                _seq_decode(RECORD_ITEMS, b, pos, r)
                if r["quantity"] in SIGNED_QUANTITIES and r["value"] >= 0x8000:
                    r["value"] -= 0x10000
                recs.append(r)
                pos += 6
            out["records"] = recs
        else:
            pos = _seq_decode(g, b, pos, out, spec.get("group_prefix", {}).get(bit, ""))
    for src, parts in spec.get("derive", {}).items():
        for name_, lo, n in parts:
            out[name_] = (out[src] >> lo) & ((1 << n) - 1)
    out["_consumed"] = pos
    return out


def encode_data(name, vals):
    spec = DATA[name]
    vals = dict(vals)
    for src, parts in spec.get("derive", {}).items():
        if src not in vals:
            vals[src] = sum((vals[n] & ((1 << w) - 1)) << lo for n, lo, w in parts)
    flags = vals.get("flags")
    if flags is None:
        flags = 0
        for fname, bit in spec.get("flagbits", []):
            flags |= (vals.get(fname, 0) & 1) << bit
    out = bytearray(flags.to_bytes(2, "little"))
    out += _seq_encode(spec["fixed"], vals)
    for bit in sorted(spec["groups"]):
        if not flags >> bit & 1:
            continue
        g = spec["groups"][bit]
        if g == "records":
            recs = vals["records"]
            out.append(len(recs))
            for r in recs:
                r = {ALIASES.get(k, k): v for k, v in r.items()}
                v = dict(r)
                if v["value"] < 0:
                    v["value"] += 0x10000
                out += _seq_encode(RECORD_ITEMS, v)
        else:
            out += _seq_encode(g, vals, spec.get("group_prefix", {}).get(bit, ""))
    return bytes(out)


# --- Strength Attempt Data / Set Data (ST 6.2) --------------------------------
ATTEMPT_GROUPS = [  # flag bit, name, items
    (6, "head", [("flags", 1, False), ("mcv", 2, False)]),
    (7, "motion", [("peak_velocity", 2, False), ("rom", 2, False), ("mpv", 2, False)]),
    (8, "timing", [("concentric_ms", 2, False), ("eccentric_ms", 2, False), ("isometric_10ms", 2, False)]),
    (9, "power", [("mean_power", 2, False), ("peak_power", 2, False), ("peak_force", 2, False)]),
    (10, "eccentric", [("mean_eccentric_power", 2, False), ("peak_eccentric_power", 2, False), ("mean_force", 2, False)]),
    (11, "load", [("load_concentric", 2, False), ("load_left", 2, False), ("load_eccentric", 2, False)]),
    (12, "extra", [("time_to_peak_ms", 2, False), ("mean_eccentric_velocity", 2, False), ("balance", 1, False)]),
    (13, "session", [("session_id", 4, False)]),
]
SET_GROUPS = [
    (6, "close", [("first_attempt_id", 2, False), ("attempts", 1, False), ("reps", 1, False), ("end_reason", 1, False)]),
    (7, "time", [("start_age_100ms", 3, False), ("duration_ms", 3, False)]),
    (8, "result", [("rest_s", 2, False), ("set_flags", 1, False), ("velocity_loss", 1, False), ("set_index", 1, False)]),
    (9, "exercise", [("category", 2, False), ("subtype", 2, False), ("load", 2, False)]),
    (10, "velocity", [("fastest_mcv", 2, False), ("mean_mcv", 2, False), ("fastest_attempt_id", 2, False)]),
    (13, "session", [("session_id", 4, False)]),
]


def decode_record_notification(kind_name, b):
    attempt = kind_name == "Strength Attempt Data"
    flags = int.from_bytes(b[0:2], "little")
    out = {"more_data": flags & 1, "stored": flags >> 1 & 1, "index": flags >> 2 & 0xF,
           "record_id": int.from_bytes(b[2:4], "little")}
    pos = 4
    if attempt:
        out["set_id"] = int.from_bytes(b[4:6], "little")
        pos = 6
    groups = []
    for bit, gname, items in (ATTEMPT_GROUPS if attempt else SET_GROUPS):
        if flags >> bit & 1:
            groups.append(gname)
            pos = _seq_decode(items, b, pos, out, gname + ".")
    out["groups"] = groups
    if flags >> 14 & 1:
        ln = b[pos]
        out["extension"] = b[pos + 1:pos + 1 + ln].hex().upper()
        pos += 1 + ln
    out["_consumed"] = pos
    return out


def encode_record_notification(kind_name, vals):
    attempt = kind_name == "Strength Attempt Data"
    table = ATTEMPT_GROUPS if attempt else SET_GROUPS
    flags = (vals["more_data"] & 1) | (vals["stored"] & 1) << 1 | (vals["index"] & 0xF) << 2
    body = bytearray()
    for bit, gname, items in table:
        if gname in vals["groups"]:
            flags |= 1 << bit
            body += _seq_encode(items, vals, gname + ".")
    head = flags.to_bytes(2, "little") + vals["record_id"].to_bytes(2, "little")
    if attempt:
        head += vals["set_id"].to_bytes(2, "little")
    return head + bytes(body)


# --- Control Point, responses, Status (A 15.1, 15.3, 23.3, 23.4) ---------------
STATUS_PROCEDURE = [("code", 1, False), ("slot", 1, False), ("procedure", 2, False), ("request_opcode", 1, False),
                    ("state", 1, False), ("reason", 1, False), ("progress", 1, False), ("remaining", 1, False)]


def decode_status(b):
    out = {"code": b[0]}
    if b[0] == 1:
        _seq_decode(STATUS_PROCEDURE, b, 0, out)
    elif b[0] == 2:  # page 53 bytes 2-6
        out.update({"index": b[1] & 0xF, "count": b[1] >> 4, "severity": b[2], "part": b[3],
                    "failure": b[4], "maker_code": b[5]})
    elif b[0] == 3:
        out.update(dict(zip(["activity", "used", "total", "authority", "window"], b[1:6])))
    elif b[0] == 4:
        out.update(dict(zip(["mode", "lock", "slot"], b[1:4])))
    elif b[0] == 5:
        out.update({"session_id": int.from_bytes(b[1:5], "little"), "config_rev": b[5], "state_rev": b[6]})
    return out


def encode_status(vals):
    if vals["code"] == 1:
        return _seq_encode(STATUS_PROCEDURE, vals)
    raise NotImplementedError


def decode_cp_response(b):
    out = {"response": b[0], "request_opcode": b[1], "result": b[2]}
    if len(b) > 3:
        out["params"] = b[3:].hex().upper()
    return out
