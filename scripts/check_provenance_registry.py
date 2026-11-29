#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check the provenance issuer registry (registry/provenance/) and the trust
fixture registry (tools/fixtures/provenance/registry/).

    python scripts/check_provenance_registry.py [DIR ...]

The registry is a directory of issuer metadata: one JSON file per ANT
manufacturer id, listing its roots (with validity periods and rollover
handovers), its root-signed batch certificates and host copies of its signed
revocation lists. Publishing an issuer grants no race eligibility; a
platform's policy pins roots, never this directory.

What it checks (rules: docs/provenance-registry.md):

  * strict JSON (duplicate and unknown keys refused), the schema string, and
    the file name NNNNN-slug.json against the manufacturer id;
  * every root key a valid compressed P-256 point whose key_id matches, with
    not_before < not_after, listed once across the directory;
  * manufacturer 255 (ANT's development id) is exactly the development_only
    entry, and it publishes the RadiANT demo root pinned in
    tools/ant_provenance_trust.py; no published development key appears
    under another id, as a root or a batch key;
  * every rollover decodes, names this manufacturer and an outgoing root of
    it, hands over to the root that carries it with the same validity, and
    verifies under the outgoing root and label_rollover only;
  * every batch certificate decodes (reserved values rejected), names this
    manufacturer and verifies under one of its roots and label_batch;
  * every revocation list decodes whole (a malformed entry fails the file),
    names this manufacturer, verifies under one of its roots and
    label_revoke, and no two lists from one signer share a sequence
    number (a different root may re-sign one after a rotation);
  * the schema file's key sets match the loader's, and the registry doc
    states the pinned demo root.

Standard library only, plus tools/ant_provenance*.py and radiant_p256.py.
"""

from __future__ import annotations

import json
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "tools"))

import ant_provenance_trust as trust  # noqa: E402

DIRS = (REPO / "registry" / "provenance",
        REPO / "tools" / "fixtures" / "provenance" / "registry")
SCHEMA = REPO / "registry" / "provenance" / "schema.json"
DOC = REPO / "docs" / "provenance-registry.md"


def check_schema() -> list:
    """schema.json describes the same keys the loader enforces."""
    errors = []
    try:
        schema = json.loads(SCHEMA.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        return ["%s: %s" % (SCHEMA, exc)]

    def pair(node, required, optional, where):
        props = set(node.get("properties", {}))
        req = set(node.get("required", []))
        if req != set(required):
            errors.append("%s: schema %s required %s, loader %s"
                          % (SCHEMA, where, sorted(req), sorted(required)))
        if props != set(required) | set(optional):
            errors.append("%s: schema %s properties %s, loader %s"
                          % (SCHEMA, where, sorted(props),
                             sorted(set(required) | set(optional))))
        if node.get("additionalProperties") is not False:
            errors.append("%s: schema %s must set additionalProperties false"
                          % (SCHEMA, where))

    pair(schema, trust.REGISTRY_KEYS, trust.REGISTRY_OPTIONAL, "entry")
    props = schema.get("properties", {})
    for key, req, opt in (
            ("roots", trust.REGISTRY_ROOT_KEYS, trust.REGISTRY_ROOT_OPTIONAL),
            ("batches", trust.REGISTRY_BATCH_KEYS,
             trust.REGISTRY_BATCH_OPTIONAL),
            ("revocations", trust.REGISTRY_LIST_KEYS,
             trust.REGISTRY_LIST_OPTIONAL)):
        pair(props.get(key, {}).get("items", {}), req, opt, key + "[]")
    if props.get("schema", {}).get("const") != trust.REGISTRY_SCHEMA:
        errors.append("%s: schema const is not %r"
                      % (SCHEMA, trust.REGISTRY_SCHEMA))
    return errors


def check_doc() -> list:
    try:
        text = DOC.read_text(encoding="utf-8")
    except OSError as exc:
        return ["%s: %s" % (DOC, exc)]
    missing = [v for v in (trust.DEMO_ROOT_KEY.hex(),
                           trust.DEMO_ROOT_KEY_ID.hex(),
                           trust.DEMO_ROOT_FINGERPRINT.hex())
               if v not in text]
    return ["%s does not state the pinned demo root value %s" % (DOC, v)
            for v in missing]


def main(argv=None) -> int:
    argv = sys.argv[1:] if argv is None else argv
    dirs = [Path(a) for a in argv] or list(DIRS)
    errors = trust.check_registry(*dirs)
    if not argv:
        errors += check_schema() + check_doc()
    for e in errors:
        print("ERROR: %s" % e)
    if errors:
        print("%d provenance registry error(s)" % len(errors))
        return 1
    print("provenance registry OK (%s)"
          % ", ".join(str(d.relative_to(REPO)) if d.is_relative_to(REPO)
                      else str(d) for d in dirs))
    return 0


if __name__ == "__main__":
    sys.exit(main())
