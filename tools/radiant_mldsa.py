#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""ML-DSA-44 (FIPS 204) in plain Python, for ADR 0030 phase 3 TESTS ONLY.

Written from FIPS 204 (August 2024): key generation from a 32-byte seed
(Algorithm 6, ML-DSA.KeyGen_internal), pure signing with a context string
(Algorithms 2 and 7) and verification (Algorithms 3 and 8). Hedged signing
takes a caller-supplied 32-byte `rnd`; deterministic signing uses 32 zero
bytes, as FIPS 204 section 3.4 defines it.

This is the host-side check of the experimental suite 0xF0 and of the board's
ML-DSA (radiant/tests/prov_selftest `pvpq pq`). It is NOT constant time, NOT
hardened, and NOT part of any production verifier: owner ruling 2026-12-09
keeps P-256 as the only production provenance algorithm (ADR 0030).

    python tools/radiant_mldsa.py --selftest
"""

from __future__ import annotations

import argparse
import hashlib
import sys

# ── ML-DSA-44 parameters (FIPS 204 table 1) ───────────────────────────────
Q = 8380417
N = 256
D = 13
TAU = 39
LAMBDA = 128
GAMMA1 = 1 << 17
GAMMA2 = (Q - 1) // 88
K = 4
L = 4
ETA = 2
BETA = TAU * ETA
OMEGA = 80
CTILDE_BYTES = LAMBDA // 4

PK_BYTES = 32 + K * 32 * (23 - D)  # 1312
SIG_BYTES = CTILDE_BYTES + L * 32 * 18 + OMEGA + K  # 2420

ZETA = 1753
N_INV = pow(256, Q - 2, Q)


def _brv8(x: int) -> int:
    return int(f"{x:08b}"[::-1], 2)


ZETAS = [pow(ZETA, _brv8(m), Q) for m in range(256)]


def _h(data: bytes, n: int) -> bytes:
    return hashlib.shake_256(data).digest(n)


def _g(data: bytes, n: int) -> bytes:
    return hashlib.shake_128(data).digest(n)


def _mod_pm(r: int, a: int) -> int:
    """r mod± a: the representative in (-a/2, a/2]."""
    r %= a
    if r > a // 2:
        r -= a
    return r


def _inf_norm(polys) -> int:
    return max(abs(_mod_pm(c, Q)) for p in polys for c in p)


# ── NTT (Algorithms 41, 42) ───────────────────────────────────────────────
def ntt(w):
    a = list(w)
    m = 0
    ln = 128
    while ln >= 1:
        start = 0
        while start < 256:
            m += 1
            z = ZETAS[m]
            for j in range(start, start + ln):
                t = z * a[j + ln] % Q
                a[j + ln] = (a[j] - t) % Q
                a[j] = (a[j] + t) % Q
            start += 2 * ln
        ln //= 2
    return a


def intt(w):
    a = list(w)
    m = 256
    ln = 1
    while ln < 256:
        start = 0
        while start < 256:
            m -= 1
            z = (-ZETAS[m]) % Q
            for j in range(start, start + ln):
                t = a[j]
                a[j] = (t + a[j + ln]) % Q
                a[j + ln] = z * (t - a[j + ln]) % Q
            start += 2 * ln
        ln *= 2
    return [x * N_INV % Q for x in a]


def _pmul(a, b):
    return [x * y % Q for x, y in zip(a, b)]


def _padd(a, b):
    return [(x + y) % Q for x, y in zip(a, b)]


def _psub(a, b):
    return [(x - y) % Q for x, y in zip(a, b)]


def _matvec_ntt(a_hat, v_hat):
    out = []
    for row in a_hat:
        acc = [0] * N
        for a_ij, v_j in zip(row, v_hat):
            acc = _padd(acc, _pmul(a_ij, v_j))
        out.append(acc)
    return out


# ── Bit packing (Algorithms 9-21) ─────────────────────────────────────────
def _pack_bits(values, bits: int) -> bytes:
    acc = 0
    nbits = 0
    out = bytearray()
    for v in values:
        acc |= v << nbits
        nbits += bits
        while nbits >= 8:
            out.append(acc & 0xFF)
            acc >>= 8
            nbits -= 8
    assert nbits == 0
    return bytes(out)


def _unpack_bits(data: bytes, bits: int, count: int):
    acc = int.from_bytes(data, "little")
    mask = (1 << bits) - 1
    return [(acc >> (i * bits)) & mask for i in range(count)]


def simple_bit_pack(w, b: int) -> bytes:
    return _pack_bits(w, b.bit_length())


def bit_pack(w, a: int, b: int) -> bytes:
    return _pack_bits([(b - x) for x in w], (a + b).bit_length())


def bit_unpack(v: bytes, a: int, b: int):
    return [b - x for x in _unpack_bits(v, (a + b).bit_length(), N)]


def hint_bit_pack(h) -> bytes:
    y = bytearray(OMEGA + K)
    index = 0
    for i in range(K):
        for j in range(N):
            if h[i][j]:
                y[index] = j
                index += 1
        y[OMEGA + i] = index
    return bytes(y)


def hint_bit_unpack(y: bytes):
    h = [[0] * N for _ in range(K)]
    index = 0
    for i in range(K):
        if y[OMEGA + i] < index or y[OMEGA + i] > OMEGA:
            return None
        first = index
        while index < y[OMEGA + i]:
            if index > first and y[index - 1] >= y[index]:
                return None
            h[i][y[index]] = 1
            index += 1
    for i in range(index, OMEGA):
        if y[i] != 0:
            return None
    return h


T1_BITS = 23 - D  # bitlen(q-1) - d = 10
W1_MAX = (Q - 1) // (2 * GAMMA2) - 1  # 43
Z_BYTES = 32 * 18


def pk_encode(rho: bytes, t1) -> bytes:
    return rho + b"".join(simple_bit_pack(p, (1 << T1_BITS) - 1) for p in t1)


def pk_decode(pk: bytes):
    if len(pk) != PK_BYTES:
        raise ValueError("ML-DSA-44 public key must be 1312 bytes")
    rho = pk[:32]
    step = 32 * T1_BITS
    t1 = [_unpack_bits(pk[32 + i * step:32 + (i + 1) * step], T1_BITS, N) for i in range(K)]
    return rho, t1


def sig_encode(c_tilde: bytes, z, h) -> bytes:
    return (c_tilde + b"".join(bit_pack([_mod_pm(c, Q) for c in p], GAMMA1 - 1, GAMMA1)
                               for p in z) + hint_bit_pack(h))


def sig_decode(sig: bytes):
    if len(sig) != SIG_BYTES:
        return None
    c_tilde = sig[:CTILDE_BYTES]
    off = CTILDE_BYTES
    z = []
    for _ in range(L):
        z.append([x % Q for x in bit_unpack(sig[off:off + Z_BYTES], GAMMA1 - 1, GAMMA1)])
        off += Z_BYTES
    h = hint_bit_unpack(sig[off:])
    if h is None:
        return None
    return c_tilde, z, h


def w1_encode(w1) -> bytes:
    return b"".join(simple_bit_pack(p, W1_MAX) for p in w1)


# ── Sampling (Algorithms 29-34) ───────────────────────────────────────────
def _xof_stream(fn, seed: bytes, start: int = 1024):
    n = start
    while True:
        buf = fn(seed, n)
        yield buf
        n *= 2


def sample_in_ball(rho: bytes):
    c = [0] * N
    n = 8 + 256
    while True:
        buf = _h(rho, n)
        signs = int.from_bytes(buf[:8], "little")
        pos = 8
        ok = True
        cc = [0] * N
        for i in range(N - TAU, N):
            while True:
                if pos >= len(buf):
                    ok = False
                    break
                j = buf[pos]
                pos += 1
                if j <= i:
                    break
            if not ok:
                break
            cc[i] = cc[j]
            cc[j] = (Q - 1) if (signs >> (i + TAU - N)) & 1 else 1
        if ok:
            c = cc
            return c
        n *= 2


def rej_ntt_poly(seed: bytes):
    for buf in _xof_stream(_g, seed, 840):
        a = []
        pos = 0
        while len(a) < N and pos + 3 <= len(buf):
            z = buf[pos] | (buf[pos + 1] << 8) | ((buf[pos + 2] & 0x7F) << 16)
            pos += 3
            if z < Q:
                a.append(z)
        if len(a) == N:
            return a


def _coeff_from_half_byte(b: int):
    if b < 15:
        return (2 - (b % 5)) % Q
    return None


def rej_bounded_poly(seed: bytes):
    for buf in _xof_stream(_h, seed, 256):
        a = []
        for z in buf:
            for half in (z & 0x0F, z >> 4):
                v = _coeff_from_half_byte(half)
                if v is not None and len(a) < N:
                    a.append(v)
            if len(a) == N:
                return a


def expand_a(rho: bytes):
    return [[rej_ntt_poly(rho + bytes([s, r])) for s in range(L)] for r in range(K)]


def expand_s(rho_p: bytes):
    s1 = [rej_bounded_poly(rho_p + r.to_bytes(2, "little")) for r in range(L)]
    s2 = [rej_bounded_poly(rho_p + (r + L).to_bytes(2, "little")) for r in range(K)]
    return s1, s2


def expand_mask(rho_pp: bytes, mu: int):
    c = 1 + (GAMMA1 - 1).bit_length()
    y = []
    for r in range(L):
        v = _h(rho_pp + (mu + r).to_bytes(2, "little"), 32 * c)
        y.append([x % Q for x in bit_unpack(v, GAMMA1 - 1, GAMMA1)])
    return y


# ── Rounding (Algorithms 35-40) ───────────────────────────────────────────
def power2round(r: int):
    rp = r % Q
    r0 = _mod_pm(rp, 1 << D)
    return (rp - r0) >> D, r0


def decompose(r: int):
    rp = r % Q
    r0 = _mod_pm(rp, 2 * GAMMA2)
    if rp - r0 == Q - 1:
        return 0, r0 - 1
    return (rp - r0) // (2 * GAMMA2), r0


def high_bits(r: int) -> int:
    return decompose(r)[0]


def low_bits(r: int) -> int:
    return decompose(r)[1]


def make_hint(z: int, r: int) -> int:
    return int(high_bits(r) != high_bits(r + z))


def use_hint(h: int, r: int) -> int:
    m = (Q - 1) // (2 * GAMMA2)
    r1, r0 = decompose(r)
    if h == 1 and r0 > 0:
        return (r1 + 1) % m
    if h == 1 and r0 <= 0:
        return (r1 - 1) % m
    return r1


# ── The scheme ────────────────────────────────────────────────────────────
class PrivateKey:
    """The expanded key (FIPS 204 sk fields, kept as polynomials), with the
    matrix and the NTT forms sign needs computed once."""

    def __init__(self, rho, key, tr, s1, s2, t0, pk, a_hat=None):
        self.rho, self.key, self.tr = rho, key, tr
        self.s1, self.s2, self.t0 = s1, s2, t0
        self.public_key = pk
        self.a_hat = expand_a(rho) if a_hat is None else a_hat
        self.s1_hat = [ntt(p) for p in s1]
        self.s2_hat = [ntt(p) for p in s2]
        self.t0_hat = [ntt(p) for p in t0]


def keygen(seed: bytes) -> PrivateKey:
    """ML-DSA.KeyGen_internal(xi) for ML-DSA-44 (the 32-byte seed PSA imports)."""
    if len(seed) != 32:
        raise ValueError("seed must be 32 bytes")
    ex = _h(seed + bytes([K, L]), 128)
    rho, rho_p, key = ex[:32], ex[32:96], ex[96:]
    a_hat = expand_a(rho)
    s1, s2 = expand_s(rho_p)
    s1_hat = [ntt(p) for p in s1]
    t = [_padd(intt(p), s2_i) for p, s2_i in zip(_matvec_ntt(a_hat, s1_hat), s2)]
    t1 = [[power2round(c)[0] for c in p] for p in t]
    t0 = [[power2round(c)[1] % Q for c in p] for p in t]
    pk = pk_encode(rho, t1)
    tr = _h(pk, 64)
    return PrivateKey(rho, key, tr, s1, s2, t0, pk, a_hat)


def _message_prime(msg: bytes, ctx: bytes) -> bytes:
    if len(ctx) > 255:
        raise ValueError("context longer than 255 bytes")
    return bytes([0, len(ctx)]) + ctx + msg


def sign(sk: PrivateKey, msg: bytes, ctx: bytes = b"", rnd: bytes | None = None) -> bytes:
    """ML-DSA.Sign (pure). rnd None = deterministic (32 zero bytes)."""
    rnd = bytes(32) if rnd is None else rnd
    if len(rnd) != 32:
        raise ValueError("rnd must be 32 bytes")
    a_hat, s1_hat, s2_hat, t0_hat = sk.a_hat, sk.s1_hat, sk.s2_hat, sk.t0_hat
    mu = _h(sk.tr + _message_prime(msg, ctx), 64)
    rho_pp = _h(sk.key + rnd + mu, 64)
    kappa = 0
    while True:
        y = expand_mask(rho_pp, kappa)
        kappa += L
        w = [intt(p) for p in _matvec_ntt(a_hat, [ntt(p) for p in y])]
        w1 = [[high_bits(c) for c in p] for p in w]
        c_tilde = _h(mu + w1_encode(w1), CTILDE_BYTES)
        c_hat = ntt(sample_in_ball(c_tilde))
        cs1 = [intt(_pmul(c_hat, p)) for p in s1_hat]
        cs2 = [intt(_pmul(c_hat, p)) for p in s2_hat]
        z = [_padd(a, b) for a, b in zip(y, cs1)]
        r0 = [[low_bits(c) for c in _psub(a, b)] for a, b in zip(w, cs2)]
        if _inf_norm(z) >= GAMMA1 - BETA or max(abs(c) for p in r0 for c in p) >= GAMMA2 - BETA:
            continue
        ct0 = [intt(_pmul(c_hat, p)) for p in t0_hat]
        if _inf_norm(ct0) >= GAMMA2:
            continue
        w_cs2 = [_psub(a, b) for a, b in zip(w, cs2)]
        h = [[make_hint((-x) % Q, (r + x) % Q) for x, r in zip(ct0_i, wc_i)]
             for ct0_i, wc_i in zip(ct0, w_cs2)]
        if sum(map(sum, h)) > OMEGA:
            continue
        return sig_encode(c_tilde, z, h)


def verify(pk: bytes, msg: bytes, sig: bytes, ctx: bytes = b"") -> bool:
    """ML-DSA.Verify (pure)."""
    try:
        rho, t1 = pk_decode(pk)
        mp = _message_prime(msg, ctx)
    except ValueError:
        return False
    dec = sig_decode(sig)
    if dec is None:
        return False
    c_tilde, z, h = dec
    if _inf_norm(z) >= GAMMA1 - BETA:
        return False
    a_hat = expand_a(rho)
    tr = _h(pk, 64)
    mu = _h(tr + mp, 64)
    c_hat = ntt(sample_in_ball(c_tilde))
    az = _matvec_ntt(a_hat, [ntt(p) for p in z])
    ct1 = [_pmul(c_hat, ntt([(c << D) % Q for c in p])) for p in t1]
    w_approx = [intt(_psub(a, b)) for a, b in zip(az, ct1)]
    w1 = [[use_hint(hb, r) for hb, r in zip(h_i, w_i)] for h_i, w_i in zip(h, w_approx)]
    return _h(mu + w1_encode(w1), CTILDE_BYTES) == c_tilde


# ── Known answers ─────────────────────────────────────────────────────────
# Oberon PSA Crypto's own ML-DSA-44 vectors (NCS v3.4.0,
# modules/crypto/oberon-psa-crypto/tests/src/oberon_test_ml_kem_dsa.c,
# Apache-2.0, Copyright Oberon microsystems AG): SHAKE128-256 of the public
# key for SEED, and of the deterministic signature of MESSAGE (empty context).
# The board's `pvpq pq` checks the same two digests, so a match here and there
# ties the board's ML-DSA to this independent implementation.
KAT_SEED = bytes.fromhex(
    "6DBBC4375136DF3B07F7C70E639E223E177E7FD53B161B3F4D57791794F12624")
KAT_MESSAGE = bytes.fromhex(
    "20A7B7E10F70496CC38220B944DEF699BF14D14E55CF4C90A12C1B33FC80FFFF")
KAT_PK_SHAKE128 = bytes.fromhex(
    "0cbe6218a6f52d7b5c1afbb5fd37f7e97e0c864fff428b964200f40237f68237")
KAT_SIG_DET_SHAKE128 = bytes.fromhex(
    "e6c883246880c8c12fe2326a1ee8bcb9e4c8e1aa8b324191b4718eeb7936df06")


def selftest() -> bool:
    sk = keygen(KAT_SEED)
    ok_pk = _g(sk.public_key, 32) == KAT_PK_SHAKE128
    sig = sign(sk, KAT_MESSAGE)
    ok_sig = _g(sig, 32) == KAT_SIG_DET_SHAKE128
    ok_ver = verify(sk.public_key, KAT_MESSAGE, sig)
    bad = bytearray(sig)
    bad[100] ^= 1
    ok_tamper = not verify(sk.public_key, KAT_MESSAGE, bytes(bad))
    for name, ok in (("kat_pk", ok_pk), ("kat_sig_det", ok_sig), ("verify", ok_ver),
                     ("tamper_refused", ok_tamper)):
        print(f"radiant_mldsa {name} {'PASS' if ok else 'FAIL'}")
    return ok_pk and ok_sig and ok_ver and ok_tamper


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--selftest", action="store_true", help="run the known answers")
    args = ap.parse_args(argv)
    if args.selftest:
        return 0 if selftest() else 1
    ap.print_help()
    return 2


if __name__ == "__main__":
    sys.exit(main())
