# SPDX-License-Identifier: Apache-2.0
"""Crypto of the Equipment Component Service, written from the specification.

Sources: docs/radiant-actuator.md sections 10.1, 14.2, 28.1.6, 28.2.4,
28.2.6, and tests/vectors/ecomp/README.md ("The test key").

One item is not in the documents this exit check may read: the layout of
the stock `nonce_block` (radiant-security.md section 3.3, which is outside
the clean-room list). `nonce_block()` below is a guess, pinned by search
against the section 28 vectors; see GUESSES.
"""

from __future__ import annotations

import struct

from cryptography.hazmat.primitives.cmac import CMAC
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

GUESSES = []


def cmac(key: bytes, msg: bytes) -> bytes:
    c = CMAC(algorithms.AES(key))
    c.update(msg)
    return c.finalize()


def aes_ctr(key: bytes, iv: bytes, data: bytes) -> bytes:
    enc = Cipher(algorithms.AES(key), modes.CTR(iv)).encryptor()
    return enc.update(data) + enc.finalize()


ZERO16 = bytes(16)


def k_open() -> bytes:
    # 14.2: CMAC(0^128, "RADIANT-act-open"), the 16 ASCII bytes, no terminator.
    return cmac(ZERO16, b"RADIANT-act-open")


def kdf_block(label: str, ctx32: int, devnum: int) -> bytes:
    # 14.2: 0x01 || label || 0x00 || session_id[4 LE] || base_devnum[2 LE] || 0x00 0x80
    return (b"\x01" + label.encode("ascii") + b"\x00" + struct.pack("<I", ctx32)
            + struct.pack("<H", devnum) + b"\x00\x80")


def kdf(key: bytes, label: str, ctx32: int, devnum: int) -> bytes:
    # SP 800-108 counter mode, one block: CMAC(key, block).
    return cmac(key, kdf_block(label, ctx32, devnum))


def k_sess(k_slot: bytes, session_id: int, devnum: int) -> bytes:
    return kdf(k_slot, "act", session_id, devnum)


def key_id(k_slot: bytes) -> bytes:
    # 14.2: bytes 0-3 of CMAC(K_slot, "id"); a uint32 LE on page 52 / page 60.
    return cmac(k_slot, b"id")[:4]


def b0(direction: int, device_type: int, devnum: int, session_id: int,
       slot: int, counter: int, age: int) -> bytes:
    # 10.1 table.
    return (bytes([0x08, direction, device_type]) + struct.pack("<H", devnum)
            + struct.pack("<I", session_id) + bytes([slot])
            + struct.pack("<I", counter) + struct.pack("<H", age))


def command_tag(ks: bytes, blk0: bytes, burst0_15: bytes) -> bytes:
    return cmac(ks, blk0 + burst0_15)[:8]


def response_tag(ks: bytes, blk0: bytes, page8: bytes) -> bytes:
    return cmac(ks, blk0 + page8)[:8]


def ri_tag(ks: bytes, blk0: bytes, page0_3: bytes) -> bytes:
    return cmac(ks, blk0 + page0_3)[:4]


def k_slot_from_dh(shared: bytes, pub_a: bytes, pub_b: bytes) -> bytes:
    # 10.1: K_slot = CMAC_PRK("RADIANT-act-slot\0" || PK_lo || PK_hi),
    # PRK = CMAC(0^128, DH output); keys ordered by unsigned byte comparison.
    prk = cmac(ZERO16, shared)
    lo, hi = sorted([pub_a, pub_b])
    return cmac(prk, b"RADIANT-act-slot\x00" + lo + hi)


def set_check(pubkey: bytes) -> bytes:
    # 28.1.4: bytes 0-3 of CMAC(0^128, public key).
    return cmac(ZERO16, pubkey)[:4]


# --- section 28.2: nonce_block (guessed layout, see GUESSES) -------------

# The actuator text says only: "The existing domains put their byte at
# offset 8 of radiant_sec_nonce_block", and calls it with
# (epoch, devnum, counter, domain).  The layout below was found by search
# against the root-wrap and window-tag vectors (see find_nonce_layout()).
NONCE_LAYOUT = None  # set below


def _fixed_layout(epoch, devnum, counter, domain):
    # Found by find_nonce_layout() against every section 28 vector: epoch
    # from byte 0 (width not pinned: every vector's epoch is below 256; taken
    # as 4 bytes), device number bytes 4-5, counter bytes 6-7, domain byte 8,
    # bytes 9-15 zero.
    b = bytearray(16)
    b[0:4] = struct.pack("<I", epoch)
    b[4:6] = struct.pack("<H", devnum)
    b[6:8] = struct.pack("<H", counter & 0xFFFF)
    b[8] = domain
    return bytes(b)


