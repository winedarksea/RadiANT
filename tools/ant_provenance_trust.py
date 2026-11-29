#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Device provenance trust: registry, policy, revocation, chain and statement
checks (docs/radiant-security.md 12.1.3, 12.1.12, 12.1.13, 12.2.9).

    python -m unittest tools.test_ant_provenance_trust     (from the repo root)

Provenance package 4a-trust. It builds on the codec half in
`tools/ant_provenance.py` (package 1c) and adds what a verifier decides:

  * the registry loader and its checks (`registry/provenance/`,
    `docs/provenance-registry.md`, `scripts/check_provenance_registry.py`);
  * the policy file (the platform's pin set and its pin history, revocation
    freshness, withdrawals, and the few eligibility values the trust layer
    owns);
  * the revocation set (12.1.12 rules 1-7: four identifier kinds, scoped per
    manufacturer, accumulate only, order independent, never lapsing);
  * the chain check root -> batch -> device (12.1.3 rules 1-6, including the
    batch assurance bound and the demo root);
  * the statement check (plain, session-opening and close, 12.1.6), the root
    rollover check, and the refusal of the reserved re-key endorsement;
  * a JSON receipt recording the mode, the policy version, every revocation
    list used and every withdrawal relied on (12.2.9).

Nothing here is a session rule: no candidate generator, budgets or time
mapping (packages 4b). Nothing here imports the reference scorer, and the
scorer must never import this (tools/test_ant_race_scorer.py checks it).

Verdicts are values, not exceptions: a chain, statement, list or rollover that
fails returns a result with `accepted` False and stable reason codes. A bad
policy or registry FILE (operator error) raises `TrustConfigError`.

Times are unix seconds (u32). A root's validity period is inclusive at both
ends (`not_before <= t <= not_after`); that is this file format's rule, not a
wire rule. Revocation effective times follow 12.1.12 rule 7: an entry applies
at and after its effective time.

