#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""NIST P-256, ECDSA, ECDH and HKDF-SHA256: the host reference for provenance.

    python -m unittest tools.test_radiant_p256          (from the repo root)
    python -m unittest discover -s tools -p "test_*.py"

DEVELOPMENT-ONLY REFERENCE: NOT CONSTANT TIME, NEVER FOR PRODUCTION SIGNING.
Every operation here branches and indexes on secret scalars and runs on
Python's variable-time big integers. It is a test oracle and a vector
generator for the device provenance layer (docs/radiant-provenance-spec.md section
12), and the arithmetic a host verifier, relay or scorer checks signatures
with. A manufacturer's root key, batch key or any key that signs something a
third party relies on is never handled by this file.

Pure Python, standard library only (`hashlib`, `hmac`, `secrets`): CI runs
the host tests with pyusb and nothing else installed.

Provenance (public sources only):

  * FIPS 186-5 (2023), section 6 (ECDSA signature generation and
    verification) and SP 800-186 (2023) section 3.2.1.3 / SEC 2 v2 (2010)
    section 2.4.2 for the P-256 / secp256r1 domain parameters.
  * SEC 1 v2 (2009): section 2.3.3 / 2.3.4 (point to octet string and back,
    compressed and uncompressed), section 3.2.2.1 (public key validation),
    section 3.3.1 (Elliptic Curve Diffie-Hellman primitive: the shared secret
    is the x coordinate).
  * RFC 6979 (2013), section 3.2 (deterministic k by HMAC_DRBG) and section
    2.3 (bits2int, int2octets, bits2octets).
  * RFC 5869 (2010), section 2 (HKDF-Extract and HKDF-Expand).

Encodings the provenance design uses (design "Protocol summary"; section 12
pins them for the wire):

  * a verifier's ECDH key travels as the raw 64 bytes X||Y (the device
    prepends 0x04 for the PSA import): `encode_raw` / `decode_raw`;
  * the device's session ephemeral key and the certificate's device public
    key travel SEC 1 compressed, 33 bytes: `encode_compressed` /
    `decode_compressed`;
  * signatures are raw 64-byte r||s, no DER: `ecdsa_sign` / `ecdsa_verify`;
  * SEC 1 uncompressed (65 bytes, 0x04 prefix) is provided for PSA interop
    and published vectors: `encode_uncompressed` / `decode_uncompressed`.

There is deliberately no decoder that accepts "any SEC 1 form": each wire
field has one encoding, and a decoder that guessed from the length or the
prefix byte would let one form stand in for another.

