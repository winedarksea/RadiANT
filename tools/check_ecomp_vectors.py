#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Self-check of the Equipment Component Service reference vectors.

    C:\\ncs\\toolchains\\5f5ef0cea0\\opt\\bin\\python.exe tools/check_ecomp_vectors.py

Two passes over tests/vectors/ecomp/*.json:

1. **Schema**, for every file: the top-level keys, one of `page`, `gatt` or
   `crypto` per vector, upper-case hex with no spaces, a page vector whose
   byte 0 is its page number and whose length is a whole number of 8-byte
   packets. tests/vectors/ecomp/README.md documents the schema.
2. **Bytes**, for every vector of every file: tools/ant_component.py, the
   reference implementation, encodes the vector's fields and must give its
   hex, decodes the hex and must give its fields, and recomputes every key
   and tag with tools/radiant_crypto.py (the pure-Python AES-CMAC and SP
   800-108 KDF that mirror radiant_sec). A fan page 1 vector may carry
   `rounding` (target, steps, lowest): its requested speed must be the
   rounding rule's result. Section 28 (the pairing pages 60 and 61, page
   49 subpage 3, K_slot from a pairing exchange, K_auth and the page 1
   X_AUTH window tag) is checked the same way. This is the one encoder; tools/test_ecomp_vectors.py
   keeps an independent transcription of the Phase 1b kind bytes as a
   cross-check, and runs this script under unittest discover.

Exit status 0 when everything agrees, 1 otherwise. Standard library only.
"""

from __future__ import annotations

import importlib.util
import json
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
VECTORS = REPO / "tests" / "vectors" / "ecomp"

HEX = re.compile(r"^(?:[0-9A-F]{2})+$")
DEVICE_TYPE = re.compile(r"^0x[0-9A-F]{2}$")


def load_component():
    name = "ant_component"
    if name in sys.modules:
        return sys.modules[name]
    path = REPO / "tools" / "ant_component.py"
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


AC = load_component()
KIND_BY_FILE = {"common": 0, "dropper": 1, "suspension": 2, "brake": 3,
                "aero": 4, "tire": 5, "strength": 6, "shifting": 7, "fan": 8}


def check_page(kind, vec, errors):
    """One page vector (tools/test_ecomp_vectors.py calls this for the common
    pages of the Phase 1b files). `kind` is a file stem or a kind number."""
    number = KIND_BY_FILE.get(kind, kind) if isinstance(kind, str) else kind
    errors.extend(AC.check_vector(number, vec))


def check_status(vec, errors):
    """One Equipment Component Status vector."""
    errors.extend(AC.check_vector(0, vec))


def check_schema(path, doc, errors):
    for key in ("kind", "device_type", "spec", "vectors"):
        if key not in doc:
            errors.append("%s: missing top-level key %r" % (path.name, key))
            return False
    if not isinstance(doc["kind"], int) or not 0 <= doc["kind"] <= 255:
        errors.append("%s: kind is not 0-255" % path.name)
    if not DEVICE_TYPE.match(doc["device_type"]):
        errors.append("%s: device_type %r is not 0xNN" % (path.name,
                                                          doc["device_type"]))
    if not (REPO / doc["spec"]).exists():
        errors.append("%s: spec %s does not exist" % (path.name, doc["spec"]))
    for vec in doc["vectors"]:
        where = "%s: %r" % (path.name, vec.get("name"))
        for key in ("name", "section", "fields", "hex"):
            if key not in vec:
                errors.append("%s: missing %r" % (where, key))
        forms = [key for key in ("page", "gatt", "crypto") if key in vec]
        if len(forms) != 1:
            errors.append("%s: needs exactly one of page, gatt, crypto" % where)
            continue
        if not HEX.match(vec.get("hex", "")):
            errors.append("%s: hex is not upper-case pairs without spaces"
                          % where)
            continue
        if "page" in vec:
            raw = bytes.fromhex(vec["hex"])
            if len(raw) % 8 or raw[0] != vec["page"]:
                errors.append("%s: not whole 8-byte packets starting with "
                              "page %d" % (where, vec["page"]))
        if "mtu" in vec and not 23 <= vec["mtu"] <= 517:
            errors.append("%s: mtu outside 23-517" % where)
    return True


def main() -> int:
    errors = []
    files = sorted(VECTORS.glob("*.json"))
    if not files:
        print("check_ecomp_vectors: no vector files in %s" % VECTORS)
        return 1
    count = checked = 0
    for path in files:
        try:
            doc = json.loads(path.read_text(encoding="utf-8"))
        except ValueError as error:
            errors.append("%s: not JSON: %s" % (path.name, error))
            continue
        if not check_schema(path, doc, errors):
            continue
        for vec in doc["vectors"]:
            count += 1
            local = AC.check_vector(doc["kind"], vec)
            checked += 1
            errors.extend("%s: %r: %s" % (path.name, vec["name"], e)
                          for e in local)
    if errors:
        print("check_ecomp_vectors: %d problem(s)" % len(errors))
        for line in errors:
            print("  " + line)
        return 1
    print("check_ecomp_vectors: %d file(s), %d vector(s) schema-checked, %d "
          "encoded and decoded by tools/ant_component.py and agree"
          % (len(files), count, checked))
    return 0


if __name__ == "__main__":
    sys.exit(main())