Standard library only, plus `ant_provenance` and `radiant_p256`.
Development-only: not constant time.
"""

from __future__ import annotations

import json
import os
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import radiant_p256 as p256  # noqa: E402

# ── The RadiANT demo root (pinned, permanently test-only) ───────────────────
#
# The demo root's PRIVATE KEY IS PUBLISHED (tools/ant_provenance_fixtures.py,
# docs/provenance-registry.md), so anyone can sign a chain through it under
# any manufacturer id and any assurance level. It is pinned here by key, not
# looked up in the registry, so no registry or policy edit can make it
# eligible: competition mode rejects every chain, revocation list and
# rollover through it (12.1.3 rule 6, 12.1.12 rule 6, 12.2.9).

DEMO_ROOT_KEY = bytes.fromhex(
    "024b4d5e716ee75fdb4f025a9c3cb82868aa4e358a3f4b715e4f35108eb4bab956")
DEMO_ROOT_KEY_ID = pv.key_id(DEMO_ROOT_KEY)
DEMO_ROOT_FINGERPRINT = pv.key_fingerprint(DEMO_ROOT_KEY)
DEVELOPMENT_MANUFACTURER = 255          # 12.1.3: 255 = development

MODE_DEMO = "demo"
MODE_COMPETITION = "competition"
MODES = (MODE_DEMO, MODE_COMPETITION)

VERDICT_VALID = "valid"
VERDICT_DEVELOPMENT = "valid development signature"
VERDICT_REJECTED = "rejected"

REGISTRY_SCHEMA = "radiant-provenance-registry/1"
POLICY_SCHEMA = "radiant-provenance-policy/1"
STATE_SCHEMA = "radiant-provenance-revocation-state/1"
RECEIPT_SCHEMA = "radiant-provenance-trust-receipt/1"

U32_MAX = 0xFFFFFFFF

# Reason codes (stable strings; receipts and tests use them).
R_MALFORMED = "malformed"
R_BATCH_UNKNOWN = "batch-unknown"
R_CERT_SIGNATURE = "cert-signature"
R_CERT_MANUFACTURER = "cert-manufacturer"
R_ASSURANCE = "assurance-above-batch"
R_PROFILES = "profiles-not-subset"
R_MODEL = "model-mismatch"
R_EQUIPMENT = "equipment-mismatch"
R_ROOT_UNKNOWN = "root-unknown"
R_ROOT_UNPINNED = "root-not-pinned"
R_ROOT_MANUFACTURER = "root-wrong-manufacturer"
R_ROOT_VALIDITY = "root-outside-validity"
R_BATCH_SIGNATURE = "batch-signature"
R_DEMO_ROOT = "demo-root-in-competition"
R_REVOKED_KEY = "revoked-device-key"
R_REVOKED_CERT = "revoked-certificate"
R_REVOKED_BATCH = "revoked-batch-key"
R_STALE = "revocation-data-stale"
R_SERVING_TYPE = "serving-type-not-permitted"
R_SIBLING_TYPE = "sibling-type-not-permitted"
R_SIBLING_SAME = "sibling-same-type-as-serving"
R_SUBTYPE = "subtype-reserved"
R_SIGNATURE = "signature"
R_CLASS = "class-not-equipment-type"
R_REKEY = "rekey-reserved-in-v1"
R_OUTGOING = "outgoing-root-not-pinned"
R_OUTGOING_VALIDITY = "outgoing-root-outside-validity"
R_UNSUPPORTED = "unsupported-version"
R_SIGNER = "signer-not-in-pin-history"
R_SIGNER_NOT_BEGUN = "signer-validity-not-begun"

# Eligibility reasons (policy, not chain validity).
E_CLASS = "class-not-permitted"
E_ASSURANCE = "assurance-below-policy"
E_NEGATIVE = "negative-statement"
E_FIRMWARE = "firmware-blocklisted"
E_DEVELOPMENT = "development-signature"


class TrustConfigError(ValueError):
    """A policy, registry or state file is not valid. Operator error, never a
    verdict on a device."""


# ── Small helpers ───────────────────────────────────────────────────────────


def _strict_pairs(pairs):
    seen = {}
    for key, value in pairs:
        if key in seen:
            raise TrustConfigError("duplicate key %r" % key)
        seen[key] = value
    return seen


def load_json(path) -> object:
    """JSON with duplicate keys refused (a duplicate hides the first value)."""
    try:
        text = Path(path).read_text(encoding="utf-8")
    except OSError as exc:
        raise TrustConfigError("%s: %s" % (path, exc)) from exc
    try:
        return json.loads(text, object_pairs_hook=_strict_pairs)
    except json.JSONDecodeError as exc:
        raise TrustConfigError("%s: not JSON: %s" % (path, exc)) from exc


def _keys(obj, what, required, optional=()):
    if not isinstance(obj, dict):
        raise TrustConfigError("%s is a JSON object" % what)
    missing = [k for k in required if k not in obj]
    if missing:
        raise TrustConfigError("%s lacks %s" % (what, ", ".join(missing)))
    unknown = sorted(set(obj) - set(required) - set(optional))
    if unknown:
        raise TrustConfigError("%s has unknown keys %s (a typo would otherwise "
                               "be silently ignored)" % (what, unknown))


def _int(obj, key, what, lo=0, hi=U32_MAX):
    value = obj[key]
    if not isinstance(value, int) or isinstance(value, bool) or \
            not lo <= value <= hi:
        raise TrustConfigError("%s %r must be an integer in %d..%d"
                               % (what, key, lo, hi))
    return value


def _str(obj, key, what):
    value = obj[key]
    if not isinstance(value, str):
        raise TrustConfigError("%s %r must be a string" % (what, key))
    return value


def _bool(obj, key, what):
    value = obj[key]
    if not isinstance(value, bool):
        raise TrustConfigError("%s %r must be true or false" % (what, key))
    return value


_HEX = re.compile(r"^(?:[0-9a-f]{2})*$")


def _hex(obj, key, what, length=None):
    text = _str(obj, key, what)
    if not _HEX.match(text):
        raise TrustConfigError("%s %r must be lower-case hex" % (what, key))
    data = bytes.fromhex(text)
    if length is not None and len(data) != length:
        raise TrustConfigError("%s %r is %d bytes, not %d"
                               % (what, key, len(data), length))
    return data


def _point(data: bytes, what: str) -> bytes:
    """A validated compressed key (12, every public key validated)."""
    try:
        pv._compressed_key(data, what)
    except pv.MalformedError as exc:
        raise TrustConfigError(str(exc)) from exc
    return data


def is_demo_root(key: bytes) -> bool:
    return bytes(key) == DEMO_ROOT_KEY


# ── Root pins (policy) ──────────────────────────────────────────────────────


@dataclass(frozen=True)
class RootPin:
    """One root in a pin set. `pinned` False keeps a root in the pin HISTORY
    (rotated out or unpinned for compromise): it then trusts no chain, but the
    revocation lists it signed still pass 12.1.12 rule 1."""

    manufacturer_id: int
    key: bytes
    not_before: int
    not_after: int
    pinned: bool = True
    note: str = ""

    def __post_init__(self):
        pv._uint(self.manufacturer_id, 16, "manufacturer id")
        pv._compressed_key(self.key, "root key")
        pv._uint(self.not_before, 32, "not_before")
        pv._uint(self.not_after, 32, "not_after")
        if self.not_before > self.not_after:
            raise pv.MalformedError("root validity ends before it begins")

    @property
    def key_id(self) -> bytes:
        return pv.key_id(self.key)

    @property
    def demo(self) -> bool:
        return is_demo_root(self.key)

    def valid_at(self, t: int) -> bool:
        return self.not_before <= t <= self.not_after

    def to_obj(self) -> dict:
        obj = {"manufacturer_id": self.manufacturer_id, "key": self.key.hex(),
               "not_before": self.not_before, "not_after": self.not_after,
               "pinned": self.pinned}
        if self.note:
            obj["note"] = self.note
        return obj

    @classmethod
    def from_obj(cls, obj, what="root") -> "RootPin":
        _keys(obj, what, ("manufacturer_id", "key", "not_before", "not_after",
                          "pinned"), ("note",))
        key = _point(_hex(obj, "key", what, pv.COMPRESSED_LEN), what + " key")
        nb = _int(obj, "not_before", what)
        na = _int(obj, "not_after", what)
        if nb > na:
            raise TrustConfigError("%s validity ends before it begins" % what)
        return cls(_int(obj, "manufacturer_id", what, 0, 0xFFFF), key, nb, na,
                   _bool(obj, "pinned", what),
                   _str(obj, "note", what) if "note" in obj else "")


# ── Policy ──────────────────────────────────────────────────────────────────


@dataclass(frozen=True)
class Withdrawal:
    """An explicit, recorded platform action lifting one revocation entry
    (12.1.12 rule 3). Receipts record every withdrawal they relied on."""

    manufacturer_id: int
    kind: int
    identifier: bytes
    reason: str

    def matches(self, mfr: int, kind: int, identifier: bytes) -> bool:
        return (self.manufacturer_id == mfr and self.kind == kind
                and self.identifier == identifier)

    def to_obj(self) -> dict:
        return {"manufacturer_id": self.manufacturer_id, "kind": self.kind,
                "identifier": self.identifier.hex(), "reason": self.reason}

    @classmethod
    def from_obj(cls, obj) -> "Withdrawal":
        what = "withdrawal"
        _keys(obj, what, ("manufacturer_id", "kind", "identifier", "reason"))
        kind = _int(obj, "kind", what, 1, 3)
        return cls(_int(obj, "manufacturer_id", what, 0, 0xFFFF), kind,
                   _hex(obj, "identifier", what, 32), _str(obj, "reason", what))


STALE_ACTIONS = ("reject", "report")
POLICY_KEYS = ("schema", "name", "version", "roots")
POLICY_OPTIONAL = ("note", "classes", "min_assurance", "accept_negative",
                   "firmware_blocklist", "revocation_min_sequence",
                   "stale_revocations", "withdrawals")


@dataclass(frozen=True)
class Policy:
    """The platform's policy file. Competition mode requires one and takes no
    trust from anywhere else (12.2.9).

    Only the trust-layer values live here today; later packages extend the
    loader with their own (unknown keys are refused, so an extension is an
    edit here, never a silently ignored key). No value here is a wire field;
    a provisional value (12.5) that lands here stays a policy value."""

    name: str
    version: str
    roots: tuple
    classes: tuple = (pv.CLASS_TRAINER, pv.CLASS_POWER_METER)
    min_assurance: int = 0
    accept_negative: bool = False
    firmware_blocklist: tuple = ()
    revocation_min_sequence: tuple = ()     # ((mfr, min sequence), ...)
    stale_revocations: str = "reject"
    withdrawals: tuple = ()
    note: str = ""

    def pins(self) -> tuple:
        return tuple(self.roots)

    def min_sequence(self, mfr: int):
        for m, seq in self.revocation_min_sequence:
            if m == mfr:
                return seq
        return None

    def to_obj(self) -> dict:
        obj = {"schema": POLICY_SCHEMA, "name": self.name,
               "version": self.version}
        if self.note:
            obj["note"] = self.note
        obj["roots"] = [r.to_obj() for r in self.roots]
        obj["classes"] = list(self.classes)
        obj["min_assurance"] = self.min_assurance
        obj["accept_negative"] = self.accept_negative
        obj["firmware_blocklist"] = [f.hex() for f in self.firmware_blocklist]
        obj["revocation_min_sequence"] = {
            str(m): s for m, s in self.revocation_min_sequence}
        obj["stale_revocations"] = self.stale_revocations
        obj["withdrawals"] = [w.to_obj() for w in self.withdrawals]
        return obj

    @classmethod
    def from_obj(cls, obj) -> "Policy":
        what = "policy"
        _keys(obj, what, POLICY_KEYS, POLICY_OPTIONAL)
        if obj["schema"] != POLICY_SCHEMA:
            raise TrustConfigError("policy schema %r; this verifier reads %r"
                                   % (obj["schema"], POLICY_SCHEMA))
        if not isinstance(obj["roots"], list):
            raise TrustConfigError("policy roots is a list")
        roots = tuple(RootPin.from_obj(r, "policy root %d" % i)
                      for i, r in enumerate(obj["roots"]))
        seen = set()
        for r in roots:
            if r.key in seen:
                raise TrustConfigError("root %s is listed twice"
                                       % r.key_id.hex())
            seen.add(r.key)
        kw = {}
        if "classes" in obj:
            classes = obj["classes"]
            if not isinstance(classes, list) or not all(
                    isinstance(c, int) and not isinstance(c, bool)
                    and c in pv.DEFINED_CLASSES for c in classes):
                raise TrustConfigError("policy classes are defined classes "
                                       "%s" % (pv.DEFINED_CLASSES,))
            kw["classes"] = tuple(classes)
        if "min_assurance" in obj:
            kw["min_assurance"] = _int(obj, "min_assurance", what, 0,
                                       pv.ASSURANCE_MAX)
        if "accept_negative" in obj:
            kw["accept_negative"] = _bool(obj, "accept_negative", what)
        if "firmware_blocklist" in obj:
            lst = obj["firmware_blocklist"]
            if not isinstance(lst, list):
                raise TrustConfigError("firmware_blocklist is a list")
            kw["firmware_blocklist"] = tuple(
                _hex({"f": f}, "f", "firmware id", 8) for f in lst)
        if "revocation_min_sequence" in obj:
            seqs = obj["revocation_min_sequence"]
            if not isinstance(seqs, dict):
                raise TrustConfigError("revocation_min_sequence maps a "
                                       "manufacturer id to a sequence")
            out = []
            for k in seqs:
                if not re.fullmatch(r"[0-9]+", k) or int(k) > 0xFFFF:
                    raise TrustConfigError("revocation_min_sequence key %r is "
                                           "a manufacturer id" % k)
                out.append((int(k), _int(seqs, k, "minimum sequence")))
            kw["revocation_min_sequence"] = tuple(sorted(out))
        if "stale_revocations" in obj:
            action = _str(obj, "stale_revocations", what)
            if action not in STALE_ACTIONS:
                raise TrustConfigError("stale_revocations is one of %s"
                                       % (STALE_ACTIONS,))
            kw["stale_revocations"] = action
        if "withdrawals" in obj:
            if not isinstance(obj["withdrawals"], list):
                raise TrustConfigError("withdrawals is a list")
            kw["withdrawals"] = tuple(Withdrawal.from_obj(w)
                                      for w in obj["withdrawals"])
        if "note" in obj:
            kw["note"] = _str(obj, "note", what)
        return cls(_str(obj, "name", what), _str(obj, "version", what), roots,
                   **kw)

    @classmethod
    def load(cls, path) -> "Policy":
        return cls.from_obj(load_json(path))


# ── Registry ────────────────────────────────────────────────────────────────

REGISTRY_KEYS = ("schema", "manufacturer_id", "manufacturer",
                 "development_only", "roots", "batches", "revocations")
REGISTRY_OPTIONAL = ("note",)
REGISTRY_ROOT_KEYS = ("key", "key_id", "not_before", "not_after")
REGISTRY_ROOT_OPTIONAL = ("rollover", "note")
REGISTRY_BATCH_KEYS = ("cert",)
REGISTRY_BATCH_OPTIONAL = ("note",)
REGISTRY_LIST_KEYS = ("list",)
REGISTRY_LIST_OPTIONAL = ("note",)
REGISTRY_FILE = re.compile(r"^(\d{5})-[a-z0-9][a-z0-9-]*\.json$")
REGISTRY_SKIP = ("schema.json",)


@dataclass(frozen=True)
class RegistryRoot:
    manufacturer_id: int
    key: bytes
    not_before: int
    not_after: int
    rollover: bytes = b""        # the handover signed by the predecessor
    note: str = ""

    @property
    def key_id(self) -> bytes:
        return pv.key_id(self.key)

    def pin(self) -> RootPin:
        return RootPin(self.manufacturer_id, self.key, self.not_before,
                       self.not_after, True, self.note)


@dataclass(frozen=True)
class RegistryEntry:
    """One manufacturer's file. Publishing it grants no eligibility."""

    path: str
    manufacturer_id: int
    manufacturer: str
    development_only: bool
    roots: tuple
    batches: tuple               # pv.Certificate (batch=True)
    revocations: tuple           # raw list bytes (host copies)
    note: str = ""


