#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Turn frozen provenance vector set 1's latch and energy vectors into a C
header for radiant/tests/src/test_prov_glue.c (provenance package 6b).

    python tools/gen_prov_glue_vectors.py           # write the header
    python tools/gen_prov_glue_vectors.py --check   # exit 1 if it is stale

Reads tools/vectors/provenance/set1/latch.json and energy.json, which are
FROZEN (their README): this script never writes there. Everything the C
replay compares against comes from those files' bytes:

  * latch.json: each scenario's measurement state, nominal update period
    and events (`update`, `transmit`, `sessions_open`, `change`,
    `calibrate`, `dev_norm`, and the last frame of every GET_STATEMENT
    request, where a statement is signed), its `latched` list (every
    boundary: tick, energy, the count it was taken at, the rule, vouch and
    the 19-byte settings record), and the manifest of every statement in its
    `offers`, reassembled from the response frames with the codec
    (tools/ant_provenance.py). The statement counter and boot counter
    (manifest offsets 3..10) are the core's, so they are zeroed.
  * energy.json: each case's segments, its E(x) queries and raw total.
    The joules at every tick boundary the updates cover are added from the
    reference model's EnergyModel (tools/ant_provenance_model.py), the same
    arithmetic the queries were generated with.

The header is plain data; no logic in it.
"""

from __future__ import annotations

import argparse
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
sys.path.insert(0, HERE)

import ant_provenance as pv  # noqa: E402
import ant_provenance_model as model  # noqa: E402

SET1 = os.path.join(REPO, "tools", "vectors", "provenance", "set1")
OUT = os.path.join(REPO, "radiant", "tests", "src", "prov_glue_vectors.h")

RULES = {"boot": "BOOT", "update": "UPDATE", "transmit": "TRANSMIT",
         "sign": "SIGN", "settings": "SETTINGS", "close": "CLOSE"}

FIELD_MASK = {
    "reported_kind": ("RADIANT_PROFILE_PROV_F_KIND", "reported_kind"),
    "left_gain": ("RADIANT_PROFILE_PROV_F_LGAIN", "left_gain"),
    "right_gain": ("RADIANT_PROFILE_PROV_F_RGAIN", "right_gain"),
    "crank_length": ("RADIANT_PROFILE_PROV_F_CRANK", "crank_length"),
    "field_status": ("RADIANT_PROFILE_PROV_F_STATUS", "field_status"),
    "auto_zero_supported": ("RADIANT_PROFILE_PROV_F_AZ_SUP",
                            "auto_zero_supported"),
    "auto_zero_on": ("RADIANT_PROFILE_PROV_F_AZ_ON", "auto_zero_on"),
    "cal_method": ("RADIANT_PROFILE_PROV_F_CAL_METH", "cal_method"),
    "cal_over_air": ("RADIANT_PROFILE_PROV_F_CAL_AIR", "cal_over_air"),
    "dev_norm_threshold": ("RADIANT_PROFILE_PROV_F_THRESHOLD",
                           "dev_norm_threshold"),
    "vouch": ("RADIANT_PROFILE_PROV_F_VOUCH", "vouch"),
    "source": ("RADIANT_PROFILE_PROV_F_SOURCE", "source"),
    "upstream": ("RADIANT_PROFILE_PROV_F_UPSTREAM", "upstream"),
}


def load(name):
    with open(os.path.join(SET1, name), encoding="utf-8") as f:
        return json.load(f)


def status_byte(status):
    return sum((v & 3) << (2 * i) for i, v in enumerate(status))


def hexbytes(b):
    return ", ".join("0x%02x" % x for x in b)


def cal_age_boot(cal):
    """12.1.5: a calibration before this boot, from the vector's state."""
    if cal is None or cal.get("tick") is not None:
        if cal is not None and cal.get("tick") is not None:
            raise SystemExit("a boot state calibrated in this boot is not "
                             "representable (no vector has one)")
        return 0xFFFF
    if not cal.get("persisted", True) or cal.get("boots_ago") is None:
        return 0xFFFF
    return 0x8000 | min(cal["boots_ago"], 0x7FFE)


