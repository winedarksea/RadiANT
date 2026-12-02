#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Provenance trust fixtures: DEVELOPMENT KEYS ONLY, NOT FOR PRODUCTION.

    python tools/ant_provenance_fixtures.py            write the files
    python tools/ant_provenance_fixtures.py --check    exit 1 if one is stale

Every private key here is derived from its name and is therefore PUBLISHED:

    d(name) = SHA-256("RadiANT pv1 development key, NOT FOR PRODUCTION,
                       private key published: " || name) mod (n - 1) + 1

Signatures are RFC 6979 deterministic, so every file this writes is
reproducible byte for byte. The files:

  registry/provenance/00255-radiant-development.json
      The published registry entry for manufacturer 255 (development): the
      RadiANT demo root and its demo batch. FIXTURE 1. The demo root is
      pinned in tools/ant_provenance_trust.py as permanently test-only:
      ineligible from day one, in every competition policy, whatever
      manufacturer id or assurance level a chain through it claims.

  tools/fixtures/provenance/registry/00255-radiant-development.json
  tools/fixtures/provenance/test-policy.json
  tools/fixtures/provenance/devices.json
      FIXTURE 2 and the reissued-certificate fixture. A second test root A
      passes the test policy's rules until its validity ends at a known
      time. Every key here is a published development key, which
      competition mode refuses at any chain position (12.1.3 rule 6), so
      this is observed through the verifier's recorded development-fixture
      opt-in (`fixture_would_accept`), never as an accepted chain. Its
      manufacturer's revocation lists exercise each identifier kind
      at known effective times, and a reissue under a new batch recovers the
      honest devices of a revoked batch. A successor root S is handed over
      from A by a rollover object. See docs/provenance-registry.md.

Nothing here is a frozen vector (vector set 1 is frozen by package 4a-model)
and no provisional value (12.5) appears in any file: the test policy holds
trust values only.
"""

from __future__ import annotations

import argparse
import datetime
import json
import os
import sys
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_trust as trust  # noqa: E402
import radiant_p256 as p256  # noqa: E402

REPO = Path(__file__).resolve().parent.parent
NOT_FOR_PRODUCTION = ("DEVELOPMENT KEYS ONLY - every private key is published "
                      "- NOT FOR PRODUCTION")
SEED = (b"RadiANT pv1 development key, NOT FOR PRODUCTION, "
        b"private key published: ")
MFR = trust.DEVELOPMENT_MANUFACTURER


def scalar(name: str) -> int:
    """The published development scalar for `name`."""
    digest = p256.sha256(SEED + name.encode("ascii"))
    return int.from_bytes(digest, "big") % (p256.N - 1) + 1


def public(name: str) -> bytes:
    return pv.compressed_of(scalar(name))


def published_public_keys() -> dict:
    """{compressed public key: name} for every fixture key (all published;
    this module is registered in ant_provenance_trust's
    KEY_PUBLISHING_GENERATORS)."""
    return {public(n): n for n in Fixtures.KEY_NAMES}


def unix(y: int, m: int, d: int) -> int:
    return int(datetime.datetime(y, m, d, tzinfo=datetime.timezone.utc)
               .timestamp())


def days(y: int, m: int, d: int) -> int:
    """Certificate issue date: days since 2000-01-01 UTC (12.1.3)."""
    return (datetime.date(y, m, d) - datetime.date(2000, 1, 1)).days


# ── Timeline (unix seconds; race times are server time, 12.2.9) ─────────────

DEMO_NOT_BEFORE = unix(2026, 1, 1)
DEMO_NOT_AFTER = unix(2100, 1, 1)
ROOT_A_NOT_BEFORE = unix(2026, 1, 1)
ROOT_A_NOT_AFTER = unix(2027, 1, 1)      # the known end of the test root
ROOT_S_NOT_BEFORE = unix(2026, 12, 1)
ROOT_S_NOT_AFTER = unix(2028, 1, 1)
EFFECTIVE_KEY = unix(2026, 6, 1)         # kind 1 on D2
EFFECTIVE_CERT = unix(2026, 6, 1)        # kind 2 on D3a
EFFECTIVE_BATCH = unix(2026, 7, 1)       # kind 3 on B1 (and kind 4 on A)
EFFECTIVE_KEY_2 = unix(2026, 8, 1)       # kind 1 on D6 (second list)
LIST_1_ISSUED = unix(2026, 5, 25)
LIST_2_ISSUED = unix(2026, 7, 25)
RACE_EARLY = unix(2026, 3, 1)            # before every revocation
RACE_MID = unix(2026, 6, 15)             # after kinds 1 and 2, before kind 3
RACE_LATE = unix(2026, 9, 1)             # after every revocation
RACE_AFTER_A = unix(2027, 2, 1)          # after root A's validity
VERIFIER_NOW = unix(2026, 11, 29)        # the verifier clock the tests use
SERVING = pv.ChannelId(0x1234, 0x0B, 0x05)
SIBLING = pv.ChannelId(0x1234, 0x11, 0x05)
UNKNOWN_KIND = 9

TIMES = {
    "demo_not_before": DEMO_NOT_BEFORE, "demo_not_after": DEMO_NOT_AFTER,
    "root_a_not_before": ROOT_A_NOT_BEFORE,
    "root_a_not_after": ROOT_A_NOT_AFTER,
    "root_s_not_before": ROOT_S_NOT_BEFORE,
    "root_s_not_after": ROOT_S_NOT_AFTER,
    "effective_key": EFFECTIVE_KEY, "effective_cert": EFFECTIVE_CERT,
    "effective_batch": EFFECTIVE_BATCH, "effective_key_2": EFFECTIVE_KEY_2,
    "race_early": RACE_EARLY, "race_mid": RACE_MID, "race_late": RACE_LATE,
    "race_after_a": RACE_AFTER_A, "verifier_now": VERIFIER_NOW,
}


def batch_cert(key: str, issuer: str, serial: int, *, assurance=0,
               profiles=0b011, model=0, equipment=0, mfr=MFR,
               issue=(2026, 1, 1)) -> pv.Certificate:
    return pv.Certificate(
        assurance=assurance, issuer_key_id=pv.key_id(public(issuer)),
        manufacturer_id=mfr, model=model, hw_revision=0, profiles=profiles,
        serial=serial, issue_date=days(*issue), equipment_type=equipment,
        public_key=public(key), batch=True).signed_by(scalar(issuer))


def device_cert(key: str, batch: str, serial: int, issue, *, assurance=0,
                profiles=0b011, model=0x0102, equipment=pv.CLASS_TRAINER,
                mfr=MFR) -> pv.Certificate:
    return pv.Certificate(
        assurance=assurance, issuer_key_id=pv.key_id(public(batch)),
        manufacturer_id=mfr, model=model, hw_revision=1, profiles=profiles,
        serial=serial, issue_date=days(*issue), equipment_type=equipment,
        public_key=public(key)).signed_by(scalar(batch))


def entry(kind: int, effective: int, identifier: bytes) -> pv.RevocationEntry:
    return pv.RevocationEntry(kind, effective,
                              identifier + bytes(32 - len(identifier)))


def revocation_list(signer: str, sequence: int, issued: int, entries,
                    mfr=MFR) -> pv.RevocationList:
    return pv.RevocationList(mfr, sequence, issued, pv.key_id(public(signer)),
                             tuple(entries)).signed_by(scalar(signer))


class Fixtures:
    """Both fixtures as objects. Key names are the `scalar()` names."""

    DEMO_ROOT = "demo root"
    DEMO_BATCH = "demo batch"
    ROOT_A = "test root A"
    ROOT_S = "test root S"
    B1 = "test batch B1"
    B2 = "test batch B2"
    B3 = "test batch B3"

    def __init__(self):
        # Fixture 1: the demo root, its batch and one demo device.
        # The published development batch may issue demo 0x77 scale
        # certificates as well as the original power-profile fixtures.
        self.demo_batch = batch_cert(self.DEMO_BATCH, self.DEMO_ROOT, 1,
                                     profiles=0b111)
        self.devices = {}
        self.notes = {}
        self._dev("DD1", "demo device 1", self.DEMO_BATCH, 1, (2026, 1, 1),
                  "fixture 1: under the demo root; 'valid development "
                  "signature' in demo mode, rejected in competition mode")

        # Fixture 2: test root A, batches B1 (revoked), B1r (a reissued batch
        # certificate for B1's key, which does not revive it) and B2 (the
        # reissue batch), successor root S with batch B3.
        self.b1 = batch_cert(self.B1, self.ROOT_A, 1)
        self.b1r = batch_cert(self.B1, self.ROOT_A, 11, issue=(2026, 7, 10))
        self.b2 = batch_cert(self.B2, self.ROOT_A, 2, assurance=2)
        self.b3 = batch_cert(self.B3, self.ROOT_S, 3, issue=(2026, 12, 1))
        self._dev("D1", "test device 1", self.B1, 1001, (2026, 1, 15),
                  "honest device under B1; rejected once B1 is revoked")
        self._dev("D1r", "test device 1", self.B2, 1001, (2026, 7, 15),
                  "D1 reissued under B2 for the same key: valid after B1's "
                  "revocation")
        self._dev("D2", "test device 2", self.B1, 1002, (2026, 1, 15),
                  "device key revoked by fingerprint (kind 1)")
        self._dev("D2r", "test device 2", self.B2, 1002, (2026, 7, 15),
                  "D2 reissued after its key was revoked: still rejected")
        self._dev("D3a", "test device 3", self.B2, 1003, (2026, 1, 20),
                  "certificate revoked by hash (kind 2): superseded")
        self._dev("D3b", "test device 3", self.B2, 1003, (2026, 5, 1),
                  "D3a's replacement for the same key: valid")
        self._dev("D4", "test device 4", self.B1, 1004, (2025, 12, 1),
                  "issued under B1 with a backdated issue date: still "
                  "rejected after B1's revocation (no issue-date cutoff)")
        self._dev("D5", "test device 5", self.B3, 1005, (2026, 12, 5),
                  "under successor root S's batch B3")
        self._dev("D6", "test device 6", self.B2, 1006, (2026, 2, 1),
                  "device key revoked by fingerprint in the second list only")

        c = self.devices
        self.list1 = revocation_list(self.ROOT_A, 1, LIST_1_ISSUED, [
            entry(pv.REVOKE_FINGERPRINT, EFFECTIVE_KEY,
                  pv.key_fingerprint(c["D2"].public_key)),
            entry(pv.REVOKE_CERT_HASH, EFFECTIVE_CERT, c["D3a"].hash()),
            entry(pv.REVOKE_BATCH_KEY_ID, EFFECTIVE_BATCH,
                  pv.key_id(public(self.B1))),
            entry(pv.REVOKE_ROOT_KEY_ID, EFFECTIVE_BATCH,
                  pv.key_id(public(self.ROOT_A))),
            entry(UNKNOWN_KIND, EFFECTIVE_BATCH, bytes(range(32))),
        ])
        # The second list omits every entry of the first: nothing un-revokes.
        self.list2 = revocation_list(self.ROOT_A, 2, LIST_2_ISSUED, [
            entry(pv.REVOKE_FINGERPRINT, EFFECTIVE_KEY_2,
                  pv.key_fingerprint(c["D6"].public_key)),
        ])
        self.rollover = pv.Rollover(
            MFR, pv.key_id(public(self.ROOT_A)), public(self.ROOT_S),
            ROOT_S_NOT_BEFORE, ROOT_S_NOT_AFTER).signed_by(
                scalar(self.ROOT_A))

        self.demo_root_pin = trust.RootPin(
            MFR, public(self.DEMO_ROOT), DEMO_NOT_BEFORE, DEMO_NOT_AFTER,
            True, "RadiANT demo root: private key published, never eligible")
        self.root_a_pin = trust.RootPin(
            MFR, public(self.ROOT_A), ROOT_A_NOT_BEFORE, ROOT_A_NOT_AFTER,
            True, "test root A: development key, fixture opt-in only")
        self.root_s_pin = trust.RootPin(
            MFR, public(self.ROOT_S), ROOT_S_NOT_BEFORE, ROOT_S_NOT_AFTER,
            True, "test root S: successor of A (rollover verified)")
        self.policy = trust.Policy(
            name="radiant-test-policy", version="fixture-1",
            roots=(self.root_a_pin, self.root_s_pin),
            classes=(pv.CLASS_TRAINER, pv.CLASS_POWER_METER),
            min_assurance=0, firmware_blocklist=(),
            revocation_min_sequence=((MFR, 2),), stale_revocations="reject",
            withdrawals=(),
            note="TEST POLICY, NOT FOR PRODUCTION: pins test roots A and S, "
                 "never the demo root. Every key it names is a published "
                 "development key, so a competition verifier refuses this "
                 "policy at load. Only the verifier's recorded "
                 "development-fixture opt-in loads it, and then only "
                 "reports whether a chain would pass as a fixture: the "
                 "chain is still rejected and never eligible.")

    # Every key name this module derives for a fixture: all published, all
    # in ant_provenance_trust.DEVELOPMENT_KEYS (a test asserts the match).
    KEY_NAMES = (DEMO_ROOT, DEMO_BATCH, "demo device 1", ROOT_A, ROOT_S, B1,
                 B2, B3) + tuple("test device %d" % i for i in range(1, 7))

    def _dev(self, name, key, batch, serial, issue, note):
        self.devices[name] = device_cert(key, batch, serial, issue)
        self.notes[name] = (key, batch, note)

    @property
    def batches(self):
        return (self.demo_batch, self.b1, self.b1r, self.b2, self.b3)

    # ── JSON documents ──────────────────────────────────────────────────────

    def _root(self, pin, note, rollover=b""):
        obj = {"key": pin.key.hex(), "key_id": pin.key_id.hex(),
               "not_before": pin.not_before, "not_after": pin.not_after}
        if rollover:
            obj["rollover"] = rollover.hex()
        obj["note"] = note
        return obj

    def published_registry(self) -> dict:
        return {
            "schema": trust.REGISTRY_SCHEMA,
            "manufacturer_id": MFR,
            "manufacturer": "RadiANT development",
            "development_only": True,
            "note": "The RadiANT demo root. Its private key is PUBLISHED "
                    "(docs/provenance-registry.md): every chain through it is "
                    "a valid development signature in demo mode and is "
                    "rejected in competition mode. Publishing an issuer here "
                    "grants no race eligibility.",
            "roots": [self._root(self.demo_root_pin,
                                 "demo root, " + NOT_FOR_PRODUCTION)],
            "batches": [{"cert": self.demo_batch.encode().hex(),
                         "note": "demo batch: assurance maximum 0, Bicycle "
                                 "Power, FE-C and weight scale, any model "
                                 "and type"}],
            "revocations": [],
        }

    def fixture_registry(self) -> dict:
        doc = self.published_registry()
        doc["note"] = ("FIXTURE 2 registry, " + NOT_FOR_PRODUCTION + ". The "
                       "published development entry plus test roots A and S, "
                       "their batches and A's revocation lists.")
        doc["roots"] += [
            self._root(self.root_a_pin, "test root A"),
            self._root(self.root_s_pin, "test root S, handed over from A",
                       self.rollover.encode()),
        ]
        doc["batches"] += [
            {"cert": self.b1.encode().hex(),
             "note": "B1, revoked by kind 3 from effective_batch"},
            {"cert": self.b1r.encode().hex(),
             "note": "B1 reissued (same key): does not revive it"},
            {"cert": self.b2.encode().hex(),
             "note": "B2, the reissue batch, assurance maximum 2"},
            {"cert": self.b3.encode().hex(), "note": "B3, under root S"},
        ]
        doc["revocations"] = [
            {"list": self.list1.encode().hex(),
             "note": "sequence 1: kind 1 (D2), kind 2 (D3a), kind 3 (B1), "
                     "kind 4 (root A, reported only), kind 9 (unknown, "
                     "skipped)"},
            {"list": self.list2.encode().hex(),
             "note": "sequence 2: kind 1 (D6); omits sequence 1's entries"},
        ]
        return doc

    def devices_doc(self) -> dict:
        return {
            "note": NOT_FOR_PRODUCTION + ". Device certificates for the two "
                    "provenance trust fixtures. Private keys: "
                    "tools/ant_provenance_fixtures.py scalar(key).",
            "times": TIMES,
            "serving": {"dev": SERVING.devnum, "type": SERVING.devtype,
                        "tt": SERVING.txtype},
            "devices": [
                {"name": name, "key": key, "issuer": batch,
                 "cert": self.devices[name].encode().hex(), "note": note}
                for name, (key, batch, note) in self.notes.items()],
        }

    def files(self) -> dict:
        def dump(obj):
            return json.dumps(obj, indent=2) + "\n"
        fx = "tools/fixtures/provenance/"
        return {
            "registry/provenance/00255-radiant-development.json":
                dump(self.published_registry()),
            fx + "registry/00255-radiant-development.json":
                dump(self.fixture_registry()),
            fx + "test-policy.json": dump(self.policy.to_obj()),
            fx + "devices.json": dump(self.devices_doc()),
        }


_CACHE = []


def build() -> Fixtures:
    if not _CACHE:
        _CACHE.append(Fixtures())
    return _CACHE[0]


FIXTURE_REGISTRY = REPO / "tools" / "fixtures" / "provenance" / "registry"
PUBLISHED_REGISTRY = REPO / "registry" / "provenance"
TEST_POLICY = REPO / "tools" / "fixtures" / "provenance" / "test-policy.json"


def stale_files(root: Path = REPO) -> list:
    out = []
    for rel, text in build().files().items():
        path = root / rel
        try:
            have = path.read_bytes().decode("utf-8").replace("\r\n", "\n")
        except OSError:
            out.append(rel)
            continue
        if have != text:
            out.append(rel)
    return out


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--check", action="store_true",
                    help="exit 1 if a committed file differs")
    args = ap.parse_args(argv)
    if args.check:
        stale = stale_files()
        for rel in stale:
            print("stale: %s (run python tools/ant_provenance_fixtures.py)"
                  % rel)
        return 1 if stale else 0
    for rel, text in build().files().items():
        path = REPO / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(text.encode("utf-8"))
        print("wrote %s" % rel)
    return 0


if __name__ == "__main__":
    sys.exit(main())