def parse_registry_entry(obj, path="<registry>") -> RegistryEntry:
    """Strict structural parse of one registry file (no signature checks:
    `check_registry` does those)."""
    what = os.path.basename(str(path))
    _keys(obj, what, REGISTRY_KEYS, REGISTRY_OPTIONAL)
    if obj["schema"] != REGISTRY_SCHEMA:
        raise TrustConfigError("%s: schema %r; this verifier reads %r"
                               % (what, obj["schema"], REGISTRY_SCHEMA))
    mfr = _int(obj, "manufacturer_id", what, 0, 0xFFFF)
    for key in ("roots", "batches", "revocations"):
        if not isinstance(obj[key], list):
            raise TrustConfigError("%s: %s is a list" % (what, key))
    roots = []
    for i, r in enumerate(obj["roots"]):
        w = "%s root %d" % (what, i)
        _keys(r, w, REGISTRY_ROOT_KEYS, REGISTRY_ROOT_OPTIONAL)
        key = _point(_hex(r, "key", w, pv.COMPRESSED_LEN), w + " key")
        if _hex(r, "key_id", w, 8) != pv.key_id(key):
            raise TrustConfigError("%s: key_id is not SHA-256(key)[0..7]" % w)
        nb, na = _int(r, "not_before", w), _int(r, "not_after", w)
        if nb > na:
            raise TrustConfigError("%s: validity ends before it begins" % w)
        rollover = _hex(r, "rollover", w, pv.ROLLOVER_LEN) \
            if "rollover" in r else b""
        roots.append(RegistryRoot(mfr, key, nb, na, rollover,
                                  _str(r, "note", w) if "note" in r else ""))
    batches = []
    for i, b in enumerate(obj["batches"]):
        w = "%s batch %d" % (what, i)
        _keys(b, w, REGISTRY_BATCH_KEYS, REGISTRY_BATCH_OPTIONAL)
        try:
            batches.append(pv.Certificate.decode(
                _hex(b, "cert", w, pv.CERT_LEN), batch=True))
        except pv.MalformedError as exc:
            raise TrustConfigError("%s: %s" % (w, exc)) from exc
    lists = []
    for i, entry in enumerate(obj["revocations"]):
        w = "%s revocation list %d" % (what, i)
        _keys(entry, w, REGISTRY_LIST_KEYS, REGISTRY_LIST_OPTIONAL)
        lists.append(_hex(entry, "list", w))
    return RegistryEntry(str(path), mfr, _str(obj, "manufacturer", what),
                         _bool(obj, "development_only", what), tuple(roots),
                         tuple(batches), tuple(lists),
                         _str(obj, "note", what) if "note" in obj else "")


