#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Tests for the provenance trust layer (package 4a-trust):
tools/ant_provenance_trust.py, ant_provenance_fixtures.py,
ant_provenance_verify.py, ant_provenance_provision.py and
scripts/check_provenance_registry.py.

    python -m unittest tools.test_ant_provenance_trust     (from the repo root)

The plan's first test-allocation row, on the host: labels, every signed field
flipped, the chain (root -> batch -> device: wrong signer, wrong scope,
expired, permitted-profile set), the assurance bound, subtype confusion,
reserved values, root rollover, revocation of each kind (order independence,
accumulate only, freshness, withdrawals) and certificate reissue. Each test
asserts the accepted control next to the rejection, so a rule that stops
rejecting, or a check that starts rejecting everything, fails it.

Every fixture key is a published development key, which competition mode
refuses at every chain position (12.1.3 rule 6), and a competition policy
that pins one is refused at load. The verifier's recorded
development-fixture opt-in allows that policy and REPORTS
`fixture_would_accept`, but the chain stays rejected. So the rule tests run
on `FixtureCtx` (below), a TEST-ONLY view that reads "would pass as a
fixture" as accepted and drops the development-key reason, so each test
asserts the one rule it is about. `TestDevelopmentKeys` and
`TestEligibility` use the raw TrustContext and show the chain rejected and
never eligible. Eligibility is shown on a "production-like" world of keys
outside the published set (`Prod`).
"""

from __future__ import annotations

import ast
import contextlib
import dataclasses
import importlib
import io
import itertools
import json
import os
import re
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_fixtures as fx  # noqa: E402
import ant_provenance_provision as provision  # noqa: E402
import ant_provenance_trust as trust  # noqa: E402
import ant_provenance_verify as verify  # noqa: E402
import gen_provenance_examples as gen  # noqa: E402
import radiant_p256 as p256  # noqa: E402

REPO = Path(__file__).resolve().parent.parent
F = fx.build()
DEV = F.devices
SERVING = fx.SERVING
SIBLING = fx.SIBLING
OTHER_MFR = 0xFFF0          # a manufacturer id used only inside these tests
ALL_LABELS = tuple(pv.LABEL_TEXTS)
NOW = fx.VERIFIER_NOW


_RANDOM = {}


def scalar(name: str) -> int:
    """The published scalar for a fixture key name; for any other name a
    RANDOM scalar drawn at test time (os.urandom via secrets), so the
    production-like world here is not derivable from the repository."""
    if name in fx.Fixtures.KEY_NAMES:
        return fx.scalar(name)
    if name not in _RANDOM:
        _RANDOM[name] = p256.generate_private_key()
    return _RANDOM[name]


def public(name: str) -> bytes:
    return pv.compressed_of(scalar(name))


def batch_cert(key, issuer, serial, *, assurance=0, profiles=0b011, model=0,
               equipment=0, mfr=fx.MFR, issue=(2026, 1, 1)):
    return pv.Certificate(
        assurance=assurance, issuer_key_id=pv.key_id(public(issuer)),
        manufacturer_id=mfr, model=model, hw_revision=0, profiles=profiles,
        serial=serial, issue_date=fx.days(*issue), equipment_type=equipment,
        public_key=public(key), batch=True).signed_by(scalar(issuer))


def device_cert(key, batch, serial, issue, *, assurance=0, profiles=0b011,
                model=0x0102, equipment=pv.CLASS_TRAINER, mfr=fx.MFR):
    return pv.Certificate(
        assurance=assurance, issuer_key_id=pv.key_id(public(batch)),
        manufacturer_id=mfr, model=model, hw_revision=1, profiles=profiles,
        serial=serial, issue_date=fx.days(*issue), equipment_type=equipment,
        public_key=public(key)).signed_by(scalar(batch))


def revocation_list(signer, sequence, issued, entries, mfr=fx.MFR):
    return pv.RevocationList(mfr, sequence, issued, pv.key_id(public(signer)),
                             tuple(entries)).signed_by(scalar(signer))


def flip(data: bytes, offset: int, mask: int = 0x01) -> bytes:
    out = bytearray(data)
    out[offset] ^= mask
    return bytes(out)


_REGISTRY = []


def registry():
    """The fixture registry (immutable, so loaded once)."""
    if not _REGISTRY:
        _REGISTRY.append(trust.Registry.load(fx.FIXTURE_REGISTRY))
    return _REGISTRY[0]


def policy(**changes):
    base = F.policy
    if not changes:
        return base
    return pv._replace(base, **changes)


class FixtureCtx(trust.TrustContext):
    """TEST-ONLY view of a development-fixture context: a result whose only
    reason is the development key reads as accepted, and that reason is
    dropped from the others, so a rule test sees only its own rule.
    Staleness is not a chain reason (it is eligibility), and fixture lists
    never count toward freshness, so the view ignores it. The raw results
    (always rejected) are asserted in TestDevelopmentKeys."""

    @staticmethod
    def _view(r):
        if r.fixture_would_accept or r.reasons == (trust.R_DEV_KEY,):
            return dataclasses.replace(r, accepted=True, reasons=())
        rest = tuple(x for x in r.reasons if x != trust.R_DEV_KEY)
        return dataclasses.replace(r, reasons=rest or r.reasons)

    def check_chain(self, *args, **kw):
        return self._view(super().check_chain(*args, **kw))

    def check_rollover(self, *args, **kw):
        return self._view(super().check_rollover(*args, **kw))


def ctx(mode=trust.MODE_COMPETITION, pol="default", reg="default",
        apply=(F.list1, F.list2), now=NOW, extra_batches=(), raw=False):
    """A verifier over the fixtures: competition mode with the recorded
    development-fixture opt-in, seen through FixtureCtx unless `raw`."""
    pol = policy() if pol == "default" else pol
    reg = registry() if reg == "default" else reg
    kind = trust.TrustContext if raw else FixtureCtx
    c = kind(mode, policy=pol, registry=reg, extra_batches=extra_batches,
             now=now, development_fixture=True)
    for lst in apply:
        c.revocations.apply(lst.encode() if hasattr(lst, "encode") else lst,
                            now)
    return c


def bare_ctx(pins, batches, mode=trust.MODE_COMPETITION, fixture=True,
             **pol):
    """Explicit pins and batches, no registry, no lists (stale data makes a
    chain ineligible, never rejected, so the rule under test is the only one
    that can fail). With `fixture`, the development-fixture opt-in seen
    through FixtureCtx; without, the plain competition verifier."""
    p = trust.Policy("unit", "1", tuple(pins), **pol)
    kind = FixtureCtx if fixture else trust.TrustContext
    return kind(mode, policy=p, registry=trust.Registry(()),
                extra_batches=tuple(batches), now=NOW,
                development_fixture=fixture)


def sign_raw(d: int, label_name: str, tbs: bytes) -> bytes:
    return pv.sign(d, pv.LABELS[label_name] + tbs)


def raw_cert(tbs: bytes, d: int, label_name="label_cert") -> bytes:
    """A certificate whose 56 signed bytes are given as is (so a reserved
    value the dataclass would refuse can still be validly signed)."""
    assert len(tbs) == pv.CERT_TBS_LEN
    return tbs + sign_raw(d, label_name, tbs)


def pin(name, mfr=fx.MFR, nb=fx.ROOT_A_NOT_BEFORE, na=fx.ROOT_A_NOT_AFTER,
        pinned=True):
    return trust.RootPin(mfr, public(name), nb, na, pinned)


class Prod:
    """A production-like world: root, batch and device keys outside the
    published development set, manufacturer OTHER_MFR, one fresh list."""

    ROOT, BATCH, DEVICE = "unit prod root", "unit prod batch", \
        "unit prod device"
    pin = trust.RootPin(OTHER_MFR, public(ROOT), fx.ROOT_A_NOT_BEFORE,
                        fx.ROOT_S_NOT_AFTER)
    batch = batch_cert(BATCH, ROOT, 1, mfr=OTHER_MFR)
    cert = device_cert(DEVICE, BATCH, 9, (2026, 1, 2), mfr=OTHER_MFR)
    list1 = revocation_list(ROOT, 1, 0, [], mfr=OTHER_MFR)

    @classmethod
    def policy(cls, **kw):
        kw.setdefault("revocation_min_sequence", ((OTHER_MFR, 1),))
        return trust.Policy("prod-like", "1", (cls.pin,), **kw)

    @classmethod
    def ctx(cls, lists=None, registry=None, fixture=False, **kw):
        c = trust.TrustContext(trust.MODE_COMPETITION, policy=cls.policy(**kw),
                               registry=registry, extra_batches=(cls.batch,),
                               now=NOW, development_fixture=fixture)
        c.apply_revocations([x.encode() for x in
                             ([cls.list1] if lists is None else lists)])
        return c


def registry_of(mfr, roots, batches=(), lists=(), development=False):
    """An in-memory registry with one entry. roots: (name, rollover)."""
    doc = {"schema": trust.REGISTRY_SCHEMA, "manufacturer_id": mfr,
           "manufacturer": "unit", "development_only": development,
           "roots": [], "batches": [{"cert": b.encode().hex()}
                                    for b in batches],
           "revocations": [{"list": x.encode().hex() if hasattr(x, "encode")
                            else x.hex()} for x in lists]}
    for name, rollover in roots:
        key = public(name)
        root = {"key": key.hex(), "key_id": pv.key_id(key).hex(),
                "not_before": fx.ROOT_A_NOT_BEFORE,
                "not_after": fx.ROOT_S_NOT_AFTER}
        if rollover is not None:
            root["rollover"] = rollover.encode().hex()
            root["not_before"] = rollover.not_before
            root["not_after"] = rollover.not_after
        doc["roots"].append(root)
    return trust.Registry((trust.parse_registry_entry(doc),)), doc


# ── Statement helpers ──────────────────────────────────────────────────────

DEVICE_1 = scalar("test device 1")
NONCE = bytes(range(16))
CTX_HASH = bytes(range(100, 115))
VER_XY = pv.raw_of(scalar("unit verifier ephemeral"))
EPH = pv.compressed_of(scalar("unit device ephemeral"))


def manifest(**kw):
    base = gen.manifest(tick=1000, accumulator=123456, counter=5)
    return pv._replace(base, **kw)


def plain(cert=None, m=None, d=DEVICE_1, nonce=NONCE, serving=SERVING):
    cert = cert or DEV["D1r"]
    m = m or manifest()
    sig = pv.sign(d, pv.tbs_plain(cert.hash(), serving, nonce, m))
    return pv.PlainStatement(m, sig).encode()


def opening(cert=None, m=None, d=DEVICE_1, serving=SERVING):
    cert = cert or DEV["D1r"]
    m = m or manifest()
    sig = pv.sign(d, pv.tbs_open(cert.hash(), serving, VER_XY, CTX_HASH, m,
                                 EPH, 0, 3))
    return pv.OpeningStatement(m, EPH, 0, 3, sig).encode()


def tail(vouch_since_open=0):
    return pv.CloseTail(0, 77777, 1, 4, 0, vouch_since_open)


OPEN_HASH = bytes(range(32, 64))


def closing(cert=None, m=None, t=None, d=DEVICE_1, serving=SERVING):
    cert = cert or DEV["D1r"]
    m = m or manifest()
    t = t or tail()
    sig = pv.sign(d, pv.tbs_close(cert.hash(), serving, OPEN_HASH, m, t))
    return pv.CloseStatement(m, t, sig).encode()


HELD = {pv.STATEMENT_PLAIN: {"nonce": NONCE},
        pv.STATEMENT_OPEN: {"verifier_pub_xy": VER_XY,
                            "context_hash": CTX_HASH},
        pv.STATEMENT_CLOSE: {"open_hash": OPEN_HASH}}


def check(subtype, obj, cert=None, serving=SERVING, **held):
    args = dict(HELD[subtype]) if subtype in HELD else {}
    args.update(held)
    return trust.check_statement(cert or DEV["D1r"], serving, subtype, obj,
                                 **args)


# ── Labels ──────────────────────────────────────────────────────────────────


class TestLabels(unittest.TestCase):
    def test_label_table_matches_section_12_1_2_text(self):
        """The verifier's label table is the spec's table, read from the
        document itself: a renamed or retyped label fails here."""
        text = (REPO / "docs" / "radiant-provenance-spec.md").read_text(
            encoding="utf-8")
        section = text.split("#### 12.1.2 Domain labels", 1)[1]
        section = section.split("#### 12.1.3", 1)[0]
        rows = dict(re.findall(r"^\| `(label_[a-z_]+)` \| `([^`]+)` \|",
                               section, re.M))
        self.assertEqual(rows, pv.LABEL_TEXTS)
        for name in rows:
            self.assertEqual(len(pv.LABELS[name]), 32)

    def test_certificate_only_under_label_cert(self):
        cert = DEV["D1r"]
        good = ctx().check_chain(cert.encode(), fx.RACE_LATE)
        self.assertTrue(good.accepted, good.reasons)
        for name in ALL_LABELS:
            if name == "label_cert":
                continue
            forged = raw_cert(cert.tbs(), scalar(F.B2), name)
            r = ctx().check_chain(forged, fx.RACE_LATE)
            self.assertFalse(r.accepted, name)
            self.assertIn(trust.R_CERT_SIGNATURE, r.reasons, name)

    def test_batch_only_under_label_batch(self):
        """A batch certificate re-signed by its root under any other label
        (label_cert included: a device certificate cannot stand in for a
        batch) breaks every chain through it."""
        good = bare_ctx([F.root_a_pin], [F.b2])
        self.assertTrue(good.check_chain(DEV["D1r"].encode(),
                                         fx.RACE_LATE).accepted)
        for name in ALL_LABELS:
            if name == "label_batch":
                continue
            batch = pv.Certificate.decode(raw_cert(F.b2.tbs(),
                                                   scalar(F.ROOT_A), name),
                                          batch=True)
            r = bare_ctx([F.root_a_pin], [batch]).check_chain(
                DEV["D1r"].encode(), fx.RACE_LATE)
            self.assertFalse(r.accepted, name)
            self.assertIn(trust.R_BATCH_SIGNATURE, r.reasons, name)

    def test_batch_certificate_presented_as_device_certificate(self):
        r = ctx().check_chain(F.b2, fx.RACE_LATE)
        self.assertEqual(r.reasons, (trust.R_NOT_DEVICE_CERT,))
        r = ctx().check_chain(F.b2.encode(), fx.RACE_LATE)
        self.assertFalse(r.accepted)
        st = check(pv.STATEMENT_PLAIN, plain(), cert=F.b2)
        self.assertEqual(st.reasons, (trust.R_NOT_DEVICE_CERT,))
        with self.assertRaises(trust.TrustConfigError):
            trust.TrustContext(trust.MODE_DEMO, extra_batches=(DEV["D1r"],))

    def test_statements_only_under_their_own_label(self):
        """Plain and opening statements under label_stmt / label_stmt_neg,
        closes under label_close / label_close_neg; every other label,
        rekey and rollover included, fails."""
        m = manifest()
        held = (DEV["D1r"].hash(), SERVING)
        plain_tbs = pv.tbs_plain(*held, NONCE, m)[32:]
        close_tbs = pv.tbs_close(*held, OPEN_HASH, m, tail())[32:]
        for name in ALL_LABELS:
            sig = sign_raw(DEVICE_1, name, plain_tbs)
            r = check(pv.STATEMENT_PLAIN,
                      pv.PlainStatement(m, sig).encode())
            self.assertEqual(r.valid, name == "label_stmt", name)
            sig = sign_raw(DEVICE_1, name, close_tbs)
            r = check(pv.STATEMENT_CLOSE,
                      pv.CloseStatement(m, tail(), sig).encode())
            self.assertEqual(r.valid, name == "label_close", name)

    def test_negative_fails_closed_and_vouch_rules_per_bit(self):
        neg = manifest(vouch=0x01)
        good = check(pv.STATEMENT_PLAIN, plain(m=neg))
        self.assertTrue(good.valid)
        self.assertTrue(good.negative)
        tbs = pv.tbs_plain(DEV["D1r"].hash(), SERVING, NONCE, neg)[32:]
        sig = sign_raw(DEVICE_1, "label_stmt", tbs)
        self.assertFalse(check(pv.STATEMENT_PLAIN,
                               pv.PlainStatement(neg, sig).encode()).valid)
        t = tail(vouch_since_open=0x04)
        tbs = pv.tbs_close(DEV["D1r"].hash(), SERVING, OPEN_HASH, manifest(),
                           t)[32:]
        sig = sign_raw(DEVICE_1, "label_close", tbs)
        self.assertFalse(check(pv.STATEMENT_CLOSE, pv.CloseStatement(
            manifest(), t, sig).encode()).valid)
        close = check(pv.STATEMENT_CLOSE, closing(t=t))
        self.assertTrue(close.negative)
        # Per-bit rules (12.1.4 reference): standing bits refuse, recoverable
        # bits exclude; "accept" is the bench's accept-negative switch.
        c = ctx()
        chain = c.check_chain(DEV["D1r"].encode(), fx.RACE_LATE)
        self.assertIn("vouch-bit-0-refuse", c.eligibility(chain, good))
        self.assertIn("vouch-bit-2-exclude", c.eligibility(chain, close))
        rules = tuple((b, trust.VOUCH_ACCEPT) for b in trust.VOUCH_BITS)
        c2 = ctx(pol=policy(vouch_rules=rules))
        self.assertFalse([e for e in c2.eligibility(chain, good)
                          if e.startswith("vouch")])

    def test_revocation_list_only_under_label_revoke(self):
        good = F.list1
        for name in ALL_LABELS:
            if name == "label_revoke":
                continue
            data = good.encode()[:-64] + sign_raw(
                scalar(F.ROOT_A), name, good.encode()[:-64])
            c = ctx(apply=())
            out = c.revocations.apply(data, NOW)
            self.assertFalse(out.accepted, name)
            self.assertIn(trust.R_SIGNATURE, out.reasons, name)
            self.assertEqual(c.revocations.snapshot(), frozenset())
        out = ctx(apply=()).revocations.apply(good.encode(), NOW)
        self.assertTrue(out.accepted)

    def test_rekey_endorsement_never_accepted(self):
        """12.1.13: label_rekey is reserved; a validly signed re-key
        endorsement is refused whoever signed it."""
        rk = pv.RekeyEndorsement(public("test device 9"), 1001,
                                 gen.FIRMWARE, 1).signed_by(
                                     scalar("unit endorsement key"))
        data = rk.encode()
        self.assertEqual(len(data), pv.REKEY_LEN)
        self.assertEqual(pv.RekeyEndorsement.decode(data), rk)
        self.assertTrue(pv.verify(public("unit endorsement key"),
                                  rk.signing_input(), rk.signature))
        r = trust.check_rekey(data)
        self.assertFalse(r.accepted)
        self.assertEqual(r.reasons, (trust.R_REKEY,))
        self.assertFalse(trust.check_rekey(data[:-1]).accepted)


# ── Every signed field flipped ─────────────────────────────────────────────


class TestFieldFlips(unittest.TestCase):
    def test_device_certificate_every_signed_byte(self):
        c = ctx()
        cert = DEV["D1r"].encode()
        self.assertTrue(c.check_chain(cert, fx.RACE_LATE).accepted)
        for off in range(pv.CERT_TBS_LEN):
            for mask in (0x01, 0x80):
                r = c.check_chain(flip(cert, off, mask), fx.RACE_LATE)
                self.assertFalse(r.accepted, "byte %d mask %02x" % (off, mask))

    def test_batch_certificate_every_signed_byte(self):
        batch = F.b2.encode()
        self.assertTrue(bare_ctx([F.root_a_pin], [F.b2]).check_chain(
            DEV["D1r"].encode(), fx.RACE_LATE).accepted)
        for off in range(pv.CERT_TBS_LEN):
            try:
                flipped = pv.Certificate.decode(flip(batch, off), batch=True)
            except pv.MalformedError:
                continue            # a reserved value: never loads at all
            r = bare_ctx([F.root_a_pin], [flipped]).check_chain(
                DEV["D1r"].encode(), fx.RACE_LATE)
            self.assertFalse(r.accepted, "batch byte %d" % off)

    def test_revocation_list_every_signed_byte(self):
        data = F.list1.encode()
        for off in range(len(data) - pv.SIG_LEN):
            c = ctx(apply=())
            out = c.revocations.apply(flip(data, off), NOW)
            self.assertFalse(out.accepted, "list byte %d" % off)
            self.assertEqual(c.revocations.snapshot(), frozenset(),
                             "list byte %d" % off)

    def test_rollover_every_signed_byte(self):
        data = F.rollover.encode()
        c = ctx()
        self.assertTrue(c.check_rollover(data).accepted)
        for off in range(len(data) - pv.SIG_LEN):
            r = c.check_rollover(flip(data, off))
            self.assertFalse(r.accepted, "rollover byte %d" % off)

    def _flip_object(self, subtype, obj):
        self.assertTrue(check(subtype, obj).valid)
        for off in range(len(obj) - pv.SIG_LEN):
            r = check(subtype, flip(obj, off))
            self.assertFalse(r.valid, "subtype %d object byte %d"
                             % (subtype, off))

    def test_plain_statement_every_travelling_byte(self):
        self._flip_object(pv.STATEMENT_PLAIN, plain())

    def test_opening_statement_every_travelling_byte(self):
        self._flip_object(pv.STATEMENT_OPEN, opening())

    def test_close_every_travelling_byte(self):
        self._flip_object(pv.STATEMENT_CLOSE, closing())

    def test_every_held_field_flipped(self):
        """Fields the verifier holds and never receives: serving channel,
        nonce, verifier key, context hash, opening-statement hash, and the
        certificate hash (another certificate for the same key)."""
        cases = ((pv.STATEMENT_PLAIN, plain(), "nonce"),
                 (pv.STATEMENT_OPEN, opening(), "verifier_pub_xy"),
                 (pv.STATEMENT_OPEN, opening(), "context_hash"),
                 (pv.STATEMENT_CLOSE, closing(), "open_hash"))
        for subtype, obj, key in cases:
            value = HELD[subtype][key]
            for off in range(len(value)):
                try:
                    r = check(subtype, obj, **{key: flip(value, off)})
                except pv.MalformedError:
                    continue
                self.assertFalse(r.valid, "%s byte %d" % (key, off))
        for subtype, obj in ((0, plain()), (1, opening()), (2, closing())):
            raw = SERVING.encode()
            for off in range(4):
                for mask in (0x01, 0x02, 0x40):
                    try:
                        ch = pv.ChannelId.decode(flip(raw, off, mask))
                    except pv.MalformedError:
                        continue
                    self.assertFalse(check(subtype, obj, serving=ch).valid,
                                     "serving byte %d" % off)
            self.assertFalse(check(subtype, obj, cert=DEV["D1"]).valid)


# ── The chain: root -> batch -> device ─────────────────────────────────────


EXPECTED = {  # device -> (early, mid, late, after A), fixture opt-in
    "DD1": (False, False, False, False),
    "D1": (True, True, False, False),
    "D1r": (True, True, True, False),
    "D2": (True, False, False, False),
    "D2r": (True, False, False, False),
    "D3a": (True, False, False, False),
    "D3b": (True, True, True, False),
    "D4": (True, True, False, False),
    "D5": (False, False, False, True),
    "D6": (True, True, False, False),
}
RACES = (fx.RACE_EARLY, fx.RACE_MID, fx.RACE_LATE, fx.RACE_AFTER_A)


class TestChain(unittest.TestCase):
    def test_fixture_matrix(self):
        c = ctx()
        self.assertEqual(set(EXPECTED), set(DEV))
        for name, want in EXPECTED.items():
            got = tuple(c.check_chain(DEV[name].encode(), t).accepted
                        for t in RACES)
            self.assertEqual(got, want, name)

    def test_wrong_signer_for_the_batch(self):
        forged = pv._replace(F.b2, signature=b"").signed_by(
            scalar("unit impostor root"))
        r = bare_ctx([F.root_a_pin], [forged]).check_chain(
            DEV["D1r"].encode(), fx.RACE_LATE)
        self.assertFalse(r.accepted)
        self.assertIn(trust.R_BATCH_SIGNATURE, r.reasons)

    def test_wrong_signer_for_the_device(self):
        forged = pv._replace(DEV["D1r"], signature=b"").signed_by(
            scalar(F.B1))
        r = ctx().check_chain(forged.encode(), fx.RACE_EARLY)
        self.assertFalse(r.accepted)
        self.assertIn(trust.R_CERT_SIGNATURE, r.reasons)

    def test_unknown_batch_and_unknown_root(self):
        cert = device_cert("test device 1", "unit unknown batch", 1,
                              (2026, 1, 1))
        r = ctx().check_chain(cert.encode(), fx.RACE_EARLY)
        self.assertEqual(r.reasons, (trust.R_BATCH_UNKNOWN,))
        batch = batch_cert("unit orphan batch", "unit unknown root", 9)
        cert = device_cert("test device 1", "unit orphan batch", 1,
                              (2026, 1, 1))
        r = bare_ctx([F.root_a_pin], [batch]).check_chain(cert.encode(),
                                                          fx.RACE_EARLY)
        self.assertEqual(r.reasons, (trust.R_ROOT_UNKNOWN,))

    def test_root_issues_only_for_its_own_manufacturer(self):
        batch = batch_cert("unit x batch", F.ROOT_A, 5, mfr=OTHER_MFR)
        cert = device_cert("test device 1", "unit x batch", 1,
                              (2026, 1, 1), mfr=OTHER_MFR)
        r = bare_ctx([F.root_a_pin], [batch]).check_chain(cert.encode(),
                                                          fx.RACE_EARLY)
        self.assertFalse(r.accepted)
        self.assertIn(trust.R_ROOT_MANUFACTURER, r.reasons)
        ok = bare_ctx([pin(F.ROOT_A, mfr=OTHER_MFR)], [batch]).check_chain(
            cert.encode(), fx.RACE_EARLY)
        self.assertTrue(ok.accepted, ok.reasons)

    def test_device_manufacturer_must_equal_the_batch(self):
        cert = device_cert("test device 1", F.B2, 1, (2026, 1, 1),
                              mfr=OTHER_MFR)
        r = ctx().check_chain(cert.encode(), fx.RACE_EARLY)
        self.assertIn(trust.R_CERT_MANUFACTURER, r.reasons)

    def test_model_and_equipment_scope(self):
        batch = batch_cert("unit scoped batch", F.ROOT_A, 6, model=7,
                              equipment=pv.CLASS_POWER_METER)
        c = bare_ctx([F.root_a_pin], [batch])

        def chain(**kw):
            cert = device_cert("test device 1", "unit scoped batch", 1,
                                  (2026, 1, 1), **kw)
            return c.check_chain(cert.encode(), fx.RACE_EARLY)

        self.assertTrue(chain(model=7, equipment=2).accepted)
        self.assertIn(trust.R_MODEL, chain(model=8, equipment=2).reasons)
        self.assertIn(trust.R_EQUIPMENT, chain(model=7, equipment=1).reasons)
        self.assertTrue(ctx().check_chain(DEV["D1r"].encode(),
                                          fx.RACE_EARLY).accepted)

    def test_root_validity_judged_on_race_time_inclusive(self):
        c = ctx()
        cert = DEV["D3b"].encode()
        for t, ok in ((fx.ROOT_A_NOT_BEFORE - 1, False),
                      (fx.ROOT_A_NOT_BEFORE, True),
                      (fx.ROOT_A_NOT_AFTER, True),
                      (fx.ROOT_A_NOT_AFTER + 1, False)):
            r = c.check_chain(cert, t)
            self.assertEqual(r.accepted, ok, t)
            if not ok:
                self.assertIn(trust.R_ROOT_VALIDITY, r.reasons)
        with self.assertRaises(pv.MalformedError):
            trust.RootPin(fx.MFR, public(F.ROOT_A), 5, 5)

    def test_unpinned_root_trusts_no_chain(self):
        pins = (pv._replace(F.root_a_pin, pinned=False), F.root_s_pin)
        r = ctx(pol=policy(roots=pins)).check_chain(DEV["D3b"].encode(),
                                                    fx.RACE_EARLY)
        self.assertFalse(r.accepted)
        self.assertIn(trust.R_ROOT_UNPINNED, r.reasons)

    def test_permitted_profile_set(self):
        narrow = batch_cert("unit power batch", F.ROOT_A, 7,
                               profiles=0b001)
        c = bare_ctx([F.root_a_pin], [narrow])
        wide = device_cert("test device 1", "unit power batch", 1,
                              (2026, 1, 1), profiles=0b011)
        self.assertIn(trust.R_PROFILES,
                      c.check_chain(wide.encode(), fx.RACE_EARLY).reasons)
        power = device_cert("test device 1", "unit power batch", 1,
                               (2026, 1, 1), profiles=0b001)
        self.assertTrue(c.check_chain(power.encode(), fx.RACE_EARLY,
                                      serving=SERVING).accepted)
        fec = pv.ChannelId(0x1234, 0x11, 5)
        self.assertIn(trust.R_SERVING_TYPE, c.check_chain(
            power.encode(), fx.RACE_EARLY, serving=fec).reasons)
        self.assertIn(trust.R_SIBLING_TYPE, c.check_chain(
            power.encode(), fx.RACE_EARLY, serving=SERVING,
            sibling=fec).reasons)
        both = ctx()
        cert = DEV["D1r"].encode()
        self.assertTrue(both.check_chain(cert, fx.RACE_EARLY, serving=SERVING,
                                         sibling=SIBLING).accepted)
        self.assertIn(trust.R_SIBLING_SAME, both.check_chain(
            cert, fx.RACE_EARLY, serving=SERVING, sibling=SERVING).reasons)
        for devtype in (0x77, 0x78, 0x01, 0x7F):
            ch = pv.ChannelId(0x1234, devtype, 5)
            self.assertIn(trust.R_SERVING_TYPE, both.check_chain(
                cert, fx.RACE_EARLY, serving=ch).reasons, hex(devtype))
        st = check(pv.STATEMENT_PLAIN, plain(cert=power, serving=SERVING),
                   cert=power)
        self.assertIn(trust.R_SIBLING_TYPE, st.reasons)

    def test_competition_mode_requires_a_policy(self):
        with self.assertRaises(trust.TrustConfigError):
            trust.TrustContext(trust.MODE_COMPETITION, registry=registry())

    def test_registry_grants_no_trust_in_competition(self):
        other = trust.Policy("unit", "1", (pin("unit unrelated root"),))
        r = ctx(pol=other).check_chain(DEV["D3b"].encode(), fx.RACE_EARLY)
        self.assertEqual(r.reasons, (trust.R_ROOT_UNKNOWN,))
        demo = ctx(mode=trust.MODE_DEMO, pol=None)
        d = demo.check_chain(DEV["D3b"].encode(), fx.RACE_EARLY)
        self.assertTrue(d.accepted)
        # Demo mode: every accepted chain is a development verdict.
        self.assertEqual(d.verdict, trust.VERDICT_DEVELOPMENT)
        self.assertIn(trust.E_DEVELOPMENT, demo.eligibility(d))

    def test_demo_root_in_demo_mode(self):
        c = trust.TrustContext(trust.MODE_DEMO, registry=trust.Registry.load(
            fx.PUBLISHED_REGISTRY), now=NOW)
        r = c.check_chain(DEV["DD1"].encode(), fx.RACE_EARLY)
        self.assertTrue(r.accepted)
        self.assertEqual(r.verdict, trust.VERDICT_DEVELOPMENT)
        self.assertTrue(r.development)
        self.assertIn(trust.E_DEVELOPMENT, c.eligibility(r))
        bare = trust.TrustContext(trust.MODE_DEMO, extra_batches=(
            F.demo_batch,), now=NOW)
        self.assertEqual(bare.check_chain(DEV["DD1"].encode(),
                                          fx.RACE_EARLY).verdict,
                         trust.VERDICT_DEVELOPMENT)

    def test_demo_root_rejected_in_competition_whatever_it_claims(self):
        """Even under the development-fixture opt-in."""
        demo_d = scalar(F.DEMO_ROOT)
        for mfr in (fx.MFR, 1, 32, OTHER_MFR):
            for level in range(pv.ASSURANCE_MAX + 1):
                batch = pv.Certificate(
                    assurance=level, issuer_key_id=trust.DEMO_ROOT_KEY_ID,
                    manufacturer_id=mfr, model=0, hw_revision=0,
                    profiles=0b011, serial=1, issue_date=9500,
                    equipment_type=0, public_key=public("unit demo batch"),
                    batch=True).signed_by(demo_d)
                cert = device_cert("test device 1", "unit demo batch", 1,
                                      (2026, 1, 1), assurance=level, mfr=mfr)
                demo_pin = trust.RootPin(mfr, trust.DEMO_ROOT_KEY, 0,
                                         trust.U32_MAX)
                cases = (([Prod.pin], False), ([F.root_a_pin], True),
                         ([F.root_a_pin, demo_pin], True))
                for pins, fixture in cases:
                    r = bare_ctx(pins, [batch], fixture=fixture) \
                        .check_chain(cert.encode(), fx.RACE_EARLY)
                    self.assertFalse(r.accepted, (mfr, level, len(pins)))
                    self.assertIn(trust.R_DEMO_ROOT, r.reasons)
                    self.assertFalse(r.fixture_would_accept)
                # A plain competition policy cannot even pin it.
                with self.assertRaises(trust.TrustConfigError):
                    bare_ctx([Prod.pin, demo_pin], [batch], fixture=False)


# ── Development keys (12.1.3 rule 6, competition) ──────────────────────────


class TestDevelopmentKeys(unittest.TestCase):
    def test_table_equals_every_registered_generator(self):
        """One table: the union of every key-publishing module's keys,
        regenerated byte for byte by ant_provenance_devkeys."""
        import ant_provenance_devkeys as devkeys
        union = {}
        for name in trust.KEY_PUBLISHING_GENERATORS:
            keys = importlib.import_module(name).published_public_keys()
            self.assertTrue(keys, name)
            for key, label in keys.items():
                union.setdefault(key, "%s: %s" % (name, label))
        self.assertEqual(union, trust.DEVELOPMENT_KEYS)
        self.assertEqual(devkeys.main(["--check"]), 0)
        used = {r.key for r in registry().roots()}
        used |= {b.public_key for b in registry().batches()}
        used |= {c.public_key for c in DEV.values()}
        self.assertLessEqual(used, set(trust.DEVELOPMENT_KEYS))
        import test_radiant_p256 as t
        self.assertIn(pv.compressed_of(t.RFC6979_X), trust.DEVELOPMENT_KEYS)

    def test_sweep_finds_no_unregistered_private_key_source(self):
        """Every tools/ module that defines a P-256 private scalar (a
        constant whose name says so, or a row table its comment says holds
        private keys) is registered, and each such constant's public key is
        in the table: an unregistered source fails here."""
        name_re = re.compile(r"(?i)(^|_)(d|x|priv|private|secret|sk|scalar|"
                             r"diut)(_|$)")
        rows_re = re.compile(r"(?i)rows?:.*(private|diut)")
        found = {}
        for path in sorted((REPO / "tools").glob("*.py")):
            src = path.read_text(encoding="utf-8")
            hits = []
            tree = ast.parse(src)
            for node in ast.walk(tree):
                if isinstance(node, ast.Assign) and \
                        isinstance(node.value, ast.Constant):
                    v = node.value.value
                    if isinstance(v, str) and re.fullmatch(
                            r"(0x)?[0-9a-fA-F]{63,64}", v):
                        v = int(v, 16)
                    if isinstance(v, int) and not isinstance(v, bool) and \
                            2 ** 200 < v < p256.N:
                        for t in node.targets:
                            if isinstance(t, ast.Name) and \
                                    name_re.search(t.id):
                                hits.append(v)
            if hits or any(rows_re.search(line)
                           for line in src.splitlines()
                           if line.lstrip().startswith("#")):
                found[path.stem] = hits
        self.assertIn("test_radiant_p256", found)
        for module, hits in found.items():
            self.assertIn(module, trust.KEY_PUBLISHING_GENERATORS, module)
            for d in hits:
                self.assertIn(pv.compressed_of(d), trust.DEVELOPMENT_KEYS,
                              module)
    def test_competition_policy_pinning_a_development_key_is_refused(self):
        for root in (F.root_a_pin, F.demo_root_pin, trust.RootPin(
                OTHER_MFR, pv.compressed_of(gen.example_key("root")), 1, 2)):
            with self.assertRaises(trust.TrustConfigError):
                trust.TrustContext(trust.MODE_COMPETITION, policy=trust.Policy(
                    "unit", "1", (Prod.pin, root)), now=NOW)
        trust.TrustContext(trust.MODE_DEMO, policy=F.policy, now=NOW)

    def test_fixture_opt_in_still_rejects(self):
        # The fixture registry's lists are signed by development keys, which
        # never count toward freshness: stale, so it would not pass either.
        c = ctx(raw=True)
        r = c.check_chain(DEV["D1r"].encode(), fx.RACE_LATE)
        self.assertFalse(r.accepted)
        self.assertFalse(r.fixture_would_accept)
        self.assertEqual(r.reasons, (trust.R_DEV_KEY,))
        self.assertEqual(r.verdict, trust.VERDICT_REJECTED)
        self.assertEqual(r.freshness["held"], [])
        self.assertEqual(r.freshness["held_not_counted"], [1, 2])
        self.assertEqual({n.split(": ", 1)[1] for n in r.development_keys},
                         {"test root A", "test batch B2", "test device 1"})
        # Fresh (minimum 0, no list): reported as a fixture, still rejected.
        fresh = trust.TrustContext(
            trust.MODE_COMPETITION, policy=trust.Policy(
                "unit", "1", (F.root_a_pin,),
                revocation_min_sequence=((fx.MFR, 0),)),
            extra_batches=(F.b2,), now=NOW, development_fixture=True)
        r = fresh.check_chain(DEV["D1r"].encode(), fx.RACE_LATE)
        self.assertFalse(r.accepted)
        self.assertTrue(r.fixture_would_accept)
        self.assertEqual(r.verdict, trust.VERDICT_FIXTURE)
        rec = fresh.receipt(chain=r)
        self.assertTrue(rec["development_fixture"])
        self.assertTrue(rec["chain"]["fixture_would_accept"])
        self.assertFalse(rec["eligible"])
        self.assertIn(trust.E_CHAIN, rec["ineligible_reasons"])
        self.assertIn(trust.E_DEVELOPMENT, rec["ineligible_reasons"])
        bad = c.check_chain(DEV["D1"].encode(), fx.RACE_LATE)
        self.assertFalse(bad.fixture_would_accept)
        self.assertEqual(set(bad.reasons),
                         {trust.R_REVOKED_BATCH, trust.R_DEV_KEY})
        # A production-like chain under the opt-in is still never eligible.
        opt = Prod.ctx(fixture=True)
        good = opt.check_chain(Prod.cert.encode(), fx.RACE_EARLY)
        self.assertTrue(good.accepted)
        self.assertIn(trust.E_DEVELOPMENT, opt.eligibility(good))
    def test_each_chain_position(self):
        """A development key at the batch or the device (the root cannot
        be pinned at all) rejects; a chain with none is accepted."""
        dev_batch = batch_cert(F.B2, Prod.ROOT, 3, mfr=OTHER_MFR)
        under_dev_batch = device_cert(Prod.DEVICE, F.B2, 4, (2026, 1, 1),
                                         mfr=OTHER_MFR)
        dev_device = device_cert("test device 1", Prod.BATCH, 3,
                                    (2026, 1, 1), mfr=OTHER_MFR)
        ex = gen.example_key("device")
        ex_device = pv.Certificate(
            assurance=0, issuer_key_id=pv.key_id(public(Prod.BATCH)),
            manufacturer_id=OTHER_MFR, model=1, hw_revision=0, profiles=3,
            serial=5, issue_date=9500, equipment_type=1,
            public_key=pv.compressed_of(ex)).signed_by(scalar(Prod.BATCH))
        cases = (("batch", [dev_batch], under_dev_batch),
                 ("device", [Prod.batch], dev_device),
                 ("example device", [Prod.batch], ex_device))
        for where, batches, cert in cases:
            r = bare_ctx([Prod.pin], batches, fixture=False).check_chain(
                cert.encode(), fx.RACE_EARLY)
            self.assertEqual(r.reasons, (trust.R_DEV_KEY,), where)
            self.assertFalse(r.fixture_would_accept, where)
            raw = trust.TrustContext(
                trust.MODE_COMPETITION, policy=trust.Policy(
                    "unit", "1", (Prod.pin,),
                    revocation_min_sequence=((OTHER_MFR, 0),)),
                extra_batches=batches, now=NOW,
                development_fixture=True).check_chain(
                    cert.encode(), fx.RACE_EARLY)
            self.assertFalse(raw.accepted, where)
            self.assertTrue(raw.fixture_would_accept, where)
        with self.assertRaises(trust.TrustConfigError):   # root position
            bare_ctx([pin(F.ROOT_A, mfr=OTHER_MFR)], [], fixture=False)
        clean = Prod.ctx().check_chain(Prod.cert.encode(), fx.RACE_EARLY)
        self.assertTrue(clean.accepted, clean.reasons)
        self.assertEqual(clean.verdict, trust.VERDICT_VALID)


# ── Eligibility and receipts ───────────────────────────────────────────────


class TestEligibility(unittest.TestCase):
    def test_production_like_chain_is_eligible(self):
        c = Prod.ctx()
        chain = c.check_chain(Prod.cert.encode(), fx.RACE_EARLY)
        self.assertEqual(c.eligibility(chain), [])
        rec = c.receipt(chain=chain)
        self.assertTrue(rec["eligible"])

    def test_unguarded_calls_never_say_eligible(self):
        """H1: eligibility()/receipt() called on a rejected chain or an
        invalid statement, with no accepted-guard by the caller."""
        fixture = ctx(raw=True)
        cases = [(fixture, fixture.check_chain(DEV["D1r"].encode(),
                                               fx.RACE_LATE), None),
                 (fixture, fixture.check_chain(DEV["DD1"].encode(),
                                               fx.RACE_EARLY), None),
                 (fixture, fixture.check_chain(DEV["D2"].encode(),
                                               fx.RACE_LATE), None),
                 (fixture, fixture.check_chain(DEV["D3b"].encode(),
                                               fx.RACE_AFTER_A), None)]
        prod = Prod.ctx()
        revoked = Prod.ctx(lists=[Prod.list1, revocation_list(
            Prod.ROOT, 2, 0, [fx.entry(1, 0, pv.key_fingerprint(
                Prod.cert.public_key))], mfr=OTHER_MFR)])
        cases.append((revoked, revoked.check_chain(Prod.cert.encode(),
                                                   fx.RACE_EARLY), None))
        good = prod.check_chain(Prod.cert.encode(), fx.RACE_EARLY)
        bad_st = trust.check_statement(Prod.cert, SERVING, 0, plain(),
                                       nonce=NONCE)
        self.assertFalse(bad_st.valid)
        cases.append((prod, good, bad_st))
        for c, chain, st in cases:
            elig = c.eligibility(chain, st)
            self.assertTrue(elig)
            self.assertTrue(trust.E_CHAIN in elig or trust.E_STATEMENT in elig,
                            elig)
            self.assertFalse(c.receipt(chain=chain, statement=st)["eligible"])
        self.assertTrue(prod.eligibility(None))

    def test_policy_values(self):
        c = Prod.ctx(min_assurance=1, classes=(pv.CLASS_POWER_METER,),
                     firmware_blocklist=(gen.FIRMWARE.encode(),))
        chain = c.check_chain(Prod.cert.encode(), fx.RACE_EARLY)
        self.assertTrue(chain.accepted)
        m = manifest()
        sig = pv.sign(scalar(Prod.DEVICE),
                      pv.tbs_plain(Prod.cert.hash(), SERVING, NONCE, m))
        st = trust.check_statement(Prod.cert, SERVING, 0,
                                   pv.PlainStatement(m, sig).encode(),
                                   nonce=NONCE)
        self.assertTrue(st.valid)
        self.assertEqual(set(c.eligibility(chain, st)),
                         {trust.E_ASSURANCE, trust.E_CLASS, trust.E_FIRMWARE})
        self.assertEqual(Prod.ctx().eligibility(chain, st), [])

    def test_receipt_carries_policy_digest_and_clock(self):
        c = Prod.ctx()
        rec = c.receipt(chain=c.check_chain(Prod.cert.encode(),
                                            fx.RACE_EARLY))
        canonical = json.dumps(c.policy.to_obj(), sort_keys=True,
                               separators=(",", ":")).encode()
        self.assertEqual(rec["policy"]["digest"],
                         p256.sha256(canonical).hex())
        self.assertEqual(rec["verifier_clock"], NOW)
        other = Prod.ctx(min_assurance=1).receipt()
        self.assertNotEqual(other["policy"]["digest"],
                            rec["policy"]["digest"])

    def test_policy_file_rules(self):
        base = Prod.policy().to_obj()

        def load(**changes):
            obj = json.loads(json.dumps(base))
            obj.update(changes)
            return trust.Policy.from_obj(obj)

        self.assertEqual(load(), Prod.policy())
        bad = [{"revocation_min_sequence": {"065520": 1}},
               {"revocation_min_sequence": {"+65520": 1}},
               {"revocation_min_sequence": {"٣": 1}},
               {"revocation_min_sequence": {"65520": -1}},
               {"revocation_min_sequence": {"65520": True}},
               {"vouch_rules": {"5": "accept"}},
               {"vouch_rules": {"0": "maybe"}},
               {"min_assurance": True},
               {"accept_negative": True},
               {"withdrawals": [{"list": "00" * 32, "kind": 1,
                                 "identifier": "00" * 32, "reason": " "}]},
               {"withdrawals": [{"list": "00" * 32, "kind": 4,
                                 "identifier": "00" * 32, "reason": "x"}]}]
        for change in bad:
            with self.assertRaises(trust.TrustConfigError, msg=change):
                load(**change)
        root = dict(base["roots"][0])
        root["not_after"] = root["not_before"]
        with self.assertRaises(trust.TrustConfigError):
            load(roots=[root])
        with self.assertRaises(trust.TrustConfigError):
            obj = json.loads(json.dumps(base))
            obj["roots"][0]["key"] = obj["roots"][0]["key"].upper()
            trust.Policy.from_obj(obj)

    def test_competition_refuses_a_stale_report_policy(self):
        with self.assertRaises(trust.TrustConfigError):
            Prod.ctx(stale_revocations="report")
        trust.TrustContext(trust.MODE_DEMO, now=NOW, policy=Prod.policy(
            stale_revocations="report"))

    def test_stale_data_is_ineligible_not_rejected(self):
        stale = Prod.ctx(revocation_min_sequence=((OTHER_MFR, 2),))
        r = stale.check_chain(Prod.cert.encode(), fx.RACE_EARLY)
        self.assertTrue(r.accepted)
        self.assertEqual(r.freshness["gaps"], [2])
        self.assertIn(trust.E_STALE, stale.eligibility(r))
        none = Prod.ctx(revocation_min_sequence=())
        self.assertIn(trust.E_STALE, none.eligibility(
            none.check_chain(Prod.cert.encode(), fx.RACE_EARLY)))
        zero = Prod.ctx(lists=[], revocation_min_sequence=((OTHER_MFR, 0),))
        r = zero.check_chain(Prod.cert.encode(), fx.RACE_EARLY)
        self.assertTrue(r.freshness["fresh"])
        self.assertEqual(zero.eligibility(r), [])
        self.assertEqual(r.verdict, trust.VERDICT_VALID)
        # Minimum 0 with a list held: stale, with the reason.
        held = Prod.ctx(revocation_min_sequence=((OTHER_MFR, 0),))
        r = held.check_chain(Prod.cert.encode(), fx.RACE_EARLY)
        self.assertFalse(r.freshness["fresh"])
        self.assertIn("minimum 0", r.freshness["why"])
        self.assertTrue(r.accepted)
        self.assertEqual(r.verdict, trust.VERDICT_VALID_STALE)
        self.assertIn(trust.E_STALE, held.eligibility(r))

    def test_revocation_set_must_match_the_context(self):
        rs = trust.RevocationSet(F.policy.roots, trust.MODE_DEMO)
        with self.assertRaises(trust.TrustConfigError):
            trust.TrustContext(trust.MODE_COMPETITION, policy=F.policy,
                               revocations=rs, now=NOW,
                               development_fixture=True)
        rs = trust.RevocationSet((F.root_a_pin,), trust.MODE_COMPETITION)
        with self.assertRaises(trust.TrustConfigError):
            trust.TrustContext(trust.MODE_COMPETITION, policy=F.policy,
                               revocations=rs, now=NOW,
                               development_fixture=True)
        rs = trust.RevocationSet(F.policy.roots, trust.MODE_COMPETITION)
        trust.TrustContext(trust.MODE_COMPETITION, policy=F.policy,
                           revocations=rs, now=NOW,
                           development_fixture=True)


# ── Assurance bound ────────────────────────────────────────────────────────


class TestAssuranceBound(unittest.TestCase):
    def test_device_level_never_above_its_batch_maximum(self):
        for bmax in range(pv.ASSURANCE_MAX + 1):
            batch = batch_cert("unit level batch", F.ROOT_A, 8,
                                  assurance=bmax)
            c = bare_ctx([F.root_a_pin], [batch])
            for level in range(pv.ASSURANCE_MAX + 1):
                cert = device_cert("test device 1", "unit level batch", 1,
                                      (2026, 1, 1), assurance=level)
                r = c.check_chain(cert.encode(), fx.RACE_EARLY)
                self.assertEqual(r.accepted, level <= bmax, (bmax, level))
                if level > bmax:
                    self.assertEqual(r.reasons, (trust.R_ASSURANCE,))


# ── Subtype confusion ──────────────────────────────────────────────────────


class TestSubtypeConfusion(unittest.TestCase):
    def test_each_object_verifies_only_as_its_own_subtype(self):
        m = manifest()
        objs = {pv.STATEMENT_PLAIN: plain(m=m), pv.STATEMENT_OPEN: opening(
            m=m), pv.STATEMENT_CLOSE: closing(m=m)}
        sigs = {k: v[-64:] for k, v in objs.items()}
        shells = {pv.STATEMENT_PLAIN: lambda s: pv.PlainStatement(m, s),
                  pv.STATEMENT_OPEN: lambda s: pv.OpeningStatement(
                      m, EPH, 0, 3, s),
                  pv.STATEMENT_CLOSE: lambda s: pv.CloseStatement(m, tail(),
                                                                  s)}
        for want, obj in objs.items():
            self.assertTrue(check(want, obj).valid, want)
            for other, sig in sigs.items():
                if other == want:
                    continue
                forged = shells[want](sig).encode()
                self.assertFalse(check(want, forged).valid, (want, other))

    def test_subtype_and_op_bytes_are_rebuilt_not_read(self):
        m = manifest()
        tbs = pv.tbs_plain(DEV["D1r"].hash(), SERVING, NONCE, m)
        for off, value in ((68, pv.STATEMENT_OPEN), (68, pv.STATEMENT_CLOSE),
                           (69, pv.OP_OPEN_SESSION), (69, pv.OP_SESSION_CTL)):
            forged_tbs = bytearray(tbs)
            forged_tbs[off] = value
            sig = pv.sign(DEVICE_1, bytes(forged_tbs))
            self.assertFalse(check(pv.STATEMENT_PLAIN,
                                   pv.PlainStatement(m, sig).encode()).valid)

    def test_reserved_and_unknown_subtypes(self):
        for subtype in (pv.STATEMENT_RESERVED, 4, 0xFF, None, "0", True):
            r = trust.check_statement(DEV["D1r"], SERVING, subtype, plain(),
                                      nonce=NONCE)
            self.assertFalse(r.valid)
            self.assertEqual(r.reasons, (trust.R_SUBTYPE,))

    def test_class_must_equal_equipment_type(self):
        meter = device_cert("test device 1", F.B2, 1, (2026, 1, 1),
                               equipment=pv.CLASS_POWER_METER)
        r = check(pv.STATEMENT_PLAIN, plain(cert=meter), cert=meter)
        self.assertEqual(r.reasons, (trust.R_CLASS,))


# ── Reserved values (12.1.13) ──────────────────────────────────────────────


class TestReservedValues(unittest.TestCase):
    def test_reserved_device_certificate_values_validly_signed(self):
        base = DEV["D1r"].tbs()
        b2 = scalar(F.B2)
        cases = {"version 2": (0, 2), "version 0": (0, 0),
                 "assurance 4": (1, 4), "assurance 255": (1, 255),
                 "profile bit 3": (15, 0b1011), "profile bit 7": (15, 0x81),
                 "empty profile set": (15, 0), "equipment 0": (22, 0),
                 "equipment 4 (scale)": (22, 4), "equipment 5": (22, 5)}
        good = ctx().check_chain(raw_cert(base, b2), fx.RACE_LATE)
        self.assertTrue(good.accepted)
        for name, (off, value) in cases.items():
            tbs = bytearray(base)
            tbs[off] = value
            r = ctx().check_chain(raw_cert(bytes(tbs), b2), fx.RACE_LATE)
            self.assertFalse(r.accepted, name)
            self.assertEqual(r.reasons, (trust.R_MALFORMED,), name)

    def test_reserved_batch_values_never_load(self):
        root = scalar(F.ROOT_A)
        for name, (off, value) in {"hw revision": (14, 1),
                                   "equipment 5": (22, 5),
                                   "profile bit 4": (15, 0b10011),
                                   "empty profile set": (15, 0),
                                   "version 2": (0, 2),
                                   "assurance 4": (1, 4)}.items():
            tbs = bytearray(F.b2.tbs())
            tbs[off] = value
            data = raw_cert(bytes(tbs), root, "label_batch")
            with self.assertRaises(pv.MalformedError, msg=name):
                pv.Certificate.decode(data, batch=True)
            with tempfile.TemporaryDirectory() as tmp:
                doc = F.fixture_registry()
                doc["batches"].append({"cert": data.hex()})
                path = Path(tmp) / "00255-radiant-development.json"
                path.write_text(json.dumps(doc), encoding="utf-8")
                with self.assertRaises(trust.TrustConfigError, msg=name):
                    trust.Registry.load(tmp)
                errors = trust.check_registry(tmp)
                self.assertTrue(errors and all(
                    e.startswith("[%s]" % trust.RULE_PARSE) for e in errors),
                    (name, errors))

    def test_reserved_statement_values_validly_signed(self):
        good = manifest().encode()
        for name, (off, value) in {"vouch bit 5": (1, 0x20),
                                   "vouch bit 7": (1, 0x80),
                                   "class 4": (0, 4), "class 0": (0, 0),
                                   "source bits 7..6": (2, 0x41),
                                   "class tail": (50, 1)}.items():
            m = bytearray(good)
            m[off] = value
            tbs = pv.tbs_plain(DEV["D1r"].hash(), SERVING, NONCE,
                               manifest())[:70] + NONCE + bytes(m)
            sig = pv.sign(DEVICE_1, tbs)
            r = check(pv.STATEMENT_PLAIN, bytes(m) + sig)
            self.assertFalse(r.valid, name)
            self.assertEqual(r.reasons, (trust.R_MALFORMED,), name)
        t = bytearray(tail().encode())
        t[8] = 0x20
        r = check(pv.STATEMENT_CLOSE, manifest().encode() + bytes(t)
                  + bytes(64))
        self.assertEqual(r.reasons, (trust.R_MALFORMED,))

    def test_reserved_revocation_values(self):
        root = scalar(F.ROOT_A)
        body = bytearray(F.list1.encode()[:-64])
        body[0] = 2
        data = bytes(body) + sign_raw(root, "label_revoke", bytes(body))
        c = ctx(apply=())
        out = c.revocations.apply(data, NOW)
        self.assertEqual((out.status, out.reasons),
                         ("ignored", (trust.R_UNSUPPORTED,)))
        self.assertEqual(c.revocations.snapshot(), frozenset())
        for kind in (pv.REVOKE_BATCH_KEY_ID, pv.REVOKE_ROOT_KEY_ID):
            good_entry = fx.entry(pv.REVOKE_FINGERPRINT, 0, pv.key_fingerprint(
                DEV["D1r"].public_key)).encode()
            bad_entry = bytes([kind]) + bytes(4) + bytes(8) + b"\x01" + \
                bytes(23)
            header = bytearray(F.list1.header())
            header[19:21] = (2).to_bytes(2, "little")
            body = bytes(header) + good_entry + bad_entry
            data = body + sign_raw(root, "label_revoke", body)
            c = ctx(apply=(F.list1, F.list2))
            out = c.apply_revocations([data])[0]
            self.assertEqual(out.status, "rejected", kind)
            self.assertIn("signature valid", out.reported[0])
            self.assertNotIn(pv.key_fingerprint(DEV["D1r"].public_key),
                             {i for _m, _k, i, _e in
                              c.revocations.snapshot()})
            # Competition: the unapplied list fails the run.
            r = c.check_chain(DEV["D1r"].encode(), fx.RACE_EARLY)
            self.assertEqual(r.reasons, (trust.R_LIST_UNAPPLIED,))


# ── Root rollover ──────────────────────────────────────────────────────────


class TestRollover(unittest.TestCase):
    def test_handover_verifies_under_the_rollover_label_only(self):
        c = ctx()
        r = c.check_rollover(F.rollover.encode())
        self.assertTrue(r.accepted, r.reasons)
        body = F.rollover.fields_bytes()
        for name in ALL_LABELS:
            if name == "label_rollover":
                continue
            data = body + sign_raw(scalar(F.ROOT_A), name, body)
            r = c.check_rollover(data)
            self.assertFalse(r.accepted, name)
            self.assertEqual(r.reasons, (trust.R_SIGNATURE,), name)

    def test_development_keys_and_self_handover(self):
        raw = ctx(raw=True).check_rollover(F.rollover.encode())
        self.assertFalse(raw.accepted)
        self.assertTrue(raw.fixture_would_accept)
        self.assertEqual(raw.reasons, (trust.R_DEV_KEY,))
        to_demo = pv.Rollover(OTHER_MFR, Prod.pin.key_id, trust.DEMO_ROOT_KEY,
                              1, 2).signed_by(scalar(Prod.ROOT)).encode()
        fixture = trust.TrustContext(
            trust.MODE_COMPETITION, policy=Prod.policy(), now=NOW,
            development_fixture=True).check_rollover(to_demo)
        self.assertEqual(fixture.reasons, (trust.R_DEMO_ROOT,))
        self.assertFalse(fixture.fixture_would_accept)
        to_dev = pv.Rollover(OTHER_MFR, Prod.pin.key_id, public(F.ROOT_S),
                             1, 2).signed_by(scalar(Prod.ROOT)).encode()
        to_prod = pv.Rollover(OTHER_MFR, Prod.pin.key_id,
                              public("unit prod root 2"), 1, 2).signed_by(
                                  scalar(Prod.ROOT)).encode()
        self.assertEqual(Prod.ctx().check_rollover(to_dev).reasons,
                         (trust.R_DEV_KEY,))
        self.assertTrue(Prod.ctx().check_rollover(to_prod).accepted)
        to_self = pv.Rollover(OTHER_MFR, Prod.pin.key_id, Prod.pin.key,
                              1, 2).signed_by(scalar(Prod.ROOT)).encode()
        self.assertEqual(Prod.ctx().check_rollover(to_self).reasons,
                         (trust.R_ROLLOVER_SELF,))

    def test_outgoing_root_pinned_for_that_manufacturer(self):
        data = F.rollover.encode()
        for pins in ((F.root_s_pin,),
                     (pv._replace(F.root_a_pin, pinned=False),),
                     (pin(F.ROOT_A, mfr=OTHER_MFR),)):
            r = ctx(pol=policy(roots=pins)).check_rollover(data)
            self.assertEqual(r.reasons, (trust.R_OUTGOING,))

    def test_outgoing_root_valid_on_the_verifier_clock(self):
        c = ctx()
        for now, ok in ((fx.ROOT_A_NOT_BEFORE - 1, False),
                        (fx.ROOT_A_NOT_BEFORE, True),
                        (fx.ROOT_A_NOT_AFTER, True),
                        (fx.ROOT_A_NOT_AFTER + 1, False)):
            r = c.check_rollover(F.rollover.encode(), now)
            self.assertEqual(r.accepted, ok, now)
            if not ok:
                self.assertEqual(r.reasons, (trust.R_OUTGOING_VALIDITY,))

    def test_demo_root_handover(self):
        ro = pv.Rollover(fx.MFR, trust.DEMO_ROOT_KEY_ID,
                         public("unit successor"), 1, 2).signed_by(
                             scalar(F.DEMO_ROOT)).encode()
        comp = ctx(pol=policy(roots=(F.root_a_pin, F.demo_root_pin)))
        self.assertEqual(comp.check_rollover(ro).reasons,
                         (trust.R_DEMO_ROOT,))
        demo = ctx(mode=trust.MODE_DEMO, pol=None)
        self.assertTrue(demo.check_rollover(ro).accepted)

    def test_malformed_handover(self):
        body = bytearray(F.rollover.fields_bytes())
        bad_point = bytes(body[:10]) + b"\x04" + bytes(body[11:])
        later = bytes(body[:43]) + body[47:51] + body[43:47]  # nb > na
        for raw in (bad_point, later):
            data = raw + sign_raw(scalar(F.ROOT_A), "label_rollover", raw)
            self.assertEqual(ctx().check_rollover(data).reasons,
                             (trust.R_MALFORMED,))

    def test_successor_trusted_only_once_pinned(self):
        cert = DEV["D5"].encode()
        only_a = ctx(pol=policy(roots=(F.root_a_pin,)))
        self.assertEqual(only_a.check_chain(cert, fx.RACE_AFTER_A).reasons,
                         (trust.R_ROOT_UNKNOWN,))
        both = ctx()
        self.assertTrue(both.check_chain(cert, fx.RACE_AFTER_A).accepted)
        overlap = fx.unix(2026, 12, 15)
        self.assertTrue(both.check_chain(cert, overlap).accepted)
        self.assertTrue(both.check_chain(DEV["D3b"].encode(),
                                         overlap).accepted)


# ── Revocation ─────────────────────────────────────────────────────────────


class TestRevocation(unittest.TestCase):
    def verdicts(self, c, names=tuple(EXPECTED), races=RACES):
        return {n: tuple(c.check_chain(DEV[n].encode(), t).reasons
                         for t in races) for n in names}

    def test_kind_1_device_key_fingerprint(self):
        c = ctx()
        for name in ("D2", "D2r"):
            self.assertTrue(c.check_chain(DEV[name].encode(),
                                          fx.EFFECTIVE_KEY - 1).accepted)
            r = c.check_chain(DEV[name].encode(), fx.EFFECTIVE_KEY)
            self.assertIn(trust.R_REVOKED_KEY, r.reasons, name)
        self.assertTrue(c.check_chain(DEV["D3b"].encode(),
                                      fx.EFFECTIVE_KEY).accepted)

    def test_kind_2_certificate_hash_only_that_certificate(self):
        c = ctx()
        r = c.check_chain(DEV["D3a"].encode(), fx.EFFECTIVE_CERT)
        self.assertEqual(r.reasons, (trust.R_REVOKED_CERT,))
        self.assertTrue(c.check_chain(DEV["D3b"].encode(),
                                      fx.EFFECTIVE_CERT).accepted)
        self.assertEqual(DEV["D3a"].public_key, DEV["D3b"].public_key)

    def test_kind_2_batch_hash_superseded_permissive_batch(self):
        """A superseded, more permissive batch certificate (assurance
        maximum 2) is revoked by its batch_hash; the replacement batch
        certificate for the same key (maximum 0) is unaffected."""
        old = F.b2                                   # assurance maximum 2
        new = batch_cert(F.B2, F.ROOT_A, 22, assurance=0,
                            issue=(2026, 6, 1))
        lst = revocation_list(F.ROOT_A, 1, 0, [
            fx.entry(pv.REVOKE_CERT_HASH, fx.EFFECTIVE_CERT, old.hash())])
        c = bare_ctx([F.root_a_pin], [old, new])
        c.apply_revocations([lst.encode()])
        high = device_cert("test device 1", F.B2, 1, (2026, 1, 1),
                              assurance=2)
        low = device_cert("test device 1", F.B2, 1, (2026, 1, 1),
                             assurance=0)
        self.assertTrue(c.check_chain(high.encode(),
                                      fx.EFFECTIVE_CERT - 1).accepted)
        r = c.check_chain(high.encode(), fx.EFFECTIVE_CERT)
        self.assertFalse(r.accepted)
        self.assertIn(trust.R_REVOKED_BATCH_CERT, r.reasons)
        ok = c.check_chain(low.encode(), fx.EFFECTIVE_CERT)
        self.assertTrue(ok.accepted, ok.reasons)
        self.assertEqual(ok.batch.hash(), new.hash())
        only_old = bare_ctx([F.root_a_pin], [old])
        only_old.apply_revocations([lst.encode()])
        self.assertIn(trust.R_REVOKED_BATCH_CERT, only_old.check_chain(
            low.encode(), fx.EFFECTIVE_CERT).reasons)

    def test_kind_3_batch_key_id(self):
        c = ctx()
        t = fx.EFFECTIVE_BATCH
        for name in ("D1", "D4"):
            self.assertTrue(c.check_chain(DEV[name].encode(), t - 1).accepted)
            self.assertEqual(c.check_chain(DEV[name].encode(), t).reasons,
                             (trust.R_REVOKED_BATCH,), name)
        only_b1r = ctx(reg=trust.Registry(()), extra_batches=(F.b1r,))
        self.assertTrue(only_b1r.check_chain(DEV["D1"].encode(),
                                             t - 1).accepted)
        self.assertEqual(only_b1r.check_chain(DEV["D1"].encode(), t).reasons,
                         (trust.R_REVOKED_BATCH,))

    def test_kind_4_root_key_id_reported_never_applied(self):
        c = ctx()
        r = c.check_chain(DEV["D1r"].encode(), fx.RACE_LATE)
        self.assertTrue(r.accepted)
        self.assertTrue(any("kind 4" in m for m in r.reported))
        self.assertFalse(any(k == pv.REVOKE_ROOT_KEY_ID
                             for _m, k, _i, _e in c.revocations.snapshot()))

    def test_identifiers_never_cross_kinds(self):
        """A fingerprint under kind 2, a cert hash under kind 1, a batch hash
        under kind 1 and a device key id under kind 3 revoke nothing."""
        d = DEV["D3b"]
        lst = revocation_list(F.ROOT_A, 3, 0, [
            fx.entry(pv.REVOKE_CERT_HASH, 0, pv.key_fingerprint(d.public_key)),
            fx.entry(pv.REVOKE_FINGERPRINT, 0, d.hash()),
            fx.entry(pv.REVOKE_FINGERPRINT, 0, F.b2.hash()),
            fx.entry(pv.REVOKE_BATCH_KEY_ID, 0, pv.key_id(d.public_key))])
        c = ctx(apply=(F.list1, F.list2, lst))
        self.assertEqual(len(c.revocations.lists), 3)
        self.assertTrue(c.check_chain(d.encode(), fx.RACE_LATE).accepted)

    def test_unknown_kind_skipped_and_the_rest_applied(self):
        out = ctx(apply=()).revocations.apply(F.list1.encode(), NOW)
        self.assertEqual(out.status, "applied")
        self.assertTrue(any("kind 9" in m for m in out.reported))
        self.assertEqual(len(out.applied.entries), 3)

    def test_order_independence(self):
        ignored = revocation_list("unit never pinned", 5, 0, [
            fx.entry(1, 0, pv.key_fingerprint(DEV["D3b"].public_key))])
        lists = [F.list1.encode(), F.list2.encode(), F.list1.encode(),
                 ignored.encode()]
        reference = None
        for order in sorted(set(itertools.permutations(lists))):
            for now in (fx.ROOT_A_NOT_BEFORE, NOW,
                        fx.ROOT_A_NOT_AFTER + 10**6):
                c = ctx(apply=order, now=now)
                got = (c.revocations.snapshot(), self.verdicts(
                    c, ("D1", "D2", "D3a", "D3b", "D6"), (fx.RACE_LATE,)))
                if reference is None:
                    reference = got
                self.assertEqual(got, reference)
        self.assertEqual(len(reference[0]), 4)

    def test_malleated_signature_is_the_same_list(self):
        data = F.list1.encode()
        r = int.from_bytes(data[-64:-32], "big")
        s = int.from_bytes(data[-32:], "big")
        twin = data[:-32] + (p256.N - s).to_bytes(32, "big")
        self.assertNotEqual(twin, data)
        lst = pv.RevocationList.decode(twin)
        self.assertTrue(lst.verify(public(F.ROOT_A)))
        self.assertTrue(r)
        c = ctx(apply=())
        first = c.revocations.apply(data, NOW)
        second = c.revocations.apply(twin, NOW + 5)
        self.assertEqual(second.status, "already-applied")
        self.assertEqual(first.list_hash, second.list_hash)
        self.assertEqual(first.list_hash, trust.list_identity(F.list1))
        self.assertEqual(len(c.revocations.lists), 1)

    def test_accumulate_only(self):
        c = ctx(apply=(F.list1,))
        before = c.revocations.snapshot()
        c.revocations.apply(F.list2.encode(), NOW)
        after = c.revocations.snapshot()
        self.assertTrue(before < after)
        self.assertIn(trust.R_REVOKED_KEY, c.check_chain(
            DEV["D2"].encode(), fx.RACE_LATE).reasons)
        again = c.revocations.apply(F.list1.encode(), NOW + 99)
        self.assertEqual(again.status, "already-applied")
        self.assertEqual(again.applied.first_applied, NOW)
        self.assertEqual(c.revocations.snapshot(), after)
        self.assertFalse(hasattr(c.revocations, "remove"))

    def test_revocations_never_lapse(self):
        late = fx.ROOT_A_NOT_AFTER + 10**6
        out = ctx(apply=()).revocations.apply(F.list1.encode(), late)
        self.assertEqual(out.status, "applied")
        unpinned = policy(roots=(pv._replace(F.root_a_pin, pinned=False),
                                 F.root_s_pin))
        c = ctx(pol=unpinned)
        self.assertEqual(len(c.revocations.lists), 2)
        self.assertIn(trust.R_ROOT_UNPINNED, c.check_chain(
            DEV["D3b"].encode(), fx.RACE_EARLY).reasons)

    def test_unpinned_signer_still_revokes_a_live_chain(self):
        """Root A unpinned, S pinned: A's list naming D5 (under S) still
        rejects D5's live chain, though it counts toward no freshness."""
        lst = revocation_list(F.ROOT_A, 3, 0, [
            fx.entry(1, fx.ROOT_S_NOT_BEFORE, pv.key_fingerprint(
                DEV["D5"].public_key))])
        pol = policy(roots=(pv._replace(F.root_a_pin, pinned=False),
                            F.root_s_pin))
        c = ctx(pol=pol, apply=(lst,))
        self.assertTrue(c.revocations.lists)
        r = c.check_chain(DEV["D5"].encode(), fx.RACE_AFTER_A)
        self.assertEqual(r.reasons, (trust.R_REVOKED_KEY,))
        self.assertEqual(r.freshness["held"], [])
        self.assertEqual(r.freshness["held_not_counted"], [3])
        ok = ctx(pol=pol, apply=()).check_chain(DEV["D5"].encode(),
                                                fx.RACE_AFTER_A)
        self.assertTrue(ok.accepted, ok.reasons)

    def test_signer_rules(self):
        lst = F.list1.encode()
        early = ctx(apply=()).revocations.apply(lst,
                                                fx.ROOT_A_NOT_BEFORE - 1)
        self.assertEqual(early.reasons, (trust.R_SIGNER_NOT_BEGUN,))
        never = ctx(pol=policy(roots=(F.root_s_pin,)), apply=())
        self.assertEqual(never.revocations.apply(lst, NOW).reasons,
                         (trust.R_SIGNER,))
        other = ctx(pol=policy(roots=(pin(F.ROOT_A, mfr=OTHER_MFR),)),
                    apply=())
        self.assertEqual(other.revocations.apply(lst, NOW).reasons,
                         (trust.R_SIGNER,))

    def test_scoped_per_manufacturer(self):
        foreign = revocation_list("unit foreign root", 1, 0, [
            fx.entry(1, 0, pv.key_fingerprint(DEV["D3b"].public_key)),
            fx.entry(2, 0, DEV["D1r"].hash()),
            fx.entry(3, 0, pv.key_id(public(F.B2)))], mfr=OTHER_MFR)
        pins = F.policy.roots + (pin("unit foreign root", mfr=OTHER_MFR),)
        c = ctx(pol=policy(roots=pins), apply=(F.list1, F.list2, foreign))
        self.assertEqual(len(c.revocations.lists), 3)
        for name in ("D3b", "D1r"):
            self.assertTrue(c.check_chain(DEV[name].encode(),
                                          fx.RACE_LATE).accepted, name)

    def test_sequence_never_blocks(self):
        high = revocation_list(F.ROOT_A, 0xFFFFFFFF, 0, [])
        c = ctx(apply=(high, F.list1, F.list2))
        self.assertEqual(len(c.revocations.lists), 3)
        self.assertIn(trust.R_REVOKED_KEY, c.check_chain(
            DEV["D2"].encode(), fx.RACE_LATE).reasons)

    def test_demo_root_lists_ignored_in_competition(self):
        demo_list = revocation_list(F.DEMO_ROOT, 1, 0, [
            fx.entry(1, 0, pv.key_fingerprint(DEV["DD1"].public_key))])
        comp = ctx(pol=policy(roots=F.policy.roots + (F.demo_root_pin,)),
                   apply=())
        self.assertEqual(comp.revocations.apply(demo_list.encode(),
                                                NOW).reasons,
                         (trust.R_DEMO_ROOT,))
        demo = trust.TrustContext(trust.MODE_DEMO, registry=registry(),
                                  now=NOW)
        self.assertTrue(demo.revocations.apply(demo_list.encode(),
                                               NOW).accepted)
        self.assertEqual(demo.check_chain(DEV["DD1"].encode(),
                                          fx.RACE_EARLY).reasons,
                         (trust.R_REVOKED_KEY,))

    def test_withdrawal_names_its_list_and_lifts_only_that_entry(self):
        ident = pv.key_fingerprint(DEV["D2"].public_key)
        w = trust.Withdrawal(trust.list_identity(F.list1), 1, ident,
                             "misissued revocation")
        c = ctx(pol=policy(withdrawals=(w,)))
        r = c.check_chain(DEV["D2"].encode(), fx.RACE_MID)
        self.assertTrue(r.accepted, r.reasons)
        self.assertEqual(r.withdrawals_relied_on, (w,))
        early = c.check_chain(DEV["D2"].encode(), fx.RACE_EARLY)
        self.assertEqual(early.withdrawals_relied_on, ())
        self.assertEqual(c.check_chain(DEV["D2"].encode(),
                                       fx.RACE_LATE).reasons,
                         (trust.R_REVOKED_BATCH,))
        # The same identifier in a later list still applies.
        list3 = revocation_list(F.ROOT_A, 3, 0, [
            fx.entry(1, fx.EFFECTIVE_KEY, ident)])
        c3 = ctx(pol=policy(withdrawals=(w,)),
                 apply=(F.list1, F.list2, list3))
        self.assertEqual(c3.check_chain(DEV["D2"].encode(),
                                        fx.RACE_MID).reasons,
                         (trust.R_REVOKED_KEY,))
        # A withdrawal naming another list lifts nothing.
        w_other = trust.Withdrawal(trust.list_identity(F.list2), 1, ident, "x")
        self.assertIn(trust.R_REVOKED_KEY, ctx(pol=policy(
            withdrawals=(w_other,))).check_chain(DEV["D2"].encode(),
                                                 fx.RACE_MID).reasons)

    def test_freshness_needs_every_sequence_from_current_pins(self):
        root = Prod.ROOT
        l2 = revocation_list(root, 2, 0, [], mfr=OTHER_MFR)
        l3 = revocation_list(root, 3, 0, [], mfr=OTHER_MFR)
        mins = lambda n: ((OTHER_MFR, n),)        # noqa: E731
        c = Prod.ctx(lists=[Prod.list1, l2], revocation_min_sequence=mins(2))
        r = c.check_chain(Prod.cert.encode(), fx.RACE_EARLY)
        self.assertEqual(r.freshness["held"], [1, 2])
        self.assertTrue(r.freshness["fresh"])
        only2 = Prod.ctx(lists=[l2], revocation_min_sequence=mins(2))
        r = only2.check_chain(Prod.cert.encode(), fx.RACE_EARLY)
        self.assertTrue(r.accepted)
        self.assertEqual(r.freshness["gaps"], [1])
        self.assertIn(trust.E_STALE, only2.eligibility(r))
        gap = Prod.ctx(lists=[Prod.list1, l3], revocation_min_sequence=mins(3))
        self.assertEqual(gap.check_chain(Prod.cert.encode(), fx.RACE_EARLY)
                         .freshness["gaps"], [2])
        none = Prod.ctx(revocation_min_sequence=())
        r = none.check_chain(Prod.cert.encode(), fx.RACE_EARLY)
        self.assertFalse(r.freshness["fresh"])
        self.assertIsNone(r.freshness["minimum"])
        self.assertIn(trust.E_STALE, none.eligibility(r))
        self.assertTrue(any("stale" in m for m in r.reported))
        # A root past its validity on the verifier clock: its lists revoke
        # but no longer count.
        late = trust.TrustContext(trust.MODE_COMPETITION,
                                  policy=Prod.policy(),
                                  extra_batches=(Prod.batch,),
                                  now=Prod.pin.not_after + 1)
        late.revocations.apply(Prod.list1.encode(), NOW)
        self.assertEqual(late.freshness(OTHER_MFR)["held"], [])
        self.assertEqual(late.freshness(OTHER_MFR)["held_not_counted"], [1])
        # Lists signed by development keys never count, even opted in.
        fixture = ctx()
        self.assertEqual(fixture.freshness(fx.MFR)["held"], [])
        self.assertEqual(fixture.freshness(fx.MFR)["held_not_counted"],
                         [1, 2])
    def test_rotation_recovery(self):
        """Root A rotated out (unpinned, expired), S pinned: S re-signs
        sequences 1 and 2 (every entry, different signer) and the chain
        under S is fresh. Production-like keys: development-key lists never
        count toward freshness."""
        a, s_ = "unit rot A", "unit rot S"
        now = fx.unix(2027, 1, 15)
        pin_a = trust.RootPin(OTHER_MFR, public(a), fx.ROOT_A_NOT_BEFORE,
                              fx.ROOT_A_NOT_AFTER, pinned=False)
        pin_s = trust.RootPin(OTHER_MFR, public(s_), fx.ROOT_S_NOT_BEFORE,
                              fx.ROOT_S_NOT_AFTER)
        batch = batch_cert("unit rot batch", s_, 1, mfr=OTHER_MFR)
        cert = device_cert("unit rot device", "unit rot batch", 1,
                           (2027, 1, 2), mfr=OTHER_MFR)
        victim = pv.key_fingerprint(public("unit rot victim"))
        orig = [revocation_list(a, 1, 0, [fx.entry(1, 0, victim)],
                                mfr=OTHER_MFR),
                revocation_list(a, 2, 0, [], mfr=OTHER_MFR)]
        resigned = [revocation_list(s_, x.sequence, x.issued, x.entries,
                                    mfr=OTHER_MFR) for x in orig]
        pol = trust.Policy("rot", "1", (pin_a, pin_s),
                           revocation_min_sequence=((OTHER_MFR, 2),))

        def run(lists):
            c = trust.TrustContext(trust.MODE_COMPETITION, policy=pol,
                                   extra_batches=(batch,), now=now)
            c.apply_revocations([x.encode() for x in lists])
            return c, c.check_chain(cert.encode(), now)

        c, r = run(orig)
        self.assertTrue(r.accepted, r.reasons)
        self.assertEqual(r.freshness["gaps"], [1, 2])
        c, r = run(orig + resigned)
        self.assertTrue(r.freshness["fresh"], r.freshness)
        self.assertEqual(r.freshness["held"], [1, 2])
        self.assertNotIn(trust.E_STALE, c.eligibility(r))
        # The registry accepts the re-signed sequences (every entry) and
        # refuses one that drops an entry.
        rollover = pv.Rollover(OTHER_MFR, pv.key_id(public(a)), public(s_),
                               fx.ROOT_S_NOT_BEFORE,
                               fx.ROOT_S_NOT_AFTER).signed_by(scalar(a))
        _reg, doc = registry_of(OTHER_MFR, [(a, None), (s_, rollover)],
                                lists=orig + resigned)
        self.assertEqual(self.check_doc(doc), [])
        short = revocation_list(s_, 1, 0, [], mfr=OTHER_MFR)
        _reg, doc = registry_of(OTHER_MFR, [(a, None), (s_, rollover)],
                                lists=orig + [short])
        errors = self.check_doc(doc)
        self.assertTrue(errors and errors[0].startswith(
            "[%s]" % trust.RULE_SEQUENCE), errors)

    def test_successor_only_pin_needs_the_predecessor_in_history(self):
        """docs/provenance-registry.md: a policy pinning only the
        post-rotation successor S must list the predecessor A as
        pinned: false. Without it A's registry lists (the rollover
        authenticates S under A, never A under S) fail the manufacturer."""
        a, s_ = "unit succ A", "unit succ S"
        rollover = pv.Rollover(OTHER_MFR, pv.key_id(public(a)), public(s_),
                               fx.ROOT_A_NOT_BEFORE,
                               fx.ROOT_S_NOT_AFTER).signed_by(scalar(a))
        batch = batch_cert("unit succ batch", s_, 1, mfr=OTHER_MFR)
        cert = device_cert("unit succ device", "unit succ batch", 1,
                           (2026, 1, 2), mfr=OTHER_MFR)
        a_list = revocation_list(a, 1, 0, [], mfr=OTHER_MFR)
        reg, _doc = registry_of(OTHER_MFR, [(a, None), (s_, rollover)],
                                (batch,), [a_list])
        pin_s = trust.RootPin(OTHER_MFR, public(s_), fx.ROOT_A_NOT_BEFORE,
                              fx.ROOT_S_NOT_AFTER)
        pin_a = trust.RootPin(OTHER_MFR, public(a), fx.ROOT_A_NOT_BEFORE,
                              fx.ROOT_S_NOT_AFTER, pinned=False)

        def run(pins):
            c = trust.TrustContext(trust.MODE_COMPETITION,
                                   policy=trust.Policy("succ", "1", pins),
                                   registry=reg, now=NOW)
            c.apply_registry_revocations()
            return c.check_chain(cert.encode(), fx.RACE_EARLY)

        self.assertEqual(run((pin_s,)).reasons, (trust.R_LIST_UNAPPLIED,))
        self.assertTrue(run((pin_s, pin_a)).accepted, run((pin_s, pin_a)))

    def test_resigned_sequence_direction_comes_from_rollover(self):
        """The registry's re-signed-sequence rule takes its direction from
        the rollover (A -> S: S must carry every entry of A's list), never
        from file order: both orders accept a superset under S and refuse a
        subset under S. With no rollover between two signers of one
        sequence, their entries must be equal."""
        a, s_ = "unit dir A", "unit dir S"
        e1 = fx.entry(1, 0, pv.key_fingerprint(public("unit dir v1")))
        e2 = fx.entry(1, 0, pv.key_fingerprint(public("unit dir v2")))
        rollover = pv.Rollover(OTHER_MFR, pv.key_id(public(a)), public(s_),
                               fx.ROOT_S_NOT_BEFORE,
                               fx.ROOT_S_NOT_AFTER).signed_by(scalar(a))
        roots = [(a, None), (s_, rollover)]
        a_one = revocation_list(a, 1, 0, [e1], mfr=OTHER_MFR)
        a_two = revocation_list(a, 1, 0, [e1, e2], mfr=OTHER_MFR)
        s_one = revocation_list(s_, 1, 0, [e1], mfr=OTHER_MFR)
        s_two = revocation_list(s_, 1, 0, [e1, e2], mfr=OTHER_MFR)

        def errors(lists, rts=roots):
            return self.check_doc(registry_of(OTHER_MFR, rts,
                                              lists=lists)[1])

        for order in ([a_one, s_two], [s_two, a_one]):
            self.assertEqual(errors(order), [])
        for order in ([a_two, s_one], [s_one, a_two]):
            errs = errors(order)
            self.assertEqual(len(errs), 1, errs)
            self.assertTrue(errs[0].startswith("[%s]" % trust.RULE_SEQUENCE))
            self.assertIn("successor %s" % pv.key_id(public(s_)).hex(),
                          errs[0])
        # No rollover between the two signers: equal entries only.
        bare = [(a, None), (s_, None)]
        self.assertEqual(errors([a_one, s_one], bare), [])
        for order in ([a_one, s_two], [s_two, a_one]):
            errs = errors(order, bare)
            self.assertEqual(len(errs), 1, errs)
            self.assertIn("no rollover", errs[0])
        # Rollovers both ways (A -> S and S -> A): no direction, so equal
        # entries only (R57).
        back = pv.Rollover(OTHER_MFR, pv.key_id(public(s_)), public(a),
                           fx.ROOT_S_NOT_BEFORE,
                           fx.ROOT_S_NOT_AFTER).signed_by(scalar(s_))
        both = [(a, back), (s_, rollover)]
        self.assertEqual(errors([a_one, s_one], both), [])
        for order in ([a_one, s_two], [s_two, a_one]):
            errs = errors(order, both)
            self.assertEqual(len(errs), 1, errs)
            self.assertIn("rollovers both ways", errs[0])

    def check_doc(self, doc):
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / ("%05d-unit.json" % doc["manufacturer_id"])) \
                .write_text(json.dumps(doc), encoding="utf-8")
            return trust.check_registry(tmp)

    def test_rollover_authenticated_signer(self):
        """S1: the policy pins A; the registry holds A->S and an S-signed
        list revoking a device key under A's batch: the chain is rejected.
        Without the rollover, or with a damaged signer id, the list fails
        that manufacturer's chains."""
        a, s_ = "unit s1 A", "unit s1 S"
        pin_a = trust.RootPin(OTHER_MFR, public(a), fx.ROOT_A_NOT_BEFORE,
                              fx.ROOT_S_NOT_AFTER)
        batch = batch_cert("unit s1 batch", a, 1, mfr=OTHER_MFR)
        cert = device_cert("unit s1 device", "unit s1 batch", 1,
                           (2026, 1, 2), mfr=OTHER_MFR)
        s_list = revocation_list(s_, 2, 0, [fx.entry(
            1, 0, pv.key_fingerprint(cert.public_key))], mfr=OTHER_MFR)
        a_list = revocation_list(a, 1, 0, [], mfr=OTHER_MFR)
        rollover = pv.Rollover(OTHER_MFR, pv.key_id(public(a)), public(s_),
                               fx.ROOT_A_NOT_BEFORE,
                               fx.ROOT_S_NOT_AFTER).signed_by(scalar(a))
        pol = trust.Policy("s1", "1", (pin_a,),
                           revocation_min_sequence=((OTHER_MFR, 1),))

        def run(roots, lists):
            reg, _doc = registry_of(OTHER_MFR, roots, (batch,), lists)
            c = trust.TrustContext(trust.MODE_COMPETITION, policy=pol,
                                   registry=reg, now=NOW)
            c.apply_registry_revocations()
            return c, c.check_chain(cert.encode(), fx.RACE_EARLY)

        c, r = run([(a, None), (s_, rollover)], [a_list, s_list])
        self.assertEqual(r.reasons, (trust.R_REVOKED_KEY,))
        self.assertEqual(c.unapplied, [])
        c, r = run([(a, None)], [a_list, s_list])
        self.assertEqual(r.reasons, (trust.R_LIST_UNAPPLIED,))
        self.assertEqual(c.unapplied[0]["reasons"], [trust.R_SIGNER])
        # A forged handover (claims A as outgoing, signed by S) authenticates
        # nothing.
        forged = pv.Rollover(OTHER_MFR, pv.key_id(public(a)), public(s_),
                             fx.ROOT_A_NOT_BEFORE,
                             fx.ROOT_S_NOT_AFTER).signed_by(scalar(s_))
        c, r = run([(a, None), (s_, forged)], [a_list, s_list])
        self.assertEqual(r.reasons, (trust.R_LIST_UNAPPLIED,))
        self.assertEqual(c.revocations.rollover_signers, ())
        damaged = bytearray(s_list.encode())
        damaged[11] ^= 0x01                         # signer key id
        c, r = run([(a, None), (s_, rollover)], [a_list, bytes(damaged)])
        self.assertEqual(r.reasons, (trust.R_LIST_UNAPPLIED,))
        # The rollover-authenticated root revokes but trusts no chain and
        # counts toward no freshness.
        self.assertEqual(c.revocations.rollover_signers[0].key, public(s_))
        self.assertFalse(c.revocations.rollover_signers[0].pinned)

        # Multi-hop: A -> S -> T; a T-signed list still revokes under A.
        t_ = "unit s1 T"
        hop = pv.Rollover(OTHER_MFR, pv.key_id(public(s_)), public(t_),
                          fx.ROOT_A_NOT_BEFORE,
                          fx.ROOT_S_NOT_AFTER).signed_by(scalar(s_))
        t_list = revocation_list(t_, 3, 0, [fx.entry(
            1, 0, pv.key_fingerprint(cert.public_key))], mfr=OTHER_MFR)
        c, r = run([(a, None), (s_, rollover), (t_, hop)], [a_list, t_list])
        self.assertEqual(r.reasons, (trust.R_REVOKED_KEY,))
        self.assertEqual([p.key for p in c.revocations.rollover_signers],
                         [public(s_), public(t_)])
        # The second hop alone (no A -> S) authenticates nothing.
        c, r = run([(a, None), (t_, hop)], [a_list, t_list])
        self.assertEqual(r.reasons, (trust.R_LIST_UNAPPLIED,))
        self.assertEqual(c.revocations.rollover_signers, ())

        # A chain under the successor's own batch is rejected: S signs
        # revocations but trusts no chain (root-unknown: S is not pinned).
        s_batch = batch_cert("unit s1 S batch", s_, 2, mfr=OTHER_MFR)
        s_cert = device_cert("unit s1 S device", "unit s1 S batch", 2,
                             (2026, 1, 2), mfr=OTHER_MFR)
        reg, _doc = registry_of(OTHER_MFR, [(a, None), (s_, rollover)],
                                (batch, s_batch), [a_list])
        c = trust.TrustContext(trust.MODE_COMPETITION, policy=pol,
                               registry=reg, now=NOW)
        c.apply_registry_revocations()
        self.assertEqual(c.revocations.rollover_signers[0].key, public(s_))
        r = c.check_chain(s_cert.encode(), fx.RACE_EARLY)
        self.assertFalse(r.accepted)
        self.assertIn(trust.R_ROOT_UNKNOWN, r.reasons)

        # A successor-signed sequence counts toward no freshness: the policy
        # needs 1..2, A signed 1 and S (rollover-authenticated) signed 2.
        pol2 = trust.Policy("s1", "1", (pin_a,),
                            revocation_min_sequence=((OTHER_MFR, 2),))
        s_seq2 = revocation_list(s_, 2, 0, [], mfr=OTHER_MFR)
        reg, _doc = registry_of(OTHER_MFR, [(a, None), (s_, rollover)],
                                (batch,), [a_list, s_seq2])
        c = trust.TrustContext(trust.MODE_COMPETITION, policy=pol2,
                               registry=reg, now=NOW)
        c.apply_registry_revocations()
        self.assertEqual(c.unapplied, [])
        fresh = c.freshness(OTHER_MFR)
        self.assertFalse(fresh["fresh"])
        self.assertEqual(fresh["held"], [1])
        self.assertEqual(fresh["held_not_counted"], [2])
        self.assertEqual(fresh["gaps"], [2])

        # A rollover from the demo root is refused in competition (demo mode
        # follows it), so its successor authenticates nothing.
        demo = F.demo_root_pin
        succ = "unit s1 demo successor"
        demo_ro = pv.Rollover(demo.manufacturer_id, demo.key_id,
                              public(succ), demo.not_before,
                              demo.not_after).signed_by(scalar(F.DEMO_ROOT))
        self.assertEqual(trust.rollover_signers(
            (demo,), [demo_ro.encode()], trust.MODE_COMPETITION), ())
        self.assertEqual([p.key for p in trust.rollover_signers(
            (demo,), [demo_ro.encode()], trust.MODE_DEMO)], [public(succ)])
        # And (as check_rollover) a production root handing over to a
        # published development key is refused in competition.
        dev_ro = pv.Rollover(OTHER_MFR, pv.key_id(public(a)),
                             public(fx.Fixtures.ROOT_S), fx.ROOT_A_NOT_BEFORE,
                             fx.ROOT_S_NOT_AFTER).signed_by(scalar(a))
        self.assertTrue(trust.is_development_key(public(fx.Fixtures.ROOT_S)))
        self.assertEqual(trust.rollover_signers(
            (pin_a,), [dev_ro.encode()], trust.MODE_COMPETITION), ())
        self.assertEqual(len(trust.rollover_signers(
            (pin_a,), [dev_ro.encode()], trust.MODE_DEMO)), 1)

    def test_unknown_version_fails_its_manufacturer(self):
        """S2: a version != 1 list of a manufacturer in the pin history fails
        that manufacturer's chains; another manufacturer is unaffected."""
        body = bytearray(Prod.list1.encode()[:-64])
        body[0] = 2
        v2 = bytes(body) + sign_raw(scalar(Prod.ROOT), "label_revoke",
                                    bytes(body))
        c = ctx(pol=policy(roots=F.policy.roots + (Prod.pin,),
                           revocation_min_sequence=((fx.MFR, 2),
                                                    (OTHER_MFR, 1))),
                extra_batches=(Prod.batch,))
        c.apply_revocations([v2], source="registry", expected_mfr=OTHER_MFR)
        self.assertEqual(c.unapplied[0]["reasons"], [trust.R_UNSUPPORTED])
        self.assertEqual(c.check_chain(Prod.cert.encode(),
                                       fx.RACE_EARLY).reasons,
                         (trust.R_LIST_UNAPPLIED,))
        self.assertTrue(c.check_chain(DEV["D1r"].encode(),
                                      fx.RACE_LATE).accepted)

    def test_registry_lists_need_their_manufacturer(self):
        with self.assertRaises(trust.TrustConfigError):
            ctx().apply_revocations([F.list1.encode()], source="registry")
    def test_unapplied_failures_are_scoped(self):
        """12.1.12 rule 5: a registry list of a pinned manufacturer that
        fails rejects that manufacturer's chains only; a list too short to
        name one, or any explicit list, fails every chain; only the demo
        root's lists (competition) and lists of never-pinned manufacturers
        are ignored."""
        pins = F.policy.roots + (Prod.pin,)
        c = ctx(pol=policy(roots=pins,
                           revocation_min_sequence=((fx.MFR, 2),
                                                    (OTHER_MFR, 1))),
                extra_batches=(Prod.batch,))
        c.apply_revocations([Prod.list1.encode()], source="registry",
                            expected_mfr=OTHER_MFR)
        c.apply_revocations([flip(F.list1.encode(), 40)], source="registry",
                            expected_mfr=fx.MFR)
        self.assertEqual(c.check_chain(DEV["D1r"].encode(),
                                       fx.RACE_LATE).reasons,
                         (trust.R_LIST_UNAPPLIED,))
        self.assertTrue(c.check_chain(Prod.cert.encode(),
                                      fx.RACE_EARLY).accepted)
        self.assertFalse(c.run_failed())
        # An unknown signer of a pinned manufacturer now fails it.
        unk = ctx()
        unk.apply_revocations([revocation_list("unit stranger", 9, 0,
                                               []).encode()],
                              source="registry", expected_mfr=fx.MFR)
        self.assertEqual(unk.unapplied[0]["reasons"], [trust.R_SIGNER])
        self.assertIn(trust.R_LIST_UNAPPLIED, unk.check_chain(
            DEV["D1r"].encode(), fx.RACE_LATE).reasons)
        # Ignored: a demo-root list in competition, a never-pinned maker.
        ign = ctx(pol=policy(roots=F.policy.roots + (F.demo_root_pin,)))
        demo_list = revocation_list(F.DEMO_ROOT, 1, 0, [])
        foreign = revocation_list("unit foreign root", 1, 0, [],
                                  mfr=OTHER_MFR)
        ign.apply_revocations([demo_list.encode()], source="registry",
                              expected_mfr=fx.MFR)
        ign.apply_revocations([foreign.encode()], source="registry",
                              expected_mfr=OTHER_MFR)
        self.assertEqual(ign.unapplied, [])
        self.assertEqual(len(ign.ignored), 2)
        self.assertTrue(ign.check_chain(DEV["D1r"].encode(),
                                        fx.RACE_LATE).accepted)
        # Explicit: any reason fails the run, never-pinned included.
        ex = ctx()
        ex.apply_revocations([foreign.encode()])
        self.assertTrue(ex.run_failed())
        self.assertIn(trust.R_LIST_UNAPPLIED, ex.check_chain(
            DEV["D1r"].encode(), fx.RACE_LATE).reasons)
        # A registry list's manufacturer is its entry's.
        mm = ctx()
        out = mm.revocations.apply(Prod.list1.encode(), NOW,
                                   source="registry", expected_mfr=fx.MFR)
        self.assertEqual(out.reasons, (trust.R_MALFORMED,
                                       trust.R_MANUFACTURER_MISMATCH))
        self.assertEqual(mm.unapplied[0]["manufacturer_id"], fx.MFR)
        self.assertIn(trust.R_LIST_UNAPPLIED, mm.check_chain(
            DEV["D1r"].encode(), fx.RACE_LATE).reasons)
    def test_direct_apply_is_tracked(self):
        c = ctx()
        c.revocations.apply(flip(F.list1.encode(), 40), NOW)
        self.assertEqual(len(c.unapplied), 1)
        self.assertTrue(c.run_failed())

    def test_unapplied_list_fails_a_competition_run(self):
        bad = flip(F.list1.encode(), 40)
        c = ctx()
        c.apply_revocations([bad], source="command line")
        r = c.check_chain(DEV["D1r"].encode(), fx.RACE_LATE)
        self.assertIn(trust.R_LIST_UNAPPLIED, r.reasons)
        rec = c.receipt(chain=r)
        self.assertEqual(rec["run_failed_reasons"], [trust.R_LIST_UNAPPLIED])
        self.assertEqual(rec["unapplied_lists"][0]["source"], "command line")
        demo = ctx(mode=trust.MODE_DEMO, pol=None)
        demo.apply_revocations([bad])
        self.assertTrue(demo.check_chain(DEV["D1r"].encode(),
                                         fx.RACE_LATE).accepted)

    def test_unpinned_manufacturer_list_fails_nothing(self):
        """A registry list for a manufacturer the policy has never pinned is
        ignored and reported and fails nothing; a pinned manufacturer's
        unapplied list still fails; a list too short to name a manufacturer
        fails every chain."""
        foreign = revocation_list("unit foreign root", 1, 0, [
            fx.entry(1, 0, pv.key_fingerprint(DEV["D1r"].public_key))],
            mfr=OTHER_MFR).encode()
        c = ctx()
        out = c.apply_revocations([foreign], source="registry",
                                  expected_mfr=OTHER_MFR)[0]
        self.assertEqual(out.reasons, (trust.R_SIGNER,))
        r = c.check_chain(DEV["D1r"].encode(), fx.RACE_LATE)
        self.assertTrue(r.accepted, r.reasons)
        rec = c.receipt(chain=r)
        self.assertEqual(rec["run_failed_reasons"], [])
        self.assertEqual(rec["unapplied_lists"], [])
        self.assertEqual(rec["ignored_lists"][0]["manufacturer_id"],
                         OTHER_MFR)
        self.assertTrue(any("never pinned" in m for m in rec["reported"]))
        c.apply_revocations([flip(F.list1.encode(), 40)], source="registry",
                            expected_mfr=fx.MFR)
        self.assertEqual(c.check_chain(DEV["D1r"].encode(),
                                       fx.RACE_LATE).reasons,
                         (trust.R_LIST_UNAPPLIED,))
        s = ctx()
        s.revocations.apply(b"\x01\x02", NOW, source="state")
        self.assertIn(trust.R_LIST_UNAPPLIED, s.check_chain(
            DEV["D1r"].encode(), fx.RACE_LATE).reasons)

    def test_state_keeps_a_never_pinned_manufacturer_list(self):
        foreign = revocation_list("unit foreign root", 1, 0, [],
                                  mfr=OTHER_MFR)
        state = {"schema": trust.STATE_SCHEMA, "mode": "competition",
                 "lists": [{"list": F.list1.encode().hex(),
                            "manufacturer_id": fx.MFR,
                            "first_applied": NOW},
                           {"list": foreign.encode().hex(),
                            "manufacturer_id": OTHER_MFR,
                            "first_applied": NOW}]}
        c = ctx(apply=())
        c.restore_state(state)
        self.assertEqual(len(c.revocations.lists), 1)
        self.assertEqual(c.ignored[0]["manufacturer_id"], OTHER_MFR)
        self.assertEqual(c.unapplied, [])
        saved = c.revocations.to_obj()
        self.assertIn(foreign.encode().hex(),
                      [x["list"] for x in saved["lists"]])
        self.assertEqual({x["list"]: x["manufacturer_id"]
                          for x in saved["lists"]},
                         {F.list1.encode().hex(): fx.MFR,
                          foreign.encode().hex(): OTHER_MFR})
        ctx(apply=()).restore_state(saved)

    def test_state_manufacturer_must_match_the_header(self):
        """A stored list is filed by the manufacturer id saved beside it; a
        header that names another one (here: a pinned manufacturer's list
        saved as never-pinned, which would otherwise be kept and ignored),
        or a list too short to name one, is a configuration error. A state
        entry without the id is refused."""
        def state(lst, mfr):
            return {"schema": trust.STATE_SCHEMA, "mode": "competition",
                    "lists": [{"list": lst, "manufacturer_id": mfr,
                               "first_applied": NOW}]}
        broken = flip(F.list1.encode(), 40).hex()   # does not apply
        with self.assertRaises(trust.TrustConfigError):
            ctx(apply=()).restore_state(state(broken, OTHER_MFR))
        with self.assertRaises(trust.TrustConfigError):
            ctx(apply=()).restore_state(state(broken, fx.MFR))
        with self.assertRaises(trust.TrustConfigError):
            ctx(apply=()).restore_state(state("0102", fx.MFR))
        missing = state(F.list1.encode().hex(), fx.MFR)
        del missing["lists"][0]["manufacturer_id"]
        with self.assertRaises(trust.TrustConfigError):
            ctx(apply=()).restore_state(missing)
        ok = ctx(apply=())
        ok.restore_state(state(F.list1.encode().hex(), fx.MFR))
        self.assertEqual(len(ok.revocations.lists), 1)
    def test_state_records_first_application_and_is_never_dropped(self):
        c = ctx(apply=(F.list1,), now=NOW)
        c.revocations.apply(F.list2.encode(), NOW + 50)
        state = json.loads(json.dumps(c.revocations.to_obj()))
        fresh = ctx(apply=())
        outcomes = fresh.restore_state(state)
        self.assertTrue(all(o.accepted for o in outcomes))
        self.assertEqual(fresh.revocations.snapshot(),
                         c.revocations.snapshot())
        self.assertEqual([a.first_applied for a in fresh.revocations.lists],
                         [NOW, NOW + 50])
        broken = json.loads(json.dumps(state))
        broken["lists"][0]["list"] = flip(F.list1.encode(), 40).hex()
        with self.assertRaises(trust.TrustConfigError):
            ctx(apply=()).restore_state(broken)
        never = ctx(pol=policy(roots=(F.root_s_pin,)), apply=())
        with self.assertRaises(trust.TrustConfigError):
            never.restore_state(state)
        demo_state = dict(state, mode=trust.MODE_DEMO)
        with self.assertRaises(trust.TrustConfigError):
            ctx(apply=()).restore_state(demo_state)
        ctx(mode=trust.MODE_DEMO, pol=None, apply=()).restore_state(
            demo_state)

    def test_receipt_records_policy_lists_and_withdrawals(self):
        w = trust.Withdrawal(trust.list_identity(F.list1), 1,
                             pv.key_fingerprint(DEV["D2"].public_key),
                             "misissued")
        c = ctx(pol=policy(withdrawals=(w,)))
        chain = c.check_chain(DEV["D2"].encode(), fx.RACE_MID)
        rec = json.loads(json.dumps(c.receipt(chain=chain)))
        self.assertEqual(rec["policy"]["name"], "radiant-test-policy")
        self.assertEqual(rec["policy"]["version"], "fixture-1")
        self.assertEqual([x["sequence"] for x in rec["revocation_lists"]],
                         [1, 2])
        self.assertEqual(rec["revocation_lists"][0]["list_hash"],
                         trust.list_identity(F.list1).hex())
        self.assertEqual(rec["chain"]["withdrawals_relied_on"],
                         [w.to_obj()])
        self.assertEqual(rec["chain"]["freshness"]["held_not_counted"],
                         [1, 2])


