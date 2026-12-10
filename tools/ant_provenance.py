#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Device provenance codecs: every object and carriage unit of section 12.

    python -m unittest tools.test_ant_provenance          (from the repo root)
    python tools/gen_provenance_examples.py [--check]

This is the CODEC HALF of the reference provenance tool (provenance package
1c). It encodes and decodes, with strict length and reserved-value checks,
everything `docs/radiant-provenance-spec.md` section 12 puts on a wire or under a
signature or MAC, and the hashes, signatures, session keys and MACs built on
them:

  * 12.1.1-12.1.3  identifiers, hashes, domain labels, certificate and batch
                   certificate (signed bytes and signed form);
  * 12.1.4-12.1.5  enumerations, manifest, measurement settings record (power
                   and time-and-distance classes);
  * 12.1.6-12.1.7  statements (plain, session-opening, close, negative labels),
                   session-key derivation;
  * 12.1.9-12.1.11 MAC inputs, the full 128-bit tag, the close tail;
  * 12.1.12        revocation list, root rollover and the (reserved) re-key
                   endorsement;
  * 12.3           pages 0xF5 (checkpoints and notices) and 0xF6 (request and
                   response frames, status frames, SESSION_CTL);
  * 12.4           the relay, scorer and race-server JSON Lines records.

It has NO verifier rules, no session logic and no trust policy: no candidate
generator, no budgets, no chain walk, no revocation set, no admission. Those
are packages 4a and 4b, and they build on this module: the registry, policy,
revocation set, chain check and statement check are in
`tools/ant_provenance_trust.py` (package 4a-trust).

Written from section 12 alone (an independent reading, as a check on the
spec). The gaps that reading found are settled by the main session's rulings
R1-R13 (`prov-m1-rulings-r1.md`, binding until the section 12 errata land);
each place a ruling decides is marked "(R<n>)". Where section 12 is still
ambiguous this module raises `SpecOpenError` naming the subsection rather than
pick a reading; none remains open today.

Integers are little-endian in objects, MAC inputs and carriage frames alike
(page u16 fields, the RESEND mask) (R3).

Conventions (12, "Conventions used throughout 12.1 to 12.4"): integers are
little-endian unless stated; public keys and signatures are big-endian SEC 1;
a reserved field is zero when sent and a receiver rejects the object if it is
not. Exceptions raised:

  * `MalformedError`     the bytes are not a valid encoding (length, reserved
                         bit or value, a value outside its enumeration). On a
                         request frame this is the carriage's NOT_SUPPORTED
                         detail 1.
  * `UnknownOpError`     a request op that 12.3.3 does not define: the
                         carriage's NOT_SUPPORTED detail 0.
  * `SpareSubOpError`    session-control sub-op 3, which a device drops before
                         its MAC (12.1.10) - neither malformed nor valid.
  * `SpecOpenError`      section 12 does not decide this input (none today).