def registry_files(directory) -> list:
    directory = Path(directory)
    if not directory.is_dir():
        raise TrustConfigError("registry directory %s does not exist"
                               % directory)
    return sorted(p for p in directory.iterdir()
                  if p.suffix == ".json" and p.name not in REGISTRY_SKIP)


@dataclass(frozen=True)
class Registry:
    entries: tuple

    @classmethod
    def load(cls, *directories) -> "Registry":
        entries = []
        for d in directories:
            for path in registry_files(d):
                entries.append(parse_registry_entry(load_json(path), path))
        return cls(tuple(entries))

    def roots(self) -> tuple:
        return tuple(r for e in self.entries for r in e.roots)

    def batches(self) -> tuple:
        return tuple(b for e in self.entries for b in e.batches)

    def revocation_lists(self) -> tuple:
        return tuple(lst for e in self.entries for lst in e.revocations)


def check_registry(*directories) -> list:
    """Every rule `scripts/check_provenance_registry.py` enforces. Returns
    error strings (empty = clean). Rules: docs/provenance-registry.md."""
    errors = []
    entries = []
    for d in directories:
        try:
            files = registry_files(d)
        except TrustConfigError as exc:
            errors.append(str(exc))
            continue
        for path in files:
            m = REGISTRY_FILE.match(path.name)
            if not m:
                errors.append("%s: file name is NNNNN-slug.json (the "
                              "manufacturer id in five digits)" % path)
            try:
                entry = parse_registry_entry(load_json(path), path)
            except TrustConfigError as exc:
                errors.append("%s: %s" % (path, exc))
                continue
            if m and int(m.group(1)) != entry.manufacturer_id:
                errors.append("%s: file name says manufacturer %s, the file "
                              "says %d" % (path, m.group(1),
                                           entry.manufacturer_id))
            entries.append((Path(d), entry))
    seen_mfr = {}
    seen_key = {}
    for d, e in entries:
        where = e.path
        if (d, e.manufacturer_id) in seen_mfr:
            errors.append("%s: manufacturer %d already has %s"
                          % (where, e.manufacturer_id,
                             seen_mfr[(d, e.manufacturer_id)]))
        seen_mfr[(d, e.manufacturer_id)] = where
        dev = e.manufacturer_id == DEVELOPMENT_MANUFACTURER
        if e.development_only != dev:
            errors.append("%s: development_only must be %s for manufacturer "
                          "%d (255 is ANT's development id)"
                          % (where, str(dev).lower(), e.manufacturer_id))
        if not e.roots:
            errors.append("%s: lists no root" % where)
        roots_by_id = {}
        for r in e.roots:
            other = seen_key.get((d, r.key))
            if other:
                errors.append("%s: root %s is already listed in %s"
                              % (where, r.key_id.hex(), other))
            seen_key[(d, r.key)] = where
            if r.key_id in roots_by_id:
                errors.append("%s: two roots share key id %s"
                              % (where, r.key_id.hex()))
            roots_by_id[r.key_id] = r
            if is_demo_root(r.key) and not dev:
                errors.append("%s: the RadiANT demo root is listed under "
                              "manufacturer %d; it belongs to 255 only"
                              % (where, e.manufacturer_id))
        if dev and DEMO_ROOT_KEY_ID not in roots_by_id:
            errors.append("%s: the development entry must publish the RadiANT "
                          "demo root %s" % (where, DEMO_ROOT_KEY.hex()))
        for r in e.roots:
            if not r.rollover:
                continue
            try:
                ro = pv.Rollover.decode(r.rollover)
            except pv.MalformedError as exc:
                errors.append("%s: root %s rollover: %s"
                              % (where, r.key_id.hex(), exc))
                continue
            prev = roots_by_id.get(ro.outgoing_key_id)
            problems = []
            if ro.manufacturer_id != e.manufacturer_id:
                problems.append("names manufacturer %d" % ro.manufacturer_id)
            if ro.successor_pub != r.key:
                problems.append("successor is not this root")
            if (ro.not_before, ro.not_after) != (r.not_before, r.not_after):
                problems.append("validity differs from the root's")
            if prev is None:
                problems.append("outgoing key id %s is not a root of this "
                                "manufacturer" % ro.outgoing_key_id.hex())
            elif prev.key == r.key:
                problems.append("a root cannot hand over to itself")
            elif not ro.verify(prev.key):
                problems.append("signature does not verify under the outgoing "
                                "root and label_rollover")
            for p in problems:
                errors.append("%s: root %s rollover %s"
                              % (where, r.key_id.hex(), p))
        for i, b in enumerate(e.batches):
            tag = "%s: batch %d (%s)" % (where, i,
                                         pv.key_id(b.public_key).hex())
            if b.manufacturer_id != e.manufacturer_id:
                errors.append("%s names manufacturer %d"
                              % (tag, b.manufacturer_id))
            root = roots_by_id.get(b.issuer_key_id)
            if root is None:
                errors.append("%s: issuer %s is not a root of this "
                              "manufacturer" % (tag, b.issuer_key_id.hex()))
            elif not b.verify(root.key):
                errors.append("%s: signature does not verify under root %s "
                              "and label_batch" % (tag, root.key_id.hex()))
        sequences = {}
        for i, raw in enumerate(e.revocations):
            tag = "%s: revocation list %d" % (where, i)
            try:
                lst = pv.RevocationList.decode(raw)
            except pv.ProvenanceError as exc:
                errors.append("%s: %s" % (tag, exc))
                continue
            if lst.manufacturer_id != e.manufacturer_id:
                errors.append("%s names manufacturer %d"
                              % (tag, lst.manufacturer_id))
            root = roots_by_id.get(lst.signer_key_id)
            if root is None:
                errors.append("%s: signer %s is not a root of this "
                              "manufacturer" % (tag, lst.signer_key_id.hex()))
            elif not lst.verify(root.key):
                errors.append("%s: signature does not verify under root %s "
                              "and label_revoke" % (tag, root.key_id.hex()))
            if lst.sequence in sequences:
                errors.append("%s: sequence %d repeats list %d"
                              % (tag, lst.sequence, sequences[lst.sequence]))
            sequences[lst.sequence] = i
    return errors


