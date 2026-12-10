#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Tests for tools/ant_provenance.py, tools/gen_provenance_examples.py and the
provenance rule in scripts/check_profile_registry.py.

    python -m unittest tools.test_ant_provenance          (from the repo root)

Round trips for every object; every length, reserved-bit and reserved-value
rejection section 12 states; every signed field flipped breaks its signature;
each rule the main session's rulings R1-R13 decided, accepted and rejected;
the generator
--check passes on a clean tree and fails on a hand-edited file; the registry
checker's provenance rule.
"""

from __future__ import annotations

import contextlib
import importlib.util
import io
import json
import os
import shutil
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import gen_provenance_examples as gen  # noqa: E402
import radiant_crypto  # noqa: E402
import radiant_p256 as p256  # noqa: E402

from ant_provenance import (  # noqa: E402
    MalformedError, SpareSubOpError, UnknownOpError,
)

REPO = Path(__file__).resolve().parent.parent
KEYS = {name: gen.example_key(name) for name in
        ("root", "batch", "device", "verifier-ephemeral", "device-ephemeral",
         "rollover-successor")}


def flip(data: bytes, offset: int, mask: int = 0x01) -> bytes:
    out = bytearray(data)
    out[offset] ^= mask
    return bytes(out)


def make_batch(**kw):
    args = dict(assurance=0, issuer_key_id=pv.key_id(pv.compressed_of(KEYS["root"])),
                manufacturer_id=255, model=0, hw_revision=0, profiles=0b011,
                serial=1, issue_date=9828, equipment_type=0,
                public_key=pv.compressed_of(KEYS["batch"]), batch=True)
    args.update(kw)
    return pv.Certificate(**args)


def make_cert(**kw):
    args = dict(assurance=0,
                issuer_key_id=pv.key_id(pv.compressed_of(KEYS["batch"])),
                manufacturer_id=255, model=0x0102, hw_revision=3,
                profiles=0b011, serial=0xC0FFEE, issue_date=9828,
                equipment_type=1, public_key=pv.compressed_of(KEYS["device"]))
    args.update(kw)
    return pv.Certificate(**args)


CERT = make_cert().signed_by(KEYS["batch"])
CHASH = pv.cert_hash(CERT.encode())
NONCE = bytes(range(16))
CTX = bytes(range(100, 115))
VER_XY = pv.raw_of(KEYS["verifier-ephemeral"])
EPH = pv.compressed_of(KEYS["device-ephemeral"])
DEVICE_PUB = CERT.public_key
SERVING = gen.SERVING


def settings(**kw):
    base = gen.power_settings()
    return pv._replace(base, **kw)


def manifest(**kw):
    base = gen.manifest(tick=1000, accumulator=123456, counter=5)
    return pv._replace(base, **kw)


# ── Labels, identifiers, hashes ─────────────────────────────────────────────


class TestLabelsAndIds(unittest.TestCase):
    def test_labels_are_32_bytes_distinct_and_zero_padded(self):
        self.assertEqual(len(pv.LABELS), 10)
        self.assertEqual(len(set(pv.LABELS.values())), 10)
        for name, value in pv.LABELS.items():
            self.assertEqual(len(value), 32)
            text = pv.LABEL_TEXTS[name].encode()
            self.assertEqual(value, text + bytes(32 - len(text)))
        self.assertEqual(pv.LABELS["label_stmt"][:21], b"RadiANT pv1 statement")

    def test_channel_id_round_trip_and_pairing_bit(self):
        cid = pv.ChannelId(0x1234, 0x0B, 0x05)
        self.assertEqual(cid.encode(), bytes([0x34, 0x12, 0x0B, 0x05]))
        self.assertEqual(pv.ChannelId.decode(cid.encode()), cid)
        with self.assertRaises(MalformedError):
            pv.ChannelId(1, 0x8B, 5)
        with self.assertRaises(MalformedError):
            pv.ChannelId.decode(bytes([1, 0, 0x8B, 5]))
        with self.assertRaises(MalformedError):
            pv.ChannelId.decode(bytes(3))

    def test_key_id_and_fingerprint(self):
        full = p256.sha256(DEVICE_PUB)
        self.assertEqual(pv.key_fingerprint(DEVICE_PUB), full)
        self.assertEqual(pv.key_id(DEVICE_PUB), full[:8])
        self.assertEqual(pv.key_id(pv.raw_of(KEYS["device"])), full[:8])

    def test_hashes_exclude_the_signature(self):
        self.assertEqual(CHASH, p256.sha256(pv.LABELS["label_cert"] + CERT.tbs()))
        self.assertEqual(pv.cert_hash(CERT.tbs()), CHASH)
        r, s = CERT.signature[:32], int.from_bytes(CERT.signature[32:], "big")
        malleated = CERT.encode()[:56] + r + (p256.N - s).to_bytes(32, "big")
        self.assertEqual(pv.cert_hash(malleated), CHASH)
        self.assertTrue(pv.Certificate.decode(malleated).verify(
            pv.compressed_of(KEYS["batch"])))
        with self.assertRaises(MalformedError):
            pv.cert_hash(bytes(57))
        with self.assertRaises(MalformedError):
            pv.statement_hash(bytes(100))


# ── Certificates ────────────────────────────────────────────────────────────


class TestCertificate(unittest.TestCase):
    def test_round_trip_device_and_batch(self):
        self.assertEqual(len(CERT.encode()), 120)
        self.assertEqual(pv.Certificate.decode(CERT.encode()), CERT)
        batch = make_batch().signed_by(KEYS["root"])
        self.assertEqual(pv.Certificate.decode(batch.encode(), batch=True),
                         batch)
        self.assertTrue(batch.verify(pv.compressed_of(KEYS["root"])))
        self.assertEqual(batch.hash(), pv.batch_hash(batch.encode()))
        self.assertTrue(CERT.verify(pv.compressed_of(KEYS["batch"])))

    def test_layout_offsets(self):
        raw = CERT.encode()
        self.assertEqual(raw[0], 1)
        self.assertEqual(raw[10:12], (255).to_bytes(2, "little"))
        self.assertEqual(raw[16:20], (0xC0FFEE).to_bytes(4, "little"))
        self.assertEqual(raw[22], 1)
        self.assertEqual(raw[23:56], DEVICE_PUB)

    def test_every_signed_field_flipped_breaks_the_signature(self):
        batch_pub = pv.compressed_of(KEYS["batch"])
        raw = CERT.encode()
        # One flip per field, at the field's first byte. The public key's
        # prefix flip (0x02 <-> 0x03) still decodes: it names the other point.
        offsets = {"version": 0, "assurance": 1, "issuer": 2, "manufacturer": 10,
                   "model": 12, "hw": 14, "profiles": 15, "serial": 16,
                   "date": 20, "equipment": 22, "key": 23}
        for name, off in offsets.items():
            bad = flip(raw, off)
            with self.subTest(field=name):
                self.assertFalse(pv.verify(batch_pub, pv.LABELS["label_cert"]
                                           + bad[:56], bad[56:]))
        # Under the batch label the same bytes do not verify.
        self.assertFalse(pv.verify(batch_pub, pv.LABELS["label_batch"]
                                   + raw[:56], raw[56:]))

    def test_rejections(self):
        cases = {
            "version 2": dict(version=2),
            "assurance 4": dict(assurance=4),
            "weight-scale profile bit": dict(profiles=0b111),
            "profile bit 3": dict(profiles=0b1001),
            "empty profile set": dict(profiles=0),
            "equipment 0": dict(equipment_type=0),
            "equipment 5": dict(equipment_type=5),
            "issuer key id length": dict(issuer_key_id=bytes(7)),
            "uncompressed prefix": dict(public_key=b"\x04" + bytes(32)),
            "key length": dict(public_key=bytes(64)),
        }
        for name, kw in cases.items():
            with self.subTest(case=name), self.assertRaises(MalformedError):
                make_cert(**kw)
        for name, kw in {"batch hw revision": dict(hw_revision=1),
                         "batch equipment 9": dict(equipment_type=9)}.items():
            with self.subTest(case=name), self.assertRaises(MalformedError):
                make_batch(**kw)
        make_batch(equipment_type=0, model=0)       # 0 = any, accepted
        self.assertEqual(make_cert(equipment_type=4, profiles=0x04)
                         .equipment_type, pv.CLASS_WEIGHT_SCALE)

    def test_off_curve_and_wrong_length_decode(self):
        raw = bytearray(CERT.encode())
        # x = p - 1 has no square root on P-256 (or is >= p): find an x that
        # fails decompression.
        for x in range(1, 50):
            candidate = b"\x02" + x.to_bytes(32, "big")
            try:
                p256.decode_compressed(candidate)
            except p256.InvalidPointError:
                break
        raw[23:56] = candidate
        with self.assertRaises(MalformedError):
            pv.Certificate.decode(bytes(raw))
        raw[23:56] = b"\x02" + p256.P.to_bytes(32, "big")
        with self.assertRaises(MalformedError):
            pv.Certificate.decode(bytes(raw))
        with self.assertRaises(MalformedError):
            pv.Certificate.decode(CERT.encode()[:119])
        with self.assertRaises(MalformedError):
            pv.Certificate.decode(CERT.encode() + b"\x00")

    def test_batch_empty_profile_set_is_malformed_r8(self):
        with self.assertRaises(MalformedError):
            make_batch(profiles=0)
        raw = bytearray(make_batch().signed_by(KEYS["root"]).encode())
        raw[15] = 0
        with self.assertRaises(MalformedError):
            pv.Certificate.decode(bytes(raw), batch=True)
        make_batch(profiles=0b010)


# ── Settings record and manifest ────────────────────────────────────────────


class TestManifest(unittest.TestCase):
    def test_round_trips(self):
        m = manifest()
        raw = m.encode()
        self.assertEqual(len(raw), 54)
        self.assertEqual(pv.Manifest.decode(raw), m)
        self.assertEqual(len(m.settings.encode()), 19)
        self.assertEqual(raw[31:50], m.settings.encode())
        self.assertEqual(raw[50:54], bytes(4))
        neg = manifest(vouch=0x1F)
        self.assertEqual(pv.Manifest.decode(neg.encode()), neg)
        relayed = manifest(source=8, upstream=2)
        self.assertEqual(pv.Manifest.decode(relayed.encode()), relayed)

    def test_treadmill_round_trip(self):
        m = pv.Manifest(cls=3, vouch=0, source=10, upstream=0, boot_counter=1,
                        statement_counter=2, firmware=gen.FIRMWARE, tick=3,
                        accumulator=4, sibling=pv.NO_SIBLING,
                        settings=gen.treadmill_settings())
        self.assertEqual(pv.Manifest.decode(m.encode()), m)

    def test_settings_field_encodings(self):
        s = settings(dev_norm=-5, epoch_ref_dev_norm=-128, cal_over_air=1,
                     cal_method=4, cal_age=0xFFFF)
        raw = s.encode()
        self.assertEqual(raw[10], 0xFB)
        self.assertEqual(raw[12], 0x80)
        self.assertEqual(raw[7], 0b00110011)
        self.assertEqual(raw[6], (2 << 2) | (2 << 4))
        self.assertEqual(pv.SettingsRecord.decode(raw, 1), s)

    def test_manifest_rejections(self):
        cases = {
            "class 0": dict(cls=0),
            "class 5": dict(cls=5),
            "vouch bit 5": dict(vouch=0x20),
            "vouch bit 7": dict(vouch=0x80),
            "source 0": dict(source=0),
            "source 11": dict(source=11),
            "power-meter source on a trainer": dict(source=3),
            "treadmill source on a trainer": dict(source=9),
            "upstream 3": dict(source=8, upstream=3),
            "relayed with upstream 0": dict(source=8, upstream=0),
            "not relayed with upstream 1": dict(source=1, upstream=1),
        }
        for name, kw in cases.items():
            with self.subTest(case=name), self.assertRaises(MalformedError):
                manifest(**kw)
        with self.assertRaises(MalformedError):
            manifest(settings=pv._replace(gen.treadmill_settings(), cls=1),
                     cls=2, source=3)

    def test_manifest_decode_rejections(self):
        raw = manifest().encode()
        for name, (off, value) in {
                "class 4": (0, 4), "class 0": (0, 0), "class 255": (0, 255),
                "source bits 7..6": (2, 0x41), "class tail": (52, 1),
                "vouch bit 6": (1, 0x40)}.items():
            bad = bytearray(raw)
            bad[off] = value
            with self.subTest(case=name), self.assertRaises(MalformedError):
                pv.Manifest.decode(bytes(bad))
        with self.assertRaises(MalformedError):
            pv.Manifest.decode(raw[:53])

    def test_settings_rejections(self):
        cases = {
            "reported kind 3": dict(reported_kind=3),
            "crank 0xFE": dict(crank_length=0xFE, field_status=(0, 2, 0, 0)),
            "status value 3": dict(field_status=(3, 2, 2, 0)),
            "status field 3": dict(field_status=(0, 2, 2, 1)),
            "calibration method 5": dict(cal_method=5),
            "dev_norm range": dict(dev_norm=128),
        }
        for name, kw in cases.items():
            with self.subTest(case=name), self.assertRaises(MalformedError):
                settings(**kw)
        raw = bytearray(settings().encode())
        raw[7] |= 0x40
        with self.assertRaises(MalformedError):
            pv.SettingsRecord.decode(bytes(raw), 1)

    def test_settings_rules_r9(self):
        for name, kw in {
                "cal age 0x7FFF": dict(cal_age=0x7FFF),
                "gain sentinel under status 0": dict(left_gain=0xFFFF),
                "status 2 over a real gain": dict(right_gain=10000),
                "crank status 2 with a value": dict(crank_length=100),
                "crank sentinel under status 1": dict(
                    field_status=(0, 2, 1, 0))}.items():
            with self.subTest(case=name), self.assertRaises(MalformedError):
                settings(**kw)
        raw = bytearray(settings().encode())
        raw[8:10] = (0x7FFF).to_bytes(2, "little")
        with self.assertRaises(MalformedError):
            pv.SettingsRecord.decode(bytes(raw), 1)
        tread = gen.treadmill_settings()
        for kw in (dict(dev_norm_threshold=4), dict(dev_norm=0),
                   dict(epoch_ref_dev_norm=0),
                   dict(right_gain=10000, field_status=(0, 0, 2, 0)),
                   dict(crank_length=100, field_status=(0, 2, 0, 0))):
            with self.subTest(treadmill=kw), self.assertRaises(MalformedError):
                pv._replace(tread, **kw)
        # Accepted: the saturated values, both clocks, and agreeing pairs.
        settings(cal_age=0x7FFE)
        settings(cal_age=0xFFFE)
        settings(cal_age=0x0000)
        settings(right_gain=9000, field_status=(1, 1, 2, 0))
        settings(left_gain=0xFFFF, field_status=(2, 2, 2, 0))
        settings(crank_length=0, field_status=(0, 2, 1, 0))
        pv._replace(tread, left_gain=10500, field_status=(1, 2, 2, 0))


# ── Statements ──────────────────────────────────────────────────────────────


def signed_plain(m=None):
    m = m or manifest()
    tbs = pv.tbs_plain(CHASH, SERVING, NONCE, m)
    return pv.PlainStatement(m, pv.sign(KEYS["device"], tbs)), tbs


def signed_open(m=None, slot=0, t_code=3):
    m = m or manifest()
    tbs = pv.tbs_open(CHASH, SERVING, VER_XY, CTX, m, EPH, slot, t_code)
    return pv.OpeningStatement(m, EPH, slot, t_code,
                               pv.sign(KEYS["device"], tbs)), tbs


TAIL = pv.CloseTail(1, 123456, -3, 7, 0, 0)
OPEN_HASH = bytes(range(32))


def signed_close(m=None, tail=TAIL):
    m = m or manifest()
    tbs = pv.tbs_close(CHASH, SERVING, OPEN_HASH, m, tail)
    return pv.CloseStatement(m, tail, pv.sign(KEYS["device"], tbs)), tbs


class TestStatements(unittest.TestCase):
    def test_tbs_lengths_and_layout(self):
        _, tbs = signed_plain()
        self.assertEqual(len(tbs), 140)
        self.assertEqual(tbs[:32], pv.LABELS["label_stmt"])
        self.assertEqual(tbs[32:64], CHASH)
        self.assertEqual(tbs[64:68], SERVING.encode())
        self.assertEqual(tbs[68:70], b"\x00\x02")
        self.assertEqual(tbs[70:86], NONCE)
        self.assertEqual(tbs[86:140], manifest().encode())
        _, tbs = signed_open(slot=1, t_code=2)
        self.assertEqual(len(tbs), 237)
        self.assertEqual(tbs[:32], pv.LABELS["label_stmt"])
        self.assertEqual(tbs[32:64], CHASH)
        self.assertEqual(tbs[64:68], SERVING.encode())
        self.assertEqual(tbs[68:70], b"\x01\x04")
        self.assertEqual(tbs[70:134], VER_XY)
        self.assertEqual(tbs[134:149], CTX)
        self.assertEqual(tbs[149:203], manifest().encode())
        self.assertEqual(tbs[203:236], EPH)
        self.assertEqual(tbs[236], 1 | (2 << 1))
        _, tbs = signed_close()
        self.assertEqual(len(tbs), 165)
        self.assertEqual(tbs[:32], pv.LABELS["label_close"])
        self.assertEqual(tbs[32:64], CHASH)
        self.assertEqual(tbs[64:68], SERVING.encode())
        self.assertEqual(tbs[68:70], b"\x02\x05")
        self.assertEqual(tbs[70:102], OPEN_HASH)
        self.assertEqual(tbs[102:156], manifest().encode())
        self.assertEqual(tbs[156:165], TAIL.encode())
        self.assertEqual(TAIL.encode(), bytes([1]) + (123456).to_bytes(4,
                         "little") + bytes([0xFD, 7, 0, 0]))

    def test_round_trips_and_sizes(self):
        stmt, _ = signed_plain()
        self.assertEqual(len(stmt.encode()), 118)
        self.assertEqual(pv.decode_statement_object(0, stmt.encode()), stmt)
        opening, _ = signed_open(slot=1, t_code=2)
        self.assertEqual(len(opening.encode()), 152)
        self.assertEqual(pv.decode_statement_object(1, opening.encode()),
                         opening)
        close, _ = signed_close()
        self.assertEqual(len(close.encode()), 127)
        self.assertEqual(pv.decode_statement_object(2, close.encode()), close)
        with self.assertRaises(MalformedError):
            pv.decode_statement_object(3, close.encode())
        with self.assertRaises(MalformedError):
            pv.PlainStatement.decode(stmt.encode()[:-1])

    def test_negative_labels(self):
        m = manifest(vouch=0x04)
        _, tbs = signed_plain(m)
        self.assertEqual(tbs[:32], pv.LABELS["label_stmt_neg"])
        _, tbs = signed_open(m)
        self.assertEqual(tbs[:32], pv.LABELS["label_stmt_neg"])
        _, tbs = signed_close(m, pv._replace(TAIL, vouch_since_open=0x04))
        self.assertEqual(tbs[:32], pv.LABELS["label_close_neg"])
        _, tbs = signed_close(manifest(),
                              pv._replace(TAIL, vouch_since_open=0x10))
        self.assertEqual(tbs[:32], pv.LABELS["label_close_neg"])

    def test_negative_statement_fails_closed_under_positive_label(self):
        m = manifest(vouch=0x01)
        stmt, tbs = signed_plain(m)
        positive = pv.LABELS["label_stmt"] + tbs[32:]
        self.assertTrue(pv.verify(DEVICE_PUB, tbs, stmt.signature))
        self.assertFalse(pv.verify(DEVICE_PUB, positive, stmt.signature))

    def _assert_every_byte_matters(self, tbs, signature):
        for off in range(len(tbs)):
            if off % 7 and off not in (0, len(tbs) - 1):
                continue    # every 7th byte plus both ends: covers each field
            with self.subTest(offset=off):
                self.assertFalse(pv.verify(DEVICE_PUB, flip(tbs, off),
                                           signature))

    def test_plain_every_signed_field_flipped_breaks_the_signature(self):
        stmt, tbs = signed_plain()
        self.assertTrue(pv.verify(DEVICE_PUB, tbs, stmt.signature))
        fields = {"label": 0, "cert_hash": 32, "channel": 64, "txtype": 67,
                  "subtype": 68, "op": 69, "nonce": 70, "nonce last": 85,
                  "class": 86, "vouch": 87, "source": 88, "boot": 89,
                  "counter": 93, "firmware": 97, "tick": 105, "acc": 109,
                  "sibling": 113, "settings": 117, "epoch": 130,
                  "first affected": 132, "tail": 136}
        for name, off in fields.items():
            with self.subTest(field=name):
                self.assertFalse(pv.verify(DEVICE_PUB, flip(tbs, off),
                                           stmt.signature))
        self._assert_every_byte_matters(tbs, stmt.signature)

    def test_open_every_signed_field_flipped_breaks_the_signature(self):
        opening, tbs = signed_open()
        self.assertTrue(pv.verify(DEVICE_PUB, tbs, opening.signature))
        fields = {"subtype": 68, "op": 69, "verifier key": 70,
                  "verifier key y": 133, "context": 134, "context last": 148,
                  "manifest": 149, "eph key": 203, "eph key last": 235,
                  "session byte": 236}
        for name, off in fields.items():
            with self.subTest(field=name):
                self.assertFalse(pv.verify(DEVICE_PUB, flip(tbs, off),
                                           opening.signature))
        self._assert_every_byte_matters(tbs, opening.signature)

    def test_close_every_signed_field_flipped_breaks_the_signature(self):
        close, tbs = signed_close()
        self.assertTrue(pv.verify(DEVICE_PUB, tbs, close.signature))
        fields = {"open hash": 70, "manifest": 102, "slot": 156,
                  "close time": 157, "low": 161, "high": 162, "flags": 163,
                  "vouch since open": 164}
        for name, off in fields.items():
            with self.subTest(field=name):
                self.assertFalse(pv.verify(DEVICE_PUB, flip(tbs, off),
                                           close.signature))
        self._assert_every_byte_matters(tbs, close.signature)

    def test_subtypes_cannot_stand_in_for_one_another(self):
        stmt, tbs = signed_plain()
        as_close = tbs[:68] + b"\x02\x05" + tbs[70:]
        self.assertFalse(pv.verify(DEVICE_PUB, as_close, stmt.signature))

    def test_session_byte_and_tail_reserved_bits(self):
        opening, _ = signed_open()
        raw = bytearray(opening.encode())
        raw[87] |= 0x08
        with self.assertRaises(MalformedError):
            pv.OpeningStatement.decode(bytes(raw))
        close, _ = signed_close()
        for off, bit in ((54, 0x02), (61, 0x80)):
            raw = bytearray(close.encode())
            raw[off] |= bit
            with self.subTest(off=off), self.assertRaises(MalformedError):
                pv.CloseStatement.decode(bytes(raw))
        raw = bytearray(close.encode())
        raw[62] = 0x20
        with self.assertRaises(MalformedError):
            pv.CloseStatement.decode(bytes(raw))
        with self.assertRaises(MalformedError):
            pv.OpeningStatement(manifest(), EPH, 0, 4, bytes(64))
        with self.assertRaises(MalformedError):
            pv.OpeningStatement(manifest(), EPH, 2, 0, bytes(64))

    def test_close_tail_rules_r10(self):
        for kw in (dict(dev_norm_low=-128), dict(dev_norm_high=-128),
                   dict(dev_norm_low=9),
                   dict(dev_norm_low=-128, dev_norm_high=-128)):
            with self.subTest(kw=kw), self.assertRaises(MalformedError):
                pv._replace(TAIL, **kw)
        close, _ = signed_close()
        raw = bytearray(close.encode())
        raw[59], raw[60] = 9, 2                     # lowest above highest
        with self.assertRaises(MalformedError):
            pv.CloseStatement.decode(bytes(raw))
        with self.assertRaises(MalformedError):
            pv.tbs_close(CHASH, SERVING, OPEN_HASH, manifest(vouch=1), TAIL)
        with self.assertRaises(MalformedError):
            pv.CloseStatement(manifest(vouch=0x03),
                              pv._replace(TAIL, vouch_since_open=0x01),
                              bytes(64))
        # Accepted: never available with the flag, equal ends, a superset.
        pv._replace(TAIL, dev_norm_low=-128, dev_norm_high=-128,
                    dev_norm_was_unavailable=1)
        pv._replace(TAIL, dev_norm_low=4, dev_norm_high=4)
        pv._replace(TAIL, dev_norm_was_unavailable=1)
        pv.tbs_close(CHASH, SERVING, OPEN_HASH, manifest(vouch=1),
                     pv._replace(TAIL, vouch_since_open=0x05))

    def test_tbs_open_refuses_bad_keys(self):
        with self.assertRaises(MalformedError):
            pv.tbs_open(CHASH, SERVING, bytes(64), CTX, manifest(), EPH, 0, 3)
        with self.assertRaises(MalformedError):
            pv.tbs_open(CHASH, SERVING, VER_XY, CTX, manifest(),
                        b"\x05" + EPH[1:], 0, 3)


# ── Session keys ────────────────────────────────────────────────────────────


class TestSessionKeys(unittest.TestCase):
    def test_both_sides_derive_the_same_keys(self):
        opening, tbs = signed_open()
        open_hash = pv.statement_hash(tbs)
        z1 = pv.ecdh_device(KEYS["device-ephemeral"], VER_XY)
        z2 = pv.ecdh_verifier(KEYS["verifier-ephemeral"], EPH)
        self.assertEqual(z1, z2)
        keys = pv.derive_session_keys(z1, open_hash)
        okm = p256.hkdf(z1, salt=pv.LABELS["label_kdf"], info=open_hash,
                        length=32)
        self.assertEqual(keys.okm, okm)
        self.assertEqual(keys.k_d2v + keys.k_v2d, okm)
        self.assertNotEqual(keys.k_d2v, keys.k_v2d)

    def test_malleated_signature_gives_the_same_keys(self):
        opening, tbs = signed_open()
        s = int.from_bytes(opening.signature[32:], "big")
        other = opening.signature[:32] + (p256.N - s).to_bytes(32, "big")
        self.assertTrue(pv.verify(DEVICE_PUB, tbs, other))
        self.assertEqual(pv.statement_hash(tbs), pv.statement_hash(
            pv._replace(opening, signature=other).tbs(CHASH, SERVING, VER_XY,
                                                       CTX)))

    def test_lengths(self):
        with self.assertRaises(MalformedError):
            pv.derive_session_keys(bytes(31), bytes(32))
        with self.assertRaises(MalformedError):
            pv.ecdh_device(1, bytes(64))


# ── MAC inputs, tags and session pages ──────────────────────────────────────

KEY = bytes(range(16))


class TestMacInputs(unittest.TestCase):
    SAMPLES = [
        pv.CheckpointInput(1, 1008, 3, 0xDEADBEEF, 0x1234),
        pv.StateInput(0, 77, 9),
        pv.TChangeInput(1, 1016, 2, 0, 0, 5),
        pv.TChangeInput(0, 1016, 3, 0, 0, 0),
        pv.TChangeInput(0, 1016, 2, 1, 0, 6),
        pv.TChangeInput(0, 1100, 2, 0, 3, 0xFFFFFFFF),
        pv.EchoInput(1, 3, 0x12345678),
        pv.FinalInput(0, 4, 0x01020304, 0xA0B0C0D0, 0xFFFF),
        pv.ControlInput(0, 1, 0, 1),
        pv.ControlInput(2, 0, 3, 0xFFFFFFFE),
    ]

    def test_lengths_and_round_trip(self):
        lengths = {pv.CheckpointInput: 15, pv.StateInput: 10,
                   pv.TChangeInput: 15, pv.EchoInput: 12, pv.FinalInput: 18,
                   pv.ControlInput: 9}
        for m in self.SAMPLES:
            raw = m.encode()
            with self.subTest(m=m):
                self.assertEqual(len(raw), lengths[type(m)])
                self.assertEqual(raw[0], 0x07)
                self.assertEqual(raw[1], 0x06 if isinstance(m, pv.ControlInput)
                                 else 0x05)
                self.assertEqual(pv.decode_mac_input(raw), m)

    def test_exact_layouts(self):
        self.assertEqual(pv.CheckpointInput(1, 8, 3, 1, 2).encode(),
                         bytes.fromhex("070500010800000003010000000200"))
        self.assertEqual(pv.ControlInput(2, 1, 1, 0x0102).encode(),
                         bytes.fromhex("070602010102010000"))

    def test_rejections(self):
        cases = [
            lambda: pv.CheckpointInput(2, 8, 3, 1, 2),
            lambda: pv.CheckpointInput(0, 8, 4, 1, 2),
            lambda: pv.CheckpointInput(0, 9, 3, 1, 2),     # off the T grid
            lambda: pv.TChangeInput(0, 1, 2, 0, 4, 0xFFFFFFFF),
            lambda: pv.TChangeInput(0, 1, 2, 1, 1, 0xFFFFFFFF),
            lambda: pv.TChangeInput(0, 1, 2, 0, 1, 5),
            lambda: pv.TChangeInput(0, 1, 2, 0, 0, 0xFFFFFFFF),
            lambda: pv.TChangeInput(0, 1, 2, 1, 0, 0),     # refused start
            lambda: pv.TChangeInput(0, 1, 2, 2, 0, 3),
            lambda: pv.EchoInput(0, 0, 1),
            lambda: pv.FinalInput(0, 0xFFFFFFFF, 1, 1, 1),
            lambda: pv.ControlInput(0, 0, 0, 0),
            lambda: pv.ControlInput(4, 0, 0, 1),
        ]
        for i, case in enumerate(cases):
            with self.subTest(case=i), self.assertRaises(MalformedError):
                case()
        with self.assertRaises(SpareSubOpError):
            pv.ControlInput(3, 0, 0, 1)
        for raw in (bytes.fromhex("0605000108000000030100000002"),
                    bytes.fromhex("070700"), bytes.fromhex("070505000000"),
                    pv.StateInput(0, 1, 1).encode() + b"\x00"):
            with self.subTest(raw=raw.hex()), self.assertRaises(MalformedError):
                pv.decode_mac_input(raw)

    def test_tag_is_full_cmac_and_ant_keeps_the_prefix(self):
        m = self.SAMPLES[0]
        self.assertEqual(pv.full_tag(KEY, m), radiant_crypto.cmac(KEY, m.encode()))
        self.assertEqual(pv.ant_tag(KEY, m), pv.full_tag(KEY, m)[:4])
        self.assertEqual(len(pv.full_tag(KEY, m)), 16)


class TestSessionPages(unittest.TestCase):
    def test_checkpoint_page(self):
        m = pv.CheckpointInput(1, 1008, 3, 0x0001ABCD, 0x0003)
        page = pv.checkpoint_page(KEY, m)
        self.assertEqual(page[0], 0xF5)
        self.assertEqual(page[1], (1 << 6) | (1 << 5) | (126 & 0x1F))
        self.assertEqual(page[2:4], bytes([0xCD, 0xAB]))
        self.assertEqual(page[4:8], pv.ant_tag(KEY, m))
        dec = pv.decode_session_page(page)
        self.assertIsInstance(dec, pv.CheckpointPage)
        self.assertEqual((dec.slot, dec.epoch_bits, dec.index_bits,
                          dec.accumulator_bits), (1, 1, 30, 0xABCD))
        self.assertEqual(dec.encode(), page)

    def test_notice_pages(self):
        cases = [
            (pv.StateInput(1, 0x12345, 0x47),
             {"epoch_bits": 0x07, "eff_tick_bits": 0x12345 & 0x3FFF}),
            (pv.TChangeInput(0, 0x4005, 2, 1, 0, 9),
             {"refused": 1, "granted_t_code": 2, "end_reason": 0,
              "eff_tick_bits": 5}),
            (pv.TChangeInput(0, 7, 3, 0, 2, 0xFFFFFFFF),
             {"refused": 0, "granted_t_code": 3, "end_reason": 2,
              "eff_tick_bits": 7}),
            (pv.EchoInput(1, 13, 0x7FFFF),
             {"counter_bits": 5, "device_time_bits": 0x1FFFF}),
            (pv.FinalInput(0, 4, 1, 0x12345, 0x1F),
             {"epoch_bits": 0xF, "accumulator_bits": 0x2345}),
        ]
        for m, expected in cases:
            page = pv.notice_page(KEY, m)
            dec = pv.decode_session_page(page)
            with self.subTest(m=m):
                self.assertIsInstance(dec, pv.NoticePage)
                self.assertEqual(page[1] & 0x80, 0x80)
                self.assertEqual(dec.slot, m.slot)
                self.assertEqual(dec.fields, expected)
                self.assertEqual(dec.tag, pv.ant_tag(KEY, m))
                self.assertEqual(dec.encode(), page)

    def test_page_classes_refuse_values_that_spill(self):
        for make in (lambda: pv.CheckpointPage(2, 0, 0, 0, bytes(4)),
                     lambda: pv.CheckpointPage(0, 2, 0, 0, bytes(4)),
                     lambda: pv.CheckpointPage(0, 0, 32, 0, bytes(4)),
                     lambda: pv.CheckpointPage(0, 0, 0, 1 << 16, bytes(4)),
                     lambda: pv.CheckpointPage(0, 0, 0, 0, bytes(5)),
                     lambda: pv.NoticePage(0, 4, 0, bytes(4)),
                     lambda: pv.NoticePage(0, 0, 1 << 20, bytes(4)),
                     lambda: pv.NoticePage(0, 0, 0, bytes(3)),
                     lambda: pv.ResponseFrame(0, 0, 32, bytes(6)),
                     lambda: pv.ResponseFrame(4, 0, 0, bytes(6)),
                     lambda: pv.ResponseFrame(0, 2, 0, bytes(6)),
                     lambda: pv.ResponseFrame(0, 0, 0, bytes(5))):
            with self.assertRaises(MalformedError):
                make()

    def test_reserved_end_reason_and_wrong_page(self):
        page = bytes([0xF5, 0x80 | (1 << 4) | 0x1, 0, 0, 1, 2, 3, 4])
        with self.assertRaises(pv.ReservedNoticeError) as ctx:
            pv.decode_session_page(page)
        # Not evaluated, no charge: not a MalformedError (12.1.9).
        self.assertNotIsInstance(ctx.exception, MalformedError)
        with self.assertRaises(MalformedError):
            pv.decode_session_page(bytes([0xF6]) + page[1:])
        with self.assertRaises(MalformedError):
            pv.decode_session_page(page[:7])


# ── Request frames ──────────────────────────────────────────────────────────


class TestSuites(unittest.TestCase):
    """ADR 0030: the suite byte, the per-suite labels and the selector."""

    def test_suite_1_labels_are_the_table_and_others_carry_byte_31(self):
        for name in pv.LABEL_TEXTS:
            with self.subTest(label=name):
                self.assertEqual(pv.LABELS[name][31], 0)
                self.assertEqual(pv.suite_label(name, pv.SUITE_P256),
                                 pv.LABELS[name])
                self.assertEqual(pv.suite_label(name, pv.SUITE_DEFAULT),
                                 pv.LABELS[name])
                other = pv.suite_label(name, 0xF0)
                if name == "label_kdf":
                    self.assertEqual(other, pv.LABELS[name])
                else:
                    self.assertEqual(other[:31], pv.LABELS[name][:31])
                    self.assertEqual(other[31], 0xF0)

    def test_certificate_suite_byte(self):
        raw = bytearray(CERT.encode())
        self.assertEqual(raw[0], pv.SUITE_P256)
        for suite in (0x00, 0x02, 0xEF, 0xF0, 0xFE, 0xFF):
            raw[0] = suite
            with self.subTest(suite=suite), \
                    self.assertRaises(pv.MalformedError) as cm:
                pv.Certificate.decode(bytes(raw))
            if suite in pv.SUITE_EXPERIMENTAL:
                self.assertIn("experimental", str(cm.exception))

    def test_selectors(self):
        self.assertEqual(pv.get_cert_payload(), bytes(5))
        self.assertEqual(pv.get_statement_payload(NONCE), bytes(4) + NONCE)
        for sel in (pv.SUITE_DEFAULT, pv.SUITE_P256):
            self.assertEqual(pv.decode_get_cert_payload(
                pv.get_cert_payload(sel)), sel)
            self.assertEqual(pv.decode_get_statement_payload(
                pv.get_statement_payload(NONCE, sel)), NONCE)
        for sel in (0x02, 0xF0, 0xFF):
            with self.subTest(sel=sel):
                with self.assertRaises(pv.MalformedError):
                    pv.decode_get_cert_payload(pv.get_cert_payload(sel))
                with self.assertRaises(pv.MalformedError):
                    pv.decode_get_statement_payload(
                        pv.get_statement_payload(NONCE, sel))
                # A device holding that suite serves it.
                self.assertEqual(pv.decode_get_cert_payload(
                    pv.get_cert_payload(sel), suites={sel}), sel)
        with self.assertRaises(pv.MalformedError):
            pv.decode_get_cert_payload(bytes([0, 0, 0, 0, 1]))
        with self.assertRaises(pv.MalformedError):
            pv.decode_get_statement_payload(bytes([0, 0, 1, 0]) + NONCE)


class TestLargeObjects(unittest.TestCase):
    """12.3.16: the descriptor, segment bursts, reassembly and repair. The
    bytes are built here from the spec text, as the firmware's ztest
    (radiant/tests/src/test_prov_lobj.c) builds its own."""

    def burst(self, kind, toggle, idx, olen, data):
        body = data + bytes(-len(data) % 8)
        return bytes([(kind << 6) | (toggle << 5), idx]) + \
            olen.to_bytes(2, "little") + len(data).to_bytes(2, "little") + \
            bytes(2) + body

    def test_descriptor(self):
        raw = bytes([0x00, 0x20, 32, 66, 0x00, 0x10, 0x34, 0x12, 0x0B, 0x0D,
                     0, 0])
        d = pv.LargeObjectDescriptor.decode(raw)
        self.assertEqual((d.length, d.segments, d.rf, d.period),
                         (8192, 32, 66, 4096))
        self.assertEqual(d.channel_id, bytes([0x34, 0x12, 0x0B, 0x0D]))
        self.assertEqual(d.encode(), raw)
        for bad in (bytes([190, 0, 1]) + raw[3:],          # fits the pages
                    raw[:2] + bytes([31]) + raw[3:],         # wrong count
                    raw[:11] + b"\x01",                       # reserved
                    bytes([0x01, 0x40, 64]) + raw[3:]):      # > 16 KB
            with self.subTest(bad=bad.hex()), \
                    self.assertRaises(pv.MalformedError):
                pv.LargeObjectDescriptor.decode(bad)

    def test_get_segments_payload(self):
        self.assertEqual(pv.get_segments_payload(pv.KIND_CERT, 1, 3, 0x000005),
                         bytes([0x20, 3, 5, 0, 0]))
        for args in ((pv.KIND_STATUS, 0, 0, 1), (0, 0, 64, 1), (0, 0, 0, 0),
                     (0, 0, 0, 1 << 24)):
            with self.subTest(args=args), self.assertRaises(pv.MalformedError):
                pv.get_segments_payload(*args)

    def test_reassembly_through_loss(self):
        obj = bytes((i * 7 + (i >> 8)) & 0xFF for i in range(2500))
        d = pv.LargeObjectDescriptor(2500, 10, 66, 4096, bytes(4))
        a = pv.LargeObjectAssembler(pv.KIND_STATEMENT, 0, d)
        segs = [obj[i:i + 256] for i in range(0, 2500, 256)]
        self.assertEqual(len(segs[-1]), 196)
        for i, s in enumerate(segs):
            if i % 3 != 1:
                self.assertTrue(a.feed(self.burst(1, 0, i, 2500, s)))
        self.assertEqual(a.missing(), [1, 4, 7])
        self.assertEqual(a.requests(),
                         [pv.get_segments_payload(1, 0, 1, 0b1001001)])
        # Bursts that disagree with the descriptor are discarded whole.
        self.assertFalse(a.feed(self.burst(1, 1, 1, 2500, segs[1])))
        self.assertFalse(a.feed(self.burst(1, 0, 1, 2600, segs[1])))
        self.assertFalse(a.feed(self.burst(1, 0, 1, 2500, segs[1][:100])))
        self.assertFalse(a.feed(self.burst(1, 0, 10, 2500, segs[1])))
        self.assertFalse(a.feed(self.burst(1, 0, 1, 2500, segs[1])[:-8]))
        with self.assertRaises(pv.MalformedError):
            a.object()
        for i in (1, 4, 7):
            self.assertTrue(a.feed(self.burst(1, 0, i, 2500, segs[i])))
        self.assertTrue(a.done())
        self.assertEqual(a.object(), obj)
        # A repeat of a held segment must match it; a differing one is
        # refused and the first copy stays.
        self.assertTrue(a.feed(self.burst(1, 0, 4, 2500, segs[4])))
        self.assertFalse(a.feed(self.burst(1, 0, 4, 2500, bytes(256))))
        self.assertEqual(a.object(), obj)

    def test_feed_segment_is_carriage_neutral(self):
        # The entry point a BLE kind-5 receiver uses: no ANT header, the
        # same range, length and first-copy-wins rules as feed().
        obj = bytes((i * 5) & 0xFF for i in range(600))
        d = pv.LargeObjectDescriptor(600, 3, 66, 4096, bytes(4))
        a = pv.LargeObjectAssembler(pv.KIND_CERT, 1, d)
        segs = [obj[0:256], obj[256:512], obj[512:600]]
        self.assertFalse(a.feed_segment(3, segs[2]))          # past the object
        self.assertFalse(a.feed_segment(2, segs[1]))          # wrong length
        self.assertFalse(a.feed_segment(-1, segs[0]))
        self.assertTrue(a.feed_segment(0, segs[0]))
        self.assertTrue(a.feed_segment(0, bytearray(segs[0])))  # same copy
        self.assertFalse(a.feed_segment(0, bytes(256)))       # differing
        self.assertEqual(a.missing(), [1, 2])
        # The ANT path ends in the same store.
        self.assertTrue(a.feed(self.burst(0, 1, 1, 600, segs[1])))
        self.assertTrue(a.feed_segment(2, segs[2]))
        self.assertEqual(a.object(), obj)

    def test_descriptor_constructor_checks(self):
        for length, nseg in ((2500, 3), (190, 1), (16385, 65)):
            with self.subTest(length=length), \
                    self.assertRaises(pv.MalformedError):
                pv.LargeObjectDescriptor(length, nseg, 66, 4096, bytes(4))

    def test_requests_split_at_24(self):
        d = pv.LargeObjectDescriptor(16384, 64, 66, 4096, bytes(4))
        a = pv.LargeObjectAssembler(pv.KIND_CERT, 0, d)
        reqs = a.requests()
        self.assertEqual([r[1] for r in reqs], [0, 24, 48])
        self.assertEqual(reqs[2][2:], (0xFFFF).to_bytes(3, "little"))

    def test_op_6_is_not_a_production_op(self):
        self.assertNotIn(pv.OP_GET_SEGMENTS, pv.OPS)


class TestRequests(unittest.TestCase):
    def test_frame_layout(self):
        (frame,) = pv.split_request(pv.OP_GET_CERT, 5, pv.get_cert_payload())
        self.assertEqual(frame, bytes([0xF6, 0x00, 0x15, 0, 0, 0, 0, 0]))
        frames = pv.split_request(pv.OP_GET_STATEMENT, 2,
                                  pv.get_statement_payload(NONCE))
        self.assertEqual([f[1] for f in frames], [0x03, 0x13, 0x23, 0x33])
        self.assertEqual(frames[3][3:8], NONCE[11:16])

    def test_round_trip_every_op(self):
        payloads = {
            pv.OP_GET_CERT: pv.get_cert_payload(),
            pv.OP_GET_STATEMENT: pv.get_statement_payload(NONCE),
            pv.OP_RESEND: pv.Resend(pv.KIND_CLOSE, 1, 1, 0x80000001).payload(),
            pv.OP_OPEN_SESSION: pv.OpenSession(VER_XY, 2, CTX).payload(),
            pv.OP_SESSION_CTL: pv.SessionCtl(1, 2, 3, 5, b"abcd").payload(),
        }
        for op, payload in payloads.items():
            frames = pv.split_request(op, 7, payload)
            self.assertEqual(len(frames), pv.OPS[op][1])
            shuffled = list(reversed(frames)) + frames[:1]   # duplicate too
            with self.subTest(op=op):
                self.assertEqual(pv.join_request(shuffled), (op, 7, payload))
                decoded = pv.decode_request(op, payload)
                if op == pv.OP_GET_STATEMENT:
                    self.assertEqual(decoded, NONCE)
                elif op != pv.OP_GET_CERT:
                    self.assertEqual(decoded.payload(), payload)

    def test_open_session_last_frame_carries_context_bytes_10_to_14(self):
        frames = pv.split_request(pv.OP_OPEN_SESSION, 1,
                                  pv.OpenSession(VER_XY, 3, CTX).payload())
        self.assertEqual(len(frames), 16)
        self.assertEqual(frames[15][3:8], CTX[10:15])

    def test_unknown_ops(self):
        for op in (0, 6, 9, 15):
            frame = bytes([0xF6, 0x00, op << 4, 0, 0, 0, 0, 0])
            with self.subTest(op=op), self.assertRaises(UnknownOpError):
                pv.decode_request_frame(frame)
        with self.assertRaises(UnknownOpError):
            pv.split_request(0, 0, b"")

    def test_count_mismatch_and_merge_rules(self):
        with self.assertRaises(MalformedError):     # GET_CERT claiming 2
            pv.decode_request_frame(bytes([0xF6, 0x01, 0x10, 0, 0, 0, 0, 0]))
        with self.assertRaises(MalformedError):     # OPEN claiming 15
            pv.decode_request_frame(bytes([0xF6, 0x0E, 0x40, 0, 0, 0, 0, 0]))
        with self.assertRaises(MalformedError):     # index 1 of 1 (R5)
            pv.decode_request_frame(bytes([0xF6, 0x10, 0x10, 0, 0, 0, 0, 0]))
        with self.assertRaises(MalformedError):     # index 4 of 4 (R5)
            pv.decode_request_frame(bytes([0xF6, 0x43, 0x20, 0, 0, 0, 0, 0]))
        pv.decode_request_frame(bytes([0xF6, 0x33, 0x20, 0, 0, 0, 0, 0]))
        a = pv.split_request(pv.OP_GET_STATEMENT, 1,
                             pv.get_statement_payload(NONCE))
        b = pv.split_request(pv.OP_GET_STATEMENT, 2,
                             pv.get_statement_payload(NONCE))
        with self.assertRaises(MalformedError):
            pv.join_request(a[:2] + b[2:])
        with self.assertRaises(MalformedError):
            pv.join_request(a[:3])
        changed = bytearray(a[1])
        changed[7] ^= 1
        with self.assertRaises(MalformedError):
            pv.join_request(a + [bytes(changed)])
        with self.assertRaises(MalformedError):
            pv.decode_request_frame(bytes([0xF5]) + a[0][1:])
        with self.assertRaises(MalformedError):
            pv.decode_request_frame(a[0][:7])

    def test_reserved_payload_bits(self):
        with self.assertRaises(MalformedError):
            pv.decode_get_cert_payload(bytes([0, 0, 0, 0, 1]))
        # Byte 0 is the suite selector (ADR 0030): 1 is served, 2 is not.
        self.assertEqual(pv.decode_get_statement_payload(
            bytes([1]) + bytes(19)), bytes(16))
        for raw in (bytes([2]) + bytes(19), bytes([0, 0, 0, 1]) + bytes(16)):
            with self.assertRaises(MalformedError):
                pv.decode_get_statement_payload(raw)
        for bit in range(3):
            raw = pv.Resend(1, 0, 0, 1).payload()
            raw = bytes([raw[0] | (1 << bit)]) + raw[1:]
            with self.subTest(bit=bit), self.assertRaises(MalformedError):
                pv.Resend.decode(raw)
        payload = bytearray(pv.OpenSession(VER_XY, 1, CTX).payload())
        payload[64] |= 0x04
        with self.assertRaises(MalformedError):
            pv.OpenSession.decode(bytes(payload))

    def test_open_session_key_validation(self):
        bad = bytearray(VER_XY)
        bad[63] ^= 1                                # off the curve
        payload = bytes(bad) + b"\x03" + CTX
        with self.assertRaises(MalformedError):
            pv.OpenSession.decode(payload)
        with self.assertRaises(MalformedError):
            pv.OpenSession.decode(bytes(64) + b"\x03" + CTX)
        with self.assertRaises(MalformedError):
            pv.OpenSession(VER_XY, 4, CTX)

    def test_resend(self):
        r = pv.Resend(pv.KIND_STATEMENT, 1, 0, (1 << 3) | (1 << 31))
        self.assertEqual(r.payload(), bytes([0x60, 0x08, 0, 0, 0x80]))
        self.assertEqual(r.frames(), [3, 31])
        # 12.3.3: bits beyond the object's frames are ignored; a mask naming
        # none of them counts as empty.
        self.assertEqual(r.frames_of(20), [3])
        self.assertEqual(r.frames_of(32), [3, 31])
        with self.assertRaises(MalformedError):
            pv.Resend(pv.KIND_STATEMENT, 1, 0, 1 << 25).frames_of(20)
        self.assertEqual(pv.Resend.decode(r.payload()), r)
        self.assertEqual(pv.Resend.decode(bytes([0xF0, 1, 0, 0, 0])).slot, 1)

    def test_resend_rules_r6_r43(self):
        for payload in (bytes([0x80, 1, 0, 0, 0]),   # kind 2 (status)
                        bytes([0x10, 1, 0, 0, 0]),   # slot set, kind 0
                        bytes([0x30, 1, 0, 0, 0]),   # slot set, kind 0, tog 1
                        bytes([0x50, 1, 0, 0, 0]),   # kind 1, slot, H = 0
                        bytes([0x08, 1, 0, 0, 0]),   # H with kind 0
                        bytes([0xC8, 1, 0, 0, 0]),   # H with kind 3
                        bytes([0xD8, 1, 0, 0, 0]),   # H with kind 3, slot 1
                        bytes([0x88, 1, 0, 0, 0]),   # H with kind 2
                        bytes([0x4C, 1, 0, 0, 0]),   # H and reserved bit 2
                        bytes([0x40, 0, 0, 0, 0]),   # empty mask
                        bytes([0x58, 0, 0, 0, 0]),   # empty mask, held open
                        bytes([0xD0, 0, 0, 0, 0])):  # empty mask, close
            with self.subTest(payload=payload.hex()), \
                    self.assertRaises(MalformedError):
                pv.Resend.decode(payload)
        for payload, slot, held in (
                (bytes([0xD0, 1, 0, 0, 0]), 1, 0),    # close, slot 1
                (bytes([0xC0, 0, 0, 0, 0x80]), 0, 0),  # close, slot 0
                (bytes([0x20, 1, 0, 0, 0]), 0, 0),    # certificate, toggle 1
                (bytes([0x58, 1, 0, 0, 0]), 1, 1),    # held opening, slot 1
                (bytes([0x48, 1, 0, 0, 0]), 0, 1),    # held opening, slot 0
                (bytes([0x40, 1, 0, 0, 0]), 0, 0)):   # shared statement
            with self.subTest(payload=payload.hex()):
                r = pv.Resend.decode(payload)
                self.assertEqual((r.slot, r.held_open), (slot, held))
            with self.subTest(payload=payload.hex()):
                self.assertEqual(pv.Resend.decode(payload).payload(), payload)

    def test_session_ctl(self):
        ctl = pv.ControlInput(pv.SUBOP_SET_T, 1, 2, 10)
        payload = pv.SessionCtl.build(KEY, ctl)
        raw = payload.payload()
        self.assertEqual(raw[0], (1 << 7) | (2 << 5) | (2 << 3) | (10 & 7))
        self.assertEqual(raw[1:5], pv.ant_tag(KEY, ctl))
        self.assertEqual(pv.SessionCtl.decode(raw), payload)
        spare = bytes([0x60]) + raw[1:]
        with self.assertRaises(SpareSubOpError):
            pv.SessionCtl.decode(spare)
        self.assertEqual(pv.SessionCtl.decode(spare, allow_spare=True).sub_op, 3)
        # T code on a keepalive is carried, inside the MAC, not rejected.
        self.assertEqual(pv.SessionCtl.decode(bytes([0x18]) + raw[1:]).t_code,
                         3)
        self.assertNotEqual(pv.full_tag(KEY, pv.ControlInput(0, 0, 0, 1)),
                            pv.full_tag(KEY, pv.ControlInput(0, 0, 3, 1)))


# ── Response frames and status ──────────────────────────────────────────────


class TestResponses(unittest.TestCase):
    def objects(self):
        stmt, _ = signed_plain()
        opening, _ = signed_open()
        close, _ = signed_close()
        return [(pv.KIND_CERT, 0, CERT.encode(), 21),
                (pv.KIND_STATEMENT, 0, stmt.encode(), 20),
                (pv.KIND_STATEMENT, 1, opening.encode(), 26),
                (pv.KIND_CLOSE, 2, close.encode(), 22)]

    def test_round_trip_and_frame_counts(self):
        for kind, subtype, obj, count in self.objects():
            frames = pv.split_object(kind, 1, subtype, obj)
            with self.subTest(kind=kind, subtype=subtype):
                self.assertEqual(len(frames), count)
                self.assertEqual(frames[0][1], (kind << 6) | (1 << 5))
                self.assertEqual(frames[0][2:4], bytes([len(obj), subtype]))
                self.assertEqual(frames[0][4:8], obj[:4])
                self.assertEqual(frames[-1][1] & 0x1F, count - 1)
                self.assertEqual(pv.join_object(list(reversed(frames))),
                                 (kind, 1, subtype, obj))

    def test_padding_is_ignored(self):
        # The certificate: 2 + 120 bytes in 21 frames leaves 4 padding bytes.
        kind, subtype, obj, _ = self.objects()[0]
        frames = pv.split_object(kind, 0, subtype, obj)
        self.assertEqual(frames[-1][4:8], bytes(4))
        last = bytearray(frames[-1])
        last[7] = 0xAA
        self.assertEqual(pv.join_object(frames[:-1] + [bytes(last)])[3], obj)

    def test_header_rejections(self):
        kind, subtype, obj, _ = self.objects()[1]
        frames = pv.split_object(kind, 0, subtype, obj)
        for name, (length, sub) in {"subtype 3": (118, 3),
                                    "close subtype in kind 1": (118, 2),
                                    "wrong length": (117, 0)}.items():
            f0 = bytearray(frames[0])
            f0[2], f0[3] = length, sub
            with self.subTest(case=name), self.assertRaises(MalformedError):
                pv.join_object([bytes(f0)] + frames[1:])
        with self.assertRaises(MalformedError):
            pv.join_object(frames[1:])                   # no header
        with self.assertRaises(MalformedError):
            pv.join_object(frames[:-1])                  # incomplete
        extra = pv.ResponseFrame(kind, 0, 25, bytes(6)).encode()
        with self.assertRaises(MalformedError):
            pv.join_object(frames + [extra])
        other = pv.split_object(kind, 1, subtype, obj)
        with self.assertRaises(MalformedError):
            pv.join_object(frames[:5] + other[5:])
        with self.assertRaises(MalformedError):
            pv.split_object(pv.KIND_CLOSE, 0, 1, obj)
        with self.assertRaises(MalformedError):
            pv.split_object(kind, 0, subtype, obj + b"\x00")
        with self.assertRaises(MalformedError):
            pv.join_object([pv.StatusFrame(1, 0x12, 0).encode()])

    def test_status_frames(self):
        for status, detail in ((1, 0), (2, 0), (2, 1), (2, 2), (3, 0),
                               (4, 0), (4, 255)):
            frame = pv.StatusFrame(status, 0x4A, detail)
            raw = frame.encode()
            with self.subTest(status=status, detail=detail):
                self.assertEqual(raw[:5], bytes([0xF6, 0x80, status, 0x4A,
                                                 detail]))
                self.assertEqual(pv.StatusFrame.decode(raw), frame)
        good = pv.StatusFrame(1, 0x10, 0).encode()
        for name, (off, value) in {"status 0": (2, 0), "status 5": (2, 5),
                                   "reserved [5]": (5, 1),
                                   "reserved [7]": (7, 1),
                                   "toggle": (1, 0xA0), "index": (1, 0x81),
                                   "kind 1": (1, 0x40)}.items():
            bad = bytearray(good)
            bad[off] = value
            with self.subTest(case=name), self.assertRaises(MalformedError):
                pv.StatusFrame.decode(bytes(bad))
        # R7: a reserved detail is never sent, and a receiver acts on the
        # status code alone.
        for status, detail in ((1, 1), (3, 2), (2, 3), (2, 255)):
            raw = bytes([0xF6, 0x80, status, 0x12, detail, 0, 0, 0])
            with self.subTest(status=status, detail=detail):
                frame = pv.StatusFrame.decode(raw)
                self.assertEqual(frame.status, status)
                self.assertFalse(frame.detail_known)
                with self.assertRaises(MalformedError):
                    frame.encode()
        self.assertTrue(pv.StatusFrame(4, 0, 200).detail_known)


# ── Revocation list and rollover ────────────────────────────────────────────


ROOT_PUB = pv.compressed_of(KEYS["root"])


def revocation(entries=None, **kw):
    entries = entries if entries is not None else (
        pv.RevocationEntry(1, 100, bytes(range(32))),
        pv.RevocationEntry(3, 101, bytes(8 * [7]) + bytes(24)),
        pv.RevocationEntry(200, 102, bytes(32)),
    )
    args = dict(manufacturer_id=255, sequence=3, issued=99,
                signer_key_id=pv.key_id(ROOT_PUB), entries=entries)
    args.update(kw)
    return pv.RevocationList(**args).signed_by(KEYS["root"])


class TestRevocation(unittest.TestCase):
    def test_round_trip_and_length(self):
        rl = revocation()
        raw = rl.encode()
        self.assertEqual(len(raw), 21 + 3 * 37 + 64)
        self.assertEqual(raw[19:21], b"\x03\x00")
        self.assertEqual(pv.RevocationList.decode(raw), rl)
        self.assertTrue(rl.verify(ROOT_PUB))
        self.assertEqual([e.known for e in rl.entries], [True, True, False])
        empty = revocation(entries=())
        self.assertEqual(pv.RevocationList.decode(empty.encode()), empty)

    def test_length_and_version(self):
        raw = revocation().encode()
        for bad in (raw[:-1], raw + b"\x00", raw[:20]):
            with self.subTest(n=len(bad)), self.assertRaises(MalformedError):
                pv.RevocationList.decode(bad)
        with self.assertRaises(pv.UnsupportedVersionError):
            pv.RevocationList.decode(b"\x02" + raw[1:])

    def test_every_signed_field_flipped_breaks_the_signature(self):
        raw = revocation().encode()
        # The count (bytes 19..20) is held by the length rule instead.
        for off in (1, 3, 7, 11, 21, 22, 26, 57, 58):
            bad = flip(raw, off)
            with self.subTest(off=off):
                self.assertFalse(pv.RevocationList.decode(bad).verify(
                    ROOT_PUB))

    def test_padded_identifiers_reject_the_whole_list_r11(self):
        for kind in (3, 4):
            with self.subTest(kind=kind), self.assertRaises(MalformedError):
                pv.RevocationEntry(kind, 0, bytes(8) + b"\x01" + bytes(23))
        raw = bytearray(revocation().encode())
        entry3 = 21 + 37                            # the kind-3 entry
        raw[entry3 + 5 + 31] = 1
        with self.assertRaises(MalformedError):
            pv.RevocationList.decode(bytes(raw))
        # Kinds 1 and 2 use all 32 bytes; unknown kinds are not checked.
        pv.RevocationEntry(2, 0, bytes(31) + b"\x01")
        pv.RevocationEntry(9, 0, bytes(31) + b"\x01")


class TestRollover(unittest.TestCase):
    def make(self, **kw):
        args = dict(manufacturer_id=255, outgoing_key_id=pv.key_id(ROOT_PUB),
                    successor_pub=pv.compressed_of(KEYS["rollover-successor"]),
                    not_before=10, not_after=20)
        args.update(kw)
        return pv.Rollover(**args)

    def test_round_trip_and_signature(self):
        ro = self.make().signed_by(KEYS["root"])
        raw = ro.encode()
        self.assertEqual(len(raw), 115)
        self.assertEqual(pv.Rollover.decode(raw), ro)
        self.assertTrue(ro.verify(ROOT_PUB))
        for off in (0, 2, 10, 43, 47):
            with self.subTest(off=off):
                try:
                    bad = pv.Rollover.decode(flip(raw, off))
                except pv.ProvenanceError:
                    continue
                self.assertFalse(bad.verify(ROOT_PUB))
        # The rollover label only: the same fields under label_revoke fail.
        self.assertFalse(pv.verify(ROOT_PUB, pv.LABELS["label_revoke"]
                                   + ro.fields_bytes(), ro.signature))

    def test_rejections(self):
        with self.assertRaises(MalformedError):
            self.make(not_before=20, not_after=20)
        with self.assertRaises(MalformedError):
            self.make(successor_pub=b"\x02" + p256.P.to_bytes(32, "big"))
        with self.assertRaises(MalformedError):
            pv.Rollover.decode(bytes(114))


# ── 12.4 records ────────────────────────────────────────────────────────────

CH = pv.Channel(0x1234, 0x0B, 5)


class TestRecords(unittest.TestCase):
    def test_round_trips(self):
        records = [pv.Hello("provenance", bytes(16), "r"),
                   pv.Hello("legacy", bytes(range(20)), "r"),
                   pv.Send(1, CH, bytes([0xF6]) + bytes(7)),
                   pv.Sent(1, "failed", 12),
                   pv.Rx(0, CH, bytes([0xF5]) + bytes(7), 5),
                   pv.Page(1, CH, bytes(8)), pv.Page(2, CH, bytes(8), 9),
                   pv.Feed(pv.REFERENCE_FEED, "instantaneous", "e", -3),
                   pv.Feed("something else", "accumulated", "e", 0),
                   pv.Sample(0, 0, 250, 0, False, CH)]
        for record in records:
            line = pv.format_record(record)
            with self.subTest(record=record):
                self.assertTrue(line.endswith("\n"))
                self.assertEqual(pv.parse_record(line), record)
                self.assertEqual(pv.parse_record(line.encode()), record)
        self.assertEqual(json.loads(pv.format_record(records[0]))["role"],
                         "provenance")

    def test_rejections(self):
        bad = [
            '{"rec":"hello","v":1,"role":"other","token":"%s","relay":"r"}'
            % ("00" * 16),
            '{"rec":"hello","v":2,"role":"legacy","token":"%s","relay":"r"}'
            % ("00" * 16),
            '{"rec":"hello","v":1,"role":"legacy","token":"%s","relay":"r"}'
            % ("00" * 15),
            '{"rec":"hello","v":1,"token":"%s","relay":"r"}' % ("00" * 16),
            '{"rec":"send","id":1,"ch":{"dev":1,"type":11,"tt":5},'
            '"p":"f500000000000000"}',
            '{"rec":"rx","seq":1,"ch":{"dev":1,"type":11,"tt":5},'
            '"p":"1000000000000000","rt":1}',
            '{"rec":"rx","seq":true,"ch":{"dev":1,"type":11,"tt":5},'
            '"p":"f500000000000000","rt":1}',
            '{"rec":"page","seq":1,"ch":{"dev":1,"type":139,"tt":5},'
            '"p":"1000000000000000"}',
            '{"rec":"page","seq":1,"ch":{"dev":1,"type":11,"tt":5},'
            '"p":"10000000000000"}',
            '{"rec":"sent","id":1,"result":"ok","rt":1}',
            '{"rec":"feed","v":1,"declared":"x","method":"peak",'
            '"entrant":"e","clock_offset_ms":0}',
            '{"rec":"sample","seq":1,"t0":1,"dt":1,"w":1,"fresh":1,'
            '"ch":{"dev":1,"type":11,"tt":5}}',
            '{"rec":"feed","v":1.0,"declared":"x","method":"accumulated",'
            '"entrant":"e","clock_offset_ms":0}',
            '{"rec":"nope"}', '[1]', 'not json',
            '{"rec":"page","seq":1}',
        ]
        for line in bad:
            with self.subTest(line=line), self.assertRaises(MalformedError):
                pv.parse_record(line)

    def test_record_rules_r12(self):
        bad = [
            '{"rec":"page","seq":1,"seq":2,"ch":{"dev":1,"type":11,"tt":5},'
            '"p":"1000000000000000"}',
            '{"rec":"page","seq":1,"ch":{"dev":1,"dev":2,"type":11,"tt":5},'
            '"p":"1000000000000000"}',
            '{"rec":"sent","id":1,"result":"acked","rt":1.5}',
            '{"rec":"sent","id":1,"result":"acked","rt":-1}',
            '{"rec":"sent","id":1,"result":"acked","rt":4294967296}',
            '{"rec":"rx","seq":1,"ch":{"dev":1,"type":11,"tt":5},'
            '"p":"f500000000000000","rt":"5"}',
            '{"rec":"sample","seq":1,"t0":1,"dt":0,"w":1,"fresh":true,'
            '"ch":{"dev":1,"type":11,"tt":5}}',
            '{"rec":"sample","seq":1,"t0":-1,"dt":5,"w":1,"fresh":true,'
            '"ch":{"dev":1,"type":11,"tt":5}}',
            '{"rec":"sample","seq":1,"t0":1,"dt":5,"w":-1,"fresh":true,'
            '"ch":{"dev":1,"type":11,"tt":5}}',
            '{"rec":"sample","seq":1,"t0":1.0,"dt":5,"w":1,"fresh":true,'
            '"ch":{"dev":1,"type":11,"tt":5}}',
            '{"rec":"hello","v":1,"role":"legacy","token":"%s0","relay":"r"}'
            % ("00" * 16),
        ]
        for line in bad:
            with self.subTest(line=line), self.assertRaises(MalformedError):
                pv.parse_record(line)
        # Unknown keys are ignored, at the top and inside a channel.
        rec = pv.parse_record('{"rec":"page","seq":1,"ch":{"dev":1,"type":11,'
                              '"tt":5,"x":0},"p":"1000000000000000",'
                              '"extra":{"y":1}}')
        self.assertEqual(rec, pv.Page(1, pv.Channel(1, 11, 5),
                                      bytes([0x10]) + bytes(7)))
        ok = pv.parse_record('{"rec":"sample","seq":1,"t0":0,"dt":1,"w":0,'
                             '"fresh":false,"ch":{"dev":1,"type":11,"tt":5}}')
        self.assertEqual((ok.t0, ok.dt, ok.w), (0, 1, 0))

    def test_context_hash_r1(self):
        ch = pv.Channel(0x1234, 0x0B, 5)
        nonce = bytes(range(0xA0, 0xB0))
        pre = pv.context_preimage(ch, "e-1", nonce, "r\u00e9ce", 1795000000000)
        expected = ('{"channel":{"dev":4660,"tt":5,"type":11},"entrant":"e-1",'
                    '"nonce":"a0a1a2a3a4a5a6a7a8a9aaabacadaeaf",'
                    '"race":"r\u00e9ce","server_time":1795000000000}')
        self.assertEqual(pre, expected.encode("utf-8"))
        self.assertIn("é".encode("utf-8"), pre)          # raw UTF-8
        self.assertEqual(pv.context_hash(ch, "e-1", nonce, "r\u00e9ce",
                                         1795000000000),
                         p256.sha256(pre)[:15])
        # JCS escapes: only the mandatory ones, lower-case \u00XX.
        self.assertEqual(pv.jcs("a\"b\\c\n\x01\x7f/"),
                         b'"a\\"b\\\\c\\n\\u0001\x7f/"')
        # Keys sorted by UTF-16 code units at every level.
        self.assertEqual(pv.jcs({"b": {"z": 1, "a": 2}, "a": 0}),
                         b'{"a":0,"b":{"a":2,"z":1}}')
        self.assertEqual(pv.jcs({"\ue000": 1, "\U0001f600": 2}),
                         '{"\U0001f600":2,"\ue000":1}'.encode("utf-8"))
        for bad in (1.5, True, None, [1], 1 << 53, "\ud800"):
            with self.subTest(bad=bad), self.assertRaises(MalformedError):
                pv.jcs(bad)
        self.assertEqual(pv.context_nonce_from_hex("ab" * 16), b"\xab" * 16)
        for bad in ("AB" * 16, "ab" * 15, "ab" * 16 + "0", "zz" * 16):
            with self.subTest(nonce=bad), self.assertRaises(MalformedError):
                pv.context_nonce_from_hex(bad)
        with self.assertRaises(MalformedError):
            pv.context_preimage(ch, "e", nonce, "r", -1)

    def test_transfer_toggle_r13(self):
        toggle = pv.TransferToggle()
        # R13/R39: the first object after boot carries 0, then each new
        # object flips it.
        self.assertEqual([toggle.next_object() for _ in range(5)],
                         [0, 1, 0, 1, 0])
        self.assertEqual(pv.TransferToggle().next_object(), 0)

    def test_hex_case(self):
        rec = pv.parse_record('{"rec":"rx","seq":1,"ch":{"dev":1,"type":11,'
                              '"tt":5},"p":"F5000000000000AB","rt":1}')
        self.assertEqual(rec.p[-1], 0xAB)
        self.assertIn('"f5000000000000ab"', pv.format_record(rec))


# ── Generator ───────────────────────────────────────────────────────────────


def quiet_main(argv):
    with contextlib.redirect_stdout(io.StringIO()):
        return gen.main(argv)


class TestGenerator(unittest.TestCase):
    def test_deterministic(self):
        self.assertEqual(gen.build(), gen.build())

    def test_check_passes_on_the_committed_file(self):
        self.assertEqual(quiet_main(["--check"]), 0)

    def test_check_passes_on_a_crlf_copy_and_fails_when_edited(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "examples.md")
            text = gen.build()
            with open(path, "wb") as fh:
                fh.write(text.replace("\n", "\r\n").encode("utf-8"))
            self.assertEqual(quiet_main(["--check", "--output", path]), 0)
            edited = text.replace("FROZEN", "frozen", 1)
            with open(path, "w", encoding="utf-8", newline="\n") as fh:
                fh.write(edited)
            self.assertEqual(quiet_main(["--check", "--output", path]), 1)
            # Change one hex digit of a signature line.
            lines = text.splitlines(True)
            idx = next(i for i, l in enumerate(lines)
                       if l.startswith("| Checkpoint"))
            lines[idx] = lines[idx].replace("`f5", "`f4", 1)
            with open(path, "w", encoding="utf-8", newline="\n") as fh:
                fh.write("".join(lines))
            self.assertEqual(quiet_main(["--check", "--output", path]), 1)
            os.remove(path)
            self.assertEqual(quiet_main(["--check", "--output", path]), 1)

    def test_provisional_values_are_explicit_inputs(self):
        text = gen.build()
        self.assertIn("FROZEN with vector set 1 (package 4a-model)", text)
        self.assertIn("| floor T (provisional) | 2 s, code 0 |", text)
        self.assertIn("| checkpoint budget (provisional) | 0.5625 pages/s |",
                      text)
        self.assertIn("ruling R13", text)
        self.assertIn("ruling R1:", text)


# ── Registry checker ────────────────────────────────────────────────────────


def load_checker():
    path = REPO / "scripts" / "check_profile_registry.py"
    spec = importlib.util.spec_from_file_location("check_profile_registry",
                                                  path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


class TestRegistryRule(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.chk = load_checker()

    def run_rule(self, rows):
        per_type = {}
        for line, (device_type, page, name) in enumerate(rows, 1):
            per_type.setdefault(device_type, []).append(self.chk.Row(
                {"type": "0x%02X" % device_type, "page": page, "name": name,
                 "schema": "s", "notes": "n"}, line))
        problems = self.chk.Problems()
        self.chk.check_provenance_allocation(per_type, problems,
                                             path="registry")
        return problems.items

    def good(self, device_type):
        if device_type == 0x77:
            return [(device_type, "0xF6", "RadiANT provenance request and response")]
        return [(device_type, "0xF5", "RadiANT provenance session page"),
                (device_type, "0xF6", "RadiANT provenance request and response")]

    def test_good_rows_pass(self):
        self.assertEqual(self.run_rule(self.good(0x0B) + self.good(0x11)
                                       + self.good(0x77)), [])
        self.assertEqual(self.run_rule(self.good(0x0B) + self.good(0x11)
                                       + [(0x77, "0xF6", "RadiANT provenance request and response")]), [])
        self.assertEqual(self.run_rule([(0x11, "0xF5-0xF6",
                                         "RadiANT provenance pages"),
                                        (0x0B, "0xF5-0xF6",
                                         "RadiANT provenance pages")]
                                       + self.good(0x77)), [])
        self.assertEqual(self.run_rule([]), [])
        self.assertEqual(self.run_rule([(0x78, "0x70", "RadiANT compat beacon")]),
                         [])

    def test_toggle_and_no_page_byte_types_fail(self):
        for device_type in (0x78, 0x79, 0x7A, 0x7B):
            with self.subTest(type=device_type):
                problems = self.run_rule(self.good(device_type))
                self.assertTrue(any("non-toggle" in p for p in problems),
                                problems)

    def test_both_v1_types_are_required(self):
        problems = self.run_rule(self.good(0x0B))
        self.assertTrue(any("0x11 has no provenance page rows" in p
                            for p in problems), problems)

    def test_untokened_provenance_page_fails(self):
        rows = self.good(0x0B) + self.good(0x11) + self.good(0x77)
        rows[3] = (0x11, "0xF6", "Vendor private page")
        problems = self.run_rule(rows)
        self.assertTrue(any("must carry the token" in p for p in problems),
                        problems)
        # 0xF6 on a type that is not a provenance carrier is not policed.
        self.assertEqual(self.run_rule(self.good(0x0B) + self.good(0x11)
                                       + self.good(0x77)
                                       + [(0x1E, "0xF6", "Vendor page")]), [])

    def test_other_types_fail(self):
        problems = self.run_rule(self.good(0x7E))
        self.assertTrue(any("v1 serves provenance only" in p
                            for p in problems), problems)

    def test_range_and_exact_pages(self):
        problems = self.run_rule([(0x0B, "0x75", "RadiANT provenance x"),
                                  (0x0B, "0xF6", "RadiANT provenance y")])
        self.assertTrue(any("outside the manufacturer-specific range" in p
                            for p in problems), problems)
        problems = self.run_rule([(0x0B, "0xF5", "RadiANT provenance x")])
        self.assertTrue(any("exactly 0xF5, 0xF6" in p for p in problems),
                        problems)
        problems = self.run_rule([(0x11, "0xE0", "RadiANT provenance x"),
                                  (0x11, "0xF5-0xF6", "RadiANT provenance y")])
        self.assertTrue(any("exactly" in p for p in problems), problems)
        problems = self.run_rule([(0x0B, "none", "RadiANT provenance x")])
        self.assertTrue(any("not a page number" in p for p in problems))

    def test_constants_and_live_registry(self):
        problems = self.chk.Problems()
        self.chk.check_provenance_constants(problems)
        self.assertEqual(problems.items, [])
        tables = self.chk.read_tables(self.chk.REGISTRY, problems)
        header, rows = tables["device-types"]
        types = self.chk.check_device_types(self.chk.REGISTRY, header, rows,
                                            problems)
        header, rows = tables["pages"]
        per_type = self.chk.check_pages(self.chk.REGISTRY, header, rows, types,
                                        problems)
        self.chk.check_provenance_allocation(per_type, problems)
        self.assertEqual(problems.items, [])
        names = [r.get("page") for t in (0x0B, 0x11) for r in per_type[t]
                 if "radiant provenance" in r.get("name").lower()]
        self.assertEqual(sorted(names), ["0xF5", "0xF5", "0xF6", "0xF6"])


if __name__ == "__main__":
    unittest.main()