def fields_c(st):
    return ("{ .reported_kind = %d, .left_gain = %d, .right_gain = %d, "
            ".crank_length = %d, .field_status = 0x%02x, "
            ".auto_zero_supported = %d, .auto_zero_on = %d, "
            ".cal_method = %d, .cal_over_air = %d, "
            ".dev_norm_threshold = %d, .vouch = 0x%02x, .source = %d, "
            ".upstream = %d }"
            % (st["reported_kind"], st["left_gain"], st["right_gain"],
               st["crank_length"], status_byte(st["field_status"]),
               st["auto_zero_supported"], st["auto_zero_on"],
               st["cal_method"], st["cal_over_air"],
               st["dev_norm_threshold"], st["vouch"], st["source"],
               st["upstream"]))


def statement_manifests(offers):
    """Every statement object (kind 1) in the offers, in order, as its
    manifest with the core's counters zeroed."""
    objects, cur, cur_toggle = [], None, None
    for _, page in offers:
        if page is None:
            continue
        frame = bytes.fromhex(page)
        if frame[0] != pv.PAGE_TRANSFER:
            continue
        rf = pv.decode_response_frame(frame)
        if rf.kind != pv.KIND_STATEMENT:
            continue
        if rf.index == 0:
            cur, cur_toggle = [], rf.toggle
            objects.append(cur)
        if cur is None or rf.toggle != cur_toggle:
            raise SystemExit("a statement frame outside an object")
        cur.append(frame)
    out = []
    for frames in objects:
        kind, _, subtype, obj = pv.join_object(frames)
        st = pv.decode_statement_object(subtype, obj)
        man = bytearray(st.manifest.encode())
        man[3:11] = bytes(8)
        out.append(bytes(man))
    return out


def scenario_c(sc, idx):
    st = sc["state"]
    name = "s%d" % idx
    lines = []
    ev_lines = []
    for ev in sc["events"]:
        at, op = ev["at"], ev["op"]
        if op == "update":
            ev_lines.append("{ .at = %d, .op = PGV_UPDATE, .value = %d, "
                            ".dt = %d, .end = %d }"
                            % (at, ev["value"], ev["dt"], ev.get("end", at)))
        elif op == "transmit":
            ev_lines.append("{ .at = %d, .op = PGV_TRANSMIT }" % at)
        elif op == "sessions_open":
            ev_lines.append("{ .at = %d, .op = PGV_SESSIONS, .value = %d }"
                            % (at, 1 if ev["value"] else 0))
        elif op == "calibrate":
            ev_lines.append("{ .at = %d, .op = PGV_CALIBRATE, .value = %d, "
                            ".over_air = %d }"
                            % (at, ev["method"], 1 if ev["over_air"] else 0))
        elif op == "dev_norm":
            ev_lines.append("{ .at = %d, .op = PGV_DEV_NORM, .value = %d }"
                            % (at, ev["value"]))
        elif op == "change":
            masks, inits = [], []
            for k, v in sorted(ev["fields"].items()):
                if k not in FIELD_MASK:
                    raise SystemExit("change field %s has no C member" % k)
                masks.append(FIELD_MASK[k][0])
                if k == "field_status":
                    v = status_byte(v)
                inits.append(".%s = %d" % (FIELD_MASK[k][1], v))
            ev_lines.append("{ .at = %d, .op = PGV_CHANGE, .mask = %s, "
                            ".f = { %s } }"
                            % (at, " | ".join(masks), ", ".join(inits)))
        elif op == "rx":
            frame = bytes.fromhex(ev["frame"])
            if frame[0] != pv.PAGE_TRANSFER:
                raise SystemExit("rx frame is not page 0xF6")
            op_nib, idx_, count = frame[2] >> 4, frame[1] >> 4, \
                (frame[1] & 0x0F) + 1
            if op_nib == 2 and idx_ == count - 1:
                ev_lines.append("{ .at = %d, .op = PGV_STATEMENT }" % at)
            elif op_nib != 2:
                raise SystemExit("latch vectors only request statements")
            else:
                ev_lines.append("{ .at = %d, .op = PGV_ADVANCE }" % at)
        elif op in ("offer", "fail_next_signature"):
            # The transport's and the signer's; for the latch only time
            # passing (the model runs every timer due by then).
            ev_lines.append("{ .at = %d, .op = PGV_ADVANCE }" % at)
        else:
            raise SystemExit("op %s is not a latch event" % op)

    lat_lines = []
    for tick, energy, at, rule, vouch, settings in sc["expect"]["latched"]:
        lat_lines.append("{ .tick = %d, .energy = %d, .at = %d, "
                         ".rule = RADIANT_PROFILE_PROV_RULE_%s, "
                         ".vouch = 0x%02x, .settings = { %s } }"
                         % (tick, energy, at, RULES[rule], vouch,
                            hexbytes(bytes.fromhex(settings))))

    mans = statement_manifests(sc["expect"]["offers"])
    firmware = mans[0][11:19] if mans else bytes(8)
    sibling = mans[0][27:31] if mans else bytes(4)
    n_requests = sum(1 for e in ev_lines if "PGV_STATEMENT" in e)
    if n_requests != len(mans):
        raise SystemExit("%s: %d statement requests but %d statements"
                         % (sc["name"], n_requests, len(mans)))

    lines.append("static const struct pgv_event %s_events[] = {" % name)
    lines += ["\t%s," % e for e in ev_lines]
    lines.append("};")
    lines.append("static const struct pgv_latched %s_latched[] = {" % name)
    lines += ["\t%s," % e for e in lat_lines]
    lines.append("};")
    if mans:
        lines.append("static const uint8_t %s_stmts[][54] = {" % name)
        for m in mans:
            lines.append("\t{ %s }," % hexbytes(m))
        lines.append("};")
    cfg = ("{ .cls = %d, .fields = %s, .dev_norm = %d, .cal_age_boot = 0x%04x, "
           ".update_period = %d, .firmware = { %s }, .sibling = { %s } }"
           % (st["cls"], fields_c(st), st["dev_norm"],
              cal_age_boot(st.get("calibration")), sc["update_period"],
              hexbytes(firmware), hexbytes(sibling)))
    entry = ("\t{ .name = \"%s\",\n\t  .cfg = %s,\n"
             "\t  .events = %s_events, .n_events = ARRAY_SIZE(%s_events),\n"
             "\t  .latched = %s_latched, .n_latched = ARRAY_SIZE(%s_latched),\n"
             "\t  .stmts = %s, .n_stmts = %s },"
             % (sc["name"], cfg, name, name, name, name,
                ("%s_stmts" % name) if mans else "NULL",
                ("ARRAY_SIZE(%s_stmts)" % name) if mans else "0"))
    return lines, entry