# ── Revocation set (12.1.12) ────────────────────────────────────────────────


@dataclass(frozen=True)
class AppliedList:
    manufacturer_id: int
    sequence: int
    issued: int
    signer_key_id: bytes
    list_hash: bytes             # SHA-256 of the encoded list
    first_applied: int
    entries: tuple               # ((kind, effective, identifier), ...) kinds 1..3
    data: bytes

    def to_receipt(self) -> dict:
        return {"manufacturer_id": self.manufacturer_id,
                "sequence": self.sequence, "issued": self.issued,
                "signer_key_id": self.signer_key_id.hex(),
                "list_hash": self.list_hash.hex(),
                "first_applied": self.first_applied}


@dataclass(frozen=True)
class ApplyOutcome:
    """`status`: applied | already-applied | ignored | rejected."""

    status: str
    reasons: tuple = ()
    reported: tuple = ()
    applied: AppliedList | None = None

    @property
    def accepted(self) -> bool:
        return self.status in ("applied", "already-applied")


def _peek_header(data: bytes):
    """version, manufacturer id, signer key id from the raw header, so an
    outcome can name the signer even when the body is malformed."""
    if len(data) < pv.REVOCATION_HEADER_LEN:
        return None
    return data[0], pv._rd(data, 1, 2), data[11:19]


class RevocationSet:
    """The verifier's revocation set: the union of the kind 1-3 entries of
    every list that passed rule 1 (12.1.12 rule 3). Nothing un-revokes, and
    nothing lapses; a list's acceptance depends on the pin history and the
    verifier's clock only, never on another list, so the order lists arrive
    in never changes the set."""

    def __init__(self, pin_history, mode: str = MODE_COMPETITION):
        if mode not in MODES:
            raise ValueError("mode is one of %s" % (MODES,))
        self.mode = mode
        self.pin_history = tuple(pin_history)
        self._lists = {}             # list_hash -> AppliedList
        self.reported = []           # human-readable reports, in order
        self.root_reports = []       # kind 4: (mfr, root key id, eff, seq)

    # The list as applied, in a canonical order.
    @property
    def lists(self) -> tuple:
        return tuple(sorted(self._lists.values(),
                            key=lambda a: (a.manufacturer_id, a.sequence,
                                           a.list_hash)))

    def snapshot(self) -> frozenset:
        """The revocation set itself, for comparing two verifiers."""
        return frozenset((a.manufacturer_id, kind, ident, eff)
                         for a in self._lists.values()
                         for kind, eff, ident in a.entries)

    def entries_for(self, mfr: int):
        """(kind, effective, identifier, AppliedList) for one manufacturer
        (rule 2: a list's entries apply only under its manufacturer id)."""
        for a in self.lists:
            if a.manufacturer_id != mfr:
                continue
            for kind, eff, ident in a.entries:
                yield kind, eff, ident, a

    def max_sequence(self, mfr: int):
        seqs = [a.sequence for a in self._lists.values()
                if a.manufacturer_id == mfr]
        return max(seqs) if seqs else None

    def _signers(self, mfr: int, key_id: bytes):
        return [p for p in self.pin_history
                if p.manufacturer_id == mfr and p.key_id == key_id]

    def apply(self, data, now: int, *, first_applied: int | None = None
              ) -> ApplyOutcome:
        """Apply one encoded list on the verifier's clock `now` (rule 1).
        `first_applied` restores a recorded application time (state file)."""
        data = bytes(data)
        pv._uint(now, 32, "verifier clock")
        head = _peek_header(data)
        if head is None:
            return self._out("rejected", (R_MALFORMED,), "list shorter than "
                             "its header")
        version, mfr, signer_id = head
        if version != 1:
            # Rule 1: a list whose version is not 1 is ignored and reported.
            return self._out("ignored", (R_UNSUPPORTED,),
                             "revocation list version %d (manufacturer %d) "
                             "ignored" % (version, mfr))
        signers = self._signers(mfr, signer_id)
        try:
            lst = pv.RevocationList.decode(data)
        except pv.MalformedError as exc:
            # A malformed entry rejects the list whole, and it is reported
            # with whether its signature held (a bad signer or a bug).
            sig_ok = any(pv.verify(p.key, pv.LABELS["label_revoke"]
                                   + data[:-pv.SIG_LEN], data[-pv.SIG_LEN:])
                         for p in signers) if len(data) > pv.SIG_LEN else False
            return self._out("rejected", (R_MALFORMED,),
                             "revocation list from manufacturer %d signer %s "
                             "rejected whole: %s (signature %s)"
                             % (mfr, signer_id.hex(), exc,
                                "valid" if sig_ok else "not valid"))
        if not signers:
            return self._out("ignored", (R_SIGNER,),
                             "revocation list seq %d: signer %s was never "
                             "pinned for manufacturer %d"
                             % (lst.sequence, signer_id.hex(), mfr))
        reasons = []
        for pin in signers:
            if pin.demo and self.mode == MODE_COMPETITION:
                reasons.append(R_DEMO_ROOT)     # rule 6
                continue
            if pin.not_before > now:
                reasons.append(R_SIGNER_NOT_BEGUN)
                continue
            if not lst.verify(pin.key):
                reasons.append(R_SIGNATURE)
                continue
            return self._accept(lst, data, now if first_applied is None
                                else first_applied)
        return self._out("ignored", tuple(dict.fromkeys(reasons)),
                         "revocation list seq %d from manufacturer %d "
                         "ignored: %s" % (lst.sequence, mfr,
                                          ", ".join(dict.fromkeys(reasons))))

    def _out(self, status, reasons, message):
        self.reported.append(message)
        return ApplyOutcome(status, tuple(reasons), (message,))

    def _accept(self, lst: pv.RevocationList, data: bytes, when: int):
        digest = p256.sha256(data)
        reported = []
        kept = []
        roots = []
        for e in lst.entries:
            if e.kind == pv.REVOKE_ROOT_KEY_ID:
                # Rule 4: reported to the platform, never applied by a list.
                roots.append((lst.manufacturer_id, bytes(e.identifier[:8]),
                              e.effective, lst.sequence))
                reported.append("manufacturer %d list seq %d names root %s "
                                "(kind 4, effective %d): reported, not "
                                "applied; unpinning is the platform's"
                                % (lst.manufacturer_id, lst.sequence,
                                   e.identifier[:8].hex(), e.effective))
            elif e.known:
                kept.append((e.kind, e.effective, bytes(e.identifier)))
            else:
                reported.append("manufacturer %d list seq %d entry kind %d "
                                "is unknown: skipped"
                                % (lst.manufacturer_id, lst.sequence, e.kind))
        if digest in self._lists:
            return ApplyOutcome("already-applied", (), (),
                                self._lists[digest])
        applied = AppliedList(lst.manufacturer_id, lst.sequence, lst.issued,
                              bytes(lst.signer_key_id), digest, when,
                              tuple(kept), data)
        self._lists[digest] = applied
        self.root_reports.extend(roots)
        self.reported.extend(reported)
        return ApplyOutcome("applied", (), tuple(reported), applied)

    # State file: what was applied and when it was first applied.
    def to_obj(self) -> dict:
        return {"schema": STATE_SCHEMA,
                "lists": [{"list": a.data.hex(),
                           "first_applied": a.first_applied}
                          for a in self.lists]}

    def restore(self, obj) -> list:
        """Re-apply a state file's lists at their recorded times."""
        _keys(obj, "revocation state", ("schema", "lists"))
        if obj["schema"] != STATE_SCHEMA:
            raise TrustConfigError("state schema %r" % obj["schema"])
        outcomes = []
        for i, item in enumerate(obj["lists"]):
            w = "state list %d" % i
            _keys(item, w, ("list", "first_applied"))
            when = _int(item, "first_applied", w)
            outcomes.append(self.apply(_hex(item, "list", w), when,
                                       first_applied=when))
        return outcomes