Low-S: not required and not produced. The design keys the session on the
opening-statement hash, which excludes the signature, so s and n - s are
both valid and verify accepts both. `ecdsa_sign` returns s exactly as RFC
6979 computes it (the RFC's own P-256 "sample" vector has s > n/2).

Every decoder and every operation that takes a peer point validates it fully
(SEC 1 3.2.2.1: not the identity, both coordinates in [0, p-1], on the
curve). The formulas below never use the curve constant b, so a point that
skipped validation would be computed on some other curve: that is the
invalid-curve attack, and it is why validation is not optional anywhere.
"""

from __future__ import annotations

import hashlib
import hmac
import secrets

# ── Domain parameters (SEC 2 v2 2.4.2, SP 800-186 3.2.1.3) ─────────────────

P = 0xFFFFFFFF00000001000000000000000000000000FFFFFFFFFFFFFFFFFFFFFFFF
A = P - 3
B = 0x5AC635D8AA3A93E7B3EBBD55769886BC651D06B0CC53B0F63BCE3C3E27D2604B
GX = 0x6B17D1F2E12C4247F8BCE6E563A440F277037D812DEB33A0F4A13945D898C296
GY = 0x4FE342E2FE1A7F9B8EE7EB4A7C0F9E162BCE33576B315ECECBB6406837BF51F5
N = 0xFFFFFFFF00000000FFFFFFFFFFFFFFFFBCE6FAADA7179E84F3B9CAC2FC632551
H = 1

G = (GX, GY)

#: The point at infinity. Points are affine `(x, y)` tuples of ints; the
#: identity has no affine form and is represented by None.
INFINITY = None

COORD_LEN = 32
RAW_LEN = 64
UNCOMPRESSED_LEN = 65
COMPRESSED_LEN = 33
SIGNATURE_LEN = 64
DIGEST_LEN = 32


# ── Errors ──────────────────────────────────────────────────────────────────


class P256Error(ValueError):
    """Base class: anything this module refuses."""


class InvalidPointError(P256Error):
    """A public point failed validation (base of the four kinds below)."""


class PointEncodingError(InvalidPointError):
    """The octet string has the wrong length or prefix byte for its form."""


class CoordinateRangeError(InvalidPointError):
    """A coordinate is not an integer in [0, p-1]."""


class NotOnCurveError(InvalidPointError):
    """The coordinates do not satisfy y^2 = x^3 - 3x + b (mod p), or a
    compressed x has no square root."""


class IdentityPointError(InvalidPointError):
    """The point is the identity (point at infinity)."""


class ScalarRangeError(P256Error):
    """A private key, nonce or scalar is out of its permitted range."""


# ── Small helpers ───────────────────────────────────────────────────────────


def _is_int(value) -> bool:
    # Exactly int: no bool, and no int subclass that could override
    # comparison or arithmetic between validation and use.
    return type(value) is int


def _bytes(data, what: str) -> bytes:
    if not isinstance(data, (bytes, bytearray, memoryview)):
        raise TypeError(f"{what} must be bytes, got {type(data).__name__}")
    return bytes(data)


def int_to_bytes32(value: int) -> bytes:
    """Big-endian, exactly 32 bytes (RFC 6979 int2octets for qlen = 256)."""
    if not _is_int(value) or not 0 <= value < (1 << 256):
        raise P256Error("value does not fit 32 bytes")
    return value.to_bytes(COORD_LEN, "big")


def bytes32_to_int(data) -> int:
    data = _bytes(data, "scalar")
    if len(data) != COORD_LEN:
        raise P256Error(f"expected {COORD_LEN} bytes, got {len(data)}")
    return int.from_bytes(data, "big")


def sha256(data) -> bytes:
    return hashlib.sha256(_bytes(data, "message")).digest()


# ── Field and point arithmetic ──────────────────────────────────────────────


def _inv_p(value: int) -> int:
    return pow(value, P - 2, P)


def _inv_n(value: int) -> int:
    return pow(value, N - 2, N)


def is_on_curve(point) -> bool:
    """True for an affine point with in-range coordinates on P-256.

    False for the identity: it is a group element but never a valid public
    key, and this predicate exists to check public keys.
    """
    if point is None:
        return False
    try:
        x, y = point
    except (TypeError, ValueError):
        return False
    if not (_is_int(x) and _is_int(y) and 0 <= x < P and 0 <= y < P):
        return False
    return (y * y - (x * x * x + A * x + B)) % P == 0


def validate_point(point):
    """SEC 1 3.2.2.1 public key validation; returns the point or raises.

    The order check (n * Q = O) is implied: P-256 has cofactor 1, so every
    point on the curve other than O has order n.
    """
    if point is None:
        raise IdentityPointError("the identity is not a valid public key")
    try:
        x, y = point
    except (TypeError, ValueError):
        raise CoordinateRangeError("a point is an (x, y) pair of ints") from None
    if not (_is_int(x) and _is_int(y)):
        raise CoordinateRangeError("coordinates must be ints")
    if not (0 <= x < P and 0 <= y < P):
        raise CoordinateRangeError("coordinate outside [0, p-1]")
    if (y * y - (x * x * x + A * x + B)) % P != 0:
        raise NotOnCurveError("point is not on P-256")
    return (x, y)


# Jacobian coordinates (X, Y, Z) for affine (X/Z^2, Y/Z^3); Z = 0 is O.
# Formulas: dbl-2001-b and add-2007-bl from the Explicit-Formulas Database,
# with the a = -3 doubling. Neither uses b.

_J_INF = (1, 1, 0)


def _to_jac(point):
    if point is None:
        return _J_INF
    return (point[0], point[1], 1)


def _from_jac(jac):
    x, y, z = jac
    if z % P == 0:
        return None
    zi = _inv_p(z)
    zi2 = zi * zi % P
    return (x * zi2 % P, y * zi2 * zi % P)


def _jac_double(jac):
    x, y, z = jac
    if z == 0 or y == 0:
        return _J_INF
    delta = z * z % P
    gamma = y * y % P
    beta = x * gamma % P
    alpha = 3 * (x - delta) * (x + delta) % P
    x3 = (alpha * alpha - 8 * beta) % P
    z3 = ((y + z) * (y + z) - gamma - delta) % P
    y3 = (alpha * (4 * beta - x3) - 8 * gamma * gamma) % P
    return (x3, y3, z3)


def _jac_add(j1, j2):
    x1, y1, z1 = j1
    x2, y2, z2 = j2
    if z1 == 0:
        return j2
    if z2 == 0:
        return j1
    z1z1 = z1 * z1 % P
    z2z2 = z2 * z2 % P
    u1 = x1 * z2z2 % P
    u2 = x2 * z1z1 % P
    s1 = y1 * z2 * z2z2 % P
    s2 = y2 * z1 * z1z1 % P
    h = (u2 - u1) % P
    rr = (s2 - s1) % P
    if h == 0:
        if rr == 0:
            return _jac_double(j1)
        return _J_INF
    i = (2 * h) * (2 * h) % P
    j = h * i % P
    r2 = 2 * rr % P
    v = u1 * i % P
    x3 = (r2 * r2 - j - 2 * v) % P
    y3 = (r2 * (v - x3) - 2 * s1 * j) % P
    z3 = ((z1 + z2) * (z1 + z2) - z1z1 - z2z2) * h % P
    return (x3, y3, z3)


def _jac_mul(k: int, jac):
    result = _J_INF
    for bit in bin(k)[2:] if k > 0 else "":
        result = _jac_double(result)
        if bit == "1":
            result = _jac_add(result, jac)
    return result


def point_neg(point):
    if point is None:
        return None
    x, y = validate_point(point)
    return (x, (-y) % P)


def point_add(p1, p2):
    """Group law. Each operand is the identity (None) or a valid point."""
    if p1 is not None:
        p1 = validate_point(p1)
    if p2 is not None:
        p2 = validate_point(p2)
    return _from_jac(_jac_add(_to_jac(p1), _to_jac(p2)))


def point_double(point):
    return point_add(point, point)


def scalar_mult(k: int, point=G):
    """k * point for any int k >= 0 (k need not be reduced mod n).

    The point is validated unless it is the identity, whose every multiple
    is the identity. 0 * Q and n * Q give the identity (None).
    """
    if not _is_int(k) or k < 0:
        raise ScalarRangeError("scalar must be a non-negative int")
    if point is None:
        return None
    point = validate_point(point)
    return _from_jac(_jac_mul(k, _to_jac(point)))


def _mul_add(u1: int, u2: int, q):
    """u1 * G + u2 * Q in one Jacobian pass (Shamir's trick)."""
    gj = _to_jac(G)
    qj = _to_jac(q)
    gq = _jac_add(gj, qj)
    result = _J_INF
    for i in range(max(u1.bit_length(), u2.bit_length()) - 1, -1, -1):
        result = _jac_double(result)
        b1 = (u1 >> i) & 1
        b2 = (u2 >> i) & 1
        if b1 and b2:
            result = _jac_add(result, gq)
        elif b1:
            result = _jac_add(result, gj)
        elif b2:
            result = _jac_add(result, qj)
    return _from_jac(result)


# ── Encodings (SEC 1 2.3.3 / 2.3.4, and the design's raw X||Y) ─────────────


def _sqrt_p(value: int):
    """Square root mod p, or None. p = 3 (mod 4), so r = v^((p+1)/4)."""
    root = pow(value, (P + 1) // 4, P)
    return root if root * root % P == value % P else None


def encode_raw(point) -> bytes:
    """The design's 64-byte X||Y form (SEC 1 uncompressed without 0x04)."""
    x, y = validate_point(point)
    return int_to_bytes32(x) + int_to_bytes32(y)


def decode_raw(data):
    """Parse and validate a 64-byte X||Y public key."""
    data = _bytes(data, "point")
    if len(data) != RAW_LEN:
        raise PointEncodingError(f"raw X||Y is {RAW_LEN} bytes, got {len(data)}")
    return validate_point((int.from_bytes(data[:32], "big"),
                           int.from_bytes(data[32:], "big")))


def encode_uncompressed(point) -> bytes:
    """SEC 1 uncompressed: 0x04 || X || Y, 65 bytes."""
    return b"\x04" + encode_raw(point)


def decode_uncompressed(data):
    """Parse and validate SEC 1 uncompressed (0x04 || X || Y) only.

    The single byte 0x00 (SEC 1's identity encoding) raises
    IdentityPointError; compressed and hybrid forms raise PointEncodingError.
    """
    data = _bytes(data, "point")
    if data == b"\x00":
        raise IdentityPointError("0x00 encodes the identity")
    if len(data) != UNCOMPRESSED_LEN or data[0] != 0x04:
        raise PointEncodingError("SEC 1 uncompressed is 0x04 || X || Y, 65 bytes")
    return decode_raw(data[1:])


def encode_compressed(point) -> bytes:
    """SEC 1 compressed: (0x02 | y mod 2) || X, 33 bytes."""
    x, y = validate_point(point)
    return bytes([0x02 | (y & 1)]) + int_to_bytes32(x)


def decode_compressed(data):
    """Parse SEC 1 compressed (0x02/0x03 || X), recover y, validate.

    An X >= p raises CoordinateRangeError; an X with no point raises
    NotOnCurveError; the 0x00 identity byte raises IdentityPointError;
    any other length or prefix raises PointEncodingError.
    """
    data = _bytes(data, "point")
    if data == b"\x00":
        raise IdentityPointError("0x00 encodes the identity")
    if len(data) != COMPRESSED_LEN or data[0] not in (0x02, 0x03):
        raise PointEncodingError("SEC 1 compressed is 0x02/0x03 || X, 33 bytes")
    x = int.from_bytes(data[1:], "big")
    if x >= P:
        raise CoordinateRangeError("compressed X outside [0, p-1]")
    y = _sqrt_p((x * x * x + A * x + B) % P)
    if y is None:
        raise NotOnCurveError("compressed X is not the x of any P-256 point")
    if (y & 1) != (data[0] & 1):
        y = P - y  # y != 0 always: P-256 has no point of order 2
    return validate_point((x, y))


# ── Keys ────────────────────────────────────────────────────────────────────


def validate_private_key(d: int) -> int:
    if not _is_int(d) or not 1 <= d < N:
        raise ScalarRangeError("private key must be an int in [1, n-1]")
    return d


def private_key_from_bytes(data) -> int:
    """32 big-endian bytes to a private key in [1, n-1] (never reduced)."""
    return validate_private_key(bytes32_to_int(data))


def public_key(d: int):
    """Q = d * G."""
    return _from_jac(_jac_mul(validate_private_key(d), _to_jac(G)))


def generate_private_key() -> int:
    """Uniform in [1, n-1] from `secrets`. Development keys only."""
    return secrets.randbelow(N - 1) + 1


def generate_keypair():
    """(d, Q) for development use only."""
    d = generate_private_key()
    return d, public_key(d)


# ── ECDSA (FIPS 186-5 6.4, RFC 6979 3.2) ────────────────────────────────────


def _bits2int(data: bytes) -> int:
    # RFC 6979 2.3.2 with qlen = 256: keep the leftmost 256 bits.
    value = int.from_bytes(data, "big")
    excess = len(data) * 8 - 256
    return value >> excess if excess > 0 else value


def _bits2octets(data: bytes) -> bytes:
    # RFC 6979 2.3.4: bits2int, reduce once mod q, int2octets.
    return int_to_bytes32(_bits2int(data) % N)


def _rfc6979_nonces(d: int, digest: bytes):
    """RFC 6979 3.2 steps b to h, yielding candidates k in [1, n-1].

    The signer takes the first candidate that gives r != 0 and s != 0. The
    later ones are the step h.3 retry sequence, which no real signature
    reaches; the tests pin it through this generator.
    """
    x = int_to_bytes32(d)
    h1 = _bits2octets(digest)
    v = b"\x01" * 32
    k = b"\x00" * 32
    k = hmac.new(k, v + b"\x00" + x + h1, hashlib.sha256).digest()
    v = hmac.new(k, v, hashlib.sha256).digest()
    k = hmac.new(k, v + b"\x01" + x + h1, hashlib.sha256).digest()
    v = hmac.new(k, v, hashlib.sha256).digest()
    while True:
        v = hmac.new(k, v, hashlib.sha256).digest()  # tlen = qlen = 256
        candidate = _bits2int(v)
        if 1 <= candidate < N:
            yield candidate
        k = hmac.new(k, v + b"\x00", hashlib.sha256).digest()
        v = hmac.new(k, v, hashlib.sha256).digest()


def _sign_with_k(d: int, e: int, k: int):
    point = _from_jac(_jac_mul(k, _to_jac(G)))
    r = point[0] % N
    if r == 0:
        return None
    s = _inv_n(k) * (e + r * d) % N
    if s == 0:
        return None
    return r, s


def ecdsa_sign_digest(d: int, digest, *, k: int | None = None) -> bytes:
    """Sign a 32-byte SHA-256 digest; return raw r||s (64 bytes).

    DEVELOPMENT-ONLY: not constant time, never for production signing. The
    nonce k, the private key and the modular inverse all leak through
    timing in this implementation.

    k defaults to RFC 6979 3.2 (HMAC-SHA256). An explicit k, for published
    vectors only, must be in [1, n-1] and must not give r = 0 or s = 0. s is
    not normalised to the low half.
    """
    validate_private_key(d)
    digest = _bytes(digest, "digest")
    if len(digest) != DIGEST_LEN:
        raise P256Error(f"digest must be {DIGEST_LEN} bytes, got {len(digest)}")
    e = _bits2int(digest)
    if k is not None:
        if not _is_int(k) or not 1 <= k < N:
            raise ScalarRangeError("explicit k must be an int in [1, n-1]")
        rs = _sign_with_k(d, e, k)
        if rs is None:
            raise ScalarRangeError("explicit k gives r = 0 or s = 0")
    else:
        for candidate in _rfc6979_nonces(d, digest):
            rs = _sign_with_k(d, e, candidate)
            if rs is not None:
                break
    return int_to_bytes32(rs[0]) + int_to_bytes32(rs[1])


def ecdsa_sign(d: int, message, *, k: int | None = None) -> bytes:
    """ECDSA P-256/SHA-256 over `message`; raw r||s.

    DEVELOPMENT-ONLY: not constant time, never for production signing.
    See `ecdsa_sign_digest`.
    """
    return ecdsa_sign_digest(d, sha256(message), k=k)


def _decode_signature(sig):
    """Raw r||s to (r, s), or None for anything that is not a 64-byte
    bytes-like value with r and s both in [1, n-1] (never reduced)."""
    if not isinstance(sig, (bytes, bytearray, memoryview)):
        return None
    sig = bytes(sig)
    if len(sig) != SIGNATURE_LEN:
        return None
    r = int.from_bytes(sig[:32], "big")
    s = int.from_bytes(sig[32:], "big")
    if not (1 <= r < N and 1 <= s < N):
        return None
    return r, s


def ecdsa_verify_digest(public, digest, sig) -> bool:
    """FIPS 186-5 6.4.2 over a 32-byte digest.

    `public` is a point tuple; it is validated and an invalid key raises
    InvalidPointError (a bad key is the caller's problem, not a bad
    signature), and a digest that is not 32 bytes raises P256Error. Every
    signature-side failure returns False: a value that is not bytes,
    bytearray or memoryview, a length other than 64, r or s outside
    [1, n-1] (never reduced mod n), or a mismatch. Both s and n - s verify.
    """
    public = validate_point(public)
    digest = _bytes(digest, "digest")
    if len(digest) != DIGEST_LEN:
        raise P256Error(f"digest must be {DIGEST_LEN} bytes, got {len(digest)}")
    rs = _decode_signature(sig)
    if rs is None:
        return False
    r, s = rs
    e = _bits2int(digest)
    w = _inv_n(s)
    point = _mul_add(e * w % N, r * w % N, public)
    if point is None:
        return False
    return point[0] % N == r


def ecdsa_verify(public, message, sig) -> bool:
    """ECDSA P-256/SHA-256 verify of raw r||s over `message`."""
    return ecdsa_verify_digest(public, sha256(message), sig)


# ── ECDH (SEC 1 3.3.1) ──────────────────────────────────────────────────────


def ecdh(d: int, peer) -> bytes:
    """Shared secret: the x coordinate of d * peer, 32 bytes big-endian.

    NOT CONSTANT TIME. This is a secret-scalar operation wherever it runs,
    a race server included: d leaks through timing. That is acceptable on a
    host verifier only because its ECDH key is single-use (one fresh key
    per OPEN_SESSION, design "Protocol summary"); never use this with a
    long-lived key.

    The output is the x coordinate only, so ecdh(d, Q) == ecdh(d, -Q): the
    secret alone does not say which of the two points was used. Callers
    must bind the exact public-key bytes as sent into the KDF input (the
    design does so through the opening-statement hash used as HKDF info).

    The peer point is validated (InvalidPointError otherwise) and the
    private key must be in [1, n-1]. With both valid the product cannot be
    the identity, but it is checked anyway (SEC 1 3.3.1 step 2).
    """
    validate_private_key(d)
    peer = validate_point(peer)
    shared = _from_jac(_jac_mul(d, _to_jac(peer)))
    if shared is None:
        raise IdentityPointError("shared point is the identity")
    return int_to_bytes32(shared[0])


# ── HKDF-SHA256 (RFC 5869) ──────────────────────────────────────────────────

HASH_LEN = 32


def hkdf_extract(salt, ikm) -> bytes:
    """PRK = HMAC-SHA256(salt, IKM); a None or empty salt is HashLen zeros.

    The salt must be None or bytes-like: an empty str, list or dict raises
    TypeError rather than becoming the zero salt.
    """
    salt = b"" if salt is None else _bytes(salt, "salt")
    if not salt:
        salt = b"\x00" * HASH_LEN
    return hmac.new(salt, _bytes(ikm, "ikm"), hashlib.sha256).digest()


def hkdf_expand(prk, info, length: int) -> bytes:
    """OKM = T(1) || T(2) || ... truncated to `length` (<= 255 * HashLen)."""
    prk = _bytes(prk, "prk")
    info = b"" if info is None else _bytes(info, "info")
    if len(prk) < HASH_LEN:
        raise P256Error("PRK must be at least HashLen (32) bytes")
    if not _is_int(length) or not 0 <= length <= 255 * HASH_LEN:
        raise P256Error("HKDF length must be in [0, 8160]")
    okm = b""
    block = b""
    counter = 1
    while len(okm) < length:
        block = hmac.new(prk, block + info + bytes([counter]),
                         hashlib.sha256).digest()
        okm += block
        counter += 1
    return okm[:length]


def hkdf(ikm, *, salt, info, length: int) -> bytes:
    """HKDF-Expand(HKDF-Extract(salt, IKM), info, length).

    salt, info and length are keyword-only: RFC 5869 and hkdf_extract take
    the salt first, and a positional (ikm, salt) call would swap the two
    silently.
    """
    return hkdf_expand(hkdf_extract(salt, ikm), info, length)