# ── Certificate reissue ────────────────────────────────────────────────────


class TestReissue(unittest.TestCase):
    def test_reissue_keeps_the_key_and_the_identity(self):
        old, new = DEV["D1"], DEV["D1r"]
        self.assertEqual(old.public_key, new.public_key)
        self.assertNotEqual(old.hash(), new.hash())
        c = ctx()
        a = c.check_chain(old.encode(), fx.RACE_EARLY)
        b = c.check_chain(new.encode(), fx.RACE_EARLY)
        self.assertEqual(a.key_fingerprint, b.key_fingerprint)

    def test_after_batch_revocation_only_the_reissue_verifies(self):
        c = ctx()
        for t in (fx.EFFECTIVE_BATCH, fx.RACE_LATE):
            self.assertFalse(c.check_chain(DEV["D1"].encode(), t).accepted)
            self.assertTrue(c.check_chain(DEV["D1r"].encode(), t).accepted)
            self.assertLess(DEV["D4"].issue_date, DEV["D1"].issue_date)
            self.assertFalse(c.check_chain(DEV["D4"].encode(), t).accepted)
        for name in ("D1", "D1r", "D4"):
            self.assertTrue(c.check_chain(DEV[name].encode(),
                                          fx.RACE_EARLY).accepted)

    def test_fingerprint_revocation_covers_a_later_reissue(self):
        self.assertGreater(DEV["D2r"].issue_date * 86400 + 946684800,
                           fx.EFFECTIVE_KEY)
        self.assertIn(trust.R_REVOKED_KEY, ctx().check_chain(
            DEV["D2r"].encode(), fx.RACE_LATE).reasons)

    def test_statement_binds_its_certificate(self):
        for cert, other in ((DEV["D1"], DEV["D1r"]), (DEV["D1r"], DEV["D1"])):
            obj = plain(cert=cert)
            self.assertTrue(check(0, obj, cert=cert).valid)
            self.assertFalse(check(0, obj, cert=other).valid)

    def test_provision_reissue(self):
        out = run_json(provision.main, ["reissue", "--cert",
                                        DEV["D1"].encode().hex(), "--batch",
                                        F.B2, "--issue-date", "2026-07-15"])
        new = pv.Certificate.decode(bytes.fromhex(out["cert"]))
        self.assertEqual(new, DEV["D1r"])
        self.assertEqual(out["replaces_cert_hash"], DEV["D1"].hash().hex())