# ── Results ─────────────────────────────────────────────────────────────────


@dataclass
class ChainResult:
    accepted: bool
    verdict: str
    reasons: tuple = ()
    details: tuple = ()
    development: bool = False
    cert: pv.Certificate | None = None
    batch: pv.Certificate | None = None
    root: RootPin | None = None
    race_time: int = 0
    revocation_lists: tuple = ()
    withdrawals_relied_on: tuple = ()
    reported: tuple = ()

    @property
    def key_fingerprint(self) -> bytes | None:
        return pv.key_fingerprint(self.cert.public_key) if self.cert else None

    def to_obj(self) -> dict:
        obj = {"accepted": self.accepted, "verdict": self.verdict,
               "reasons": list(self.reasons), "details": list(self.details),
               "development": self.development, "race_time": self.race_time}
        if self.cert is not None:
            obj["cert_hash"] = self.cert.hash().hex()
            obj["key_fingerprint"] = self.key_fingerprint.hex()
            obj["manufacturer_id"] = self.cert.manufacturer_id
            obj["serial"] = self.cert.serial
            obj["assurance"] = self.cert.assurance
            obj["equipment_type"] = self.cert.equipment_type
            obj["permitted_profiles"] = self.cert.profiles
        if self.batch is not None:
            obj["batch_key_id"] = pv.key_id(self.batch.public_key).hex()
            obj["batch_hash"] = self.batch.hash().hex()
        if self.root is not None:
            obj["root_key_id"] = self.root.key_id.hex()
        obj["revocation_lists"] = [a.to_receipt()
                                   for a in self.revocation_lists]
        obj["withdrawals_relied_on"] = [w.to_obj()
                                        for w in self.withdrawals_relied_on]
        obj["reported"] = list(self.reported)
        return obj


@dataclass
class StatementResult:
    valid: bool
    reasons: tuple = ()
    details: tuple = ()
    subtype: int | None = None
    negative: bool = False
    statement: object = None
    statement_hash: bytes = b""

    def to_obj(self) -> dict:
        obj = {"valid": self.valid, "reasons": list(self.reasons),
               "details": list(self.details), "subtype": self.subtype,
               "negative": self.negative}
        if self.statement_hash:
            obj["statement_hash"] = self.statement_hash.hex()
        if self.statement is not None:
            m = self.statement.manifest
            obj["manifest"] = {
                "class": m.cls, "vouch": m.vouch, "source": m.source,
                "boot_counter": m.boot_counter,
                "statement_counter": m.statement_counter,
                "firmware_id": m.firmware.encode().hex(), "tick": m.tick,
                "accumulator": m.accumulator,
                "sibling": m.sibling.encode().hex()}
        return obj


@dataclass
class SimpleResult:
    accepted: bool
    reasons: tuple = ()
    details: tuple = ()
    obj: object = None

    def to_obj(self) -> dict:
        return {"accepted": self.accepted, "reasons": list(self.reasons),
                "details": list(self.details)}


def _profile_bit(devtype: int):
    return pv.PROFILE_DEVICE_TYPES.get(devtype)


def channel_permitted(cert: pv.Certificate, devtype: int) -> bool:
    """A device type is in the certificate's permitted-profile set."""
    bit = _profile_bit(devtype)
    return bit is not None and bool(cert.profiles & (1 << bit))


def check_channels(cert: pv.Certificate, serving: pv.ChannelId | None,
                   sibling: pv.ChannelId | None = None) -> list:
    """12.1.5: the serving type is permitted; a non-zero sibling is permitted
    and differs from the serving type."""
    reasons = []
    if serving is not None and not channel_permitted(cert, serving.devtype):
        reasons.append(R_SERVING_TYPE)
    if sibling is not None and not sibling.is_zero():
        if not channel_permitted(cert, sibling.devtype):
            reasons.append(R_SIBLING_TYPE)
        if serving is not None and sibling.devtype == serving.devtype:
            reasons.append(R_SIBLING_SAME)
    return reasons


# ── The trust context: mode, pins, batches, revocations ─────────────────────


