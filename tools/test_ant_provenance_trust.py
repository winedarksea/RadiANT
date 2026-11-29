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
accumulate only) and certificate reissue. Each test asserts the accepted
control next to the rejection, so a rule that stops rejecting, or a check that
starts rejecting everything, fails it.
"""

from __future__ import annotations

import ast
import contextlib
import io
import itertools
import json
import os
import re
import shutil
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_fixtures as fx  # noqa: E402
import ant_provenance_provision as provision  # noqa: E402
import ant_provenance_trust as trust  # noqa: E402
import ant_provenance_verify as verify  # noqa: E402
import gen_provenance_examples as gen  # noqa: E402

REPO = Path(__file__).resolve().parent.parent
F = fx.build()
DEV = F.devices
SERVING = fx.SERVING
SIBLING = fx.SIBLING
OTHER_MFR = 0xFFF0          # a manufacturer id used only inside these tests
ALL_LABELS = tuple(pv.LABEL_TEXTS)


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


def ctx(mode=trust.MODE_COMPETITION, pol="default", reg="default",
        apply=(F.list1, F.list2), now=fx.VERIFIER_NOW, extra_batches=()):
    pol = policy() if pol == "default" else pol
    reg = registry() if reg == "default" else reg
    c = trust.TrustContext(mode, policy=pol, registry=reg,
                           extra_batches=extra_batches)
    for lst in apply:
        c.revocations.apply(lst.encode() if hasattr(lst, "encode") else lst,
                            now)
    return c


def bare_ctx(pins, batches, mode=trust.MODE_COMPETITION, **pol):
    """A context with explicit pins and batches and no registry."""
    p = trust.Policy("unit", "1", tuple(pins), **pol)
    return trust.TrustContext(mode, policy=p, registry=trust.Registry(()),
                              extra_batches=tuple(batches))


def sign_raw(d: int, label_name: str, tbs: bytes) -> bytes:
    return pv.sign(d, pv.LABELS[label_name] + tbs)


def raw_cert(tbs: bytes, d: int, label_name="label_cert") -> bytes:
    """A certificate whose 56 signed bytes are given as is (so a reserved
    value the dataclass would refuse can still be validly signed)."""
    assert len(tbs) == pv.CERT_TBS_LEN
    return tbs + sign_raw(d, label_name, tbs)


def pin(name, mfr=fx.MFR, nb=fx.ROOT_A_NOT_BEFORE, na=fx.ROOT_A_NOT_AFTER,
        pinned=True):
    return trust.RootPin(mfr, fx.public(name), nb, na, pinned)


def accepted(result) -> bool:
    return result.accepted


# ── Statement helpers ──────────────────────────────────────────────────────

DEVICE_1 = fx.scalar("test device 1")
NONCE = bytes(range(16))
CTX_HASH = bytes(range(100, 115))
VER_XY = pv.raw_of(fx.scalar("unit verifier ephemeral"))
EPH = pv.compressed_of(fx.scalar("unit device ephemeral"))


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
        text = (REPO / "docs" / "radiant-security.md").read_text(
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
            forged = raw_cert(cert.tbs(), fx.scalar(F.B2), name)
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
                                                   fx.scalar(F.ROOT_A), name),
                                          batch=True)
            r = bare_ctx([F.root_a_pin], [batch]).check_chain(
                DEV["D1r"].encode(), fx.RACE_LATE)
            self.assertFalse(r.accepted, name)
            self.assertIn(trust.R_BATCH_SIGNATURE, r.reasons, name)

    def test_batch_certificate_presented_as_device_certificate(self):
        r = ctx().check_chain(F.b2, fx.RACE_LATE)
        self.assertFalse(r.accepted)
        r = ctx().check_chain(F.b2.encode(), fx.RACE_LATE)
        self.assertFalse(r.accepted)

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

    def test_negative_fails_closed_and_is_never_eligible_by_default(self):
        neg = manifest(vouch=0x01)
        good = check(pv.STATEMENT_PLAIN, plain(m=neg))
        self.assertTrue(good.valid)
        self.assertTrue(good.negative)
        # Signed under the positive label: the verifier rebuilds the label
        # from the vouch byte, so it fails.
        tbs = pv.tbs_plain(DEV["D1r"].hash(), SERVING, NONCE, neg)[32:]
        sig = sign_raw(DEVICE_1, "label_stmt", tbs)
        self.assertFalse(check(pv.STATEMENT_PLAIN,
                               pv.PlainStatement(neg, sig).encode()).valid)
        # A close with vouch_since_open set needs the negative close label.
        t = tail(vouch_since_open=0x04)
        tbs = pv.tbs_close(DEV["D1r"].hash(), SERVING, OPEN_HASH, manifest(),
                           t)[32:]
        sig = sign_raw(DEVICE_1, "label_close", tbs)
        self.assertFalse(check(pv.STATEMENT_CLOSE, pv.CloseStatement(
            manifest(), t, sig).encode()).valid)
        self.assertTrue(check(pv.STATEMENT_CLOSE,
                              closing(t=t)).negative)
        c = ctx()
        chain = c.check_chain(DEV["D1r"].encode(), fx.RACE_LATE)
        self.assertIn(trust.E_NEGATIVE, c.eligibility(chain, good))
        c2 = ctx(pol=policy(accept_negative=True))
        self.assertEqual(c2.eligibility(chain, good), [])

    def test_revocation_list_only_under_label_revoke(self):
        good = F.list1
        for name in ALL_LABELS:
            if name == "label_revoke":
                continue
            data = good.encode()[:-64] + sign_raw(
                fx.scalar(F.ROOT_A), name, good.encode()[:-64])
            c = ctx(apply=())
            out = c.revocations.apply(data, fx.VERIFIER_NOW)
            self.assertFalse(out.accepted, name)
            self.assertIn(trust.R_SIGNATURE, out.reasons, name)
            self.assertEqual(c.revocations.snapshot(), frozenset())
        out = ctx(apply=()).revocations.apply(good.encode(), fx.VERIFIER_NOW)
        self.assertTrue(out.accepted)

    def test_rekey_endorsement_never_accepted(self):
        """12.1.13: label_rekey is reserved; a validly signed re-key
        endorsement is refused whoever signed it, and no certificate,
        statement, list or rollover verifies under label_rekey."""
        rk = pv.RekeyEndorsement(fx.public("test device 9"), 1001,
                                 gen.FIRMWARE, 1).signed_by(
                                     fx.scalar("unit endorsement key"))
        data = rk.encode()
        self.assertEqual(len(data), pv.REKEY_LEN)
        self.assertEqual(pv.RekeyEndorsement.decode(data), rk)
        self.assertTrue(pv.verify(fx.public("unit endorsement key"),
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
            out = c.revocations.apply(flip(data, off), fx.VERIFIER_NOW)
            self.assertFalse(out.accepted, "list byte %d" % off)
            self.assertEqual(c.revocations.snapshot(), frozenset(),
                             "list byte %d" % off)

    def test_rollover_every_signed_byte(self):
        data = F.rollover.encode()
        c = ctx()
        self.assertTrue(c.check_rollover(data, fx.VERIFIER_NOW).accepted)
        for off in range(len(data) - pv.SIG_LEN):
            r = c.check_rollover(flip(data, off), fx.VERIFIER_NOW)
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
            # Same device key, different certificate: the cert hash is
            # signed, so the statement does not verify under the other one.
            self.assertFalse(check(subtype, obj, cert=DEV["D1"]).valid)


# ── The chain: root -> batch -> device ─────────────────────────────────────


EXPECTED = {  # device -> (early, mid, late, after A) under the test policy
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
        """A batch naming root A as issuer but signed by another key."""
        forged = pv._replace(F.b2, signature=b"").signed_by(
            fx.scalar("unit impostor root"))
        r = bare_ctx([F.root_a_pin], [forged]).check_chain(
            DEV["D1r"].encode(), fx.RACE_LATE)
        self.assertFalse(r.accepted)
        self.assertIn(trust.R_BATCH_SIGNATURE, r.reasons)

    def test_wrong_signer_for_the_device(self):
        """A device certificate naming B2 but signed by B1's key."""
        forged = pv._replace(DEV["D1r"], signature=b"").signed_by(
            fx.scalar(F.B1))
        r = ctx().check_chain(forged.encode(), fx.RACE_EARLY)
        self.assertFalse(r.accepted)
        self.assertIn(trust.R_CERT_SIGNATURE, r.reasons)

    def test_unknown_batch_and_unknown_root(self):
        cert = fx.device_cert("test device 1", "unit unknown batch", 1,
                              (2026, 1, 1))
        r = ctx().check_chain(cert.encode(), fx.RACE_EARLY)
        self.assertEqual(r.reasons, (trust.R_BATCH_UNKNOWN,))
        batch = fx.batch_cert("unit orphan batch", "unit unknown root", 9)
        cert = fx.device_cert("test device 1", "unit orphan batch", 1,
                              (2026, 1, 1))
        r = bare_ctx([F.root_a_pin], [batch]).check_chain(cert.encode(),
                                                          fx.RACE_EARLY)
        self.assertEqual(r.reasons, (trust.R_ROOT_UNKNOWN,))

    def test_root_issues_only_for_its_own_manufacturer(self):
        batch = fx.batch_cert("unit x batch", F.ROOT_A, 5, mfr=OTHER_MFR)
        cert = fx.device_cert("test device 1", "unit x batch", 1,
                              (2026, 1, 1), mfr=OTHER_MFR)
        r = bare_ctx([F.root_a_pin], [batch]).check_chain(cert.encode(),
                                                          fx.RACE_EARLY)
        self.assertFalse(r.accepted)
        self.assertIn(trust.R_ROOT_MANUFACTURER, r.reasons)
        # Control: the same root pinned for that manufacturer accepts it.
        ok = bare_ctx([pin(F.ROOT_A, mfr=OTHER_MFR)], [batch]).check_chain(
            cert.encode(), fx.RACE_EARLY)
        self.assertTrue(ok.accepted, ok.reasons)

    def test_device_manufacturer_must_equal_the_batch(self):
        cert = fx.device_cert("test device 1", F.B2, 1, (2026, 1, 1),
                              mfr=OTHER_MFR)
        r = ctx().check_chain(cert.encode(), fx.RACE_EARLY)
        self.assertIn(trust.R_CERT_MANUFACTURER, r.reasons)

    def test_model_and_equipment_scope(self):
        batch = fx.batch_cert("unit scoped batch", F.ROOT_A, 6, model=7,
                              equipment=pv.CLASS_POWER_METER)
        c = bare_ctx([F.root_a_pin], [batch])

        def chain(**kw):
            cert = fx.device_cert("test device 1", "unit scoped batch", 1,
                                  (2026, 1, 1), **kw)
            return c.check_chain(cert.encode(), fx.RACE_EARLY)

        self.assertTrue(chain(model=7, equipment=2).accepted)
        self.assertIn(trust.R_MODEL, chain(model=8, equipment=2).reasons)
        self.assertIn(trust.R_EQUIPMENT, chain(model=7, equipment=1).reasons)
        # Batch model 0 and equipment 0 mean "any".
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

    def test_unpinned_root_trusts_no_chain(self):
        pins = (pv._replace(F.root_a_pin, pinned=False), F.root_s_pin)
        r = ctx(pol=policy(roots=pins)).check_chain(DEV["D3b"].encode(),
                                                    fx.RACE_EARLY)
        self.assertFalse(r.accepted)
        self.assertIn(trust.R_ROOT_UNPINNED, r.reasons)

    def test_permitted_profile_set(self):
        narrow = fx.batch_cert("unit power batch", F.ROOT_A, 7,
                               profiles=0b001)
        c = bare_ctx([F.root_a_pin], [narrow])
        wide = fx.device_cert("test device 1", "unit power batch", 1,
                              (2026, 1, 1), profiles=0b011)
        self.assertIn(trust.R_PROFILES,
                      c.check_chain(wide.encode(), fx.RACE_EARLY).reasons)
        power = fx.device_cert("test device 1", "unit power batch", 1,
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
        # The statement check applies the same rule to the signed sibling.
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
        self.assertIn(trust.E_DEVELOPMENT, demo.eligibility(d))

    def test_demo_root_in_demo_mode(self):
        c = trust.TrustContext(trust.MODE_DEMO, registry=trust.Registry.load(
            fx.PUBLISHED_REGISTRY))
        r = c.check_chain(DEV["DD1"].encode(), fx.RACE_EARLY)
        self.assertTrue(r.accepted)
        self.assertEqual(r.verdict, trust.VERDICT_DEVELOPMENT)
        self.assertTrue(r.development)
        self.assertIn(trust.E_DEVELOPMENT, c.eligibility(r))
        # The demo root is pinned in code: demo mode knows it with no
        # registry at all.
        bare = trust.TrustContext(trust.MODE_DEMO, extra_batches=(
            F.demo_batch,))
        self.assertEqual(bare.check_chain(DEV["DD1"].encode(),
                                          fx.RACE_EARLY).verdict,
                         trust.VERDICT_DEVELOPMENT)

    def test_demo_root_rejected_in_competition_whatever_it_claims(self):
        demo_d = fx.scalar(F.DEMO_ROOT)
        for mfr in (fx.MFR, 1, 32, OTHER_MFR):
            for level in range(pv.ASSURANCE_MAX + 1):
                batch = pv.Certificate(
                    assurance=level, issuer_key_id=trust.DEMO_ROOT_KEY_ID,
                    manufacturer_id=mfr, model=0, hw_revision=0,
                    profiles=0b011, serial=1, issue_date=9500,
                    equipment_type=0, public_key=fx.public("unit demo batch"),
                    batch=True).signed_by(demo_d)
                cert = fx.device_cert("test device 1", "unit demo batch", 1,
                                      (2026, 1, 1), assurance=level, mfr=mfr)
                for pins in ([F.root_a_pin],
                             [F.root_a_pin, trust.RootPin(
                                 mfr, trust.DEMO_ROOT_KEY, 0, trust.U32_MAX)]):
                    r = bare_ctx(pins, [batch]).check_chain(cert.encode(),
                                                            fx.RACE_EARLY)
                    self.assertFalse(r.accepted, (mfr, level, len(pins)))
                    self.assertIn(trust.R_DEMO_ROOT, r.reasons)

    def test_eligibility_values(self):
        c = ctx(pol=policy(min_assurance=1, classes=(pv.CLASS_POWER_METER,),
                           firmware_blocklist=(gen.FIRMWARE.encode(),)))
        chain = c.check_chain(DEV["D1r"].encode(), fx.RACE_LATE)
        self.assertTrue(chain.accepted)
        st = check(pv.STATEMENT_PLAIN, plain())
        self.assertEqual(set(c.eligibility(chain, st)),
                         {trust.E_ASSURANCE, trust.E_CLASS, trust.E_FIRMWARE})
        self.assertEqual(ctx().eligibility(chain, st), [])


# ── Assurance bound ────────────────────────────────────────────────────────


class TestAssuranceBound(unittest.TestCase):
    def test_device_level_never_above_its_batch_maximum(self):
        for bmax in range(pv.ASSURANCE_MAX + 1):
            batch = fx.batch_cert("unit level batch", F.ROOT_A, 8,
                                  assurance=bmax)
            c = bare_ctx([F.root_a_pin], [batch])
            for level in range(pv.ASSURANCE_MAX + 1):
                cert = fx.device_cert("test device 1", "unit level batch", 1,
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
        """A device signature over TBS_plain with the subtype or op byte of
        another statement kind never verifies as a plain statement."""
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
        for subtype in (pv.STATEMENT_RESERVED, 4, 0xFF, None, "0"):
            r = trust.check_statement(DEV["D1r"], SERVING, subtype, plain(),
                                      nonce=NONCE)
            self.assertFalse(r.valid)
            self.assertEqual(r.reasons, (trust.R_SUBTYPE,))

    def test_class_must_equal_equipment_type(self):
        meter = fx.device_cert("test device 1", F.B2, 1, (2026, 1, 1),
                               equipment=pv.CLASS_POWER_METER)
        r = check(pv.STATEMENT_PLAIN, plain(cert=meter), cert=meter)
        self.assertEqual(r.reasons, (trust.R_CLASS,))


# ── Reserved values (12.1.13) ──────────────────────────────────────────────


class TestReservedValues(unittest.TestCase):
    def test_reserved_device_certificate_values_validly_signed(self):
        base = DEV["D1r"].tbs()
        b2 = fx.scalar(F.B2)
        cases = {"version 2": (0, 2), "version 0": (0, 0),
                 "assurance 4": (1, 4), "assurance 255": (1, 255),
                 "profile bit 2 (0x77)": (15, 0b111),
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
        root = fx.scalar(F.ROOT_A)
        for name, (off, value) in {"hw revision": (14, 1),
                                   "equipment 4": (22, 4),
                                   "profile bit 2": (15, 0b111),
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
                self.assertTrue(trust.check_registry(tmp), name)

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
        # Vouch-since-open bits 5..7 in a close tail.
        t = bytearray(tail().encode())
        t[8] = 0x20
        r = check(pv.STATEMENT_CLOSE, manifest().encode() + bytes(t)
                  + bytes(64))
        self.assertEqual(r.reasons, (trust.R_MALFORMED,))

    def test_reserved_revocation_values(self):
        root = fx.scalar(F.ROOT_A)
        # Version 2: ignored and reported, never applied.
        body = bytearray(F.list1.encode()[:-64])
        body[0] = 2
        data = bytes(body) + sign_raw(root, "label_revoke", bytes(body))
        c = ctx(apply=())
        out = c.revocations.apply(data, fx.VERIFIER_NOW)
        self.assertEqual((out.status, out.reasons),
                         ("ignored", (trust.R_UNSUPPORTED,)))
        self.assertEqual(c.revocations.snapshot(), frozenset())
        # Non-zero padding after a kind 3 or kind 4 id, validly signed:
        # the whole list is rejected, its good entries included.
        for kind in (pv.REVOKE_BATCH_KEY_ID, pv.REVOKE_ROOT_KEY_ID):
            good_entry = fx.entry(pv.REVOKE_FINGERPRINT, 0, pv.key_fingerprint(
                DEV["D1r"].public_key)).encode()
            bad_entry = bytes([kind]) + bytes(4) + bytes(8) + b"\x01" + \
                bytes(23)
            header = bytearray(F.list1.header())
            header[19:21] = (2).to_bytes(2, "little")
            body = bytes(header) + good_entry + bad_entry
            data = body + sign_raw(root, "label_revoke", body)
            c = ctx(pol=policy(revocation_min_sequence=()), apply=())
            out = c.revocations.apply(data, fx.VERIFIER_NOW)
            self.assertEqual(out.status, "rejected", kind)
            self.assertIn("signature valid", out.reported[0])
            self.assertEqual(c.revocations.snapshot(), frozenset())
            self.assertTrue(c.check_chain(DEV["D1r"].encode(), fx.RACE_EARLY)
                            .accepted)


# ── Root rollover ──────────────────────────────────────────────────────────


class TestRollover(unittest.TestCase):
    def test_handover_verifies_under_the_rollover_label_only(self):
        c = ctx()
        r = c.check_rollover(F.rollover.encode(), fx.VERIFIER_NOW)
        self.assertTrue(r.accepted, r.reasons)
        body = F.rollover.fields_bytes()
        for name in ALL_LABELS:
            if name == "label_rollover":
                continue
            data = body + sign_raw(fx.scalar(F.ROOT_A), name, body)
            r = c.check_rollover(data, fx.VERIFIER_NOW)
            self.assertFalse(r.accepted, name)
            self.assertEqual(r.reasons, (trust.R_SIGNATURE,), name)

    def test_outgoing_root_pinned_for_that_manufacturer(self):
        data = F.rollover.encode()
        for pins in ((F.root_s_pin,),
                     (pv._replace(F.root_a_pin, pinned=False),),
                     (pin(F.ROOT_A, mfr=OTHER_MFR),)):
            r = ctx(pol=policy(roots=pins)).check_rollover(data,
                                                           fx.VERIFIER_NOW)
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
                         fx.public("unit successor"), 1, 2).signed_by(
                             fx.scalar(F.DEMO_ROOT)).encode()
        comp = ctx(pol=policy(roots=(F.root_a_pin, F.demo_root_pin)))
        self.assertEqual(comp.check_rollover(ro, fx.VERIFIER_NOW).reasons,
                         (trust.R_DEMO_ROOT,))
        demo = ctx(mode=trust.MODE_DEMO, pol=None)
        self.assertTrue(demo.check_rollover(ro, fx.VERIFIER_NOW).accepted)

    def test_malformed_handover(self):
        body = bytearray(F.rollover.fields_bytes())
        bad_point = bytes(body[:10]) + b"\x04" + bytes(body[11:])
        later = bytes(body[:43]) + body[47:51] + body[43:47]  # nb > na
        for raw in (bad_point, later):
            data = raw + sign_raw(fx.scalar(F.ROOT_A), "label_rollover", raw)
            self.assertEqual(ctx().check_rollover(data,
                                                  fx.VERIFIER_NOW).reasons,
                             (trust.R_MALFORMED,))

    def test_successor_trusted_only_once_pinned(self):
        cert = DEV["D5"].encode()
        only_a = ctx(pol=policy(roots=(F.root_a_pin,)))
        self.assertEqual(only_a.check_chain(cert, fx.RACE_AFTER_A).reasons,
                         (trust.R_ROOT_UNKNOWN,))
        both = ctx()
        self.assertTrue(both.check_chain(cert, fx.RACE_AFTER_A).accepted)
        # Overlap: a race inside both validity periods accepts both roots.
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

    def test_kind_3_batch_key_id(self):
        c = ctx()
        t = fx.EFFECTIVE_BATCH
        for name in ("D1", "D4"):
            self.assertTrue(c.check_chain(DEV[name].encode(), t - 1).accepted)
            self.assertEqual(c.check_chain(DEV[name].encode(), t).reasons,
                             (trust.R_REVOKED_BATCH,), name)
        # A reissued batch certificate for the same key does not revive it,
        # and a verifier that never saw B1's own certificate applies it.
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

    def test_unknown_kind_skipped_and_the_rest_applied(self):
        out = ctx(apply=()).revocations.apply(F.list1.encode(),
                                              fx.VERIFIER_NOW)
        self.assertEqual(out.status, "applied")
        self.assertTrue(any("kind 9" in m for m in out.reported))
        self.assertEqual(len(out.applied.entries), 3)

    def test_order_independence(self):
        ignored = fx.revocation_list("unit never pinned", 5, 0, [
            fx.entry(1, 0, pv.key_fingerprint(DEV["D3b"].public_key))])
        lists = [F.list1.encode(), F.list2.encode(), F.list1.encode(),
                 ignored.encode()]
        reference = None
        for order in sorted(set(itertools.permutations(lists))):
            for now in (fx.ROOT_A_NOT_BEFORE, fx.VERIFIER_NOW,
                        fx.ROOT_A_NOT_AFTER + 10**6):
                c = ctx(apply=order, now=now)
                got = (c.revocations.snapshot(), self.verdicts(
                    c, ("D1", "D2", "D3a", "D3b", "D6"), (fx.RACE_LATE,)))
                if reference is None:
                    reference = got
                self.assertEqual(got, reference)
        self.assertEqual(len(reference[0]), 4)

    def test_accumulate_only(self):
        c = ctx(apply=(F.list1,))
        before = c.revocations.snapshot()
        c.revocations.apply(F.list2.encode(), fx.VERIFIER_NOW)
        after = c.revocations.snapshot()
        self.assertTrue(before < after)   # list 2 omits list 1: nothing lifted
        self.assertIn(trust.R_REVOKED_KEY, c.check_chain(
            DEV["D2"].encode(), fx.RACE_LATE).reasons)
        again = c.revocations.apply(F.list1.encode(), fx.VERIFIER_NOW + 99)
        self.assertEqual(again.status, "already-applied")
        self.assertEqual(again.applied.first_applied, fx.VERIFIER_NOW)
        self.assertEqual(c.revocations.snapshot(), after)
        self.assertFalse(hasattr(c.revocations, "remove"))

    def test_revocations_never_lapse(self):
        """Rule 1 needs only that the signer's validity had begun; a list
        stays applied after its signer's validity ends or the signer is
        unpinned, and entries carry no expiry."""
        late = fx.ROOT_A_NOT_AFTER + 10**6
        out = ctx(apply=()).revocations.apply(F.list1.encode(), late)
        self.assertEqual(out.status, "applied")
        unpinned = policy(roots=(pv._replace(F.root_a_pin, pinned=False),
                                 F.root_s_pin))
        c = ctx(pol=unpinned)
        self.assertEqual(len(c.revocations.lists), 2)
        self.assertIn(trust.R_ROOT_UNPINNED, c.check_chain(
            DEV["D3b"].encode(), fx.RACE_EARLY).reasons)

    def test_signer_rules(self):
        lst = F.list1.encode()
        early = ctx(apply=()).revocations.apply(lst,
                                                fx.ROOT_A_NOT_BEFORE - 1)
        self.assertEqual(early.reasons, (trust.R_SIGNER_NOT_BEGUN,))
        never = ctx(pol=policy(roots=(F.root_s_pin,)), apply=())
        self.assertEqual(never.revocations.apply(lst, fx.VERIFIER_NOW).reasons,
                         (trust.R_SIGNER,))
        other = ctx(pol=policy(roots=(pin(F.ROOT_A, mfr=OTHER_MFR),)),
                    apply=())
        self.assertEqual(other.revocations.apply(lst, fx.VERIFIER_NOW).reasons,
                         (trust.R_SIGNER,))

    def test_scoped_per_manufacturer(self):
        """A list from another manufacturer naming fixture-2 identifiers
        revokes nothing under manufacturer 255."""
        foreign = fx.revocation_list("unit foreign root", 1, 0, [
            fx.entry(1, 0, pv.key_fingerprint(DEV["D3b"].public_key)),
            fx.entry(2, 0, DEV["D1r"].hash()),
            fx.entry(3, 0, pv.key_id(fx.public(F.B2)))], mfr=OTHER_MFR)
        pins = F.policy.roots + (pin("unit foreign root", mfr=OTHER_MFR),)
        c = ctx(pol=policy(roots=pins), apply=(F.list2, foreign))
        self.assertEqual(len(c.revocations.lists), 2)
        for name in ("D3b", "D1r"):
            self.assertTrue(c.check_chain(DEV[name].encode(),
                                          fx.RACE_LATE).accepted, name)

    def test_sequence_never_blocks(self):
        high = fx.revocation_list(F.ROOT_A, 0xFFFFFFFF, 0, [])
        c = ctx(apply=(high, F.list1))
        self.assertEqual(len(c.revocations.lists), 2)
        self.assertIn(trust.R_REVOKED_KEY, c.check_chain(
            DEV["D2"].encode(), fx.RACE_LATE).reasons)

    def test_demo_root_lists_ignored_in_competition(self):
        demo_list = fx.revocation_list(F.DEMO_ROOT, 1, 0, [
            fx.entry(1, 0, pv.key_fingerprint(DEV["DD1"].public_key))])
        comp = ctx(pol=policy(roots=F.policy.roots + (F.demo_root_pin,)),
                   apply=())
        self.assertEqual(comp.revocations.apply(demo_list.encode(),
                                                fx.VERIFIER_NOW).reasons,
                         (trust.R_DEMO_ROOT,))
        demo = trust.TrustContext(trust.MODE_DEMO, registry=registry())
        self.assertTrue(demo.revocations.apply(demo_list.encode(),
                                               fx.VERIFIER_NOW).accepted)
        self.assertEqual(demo.check_chain(DEV["DD1"].encode(),
                                          fx.RACE_EARLY).reasons,
                         (trust.R_REVOKED_KEY,))

    def test_withdrawal_is_explicit_and_recorded(self):
        ident = pv.key_fingerprint(DEV["D2"].public_key)
        w = trust.Withdrawal(fx.MFR, 1, ident, "misissued revocation")
        c = ctx(pol=policy(withdrawals=(w,)))
        r = c.check_chain(DEV["D2"].encode(), fx.RACE_MID)
        self.assertTrue(r.accepted, r.reasons)
        self.assertEqual(r.withdrawals_relied_on, (w,))
        early = c.check_chain(DEV["D2"].encode(), fx.RACE_EARLY)
        self.assertEqual(early.withdrawals_relied_on, ())
        # It lifts only that entry: B1's revocation still holds for D2.
        self.assertEqual(c.check_chain(DEV["D2"].encode(),
                                       fx.RACE_LATE).reasons,
                         (trust.R_REVOKED_BATCH,))

    def test_stale_data_follows_the_policy(self):
        c = ctx(apply=(F.list1,))
        r = c.check_chain(DEV["D1r"].encode(), fx.RACE_LATE)
        self.assertEqual(r.reasons, (trust.R_STALE,))
        rep = ctx(pol=policy(stale_revocations="report"), apply=(F.list1,))
        r = rep.check_chain(DEV["D1r"].encode(), fx.RACE_LATE)
        self.assertTrue(r.accepted)
        self.assertTrue(any("stale" in m for m in r.reported))
        self.assertTrue(ctx().check_chain(DEV["D1r"].encode(),
                                          fx.RACE_LATE).accepted)

    def test_state_records_first_application(self):
        c = ctx(apply=(F.list1,), now=fx.VERIFIER_NOW)
        c.revocations.apply(F.list2.encode(), fx.VERIFIER_NOW + 50)
        state = json.loads(json.dumps(c.revocations.to_obj()))
        fresh = ctx(apply=())
        outcomes = fresh.revocations.restore(state)
        self.assertTrue(all(o.accepted for o in outcomes))
        self.assertEqual(fresh.revocations.snapshot(),
                         c.revocations.snapshot())
        self.assertEqual([a.first_applied for a in fresh.revocations.lists],
                         [fx.VERIFIER_NOW, fx.VERIFIER_NOW + 50])

    def test_receipt_records_policy_lists_and_withdrawals(self):
        w = trust.Withdrawal(fx.MFR, 1, pv.key_fingerprint(
            DEV["D2"].public_key), "misissued")
        c = ctx(pol=policy(withdrawals=(w,)))
        chain = c.check_chain(DEV["D2"].encode(), fx.RACE_MID)
        rec = json.loads(json.dumps(c.receipt(chain=chain,
                                              eligibility=c.eligibility(
                                                  chain))))
        self.assertEqual(rec["policy"], {"name": "radiant-test-policy",
                                         "version": "fixture-1"})
        self.assertEqual([x["sequence"] for x in rec["revocation_lists"]],
                         [1, 2])
        self.assertEqual(rec["chain"]["withdrawals_relied_on"],
                         [w.to_obj()])
        self.assertTrue(rec["eligible"])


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
            # Backdated issue date under the revoked batch: still rejected.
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
        """A statement carries its certificate's hash: after a reissue it
        verifies only under the certificate it was signed for (the server
        falls back to GET_CERT)."""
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

    def test_each_rule_fires(self):
        root_a = fx.scalar(F.ROOT_A)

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
                fx.MFR, pv.key_id(fx.public(F.ROOT_A)), fx.public("unit x"),
                fx.ROOT_S_NOT_BEFORE, fx.ROOT_S_NOT_AFTER).signed_by(
                    root_a).encode().hex()

        def batch_sig(doc):
            doc["batches"][1]["cert"] = flip(F.b1.encode(), 30).hex()

        def list_sig(doc):
            doc["revocations"][0]["list"] = flip(F.list1.encode(), 5).hex()

        def dup_sequence(doc):
            doc["revocations"][1]["list"] = doc["revocations"][0]["list"]

        def bad_key_id(doc):
            doc["roots"][1]["key_id"] = "00" * 8

        def no_demo(doc):
            del doc["roots"][0]

        def unknown_key(doc):
            doc["roots"][1]["pinned"] = True

        def dup_key(doc):
            return json.dumps(doc)[:-1] + ', "manufacturer": "again"}'

        def malformed_list(doc):
            body = bytearray(F.list1.encode()[:-64])
            off = pv.REVOCATION_HEADER_LEN + 2 * pv.REVOCATION_ENTRY_LEN
            body[off + 5 + 9] = 1          # kind 3 padding
            doc["revocations"][0]["list"] = (bytes(body) + sign_raw(
                root_a, "label_revoke", bytes(body))).hex()

        cases = {
            "development_only": set_("development_only", False),
            "manufacturer id vs file name": set_("manufacturer_id", 254),
            "rollover label": rollover_label,
            "rollover successor": rollover_target,
            "batch signature": batch_sig,
            "list signature": list_sig,
            "duplicate sequence": dup_sequence,
            "key id": bad_key_id,
            "demo root missing": no_demo,
            "unknown key": unknown_key,
            "duplicate key": dup_key,
            "malformed list": malformed_list,
        }
        self.assertEqual(self.mutate(lambda d: None), [])
        for name, change in cases.items():
            self.assertTrue(self.mutate(change), name)
        self.assertTrue(self.mutate(lambda d: None, name="255-dev.json"))

    def test_demo_root_under_another_manufacturer(self):
        def change(doc):
            doc["manufacturer_id"] = OTHER_MFR
            doc["development_only"] = False
            doc["batches"] = []
            doc["revocations"] = []
            doc["roots"] = doc["roots"][:1]
        errors = self.mutate(change, name="%05d-x.json" % OTHER_MFR)
        self.assertTrue(any("demo root" in e for e in errors), errors)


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
        self.assertEqual(fx.public(F.DEMO_ROOT), trust.DEMO_ROOT_KEY)
        self.assertEqual(trust.DEMO_ROOT_KEY_ID.hex(), "10610083b1d39969")

    def test_labelled_development_only(self):
        for rel, text in F.files().items():
            self.assertIn("NOT FOR PRODUCTION" if "fixtures" in rel
                          else "PUBLISHED", text, rel)
        self.assertNotIn(trust.DEMO_ROOT_KEY,
                         [r.key for r in F.policy.roots])

    def test_verifier_never_loads_private_keys_or_the_scorer(self):
        """The trust and verify modules import neither the fixtures (which
        hold private keys) nor the reference scorer, and the scorer imports
        none of them (its own test checks the reverse in full)."""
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
            "--registry", str(fx.FIXTURE_REGISTRY),
            "--now", str(fx.VERIFIER_NOW)]

    def test_verify_cert(self):
        rec = run_json(verify.main, self.COMP + [
            "--race-time", str(fx.RACE_LATE), "cert",
            DEV["D1r"].encode().hex()])
        self.assertTrue(rec["eligible"])
        self.assertEqual(rec["chain"]["verdict"], "valid")
        rec = run_json(verify.main, self.COMP + [
            "--race-time", str(fx.RACE_LATE), "cert",
            DEV["D1"].encode().hex()], expect=1)
        self.assertEqual(rec["chain"]["reasons"], [trust.R_REVOKED_BATCH])

    def test_competition_without_policy_is_a_usage_error(self):
        run_json(verify.main, ["--mode", "competition", "cert",
                               DEV["D1r"].encode().hex()], expect=2)

    def test_demo_mode_and_provisioned_certificate(self):
        dev = pv.raw_of(fx.scalar("unit provisioned device"))
        out = run_json(provision.main, [
            "issue", "--device-pub", "04" + dev.hex(), "--serial", "77",
            "--issue-date", "2026-11-29"])
        rec = run_json(verify.main, ["--mode", "demo", "--now",
                                     str(fx.VERIFIER_NOW), "--race-time",
                                     str(fx.VERIFIER_NOW), "cert",
                                     out["cert"]])
        self.assertEqual(rec["chain"]["verdict"], trust.VERDICT_DEVELOPMENT)
        self.assertFalse(rec["eligible"])
        rec = run_json(verify.main, self.COMP + [
            "--race-time", str(fx.VERIFIER_NOW), "cert", out["cert"]],
            expect=1)
        self.assertIn(trust.R_DEMO_ROOT, rec["chain"]["reasons"])

    def test_provision_refuses_bad_input(self):
        run_json(provision.main, ["issue", "--device-pub", "02" + "ff" * 32,
                                  "--serial", "1"], expect=2)
        run_json(provision.main, ["issue", "--device-pub",
                                  fx.public("x").hex(), "--serial", "1",
                                  "--batch", "production batch"], expect=2)
        keys = run_json(provision.main, ["keys"])
        self.assertIn("NOT FOR PRODUCTION", keys["warning"])

    def test_verify_statement_rollover_and_lists(self):
        rec = run_json(verify.main, self.COMP + [
            "--race-time", str(fx.RACE_LATE), "statement", "--cert",
            DEV["D1r"].encode().hex(), "--subtype", "plain", "--serving",
            "0x1234:0x0B:5", "--nonce", NONCE.hex(), "--object",
            plain().hex()])
        self.assertTrue(rec["statement"]["valid"])
        run_json(verify.main, self.COMP + [
            "--race-time", str(fx.RACE_LATE), "statement", "--cert",
            DEV["D1r"].encode().hex(), "--subtype", "open", "--serving",
            "0x1234:0x0B:5", "--verifier-pub", VER_XY.hex(),
            "--context-hash", CTX_HASH.hex(), "--object", plain().hex()],
            expect=1)
        run_json(verify.main, self.COMP + ["rollover",
                                           F.rollover.encode().hex()])
        with tempfile.TemporaryDirectory() as tmp:
            bad = Path(tmp) / "bad.hex"
            bad.write_text(flip(F.list1.encode(), 40).hex())
            state = Path(tmp) / "state.json"
            rec = run_json(verify.main, self.COMP + [
                "--state", str(state), "revocations", str(bad)], expect=1)
            self.assertEqual(rec["outcomes"][0]["status"], "ignored")
            saved = json.loads(state.read_text())
            self.assertEqual(len(saved["lists"]), 2)


if __name__ == "__main__":
    unittest.main()
