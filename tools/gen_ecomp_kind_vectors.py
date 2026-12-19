#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""Generate a Phase 4 kind's C vector header from its reference vectors.

    python tools/gen_ecomp_kind_vectors.py brake           write the header
    python tools/gen_ecomp_kind_vectors.py brake --check   fail if stale
    python tools/gen_ecomp_kind_vectors.py tire [--check]  the tire's, in
                                                     tools/ec_tire_vectors.py
    python tools/gen_ecomp_kind_vectors.py strength [--check]
        (tools/gen_ecomp_strength_vectors.py: strength's own generator)
    python tools/gen_ecomp_kind_vectors.py shifting [--check]
        (tools/gen_ecomp_shifting_vectors.py: the gear changer's own)
    python tools/gen_ecomp_kind_vectors.py aero [--check]
    python tools/gen_ecomp_kind_vectors.py dropper [--check]

The dropper's header has its own layout (per-selector field order, the
codecs checked both ways) and its generator is tools/ec_dropper_vectors.py,
to which the dropper is dispatched.
    python tools/gen_ecomp_kind_vectors.py suspension [--check]

Brake: every vector of tests/vectors/ecomp/brake.json (pages 1-5, page 57
declarations 16 and 17, Brake Data, the SET_ABS_MODE Control Point
body), plus every byte string of tests/vectors/ecomp/traces/brake.json
that is a brake page (1, 2, 3, 57 declarations) or a Brake Data value,
with the fields the trace gives for it. A vector of the vector file is
complete: the C test encodes its fields and must give its bytes, and
decodes its bytes and must give its fields. A trace entry names only some
fields: the C test decodes it and checks those (decode only). A trace
`decode` step's `decoded` fields and its unknown flag are checked the same
way. Written to radiant/tests/act_brake/src/brake_vectors.h for
test_brake_vectors.c.

Suspension: every vector of tests/vectors/ecomp/suspension.json (pages 1
and 2, declarations 16 and 18, Suspension Data, the SET_POSITION and STEP
Control Point bodies), plus the suspension byte strings of the
suspension scenarios of tests/vectors/ecomp/traces/actuator.json (the
dropper's share of that file is the dropper's). Written to
radiant/tests/act_suspension/src/susp_vectors.h for test_susp_vectors.c.

Aero: the same as the brake, for tests/vectors/ecomp/aero.json and
traces/aero.json (pages 1, 2 and 57 declarations 16-20, Aero Element Data,
the MOVE_TO Control Point body), with one addition: a trace field given by
name ("BASIS_ASSUMED", "LOCK_MOVING", "DR_SPEED") is resolved through
tools/ant_component.py and checked too. Written to
radiant/tests/act_aero/src/aero_vectors.h for test_aero_vectors.c.
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
VEC = REPO / "tests" / "vectors" / "ecomp"

KINDS = {
    "brake": (VEC / "brake.json", VEC / "traces" / "brake.json",
              REPO / "radiant" / "tests" / "act_brake" / "src" /
              "brake_vectors.h"),
    "suspension": (VEC / "suspension.json",
                   VEC / "traces" / "actuator.json",
                   REPO / "radiant" / "tests" / "act_suspension" / "src" /
                   "susp_vectors.h"),
    "aero": (VEC / "aero.json", VEC / "traces" / "aero.json",
             REPO / "radiant" / "tests" / "act_aero" / "src" /
             "aero_vectors.h"),
}

# Per kind: the trace pages kept, the declaration ids, the Data
# characteristic's name, and the trace devices that are the kind's (None:
# every scenario of the file).
TRACE_FILTER = {
    "brake": ((1, 2, 3, 4, 5, 57), (16, 17), "Brake Data", None),
    "suspension": ((1, 2, 57), (16, 17, 18), "Suspension Data",
                   "suspension-"),
    "aero": ((1, 2, 57), (16, 17, 18, 19, 20), "Aero Element Data", None),
}
# kinds whose trace fields given by name are resolved through the model
BY_NAME = ("aero",)

# trace page entries kept (the brake's own pages; common pages are the
# core's and checked by radiant/tests/act)
BRAKE_PAGES = (1, 2, 3, 4, 5, 57)
DATA_CHARS = ("notify", "data")


def c_str(s):
    return '"%s"' % s.replace("\\", "\\\\").replace('"', '\\"')


def c_bytes(b):
    return ", ".join("0x%02X" % x for x in b)


def _names():
    """The model's constants, sharing an already loaded ant_component (a
    second copy would split the model's module state in one process)."""
    import importlib.util
    if "ant_component" in sys.modules:
        return sys.modules["ant_component"]
    spec = importlib.util.spec_from_file_location(
        "ant_component", REPO / "tools" / "ant_component.py")
    module = importlib.util.module_from_spec(spec)
    sys.modules["ant_component"] = module
    spec.loader.exec_module(module)
    return module


def _resolved(fields, model):
    out = {}
    for k, v in fields.items():
        if model is not None and isinstance(v, str) and \
                isinstance(getattr(model, v, None), int):
            v = getattr(model, v)
        out[k] = v
    return out


def _kind_scenario(sc, prefix):
    if prefix is None:
        return True
    devs = [sc.get("device")] + list(sc.get("devices", {}).values())
    return any(isinstance(d, str) and d.startswith(prefix) or
               isinstance(d, dict) and str(d.get("ref", "")).startswith(prefix)
               for d in devs)


def entries(vec_path, trace_path, kind="brake"):
    """(name, page, gatt, hex, fields, complete) in file order."""
    pages, decls, data_name, prefix = TRACE_FILTER[kind]
    model = _names() if kind in BY_NAME else None
    out = []
    doc = json.loads(vec_path.read_text(encoding="utf-8"))
    for v in doc["vectors"]:
        out.append((v["name"], v.get("page", 0), v.get("gatt", ""),
                    v["hex"], v["fields"], True))
    trace = json.loads(trace_path.read_text(encoding="utf-8"))
    for sc in trace["scenarios"]:
        if not _kind_scenario(sc, prefix):
            continue
        for i, step in enumerate(sc["steps"]):
            where = "%s, step %d" % (sc["name"][:60], i + 1)
            exp = step.get("expect", {})
            for p in exp.get("pages", []):
                if "hex" not in p or p["page"] not in pages:
                    continue
                if p["page"] == 57 and p.get("sub") not in decls:
                    continue
                fields = _resolved(dict(p.get("fields", {})), model)
                if p["page"] == 57:
                    fields["id"] = p["sub"]
                out.append(("trace: " + where, p["page"], "", p["hex"],
                            fields, False))
            for g in exp.get("gatt", []):
                if "hex" in g and g.get("char") in DATA_CHARS:
                    out.append(("trace: " + where, 0, data_name, g["hex"],
                                _resolved(dict(g.get("fields", {})), model),
                                False))
            if step.get("do") == "decode" and step.get("gatt") == data_name:
                fields = _resolved(dict(exp.get("decoded", {})), model)
                out.append(("trace decode: " + where, 0, data_name,
                            step["hex"], fields, False))
    return out


def header(kind):
    vec_path, trace_path, _ = KINDS[kind]
    lines = [
        "/* SPDX-License-Identifier: Apache-2.0 */",
        "/* Generated by tools/gen_ecomp_kind_vectors.py %s - do not edit." % kind,
        " * The %s's reference vectors (tests/vectors/ecomp/%s.json) and the"
        % (kind, kind),
        " * %s byte strings of its traces, for test_%s_vectors.c. */"
        % (kind, "susp" if kind == "suspension" else kind),
        "#ifndef %s_VECTORS_H_" % kind.upper(),
        "#define %s_VECTORS_H_" % kind.upper(),
        "",
        "#include <stdbool.h>",
        "#include <stdint.h>",
        "",
        "struct kv_field {",
        "\tconst char *k;",
        "\tint64_t i;",
        "};",
        "",
        "struct kv {",
        "\tconst char *name;",
        "\tint page;            /* 0: a GATT value */",
        "\tconst char *gatt;",
        "\tconst uint8_t *hex;",
        "\tuint16_t hexlen;",
        "\tbool complete;       /* false: decode and check the fields given */",
        "\tconst struct kv_field *f;",
        "\tuint8_t nf;",
        "};",
        "",
    ]
    rows = []
    for n, (name, page, gatt, hx, fields, complete) in enumerate(
            entries(vec_path, trace_path, kind)):
        raw = bytes.fromhex(hx)
        lines.append("static const uint8_t kv%d_hex[] = { %s };"
                     % (n, c_bytes(raw)))
        items = []
        for k, v in fields.items():
            if isinstance(v, bool):
                v = int(v)
            if not isinstance(v, int):
                continue        # ranges and names: the trace runner's checks
            items.append("{ %s, %d }" % (c_str(k), v))
        if items:
            lines.append("static const struct kv_field kv%d_f[] = { %s };"
                         % (n, ", ".join(items)))
        rows.append("\t{ %s, %d, %s, kv%d_hex, %d, %s, %s, %d }," % (
            c_str(name), page, c_str(gatt), n, len(raw),
            "true" if complete else "false",
            ("kv%d_f" % n) if items else "NULL", len(items)))
    lines.append("")
    lines.append("static const struct kv %s_vectors[] = {" % kind)
    lines.extend(rows)
    lines.append("};")
    lines.append("")
    lines.append("#define %s_VECTOR_COUNT %d" % (kind.upper(), len(rows)))
    lines.append("")
    lines.append("#endif /* %s_VECTORS_H_ */" % kind.upper())
    return "\n".join(lines) + "\n"


def main(argv=None):
    argv = sys.argv[1:] if argv is None else list(argv)
    if argv[:1] == ["shifting"]:
        # its own generator: the common pages and the records group
        import importlib.util
        spec = importlib.util.spec_from_file_location(
            "gen_ecomp_shifting_vectors",
            REPO / "tools" / "gen_ecomp_shifting_vectors.py")
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        return module.main(argv[1:])
    if argv[:1] == ["dropper"]:
        import importlib.util
        spec = importlib.util.spec_from_file_location(
            "ec_dropper_vectors",
            Path(__file__).resolve().parent / "ec_dropper_vectors.py")
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        return module.main(argv[1:])
    if argv[:1] == ["tire"]:
        import importlib.util
        spec = importlib.util.spec_from_file_location(
            "ec_tire_vectors", Path(__file__).resolve().parent /
            "ec_tire_vectors.py")
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        return module.main(argv[1:])
    if argv[:1] == ["strength"]:
        # its own generator: the field layouts and the BLE record groups
        import importlib.util
        spec = importlib.util.spec_from_file_location(
            "gen_ecomp_strength_vectors",
            REPO / "tools" / "gen_ecomp_strength_vectors.py")
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        return module.main(argv[1:])
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("kind", choices=sorted(KINDS))
    ap.add_argument("--check", action="store_true")
    args = ap.parse_args(argv)
    out = KINDS[args.kind][2]
    text = header(args.kind)
    if args.check:
        have = out.read_text(encoding="utf-8").replace("\r\n", "\n") \
            if out.exists() else None
        if have != text:
            print("%s is stale: run tools/gen_ecomp_kind_vectors.py %s"
                  % (out, args.kind))
            return 1
        return 0
    out.parent.mkdir(parents=True, exist_ok=True)
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print("%s: %d vectors" % (out, text.count("_hex, ")))
    return 0


if __name__ == "__main__":
    sys.exit(main())