class TrustContext:
    """What one verifier trusts.

    * Competition mode requires a policy and takes its pins from the policy
      alone; batch certificates and revocation lists still come from the
      registry (root-signed, so the registry is only the courier) and from
      `extra_batches` / `apply_revocations()`.
    * Demo mode trusts the registry's roots, the policy's (if one is given)
      and the demo root, and reports a demo-root chain as "valid development
      signature". Nothing in demo mode is eligible.
    """

    def __init__(self, mode: str, *, policy: Policy | None = None,
                 registry: Registry | None = None, extra_batches=(),
                 revocations: RevocationSet | None = None):
        if mode not in MODES:
            raise TrustConfigError("mode is one of %s" % (MODES,))
        if mode == MODE_COMPETITION and policy is None:
            raise TrustConfigError("competition mode requires an explicit "
                                   "policy file (12.2.9)")
        self.mode = mode
        self.policy = policy
        self.registry = registry or Registry(())
        pins = list(policy.pins()) if policy else []
        if mode == MODE_DEMO:
            known = {p.key for p in pins}
            for r in self.registry.roots():
                if r.key not in known:
                    pins.append(r.pin())
                    known.add(r.key)
            if DEMO_ROOT_KEY not in known:
                pins.append(RootPin(DEVELOPMENT_MANUFACTURER, DEMO_ROOT_KEY,
                                    0, U32_MAX, True, "pinned demo root"))
        self.pins = tuple(pins)
        self.batches = tuple(self.registry.batches()) + tuple(extra_batches)
        self.revocations = revocations or RevocationSet(self.pins, mode)

    @property
    def competition(self) -> bool:
        return self.mode == MODE_COMPETITION

    def apply_revocations(self, lists, now: int) -> list:
        return [self.revocations.apply(data, now) for data in lists]

    def apply_registry_revocations(self, now: int) -> list:
        return self.apply_revocations(self.registry.revocation_lists(), now)

    # ── 12.1.3 chain ────────────────────────────────────────────────────────

    def check_chain(self, cert, race_time: int, *,
                    serving: pv.ChannelId | None = None,
                    sibling: pv.ChannelId | None = None) -> ChainResult:
        """Rules 1-6 of 12.1.3 at server race time `race_time`. `cert` is the
        120-byte certificate (or a decoded device Certificate)."""
        pv._uint(race_time, 32, "race time")
        if isinstance(cert, pv.Certificate):
            if cert.batch:
                return self._reject((R_MALFORMED,), "a batch certificate is "
                                    "not a device certificate", race_time)
            try:
                cert = pv.Certificate.decode(cert.encode())
            except pv.MalformedError as exc:
                return self._reject((R_MALFORMED,), str(exc), race_time)
        else:
            try:
                cert = pv.Certificate.decode(cert)
            except pv.MalformedError as exc:
                return self._reject((R_MALFORMED,), str(exc), race_time)

        batches = [b for b in self.batches
                   if pv.key_id(b.public_key) == cert.issuer_key_id]
        if not batches:
            return self._reject((R_BATCH_UNKNOWN,),
                                "no batch certificate for issuer key id %s"
                                % cert.issuer_key_id.hex(), race_time, cert)
        reasons, details = [], []
        for batch in batches:
            r = self._device_under_batch(cert, batch)
            if r:
                reasons += r
                continue
            roots = [p for p in self.pins if p.key_id == batch.issuer_key_id]
            if batch.issuer_key_id == DEMO_ROOT_KEY_ID and \
                    not any(p.demo for p in roots):
                # The demo root is pinned in this file, not in any policy, so
                # a chain through it is named as such in every mode.
                roots.append(RootPin(DEVELOPMENT_MANUFACTURER, DEMO_ROOT_KEY,
                                     0, U32_MAX, True, "pinned demo root"))
            if not roots:
                reasons.append(R_ROOT_UNKNOWN)
                details.append("batch %s: issuer %s is not in the pin set"
                               % (pv.key_id(batch.public_key).hex(),
                                  batch.issuer_key_id.hex()))
                continue
            for root in roots:
                r = self._batch_under_root(batch, root, race_time)
                if r:
                    reasons += r
                    continue
                return self._finish(cert, batch, root, race_time, serving,
                                    sibling)
        reasons = tuple(dict.fromkeys(reasons))
        return self._reject(reasons, "; ".join(details) or "no valid chain: "
                            + ", ".join(reasons), race_time, cert)

    def _device_under_batch(self, cert, batch) -> list:
        """Rule 3."""
        if not cert.verify(batch.public_key):
            return [R_CERT_SIGNATURE]
        out = []
        if cert.manufacturer_id != batch.manufacturer_id:
            out.append(R_CERT_MANUFACTURER)
        if cert.assurance > batch.assurance:
            out.append(R_ASSURANCE)
        if cert.profiles & ~batch.profiles:
            out.append(R_PROFILES)
        if batch.model != 0 and cert.model != batch.model:
            out.append(R_MODEL)
        if batch.equipment_type != 0 and \
                cert.equipment_type != batch.equipment_type:
            out.append(R_EQUIPMENT)
        return out

    def _batch_under_root(self, batch, root: RootPin, race_time) -> list:
        """Rules 1, 2, 5 (pin) and 6."""
        if root.demo and self.competition:
            return [R_DEMO_ROOT]
        out = []
        if not root.pinned:
            out.append(R_ROOT_UNPINNED)
        if root.manufacturer_id != batch.manufacturer_id:
            out.append(R_ROOT_MANUFACTURER)
        if not root.valid_at(race_time):
            out.append(R_ROOT_VALIDITY)
        if not batch.verify(root.key):
            out.append(R_BATCH_SIGNATURE)
        return out

    def _finish(self, cert, batch, root, race_time, serving, sibling):
        """Rule 5 (revocations), freshness policy, channel types."""
        mfr = cert.manufacturer_id
        fingerprint = pv.key_fingerprint(cert.public_key)
        chash = cert.hash()
        batch_id = pv.key_id(batch.public_key)
        wanted = {pv.REVOKE_FINGERPRINT: (fingerprint, R_REVOKED_KEY),
                  pv.REVOKE_CERT_HASH: (chash, R_REVOKED_CERT),
                  pv.REVOKE_BATCH_KEY_ID: (batch_id + bytes(24),
                                           R_REVOKED_BATCH)}
        withdrawals = self.policy.withdrawals if self.policy else ()
        reasons, details, relied, reported = [], [], [], []
        for kind, eff, ident, applied in self.revocations.entries_for(mfr):
            target = wanted.get(kind)
            if target is None or ident != target[0]:
                continue
            lifted = [w for w in withdrawals if w.matches(mfr, kind, ident)]
            if lifted:
                if eff <= race_time:
                    relied.extend(w for w in lifted if w not in relied)
                continue
            if eff <= race_time:                # rule 7
                reasons.append(target[1])
                details.append("%s by manufacturer %d list seq %d, effective "
                               "%d" % (target[1], mfr, applied.sequence, eff))
        for rmfr, rid, eff, seq in self.revocations.root_reports:
            if rmfr == mfr and rid == root.key_id:
                reported.append("manufacturer %d list seq %d names this "
                                "chain's root %s (kind 4, effective %d): "
                                "reported, not applied" % (mfr, seq,
                                                           rid.hex(), eff))
        if self.policy is not None:
            need = self.policy.min_sequence(mfr)
            have = self.revocations.max_sequence(mfr)
            if need is not None and (have is None or have < need):
                msg = ("revocation data for manufacturer %d is stale: newest "
                       "applied sequence %s, policy requires %d"
                       % (mfr, have, need))
                if self.policy.stale_revocations == "reject":
                    reasons.append(R_STALE)
                    details.append(msg)
                else:
                    reported.append(msg)
        reasons += check_channels(cert, serving, sibling)
        used = tuple(a for a in self.revocations.lists
                     if a.manufacturer_id == mfr)
        development = root.demo
        if reasons:
            return ChainResult(False, VERDICT_REJECTED,
                               tuple(dict.fromkeys(reasons)), tuple(details),
                               development, cert, batch, root, race_time,
                               used, tuple(relied), tuple(reported))
        return ChainResult(True, VERDICT_DEVELOPMENT if development
                           else VERDICT_VALID, (), tuple(details),
                           development, cert, batch, root, race_time, used,
                           tuple(relied), tuple(reported))

    def _reject(self, reasons, detail, race_time, cert=None) -> ChainResult:
        return ChainResult(False, VERDICT_REJECTED, tuple(reasons), (detail,),
                           False, cert, None, None, race_time)

    # ── 12.1.12 rollover ────────────────────────────────────────────────────

    def check_rollover(self, data, now: int) -> SimpleResult:
        """The registry's rollover check, on the verifier's clock `now`."""
        try:
            ro = pv.Rollover.decode(bytes(data))
        except pv.MalformedError as exc:
            return SimpleResult(False, (R_MALFORMED,), (str(exc),))
        outgoing = [p for p in self.pins
                    if p.key_id == ro.outgoing_key_id and p.pinned
                    and p.manufacturer_id == ro.manufacturer_id]
        if not outgoing:
            return SimpleResult(False, (R_OUTGOING,),
                                ("outgoing root %s is not pinned for "
                                 "manufacturer %d" % (ro.outgoing_key_id.hex(),
                                                      ro.manufacturer_id),), ro)
        reasons = []
        for pin in outgoing:
            if pin.demo and self.competition:
                reasons.append(R_DEMO_ROOT)
            elif not pin.valid_at(now):
                reasons.append(R_OUTGOING_VALIDITY)
            elif not ro.verify(pin.key):
                reasons.append(R_SIGNATURE)
            else:
                return SimpleResult(True, (), ("successor %s verified"
                                               % pv.key_id(ro.successor_pub)
                                               .hex(),), ro)
        return SimpleResult(False, tuple(dict.fromkeys(reasons)), (), ro)

    # ── 12.1.6 statements ───────────────────────────────────────────────────

    def check_statement(self, cert, serving: pv.ChannelId, subtype: int,
                        obj, **held) -> StatementResult:
        return check_statement(cert, serving, subtype, obj, **held)

    # ── Eligibility (policy) ────────────────────────────────────────────────

    def eligibility(self, chain: ChainResult,
                    statement: StatementResult | None = None) -> list:
        """Policy reasons a VALID chain (and statement) is not eligible."""
        out = []
        if self.mode != MODE_COMPETITION or chain.development:
            out.append(E_DEVELOPMENT)
        pol = self.policy
        if pol is None or chain.cert is None:
            return out
        if chain.cert.assurance < pol.min_assurance:
            out.append(E_ASSURANCE)
        if statement is not None and statement.statement is not None:
            m = statement.statement.manifest
            if m.cls not in pol.classes:
                out.append(E_CLASS)
            if statement.negative and not pol.accept_negative:
                out.append(E_NEGATIVE)
            if m.firmware.encode() in pol.firmware_blocklist:
                out.append(E_FIRMWARE)
        return out

    # ── Receipt ─────────────────────────────────────────────────────────────

    def receipt(self, *, chain: ChainResult | None = None,
                statement: StatementResult | None = None,
                rollover: SimpleResult | None = None,
                eligibility: list | None = None) -> dict:
        obj = {"receipt": RECEIPT_SCHEMA, "mode": self.mode,
               "policy": ({"name": self.policy.name,
                           "version": self.policy.version}
                          if self.policy else None),
               "revocation_lists": [a.to_receipt()
                                    for a in self.revocations.lists],
               "reported": list(self.revocations.reported)}
        if chain is not None:
            obj["chain"] = chain.to_obj()
        if statement is not None:
            obj["statement"] = statement.to_obj()
        if rollover is not None:
            obj["rollover"] = rollover.to_obj()
        if eligibility is not None:
            obj["eligible"] = not eligibility
            obj["ineligible_reasons"] = list(eligibility)
        return obj