Standard library only, plus the sibling modules `radiant_p256` (P-256, ECDSA,
ECDH, HKDF) and `radiant_crypto` (AES-128-CMAC). CI installs only pyusb.
Development-only: not constant time (see radiant_p256's banner).
"""

from __future__ import annotations

import json
import os
import re
import sys
from dataclasses import dataclass, field, fields

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import radiant_crypto  # noqa: E402
import radiant_p256 as p256  # noqa: E402

# ── Errors ──────────────────────────────────────────────────────────────────


class ProvenanceError(ValueError):
    """Base of every refusal this codec makes on section 12's own terms."""


class MalformedError(ProvenanceError):
    """Not a valid encoding: wrong length, reserved bit or value set, or a
    value outside its enumeration."""


class UnknownOpError(ProvenanceError):
    """A request op section 12.3.3 does not define (NOT_SUPPORTED, detail 0)."""


class UnsupportedVersionError(ProvenanceError):
    """A revocation list whose version is not 1: ignored and reported
    (12.1.12 rule 1), so distinct from a malformed one."""


class ReservedNoticeError(ProvenanceError):
    """A notice page with a reserved end_reason (4..7): not evaluated, no
    charge, reported (12.1.9). Deliberately not a MalformedError, so a caller
    that charges malformed pages to a budget does not charge this one."""


class SpareSubOpError(ProvenanceError):
    """Session-control sub-op 3: dropped before its MAC (12.1.10)."""


class SpecOpenError(Exception):
    """Section 12 does not decide this input. Deliberately NOT a
    ProvenanceError: a caller that catches 'malformed' must not swallow an
    open spec question as if the spec had answered it."""

    def __init__(self, section: str, message: str):
        super().__init__("section %s is open: %s" % (section, message))
        self.section = section


# ── Constants (12, 12.1.9, 12.3.1) ──────────────────────────────────────────

DOM_PROVENANCE = 0x07          # section 3.3's domain list; radiant_sec.h
DIR_D2V = 0x05                 # device to verifier, under K_d2v
DIR_V2D = 0x06                 # verifier to device, under K_v2d
PAGE_BASE = 0xF0
SUBTYPE_SESSION = DIR_D2V      # page 0xF5's low nibble
SUBTYPE_REQUEST = DIR_V2D      # page 0xF6's low nibble
PAGE_SESSION = PAGE_BASE | SUBTYPE_SESSION    # 0xF5
PAGE_TRANSFER = PAGE_BASE | SUBTYPE_REQUEST   # 0xF6

LABEL_LEN = 32
CERT_LEN = 120
CERT_TBS_LEN = 56
SIG_LEN = p256.SIGNATURE_LEN
COMPRESSED_LEN = p256.COMPRESSED_LEN
RAW_LEN = p256.RAW_LEN
MANIFEST_LEN = 54
SETTINGS_LEN = 19
CLOSE_TAIL_LEN = 9
CONTEXT_HASH_LEN = 15
NONCE_LEN = 16
TAG_LEN = 16                   # the full CMAC (12.1.9)
ANT_TAG_LEN = 4                # what the ANT carriage keeps (12.3.7)
FRAME_LEN = 8

STATEMENT_PLAIN = 0x00
STATEMENT_OPEN = 0x01
STATEMENT_CLOSE = 0x02
STATEMENT_RESERVED = 0x03      # later close with trace digest (12.1.13)

OP_GET_STATEMENT = 0x02        # the request op signed into TBS_plain
OP_OPEN_SESSION = 0x04
OP_SESSION_CTL = 0x05

PLAIN_OBJECT_LEN = MANIFEST_LEN + SIG_LEN                                 # 118
OPEN_OBJECT_LEN = MANIFEST_LEN + COMPRESSED_LEN + 1 + SIG_LEN             # 152
CLOSE_OBJECT_LEN = MANIFEST_LEN + CLOSE_TAIL_LEN + SIG_LEN                # 127

# 12.1.2. One table, so no two object kinds share a signing input.
LABEL_TEXTS = {
    "label_cert": "RadiANT pv1 certificate",
    "label_batch": "RadiANT pv1 batch certificate",
    "label_stmt": "RadiANT pv1 statement",
    "label_stmt_neg": "RadiANT pv1 negative statement",
    "label_close": "RadiANT pv1 close",
    "label_close_neg": "RadiANT pv1 negative close",
    "label_revoke": "RadiANT pv1 revocation list",
    "label_kdf": "RadiANT pv1 session kdf",
    "label_rekey": "RadiANT pv1 rekey endorsement",     # reserved in v1
    "label_rollover": "RadiANT pv1 root rollover",
}


def label(name: str) -> bytes:
    """The 32-byte label: ASCII text padded with 0x00 (12.1.2)."""
    text = LABEL_TEXTS[name].encode("ascii")
    if len(text) >= LABEL_LEN:
        raise AssertionError("label %s does not fit 32 bytes" % name)
    return text + bytes(LABEL_LEN - len(text))


LABELS = {name: label(name) for name in LABEL_TEXTS}

# 12.1.3 suites (ADR 0030). Certificate byte 0 names the suite; suite 1 is
# P-256 and the only production suite. 0xF0..0xFE are experimental: a
# production verifier rejects them, only test images and test tools use
# them. 0x00 is the request selector "the device's own suite" and never a
# certificate's; 0x02..0xEF and 0xFF are reserved.
SUITE_DEFAULT = 0x00
SUITE_P256 = 0x01
SUITE_EXPERIMENTAL = range(0xF0, 0xFF)
PRODUCTION_SUITES = frozenset({SUITE_P256})
LABEL_SUITE_OFFSET = 31        # byte 31 of a signing label is the suite


def suite_label(name: str, suite: int) -> bytes:
    """The label a signer of `suite` uses (12.1.2): byte 31 carries the
    suite id, except for suite 1, whose labels are the table's bytes. The
    KDF label is not a signing label and never carries one."""
    base = LABELS[name]
    if suite in (SUITE_DEFAULT, SUITE_P256) or name == "label_kdf":
        return base
    if not 0 < suite < 0xFF:
        raise MalformedError("suite 0x%02X is reserved" % suite)
    return base[:LABEL_SUITE_OFFSET] + bytes([suite])

# 12.1.4 enumerations.
ASSURANCE_MAX = 3
PROFILE_BITS = {0: 0x0B, 1: 0x11, 2: 0x77}  # bit -> device type
PROFILE_BIT_WEIGHT_SCALE = 2               # 0x77
PROFILE_BIT_RESERVED_M2 = PROFILE_BIT_WEIGHT_SCALE  # compatibility name
PROFILE_DEVICE_TYPES = {0x0B: 0, 0x11: 1, 0x77: 2}
CLASS_TRAINER = 1
CLASS_POWER_METER = 2
CLASS_TREADMILL = 3
CLASS_WEIGHT_SCALE = 4
DEFINED_CLASSES = (CLASS_TRAINER, CLASS_POWER_METER, CLASS_TREADMILL,
                   CLASS_WEIGHT_SCALE)
POWER_CLASSES = (CLASS_TRAINER, CLASS_POWER_METER)
SOURCES_PER_CLASS = {
    CLASS_TRAINER: (1, 2, 8),
    CLASS_POWER_METER: (3, 4, 5, 6, 7),
    CLASS_TREADMILL: (9, 10),
    CLASS_WEIGHT_SCALE: (11,),
}
SOURCE_RELAYED = 8
VOUCH_DEFINED_MASK = 0x1F                  # bits 5..7 reserved outside class 4
VOUCH_SIMULATED = 0x01
VOUCH_SENSOR_FAULT = 0x10
VOUCH_WEIGHT_LOADED_TARE = 0x20            # class 4 only
REPORTED_KIND_MAX = 2
CRANK_MAX = 253
CRANK_UNAVAILABLE = 0xFF
CRANK_AUTO_REQUEST = 0xFE                  # never a reported value
GAIN_UNAVAILABLE = 0xFFFF
GAIN_UNITY = 10000
DEV_NORM_UNAVAILABLE = -128
CAL_AGE_UNAVAILABLE = 0xFFFF
CAL_AGE_SATURATED = 0x7FFE
STATUS_FACTORY = 0
STATUS_USER = 1
STATUS_UNAVAILABLE = 2
CAL_METHOD_MAX = 4

# 12.1.9 / 12.1.10.
MSG_CHECKPOINT = 0x00
MSG_STATE = 0x01
MSG_T_CHANGE = 0x02
MSG_ECHO = 0x03
MSG_FINAL = 0x04
SUBOP_KEEPALIVE = 0
SUBOP_CLOSE = 1
SUBOP_SET_T = 2
SUBOP_SPARE = 3
END_NONE = 0x00
END_F_DEV = 0x01
END_IDLE = 0x02
END_LIFETIME = 0x03
COUNTER_TERMINAL = 0xFFFFFFFF
T_CODE_SECONDS = {0: 2, 1: 4, 2: 8, 3: 16}

# 12.3.3 ops: op -> (name, frame count).
OPS = {
    1: ("GET_CERT", 1),
    2: ("GET_STATEMENT", 4),
    3: ("RESEND", 1),
    4: ("OPEN_SESSION", 16),
    5: ("SESSION_CTL", 1),
}
OP_GET_CERT = 1
OP_RESEND = 3

# 12.3.5 response kinds and status.
KIND_CERT = 0
KIND_STATEMENT = 1
KIND_STATUS = 2
KIND_CLOSE = 3
STATUS_BUSY = 1
STATUS_NOT_SUPPORTED = 2
STATUS_SLOTS_FULL = 3
STATUS_RATE_LIMITED = 4
DETAIL_UNKNOWN_OP = 0
DETAIL_MALFORMED = 1
DETAIL_NOT_HELD = 2
MAX_RESPONSE_FRAMES = 32

# 12.3.7 ANT carriage widths (12.2's carriage parameters).
K_I, K_E, K_A, K_F, K_N, K_S, K_D, K_C, K_T = 5, 1, 16, 4, 14, 6, 17, 3, 32
NOTICE_STATE = 0
NOTICE_T_CHANGE = 1
NOTICE_ECHO = 2
NOTICE_FINAL = 3

# 12.1.12 revocation.
REVOKE_FINGERPRINT = 1
REVOKE_CERT_HASH = 2
REVOKE_BATCH_KEY_ID = 3
REVOKE_ROOT_KEY_ID = 4
REVOKE_KINDS = (1, 2, 3, 4)
REVOCATION_HEADER_LEN = 21
REVOCATION_ENTRY_LEN = 37
ROLLOVER_LEN = 2 + 8 + COMPRESSED_LEN + 4 + 4 + SIG_LEN    # 115

# ── Small helpers ───────────────────────────────────────────────────────────


def _bytes(data, what: str) -> bytes:
    if not isinstance(data, (bytes, bytearray, memoryview)):
        raise TypeError("%s must be bytes, got %s" % (what, type(data).__name__))
    return bytes(data)


def _exact(data, length: int, what: str) -> bytes:
    data = _bytes(data, what)
    if len(data) != length:
        raise MalformedError("%s is %d bytes, not %d" % (what, len(data), length))
    return data


def _uint(value, bits: int, what: str) -> int:
    if not isinstance(value, int) or isinstance(value, bool):
        raise TypeError("%s must be an int" % what)
    if not 0 <= value < (1 << bits):
        raise MalformedError("%s = %r does not fit u%d" % (what, value, bits))
    return value


def _s8(value, what: str) -> int:
    if not isinstance(value, int) or isinstance(value, bool):
        raise TypeError("%s must be an int" % what)
    if not -128 <= value <= 127:
        raise MalformedError("%s = %r does not fit s8" % (what, value))
    return value


def _le(value: int, size: int) -> bytes:
    return value.to_bytes(size, "little")


def _rd(data: bytes, offset: int, size: int) -> int:
    return int.from_bytes(data[offset:offset + size], "little")


def _s8_byte(value: int) -> bytes:
    return bytes([value & 0xFF])


def _s8_of(byte: int) -> int:
    return byte - 256 if byte >= 128 else byte


def _bool_bit(value, what: str) -> int:
    if value in (0, 1) and not isinstance(value, float):
        return int(value)
    raise MalformedError("%s must be 0 or 1, got %r" % (what, value))


def _compressed_key(data, what: str) -> bytes:
    """33-byte SEC 1 compressed key, validated (12, 'Every public key is
    validated before use'): prefix, x < p, a square root exists, not the
    identity."""
    data = _exact(data, COMPRESSED_LEN, what)
    try:
        p256.decode_compressed(data)
    except p256.InvalidPointError as exc:
        raise MalformedError("%s: %s" % (what, exc)) from exc
    return data


def _raw_key(data, what: str) -> bytes:
    data = _exact(data, RAW_LEN, what)
    try:
        p256.decode_raw(data)
    except p256.InvalidPointError as exc:
        raise MalformedError("%s: %s" % (what, exc)) from exc
    return data


def public_point(key: bytes):
    """The affine point of a 33-byte compressed or 64-byte X||Y key."""
    if len(key) == COMPRESSED_LEN:
        return p256.decode_compressed(key)
    if len(key) == RAW_LEN:
        return p256.decode_raw(key)
    raise MalformedError("a public key is 33 (compressed) or 64 (X||Y) bytes")


def compressed_of(d: int) -> bytes:
    """The compressed public key of private scalar `d`."""
    return p256.encode_compressed(p256.public_key(d))


def raw_of(d: int) -> bytes:
    """The 64-byte X||Y public key of private scalar `d`."""
    return p256.encode_raw(p256.public_key(d))


# ── 12.1.1 Identifiers and hashes ───────────────────────────────────────────


@dataclass(frozen=True)
class ChannelId:
    """devnum[u16] || devtype[u8] || txtype[u8]; devtype without the pairing
    bit (12.1.1)."""

    devnum: int
    devtype: int
    txtype: int

    def __post_init__(self):
        _uint(self.devnum, 16, "devnum")
        _uint(self.devtype, 8, "devtype")
        _uint(self.txtype, 8, "txtype")
        if self.devtype & 0x80:
            raise MalformedError("channel_id devtype 0x%02X has the pairing "
                                 "bit set; 12.1.1 signs it clear" % self.devtype)

    def encode(self) -> bytes:
        return _le(self.devnum, 2) + bytes([self.devtype, self.txtype])

    @classmethod
    def decode(cls, data) -> "ChannelId":
        data = _exact(data, 4, "channel_id")
        return cls(_rd(data, 0, 2), data[2], data[3])

    def is_zero(self) -> bool:
        return self.devnum == 0 and self.devtype == 0 and self.txtype == 0


NO_SIBLING = ChannelId(0, 0, 0)


def key_id(public_key: bytes) -> bytes:
    """SHA-256(compressed pub)[0..7]. Accepts compressed or X||Y."""
    point = public_point(_bytes(public_key, "public key"))
    return p256.sha256(p256.encode_compressed(point))[:8]


def key_fingerprint(public_key: bytes) -> bytes:
    """SHA-256(compressed device pub), 32 bytes."""
    point = public_point(_bytes(public_key, "public key"))
    return p256.sha256(p256.encode_compressed(point))


def cert_hash(cert: bytes) -> bytes:
    """SHA-256(label_cert || cert[0..55]); the signature never enters it.
    Takes the 120-byte certificate or its 56 signed bytes."""
    cert = _bytes(cert, "certificate")
    if len(cert) not in (CERT_TBS_LEN, CERT_LEN):
        raise MalformedError("a certificate is 120 bytes (56 signed)")
    return p256.sha256(LABELS["label_cert"] + cert[:CERT_TBS_LEN])


def batch_hash(batch: bytes) -> bytes:
    """SHA-256(label_batch || batch[0..55])."""
    batch = _bytes(batch, "batch certificate")
    if len(batch) not in (CERT_TBS_LEN, CERT_LEN):
        raise MalformedError("a batch certificate is 120 bytes (56 signed)")
    return p256.sha256(LABELS["label_batch"] + batch[:CERT_TBS_LEN])


def statement_hash(tbs: bytes) -> bytes:
    """SHA-256(TBS) for any statement or close (12.1.1)."""
    tbs = _bytes(tbs, "TBS")
    if len(tbs) not in (TBS_PLAIN_LEN, TBS_OPEN_LEN, TBS_CLOSE_LEN):
        raise MalformedError("TBS is %d bytes; a statement TBS is %d, %d or %d"
                             % (len(tbs), TBS_PLAIN_LEN, TBS_OPEN_LEN,
                                TBS_CLOSE_LEN))
    return p256.sha256(tbs)


# ── Signatures (12, conventions) ────────────────────────────────────────────


def sign(d: int, signed_bytes: bytes) -> bytes:
    """Raw r||s over SHA-256(signed_bytes), RFC 6979 k (deterministic)."""
    return p256.ecdsa_sign(d, _bytes(signed_bytes, "signed bytes"))


def verify(public_key: bytes, signed_bytes: bytes, signature: bytes) -> bool:
    """True when `signature` (raw r||s, r and s in [1, n-1] as received)
    verifies under `public_key` (compressed or X||Y) over `signed_bytes`."""
    try:
        point = public_point(_bytes(public_key, "public key"))
    except (p256.InvalidPointError, MalformedError):
        return False
    return p256.ecdsa_verify(point, _bytes(signed_bytes, "signed bytes"),
                             signature)


# ── 12.1.3 Certificate and batch certificate ────────────────────────────────


@dataclass(frozen=True)
class Certificate:
    """The 120-byte device or batch certificate (12.1.3). `batch` selects the
    batch meanings and label; it is not a wire field (batch certificates are
    never sent on the air, and the registry says which is which)."""

    assurance: int
    issuer_key_id: bytes
    manufacturer_id: int
    model: int
    hw_revision: int
    profiles: int
    serial: int
    issue_date: int
    equipment_type: int
    public_key: bytes            # 33-byte compressed
    signature: bytes = b""       # 64 bytes once signed
    batch: bool = False
    version: int = 1

    def __post_init__(self):
        what = "batch certificate" if self.batch else "certificate"
        # Byte 0 is the suite (12.1.3; it was "version"): this codec is
        # the production one, suite 1 only.
        if _uint(self.version, 8, "suite") != SUITE_P256:
            if self.version in SUITE_EXPERIMENTAL:
                raise MalformedError("%s suite 0x%02X is experimental; a "
                                     "production verifier never accepts it"
                                     % (what, self.version))
            raise MalformedError("%s suite 0x%02X; only suite 1 (P-256) is "
                                 "defined" % (what, self.version))
        if _uint(self.assurance, 8, "assurance level") > ASSURANCE_MAX:
            raise MalformedError("assurance level %d is reserved (4..255)"
                                 % self.assurance)
        _exact(self.issuer_key_id, 8, "issuer key id")
        _uint(self.manufacturer_id, 16, "manufacturer id")
        _uint(self.model, 16, "model")
        _uint(self.hw_revision, 8, "hardware revision")
        _uint(self.profiles, 8, "permitted-profile set")
        _uint(self.serial, 32, "serial")
        _uint(self.issue_date, 16, "issue date")
        _uint(self.equipment_type, 8, "equipment type")
        _compressed_key(self.public_key, "%s public key" % what)
        if self.signature:
            _exact(self.signature, SIG_LEN, "signature")

        if (self.profiles & (1 << PROFILE_BIT_RESERVED_M2) and
                self.equipment_type not in (0, CLASS_WEIGHT_SCALE)):
            raise MalformedError("permitted-profile bit 2 requires weight-scale class")
        if self.profiles & 0xF8:
            raise MalformedError("permitted-profile bits 3..7 are reserved "
                                 "(set 0x%02X)" % self.profiles)
        if self.batch:
            if self.hw_revision != 0:
                raise MalformedError("a batch certificate's hardware revision "
                                     "is reserved")
            if self.equipment_type not in (0,) + DEFINED_CLASSES:
                raise MalformedError("batch equipment type %d is reserved "
                                     "(0 = any, 1..3 defined)"
                                     % self.equipment_type)
            if self.profiles == 0:
                raise MalformedError("batch permitted-profile set is empty; "
                                     "it needs at least one bit (R8)")
        else:
            if self.equipment_type not in DEFINED_CLASSES:
                raise MalformedError("equipment type %d is reserved"
                                     % self.equipment_type)
            if self.profiles == 0:
                raise MalformedError("permitted-profile set is empty; 12.1.3 "
                                     "requires at least one bit")
            if (self.equipment_type == CLASS_WEIGHT_SCALE and
                    self.profiles != (1 << PROFILE_BIT_RESERVED_M2)):
                raise MalformedError("weight-scale device certificate permits exactly profile 0x77")

    @property
    def label_name(self) -> str:
        return "label_batch" if self.batch else "label_cert"

    def tbs(self) -> bytes:
        """The 56 signed bytes."""
        return (bytes([self.version, self.assurance])
                + bytes(self.issuer_key_id)
                + _le(self.manufacturer_id, 2) + _le(self.model, 2)
                + bytes([self.hw_revision, self.profiles])
                + _le(self.serial, 4) + _le(self.issue_date, 2)
                + bytes([self.equipment_type]) + bytes(self.public_key))

    def signing_input(self) -> bytes:
        """label || cert[0..55], what the issuer signs."""
        return LABELS[self.label_name] + self.tbs()

    def encode(self) -> bytes:
        if len(self.signature) != SIG_LEN:
            raise MalformedError("certificate is not signed")
        return self.tbs() + bytes(self.signature)

    def hash(self) -> bytes:
        """cert_hash or batch_hash: the signed bytes under the label."""
        return p256.sha256(self.signing_input())

    def signed_by(self, issuer_d: int) -> "Certificate":
        return _replace(self, signature=sign(issuer_d, self.signing_input()))

    def verify(self, issuer_public_key: bytes) -> bool:
        """The issuer signature only. Chain rules are package 4a's."""
        return (len(self.signature) == SIG_LEN
                and verify(issuer_public_key, self.signing_input(),
                           self.signature))

    @classmethod
    def decode(cls, data, batch: bool = False) -> "Certificate":
        data = _exact(data, CERT_LEN, "certificate")
        return cls(version=data[0], assurance=data[1],
                   issuer_key_id=data[2:10],
                   manufacturer_id=_rd(data, 10, 2), model=_rd(data, 12, 2),
                   hw_revision=data[14], profiles=data[15],
                   serial=_rd(data, 16, 4), issue_date=_rd(data, 20, 2),
                   equipment_type=data[22], public_key=data[23:56],
                   signature=data[56:120], batch=batch)


def _replace(obj, **changes):
    values = {f.name: getattr(obj, f.name) for f in fields(obj)}
    values.update(changes)
    return type(obj)(**values)


# ── 12.1.4 / 12.1.5 Measurement settings record ─────────────────────────────


@dataclass(frozen=True)
class SettingsRecord:
    """The 19-byte measurement settings record (12.1.5). One layout for every
    v1 class; the time-and-distance class re-reads the fields (reported-speed
    kind, belt gain). `cls` is the manifest's class, used for the
    class-specific column; it is not a field of the record."""

    reported_kind: int
    left_gain: int
    right_gain: int
    crank_length: int
    field_status: tuple          # four 2-bit values; field 3 reserved (0)
    auto_zero_supported: int
    auto_zero_on: int
    cal_method: int
    cal_over_air: int
    cal_age: int
    dev_norm: int
    dev_norm_threshold: int
    epoch_ref_dev_norm: int
    epoch: int
    first_affected_tick: int
    cls: int = CLASS_TRAINER

    def __post_init__(self):
        if _uint(self.reported_kind, 8, "reported kind") > REPORTED_KIND_MAX:
            raise MalformedError("reported-power kind %d is reserved (3..255)"
                                 % self.reported_kind)
        _uint(self.left_gain, 16, "left gain")
        _uint(self.right_gain, 16, "right gain")
        _uint(self.crank_length, 8, "crank length")
        if self.crank_length == CRANK_AUTO_REQUEST:
            raise MalformedError("crank length 0xFE is a display's auto-crank "
                                 "request, never a reported value")
        status = tuple(self.field_status)
        if len(status) != 4:
            raise MalformedError("per-field status has four 2-bit fields")
        for index, value in enumerate(status):
            _uint(value, 2, "status of field %d" % index)
            if value == 3:
                raise MalformedError("per-field status value 3 is reserved "
                                     "(field %d)" % index)
        if status[3] != 0:
            raise MalformedError("per-field status field 3 is reserved")
        object.__setattr__(self, "field_status", status)
        _bool_bit(self.auto_zero_supported, "auto-zero supported")
        _bool_bit(self.auto_zero_on, "auto-zero on")
        if _uint(self.cal_method, 3, "calibration method") > CAL_METHOD_MAX:
            raise MalformedError("calibration method %d is reserved (5..7)"
                                 % self.cal_method)
        _bool_bit(self.cal_over_air, "calibration over the air")
        _uint(self.cal_age, 16, "calibration age")
        if self.cal_age != CAL_AGE_UNAVAILABLE and \
                (self.cal_age & 0x7FFF) > CAL_AGE_SATURATED:
            raise MalformedError("calibration age 0x7FFF is reserved "
                                 "(counts saturate at 0x7FFE) (R9)")
        _s8(self.dev_norm, "dev_norm")
        _uint(self.dev_norm_threshold, 8, "dev_norm movement threshold")
        _s8(self.epoch_ref_dev_norm, "epoch reference dev_norm")
        _uint(self.epoch, 16, "state epoch")
        _uint(self.first_affected_tick, 32, "first affected tick")
        _check_settings_against_class(self)

    def encode(self) -> bytes:
        status_byte = 0
        for index, value in enumerate(self.field_status):
            status_byte |= value << (2 * index)
        cal_state = (self.auto_zero_supported | (self.auto_zero_on << 1)
                     | (self.cal_method << 2) | (self.cal_over_air << 5))
        return (bytes([self.reported_kind]) + _le(self.left_gain, 2)
                + _le(self.right_gain, 2)
                + bytes([self.crank_length, status_byte, cal_state])
                + _le(self.cal_age, 2) + _s8_byte(self.dev_norm)
                + bytes([self.dev_norm_threshold])
                + _s8_byte(self.epoch_ref_dev_norm)
                + _le(self.epoch, 2) + _le(self.first_affected_tick, 4))

    @classmethod
    def decode(cls, data, klass: int) -> "SettingsRecord":
        data = _exact(data, SETTINGS_LEN, "settings record")
        status_byte = data[6]
        cal_state = data[7]
        if cal_state & 0xC0:
            raise MalformedError("calibration state bits 7..6 are reserved")
        return cls(reported_kind=data[0], left_gain=_rd(data, 1, 2),
                   right_gain=_rd(data, 3, 2), crank_length=data[5],
                   field_status=tuple((status_byte >> (2 * i)) & 3
                                      for i in range(4)),
                   auto_zero_supported=cal_state & 1,
                   auto_zero_on=(cal_state >> 1) & 1,
                   cal_method=(cal_state >> 2) & 7,
                   cal_over_air=(cal_state >> 5) & 1,
                   cal_age=_rd(data, 8, 2), dev_norm=_s8_of(data[10]),
                   dev_norm_threshold=data[11],
                   epoch_ref_dev_norm=_s8_of(data[12]),
                   epoch=_rd(data, 13, 2),
                   first_affected_tick=_rd(data, 15, 4), cls=klass)


def _check_settings_against_class(rec: SettingsRecord) -> None:
    """The sentinel and per-class rules 12.1.5 states as layout."""
    # A sentinel value and its per-field status agree (R9).
    pairs = ((rec.left_gain, GAIN_UNAVAILABLE, 0, "left gain"),
             (rec.right_gain, GAIN_UNAVAILABLE, 1, "right gain"),
             (rec.crank_length, CRANK_UNAVAILABLE, 2, "crank length"))
    for value, sentinel, index, name in pairs:
        if (value == sentinel) != (rec.field_status[index] == STATUS_UNAVAILABLE):
            raise MalformedError("%s is 0x%X with per-field status %d; a "
                                 "sentinel and status 2 (unavailable) go "
                                 "together (R9)"
                                 % (name, value, rec.field_status[index]))
    if rec.cls == CLASS_TREADMILL:
        # The time-and-distance column's fixed values are required (R9).
        fixed = ((rec.right_gain, GAIN_UNAVAILABLE, "right gain"),
                 (rec.crank_length, CRANK_UNAVAILABLE, "crank length"),
                 (rec.dev_norm, DEV_NORM_UNAVAILABLE, "dev_norm"),
                 (rec.dev_norm_threshold, 0, "dev_norm threshold"),
                 (rec.epoch_ref_dev_norm, DEV_NORM_UNAVAILABLE,
                  "epoch reference dev_norm"))
        for value, expected, name in fixed:
            if value != expected:
                raise MalformedError("time-and-distance class %s = %r; the "
                                     "class fixes it at %r (R9)"
                                     % (name, value, expected))


# ── 12.1.5 Manifest ─────────────────────────────────────────────────────────


@dataclass(frozen=True)
class FirmwareId:
    major: int
    minor: int
    patch: int
    variant: int
    build_id: int

    def __post_init__(self):
        for name in ("major", "minor", "patch", "variant"):
            _uint(getattr(self, name), 8, "firmware %s" % name)
        _uint(self.build_id, 32, "firmware build id")

    def encode(self) -> bytes:
        return bytes([self.major, self.minor, self.patch, self.variant]) + \
            _le(self.build_id, 4)

    @classmethod
    def decode(cls, data) -> "FirmwareId":
        data = _exact(data, 8, "firmware id")
        return cls(data[0], data[1], data[2], data[3], _rd(data, 4, 4))


@dataclass(frozen=True)
class WeightSettingsRecord:
    """The class-4 23-byte weight-scale extension occupying settings and tail."""
    request_time: int
    weighing_counter: int
    zero_time: int
    stable_duration: int
    flags: int
    cal_method: int
    cal_age: int
    resolution: int
    empty_threshold: int
    epoch: int

    @property
    def cls(self): return CLASS_WEIGHT_SCALE

    def __post_init__(self):
        for n, v in (("request time", self.request_time),
                     ("weighing counter", self.weighing_counter),
                     ("zero time", self.zero_time), ("stable duration", self.stable_duration),
                     ("calibration age", self.cal_age), ("epoch", self.epoch)):
            _uint(v, 32 if n in ("request time", "weighing counter", "zero time") else 16, n)
        _uint(self.flags, 8, "weight flags")
        if self.flags & 0xF8:
            raise MalformedError("weight flags bits 3..7 are reserved")
        _uint(self.cal_method, 8, "calibration method")
        if self.cal_method > CAL_METHOD_MAX:
            raise MalformedError("weight calibration method is reserved")
        _uint(self.cal_age, 16, "calibration age")
        if self.cal_age != CAL_AGE_UNAVAILABLE and (self.cal_age & 0x7FFF) > CAL_AGE_SATURATED:
            raise MalformedError("weight calibration age 0x7FFF is reserved")
        _uint(self.resolution, 8, "weight resolution")
        if self.resolution == 0:
            raise MalformedError("weight resolution must be nonzero")
        _uint(self.empty_threshold, 8, "empty threshold")

    @property
    def unloaded_between(self): return bool(self.flags & 1)
    @property
    def zeroed_unloaded(self): return bool(self.flags & 2)
    @property
    def loaded_tare(self): return bool(self.flags & 4)

    def encode(self):
        return (_le(self.request_time, 4) + _le(self.weighing_counter, 4) +
                _le(self.zero_time, 4) + _le(self.stable_duration, 2) +
                bytes([self.flags, self.cal_method]) + _le(self.cal_age, 2) +
                bytes([self.resolution, self.empty_threshold]) + _le(self.epoch, 2) + b"\0")

    @classmethod
    def decode(cls, data):
        data = _exact(data, 23, "weight settings")
        if data[22]: raise MalformedError("weight settings reserved byte is nonzero")
        return cls(_rd(data,0,4), _rd(data,4,4), _rd(data,8,4), _rd(data,12,2),
                   data[14], data[15], _rd(data,16,2), data[18], data[19], _rd(data,20,2))


@dataclass(frozen=True)
class Manifest:
    """The 54-byte manifest every statement and close carries (12.1.5)."""

    cls: int
    vouch: int
    source: int                  # bits 3..0 of byte 2
    upstream: int                # bits 5..4 of byte 2
    boot_counter: int
    statement_counter: int       # restarts at 1 every boot (R9, R41)
    firmware: FirmwareId
    tick: int
    accumulator: int
    sibling: ChannelId
    settings: SettingsRecord

    def __post_init__(self):
        _uint(self.cls, 8, "class")
        if self.cls not in DEFINED_CLASSES:
            raise MalformedError("class %d is reserved" % self.cls)
        vouch_mask = (VOUCH_DEFINED_MASK | VOUCH_WEIGHT_LOADED_TARE
                      if self.cls == CLASS_WEIGHT_SCALE else VOUCH_DEFINED_MASK)
        if _uint(self.vouch, 8, "vouch") & ~vouch_mask:
            raise MalformedError("vouch contains class-reserved bits (0x%02X)"
                                 % self.vouch)
        _uint(self.source, 4, "measurement source")
        _uint(self.upstream, 2, "upstream provenance")
        if self.source not in SOURCES_PER_CLASS[self.cls]:
            raise MalformedError("measurement source %d is not permitted for "
                                 "class %d" % (self.source, self.cls))
        if self.upstream == 3:
            raise MalformedError("upstream provenance 3 is reserved")
        if self.source == SOURCE_RELAYED and self.upstream not in (1, 2):
            raise MalformedError("source 8 (relayed) needs upstream 1 or 2")
        if self.source != SOURCE_RELAYED and self.upstream != 0:
            raise MalformedError("source %d is not relayed; upstream must be 0"
                                 % self.source)
        _uint(self.boot_counter, 32, "boot counter")
        _uint(self.statement_counter, 32, "statement counter")
        if not isinstance(self.firmware, FirmwareId):
            raise TypeError("firmware must be a FirmwareId")
        _uint(self.tick, 32, "tick")
        _uint(self.accumulator, 32, "accumulator")
        if not isinstance(self.sibling, ChannelId):
            raise TypeError("sibling must be a ChannelId")
        if self.cls == CLASS_WEIGHT_SCALE:
            if not isinstance(self.settings, WeightSettingsRecord):
                raise TypeError("weight-scale settings must be WeightSettingsRecord")
        elif not isinstance(self.settings, SettingsRecord):
            raise TypeError("settings must be a SettingsRecord")
        if self.settings.cls != self.cls:
            raise MalformedError("settings record built for class %d inside a "
                                 "class %d manifest"
                                 % (self.settings.cls, self.cls))
        if self.cls == CLASS_WEIGHT_SCALE and bool(
                self.vouch & VOUCH_WEIGHT_LOADED_TARE) != self.settings.loaded_tare:
            raise MalformedError("loaded-tare vouch bit and weight flag disagree")
        if self.cls == CLASS_WEIGHT_SCALE and self.accumulator > 0xFFFF:
            raise MalformedError("weight accumulator contains 0.01 kg in u16")
        # 12.1.5 class 4: "The sibling channel ID is all zero", and the
        # computing/failed sentinels "require a negative label".
        if self.cls == CLASS_WEIGHT_SCALE and self.sibling != NO_SIBLING:
            raise MalformedError("a weight-scale manifest has no sibling channel")
        if (self.cls == CLASS_WEIGHT_SCALE and self.vouch == 0 and
                self.accumulator in (0xFFFE, 0xFFFF)):
            raise MalformedError("a weight sentinel requires a negative label")

    @property
    def negative(self) -> bool:
        return self.vouch != 0

    def encode(self) -> bytes:
        out = (bytes([self.cls, self.vouch,
                      self.source | (self.upstream << 4)])
               + _le(self.boot_counter, 4) + _le(self.statement_counter, 4)
               + self.firmware.encode() + _le(self.tick, 4)
               + _le(self.accumulator, 4) + self.sibling.encode()
               + (self.settings.encode() if self.cls == CLASS_WEIGHT_SCALE else
                  self.settings.encode() + bytes(4)))
        assert len(out) == MANIFEST_LEN
        return out

    @classmethod
    def decode(cls, data) -> "Manifest":
        data = _exact(data, MANIFEST_LEN, "manifest")
        if data[2] & 0xC0:
            raise MalformedError("measurement source bits 7..6 are reserved")
        if any(data[50:54]) and data[0] != CLASS_WEIGHT_SCALE:
            raise MalformedError("manifest class tail (bytes 50..53) is "
                                 "reserved in every v1 class")
        klass = data[0]
        if klass not in DEFINED_CLASSES:
            raise MalformedError("class %d is reserved" % klass)
        return cls(cls=klass, vouch=data[1], source=data[2] & 0x0F,
                   upstream=(data[2] >> 4) & 3,
                   boot_counter=_rd(data, 3, 4),
                   statement_counter=_rd(data, 7, 4),
                   firmware=FirmwareId.decode(data[11:19]),
                   tick=_rd(data, 19, 4), accumulator=_rd(data, 23, 4),
                   sibling=ChannelId.decode(data[27:31]),
                   settings=(WeightSettingsRecord.decode(data[31:54])
                             if klass == CLASS_WEIGHT_SCALE else
                             SettingsRecord.decode(data[31:50], klass)))


# ── 12.1.6 Statements ───────────────────────────────────────────────────────

TBS_PLAIN_LEN = 32 + 32 + 4 + 1 + 1 + NONCE_LEN + MANIFEST_LEN             # 140
TBS_OPEN_LEN = (32 + 32 + 4 + 1 + 1 + RAW_LEN + CONTEXT_HASH_LEN
                + MANIFEST_LEN + COMPRESSED_LEN + 1)                      # 237
TBS_CLOSE_LEN = 32 + 32 + 4 + 1 + 1 + 32 + MANIFEST_LEN + CLOSE_TAIL_LEN  # 165


def statement_label(manifest: Manifest) -> bytes:
    return LABELS["label_stmt_neg" if manifest.vouch else "label_stmt"]


def close_label(manifest: Manifest, vouch_since_open: int) -> bytes:
    negative = manifest.vouch != 0 or vouch_since_open != 0
    return LABELS["label_close_neg" if negative else "label_close"]


def _session_byte(slot: int, t_code: int) -> int:
    return _bool_bit(slot, "slot") | (_uint(t_code, 2, "T code") << 1)


def _parse_session_byte(value: int):
    if value & 0xF8:
        raise MalformedError("session byte bits 7..3 are reserved (0x%02X)"
                             % value)
    return value & 1, (value >> 1) & 3


def _held(cert_hash_: bytes, serving: ChannelId):
    _exact(cert_hash_, 32, "cert_hash")
    if not isinstance(serving, ChannelId):
        raise TypeError("serving channel must be a ChannelId")
    return bytes(cert_hash_) + serving.encode()


def tbs_plain(cert_hash_: bytes, serving: ChannelId, nonce: bytes,
              manifest: Manifest) -> bytes:
    """label || cert_hash || serving_channel_id || 0x00 || 0x02 || nonce[16]
    || manifest[54]; 140 bytes."""
    _exact(nonce, NONCE_LEN, "nonce")
    out = (statement_label(manifest) + _held(cert_hash_, serving)
           + bytes([STATEMENT_PLAIN, OP_GET_STATEMENT]) + bytes(nonce)
           + manifest.encode())
    assert len(out) == TBS_PLAIN_LEN
    return out


def tbs_open(cert_hash_: bytes, serving: ChannelId, verifier_pub_xy: bytes,
             context_hash: bytes, manifest: Manifest, device_eph_pub: bytes,
             slot: int, t_code: int) -> bytes:
    """label || cert_hash || serving_channel_id || 0x01 || 0x04 ||
    verifier_pub_xy[64] || context_hash[15] || manifest[54] ||
    device_eph_pub[33] || session_byte; 237 bytes."""
    _raw_key(verifier_pub_xy, "verifier key")
    _exact(context_hash, CONTEXT_HASH_LEN, "context hash")
    _compressed_key(device_eph_pub, "device ephemeral key")
    out = (statement_label(manifest) + _held(cert_hash_, serving)
           + bytes([STATEMENT_OPEN, OP_OPEN_SESSION]) + bytes(verifier_pub_xy)
           + bytes(context_hash) + manifest.encode() + bytes(device_eph_pub)
           + bytes([_session_byte(slot, t_code)]))
    assert len(out) == TBS_OPEN_LEN
    return out


def tbs_close(cert_hash_: bytes, serving: ChannelId, open_hash: bytes,
              manifest: Manifest, tail: "CloseTail") -> bytes:
    """close_label || cert_hash || serving_channel_id || 0x02 || 0x05 ||
    open_hash[32] || manifest[54] || close_tail[9]; 165 bytes."""
    _exact(open_hash, 32, "open_hash")
    _check_close_against_manifest(manifest, tail)
    out = (close_label(manifest, tail.vouch_since_open)
           + _held(cert_hash_, serving)
           + bytes([STATEMENT_CLOSE, OP_SESSION_CTL]) + bytes(open_hash)
           + manifest.encode() + tail.encode())
    assert len(out) == TBS_CLOSE_LEN
    return out


@dataclass(frozen=True)
class PlainStatement:
    manifest: Manifest
    signature: bytes

    subtype = STATEMENT_PLAIN

    def __post_init__(self):
        _exact(self.signature, SIG_LEN, "signature")

    def encode(self) -> bytes:
        return self.manifest.encode() + bytes(self.signature)

    @classmethod
    def decode(cls, data) -> "PlainStatement":
        data = _exact(data, PLAIN_OBJECT_LEN, "plain statement")
        return cls(Manifest.decode(data[:54]), data[54:118])

    def tbs(self, cert_hash_, serving, nonce) -> bytes:
        return tbs_plain(cert_hash_, serving, nonce, self.manifest)


@dataclass(frozen=True)
class OpeningStatement:
    manifest: Manifest
    device_eph_pub: bytes
    slot: int
    t_code: int
    signature: bytes

    subtype = STATEMENT_OPEN

    def __post_init__(self):
        _compressed_key(self.device_eph_pub, "device ephemeral key")
        _session_byte(self.slot, self.t_code)
        _exact(self.signature, SIG_LEN, "signature")

    def encode(self) -> bytes:
        return (self.manifest.encode() + bytes(self.device_eph_pub)
                + bytes([_session_byte(self.slot, self.t_code)])
                + bytes(self.signature))

    @classmethod
    def decode(cls, data) -> "OpeningStatement":
        data = _exact(data, OPEN_OBJECT_LEN, "session-opening statement")
        slot, t_code = _parse_session_byte(data[87])
        return cls(Manifest.decode(data[:54]), data[54:87], slot, t_code,
                   data[88:152])

    def tbs(self, cert_hash_, serving, verifier_pub_xy, context_hash) -> bytes:
        return tbs_open(cert_hash_, serving, verifier_pub_xy, context_hash,
                        self.manifest, self.device_eph_pub, self.slot,
                        self.t_code)


@dataclass(frozen=True)
class CloseTail:
    """close_tail, 9 bytes (12.1.11)."""

    slot: int
    close_device_time: int
    dev_norm_low: int
    dev_norm_high: int
    dev_norm_was_unavailable: int
    vouch_since_open: int

    def __post_init__(self):
        _bool_bit(self.slot, "slot")
        _uint(self.close_device_time, 32, "close device time")
        _s8(self.dev_norm_low, "lowest dev_norm")
        _s8(self.dev_norm_high, "highest dev_norm")
        _bool_bit(self.dev_norm_was_unavailable, "dev_norm unavailable flag")
        if _uint(self.vouch_since_open, 8, "vouch since open") & \
                ~VOUCH_DEFINED_MASK:
            raise MalformedError("vouch-since-open bits 5..7 are reserved")
        low, high = self.dev_norm_low, self.dev_norm_high
        if (low == DEV_NORM_UNAVAILABLE) != (high == DEV_NORM_UNAVAILABLE) or \
                (low != DEV_NORM_UNAVAILABLE and low > high) or \
                (low == DEV_NORM_UNAVAILABLE and
                 not self.dev_norm_was_unavailable):
            raise MalformedError("inconsistent dev_norm range (%d, %d, "
                                 "flag %d) (R10)"
                                 % (low, high, self.dev_norm_was_unavailable))

    def encode(self) -> bytes:
        return (bytes([self.slot]) + _le(self.close_device_time, 4)
                + _s8_byte(self.dev_norm_low) + _s8_byte(self.dev_norm_high)
                + bytes([self.dev_norm_was_unavailable,
                         self.vouch_since_open]))

    @classmethod
    def decode(cls, data) -> "CloseTail":
        data = _exact(data, CLOSE_TAIL_LEN, "close tail")
        if data[0] & 0xFE:
            raise MalformedError("close session byte bits 7..1 are reserved")
        if data[7] & 0xFE:
            raise MalformedError("close flags bits 7..1 are reserved")
        return cls(data[0] & 1, _rd(data, 1, 4), _s8_of(data[5]),
                   _s8_of(data[6]), data[7] & 1, data[8])


def _check_close_against_manifest(manifest: Manifest, tail: CloseTail) -> None:
    if manifest.vouch & ~tail.vouch_since_open:
        raise MalformedError("close manifest vouch 0x%02X is not contained "
                             "in vouch-since-open 0x%02X (R10)"
                             % (manifest.vouch, tail.vouch_since_open))


@dataclass(frozen=True)
class CloseStatement:
    manifest: Manifest
    tail: CloseTail
    signature: bytes

    subtype = STATEMENT_CLOSE

    def __post_init__(self):
        _exact(self.signature, SIG_LEN, "signature")
        _check_close_against_manifest(self.manifest, self.tail)

    @property
    def negative(self) -> bool:
        return self.manifest.vouch != 0 or self.tail.vouch_since_open != 0

    def encode(self) -> bytes:
        return self.manifest.encode() + self.tail.encode() + \
            bytes(self.signature)

    @classmethod
    def decode(cls, data) -> "CloseStatement":
        data = _exact(data, CLOSE_OBJECT_LEN, "close")
        return cls(Manifest.decode(data[:54]), CloseTail.decode(data[54:63]),
                   data[63:127])

    def tbs(self, cert_hash_, serving, open_hash) -> bytes:
        return tbs_close(cert_hash_, serving, open_hash, self.manifest,
                         self.tail)


def decode_statement_object(subtype: int, data):
    """The statement object for a 12.1.6 subtype."""
    if subtype == STATEMENT_PLAIN:
        return PlainStatement.decode(data)
    if subtype == STATEMENT_OPEN:
        return OpeningStatement.decode(data)
    if subtype == STATEMENT_CLOSE:
        return CloseStatement.decode(data)
    raise MalformedError("statement subtype 0x%02X is reserved" % subtype)


# ── 12.1.7 Session keys ─────────────────────────────────────────────────────


@dataclass(frozen=True)
class SessionKeys:
    z: bytes
    prk: bytes
    okm: bytes

    @property
    def k_d2v(self) -> bytes:
        return self.okm[:16]

    @property
    def k_v2d(self) -> bytes:
        return self.okm[16:32]


def derive_session_keys(z: bytes, open_hash: bytes) -> SessionKeys:
    """PRK = HKDF-Extract(label_kdf, Z); OKM = HKDF-Expand(PRK, open_hash, 32);
    K_d2v = OKM[0..15], K_v2d = OKM[16..31]."""
    z = _exact(z, 32, "Z")
    open_hash = _exact(open_hash, 32, "open_hash")
    prk = p256.hkdf_extract(LABELS["label_kdf"], z)
    okm = p256.hkdf_expand(prk, open_hash, 32)
    return SessionKeys(z, prk, okm)


def ecdh_device(device_eph_d: int, verifier_pub_xy: bytes) -> bytes:
    """Z on the device side: the verifier's key arrives as X||Y."""
    return p256.ecdh(device_eph_d, p256.decode_raw(
        _raw_key(verifier_pub_xy, "verifier key")))


def ecdh_verifier(verifier_d: int, device_eph_pub: bytes) -> bytes:
    """Z on the verifier side: the device's key arrives compressed."""
    return p256.ecdh(verifier_d, p256.decode_compressed(
        _compressed_key(device_eph_pub, "device ephemeral key")))


# ── 12.1.9 MAC inputs and the tag ───────────────────────────────────────────


def _slot(value) -> int:
    return _bool_bit(value, "slot")


def _t_code(value) -> int:
    if _uint(value, 8, "T code") > 3:
        raise MalformedError("T code %d is outside 0..3" % value)
    return value


def _control_counter(value) -> int:
    _uint(value, 32, "counter")
    if value == 0 or value == COUNTER_TERMINAL:
        raise MalformedError("a control counter starts at 1, and 0xFFFFFFFF "
                             "is the terminal notice's; got 0x%X" % value)
    return value


@dataclass(frozen=True)
class CheckpointInput:
    slot: int
    tick: int
    t_code: int
    accumulator: int
    epoch: int

    msg = MSG_CHECKPOINT
    length = 15

    def __post_init__(self):
        _slot(self.slot)
        _uint(self.tick, 32, "tick")
        _t_code(self.t_code)
        _uint(self.accumulator, 32, "accumulator")
        _uint(self.epoch, 16, "epoch")
        if self.tick % (1 << self.t_code):
            raise MalformedError("a checkpoint exists only at a tick divisible "
                                 "by 2^c (tick %d, c %d)"
                                 % (self.tick, self.t_code))

    def encode(self) -> bytes:
        return (bytes([DOM_PROVENANCE, DIR_D2V, MSG_CHECKPOINT, self.slot])
                + _le(self.tick, 4) + bytes([self.t_code])
                + _le(self.accumulator, 4) + _le(self.epoch, 2))

    @property
    def index(self) -> int:
        return self.tick >> self.t_code


@dataclass(frozen=True)
class StateInput:
    slot: int
    eff_tick: int
    epoch: int

    msg = MSG_STATE
    length = 10

    def __post_init__(self):
        _slot(self.slot)
        _uint(self.eff_tick, 32, "effective tick")
        _uint(self.epoch, 16, "epoch")

    def encode(self) -> bytes:
        return (bytes([DOM_PROVENANCE, DIR_D2V, MSG_STATE, self.slot])
                + _le(self.eff_tick, 4) + _le(self.epoch, 2))


@dataclass(frozen=True)
class TChangeInput:
    """T-change notice; also the start notice (counter 0) and the terminal
    notice (end_reason != 0, counter 0xFFFFFFFF). `granted_t_code` is the
    2-bit granted T code (R4)."""

    slot: int
    eff_tick: int
    granted_t_code: int
    refused: int
    end_reason: int
    counter: int

    msg = MSG_T_CHANGE
    length = 15

    def __post_init__(self):
        _slot(self.slot)
        _uint(self.eff_tick, 32, "effective tick")
        _t_code(self.granted_t_code)
        _bool_bit(self.refused, "refused")
        _uint(self.end_reason, 8, "end_reason")
        _uint(self.counter, 32, "counter")
        if self.end_reason > END_LIFETIME:
            raise MalformedError("end_reason 0x%02X is reserved (0x04..0xFF)"
                                 % self.end_reason)
        if self.end_reason != END_NONE:
            if self.counter != COUNTER_TERMINAL or self.refused:
                raise MalformedError("a terminal notice has counter 0xFFFFFFFF "
                                     "and refused = 0")
        else:
            if self.counter == COUNTER_TERMINAL:
                raise MalformedError("counter 0xFFFFFFFF is the terminal "
                                     "notice's; end_reason must be non-zero")
            if self.counter == 0 and self.refused:
                raise MalformedError("the start notice has refused = 0")

    def encode(self) -> bytes:
        return (bytes([DOM_PROVENANCE, DIR_D2V, MSG_T_CHANGE, self.slot])
                + _le(self.eff_tick, 4)
                + bytes([self.granted_t_code, self.refused, self.end_reason])
                + _le(self.counter, 4))

    @property
    def kind(self) -> str:
        if self.end_reason:
            return "terminal"
        return "start" if self.counter == 0 else "t_change"


@dataclass(frozen=True)
class EchoInput:
    slot: int
    counter: int
    device_time: int

    msg = MSG_ECHO
    length = 12

    def __post_init__(self):
        _slot(self.slot)
        _control_counter(self.counter)
        _uint(self.device_time, 32, "device time")

    def encode(self) -> bytes:
        return (bytes([DOM_PROVENANCE, DIR_D2V, MSG_ECHO, self.slot])
                + _le(self.counter, 4) + _le(self.device_time, 4))


@dataclass(frozen=True)
class FinalInput:
    slot: int
    counter: int
    device_time: int
    accumulator: int
    epoch: int

    msg = MSG_FINAL
    length = 18

    def __post_init__(self):
        _slot(self.slot)
        _control_counter(self.counter)
        _uint(self.device_time, 32, "device time")
        _uint(self.accumulator, 32, "accumulator")
        _uint(self.epoch, 16, "epoch")

    def encode(self) -> bytes:
        return (bytes([DOM_PROVENANCE, DIR_D2V, MSG_FINAL, self.slot])
                + _le(self.counter, 4) + _le(self.device_time, 4)
                + _le(self.accumulator, 4) + _le(self.epoch, 2))


@dataclass(frozen=True)
class ControlInput:
    """control = dom || 0x06 || sub_op || slot || T_code || counter; 9 B.
    T_code is inside the MAC whatever the sub-op (12.1.10)."""

    sub_op: int
    slot: int
    t_code: int
    counter: int

    length = 9

    def __post_init__(self):
        _uint(self.sub_op, 8, "sub_op")
        if self.sub_op == SUBOP_SPARE:
            raise SpareSubOpError("sub-op 3 is dropped before its MAC")
        if self.sub_op > SUBOP_SPARE:
            raise MalformedError("sub_op %d is outside 0..3" % self.sub_op)
        _slot(self.slot)
        _t_code(self.t_code)
        _control_counter(self.counter)

    def encode(self) -> bytes:
        return (bytes([DOM_PROVENANCE, DIR_V2D, self.sub_op, self.slot,
                       self.t_code]) + _le(self.counter, 4))


MAC_INPUT_TYPES = {MSG_CHECKPOINT: CheckpointInput, MSG_STATE: StateInput,
                   MSG_T_CHANGE: TChangeInput, MSG_ECHO: EchoInput,
                   MSG_FINAL: FinalInput}


def decode_mac_input(data):
    """Any of the seven fixed-length MAC inputs back to its fields."""
    data = _bytes(data, "MAC input")
    if len(data) < 3 or data[0] != DOM_PROVENANCE:
        raise MalformedError("a provenance MAC input starts with dom 0x07")
    if data[1] == DIR_V2D:
        _exact(data, ControlInput.length, "control MAC input")
        return ControlInput(data[2], data[3], data[4], _rd(data, 5, 4))
    if data[1] != DIR_D2V:
        raise MalformedError("direction byte 0x%02X is not 0x05 or 0x06"
                             % data[1])
    kind = MAC_INPUT_TYPES.get(data[2])
    if kind is None:
        raise MalformedError("device-to-verifier message type 0x%02X is not "
                             "defined" % data[2])
    _exact(data, kind.length, "%s MAC input" % kind.__name__)
    slot = data[3]
    if kind is CheckpointInput:
        return kind(slot, _rd(data, 4, 4), data[8], _rd(data, 9, 4),
                    _rd(data, 13, 2))
    if kind is StateInput:
        return kind(slot, _rd(data, 4, 4), _rd(data, 8, 2))
    if kind is TChangeInput:
        return kind(slot, _rd(data, 4, 4), data[8], data[9], data[10],
                    _rd(data, 11, 4))
    if kind is EchoInput:
        return kind(slot, _rd(data, 4, 4), _rd(data, 8, 4))
    return kind(slot, _rd(data, 4, 4), _rd(data, 8, 4), _rd(data, 12, 4),
                _rd(data, 16, 2))


def full_tag(key: bytes, mac_input) -> bytes:
    """AES-128-CMAC(key, input): the full 128-bit tag (12.1.9)."""
    key = _exact(key, 16, "session key")
    data = mac_input.encode() if hasattr(mac_input, "encode") else \
        _bytes(mac_input, "MAC input")
    return radiant_crypto.cmac(key, data)


def ant_tag(key: bytes, mac_input) -> bytes:
    """The ANT carriage's 32-bit tag: the first four bytes of the full CMAC,
    in output order (12.3.7)."""
    return full_tag(key, mac_input)[:ANT_TAG_LEN]


# ── 12.3.7 Session pages (0xF5) ─────────────────────────────────────────────


@dataclass(frozen=True)
class CheckpointPage:
    slot: int
    epoch_bits: int              # k_e = 1
    index_bits: int              # k_i = 5
    accumulator_bits: int        # k_a = 16
    tag: bytes

    def __post_init__(self):
        _bool_bit(self.slot, "slot")
        _uint(self.epoch_bits, K_E, "epoch bits")
        _uint(self.index_bits, K_I, "index bits")
        _uint(self.accumulator_bits, K_A, "accumulator bits")
        _exact(self.tag, ANT_TAG_LEN, "tag")

    def encode(self) -> bytes:
        return (bytes([PAGE_SESSION, (self.slot << 6) | (self.epoch_bits << 5)
                       | self.index_bits])
                + _le(self.accumulator_bits, 2) + bytes(self.tag))


@dataclass(frozen=True)
class NoticePage:
    """A notice page: `type` 0 state, 1 T change / start / terminal, 2 time
    echo, 3 final page; `value` is the 20-bit V; `fields` its named parts."""

    slot: int
    type: int
    value: int
    tag: bytes

    def __post_init__(self):
        _bool_bit(self.slot, "slot")
        _uint(self.type, 2, "notice type")
        _uint(self.value, 20, "notice value V")
        _exact(self.tag, ANT_TAG_LEN, "tag")

    def encode(self) -> bytes:
        return (bytes([PAGE_SESSION, 0x80 | (self.slot << 6) | (self.type << 4)
                       | (self.value >> 16)])
                + _le(self.value & 0xFFFF, 2) + bytes(self.tag))

    @property
    def fields(self) -> dict:
        v = self.value
        if self.type == NOTICE_STATE:
            return {"epoch_bits": v >> 14, "eff_tick_bits": v & 0x3FFF}
        if self.type == NOTICE_T_CHANGE:
            return {"refused": v >> 19, "granted_t_code": (v >> 17) & 3,
                    "end_reason": (v >> 14) & 7, "eff_tick_bits": v & 0x3FFF}
        if self.type == NOTICE_ECHO:
            return {"counter_bits": v >> 17, "device_time_bits": v & 0x1FFFF}
        return {"epoch_bits": v >> 16, "accumulator_bits": v & 0xFFFF}


def checkpoint_page(key: bytes, mac_input: CheckpointInput) -> bytes:
    """The finished 8-byte checkpoint page for full field values."""
    m = mac_input
    return CheckpointPage(m.slot, m.epoch & 1, m.index & 0x1F,
                          m.accumulator & 0xFFFF, ant_tag(key, m)).encode()


def notice_value(mac_input) -> tuple:
    """(notice type, V) the carriage puts on air for a notice MAC input."""
    m = mac_input
    if isinstance(m, StateInput):
        return NOTICE_STATE, ((m.epoch & 0x3F) << 14) | (m.eff_tick & 0x3FFF)
    if isinstance(m, TChangeInput):
        return NOTICE_T_CHANGE, ((m.refused << 19) | (m.granted_t_code << 17)
                                 | (m.end_reason << 14)
                                 | (m.eff_tick & 0x3FFF))
    if isinstance(m, EchoInput):
        return NOTICE_ECHO, ((m.counter & 7) << 17) | (m.device_time & 0x1FFFF)
    if isinstance(m, FinalInput):
        return NOTICE_FINAL, ((m.epoch & 0xF) << 16) | (m.accumulator & 0xFFFF)
    raise TypeError("not a notice MAC input: %r" % (m,))


def notice_page(key: bytes, mac_input) -> bytes:
    """The finished 8-byte notice page for full field values."""
    kind, value = notice_value(mac_input)
    return NoticePage(mac_input.slot, kind, value,
                      ant_tag(key, mac_input)).encode()


def session_page(key: bytes, mac_input) -> bytes:
    if isinstance(mac_input, CheckpointInput):
        return checkpoint_page(key, mac_input)
    return notice_page(key, mac_input)


def decode_session_page(page):
    """A page 0xF5 into what it carries. Every bit is defined; the only
    reserved values are end_reason 4..7 in a type-1 notice."""
    page = _exact(page, FRAME_LEN, "page")
    if page[0] != PAGE_SESSION:
        raise MalformedError("not page 0xF5")
    b1 = page[1]
    slot = (b1 >> 6) & 1
    low16 = _rd(page, 2, 2)
    tag = page[4:8]
    if not b1 & 0x80:
        return CheckpointPage(slot, (b1 >> 5) & 1, b1 & 0x1F, low16, tag)
    kind = (b1 >> 4) & 3
    value = ((b1 & 0x0F) << 16) | low16
    notice = NoticePage(slot, kind, value, tag)
    if kind == NOTICE_T_CHANGE and notice.fields["end_reason"] > END_LIFETIME:
        raise ReservedNoticeError("notice end_reason %d is reserved (4..7)"
                             % notice.fields["end_reason"])
    return notice


# ── 12.3.2 / 12.3.3 Request frames (0xF6, inbound acknowledged) ─────────────


@dataclass(frozen=True)
class RequestFrame:
    index: int
    count: int
    op: int
    transfer_id: int
    payload: bytes               # five bytes

    def __post_init__(self):
        _uint(self.index, 4, "frame index")
        if not 1 <= self.count <= 16:
            raise MalformedError("frame count %d is outside 1..16" % self.count)
        _uint(self.op, 4, "op")
        _uint(self.transfer_id, 4, "transfer id")
        _exact(self.payload, 5, "request payload")

    def encode(self) -> bytes:
        return bytes([PAGE_TRANSFER, (self.index << 4) | (self.count - 1),
                      (self.op << 4) | self.transfer_id]) + bytes(self.payload)

    @property
    def op_byte(self) -> int:
        return (self.op << 4) | self.transfer_id


def decode_request_frame(frame) -> RequestFrame:
    """One inbound 0xF6 frame. Raises UnknownOpError for ops 0 and 6..15
    (NOT_SUPPORTED, detail 0, decided before anything else in the frame), and
    MalformedError for a count that is not the op's (detail 1). Reserved
    payload bits are the op's payload decoder's (they need the whole
    request)."""
    frame = _exact(frame, FRAME_LEN, "request frame")
    if frame[0] != PAGE_TRANSFER:
        raise MalformedError("not page 0xF6")
    op = frame[2] >> 4
    if op not in OPS:
        raise UnknownOpError("op %d is reserved" % op)
    index = frame[1] >> 4
    count = (frame[1] & 0x0F) + 1
    expected = OPS[op][1]
    if count != expected:
        raise MalformedError("%s has %d frames; this frame says %d"
                             % (OPS[op][0], expected, count))
    if index >= count:
        raise MalformedError("frame index %d of a %d-frame request (R5)"
                             % (index, count))
    return RequestFrame(index, count, op, frame[2] & 0x0F, frame[3:8])


def split_request(op: int, transfer_id: int, payload: bytes) -> list:
    """A request's payload into its frames, in index order."""
    if op not in OPS:
        raise UnknownOpError("op %d is reserved" % op)
    count = OPS[op][1]
    payload = _exact(payload, 5 * count, "%s payload" % OPS[op][0])
    return [RequestFrame(i, count, op, transfer_id,
                         payload[5 * i:5 * i + 5]).encode()
            for i in range(count)]


def join_request(frames) -> tuple:
    """Frames of one complete request (any order, duplicates allowed) to
    (op, transfer id, payload). Every frame must carry the same op, transfer
    id and count (12.3.2)."""
    decoded = [f if isinstance(f, RequestFrame) else decode_request_frame(f)
               for f in frames]
    if not decoded:
        raise MalformedError("no frames")
    first = decoded[0]
    parts = {}
    for f in decoded:
        if (f.op, f.transfer_id, f.count) != (first.op, first.transfer_id,
                                              first.count):
            raise MalformedError("frames of different requests cannot be "
                                 "merged")
        if f.index in parts and parts[f.index] != f.payload:
            raise MalformedError("two different payloads for frame %d"
                                 % f.index)
        parts[f.index] = f.payload
    missing = [i for i in range(first.count) if i not in parts]
    if missing:
        raise MalformedError("request incomplete; missing frames %s" % missing)
    return first.op, first.transfer_id, b"".join(parts[i]
                                                 for i in range(first.count))


def _selector(sel: int, suites, what: str) -> int:
    """A request's suite selector (12.3.3): 0, or a suite the device holds.
    Anything else is malformed (NOT_SUPPORTED detail 1), which is also what
    a device without selectors answers for the then-reserved byte."""
    if sel != SUITE_DEFAULT and sel not in suites:
        raise MalformedError("%s suite selector 0x%02X names a suite this "
                             "device does not hold" % (what, sel))
    return sel


def get_cert_payload(suite: int = SUITE_DEFAULT) -> bytes:
    """[0] the suite selector (0 = the device's own), [1..4] reserved."""
    return bytes([_uint(suite, 8, "suite selector")]) + bytes(4)


def decode_get_cert_payload(payload, suites=PRODUCTION_SUITES) -> int:
    """The selector. `suites` are the ones the device holds."""
    payload = _exact(payload, 5, "GET_CERT payload")
    if any(payload[1:]):
        raise MalformedError("GET_CERT payload bytes 1..4 are reserved")
    return _selector(payload[0], suites, "GET_CERT")


def get_statement_payload(nonce: bytes, suite: int = SUITE_DEFAULT) -> bytes:
    """The suite selector, 3 reserved bytes, then the 16-byte nonce (the
    last frame carries 40 nonce bits)."""
    return bytes([_uint(suite, 8, "suite selector")]) + bytes(3) + \
        _exact(nonce, NONCE_LEN, "nonce")


def decode_get_statement_payload(payload, suites=PRODUCTION_SUITES) -> bytes:
    payload = _exact(payload, 20, "GET_STATEMENT payload")
    if any(payload[1:4]):
        raise MalformedError("GET_STATEMENT payload bytes 1..3 are reserved")
    _selector(payload[0], suites, "GET_STATEMENT")
    return payload[4:]


@dataclass(frozen=True)
class Resend:
    """RESEND payload: byte [0] = kind (7..6) | toggle (5) | slot (4) |
    H, held opening statement (3, R43) | reserved (2..0); then the mask.

    R43 (replacing R37): H may be set only with kind 1. Kind 1 with H = 1
    names that slot's held opening statement (the slot bit is the slot);
    kind 1 with H = 0 names the shared buffer's object and the slot bit is
    reserved. A close (kind 3) uses the slot bit as before. On kind 0 the
    slot bit is reserved (R6)."""

    kind: int
    toggle: int
    slot: int
    mask: int
    held_open: int = 0

    def __post_init__(self):
        _uint(self.kind, 2, "RESEND kind")
        _bool_bit(self.toggle, "transfer toggle")
        _bool_bit(self.slot, "slot")
        _bool_bit(self.held_open, "held opening statement bit")
        _uint(self.mask, 32, "missing-frame mask")
        if self.kind == KIND_STATUS:
            raise MalformedError("RESEND names kind 2, and a status frame is "
                                 "not an object (R6)")
        if self.held_open and self.kind != KIND_STATEMENT:
            raise MalformedError("RESEND H bit set with kind %d; H is for kind "
                                 "1 only (R43)" % self.kind)
        slot_named = self.kind == KIND_CLOSE or \
            (self.kind == KIND_STATEMENT and self.held_open)
        if self.slot and not slot_named:
            raise MalformedError("RESEND slot bit set for kind %d with H = %d; "
                                 "it is reserved unless the RESEND names a "
                                 "close or a held opening statement (R6, R43)"
                                 % (self.kind, self.held_open))
        if self.mask == 0:
            raise MalformedError("RESEND with an empty missing-frame mask "
                                 "(R6; not counted against the RESEND cap)")

    def payload(self) -> bytes:
        return bytes([(self.kind << 6) | (self.toggle << 5)
                      | (self.slot << 4) | (self.held_open << 3)]) + \
            _le(self.mask, 4)

    @classmethod
    def decode(cls, payload) -> "Resend":
        payload = _exact(payload, 5, "RESEND payload")
        if payload[0] & 0x07:
            raise MalformedError("RESEND byte 0 bits 2..0 are reserved")
        return cls(payload[0] >> 6, (payload[0] >> 5) & 1, (payload[0] >> 4) & 1,
                   _rd(payload, 1, 4), (payload[0] >> 3) & 1)

    def frames(self) -> list:
        """The frame indices the mask names, in index order."""
        return [i for i in range(32) if self.mask >> i & 1]

    def frames_of(self, frame_count: int) -> list:
        """The frames to re-send for an object of `frame_count` frames:
        mask bits beyond the object's frame count are ignored, and a mask
        that names no frame of the object counts as empty, so malformed
        (12.3.3)."""
        if not 1 <= frame_count <= MAX_RESPONSE_FRAMES:
            raise ValueError("an object has 1..32 frames")
        named = [i for i in self.frames() if i < frame_count]
        if not named:
            raise MalformedError("RESEND mask names no frame of a %d-frame "
                                 "object, so it counts as empty (12.3.3)"
                                 % frame_count)
        return named


@dataclass(frozen=True)
class OpenSession:
    verifier_pub_xy: bytes
    t_code: int
    context_hash: bytes

    def __post_init__(self):
        _raw_key(self.verifier_pub_xy, "verifier key")
        _t_code(self.t_code)
        _exact(self.context_hash, CONTEXT_HASH_LEN, "context hash")

    def payload(self) -> bytes:
        return (bytes(self.verifier_pub_xy) + bytes([self.t_code])
                + bytes(self.context_hash))

    @classmethod
    def decode(cls, payload) -> "OpenSession":
        """80 bytes; a verifier key off the curve or the identity is malformed
        (NOT_SUPPORTED detail 1, 12.3.5)."""
        payload = _exact(payload, 80, "OPEN_SESSION payload")
        if payload[64] & 0xFC:
            raise MalformedError("OPEN_SESSION T byte bits 7..2 are reserved")
        return cls(payload[:64], payload[64] & 3, payload[65:80])


@dataclass(frozen=True)
class SessionCtl:
    """The SESSION_CTL payload: slot, sub-op, T code, counter low 3, tag[0..3]."""

    slot: int
    sub_op: int
    t_code: int
    counter_bits: int
    tag: bytes

    def __post_init__(self):
        _bool_bit(self.slot, "slot")
        _uint(self.sub_op, 2, "sub_op")
        _uint(self.t_code, 2, "T code")
        _uint(self.counter_bits, 3, "counter low 3")
        _exact(self.tag, ANT_TAG_LEN, "tag")

    def payload(self) -> bytes:
        return bytes([(self.slot << 7) | (self.sub_op << 5) | (self.t_code << 3)
                      | self.counter_bits]) + bytes(self.tag)

    @classmethod
    def decode(cls, payload, *, allow_spare: bool = False) -> "SessionCtl":
        """Every bit is defined. Sub-op 3 raises SpareSubOpError (dropped
        before the MAC, 12.1.10) unless `allow_spare`."""
        payload = _exact(payload, 5, "SESSION_CTL payload")
        b = payload[0]
        ctl = cls(b >> 7, (b >> 5) & 3, (b >> 3) & 3, b & 7, payload[1:5])
        if ctl.sub_op == SUBOP_SPARE and not allow_spare:
            raise SpareSubOpError("sub-op 3 is dropped before its MAC")
        return ctl

    @classmethod
    def build(cls, key: bytes, control: ControlInput) -> "SessionCtl":
        """The payload for a full control MAC input, under K_v2d."""
        return cls(control.slot, control.sub_op, control.t_code,
                   control.counter & 7, ant_tag(key, control))


def decode_request(op: int, payload):
    """A reassembled request payload into its op's object."""
    if op == OP_GET_CERT:
        decode_get_cert_payload(payload)
        return None
    if op == OP_GET_STATEMENT:
        return decode_get_statement_payload(payload)
    if op == OP_RESEND:
        return Resend.decode(payload)
    if op == OP_OPEN_SESSION:
        return OpenSession.decode(payload)
    if op == OP_SESSION_CTL:
        return SessionCtl.decode(payload)
    raise UnknownOpError("op %d is reserved" % op)


# ── 12.3.16 Large-object carriage (ADR 0030) ────────────────────────────────
#
# Only for an object over 190 bytes; no suite 1 object is one. Op 6 stays out
# of OPS: a production device without large-object carriage answers it as an
# unknown op, and the reference model is that device.

OP_GET_SEGMENTS = 6
LOBJ_SEG_LEN = 256
LOBJ_MAX_SEGS = 64
LOBJ_MAX_LEN = LOBJ_SEG_LEN * LOBJ_MAX_SEGS     # 16 384
LOBJ_DESC_LEN = 12
LOBJ_DESC_FLAG = 0x80                           # subtype bit 7
LOBJ_HDR_LEN = 8
LOBJ_MASK_BITS = 24
OBJECT_MAX_LEN = 190             # the page carriage's limit (12.3.5)


@dataclass(frozen=True)
class LargeObjectDescriptor:
    """The 12-byte descriptor a device sends in place of an object over 190
    bytes (12.3.16), under that object's kind and toggle, subtype bit 7."""

    length: int
    segments: int
    rf: int
    period: int
    channel_id: bytes

    def __post_init__(self):
        if not OBJECT_MAX_LEN < self.length <= LOBJ_MAX_LEN:
            raise MalformedError("large-object length %d is outside 191..%d"
                                 % (self.length, LOBJ_MAX_LEN))
        if self.segments != -(-self.length // LOBJ_SEG_LEN):
            raise MalformedError("descriptor says %d segments for %d bytes"
                                 % (self.segments, self.length))

    @classmethod
    def decode(cls, data) -> "LargeObjectDescriptor":
        data = _exact(data, LOBJ_DESC_LEN, "large-object descriptor")
        if any(data[10:12]):
            raise MalformedError("descriptor bytes 10..11 are reserved")
        return cls(int.from_bytes(data[0:2], "little"), data[2], data[3],
                   int.from_bytes(data[4:6], "little"), bytes(data[6:10]))

    def encode(self) -> bytes:
        return (_le(self.length, 2) + bytes([self.segments, self.rf])
                + _le(self.period, 2) + _exact(self.channel_id, 4, "channel ID")
                + bytes(2))


def get_segments_payload(kind: int, toggle: int, first: int,
                         mask24: int) -> bytes:
    """GET_SEGMENTS (op 6): kind | toggle, the first segment, a 24-bit mask
    (bit i = segment first + i)."""
    if kind not in (KIND_CERT, KIND_STATEMENT, KIND_CLOSE) or toggle not in (0, 1):
        raise MalformedError("GET_SEGMENTS names kind %d toggle %d"
                             % (kind, toggle))
    if not 0 <= first < LOBJ_MAX_SEGS or not 0 < mask24 < (1 << LOBJ_MASK_BITS):
        raise MalformedError("GET_SEGMENTS first %d mask 0x%x" % (first, mask24))
    return bytes([(kind << 6) | (toggle << 5), first]) + _le(mask24, 3)


@dataclass(frozen=True)
class SegmentBurst:
    kind: int
    toggle: int
    index: int
    object_length: int
    data: bytes

    @classmethod
    def decode(cls, burst) -> "SegmentBurst":
        """One segment's burst: an 8-byte header packet, then the segment
        padded to a multiple of 8 (12.3.16)."""
        burst = bytes(burst)
        if len(burst) < LOBJ_HDR_LEN + 8 or len(burst) % 8:
            raise MalformedError("segment burst of %d bytes" % len(burst))
        h = burst[:LOBJ_HDR_LEN]
        if h[0] & 0x1F or any(h[6:8]):
            raise MalformedError("segment header reserved bits set")
        seg_len = int.from_bytes(h[4:6], "little")
        olen = int.from_bytes(h[2:4], "little")
        body = burst[LOBJ_HDR_LEN:]
        if not 0 < seg_len <= LOBJ_SEG_LEN or \
                len(body) != (seg_len + 7) // 8 * 8:
            raise MalformedError("segment length %d in a %d-byte burst"
                                 % (seg_len, len(burst)))
        if any(body[seg_len:]):
            raise MalformedError("segment padding is not zero")
        return cls(h[0] >> 6, (h[0] >> 5) & 1, h[1], olen, body[:seg_len])


class LargeObjectAssembler:
    """A verifier's reassembly of one large object from segments, and the
    GET_SEGMENTS requests that repair it. A segment that disagrees with the
    descriptor is discarded whole (12.3.16). feed() takes an ANT segment
    burst; feed_segment() takes a segment already out of its carriage's
    header (BLE kind 5, 12.7), and feed() ends in it."""

    def __init__(self, kind: int, toggle: int, desc: LargeObjectDescriptor):
        self.kind, self.toggle, self.desc = kind, toggle, desc
        self.parts = {}

    def _seg_len(self, i: int) -> int:
        return min(LOBJ_SEG_LEN, self.desc.length - i * LOBJ_SEG_LEN)

    def feed(self, burst) -> bool:
        """True when the ANT burst was a segment of this object (its header
        names this kind, toggle and length); see feed_segment()."""
        try:
            s = SegmentBurst.decode(burst)
        except MalformedError:
            return False
        if (s.kind, s.toggle, s.object_length) != \
                (self.kind, self.toggle, self.desc.length):
            return False
        return self.feed_segment(s.index, s.data)

    def feed_segment(self, index: int, data) -> bool:
        """True when `data` is segment `index` of this object: in range and
        exactly that segment's length. The first copy of a segment is kept:
        a repeat (a repair crossing a late original) must match it, and one
        that does not is refused, so a bad copy can never silently replace
        a good one and leave nothing to repair. The caller has already
        matched the carriage header's kind, toggle and object length."""
        data = bytes(data)
        if not 0 <= index < self.desc.segments or \
                len(data) != self._seg_len(index):
            return False
        have = self.parts.setdefault(index, data)
        return have == data

    def missing(self) -> list:
        return [i for i in range(self.desc.segments) if i not in self.parts]

    def done(self) -> bool:
        return not self.missing()

    def requests(self) -> list:
        """GET_SEGMENTS payloads naming every missing segment, 24 at a time
        from the lowest missing one."""
        out, miss = [], self.missing()
        while miss:
            first = miss[0]
            mask = 0
            for i in miss:
                if i - first < LOBJ_MASK_BITS:
                    mask |= 1 << (i - first)
            out.append(get_segments_payload(self.kind, self.toggle, first, mask))
            miss = [i for i in miss if i - first >= LOBJ_MASK_BITS]
        return out

    def object(self) -> bytes:
        if not self.done():
            raise MalformedError("large object incomplete; missing %s"
                                 % self.missing())
        return b"".join(self.parts[i] for i in range(self.desc.segments))


# ── 12.3.5 Response frames and status (0xF6, outbound broadcast) ────────────

OBJECT_SHAPES = {   # (kind, subtype) -> object length
    (KIND_CERT, 0x00): CERT_LEN,
    (KIND_STATEMENT, STATEMENT_PLAIN): PLAIN_OBJECT_LEN,
    (KIND_STATEMENT, STATEMENT_OPEN): OPEN_OBJECT_LEN,
    (KIND_CLOSE, STATEMENT_CLOSE): CLOSE_OBJECT_LEN,
}


def object_frame_count(length: int) -> int:
    """Frames for an object of `length` bytes: four in frame 0, six after."""
    return 1 + max(0, -(-(length - 4) // 6))


@dataclass(frozen=True)
class ResponseFrame:
    kind: int
    toggle: int
    index: int
    data: bytes                  # six bytes

    def __post_init__(self):
        _uint(self.kind, 2, "kind")
        _bool_bit(self.toggle, "transfer toggle")
        _uint(self.index, 5, "frame index")
        _exact(self.data, 6, "response frame data")

    def encode(self) -> bytes:
        return bytes([PAGE_TRANSFER, (self.kind << 6) | (self.toggle << 5)
                      | self.index]) + bytes(self.data)


def decode_response_frame(frame) -> ResponseFrame:
    frame = _exact(frame, FRAME_LEN, "response frame")
    if frame[0] != PAGE_TRANSFER:
        raise MalformedError("not page 0xF6")
    return ResponseFrame(frame[1] >> 6, (frame[1] >> 5) & 1, frame[1] & 0x1F,
                         frame[2:8])


def split_object(kind: int, toggle: int, subtype: int, obj: bytes) -> list:
    """An object into its response frames, in index order (12.3.5)."""
    obj = _bytes(obj, "object")
    length = OBJECT_SHAPES.get((kind, subtype))
    if length is None:
        raise MalformedError("kind %d does not carry subtype 0x%02X"
                             % (kind, subtype))
    if len(obj) != length:
        raise MalformedError("kind %d subtype %d objects are %d bytes, not %d"
                             % (kind, subtype, length, len(obj)))
    _bool_bit(toggle, "transfer toggle")
    stream = bytes([length, subtype]) + obj
    count = object_frame_count(length)
    stream += bytes(6 * count - len(stream))
    return [ResponseFrame(kind, toggle, i, stream[6 * i:6 * i + 6]).encode()
            for i in range(count)]


def join_object(frames) -> tuple:
    """Response frames of one object (any order, duplicates allowed) to
    (kind, toggle, subtype, object bytes). The header's length and subtype
    must be a defined pair for the kind; padding is ignored."""
    decoded = [f if isinstance(f, ResponseFrame) else decode_response_frame(f)
               for f in frames]
    if not decoded:
        raise MalformedError("no frames")
    kind, toggle = decoded[0].kind, decoded[0].toggle
    if kind == KIND_STATUS:
        raise MalformedError("a status frame is not an object")
    parts = {}
    for f in decoded:
        if (f.kind, f.toggle) != (kind, toggle):
            raise MalformedError("frames of different objects cannot be merged")
        if f.index in parts and parts[f.index] != f.data:
            raise MalformedError("two different contents for frame %d"
                                 % f.index)
        parts[f.index] = f.data
    if 0 not in parts:
        raise MalformedError("frame 0 (the header) is missing")
    length, subtype = parts[0][0], parts[0][1]
    expected = OBJECT_SHAPES.get((kind, subtype))
    if subtype == STATEMENT_RESERVED:
        raise MalformedError("statement subtype 0x03 is reserved")
    if expected is None or expected != length:
        raise MalformedError("kind %d header (length %d, subtype 0x%02X) is "
                             "not a defined object" % (kind, length, subtype))
    count = object_frame_count(length)
    extra = [i for i in parts if i >= count]
    if extra:
        raise MalformedError("frames %s lie beyond the object's %d frames"
                             % (extra, count))
    missing = [i for i in range(count) if i not in parts]
    if missing:
        raise MalformedError("object incomplete; missing frames %s" % missing)
    stream = b"".join(parts[i] for i in range(count))
    return kind, toggle, subtype, stream[2:2 + length]


@dataclass(frozen=True)
class StatusFrame:
    """A status frame. Detail values the table does not list are reserved
    (R7): a sender never sends one (`encode` refuses), and a receiver acts on
    the status code alone, so `decode` accepts any detail and
    `detail_known` says whether it is a listed one."""

    status: int
    request_op_byte: int         # the answered request frame's byte [2]
    detail: int

    def __post_init__(self):
        _uint(self.status, 8, "status")
        _uint(self.request_op_byte, 8, "request op byte")
        _uint(self.detail, 8, "detail")
        if self.status not in (STATUS_BUSY, STATUS_NOT_SUPPORTED,
                               STATUS_SLOTS_FULL, STATUS_RATE_LIMITED):
            raise MalformedError("status %d is reserved" % self.status)

    @property
    def detail_known(self) -> bool:
        allowed = {STATUS_BUSY: (0,), STATUS_SLOTS_FULL: (0,),
                   STATUS_NOT_SUPPORTED: (DETAIL_UNKNOWN_OP, DETAIL_MALFORMED,
                                          DETAIL_NOT_HELD)}.get(self.status)
        return allowed is None or self.detail in allowed

    def encode(self) -> bytes:
        if not self.detail_known:
            raise MalformedError("status %d with reserved detail %d: a sender "
                                 "never sends it (R7)"
                                 % (self.status, self.detail))
        return bytes([PAGE_TRANSFER, KIND_STATUS << 6, self.status,
                      self.request_op_byte, self.detail, 0, 0, 0])

    @classmethod
    def decode(cls, frame) -> "StatusFrame":
        f = decode_response_frame(frame)
        if f.kind != KIND_STATUS:
            raise MalformedError("not a status frame (kind %d)" % f.kind)
        if f.toggle or f.index:
            raise MalformedError("a status frame has toggle 0 and index 0")
        if any(f.data[3:6]):
            raise MalformedError("status frame bytes [5..7] are reserved")
        return cls(f.data[0], f.data[1], f.data[2])


# ── 12.1.12 Revocation list and root rollover ───────────────────────────────


@dataclass(frozen=True)
class RevocationEntry:
    kind: int
    effective: int
    identifier: bytes

    def __post_init__(self):
        _uint(self.kind, 8, "revocation kind")
        _uint(self.effective, 32, "effective time")
        _exact(self.identifier, 32, "revocation identifier")
        if self.kind in (REVOKE_BATCH_KEY_ID, REVOKE_ROOT_KEY_ID) and                 any(self.identifier[8:]):
            # The entry is malformed, so a list holding it is rejected
            # whole (R11).
            raise MalformedError("kind-%d identifier has non-zero padding; "
                                 "bytes 8..31 are reserved (R11)" % self.kind)

    @property
    def known(self) -> bool:
        """Kinds 0 and 5..255 are skipped and reported (12.1.12)."""
        return self.kind in REVOKE_KINDS

    def encode(self) -> bytes:
        return bytes([self.kind]) + _le(self.effective, 4) + \
            bytes(self.identifier)


@dataclass(frozen=True)
class RevocationList:
    manufacturer_id: int
    sequence: int
    issued: int
    signer_key_id: bytes
    entries: tuple
    signature: bytes = b""
    version: int = 1

    def __post_init__(self):
        if _uint(self.version, 8, "version") != 1:
            raise UnsupportedVersionError("revocation list version %d; only 1 "
                                          "is defined (ignored and reported)"
                                          % self.version)
        _uint(self.manufacturer_id, 16, "manufacturer id")
        _uint(self.sequence, 32, "sequence")
        _uint(self.issued, 32, "issued")
        _exact(self.signer_key_id, 8, "signer key id")
        entries = tuple(self.entries)
        _uint(len(entries), 16, "entry count")
        for entry in entries:
            if not isinstance(entry, RevocationEntry):
                raise TypeError("entries must be RevocationEntry")
        object.__setattr__(self, "entries", entries)
        if self.signature:
            _exact(self.signature, SIG_LEN, "signature")

    def header(self) -> bytes:
        return (bytes([self.version]) + _le(self.manufacturer_id, 2)
                + _le(self.sequence, 4) + _le(self.issued, 4)
                + bytes(self.signer_key_id) + _le(len(self.entries), 2))

    def signing_input(self) -> bytes:
        return LABELS["label_revoke"] + self.header() + \
            b"".join(e.encode() for e in self.entries)

    def signed_by(self, root_d: int) -> "RevocationList":
        return _replace(self, signature=sign(root_d, self.signing_input()))

    def verify(self, root_public_key: bytes) -> bool:
        return (len(self.signature) == SIG_LEN
                and verify(root_public_key, self.signing_input(),
                           self.signature))

    def encode(self) -> bytes:
        if len(self.signature) != SIG_LEN:
            raise MalformedError("revocation list is not signed")
        return self.signing_input()[LABEL_LEN:] + bytes(self.signature)

    @classmethod
    def decode(cls, data) -> "RevocationList":
        data = _bytes(data, "revocation list")
        if len(data) < REVOCATION_HEADER_LEN + SIG_LEN:
            raise MalformedError("revocation list too short")
        if data[0] != 1:
            raise UnsupportedVersionError("revocation list version %d; only 1 "
                                          "is defined (ignored and reported)"
                                          % data[0])
        count = _rd(data, 19, 2)
        expected = REVOCATION_HEADER_LEN + count * REVOCATION_ENTRY_LEN + SIG_LEN
        if len(data) != expected:
            raise MalformedError("revocation list of %d entries is %d bytes, "
                                 "not %d" % (count, expected, len(data)))
        entries = []
        for i in range(count):
            off = REVOCATION_HEADER_LEN + i * REVOCATION_ENTRY_LEN
            entries.append(RevocationEntry(data[off], _rd(data, off + 1, 4),
                                           data[off + 5:off + 37]))
        return cls(version=data[0], manufacturer_id=_rd(data, 1, 2),
                   sequence=_rd(data, 3, 4), issued=_rd(data, 7, 4),
                   signer_key_id=data[11:19], entries=tuple(entries),
                   signature=data[-SIG_LEN:])


@dataclass(frozen=True)
class Rollover:
    manufacturer_id: int
    outgoing_key_id: bytes
    successor_pub: bytes
    not_before: int
    not_after: int
    signature: bytes = b""

    def __post_init__(self):
        _uint(self.manufacturer_id, 16, "manufacturer id")
        _exact(self.outgoing_key_id, 8, "outgoing key id")
        _compressed_key(self.successor_pub, "successor key")
        _uint(self.not_before, 32, "not_before")
        _uint(self.not_after, 32, "not_after")
        if not self.not_before < self.not_after:
            raise MalformedError("rollover needs not_before < not_after")
        if self.signature:
            _exact(self.signature, SIG_LEN, "signature")

    def fields_bytes(self) -> bytes:
        return (_le(self.manufacturer_id, 2) + bytes(self.outgoing_key_id)
                + bytes(self.successor_pub) + _le(self.not_before, 4)
                + _le(self.not_after, 4))

    def signing_input(self) -> bytes:
        return LABELS["label_rollover"] + self.fields_bytes()

    def signed_by(self, outgoing_d: int) -> "Rollover":
        return _replace(self, signature=sign(outgoing_d, self.signing_input()))

    def verify(self, outgoing_public_key: bytes) -> bool:
        return (len(self.signature) == SIG_LEN
                and verify(outgoing_public_key, self.signing_input(),
                           self.signature))

    def encode(self) -> bytes:
        if len(self.signature) != SIG_LEN:
            raise MalformedError("rollover is not signed")
        return self.fields_bytes() + bytes(self.signature)

    @classmethod
    def decode(cls, data) -> "Rollover":
        data = _exact(data, ROLLOVER_LEN, "rollover")
        return cls(_rd(data, 0, 2), data[2:10], data[10:43], _rd(data, 43, 4),
                   _rd(data, 47, 4), data[51:115])


REKEY_LEN = COMPRESSED_LEN + 4 + 8 + 4 + SIG_LEN       # 113


@dataclass(frozen=True)
class RekeyEndorsement:
    """The re-key endorsement (12.1.12), RESERVED in v1.

    The layout is pinned so the KMU phase adds nothing to v1. This class only
    encodes and decodes it: a v1 verifier never accepts the object as anything
    (12.1.13), which `ant_provenance_trust.check_rekey()` enforces."""

    new_device_pub: bytes
    serial: int
    firmware: FirmwareId
    rekey_counter: int
    signature: bytes = b""

    def __post_init__(self):
        _compressed_key(self.new_device_pub, "new device key")
        _uint(self.serial, 32, "serial")
        if not isinstance(self.firmware, FirmwareId):
            raise TypeError("firmware must be a FirmwareId")
        _uint(self.rekey_counter, 32, "re-key counter")
        if self.signature:
            _exact(self.signature, SIG_LEN, "signature")

    def fields_bytes(self) -> bytes:
        return (bytes(self.new_device_pub) + _le(self.serial, 4)
                + self.firmware.encode() + _le(self.rekey_counter, 4))

    def signing_input(self) -> bytes:
        return LABELS["label_rekey"] + self.fields_bytes()

    def signed_by(self, endorsement_d: int) -> "RekeyEndorsement":
        return _replace(self, signature=sign(endorsement_d,
                                             self.signing_input()))

    def encode(self) -> bytes:
        if len(self.signature) != SIG_LEN:
            raise MalformedError("re-key endorsement is not signed")
        return self.fields_bytes() + bytes(self.signature)

    @classmethod
    def decode(cls, data) -> "RekeyEndorsement":
        data = _exact(data, REKEY_LEN, "re-key endorsement")
        return cls(data[0:33], _rd(data, 33, 4), FirmwareId.decode(data[37:45]),
                   _rd(data, 45, 4), data[49:113])


# ── 12.4 Reference host interfaces (JSON Lines records) ─────────────────────
#
# Records are validated data, not behaviour: the relay, scorer and race server
# are other packages. Hex fields are parsed in either case and written in
# lower case (R2); unknown keys are ignored and duplicate keys are malformed
# (R12); the ms fields are JSON integers and rt is a u32 (R12, R30).

_HEX = re.compile(r"^[0-9a-fA-F]*$")


def _strict_pairs(pairs):
    seen = {}
    for key, value in pairs:
        if key in seen:
            raise MalformedError("duplicate key %r in a record (R12)" % key)
        seen[key] = value
    return seen


def _j_uint(obj, key, bits):
    value = obj[key]
    if not isinstance(value, int) or isinstance(value, bool):
        raise MalformedError("%r must be an integer" % key)
    if not 0 <= value < (1 << bits):
        raise MalformedError("%r = %r does not fit u%d" % (key, value, bits))
    return value


def _j_int(obj, key, *, what):
    value = obj[key]
    if not isinstance(value, int) or isinstance(value, bool):
        raise MalformedError("%s %r must be a JSON integer (R12)"
                             % (what, key))
    return value


def _j_str(obj, key):
    value = obj[key]
    if not isinstance(value, str):
        raise MalformedError("%r must be a string" % key)
    return value


def _j_hex(obj, key, *, length=None, min_len=None):
    text = _j_str(obj, key)
    if not _HEX.match(text):
        raise MalformedError("%r is not hex" % key)
    if length is not None and len(text) != length:
        raise MalformedError("%r has %d hex digits, not %d"
                             % (key, len(text), length))
    if min_len is not None and len(text) < min_len:
        raise MalformedError("%r has %d hex digits, fewer than %d"
                             % (key, len(text), min_len))
    if len(text) % 2:
        raise MalformedError("%r has an odd number of hex digits (R12)"
                             % key)
    return bytes.fromhex(text)


def _keys(obj, required, optional=()):
    missing = [k for k in required if k not in obj]
    if missing:
        raise MalformedError("record %r lacks %s" % (obj.get("rec"), missing))
    # Keys the schema does not name are ignored (R12).


@dataclass(frozen=True)
class Channel:
    """{"dev":<u16>,"type":<u8>,"tt":<u8>}, type without the pairing bit."""

    dev: int
    type: int
    tt: int

    def __post_init__(self):
        _uint(self.dev, 16, "dev")
        _uint(self.type, 8, "type")
        _uint(self.tt, 8, "tt")
        if self.type & 0x80:
            raise MalformedError("channel type is written without the pairing "
                                 "bit")

    def to_obj(self) -> dict:
        return {"dev": self.dev, "type": self.type, "tt": self.tt}

    @classmethod
    def from_obj(cls, obj) -> "Channel":
        if not isinstance(obj, dict):
            raise MalformedError("a channel is a JSON object")
        _keys(obj, ("dev", "type", "tt"))
        return cls(_j_uint(obj, "dev", 16), _j_uint(obj, "type", 8),
                   _j_uint(obj, "tt", 8))

    def channel_id(self) -> ChannelId:
        return ChannelId(self.dev, self.type, self.tt)


def _page_hex(obj, key) -> bytes:
    return _j_hex(obj, key, length=16)


HELLO_ROLES = ("provenance", "legacy")


@dataclass(frozen=True)
class Hello:
    """Opens a relay connection: role "provenance" (to the race server,
    12.4.2) or "legacy" (to the scorer, 12.4.3)."""

    role: str
    token: bytes
    relay: str
    v: int = 1

    def __post_init__(self):
        if self.role not in HELLO_ROLES:
            raise MalformedError("hello role %r is not one of %s"
                                 % (self.role, HELLO_ROLES))
        if len(self.token) < 16:
            raise MalformedError("a connection token has at least 128 bits")
        if self.v != 1:
            raise MalformedError("hello version %r; only 1 is defined" % self.v)

    def to_obj(self):
        return {"rec": "hello", "v": self.v, "role": self.role,
                "token": self.token.hex(), "relay": self.relay}

    @classmethod
    def from_obj(cls, obj):
        _keys(obj, ("rec", "v", "role", "token", "relay"))
        if type(obj["v"]) is not int or obj["v"] != 1:
            raise MalformedError("hello version %r; only 1 is defined"
                                 % obj["v"])
        return cls(_j_str(obj, "role"), _j_hex(obj, "token", min_len=32),
                   _j_str(obj, "relay"))


@dataclass(frozen=True)
class Send:
    """server -> relay: send one acknowledged request frame."""

    id: int
    ch: Channel
    p: bytes

    def __post_init__(self):
        _uint(self.id, 32, "id")
        _exact(self.p, 8, "p")
        if self.p[0] != PAGE_TRANSFER:
            raise MalformedError("send carries a request frame (page 0xF6)")

    def to_obj(self):
        return {"rec": "send", "id": self.id, "ch": self.ch.to_obj(),
                "p": self.p.hex()}

    @classmethod
    def from_obj(cls, obj):
        _keys(obj, ("rec", "id", "ch", "p"))
        return cls(_j_uint(obj, "id", 32), Channel.from_obj(obj["ch"]),
                   _page_hex(obj, "p"))


@dataclass(frozen=True)
class Sent:
    id: int
    result: str
    rt: int

    def __post_init__(self):
        _uint(self.id, 32, "id")
        _uint(self.rt, 32, "rt")
        if self.result not in ("acked", "failed"):
            raise MalformedError("sent result %r is not acked or failed"
                                 % self.result)

    def to_obj(self):
        return {"rec": "sent", "id": self.id, "result": self.result,
                "rt": self.rt}

    @classmethod
    def from_obj(cls, obj):
        _keys(obj, ("rec", "id", "result", "rt"))
        return cls(_j_uint(obj, "id", 32), _j_str(obj, "result"),
                   _j_int(obj, "rt", what="relay time"))


@dataclass(frozen=True)
class Rx:
    """relay -> server: one received broadcast page 0xF5 or 0xF6."""

    seq: int
    ch: Channel
    p: bytes
    rt: int

    def __post_init__(self):
        _uint(self.seq, 32, "seq")
        _uint(self.rt, 32, "rt")
        _exact(self.p, 8, "p")
        if self.p[0] not in (PAGE_SESSION, PAGE_TRANSFER):
            raise MalformedError("rx forwards pages 0xF5 and 0xF6 only")

    def to_obj(self):
        return {"rec": "rx", "seq": self.seq, "ch": self.ch.to_obj(),
                "p": self.p.hex(), "rt": self.rt}

    @classmethod
    def from_obj(cls, obj):
        _keys(obj, ("rec", "seq", "ch", "p", "rt"))
        return cls(_j_uint(obj, "seq", 32), Channel.from_obj(obj["ch"]),
                   _page_hex(obj, "p"), _j_int(obj, "rt", what="relay time"))


@dataclass(frozen=True)
class Page:
    """relay -> scorer: one forwarded legacy broadcast page, unjudged.

    TODO(spec 12.4.3): "provenance pages are not part of this stream", but a
    0xF5/0xF6 byte is a provenance page on 0x0B and 0x11, and only 0xF6 on
    0x77 (on heart rate it is page 0x75/0x76 with the toggle set); no
    record-level rule is stated, so none is applied here."""

    seq: int
    ch: Channel
    p: bytes
    rt: int | None = None

    def __post_init__(self):
        _uint(self.seq, 32, "seq")
        _exact(self.p, 8, "p")
        if self.rt is not None:
            _uint(self.rt, 32, "rt")

    def to_obj(self):
        obj = {"rec": "page", "seq": self.seq, "ch": self.ch.to_obj(),
               "p": self.p.hex()}
        if self.rt is not None:
            obj["rt"] = self.rt
        return obj

    @classmethod
    def from_obj(cls, obj):
        _keys(obj, ("rec", "seq", "ch", "p"), ("rt",))
        rt = _j_int(obj, "rt", what="relay time") if "rt" in obj else None
        return cls(_j_uint(obj, "seq", 32), Channel.from_obj(obj["ch"]),
                   _page_hex(obj, "p"), rt)


FEED_METHODS = ("instantaneous", "accumulated")
REFERENCE_FEED = "reference live scoring feed"


@dataclass(frozen=True)
class Feed:
    """scorer -> race server: the feed header. `declared` is any string; the
    server compares it with its configuration (12.4.4)."""

    declared: str
    method: str
    entrant: str
    clock_offset_ms: int
    v: int = 1

    def __post_init__(self):
        if self.method not in FEED_METHODS:
            raise MalformedError("feed method %r is not one of %s"
                                 % (self.method, FEED_METHODS))
        if not isinstance(self.clock_offset_ms, int) or \
                isinstance(self.clock_offset_ms, bool):
            raise MalformedError("clock_offset_ms is an integer")
        if self.v != 1:
            raise MalformedError("feed version %r; only 1 is defined" % self.v)

    def to_obj(self):
        return {"rec": "feed", "v": self.v, "declared": self.declared,
                "method": self.method, "entrant": self.entrant,
                "clock_offset_ms": self.clock_offset_ms}

    @classmethod
    def from_obj(cls, obj):
        _keys(obj, ("rec", "v", "declared", "method", "entrant",
                    "clock_offset_ms"))
        if type(obj["v"]) is not int or obj["v"] != 1:
            raise MalformedError("feed version %r; only 1 is defined"
                                 % obj["v"])
        offset = obj["clock_offset_ms"]
        if not isinstance(offset, int) or isinstance(offset, bool):
            raise MalformedError("clock_offset_ms is an integer")
        return cls(_j_str(obj, "declared"), _j_str(obj, "method"),
                   _j_str(obj, "entrant"), offset)


@dataclass(frozen=True)
class Sample:
    seq: int
    t0: int
    dt: int
    w: int
    fresh: bool
    ch: Channel

    def __post_init__(self):
        _uint(self.seq, 32, "seq")
        if not isinstance(self.fresh, bool):
            raise MalformedError("fresh is true or false")
        for name in ("t0", "dt", "w"):
            value = getattr(self, name)
            if not isinstance(value, int) or isinstance(value, bool):
                raise MalformedError("%s is an integer" % name)
        if self.t0 < 0 or self.dt <= 0 or self.w < 0:
            raise MalformedError("sample needs t0 >= 0, dt > 0, w >= 0; got "
                                 "t0=%d dt=%d w=%d (R12)"
                                 % (self.t0, self.dt, self.w))

    def to_obj(self):
        return {"rec": "sample", "seq": self.seq, "t0": self.t0,
                "dt": self.dt, "w": self.w, "fresh": self.fresh,
                "ch": self.ch.to_obj()}

    @classmethod
    def from_obj(cls, obj):
        _keys(obj, ("rec", "seq", "t0", "dt", "w", "fresh", "ch"))
        w = obj["w"]
        if not isinstance(w, int) or isinstance(w, bool):
            raise MalformedError("'w' is <int watts>")
        return cls(_j_uint(obj, "seq", 32),
                   _j_int(obj, "t0", what="server time"),
                   _j_int(obj, "dt", what="duration"), w,
                   obj["fresh"], Channel.from_obj(obj["ch"]))


RECORD_TYPES = {"hello": Hello, "send": Send, "sent": Sent, "rx": Rx,
                "page": Page, "feed": Feed, "sample": Sample}


def parse_record(line):
    """One JSON Lines record (UTF-8, one object per line) to its data class."""
    if isinstance(line, (bytes, bytearray)):
        line = bytes(line).decode("utf-8")
    if line.endswith("\n"):
        line = line[:-1]
    if "\n" in line:
        raise MalformedError("one JSON object per line")
    try:
        obj = json.loads(line, object_pairs_hook=_strict_pairs)
    except json.JSONDecodeError as exc:
        raise MalformedError("not JSON: %s" % exc) from exc
    if not isinstance(obj, dict) or not isinstance(obj.get("rec"), str):
        raise MalformedError("a record is a JSON object with a 'rec' string")
    kind = RECORD_TYPES.get(obj["rec"])
    if kind is None:
        raise MalformedError("unknown record %r" % obj["rec"])
    return kind.from_obj(obj)


def format_record(record) -> str:
    """A record as one JSON Lines line, '\\n' terminated."""
    return json.dumps(record.to_obj(), separators=(",", ":")) + "\n"


_JCS_SHORT = {'"': '\\"', "\\": "\\\\", "\b": "\\b", "\f": "\\f",
              "\n": "\\n", "\r": "\\r", "\t": "\\t"}


def _jcs_string(text: str) -> str:
    out = ['"']
    for ch in text:
        code = ord(ch)
        if 0xD800 <= code <= 0xDFFF:
            raise MalformedError("a lone surrogate cannot be canonicalised")
        if ch in _JCS_SHORT:
            out.append(_JCS_SHORT[ch])
        elif code < 0x20:
            out.append("\\u%04x" % code)
        else:
            out.append(ch)
    out.append('"')
    return "".join(out)


def _utf16_key(text: str):
    return text.encode("utf-16-be")


def jcs(value) -> bytes:
    """RFC 8785 JSON Canonicalization Scheme, for the values the reference
    preimage holds: objects with string keys (sorted by UTF-16 code units at
    every level), strings (raw UTF-8, only the mandatory escapes) and integers
    within +/-(2^53 - 1). Anything else is refused rather than guessed."""
    def emit(v):
        if isinstance(v, dict):
            for k in v:
                if not isinstance(k, str):
                    raise MalformedError("JCS object keys are strings")
            return "{" + ",".join(
                _jcs_string(k) + ":" + emit(v[k])
                for k in sorted(v, key=_utf16_key)) + "}"
        if isinstance(v, str):
            return _jcs_string(v)
        if isinstance(v, int) and not isinstance(v, bool):
            if abs(v) > (1 << 53) - 1:
                raise MalformedError("integer %d is outside JCS's exact range"
                                     % v)
            return str(v)
        raise MalformedError("the reference preimage holds no %s"
                             % type(v).__name__)
    return emit(value).encode("utf-8")


def context_nonce_from_hex(text: str) -> bytes:
    """The preimage's nonce: exactly 32 LOWER-case hex digits (R1)."""
    if not isinstance(text, str) or not re.fullmatch(r"[0-9a-f]{32}", text):
        raise MalformedError("the context nonce is 32 lower-case hex digits "
                             "(R1)")
    return bytes.fromhex(text)


def context_preimage(channel: Channel, entrant: str, nonce: bytes, race: str,
                     server_time_ms: int) -> bytes:
    """The 12.4.5 reference preimage in RFC 8785 JCS (R1)."""
    if not isinstance(channel, Channel):
        raise TypeError("channel must be a Channel")
    nonce = _exact(nonce, NONCE_LEN, "context nonce")
    if not isinstance(entrant, str) or not isinstance(race, str):
        raise TypeError("entrant and race are strings")
    if not isinstance(server_time_ms, int) or isinstance(server_time_ms, bool) \
            or server_time_ms < 0:
        raise MalformedError("server_time is a non-negative integer (unix ms)")
    return jcs({"channel": channel.to_obj(), "entrant": entrant,
                "nonce": nonce.hex(), "race": race,
                "server_time": server_time_ms})


def context_hash(channel: Channel, entrant: str, nonce: bytes, race: str,
                 server_time_ms: int) -> bytes:
    """SHA-256(preimage)[0..14] over the 12.4.5 reference preimage (R1)."""
    return p256.sha256(context_preimage(channel, entrant, nonce, race,
                                        server_time_ms))[:CONTEXT_HASH_LEN]


class TransferToggle:
    """The device's one transfer toggle (R13): shared by object kinds 0, 1
    and 3, 0 after boot, flipped for each new object (never for a RESEND or a
    repeat of the same object). `next_object()` returns the toggle the new
    object carries."""

    def __init__(self):
        self._next = 0

    def next_object(self) -> int:
        value = self._next
        self._next ^= 1
        return value


__all__ = [name for name in dir() if not name.startswith("_")]
