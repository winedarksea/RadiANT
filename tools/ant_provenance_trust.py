#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Device provenance trust: registry, policy, revocation, chain and statement
checks (docs/radiant-provenance-spec.md 12.1.3, 12.1.12, 12.1.13, 12.2.9).

    python -m unittest tools.test_ant_provenance_trust     (from the repo root)

Provenance package 4a-trust. It builds on the codec half in
`tools/ant_provenance.py` (package 1c) and adds what a verifier decides:

  * the registry loader and its checks (`registry/provenance/`,
    `docs/provenance-registry.md`, `scripts/check_provenance_registry.py`);
  * the policy file (the platform's pin set and its pin history, revocation
    freshness minimums, withdrawals, per-bit vouch rules and the few
    eligibility values the trust layer owns);
  * the revocation set (12.1.12 rules 1-7: four identifier kinds, scoped per
    manufacturer, accumulate only, order independent, never lapsing; a list's
    identity is the hash of its signing input);
  * the chain check root -> batch -> device (12.1.3 rules 1-6, including the
    batch assurance bound, the demo root and every published development
    key);
  * the statement check (plain, session-opening and close, 12.1.6), the root
    rollover check, and the refusal of the reserved re-key endorsement;
  * a JSON receipt recording the mode, the policy name, version and digest,
    the verifier clock, every revocation list used, freshness and every
    withdrawal relied on (12.2.9).

Nothing here is a session rule: no candidate generator, budgets or time
mapping (packages 4b). Nothing here imports the reference scorer, and the
scorer must never import this (tools/test_ant_race_scorer.py checks it).

Verdicts are values, not exceptions: a chain, statement, list or rollover that
fails returns a result with `accepted` False and stable reason codes. A bad
policy, registry or state FILE (operator error) raises `TrustConfigError`.

Times are unix seconds (u32). A root's validity period is inclusive at both
ends (`not_before <= t <= not_after`, with `not_before < not_after`); that is
this file format's rule, not a wire rule. Revocation effective times follow
12.1.12 rule 7: an entry applies at and after its effective time.