def energy_c(case, idx):
    name = "e%d" % idx
    e = model.EnergyModel()
    end = 0
    for seg in case["segments"]:
        end += seg.get("gap", 0)
        for _ in range(seg["count"]):
            end += seg["dt"]
            e.credit(model.Update(end, end, seg["dt"], seg["value"]))
    if e.raw_total != case["raw_total"]:
        raise SystemExit("%s: the model's total %d is not the vector's %d"
                         % (case["name"], e.raw_total, case["raw_total"]))
    for x, joules in case["queries"]:
        if e.at(x) != joules:
            raise SystemExit("%s: the model disagrees with the vector at %d"
                             % (case["name"], x))
    bounds = [e.at(model.boundary(n)) for n in range(1, end // model.TICK + 1)]
    lines = ["static const struct pgv_segment %s_segments[] = {" % name]
    for seg in case["segments"]:
        lines.append("\t{ .count = %d, .dt = %d, .value = %d, .gap = %d },"
                     % (seg["count"], seg["dt"], seg["value"],
                        seg.get("gap", 0)))
    lines.append("};")
    lines.append("static const struct pgv_query %s_queries[] = {" % name)
    for x, joules in case["queries"]:
        lines.append("\t{ .x = %d, .joules = %d }," % (x, joules))
    lines.append("};")
    lines.append("static const uint32_t %s_bounds[] = {" % name)
    for i in range(0, len(bounds), 12):
        lines.append("\t" + ", ".join("%d" % b for b in bounds[i:i + 12]) + ",")
    lines.append("};")
    entry = ("\t{ .name = \"%s\", .segments = %s_segments, "
             ".n_segments = ARRAY_SIZE(%s_segments),\n"
             "\t  .queries = %s_queries, .n_queries = ARRAY_SIZE(%s_queries),\n"
             "\t  .bounds = %s_bounds, .n_bounds = ARRAY_SIZE(%s_bounds),\n"
             "\t  .raw_total = %dull },"
             % (case["name"], name, name, name, name, name, name,
                case["raw_total"]))
    return lines, entry


def render() -> str:
    latch = load("latch.json")
    energy = load("energy.json")
    out = [
        "/* SPDX-License-Identifier: Apache-2.0 */",
        "/*",
        " * prov_glue_vectors.h - GENERATED by tools/gen_prov_glue_vectors.py from",
        " * the frozen tools/vectors/provenance/set1/latch.json and energy.json",
        " * (%s). Do not edit: run the generator. Data only; the replay is"
        % latch["set"],
        " * radiant/tests/src/test_prov_glue.c.",
        " */",
        "",
        "#ifndef PROV_GLUE_VECTORS_H_",
        "#define PROV_GLUE_VECTORS_H_",
        "",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "",
        "#include <zephyr/sys/util.h>",
        "",
        "#include <radiant/radiant_profile_provenance.h>",
        "",
        "enum pgv_op {",
        "\tPGV_UPDATE = 0, /* value W (or cm/s) over (end - dt, end] */",
        "\tPGV_TRANSMIT,   /* a transmit on the serving channel */",
        "\tPGV_SESSIONS,   /* value: a session is open (latch rule 2) */",
        "\tPGV_CHANGE,     /* the fields `mask` names */",
        "\tPGV_CALIBRATE,  /* value: method; over_air */",
        "\tPGV_DEV_NORM,   /* value: the sample */",
        "\tPGV_STATEMENT,  /* a GET_STATEMENT's last frame: sign */",
        "\tPGV_ADVANCE,    /* time passes (any other frame or slot) */",
        "};",
        "",
        "struct pgv_event {",
        "\tuint32_t at;",
        "\tuint8_t  op;",
        "\tint32_t  value;",
        "\tuint32_t dt;",
        "\tuint32_t end;",
        "\tuint8_t  over_air;",
        "\tuint32_t mask;",
        "\tstruct radiant_profile_prov_fields f;",
        "};",
        "",
        "struct pgv_latched {",
        "\tuint32_t tick;",
        "\tuint32_t energy;",
        "\tuint32_t at;",
        "\tuint8_t  rule;",
        "\tuint8_t  vouch;",
        "\tuint8_t  settings[19];",
        "};",
        "",
        "struct pgv_scenario {",
        "\tconst char *name;",
        "\tstruct radiant_profile_prov_cfg cfg;",
        "\tconst struct pgv_event *events;",
        "\tsize_t n_events;",
        "\tconst struct pgv_latched *latched;",
        "\tsize_t n_latched;",
        "\tconst uint8_t (*stmts)[54];",
        "\tsize_t n_stmts;",
        "};",
        "",
        "struct pgv_segment {",
        "\tuint32_t count;",
        "\tuint32_t dt;",
        "\tuint32_t value;",
        "\tuint32_t gap;",
        "};",
        "",
        "struct pgv_query {",
        "\tuint32_t x;",
        "\tuint32_t joules;",
        "};",
        "",
        "struct pgv_energy_case {",
        "\tconst char *name;",
        "\tconst struct pgv_segment *segments;",
        "\tsize_t n_segments;",
        "\tconst struct pgv_query *queries;",
        "\tsize_t n_queries;",
        "\tconst uint32_t *bounds; /* E(B(n)), n = 1.. */",
        "\tsize_t n_bounds;",
        "\tuint64_t raw_total;",
        "};",
        "",
    ]
    entries = []
    for i, sc in enumerate(latch["scenarios"]):
        lines, entry = scenario_c(sc, i)
        out += lines + [""]
        entries.append(entry)
    out.append("static const struct pgv_scenario pgv_scenarios[] = {")
    out += entries
    out += ["};", ""]
    entries = []
    for i, case in enumerate(energy["cases"]):
        lines, entry = energy_c(case, i)
        out += lines + [""]
        entries.append(entry)
    out.append("static const struct pgv_energy_case pgv_energy[] = {")
    out += entries
    out += ["};", "", "#endif /* PROV_GLUE_VECTORS_H_ */", ""]
    return "\n".join(out)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--check", action="store_true",
                    help="exit 1 if the header is not what would be written")
    args = ap.parse_args(argv)
    text = render()
    if args.check:
        try:
            with open(OUT, encoding="utf-8", newline="") as f:
                have = f.read().replace("\r\n", "\n")
        except OSError:
            have = None
        if have != text:
            print("%s is stale: run tools/gen_prov_glue_vectors.py" % OUT)
            return 1
        return 0
    with open(OUT, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