# ── Registry checker ───────────────────────────────────────────────────────


def run_json(main, argv, expect=0):
    buf, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(err):
        status = main(argv)
    if status != expect:
        raise AssertionError("exit %d, expected %d\n%s\n%s"
                             % (status, expect, buf.getvalue(),
                                err.getvalue()))
    text = buf.getvalue()
    return json.loads(text) if text.strip().startswith("{") else text


def load_checker():
    import importlib.util
    spec = importlib.util.spec_from_file_location(
        "check_provenance_registry",
        REPO / "scripts" / "check_provenance_registry.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class TestRegistryChecker(unittest.TestCase):
    def test_alg_p256_is_accepted_and_every_other_alg_refused(self):
        # ADR 0030: optional `alg` on roots and batches; production accepts
        # "p256" only, and an absent alg is "p256".
        def put(where, value):
            def change(doc):
                for item in doc[where]:
                    item["alg"] = value
            return change

        self.assertEqual(self.mutate(put("roots", "p256")), [])
        self.assertEqual(self.mutate(put("batches", "p256")), [])
        for where in ("roots", "batches"):
            for value in ("mldsa44", "P256", "", 1):
                with self.subTest(where=where, alg=value):
                    errors = self.mutate(put(where, value))
                    self.assertTrue(errors and all(
                        e.startswith("[%s]" % trust.RULE_PARSE)
                        for e in errors), errors)
        with tempfile.TemporaryDirectory() as tmp:
            doc = F.fixture_registry()
            doc["roots"][0]["alg"] = "p256"
            (Path(tmp) / "00255-radiant-development.json").write_text(
                json.dumps(doc), encoding="utf-8")
            roots = trust.Registry.load(tmp).roots()
            self.assertTrue(roots and all(r.alg == trust.ALG_P256
                                          for r in roots))

    def test_committed_registries_are_clean(self):
        checker = load_checker()
        self.assertEqual(run_json(checker.main, []).count("OK"), 1)
        self.assertEqual(checker.check_schema(), [])
        self.assertEqual(checker.check_doc(), [])

    def mutate(self, change, name="00255-radiant-development.json"):
        with tempfile.TemporaryDirectory() as tmp:
            doc = F.fixture_registry()
            text = change(doc)
            if text is None:
                text = json.dumps(doc)
            (Path(tmp) / name).write_text(text, encoding="utf-8")
            return trust.check_registry(tmp)

    def test_each_rule_fires_by_name(self):
        root_a = scalar(F.ROOT_A)

        def set_(key, value):
            def change(doc):
                doc[key] = value
            return change

        def rollover_label(doc):
            body = F.rollover.fields_bytes()
            doc["roots"][2]["rollover"] = (body + sign_raw(
                root_a, "label_batch", body)).hex()

        def rollover_target(doc):
            doc["roots"][2]["rollover"] = pv.Rollover(
                fx.MFR, pv.key_id(public(F.ROOT_A)), public("unit x"),
                fx.ROOT_S_NOT_BEFORE, fx.ROOT_S_NOT_AFTER).signed_by(
                    root_a).encode().hex()

        def batch_sig(doc):
            doc["batches"][1]["cert"] = flip(F.b1.encode(), 20).hex()

        def batch_issuer(doc):
            doc["batches"][1]["cert"] = batch_cert(
                "unit b", "unit unknown root", 1).encode().hex()

        def list_sig(doc):
            doc["revocations"][0]["list"] = flip(F.list1.encode(), 5).hex()

        def dup_sequence(doc):
            doc["revocations"][1]["list"] = doc["revocations"][0]["list"]

        def dev_batch_elsewhere(doc):
            doc["manufacturer_id"] = OTHER_MFR

        def bad_key_id(doc):
            doc["roots"][1]["key_id"] = "00" * 8

        def no_demo(doc):
            del doc["roots"][0]

        def unknown_key(doc):
            doc["roots"][1]["pinned"] = True

        def dup_key(doc):
            return json.dumps(doc)[:-1] + ', "manufacturer": "again"}'

        def dup_root(doc):
            doc["roots"].append(dict(doc["roots"][1]))

        def no_root(doc):
            doc["roots"] = []
            doc["batches"] = []
            doc["revocations"] = []

        def equal_validity(doc):
            doc["roots"][1]["not_after"] = doc["roots"][1]["not_before"]

        def malformed_list(doc):
            body = bytearray(F.list1.encode()[:-64])
            off = pv.REVOCATION_HEADER_LEN + 2 * pv.REVOCATION_ENTRY_LEN
            body[off + 5 + 9] = 1          # kind 3 padding
            doc["revocations"][0]["list"] = (bytes(body) + sign_raw(
                root_a, "label_revoke", bytes(body))).hex()

        R = trust
        cases = {
            "development_only": (set_("development_only", False),
                                 R.RULE_DEVELOPMENT_ONLY),
            "manufacturer id vs file name": (set_("manufacturer_id", 254),
                                             R.RULE_FILE_NAME),
            "rollover label": (rollover_label, R.RULE_ROLLOVER),
            "rollover successor": (rollover_target, R.RULE_ROLLOVER),
            "batch signature": (batch_sig, R.RULE_BATCH),
            "batch issuer": (batch_issuer, R.RULE_BATCH),
            "list signature": (list_sig, R.RULE_LIST),
            "duplicate sequence": (dup_sequence, R.RULE_SEQUENCE),
            "key id": (bad_key_id, R.RULE_PARSE),
            "demo root missing": (no_demo, R.RULE_DEMO_ROOT),
            "unknown key": (unknown_key, R.RULE_PARSE),
            "duplicate key": (dup_key, R.RULE_PARSE),
            "duplicate root": (dup_root, R.RULE_DUP_ROOT),
            "no root": (no_root, R.RULE_NO_ROOT),
            "equal validity": (equal_validity, R.RULE_PARSE),
            "malformed list": (malformed_list, R.RULE_LIST),
        }
        self.assertEqual(self.mutate(lambda d: None), [])
        for name, (change, rule) in cases.items():
            errors = self.mutate(change)
            self.assertTrue(any(e.startswith("[%s]" % rule) for e in errors),
                            (name, rule, errors))
        errors = self.mutate(lambda d: None, name="255-dev.json")
        self.assertTrue(any(e.startswith("[%s]" % R.RULE_FILE_NAME)
                            for e in errors))

    def test_development_keys_under_another_manufacturer(self):
        def change(doc):
            doc["manufacturer_id"] = OTHER_MFR
            doc["development_only"] = False
            doc["batches"] = []
            doc["revocations"] = []
            doc["roots"] = [doc["roots"][1]]          # test root A
        errors = self.mutate(change, name="%05d-x.json" % OTHER_MFR)
        self.assertTrue(any(e.startswith("[%s]" % trust.RULE_DEV_KEY)
                            for e in errors), errors)

    def test_development_batch_key_under_another_manufacturer(self):
        prod_root = "unit registry root"
        batch = batch_cert(F.B2, prod_root, 1, mfr=OTHER_MFR)
        doc = {"schema": trust.REGISTRY_SCHEMA, "manufacturer_id": OTHER_MFR,
               "manufacturer": "x", "development_only": False,
               "roots": [{"key": public(prod_root).hex(),
                          "key_id": pv.key_id(public(prod_root)).hex(),
                          "not_before": 1, "not_after": 2}],
               "batches": [{"cert": batch.encode().hex()}],
               "revocations": []}
        errors = self.mutate(lambda d: json.dumps(doc),
                             name="%05d-x.json" % OTHER_MFR)
        self.assertEqual([e.split("]")[0] + "]" for e in errors],
                         ["[%s]" % trust.RULE_DEV_KEY])


# ── Fixtures and tools ─────────────────────────────────────────────────────


class TestFixtures(unittest.TestCase):
    def test_committed_files_are_current(self):
        self.assertEqual(fx.stale_files(), [])

    def test_check_fails_on_a_hand_edited_copy(self):
        with tempfile.TemporaryDirectory() as tmp:
            for rel, text in F.files().items():
                path = Path(tmp) / rel
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text, encoding="utf-8")
            self.assertEqual(fx.stale_files(Path(tmp)), [])
            target = Path(tmp) / "tools/fixtures/provenance/test-policy.json"
            target.write_text(target.read_text().replace("fixture-1",
                                                         "fixture-2"))
            self.assertEqual(fx.stale_files(Path(tmp)),
                             ["tools/fixtures/provenance/test-policy.json"])

    def test_demo_root_pin_is_the_published_key(self):
        self.assertEqual(public(F.DEMO_ROOT), trust.DEMO_ROOT_KEY)
        self.assertEqual(trust.DEMO_ROOT_KEY_ID.hex(), "10610083b1d39969")

    def test_labelled_development_only(self):
        for rel, text in F.files().items():
            self.assertIn("NOT FOR PRODUCTION" if "fixtures" in rel
                          else "PUBLISHED", text, rel)
        self.assertNotIn(trust.DEMO_ROOT_KEY,
                         [r.key for r in F.policy.roots])

    def test_verifier_never_loads_private_keys_or_the_scorer(self):
        for name in ("ant_provenance_trust.py", "ant_provenance_verify.py"):
            tree = ast.parse((REPO / "tools" / name).read_text(
                encoding="utf-8"))
            imported = {a.name for n in ast.walk(tree)
                        if isinstance(n, ast.Import) for a in n.names}
            imported |= {n.module for n in ast.walk(tree)
                         if isinstance(n, ast.ImportFrom) and n.module}
            self.assertNotIn("ant_provenance_fixtures", imported, name)
            self.assertNotIn("ant_race_scorer", imported, name)
        for name in ("ant_provenance_fixtures.py",
                     "ant_provenance_provision.py"):
            src = (REPO / "tools" / name).read_text(encoding="utf-8")
            self.assertNotIn("ant_race_scorer", src)