Standard library only, plus `ant_provenance` and `radiant_p256`.
Development-only: not constant time.
"""

from __future__ import annotations

import json
import os
import re
import sys
import time
from dataclasses import dataclass
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_devkeys as devkeys  # noqa: E402
import radiant_p256 as p256  # noqa: E402

# ── Published development keys (pinned, permanently test-only) ──────────────
#
# ONE table of every key whose private part this repository publishes
# (12.1.3 rule 6): the demo root and batch, the trust fixtures
# (tools/ant_provenance_fixtures.py), the worked examples
# (tools/gen_provenance_examples.py) and any test-vector generator. Anyone
# can sign anything under them. They are pinned here by key, never looked up
# in the registry or a policy. Competition mode rejects every chain in which
# any key, at any position, is one of them; refuses a policy that pins one;
# rejects every revocation list and rollover through the demo root (12.1.12
# rule 6) and every rollover from or to a development key.
# TrustContext(development_fixture=True) is a recorded test opt-in that only
# REPORTS whether a chain would pass as a fixture (`fixture_would_accept`):
# the chain is still rejected and never eligible.
#
# The table is GENERATED into tools/ant_provenance_devkeys.py (public keys
# only) from every module registered there, each exposing
# `published_public_keys()`. A NEW MODULE THAT PUBLISHES P-256 PRIVATE KEYS
# MUST BE REGISTERED in that module's GENERATORS and the table regenerated;
# tools/test_ant_provenance_trust.py sweeps tools/ for unregistered ones, and
# CI runs `ant_provenance_devkeys.py --check`.

KEY_PUBLISHING_GENERATORS = devkeys.GENERATORS
DEMO_ROOT_KEY = bytes.fromhex(
    "024b4d5e716ee75fdb4f025a9c3cb82868aa4e358a3f4b715e4f35108eb4bab956")
DEMO_ROOT_KEY_ID = pv.key_id(DEMO_ROOT_KEY)
DEMO_ROOT_FINGERPRINT = pv.key_fingerprint(DEMO_ROOT_KEY)
DEVELOPMENT_KEYS = {bytes.fromhex(k): name
                    for k, name in devkeys.DEVELOPMENT_KEYS_HEX.items()}
assert DEMO_ROOT_KEY in DEVELOPMENT_KEYS
DEVELOPMENT_MANUFACTURER = 255          # 12.1.3: 255 = development

MODE_DEMO = "demo"
MODE_COMPETITION = "competition"
MODES = (MODE_DEMO, MODE_COMPETITION)

VERDICT_VALID = "valid"
VERDICT_DEVELOPMENT = "valid development signature"
VERDICT_FIXTURE = "rejected: would pass as a development fixture"
VERDICT_REJECTED = "rejected"
VERDICT_VALID_STALE = "valid, revocation data stale (not eligible)"
VERDICT_DEVELOPMENT_STALE = ("valid development signature, revocation data "
                             "stale")

REGISTRY_SCHEMA = "radiant-provenance-registry/1"
POLICY_SCHEMA = "radiant-provenance-policy/1"
STATE_SCHEMA = "radiant-provenance-revocation-state/1"
RECEIPT_SCHEMA = "radiant-provenance-trust-receipt/1"

U32_MAX = 0xFFFFFFFF

# Reason codes (stable strings; receipts and tests use them).
R_MALFORMED = "malformed"
R_NOT_DEVICE_CERT = "not-a-device-certificate"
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
R_DEV_KEY = "development-key-in-competition"
R_REVOKED_KEY = "revoked-device-key"
R_REVOKED_CERT = "revoked-certificate"
R_REVOKED_BATCH_CERT = "revoked-batch-certificate"
R_REVOKED_BATCH = "revoked-batch-key"
R_LIST_UNAPPLIED = "revocation-list-not-applied"
R_SERVING_TYPE = "serving-type-not-permitted"
R_SIBLING_TYPE = "sibling-type-not-permitted"
R_SIBLING_SAME = "sibling-same-type-as-serving"
R_SUBTYPE = "subtype-reserved"
R_SIGNATURE = "signature"
R_CLASS = "class-not-equipment-type"
R_REKEY = "rekey-reserved-in-v1"
R_OUTGOING = "outgoing-root-not-pinned"
R_OUTGOING_VALIDITY = "outgoing-root-outside-validity"
R_ROLLOVER_SELF = "successor-is-outgoing-root"
R_UNSUPPORTED = "unsupported-version"
R_SIGNER = "signer-not-in-pin-history"
R_SIGNER_NOT_BEGUN = "signer-validity-not-begun"
R_MANUFACTURER_MISMATCH = "list-manufacturer-not-registry-entry"

# Eligibility reasons (policy, not chain validity).
E_CHAIN = "chain-not-accepted"
E_STATEMENT = "statement-not-valid"
E_CLASS = "class-not-permitted"
E_ASSURANCE = "assurance-below-policy"
E_FIRMWARE = "firmware-blocklisted"
E_DEVELOPMENT = "development-signature"
E_NO_POLICY = "no-policy"
E_LIST_UNAPPLIED = R_LIST_UNAPPLIED
E_STALE = "revocation-data-stale"

# Vouch rules per bit (12.1.4: the policy gives each bit its rule).
VOUCH_REFUSE = "refuse"         # refuses the session (standing reference)
VOUCH_EXCLUDE = "exclude"       # excludes the span (recoverable reference)
VOUCH_ACCEPT = "accept"         # bench use: accept-negative switch
VOUCH_RULES = (VOUCH_REFUSE, VOUCH_EXCLUDE, VOUCH_ACCEPT)
VOUCH_BITS = (0, 1, 2, 3, 4)    # bits 5..7 are reserved and rejected
STANDING_BITS = (0, 1)
DEFAULT_VOUCH_RULES = tuple(
    (bit, VOUCH_REFUSE if bit in STANDING_BITS else VOUCH_EXCLUDE)
    for bit in VOUCH_BITS)


class TrustConfigError(ValueError):
    """A policy, registry or state file is not valid. Operator error, never a
    verdict on a device."""


def is_demo_root(key: bytes) -> bool:
    return bytes(key) == DEMO_ROOT_KEY


def is_development_key(key: bytes) -> bool:
    return bytes(key) in DEVELOPMENT_KEYS


def list_identity(lst: pv.RevocationList) -> bytes:
    """12.1.12 rule 3: a list's identity is SHA-256 of its signing input
    (label, header and entries, never the signature), so a malleated
    signature is the same list."""
    return p256.sha256(lst.signing_input())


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
    except (json.JSONDecodeError, ValueError) as exc:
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


def _is_int(value) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def _int(obj, key, what, lo=0, hi=U32_MAX):
    value = obj[key]
    if not _is_int(value) or not lo <= value <= hi:
        raise TrustConfigError("%s %r must be an integer in %d..%d"
                               % (what, key, lo, hi))
    return value


def _str(obj, key, what, nonempty=False):
    value = obj[key]
    if not isinstance(value, str) or (nonempty and not value.strip()):
        raise TrustConfigError("%s %r must be a%s string"
                               % (what, key, " non-empty" if nonempty else ""))
    return value


def _bool(obj, key, what):
    value = obj[key]
    if not isinstance(value, bool):
        raise TrustConfigError("%s %r must be true or false" % (what, key))
    return value


_HEX = re.compile(r"(?:[0-9a-f]{2})*")
_DECIMAL = re.compile(r"0|[1-9][0-9]*")       # ASCII, canonical


def _hex(obj, key, what, length=None):
    text = _str(obj, key, what)
    if not _HEX.fullmatch(text):
        raise TrustConfigError("%s %r must be lower-case hex" % (what, key))
    data = bytes.fromhex(text)
    if length is not None and len(data) != length:
        raise TrustConfigError("%s %r is %d bytes, not %d"
                               % (what, key, len(data), length))
    return data


def _canonical_id(text: str, what: str, hi: int) -> int:
    """A canonical ASCII decimal (no sign, no leading zero) up to `hi`."""
    if not isinstance(text, str) or not _DECIMAL.fullmatch(text) or \
            int(text) > hi:
        raise TrustConfigError("%s %r is not a canonical decimal in 0..%d"
                               % (what, text, hi))
    return int(text)


# Registry `alg` names (12.1.3 suites, ADR 0030). A production verifier
# accepts only "p256" (suite 1); an entry without `alg` is "p256". A test
# registry read by a test verifier may name an experimental suite, which
# production never accepts.
ALG_P256 = "p256"
PRODUCTION_ALGS = frozenset({ALG_P256})


def _alg(obj, what, allowed=PRODUCTION_ALGS) -> str:
    """A root's or batch's optional `alg`: "p256" when absent."""
    if "alg" not in obj:
        return ALG_P256
    alg = _str(obj, "alg", what, nonempty=True)
    if alg not in allowed:
        raise TrustConfigError("%s: alg %r is not accepted here (a production "
                               "verifier accepts %r only; experimental suites "
                               "belong in a test registry, ADR 0030)"
                               % (what, alg, ALG_P256))
    return alg


def _point(data: bytes, what: str, alg: str = ALG_P256) -> bytes:
    """A validated public key of suite `alg` (12, every public key
    validated). Suite 1 keys are compressed SEC 1 points."""
    if alg != ALG_P256:
        raise TrustConfigError("%s: no public-key check for alg %r in this "
                               "verifier" % (what, alg))
    try:
        pv._compressed_key(data, what)
    except pv.MalformedError as exc:
        raise TrustConfigError(str(exc)) from exc
    return data


# ── Root pins (policy) ──────────────────────────────────────────────────────


@dataclass(frozen=True)
class RootPin:
    """One root in a pin set. `pinned` False keeps a root in the pin HISTORY
    (rotated out or unpinned for compromise): it then trusts no chain and
    counts toward no freshness minimum, but the revocation lists it signed
    still pass 12.1.12 rule 1."""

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
        if not self.not_before < self.not_after:
            raise pv.MalformedError("root validity needs not_before < "
                                    "not_after")
        if not isinstance(self.pinned, bool):
            raise TypeError("pinned is a bool")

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
        if not nb < na:
            raise TrustConfigError("%s validity needs not_before < not_after"
                                   % what)
        return cls(_int(obj, "manufacturer_id", what, 0, 0xFFFF), key, nb, na,
                   _bool(obj, "pinned", what),
                   _str(obj, "note", what) if "note" in obj else "")


# ── Policy ──────────────────────────────────────────────────────────────────


@dataclass(frozen=True)
class Withdrawal:
    """An explicit, recorded platform action lifting ONE revocation entry
    (12.1.12 rule 3): named by its list (the list's identity, the hash of its
    signing input) and the entry's kind and identifier. The same identifier
    in any other list still applies. Receipts record every withdrawal they
    relied on."""

    list_hash: bytes
    kind: int
    identifier: bytes
    reason: str

    def __post_init__(self):
        pv._exact(self.list_hash, 32, "withdrawal list hash")
        if not _is_int(self.kind) or self.kind not in (1, 2, 3):
            raise pv.MalformedError("a withdrawal lifts a kind 1, 2 or 3 entry")
        pv._exact(self.identifier, 32, "withdrawal identifier")
        if not isinstance(self.reason, str) or not self.reason.strip():
            raise pv.MalformedError("a withdrawal states its reason")

    def matches(self, list_hash: bytes, kind: int, identifier: bytes) -> bool:
        return (self.list_hash == list_hash and self.kind == kind
                and self.identifier == identifier)

    def to_obj(self) -> dict:
        return {"list": self.list_hash.hex(), "kind": self.kind,
                "identifier": self.identifier.hex(), "reason": self.reason}

    @classmethod
    def from_obj(cls, obj) -> "Withdrawal":
        what = "withdrawal"
        _keys(obj, what, ("list", "kind", "identifier", "reason"))
        return cls(_hex(obj, "list", what, 32), _int(obj, "kind", what, 1, 3),
                   _hex(obj, "identifier", what, 32),
                   _str(obj, "reason", what, nonempty=True))


STALE_ACTIONS = ("reject", "report")
POLICY_KEYS = ("schema", "name", "version", "roots")
POLICY_OPTIONAL = ("note", "classes", "min_assurance", "vouch_rules",
                   "firmware_blocklist", "revocation_min_sequence",
                   "stale_revocations", "withdrawals")


def _canonical_bytes(obj) -> bytes:
    return json.dumps(obj, sort_keys=True, separators=(",", ":"),
                      ensure_ascii=False).encode("utf-8")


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
    vouch_rules: tuple = DEFAULT_VOUCH_RULES   # ((bit, rule), ...) bits 0..4
    firmware_blocklist: tuple = ()
    revocation_min_sequence: tuple = ()        # ((mfr, minimum), ...)
    stale_revocations: str = "reject"
    withdrawals: tuple = ()
    note: str = ""

    def __post_init__(self):
        rules = dict(self.vouch_rules)
        if sorted(rules) != list(VOUCH_BITS) or len(rules) != len(
                self.vouch_rules) or any(r not in VOUCH_RULES
                                         for r in rules.values()):
            raise pv.MalformedError("vouch_rules names each of bits 0..4 once "
                                    "with one of %s" % (VOUCH_RULES,))
        mins = [m for m, _s in self.revocation_min_sequence]
        if len(set(mins)) != len(mins):
            raise pv.MalformedError("revocation_min_sequence names a "
                                    "manufacturer twice")
        if self.stale_revocations not in STALE_ACTIONS:
            raise pv.MalformedError("stale_revocations is one of %s"
                                    % (STALE_ACTIONS,))

    def pins(self) -> tuple:
        return tuple(self.roots)

    def min_sequence(self, mfr: int):
        for m, seq in self.revocation_min_sequence:
            if m == mfr:
                return seq
        return None

    def vouch_rule(self, bit: int) -> str:
        return dict(self.vouch_rules)[bit]

    def to_obj(self) -> dict:
        obj = {"schema": POLICY_SCHEMA, "name": self.name,
               "version": self.version}
        if self.note:
            obj["note"] = self.note
        obj["roots"] = [r.to_obj() for r in self.roots]
        obj["classes"] = list(self.classes)
        obj["min_assurance"] = self.min_assurance
        obj["vouch_rules"] = {str(b): r for b, r in self.vouch_rules}
        obj["firmware_blocklist"] = [f.hex() for f in self.firmware_blocklist]
        obj["revocation_min_sequence"] = {
            str(m): s for m, s in self.revocation_min_sequence}
        obj["stale_revocations"] = self.stale_revocations
        obj["withdrawals"] = [w.to_obj() for w in self.withdrawals]
        return obj

    def digest(self) -> bytes:
        """SHA-256 of the canonical policy bytes (sorted keys, no spaces,
        UTF-8), as the receipt records it."""
        return p256.sha256(_canonical_bytes(self.to_obj()))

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
                    _is_int(c) and c in pv.DEFINED_CLASSES for c in classes):
                raise TrustConfigError("policy classes are defined classes "
                                       "%s" % (pv.DEFINED_CLASSES,))
            kw["classes"] = tuple(classes)
        if "min_assurance" in obj:
            kw["min_assurance"] = _int(obj, "min_assurance", what, 0,
                                       pv.ASSURANCE_MAX)
        if "vouch_rules" in obj:
            rules = obj["vouch_rules"]
            if not isinstance(rules, dict):
                raise TrustConfigError("vouch_rules maps a bit to a rule")
            out = []
            for k in rules:
                bit = _canonical_id(k, "vouch_rules bit", 7)
                if bit not in VOUCH_BITS:
                    raise TrustConfigError("vouch bit %d is reserved" % bit)
                rule = _str(rules, k, "vouch rule")
                if rule not in VOUCH_RULES:
                    raise TrustConfigError("vouch rule %r is not one of %s"
                                           % (rule, VOUCH_RULES))
                out.append((bit, rule))
            merged = dict(DEFAULT_VOUCH_RULES)
            merged.update(out)
            kw["vouch_rules"] = tuple(sorted(merged.items()))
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
                mfr = _canonical_id(k, "revocation_min_sequence manufacturer",
                                    0xFFFF)
                out.append((mfr, _int(seqs, k, "minimum sequence", 0)))
            if len({m for m, _s in out}) != len(out):
                raise TrustConfigError("revocation_min_sequence names a "
                                       "manufacturer twice")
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
        try:
            return cls(_str(obj, "name", what, nonempty=True),
                       _str(obj, "version", what, nonempty=True), roots, **kw)
        except pv.MalformedError as exc:
            raise TrustConfigError(str(exc)) from exc

    @classmethod
    def load(cls, path) -> "Policy":
        return cls.from_obj(load_json(path))


# ── Registry ────────────────────────────────────────────────────────────────

REGISTRY_KEYS = ("schema", "manufacturer_id", "manufacturer",
                 "development_only", "roots", "batches", "revocations")
REGISTRY_OPTIONAL = ("note",)
REGISTRY_ROOT_KEYS = ("key", "key_id", "not_before", "not_after")
REGISTRY_ROOT_OPTIONAL = ("alg", "rollover", "note")
REGISTRY_BATCH_KEYS = ("cert",)
REGISTRY_BATCH_OPTIONAL = ("alg", "note")
REGISTRY_LIST_KEYS = ("list",)
REGISTRY_LIST_OPTIONAL = ("note",)
REGISTRY_FILE = re.compile(r"([0-9]{5})-[a-z0-9][a-z0-9-]*\.json")
REGISTRY_SKIP = ("schema.json",)


@dataclass(frozen=True)
class RegistryRoot:
    manufacturer_id: int
    key: bytes
    not_before: int
    not_after: int
    rollover: bytes = b""        # the handover signed by the predecessor
    note: str = ""
    alg: str = ALG_P256          # 12.1.3 suite (registry `alg`)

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
        alg = _alg(r, w)
        key = _point(_hex(r, "key", w, pv.COMPRESSED_LEN), w + " key", alg)
        if _hex(r, "key_id", w, 8) != pv.key_id(key):
            raise TrustConfigError("%s: key_id is not SHA-256(key)[0..7]" % w)
        nb, na = _int(r, "not_before", w), _int(r, "not_after", w)
        if not nb < na:
            raise TrustConfigError("%s: validity needs not_before < "
                                   "not_after" % w)
        rollover = _hex(r, "rollover", w, pv.ROLLOVER_LEN) \
            if "rollover" in r else b""
        roots.append(RegistryRoot(mfr, key, nb, na, rollover,
                                  _str(r, "note", w) if "note" in r else "",
                                  alg))
    batches = []
    for i, b in enumerate(obj["batches"]):
        w = "%s batch %d" % (what, i)
        _keys(b, w, REGISTRY_BATCH_KEYS, REGISTRY_BATCH_OPTIONAL)
        _alg(b, w)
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


# Rule names of check_registry (each error starts with "[rule] ").
RULE_FILE_NAME = "file-name"
RULE_PARSE = "parse"
RULE_DUP_MANUFACTURER = "duplicate-manufacturer"
RULE_DEVELOPMENT_ONLY = "development-only"
RULE_NO_ROOT = "no-root"
RULE_DUP_ROOT = "duplicate-root"
RULE_DEMO_ROOT = "demo-root"
RULE_DEV_KEY = "development-key"
RULE_ROLLOVER = "rollover"
RULE_BATCH = "batch"
RULE_LIST = "revocation-list"
RULE_SEQUENCE = "duplicate-sequence"


def check_registry(*directories) -> list:
    """Every rule `scripts/check_provenance_registry.py` enforces. Returns
    error strings, each prefixed with its rule name in brackets (empty =
    clean). Rules: docs/provenance-registry.md."""
    errors = []

    def err(rule, text):
        errors.append("[%s] %s" % (rule, text))

    entries = []
    for d in directories:
        try:
            files = registry_files(d)
        except TrustConfigError as exc:
            err(RULE_PARSE, str(exc))
            continue
        for path in files:
            m = REGISTRY_FILE.fullmatch(path.name)
            if not m:
                err(RULE_FILE_NAME, "%s: file name is NNNNN-slug.json (the "
                    "manufacturer id in five digits)" % path)
            try:
                entry = parse_registry_entry(load_json(path), path)
            except TrustConfigError as exc:
                err(RULE_PARSE, "%s: %s" % (path, exc))
                continue
            if m and int(m.group(1)) != entry.manufacturer_id:
                err(RULE_FILE_NAME, "%s: file name says manufacturer %s, the "
                    "file says %d" % (path, m.group(1), entry.manufacturer_id))
            entries.append((Path(d), entry))
    seen_mfr = {}
    seen_key = {}
    for d, e in entries:
        where = e.path
        if (d, e.manufacturer_id) in seen_mfr:
            err(RULE_DUP_MANUFACTURER, "%s: manufacturer %d already has %s"
                % (where, e.manufacturer_id, seen_mfr[(d, e.manufacturer_id)]))
        seen_mfr[(d, e.manufacturer_id)] = where
        dev = e.manufacturer_id == DEVELOPMENT_MANUFACTURER
        if e.development_only != dev:
            err(RULE_DEVELOPMENT_ONLY, "%s: development_only must be %s for "
                "manufacturer %d (255 is ANT's development id)"
                % (where, str(dev).lower(), e.manufacturer_id))
        if not e.roots:
            err(RULE_NO_ROOT, "%s: lists no root" % where)
        roots_by_id = {}
        for r in e.roots:
            other = seen_key.get((d, r.key))
            if other:
                err(RULE_DUP_ROOT, "%s: root %s is already listed in %s"
                    % (where, r.key_id.hex(), other))
            seen_key[(d, r.key)] = where
            if r.key_id in roots_by_id:
                err(RULE_DUP_ROOT, "%s: two roots share key id %s"
                    % (where, r.key_id.hex()))
            roots_by_id[r.key_id] = r
            if is_development_key(r.key) and not dev:
                err(RULE_DEV_KEY, "%s: published development key %s (%s) is "
                    "listed under manufacturer %d; it belongs to 255 only"
                    % (where, r.key_id.hex(), DEVELOPMENT_KEYS[r.key],
                       e.manufacturer_id))
        if dev and DEMO_ROOT_KEY_ID not in roots_by_id:
            err(RULE_DEMO_ROOT, "%s: the development entry must publish the "
                "RadiANT demo root %s" % (where, DEMO_ROOT_KEY.hex()))
        for r in e.roots:
            if not r.rollover:
                continue
            try:
                ro = pv.Rollover.decode(r.rollover)
            except pv.MalformedError as exc:
                err(RULE_ROLLOVER, "%s: root %s rollover: %s"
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
                err(RULE_ROLLOVER, "%s: root %s rollover %s"
                    % (where, r.key_id.hex(), p))
        for i, b in enumerate(e.batches):
            tag = "%s: batch %d (%s)" % (where, i,
                                         pv.key_id(b.public_key).hex())
            if b.manufacturer_id != e.manufacturer_id:
                err(RULE_BATCH, "%s names manufacturer %d"
                    % (tag, b.manufacturer_id))
            if is_development_key(b.public_key) and not dev:
                err(RULE_DEV_KEY, "%s: batch key is the published development "
                    "key %s; it belongs to 255 only"
                    % (tag, DEVELOPMENT_KEYS[b.public_key]))
            root = roots_by_id.get(b.issuer_key_id)
            if root is None:
                err(RULE_BATCH, "%s: issuer %s is not a root of this "
                    "manufacturer" % (tag, b.issuer_key_id.hex()))
            elif not b.verify(root.key):
                err(RULE_BATCH, "%s: signature does not verify under root %s "
                    "and label_batch" % (tag, root.key_id.hex()))
        succ_of = _rollover_successors(e, roots_by_id)
        sequences = {}
        for i, raw in enumerate(e.revocations):
            tag = "%s: revocation list %d" % (where, i)
            try:
                lst = pv.RevocationList.decode(raw)
            except pv.ProvenanceError as exc:
                err(RULE_LIST, "%s: %s" % (tag, exc))
                continue
            if lst.manufacturer_id != e.manufacturer_id:
                err(RULE_LIST, "%s names manufacturer %d"
                    % (tag, lst.manufacturer_id))
            root = roots_by_id.get(lst.signer_key_id)
            if root is None:
                err(RULE_LIST, "%s: signer %s is not a root of this "
                    "manufacturer" % (tag, lst.signer_key_id.hex()))
            elif not lst.verify(root.key):
                err(RULE_LIST, "%s: signature does not verify under root %s "
                    "and label_revoke" % (tag, root.key_id.hex()))
            # 12.1.12 rule 5: after a rotation the successor re-signs the
            # earlier sequences, so a sequence may repeat under a DIFFERENT
            # root of this manufacturer, never under the same one. The
            # direction comes from the rollover relationship, never from file
            # order: the successor's list carries every entry of the outgoing
            # root's list, whichever is written first.
            key = (lst.sequence, bytes(lst.signer_key_id))
            if key in sequences:
                err(RULE_SEQUENCE, "%s: sequence %d repeats list %d from the "
                    "same signer" % (tag, lst.sequence, sequences[key][0]))
            entries = {x.encode() for x in lst.entries}
            for (seq, signer), (j, other) in sequences.items():
                if seq != lst.sequence or signer == key[1]:
                    continue
                for problem in _resign_problems(succ_of, signer, other,
                                                key[1], entries):
                    err(RULE_SEQUENCE, "%s: sequence %d (lists %d and %d) %s"
                        % (tag, seq, j, i, problem))
            sequences.setdefault(key, (i, entries))
    return errors


def _rollover_successors(entry, roots_by_id) -> dict:
    """{root key id: every root key id it hands over to, directly or through
    a chain of rollovers} inside one registry entry. Only a rollover that
    names a root of the entry and hands over to the root carrying it counts;
    the [rollover] rule reports the rest."""
    direct = {}
    for r in entry.roots:
        if not r.rollover:
            continue
        try:
            ro = pv.Rollover.decode(r.rollover)
        except pv.MalformedError:
            continue
        if ro.outgoing_key_id in roots_by_id and ro.successor_pub == r.key:
            direct.setdefault(bytes(ro.outgoing_key_id), set()).add(
                bytes(r.key_id))
    out = {}
    for start in direct:
        seen, todo = set(), list(direct[start])
        while todo:
            k = todo.pop()
            if k in seen:
                continue
            seen.add(k)
            todo.extend(direct.get(k, ()))
        out[start] = seen
    return out


def _resign_problems(succ_of, a, entries_a, b, entries_b) -> list:
    """12.1.12 rule 5: a successor's re-signed sequence carries every entry
    of the list it re-signs. `a` and `b` are the two signers' key ids. With
    no rollover between them, or with rollovers both ways (A to B and B to
    A), the direction is unknown, so the check fails closed: each must carry
    every entry of the other (R57)."""
    forward, backward = b in succ_of.get(a, ()), a in succ_of.get(b, ())
    if forward and not backward:
        old, old_entries, new, new_entries = a, entries_a, b, entries_b
    elif backward and not forward:
        old, old_entries, new, new_entries = b, entries_b, a, entries_a
    else:
        if entries_a != entries_b:
            why = "rollovers both ways" if forward else "no rollover"
            return ["is signed by roots %s and %s, with %s between them, and "
                    "different entries: without one direction, both lists "
                    "must carry the same entries" % (a.hex(), b.hex(), why)]
        return []
    if not old_entries <= new_entries:
        return ["is re-signed by successor %s without every entry of the "
                "outgoing root %s's list" % (new.hex(), old.hex())]
    return []


# ── Revocation set (12.1.12) ────────────────────────────────────────────────


@dataclass(frozen=True)
class AppliedList:
    manufacturer_id: int
    sequence: int
    issued: int
    signer_key_id: bytes
    signer_key: bytes            # the pinned root whose signature held
    list_hash: bytes             # identity: SHA-256 of the signing input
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
    list_hash: bytes = b""

    @property
    def accepted(self) -> bool:
        return self.status in ("applied", "already-applied")


def _peek_header(data: bytes):
    """version, manufacturer id, signer key id from the raw header, so an
    outcome can name the signer even when the body is malformed."""
    if len(data) < pv.REVOCATION_HEADER_LEN:
        return None
    return data[0], pv._rd(data, 1, 2), data[11:19]


SOURCE_EXPLICIT = "command line"    # given explicitly: any failure fails the run
SOURCE_REGISTRY = "registry"
SOURCE_STATE = "state"
SOURCE_DIRECT = "direct"            # a direct apply(): treated as explicit
# Not applied, but failing nothing, for a manufacturer in the pin history
# (12.1.12 rule 5): only the demo root's lists in competition (rule 6). A
# signer neither in the pin history nor authenticated by a held rollover,
# and a version other than 1, fail that manufacturer's chains.
_IGNORABLE = frozenset((R_DEMO_ROOT,))


def rollover_signers(pin_history, rollovers, mode: str) -> tuple:
    """12.1.12 rule 5: roots outside the pin history that a held rollover
    chain authenticates under a root in it. Each rollover must verify under
    label_rollover by an already-authenticated root of the same
    manufacturer, hand over to a different key, and (in competition) have
    no published development key on either side, the demo root included.
    Returned as unpinned RootPins with the
    rollover's validity: they may sign revocation lists (revocation only
    denies) but trust no chain and count toward no freshness."""
    known = {p.key: p for p in pin_history}
    decoded = []
    for data in rollovers:
        try:
            decoded.append(pv.Rollover.decode(bytes(data)))
        except pv.MalformedError:
            continue
    out = []
    changed = True
    while changed:
        changed = False
        for ro in decoded:
            if ro.successor_pub in known:
                continue
            for prev in list(known.values()):
                if prev.key_id != ro.outgoing_key_id or \
                        prev.manufacturer_id != ro.manufacturer_id:
                    continue
                # As check_rollover: in competition neither side may be a
                # published development key (the demo root included).
                if mode == MODE_COMPETITION and (
                        prev.demo or is_development_key(prev.key)
                        or is_development_key(ro.successor_pub)):
                    continue
                if prev.key == ro.successor_pub or not ro.verify(prev.key):
                    continue
                pin = RootPin(ro.manufacturer_id, ro.successor_pub,
                              ro.not_before, ro.not_after, False,
                              "authenticated by rollover from %s"
                              % prev.key_id.hex())
                known[pin.key] = pin
                out.append(pin)
                changed = True
                break
    return tuple(out)


class RevocationSet:
    """The verifier's revocation set: the union of the kind 1-3 entries of
    every list that passed rule 1 (12.1.12 rule 3). Nothing un-revokes, and
    nothing lapses; a list's acceptance depends on the pin history and the
    verifier's clock only, never on another list, so the order lists arrive
    in never changes the set.

    Every outcome that was NOT accepted is recorded here, whoever called
    `apply()`, either as a failure (`failures`: scoped to one manufacturer,
    or to every chain when `manufacturer_id` is None) or as ignored and
    reported (`ignored`), by 12.1.12 rule 5. TrustContext turns failures
    into chain rejections in competition mode."""

    def __init__(self, pin_history, mode: str = MODE_COMPETITION,
                 rollovers=()):
        if mode not in MODES:
            raise ValueError("mode is one of %s" % (MODES,))
        self.mode = mode
        self.pin_history = tuple(pin_history)
        self.rollover_signers = rollover_signers(self.pin_history,
                                                 rollovers, mode)
        self._kept_state = []        # (data, mfr, when): never-pinned makers
        self._lists = {}             # list identity -> AppliedList
        self.reported = []           # human-readable reports, in order
        self.root_reports = []       # kind 4: (mfr, root key id, eff, seq)
        self.failures = []           # not applied, fails chains (rule 5)
        self.ignored = []            # not applied, fails nothing (rule 5)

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

    def failures_for(self, mfr: int) -> list:
        """Failures that reject chains of manufacturer `mfr`."""
        return [f for f in self.failures
                if f["manufacturer_id"] is None or f["manufacturer_id"] == mfr]

    def _signers(self, mfr: int, key_id: bytes):
        return [p for p in self.pin_history + self.rollover_signers
                if p.manufacturer_id == mfr and p.key_id == key_id]

    def in_history(self, mfr) -> bool:
        return mfr in {p.manufacturer_id for p in self.pin_history}

    def apply(self, data, now: int, *, source: str = SOURCE_DIRECT,
              expected_mfr: int | None = None,
              first_applied: int | None = None) -> ApplyOutcome:
        """Apply one encoded list on the verifier's clock `now` (rule 1).
        `source` says where the list came from (registry, state, command
        line); `expected_mfr` is the registry entry's manufacturer, which a
        disagreeing header makes malformed. `first_applied` restores a
        recorded application time (state file)."""
        data = bytes(data)
        pv._uint(now, 32, "verifier clock")
        if source == SOURCE_REGISTRY and expected_mfr is None:
            raise TrustConfigError("a registry list is applied with its "
                                   "registry entry's manufacturer")
        head = _peek_header(data)
        mfr = head[1] if head is not None else None
        if expected_mfr is not None:
            mfr = expected_mfr
        out = self._apply(data, now, head, expected_mfr, first_applied)
        if not out.accepted:
            self._track(out, source, mfr)
        return out

    def _apply(self, data, now, head, expected_mfr, first_applied):
        if head is None:
            return self._out("rejected", (R_MALFORMED,), "list shorter than "
                             "its header")
        version, mfr, signer_id = head
        if expected_mfr is not None and mfr != expected_mfr:
            return self._out("rejected", (R_MALFORMED,
                                          R_MANUFACTURER_MISMATCH),
                             "revocation list header names manufacturer %d; "
                             "its registry entry is %d" % (mfr, expected_mfr))
        if version != 1:
            return self._out("ignored", (R_UNSUPPORTED,),
                             "revocation list version %d (manufacturer %d) "
                             "ignored" % (version, mfr))
        signers = self._signers(mfr, signer_id)
        try:
            lst = pv.RevocationList.decode(data)
        except pv.MalformedError as exc:
            sig_ok = any(pv.verify(p.key, pv.LABELS["label_revoke"]
                                   + data[:-pv.SIG_LEN], data[-pv.SIG_LEN:])
                         for p in signers) if len(data) > pv.SIG_LEN else False
            return self._out("rejected", (R_MALFORMED,),
                             "revocation list from manufacturer %d signer %s "
                             "rejected whole: %s (signature %s)"
                             % (mfr, signer_id.hex(), exc,
                                "valid" if sig_ok else "not valid"))
        ident = list_identity(lst)
        if not signers:
            return self._out("ignored", (R_SIGNER,),
                             "revocation list seq %d: signer %s was never "
                             "pinned for manufacturer %d"
                             % (lst.sequence, signer_id.hex(), mfr), ident)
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
            return self._accept(lst, ident, pin, data,
                                now if first_applied is None
                                else first_applied)
        reasons = tuple(dict.fromkeys(reasons))
        return self._out("ignored", reasons,
                         "revocation list seq %d from manufacturer %d "
                         "ignored: %s" % (lst.sequence, mfr,
                                          ", ".join(reasons)), ident)

    def _track(self, out, source, mfr):
        """12.1.12 rule 5: classify an outcome that was not applied."""
        rec = {"source": source, "manufacturer_id": mfr,
               "status": out.status, "reasons": list(out.reasons),
               "list_hash": out.list_hash.hex() if out.list_hash else None}
        history = {p.manufacturer_id for p in self.pin_history}
        if source in (SOURCE_EXPLICIT, SOURCE_DIRECT):
            rec["manufacturer_id"] = None     # fails the run, any reason
            self.failures.append(rec)
        elif mfr is None:
            self.failures.append(rec)         # too short to name one
        elif mfr not in history:
            self.ignored.append(rec)
        elif set(out.reasons) <= _IGNORABLE:
            self.ignored.append(rec)
        else:
            self.failures.append(rec)

    def _out(self, status, reasons, message, ident=b""):
        self.reported.append(message)
        return ApplyOutcome(status, tuple(reasons), (message,), None, ident)

    def _accept(self, lst, ident, pin, data, when):
        if ident in self._lists:
            # Same signing input (a malleated signature is the same list).
            return ApplyOutcome("already-applied", (), (),
                                self._lists[ident], ident)
        reported, kept, roots = [], [], []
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
        applied = AppliedList(lst.manufacturer_id, lst.sequence, lst.issued,
                              bytes(lst.signer_key_id), pin.key, ident, when,
                              tuple(kept), data)
        self._lists[ident] = applied
        self.root_reports.extend(roots)
        self.reported.extend(reported)
        return ApplyOutcome("applied", (), tuple(reported), applied, ident)

    def to_obj(self) -> dict:
        # Each list is stored with the manufacturer id it was filed under,
        # so restoring never files it from its unauthenticated header alone.
        lists = [{"list": a.data.hex(), "manufacturer_id": a.manufacturer_id,
                  "first_applied": a.first_applied} for a in self.lists]
        lists += [{"list": data.hex(), "manufacturer_id": mfr,
                   "first_applied": when}
                  for data, mfr, when in self._kept_state]
        return {"schema": STATE_SCHEMA, "mode": self.mode, "lists": lists}

    def restore(self, obj) -> list:
        """Re-apply a state file's lists at their recorded times. Saved
        state is never dropped or rewritten away (12.1.12 rule 5): a stored
        list for a manufacturer in the pin history that does not apply is a
        TrustConfigError; one for a manufacturer never pinned is kept in the
        state, ignored and reported. State saved in demo mode never loads
        into competition mode. Each stored list carries the manufacturer id
        it was saved under; a list whose header names another manufacturer
        (or is too short to name one) is a TrustConfigError, so a list is
        never filed as "never-pinned" from its unauthenticated header."""
        _keys(obj, "revocation state", ("schema", "mode", "lists"))
        if obj["schema"] != STATE_SCHEMA:
            raise TrustConfigError("state schema %r" % obj["schema"])
        if obj["mode"] not in MODES:
            raise TrustConfigError("state mode %r" % obj["mode"])
        if obj["mode"] == MODE_DEMO and self.mode == MODE_COMPETITION:
            raise TrustConfigError("revocation state saved in demo mode does "
                                   "not load into competition mode")
        if not isinstance(obj["lists"], list):
            raise TrustConfigError("state lists is a list")
        outcomes = []
        for i, item in enumerate(obj["lists"]):
            w = "state list %d" % i
            _keys(item, w, ("list", "manufacturer_id", "first_applied"))
            when = _int(item, "first_applied", w)
            mfr = _int(item, "manufacturer_id", w, hi=0xFFFF)
            data = _hex(item, "list", w)
            head = _peek_header(data)
            if head is None or head[1] != mfr:
                raise TrustConfigError(
                    "%s was saved under manufacturer %d but its header names "
                    "%s: the state file is damaged or edited"
                    % (w, mfr, "none" if head is None else head[1]))
            out = self.apply(data, when, source=SOURCE_STATE,
                             expected_mfr=mfr, first_applied=when)
            if not out.accepted:
                if not self.in_history(mfr):
                    self._kept_state.append((data, mfr, when))
                else:
                    raise TrustConfigError("%s cannot be restored (%s): saved "
                                           "revocation state is never dropped"
                                           % (w, ", ".join(out.reasons)))
            outcomes.append(out)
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
    freshness: dict | None = None
    development_keys: tuple = ()      # names of published keys in the chain
    # Development-fixture opt-in only: every rule but 12.1.3 rule 6 passed.
    # The chain is still rejected (accepted False) and never eligible.
    fixture_would_accept: bool = False

    @property
    def key_fingerprint(self) -> bytes | None:
        return pv.key_fingerprint(self.cert.public_key) if self.cert else None

    def to_obj(self) -> dict:
        obj = {"accepted": self.accepted, "verdict": self.verdict,
               "reasons": list(self.reasons), "details": list(self.details),
               "development": self.development, "race_time": self.race_time,
               "fixture_would_accept": self.fixture_would_accept}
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
        obj["development_keys"] = list(self.development_keys)
        obj["revocation_lists"] = [a.to_receipt()
                                   for a in self.revocation_lists]
        obj["withdrawals_relied_on"] = [w.to_obj()
                                        for w in self.withdrawals_relied_on]
        obj["freshness"] = self.freshness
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

    @property
    def vouch(self) -> int:
        """Vouch bits the object reports (close: manifest | since open)."""
        if self.statement is None:
            return 0
        v = self.statement.manifest.vouch
        if self.subtype == pv.STATEMENT_CLOSE:
            v |= self.statement.tail.vouch_since_open
        return v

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
    fixture_would_accept: bool = False

    def to_obj(self) -> dict:
        return {"accepted": self.accepted, "reasons": list(self.reasons),
                "details": list(self.details),
                "fixture_would_accept": self.fixture_would_accept}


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
    """What one verifier trusts, on one verifier clock `now`.

    * Competition mode requires a policy and takes its pins from the policy
      alone; batch certificates and revocation lists still come from the
      registry (root-signed, so the registry is only the courier) and from
      `extra_batches` / `apply_revocations()`. Every published development
      key is refused at every chain position, and a policy that pins one is
      refused at load. `development_fixture=True` is a recorded test opt-in:
      it allows such a policy and REPORTS whether a chain would pass as a
      fixture (`fixture_would_accept`), but the chain is still rejected and
      never eligible. The demo root is refused even then. A list that is
      not applied fails the chains of its manufacturer (12.1.12 rule 5), and
      stale revocation data makes them ineligible.
    * Demo mode trusts the registry's roots, the policy's (if one is given)
      and the demo root. Every accepted chain is "valid development
      signature", stale data is only reported, and nothing is eligible.
    """

    def __init__(self, mode: str, *, policy: Policy | None = None,
                 registry: Registry | None = None, extra_batches=(),
                 revocations: RevocationSet | None = None,
                 now: int | None = None, development_fixture: bool = False):
        if mode not in MODES:
            raise TrustConfigError("mode is one of %s" % (MODES,))
        if mode == MODE_COMPETITION and policy is None:
            raise TrustConfigError("competition mode requires an explicit "
                                   "policy file (12.2.9)")
        self.mode = mode
        self.policy = policy
        self.development_fixture = bool(development_fixture)
        if mode == MODE_COMPETITION:
            if policy.stale_revocations != "reject":
                raise TrustConfigError("a competition policy cannot downgrade "
                                       "stale revocation data to a report "
                                       "(12.1.12 rule 5)")
            dev = [DEVELOPMENT_KEYS[r.key] for r in policy.roots
                   if is_development_key(r.key)]
            if dev and not self.development_fixture:
                raise TrustConfigError("a competition policy never pins a "
                                       "published development key (12.1.12 "
                                       "rule 5, 12.1.3 rule 6): %s"
                                       % ", ".join(dev))
        self.now = int(time.time()) if now is None else now
        pv._uint(self.now, 32, "verifier clock")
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
        for b in extra_batches:
            if not isinstance(b, pv.Certificate) or not b.batch:
                raise TrustConfigError("extra_batches holds batch "
                                       "certificates (batch=True) only")
        self.batches = tuple(self.registry.batches()) + tuple(extra_batches)
        rollovers = tuple(r.rollover for r in self.registry.roots()
                          if r.rollover)
        if revocations is None:
            revocations = RevocationSet(self.pins, mode, rollovers)
        elif revocations.mode != mode or \
                set(revocations.pin_history) != set(self.pins):
            raise TrustConfigError("the revocation set was built for another "
                                   "mode or pin history")
        self.revocations = revocations

    @property
    def competition(self) -> bool:
        return self.mode == MODE_COMPETITION

    @property
    def unapplied(self) -> list:
        """Lists not applied that fail chains (12.1.12 rule 5)."""
        return list(self.revocations.failures)

    @property
    def ignored(self) -> list:
        """Lists not applied that fail nothing (ignored and reported)."""
        return list(self.revocations.ignored)

    # ── Revocation input ────────────────────────────────────────────────────

    def apply_revocations(self, lists, now: int | None = None,
                          source: str = SOURCE_EXPLICIT,
                          expected_mfr: int | None = None) -> list:
        """Apply lists given explicitly (default) or from `source`; a
        registry list needs its entry's manufacturer (`expected_mfr`)."""
        now = self.now if now is None else now
        return [self.revocations.apply(data, now, source=source,
                                       expected_mfr=expected_mfr)
                for data in lists]

    def apply_registry_revocations(self, now: int | None = None) -> list:
        """Every registry list, its manufacturer taken from its entry."""
        now = self.now if now is None else now
        return [self.revocations.apply(data, now, source=SOURCE_REGISTRY,
                                       expected_mfr=e.manufacturer_id)
                for e in self.registry.entries for data in e.revocations]

    def restore_state(self, obj) -> list:
        return self.revocations.restore(obj)

    # ── 12.1.3 chain ────────────────────────────────────────────────────────

    def check_chain(self, cert, race_time: int, *,
                    serving: pv.ChannelId | None = None,
                    sibling: pv.ChannelId | None = None) -> ChainResult:
        """Rules 1-6 of 12.1.3 at server race time `race_time`. `cert` is the
        120-byte certificate (or a decoded device Certificate)."""
        pv._uint(race_time, 32, "race time")
        if isinstance(cert, pv.Certificate):
            if cert.batch:
                return self._reject((R_NOT_DEVICE_CERT,), "a batch "
                                    "certificate is not a device certificate",
                                    race_time)
            cert = cert.encode() if len(cert.signature) == pv.SIG_LEN else b""
        try:
            cert = pv.Certificate.decode(cert)
        except (pv.MalformedError, TypeError) as exc:
            return self._reject((R_MALFORMED,), str(exc), race_time)

        batches = [b for b in self.batches
                   if pv.key_id(b.public_key) == cert.issuer_key_id]
        if not batches:
            return self._reject((R_BATCH_UNKNOWN,),
                                "no batch certificate for issuer key id %s"
                                % cert.issuer_key_id.hex(), race_time, cert)
        reasons, details, rejected = [], [], []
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
                result = self._finish(cert, batch, root, race_time, serving,
                                      sibling)
                if result.accepted:
                    return result
                rejected.append(result)
        if rejected:
            # A structurally valid path failed on revocation, development
            # keys, unapplied lists or channel rules: report that path in
            # full (preferring one that fails on development keys alone),
            # never mixed with the structural reasons of other paths.
            return min(rejected, key=lambda x: (
                not x.fixture_would_accept, x.reasons != (R_DEV_KEY,)))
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
        """Rules 1, 2, 5 (pin) and 6 (demo root)."""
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

    def freshness(self, mfr: int) -> dict | None:
        """12.1.12 rule 5. None when no policy asks (demo mode without a
        minimum). Fresh only when every sequence 1..minimum is held from a
        list that passed rule 1 and was signed by a root of that
        manufacturer that is pinned now AND inside its validity period
        (begun and not ended) on the verifier clock. An explicit minimum of
        0 needs no list."""
        need = self.policy.min_sequence(mfr) if self.policy else None
        if need is None and not self.competition:
            return None
        # Lists signed by a development key never count, even under the
        # fixture opt-in.
        current = {p.key for p in self.pins
                   if p.pinned and p.manufacturer_id == mfr
                   and p.valid_at(self.now) and not is_development_key(p.key)}
        held, other = set(), set()
        for a in self.revocations.lists:
            if a.manufacturer_id != mfr:
                continue
            (held if a.signer_key in current else other).add(a.sequence)
        out = {"manufacturer_id": mfr, "minimum": need,
               "held": sorted(held),
               "held_not_counted": sorted(other - held)}
        if need is None:
            out["gaps"] = []
            out["fresh"] = False
            out["why"] = "no minimum sequence for this manufacturer"
        elif need == 0:
            # Explicit 0: the manufacturer has published no list. Fresh only
            # while none is held or ignored for it.
            some = bool(held or other) or any(
                f["manufacturer_id"] == mfr for f in self.revocations.ignored)
            out["gaps"] = []
            out["fresh"] = not some
            if some:
                out["why"] = ("minimum 0, but a list of this manufacturer is "
                              "held or ignored")
        else:
            gaps = [s for s in range(1, need + 1) if s not in held]
            out["gaps"] = gaps
            out["fresh"] = not gaps
        return out

    def _finish(self, cert, batch, root, race_time, serving, sibling):
        """Rule 5 (revocations), rule 6 (development keys), unapplied lists,
        channel types; freshness is recorded (eligibility judges it)."""
        mfr = cert.manufacturer_id
        fingerprint = pv.key_fingerprint(cert.public_key)
        batch_id = pv.key_id(batch.public_key)
        wanted = {(pv.REVOKE_FINGERPRINT, fingerprint): R_REVOKED_KEY,
                  (pv.REVOKE_CERT_HASH, cert.hash()): R_REVOKED_CERT,
                  (pv.REVOKE_CERT_HASH, batch.hash()): R_REVOKED_BATCH_CERT,
                  (pv.REVOKE_BATCH_KEY_ID, batch_id + bytes(24)):
                      R_REVOKED_BATCH}
        withdrawals = self.policy.withdrawals if self.policy else ()
        reasons, details, relied, reported = [], [], [], []
        dev_keys = tuple(DEVELOPMENT_KEYS[k] for k in
                         (root.key, batch.public_key, cert.public_key)
                         if is_development_key(k))
        for kind, eff, ident, applied in self.revocations.entries_for(mfr):
            code = wanted.get((kind, ident))
            if code is None:
                continue
            lifted = [w for w in withdrawals
                      if w.matches(applied.list_hash, kind, ident)]
            if lifted:
                if eff <= race_time:
                    relied.extend(w for w in lifted if w not in relied)
                continue
            if eff <= race_time:                # rule 7
                reasons.append(code)
                details.append("%s by manufacturer %d list seq %d, effective "
                               "%d" % (code, mfr, applied.sequence, eff))
        for rmfr, rid, eff, seq in self.revocations.root_reports:
            if rmfr == mfr and rid == root.key_id:
                reported.append("manufacturer %d list seq %d names this "
                                "chain's root %s (kind 4, effective %d): "
                                "reported, not applied" % (mfr, seq,
                                                           rid.hex(), eff))
        fresh = self.freshness(mfr)
        if fresh is not None and not fresh["fresh"]:
            reported.append("revocation data for manufacturer %d is stale: "
                            "minimum %s, held %s, gaps %s"
                            % (mfr, fresh["minimum"], fresh["held"],
                               fresh["gaps"]))
        failures = self.revocations.failures_for(mfr)
        if self.competition and failures:
            reasons.append(R_LIST_UNAPPLIED)
            details.append("%d revocation list(s) for this manufacturer (or "
                           "given explicitly) were not applied"
                           % len(failures))
        reasons += check_channels(cert, serving, sibling)
        used = tuple(a for a in self.revocations.lists
                     if a.manufacturer_id == mfr)
        development = root.demo or not self.competition or bool(dev_keys)
        fixture = False
        stale = fresh is not None and not fresh["fresh"]
        if self.competition and dev_keys:
            # 12.1.3 rule 6: rejected at any position. The opt-in only
            # reports whether everything else passed, staleness included.
            fixture = self.development_fixture and not reasons and not stale
            reasons.append(R_DEV_KEY)
            details.append("published development key(s) in the chain: %s"
                           % ", ".join(dev_keys))
        if reasons:
            return ChainResult(False, VERDICT_FIXTURE if fixture
                               else VERDICT_REJECTED,
                               tuple(dict.fromkeys(reasons)), tuple(details),
                               development, cert, batch, root, race_time,
                               used, tuple(relied), tuple(reported), fresh,
                               dev_keys, fixture)
        if self.competition:
            verdict = VERDICT_VALID_STALE if stale else VERDICT_VALID
        else:
            verdict = VERDICT_DEVELOPMENT_STALE if stale \
                else VERDICT_DEVELOPMENT
        return ChainResult(True, verdict, (), tuple(details), development,
                           cert, batch, root, race_time, used, tuple(relied),
                           tuple(reported), fresh, dev_keys)

    def _reject(self, reasons, detail, race_time, cert=None) -> ChainResult:
        return ChainResult(False, VERDICT_REJECTED, tuple(reasons), (detail,),
                           False, cert, None, None, race_time)

    # ── 12.1.12 rollover ────────────────────────────────────────────────────

    def check_rollover(self, data, now: int | None = None) -> SimpleResult:
        """The registry's rollover check, on the verifier's clock `now`: the
        outgoing root pinned for that manufacturer and inside its validity,
        the signature under label_rollover, a successor that differs from
        the outgoing root, and in competition mode no development key on
        either side (the demo root is refused even under the fixture
        opt-in, which otherwise only reports `fixture_would_accept`)."""
        now = self.now if now is None else now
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
        reasons, fixture = [], False
        for pin in outgoing:
            if self.competition and (pin.demo
                                     or is_demo_root(ro.successor_pub)):
                reasons.append(R_DEMO_ROOT)
                continue
            r = []
            if pin.key == ro.successor_pub:
                r.append(R_ROLLOVER_SELF)
            if not pin.valid_at(now):
                r.append(R_OUTGOING_VALIDITY)
            if not ro.verify(pin.key):
                r.append(R_SIGNATURE)
            dev = self.competition and (is_development_key(pin.key)
                                        or is_development_key(ro.successor_pub))
            if not r and not dev:
                return SimpleResult(True, (), ("successor %s verified"
                                               % pv.key_id(ro.successor_pub)
                                               .hex(),), ro)
            if not r and dev and self.development_fixture:
                fixture = True
            reasons += r + ([R_DEV_KEY] if dev else [])
        return SimpleResult(False, tuple(dict.fromkeys(reasons)), (), ro,
                            fixture)

    # ── 12.1.6 statements ───────────────────────────────────────────────────

    def check_statement(self, cert, serving: pv.ChannelId, subtype: int,
                        obj, **held) -> StatementResult:
        return check_statement(cert, serving, subtype, obj, **held)

    # ── Eligibility (policy) ────────────────────────────────────────────────

    def eligibility(self, chain: ChainResult | None,
                    statement: StatementResult | None = None) -> list:
        """Reasons the chain (and statement) are NOT eligible; empty only for
        an accepted competition chain with fresh revocation data, a valid
        statement if one is given, and a policy that permits it. Never empty
        for a rejected chain or an invalid statement, whoever calls it."""
        out = []
        if chain is None or not chain.accepted:
            out.append(E_CHAIN)
        if statement is not None and not statement.valid:
            out.append(E_STATEMENT)
        if self.mode != MODE_COMPETITION or self.development_fixture or (
                chain is not None and (chain.development
                                       or chain.development_keys)):
            out.append(E_DEVELOPMENT)
        if self.competition and chain is not None and \
                chain.freshness is not None and not chain.freshness["fresh"]:
            out.append(E_STALE)
        if self.competition and chain is not None and chain.cert is not None \
                and self.revocations.failures_for(chain.cert.manufacturer_id):
            out.append(E_LIST_UNAPPLIED)
        pol = self.policy
        if pol is None:
            out.append(E_NO_POLICY)
            return list(dict.fromkeys(out))
        if chain is not None and chain.cert is not None and \
                chain.cert.assurance < pol.min_assurance:
            out.append(E_ASSURANCE)
        if statement is not None and statement.statement is not None:
            m = statement.statement.manifest
            if m.cls not in pol.classes:
                out.append(E_CLASS)
            for bit in VOUCH_BITS:
                if statement.vouch & (1 << bit):
                    rule = pol.vouch_rule(bit)
                    if rule != VOUCH_ACCEPT:
                        out.append("vouch-bit-%d-%s" % (bit, rule))
            if self.firmware_blocked(m):
                out.append(E_FIRMWARE)
        return list(dict.fromkeys(out))

    def firmware_blocked(self, manifest) -> bool:
        """The policy blocklists the firmware this manifest names (12.2.4:
        checked at the opening and at every later statement)."""
        return self.policy is not None and \
            manifest.firmware.encode() in self.policy.firmware_blocklist

    def run_failed(self) -> bool:
        """A competition run fails outright when a list failed that names no
        manufacturer: given explicitly, or too short to name one."""
        return self.competition and any(
            f["manufacturer_id"] is None for f in self.revocations.failures)

    # ── Receipt ─────────────────────────────────────────────────────────────

    def receipt(self, *, chain: ChainResult | None = None,
                statement: StatementResult | None = None,
                rollover: SimpleResult | None = None) -> dict:
        """The JSON receipt. Eligibility is computed here from the results
        themselves, so a receipt never says eligible for a rejected chain or
        an invalid statement."""
        obj = {"receipt": RECEIPT_SCHEMA, "mode": self.mode,
               "verifier_clock": self.now,
               "development_fixture": self.development_fixture,
               "policy": ({"name": self.policy.name,
                           "version": self.policy.version,
                           "digest": self.policy.digest().hex()}
                          if self.policy else None),
               "revocation_lists": [a.to_receipt()
                                    for a in self.revocations.lists],
               "unapplied_lists": self.unapplied,
               "ignored_lists": self.ignored,
               "reported": list(self.revocations.reported)}
        if chain is not None:
            obj["chain"] = chain.to_obj()
        if statement is not None:
            obj["statement"] = statement.to_obj()
        if rollover is not None:
            obj["rollover"] = rollover.to_obj()
        if chain is not None or statement is not None:
            elig = self.eligibility(chain, statement)
            obj["eligible"] = not elig
            obj["ineligible_reasons"] = elig
        obj["run_failed_reasons"] = [R_LIST_UNAPPLIED] if self.run_failed() \
            else []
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

    Does NOT judge the chain: call `TrustContext.check_chain` for that, and
    `TrustContext.eligibility` / `receipt` for the combined verdict."""
    if isinstance(cert, pv.Certificate):
        if cert.batch:
            return StatementResult(False, (R_NOT_DEVICE_CERT,),
                                   ("a batch certificate signs no statement",),
                                   subtype)
    else:
        try:
            cert = pv.Certificate.decode(cert)
        except (pv.MalformedError, TypeError) as exc:
            return StatementResult(False, (R_MALFORMED,), (str(exc),), subtype)
    if not _is_int(subtype) or subtype not in (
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