# ── 12.1.6 statement check (needs only the certificate) ─────────────────────


def check_statement(cert, serving: pv.ChannelId, subtype: int, obj, *,
                    nonce: bytes | None = None,
                    verifier_pub_xy: bytes | None = None,
                    context_hash: bytes | None = None,
                    open_hash: bytes | None = None) -> StatementResult:
    """Verify one statement object under a certificate's device key, with the
    fields the verifier holds and never receives (12.1.6): the nonce (plain),
    its own key and the context hash (opening), the opening-statement hash
    (close). The label, subtype and op are rebuilt from the subtype asked for,
    never read from the object, so one subtype cannot stand in for another.

    Does NOT judge the chain: call `TrustContext.check_chain` for that."""
    if not isinstance(cert, pv.Certificate):
        try:
            cert = pv.Certificate.decode(cert)
        except pv.MalformedError as exc:
            return StatementResult(False, (R_MALFORMED,), (str(exc),), subtype)
    if not isinstance(subtype, int) or subtype not in (
            pv.STATEMENT_PLAIN, pv.STATEMENT_OPEN, pv.STATEMENT_CLOSE):
        return StatementResult(False, (R_SUBTYPE,),
                               ("statement subtype %r is reserved" % subtype,),
                               subtype)
    try:
        st = pv.decode_statement_object(subtype, bytes(obj))
        chash = cert.hash()
        if subtype == pv.STATEMENT_PLAIN:
            if nonce is None:
                raise TypeError("a plain statement needs the nonce")
            tbs = st.tbs(chash, serving, nonce)
        elif subtype == pv.STATEMENT_OPEN:
            if verifier_pub_xy is None or context_hash is None:
                raise TypeError("an opening statement needs the verifier key "
                                "and the context hash")
            tbs = st.tbs(chash, serving, verifier_pub_xy, context_hash)
        else:
            if open_hash is None:
                raise TypeError("a close needs the opening-statement hash")
            tbs = st.tbs(chash, serving, open_hash)
    except pv.MalformedError as exc:
        return StatementResult(False, (R_MALFORMED,), (str(exc),), subtype)
    negative = st.negative if subtype == pv.STATEMENT_CLOSE \
        else st.manifest.negative
    reasons = []
    if not pv.verify(cert.public_key, tbs, st.signature):
        reasons.append(R_SIGNATURE)
    if st.manifest.cls != cert.equipment_type:
        reasons.append(R_CLASS)
    reasons += check_channels(cert, serving, st.manifest.sibling)
    return StatementResult(not reasons, tuple(reasons), (), subtype, negative,
                           st, pv.statement_hash(tbs))


# ── 12.1.12 / 12.1.13 the re-key endorsement is never accepted ──────────────


def check_rekey(data) -> SimpleResult:
    """A v1 verifier never accepts a re-key endorsement as anything, whatever
    signs it (12.1.12, 12.1.13). Decoded only to say what it was."""
    try:
        obj = pv.RekeyEndorsement.decode(bytes(data))
    except pv.MalformedError as exc:
        return SimpleResult(False, (R_MALFORMED, R_REKEY), (str(exc),))
    return SimpleResult(False, (R_REKEY,), ("re-key endorsement for key %s "
                                            "refused: reserved in v1"
                                            % pv.key_id(obj.new_device_pub)
                                            .hex(),), obj)


__all__ = [name for name in dir() if not name.startswith("_")]