class TestTools(unittest.TestCase):
    COMP = ["--mode", "competition", "--policy", str(fx.TEST_POLICY),
            "--registry", str(fx.FIXTURE_REGISTRY), "--now", str(NOW)]

    def prod_files(self, tmp, lists=None):
        reg = Path(tmp) / "reg"
        reg.mkdir()
        doc = {"schema": trust.REGISTRY_SCHEMA, "manufacturer_id": OTHER_MFR,
               "manufacturer": "unit prod", "development_only": False,
               "roots": [{"key": Prod.pin.key.hex(),
                          "key_id": Prod.pin.key_id.hex(),
                          "not_before": Prod.pin.not_before,
                          "not_after": Prod.pin.not_after}],
               "batches": [{"cert": Prod.batch.encode().hex()}],
               "revocations": [{"list": x.encode().hex()}
                               for x in (lists or [Prod.list1])]}
        (reg / ("%05d-unit-prod.json" % OTHER_MFR)).write_text(
            json.dumps(doc), encoding="utf-8")
        pol = Path(tmp) / "policy.json"
        pol.write_text(json.dumps(Prod.policy().to_obj()), encoding="utf-8")
        return ["--mode", "competition", "--policy", str(pol), "--registry",
                str(reg), "--now", str(NOW)]

    def test_verify_cert(self):
        with tempfile.TemporaryDirectory() as tmp:
            args = self.prod_files(tmp)
            rec = run_json(verify.main, args + [
                "--race-time", str(fx.RACE_EARLY), "cert",
                Prod.cert.encode().hex()])
            self.assertTrue(rec["eligible"])
            self.assertEqual(rec["chain"]["verdict"], "valid")
        # The test policy pins development keys: refused without the
        # opt-in; with it the chain is reported, still rejected.
        run_json(verify.main, self.COMP + [
            "--race-time", str(fx.RACE_LATE), "cert",
            DEV["D1r"].encode().hex()], expect=2)
        rec = run_json(verify.main, self.COMP + [
            "--development-fixture", "--race-time", str(fx.RACE_LATE),
            "cert", DEV["D1r"].encode().hex()], expect=1)
        # Fixture lists never count toward freshness: rejected, stale, and
        # not even reported as a fixture pass.
        self.assertEqual(rec["chain"]["verdict"], trust.VERDICT_REJECTED)
        self.assertFalse(rec["chain"]["accepted"])
        self.assertFalse(rec["chain"]["fixture_would_accept"])
        self.assertFalse(rec["chain"]["freshness"]["fresh"])
        self.assertTrue(rec["development_fixture"])
        self.assertFalse(rec["eligible"])
        rec = run_json(verify.main, self.COMP + [
            "--development-fixture", "--race-time", str(fx.RACE_LATE),
            "cert", DEV["D1"].encode().hex()], expect=1)
        self.assertEqual(set(rec["chain"]["reasons"]),
                         {trust.R_REVOKED_BATCH, trust.R_DEV_KEY})
        self.assertFalse(rec["chain"]["fixture_would_accept"])

    def test_usage_errors(self):
        run_json(verify.main, ["cert", DEV["D1r"].encode().hex()], expect=2)
        run_json(verify.main, ["--mode", "competition", "cert",
                               DEV["D1r"].encode().hex()], expect=2)
        run_json(verify.main, self.COMP + ["--state", "no/such/state.json",
                                           "cert", "00"], expect=2)
        with mock.patch.object(verify, "run", side_effect=RuntimeError("x")):
            run_json(verify.main, self.COMP + ["--development-fixture",
                                               "cert", "00"], expect=2)

    def test_demo_mode_and_provisioned_certificate(self):
        dev = pv.raw_of(scalar("unit provisioned device"))
        out = run_json(provision.main, [
            "issue", "--device-pub", "04" + dev.hex(), "--serial", "77",
            "--issue-date", "2026-11-29"])
        rec = run_json(verify.main, ["--mode", "demo", "--now", str(NOW),
                                     "--race-time", str(NOW), "cert",
                                     out["cert"]])
        self.assertEqual(rec["chain"]["verdict"], trust.VERDICT_DEVELOPMENT)
        self.assertFalse(rec["eligible"])
        rec = run_json(verify.main, self.COMP + [
            "--development-fixture", "--race-time", str(NOW), "cert",
            out["cert"]], expect=1)
        self.assertIn(trust.R_DEMO_ROOT, rec["chain"]["reasons"])
        self.assertFalse(rec["chain"]["fixture_would_accept"])

    def test_provision_refuses_bad_input(self):
        run_json(provision.main, ["issue", "--device-pub", "02" + "ff" * 32,
                                  "--serial", "1"], expect=2)
        run_json(provision.main, ["issue", "--device-pub",
                                  public("x").hex(), "--serial", "1",
                                  "--batch", "production batch"], expect=2)
        base = ["revoke", "--signer", F.ROOT_A, "--sequence", "3",
                "--issued", "0", "--entry"]
        for entry in ("1:0:" + "00" * 31, "3:0:" + "00" * 32, "1:x:00",
                      "1:0", "2:0:zz"):
            run_json(provision.main, base + [entry], expect=2)
        out = run_json(provision.main, base + ["3:0:" + "11" * 8])
        lst = pv.RevocationList.decode(bytes.fromhex(out["list"]))
        self.assertEqual(lst.entries[0].identifier, b"\x11" * 8 + bytes(24))
        run_json(provision.main, [], expect=2)
        keys = run_json(provision.main, ["keys"])
        self.assertIn("NOT FOR PRODUCTION", keys["warning"])

    def test_verify_statement_rollover_and_lists(self):
        fix = self.COMP + ["--development-fixture"]
        rec = run_json(verify.main, fix + [
            "--race-time", str(fx.RACE_LATE), "statement", "--cert",
            DEV["D1r"].encode().hex(), "--subtype", "plain", "--serving",
            "0x1234:0x0B:5", "--nonce", NONCE.hex(), "--object",
            plain().hex()], expect=1)
        self.assertTrue(rec["statement"]["valid"])
        self.assertFalse(rec["chain"]["accepted"])
        self.assertEqual(rec["chain"]["reasons"], [trust.R_DEV_KEY])
        self.assertFalse(rec["eligible"])
        run_json(verify.main, fix + [
            "--race-time", str(fx.RACE_LATE), "statement", "--cert",
            DEV["D1r"].encode().hex(), "--subtype", "open", "--serving",
            "0x1234:0x0B:5", "--verifier-pub", VER_XY.hex(),
            "--context-hash", CTX_HASH.hex(), "--object", plain().hex()],
            expect=1)
        rec = run_json(verify.main, fix + ["rollover",
                                           F.rollover.encode().hex()],
                       expect=1)
        self.assertTrue(rec["rollover"]["fixture_would_accept"])
        run_json(verify.main, self.COMP + ["rollover",
                                           F.rollover.encode().hex()],
                 expect=2)

    def test_registry_with_an_unpinned_manufacturer(self):
        with tempfile.TemporaryDirectory() as tmp:
            args = self.prod_files(tmp)
            reg = Path(args[args.index("--registry") + 1])
            other = trust.RootPin(0xFFF1, public("unit other root"), 1, 2)
            doc = {"schema": trust.REGISTRY_SCHEMA, "manufacturer_id": 0xFFF1,
                   "manufacturer": "unit other", "development_only": False,
                   "roots": [{"key": other.key.hex(),
                              "key_id": other.key_id.hex(),
                              "not_before": 1, "not_after": 2}],
                   "batches": [],
                   "revocations": [{"list": revocation_list(
                       "unit other root", 1, 0, [], mfr=0xFFF1)
                       .encode().hex()}]}
            (reg / "65521-unit-other.json").write_text(json.dumps(doc),
                                                       encoding="utf-8")
            rec = run_json(verify.main, args + [
                "--race-time", str(fx.RACE_EARLY), "cert",
                Prod.cert.encode().hex()])
            self.assertTrue(rec["eligible"])
            self.assertEqual(len(rec["ignored_lists"]), 1)

    def test_state_files_and_unapplied_lists(self):
        with tempfile.TemporaryDirectory() as tmp:
            args = self.prod_files(tmp)
            state = Path(tmp) / "state.json"
            cert = ["--race-time", str(fx.RACE_EARLY), "cert",
                    Prod.cert.encode().hex()]
            run_json(verify.main, args + ["--new-state", str(state)] + cert)
            saved = json.loads(state.read_text())
            self.assertEqual(len(saved["lists"]), 1)
            run_json(verify.main, args + ["--new-state", str(state)] + cert,
                     expect=2)
            run_json(verify.main, args + ["--state", str(state)] + cert)
            # State saved in demo mode never loads into competition.
            demo_state = Path(tmp) / "demo-state.json"
            run_json(verify.main, ["--mode", "demo", "--now", str(NOW),
                                   "--new-state", str(demo_state), "cert",
                                   DEV["DD1"].encode().hex()])
            self.assertEqual(json.loads(demo_state.read_text())["mode"],
                             "demo")
            run_json(verify.main, args + ["--state", str(demo_state)] + cert,
                     expect=2)
            # A list that does not apply fails the competition run.
            bad = Path(tmp) / "bad.hex"
            bad.write_text(flip(Prod.list1.encode(), 40).hex())
            rec = run_json(verify.main, args + ["--revocations", str(bad)]
                           + cert, expect=1)
            self.assertEqual(rec["run_failed_reasons"],
                             [trust.R_LIST_UNAPPLIED])
            self.assertFalse(rec["eligible"])
            rec = run_json(verify.main, args + ["revocations", str(bad)],
                           expect=1)
            self.assertEqual(rec["outcomes"][0]["status"], "ignored")
            # A stored list that cannot be restored is exit 2, and the
            # state file is left as it was.
            saved["lists"][0]["list"] = flip(Prod.list1.encode(), 40).hex()
            state.write_text(json.dumps(saved))
            before = state.read_text()
            run_json(verify.main, args + ["--state", str(state)] + cert,
                     expect=2)
            self.assertEqual(state.read_text(), before)

    def test_state_runs_are_serialized(self):
        """Reviewer 2026-12-05: two --state runs each read the state and
        wrote it back in full, so one could drop the other's revocation.
        A run waits for the state lock, and once it ends the revocation
        it applied is in the state."""
        import threading
        with tempfile.TemporaryDirectory() as tmp:
            args = self.prod_files(tmp)
            state = Path(tmp) / "state.json"
            cert = ["--race-time", str(fx.RACE_EARLY), "cert",
                    Prod.cert.encode().hex()]
            run_json(verify.main, args + ["--new-state", str(state)] + cert)
            l2 = Path(tmp) / "l2.hex"
            l2.write_text(revocation_list(
                Prod.ROOT, 2, 0, [fx.entry(1, 0, pv.key_fingerprint(
                    Prod.cert.public_key))], mfr=OTHER_MFR).encode().hex())
            before = state.read_text()
            out = {}

            def apply():
                try:
                    out["rec"] = run_json(verify.main, args + [
                        "--state", str(state), "revocations", str(l2)])
                except BaseException as exc:  # noqa: BLE001
                    out["exc"] = exc
            with verify.state_lock(state):
                t = threading.Thread(target=apply, daemon=True)
                t.start()
                t.join(0.3)
                self.assertTrue(t.is_alive())
                self.assertEqual(state.read_text(), before)
            t.join(10)
            self.assertFalse(t.is_alive())
            self.assertNotIn("exc", out, out.get("exc"))
            self.assertEqual(len(json.loads(state.read_text())["lists"]), 2)
            # The stored revocation holds with no --revocations given.
            rec = run_json(verify.main, args + ["--state", str(state)]
                           + cert, expect=1)
            self.assertFalse(rec["chain"]["accepted"])
            self.assertFalse(rec["eligible"])


if __name__ == "__main__":
    unittest.main()