GUESSES.append("nonce_block layout (radiant-security.md 3.3 is outside the clean-room list): "
               "epoch LE at byte 0 (width unpinned), devnum bytes 4-5, counter bytes 6-7, domain byte 8, zeros")


def nonce_block(epoch: int, devnum: int, counter: int, domain: int) -> bytes:
    return (NONCE_LAYOUT or _fixed_layout)(epoch, devnum, counter, domain)


def _layouts():
    """Plausible 16-byte layouts: domain at offset 8, the other three fields
    (epoch 1/2/4 bytes, devnum 2, counter 2/4) placed without overlap in the
    remaining bytes, zero fill."""
    import itertools
    free = [i for i in range(16) if i != 8]
    for ew in (1, 2, 4):
        for cw in (2, 4):
            fields = [("e", ew), ("d", 2), ("c", cw)]
            for order in itertools.permutations(fields):
                for starts in itertools.product(range(16), repeat=3):
                    spans = []
                    ok = True
                    for (n, w), s in zip(order, starts):
                        rng = list(range(s, s + w))
                        if s + w > 16 or any(r == 8 for r in rng):
                            ok = False
                            break
                        spans.append((n, s, w))
                    if not ok:
                        continue
                    used = [i for _, s, w in spans for i in range(s, s + w)]
                    if len(used) != len(set(used)):
                        continue
                    yield tuple(spans)


def _mk(spans):
    def f(epoch, devnum, counter, domain):
        b = bytearray(16)
        b[8] = domain
        for n, s, w in spans:
            v = {"e": epoch, "d": devnum, "c": counter}[n]
            b[s:s + w] = (v & ((1 << (8 * w)) - 1)).to_bytes(w, "little")
        return bytes(b)
    f.spans = spans
    return f


def root_wrap(k_slot, generation, base_devnum, k_bcast, w, session_id, counter, slot):
    # 28.2.4.
    k_wrap = kdf(k_slot, "bkw", generation, base_devnum)
    k_wmac = kdf(k_slot, "bkm", generation, base_devnum)
    n = nonce_block(0, base_devnum, 0, 0x06)
    ct = aes_ctr(k_wrap, n, k_bcast)
    mac = cmac(k_wmac, n + ct + struct.pack("<I", generation) + bytes([w])
               + struct.pack("<I", session_id) + struct.pack("<I", counter)
               + bytes([slot]))[:8]
    return ct + mac + struct.pack("<I", generation) + bytes([w, 0xFF])


def k_p1(k_bcast, epoch, base_devnum):
    return kdf(k_bcast, "pg1", epoch, base_devnum)


def window_tag(kp1, devnum, window_start, pages, w):
    # 28.2.6: nonce_block with epoch field = index bits 16-23, counter field
    # = low 16 bits, the on-air device number, domain 0x02; then bytes 0-6
    # of each page; trunc to 8W bits = W bytes.
    n = nonce_block((window_start >> 16) & 0xFF, devnum, window_start & 0xFFFF, 0x02)
    msg = n + b"".join(p[:7] for p in pages)
    return cmac(kp1, msg)[:w]


def find_nonce_layout(wrap_vectors, tag_vectors):
    """Return the layouts consistent with every given vector."""
    global NONCE_LAYOUT
    hits = []
    for spans in _layouts():
        f = _mk(spans)
        NONCE_LAYOUT = f
        good = True
        for v in wrap_vectors:
            fl = v["fields"]
            got = root_wrap(bytes.fromhex(fl["k_slot"]), fl["generation"], fl["base_devnum"],
                            bytes.fromhex(fl["k_bcast"]), fl["w"], fl["session_id"],
                            fl["counter"], fl["slot"])
            if got.hex().upper() != v["hex"]:
                good = False
                break
        if good:
            for v in tag_vectors:
                fl = v["fields"]
                kp = k_p1(bytes.fromhex(fl["k_bcast"]), fl["key_epoch"], fl["base_devnum"])
                pages = [bytes.fromhex(p) for p in fl["pages"]]
                got = window_tag(kp, fl["devnum"], fl["window_start"], pages, len(pages))
                if got.hex().upper() != v["hex"]:
                    good = False
                    break
        if good:
            hits.append(f)
    NONCE_LAYOUT = hits[0] if hits else None
    return hits
