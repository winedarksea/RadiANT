#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Published vectors for tools/radiant_crypto.py.

    python -m unittest discover -s tools -p "test_*.py"

Four published sets and one cross-check:

  * FIPS-197 C.1 and appendix B          AES-128 block encryption
  * RFC 4493 section 4                   AES-CMAC, including the subkeys and
                                         the empty message
  * SP 800-38A F.5.1                     AES-128-CTR
  * self-consistency                     the SP 800-108 KDF against a
                                         hand-built block, and the two blocks
                                         docs/radiant-security.md pins

The same vectors run in C in radiant/tests/src/test_sec_aes.c, and the KDF
and nonce values below appear there as literals, so the two implementations
check against each other, not only against themselves - two implementations
of one idea agreeing proves less than either agreeing with NIST.

No board, no toolchain, no `native_sim`: every C assertion in this project
runs only in CI on Linux, so this is the layer a developer iterates against
on Windows.
"""

from __future__ import annotations

import unittest

try:
    from . import radiant_crypto as rc
except ImportError:                       # run as a script or discovered flat
    import radiant_crypto as rc


# RFC 4493's key, and the SP 800-38A plaintext, which are the same four blocks.
RFC4493_KEY = bytes.fromhex("2b7e151628aed2a6abf7158809cf4f3c")
NIST_MESSAGE = bytes.fromhex(
    "6bc1bee22e409f96e93d7e117393172a"
    "ae2d8a571e03ac9c9eb76fac45af8e51"
    "30c81c46a35ce411e5fbc1191a0a52ef"
    "f69f2445df4f9b17ad2b417be66c3710"
)


class TestAes128(unittest.TestCase):
    """FIPS-197."""

    def test_appendix_c1(self):
        got = rc.encrypt_block(
            bytes.fromhex("000102030405060708090a0b0c0d0e0f"),
            bytes.fromhex("00112233445566778899aabbccddeeff"))
        self.assertEqual(got.hex(), "69c4e0d86a7b0430d8cdb78070b4c55a")

    def test_appendix_b(self):
        got = rc.encrypt_block(
            RFC4493_KEY, bytes.fromhex("3243f6a8885a308d313198a2e0370734"))
        self.assertEqual(got.hex(), "3925841d02dc09fbdc118597196a0b32")

    def test_key_length_is_refused_loudly(self):
        # A truncated/padded key raises rather than being coerced.
        with self.assertRaises(ValueError):
            rc.encrypt_block(bytes(15), bytes(16))
        with self.assertRaises(ValueError):
            rc.encrypt_block(bytes(16), bytes(15))


class TestCmac(unittest.TestCase):
    """RFC 4493 section 4."""

    def test_subkeys(self):
        k1, k2 = rc.cmac_subkeys(RFC4493_KEY)
        self.assertEqual(k1.hex(), "fbeed618357133667c85e08f7236a8de")
        self.assertEqual(k2.hex(), "f7ddac306ae266ccf90bc11ee46d513b")

    def test_vectors(self):
        for length, want in (
                (0, "bb1d6929e95937287fa37d129b756746"),
                (16, "070a16b46b4d4144f79bdd9dd04a287c"),
                (40, "dfa66747de9ae63030ca32611497c827"),
                (64, "51f0bebf7e3b9d92fc49741779363cfe"),
        ):
            with self.subTest(length=length):
                got = rc.cmac(RFC4493_KEY, NIST_MESSAGE[:length])
                self.assertEqual(got.hex(), want)

    def test_multiple_of_sixteen_uses_the_other_subkey(self):
        # A message length that's a multiple of 16 takes K1 and no padding;
        # one byte shorter takes K2 and a 0x80 pad, so they must differ.
        a = rc.cmac(RFC4493_KEY, NIST_MESSAGE[:16])
        b = rc.cmac(RFC4493_KEY, NIST_MESSAGE[:15])
        self.assertNotEqual(a, b)


class TestCtr(unittest.TestCase):
    """SP 800-38A F.5.1, CTR-AES128.Encrypt."""

    IV = bytes.fromhex("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff")
    CIPHERTEXT = bytes.fromhex(
        "874d6191b620e3261bef6864990db6ce"
        "9806f66b7970fdff8617187bb9fffdff"
        "5ae4df3edbd5d35e5b4f09020db03eab"
        "1e031dda2fbe03d1792170a0f3009cee"
    )

    def test_encrypt(self):
        got = rc.ctr_xor(RFC4493_KEY, self.IV, NIST_MESSAGE)
        self.assertEqual(got, self.CIPHERTEXT)

    def test_is_its_own_inverse(self):
        back = rc.ctr_xor(RFC4493_KEY, self.IV, self.CIPHERTEXT)
        self.assertEqual(back, NIST_MESSAGE)

    def test_partial_block(self):
        # Five bytes is what X_CONF uses with X_AUTH on (bytes [2..6] of a page);
        # without X_AUTH it covers six, [2..7].
        got = rc.ctr_xor(RFC4493_KEY, self.IV, NIST_MESSAGE[:5])
        self.assertEqual(got, self.CIPHERTEXT[:5])

    def test_counter_increments_across_the_whole_block(self):
        # An all-ones counter block must carry into byte 0, not wrap the
        # last byte in place; RadiANT never reaches this but two
        # implementations disagreeing here would diverge on a long message.
        iv = b"\xff" * 16
        stream = rc.ctr_xor(RFC4493_KEY, iv, bytes(32))
        self.assertEqual(stream[:16], rc.encrypt_block(RFC4493_KEY, iv))
        self.assertEqual(stream[16:], rc.encrypt_block(RFC4493_KEY, bytes(16)))


class TestPinnedBlocks(unittest.TestCase):
    """docs/radiant-security.md section 3.3, byte for byte."""

    def test_nonce_block(self):
        got = rc.nonce_block(0x11223344, 0xBEEF, 0x0102, rc.DOM_CTR)
        self.assertEqual(got.hex(), "44332211efbe02010100000000000000")
        self.assertEqual(len(got), 16)

    def test_domain_byte_separates_keystream_from_mac(self):
        # Without this field, a keystream block and a MAC block can coincide
        # under one (epoch, devnum, counter), leaking the tag key.
        args = (7, 0x1234, 9)
        ctr = rc.nonce_block(*args, rc.DOM_CTR)
        mac = rc.nonce_block(*args, rc.DOM_SPREAD_MAC)
        desc = rc.nonce_block(*args, rc.DOM_DESC_MAC)
        self.assertEqual(len({ctr, mac, desc}), 3)
        self.assertEqual(ctr[8], 0x01)
        self.assertEqual(mac[8], 0x02)
        self.assertEqual(desc[8], 0x03)

    def test_kdf_block(self):
        got = rc.kdf_block("enc", 0x11223344, 0xBEEF)
        self.assertEqual(got.hex(), "01656e6300443322 11efbe0080".replace(" ", ""))

    def test_kdf_is_cmac_over_that_block(self):
        root = bytes(range(16))
        for label in ("enc", "auth", "cmd"):
            with self.subTest(label=label):
                self.assertEqual(
                    rc.kdf(root, label, 0x11223344, 0xBEEF),
                    rc.cmac(root, rc.kdf_block(label, 0x11223344, 0xBEEF)))

    def test_kdf_vectors_shared_with_the_c_implementation(self):
        # Also in radiant/tests/src/test_sec_aes.c; agreeing is the
        # assertion, neither side is authoritative.
        root = bytes(range(16))
        self.assertEqual(rc.kdf(root, "enc", 0x11223344, 0xBEEF).hex(),
                         "58d0157f06ca49c14144c2db93e91b40")
        self.assertEqual(rc.kdf(root, "auth", 0x11223344, 0xBEEF).hex(),
                         "6070645b3a9f3eac4a9eafa05b777112")
        self.assertEqual(rc.kdf(root, "id", 0, 0xBEEF).hex(),
                         "5a6a14a0289735712bf7d19a0230887f")
        self.assertEqual(rc.kdf(root, "cmd", 0x11223344, 0xBEEF).hex(),
                         "4ba0c7a190d3dd0e45243a1dee283b29")

    def test_id_label_is_epoch_less(self):
        # "id" uses epoch = 0; anything else is a mistake, not a variant.
        with self.assertRaises(ValueError):
            rc.kdf(bytes(16), "id", 1, 0)

    def test_base_devnum_separates_two_sensors_under_one_root(self):
        # A household sharing one root across two same-type sensors: binding
        # base_devnum into the KDF gives each its own keys.
        root = bytes(range(16))
        self.assertNotEqual(rc.kdf(root, "enc", 5, 1),
                            rc.kdf(root, "enc", 5, 2))

    def test_every_derived_key_differs(self):
        keys = rc.derive_keys(bytes(range(16)), 42, 0x0999)
        self.assertEqual(len(set(keys.values())), 4)


class TestTransforms(unittest.TestCase):
    """The shapes the transforms have, rather than their values."""

    ROOT = bytes(range(16))
    EPOCH = 0x00010000
    DEVNUM = 0x1234

    def keys(self):
        return rc.derive_keys(self.ROOT, self.EPOCH, self.DEVNUM)

    def test_conf_leaves_the_clear_bytes_alone(self):
        page = bytes([0x01, 0x07, 1, 2, 3, 4, 5, 0xAA])
        k_enc = self.keys()[rc.LABEL_ENC]
        ct = rc.conf_transform(k_enc, self.EPOCH, self.DEVNUM, 7, page, True)
        self.assertEqual(ct[0:2], page[0:2])   # page number and counter
        self.assertEqual(ct[7], page[7])       # X_AUTH's tag byte
        self.assertNotEqual(ct[2:7], page[2:7])

    def test_conf_round_trips(self):
        page = bytes([0x03, 0x40, 9, 8, 7, 6, 5, 0x00])
        k_enc = self.keys()[rc.LABEL_ENC]
        for auth in (False, True):
            ct = rc.conf_transform(k_enc, self.EPOCH, self.DEVNUM, 0x40, page,
                                   auth)
            back = rc.conf_transform(k_enc, self.EPOCH, self.DEVNUM, 0x40, ct,
                                     auth)
            self.assertEqual(back, page)

    def test_conf_alone_encrypts_byte_7(self):
        # TODO release-review 6: without X_AUTH the field area is 48 bits, so
        # byte [7] is payload and must be ciphertext. CTR covers six bytes.
        page = bytes([0x01, 0x07, 1, 2, 3, 4, 5, 0xAB])
        k_enc = self.keys()[rc.LABEL_ENC]
        ct = rc.conf_transform(k_enc, self.EPOCH, self.DEVNUM, 7, page, False)
        self.assertNotEqual(ct[7], page[7])
        self.assertEqual(ct[:7], rc.conf_transform(
            k_enc, self.EPOCH, self.DEVNUM, 7, page, True)[:7])

    def test_conf_vectors_shared_with_the_c_implementation(self):
        # The same hex is asserted in radiant/tests/src/test_sec.c
        # (test_conf_vectors_shared_with_python). Root 00..ff, epoch 7,
        # devnum 0x3A17, counter 0, plaintext 05 00 de ad be ef 42 55.
        root = bytes(range(0x00, 0x100, 0x11))
        k_enc = rc.derive_keys(root, 7, 0x3A17)[rc.LABEL_ENC]
        page = bytes.fromhex("0500deadbeef4255")
        self.assertEqual(
            rc.conf_transform(k_enc, 7, 0x3A17, 0, page, False).hex(),
            "0500c90023ae8879")
        self.assertEqual(
            rc.conf_transform(k_enc, 7, 0x3A17, 0, page, True).hex(),
            "0500c90023ae8855")

    def test_tag_length_is_eight_times_w_bits(self):
        k_auth = self.keys()[rc.LABEL_AUTH]
        for window in rc.LEGAL_W:
            with self.subTest(w=window):
                packets = [bytes([0x01, i, 0, 0, 0, 0, 0, 0])
                           for i in range(window)]
                tag = rc.spread_tag(k_auth, self.EPOCH, self.DEVNUM, 0, packets)
                self.assertEqual(len(tag), window)

    def test_w_of_one_is_refused(self):
        # W=1 is reserved for the command page (an inline 16-bit tag would
        # silently overlap a descriptor field at bit offsets 32..39).
        with self.assertRaises(ValueError):
            rc.spread_tag(bytes(16), 0, 0, 0, [bytes(8)])

    def test_page_number_is_inside_the_message(self):
        # D1: without byte [0], flipping the page number reinterprets the
        # same authenticated bits against a different schema.
        k_auth = self.keys()[rc.LABEL_AUTH]
        a = [bytes([0x01, 0, 1, 2, 3, 4, 5, 0]), bytes([0x01, 1, 1, 2, 3, 4, 5, 0])]
        b = [bytes([0x02, 0, 1, 2, 3, 4, 5, 0]), bytes([0x01, 1, 1, 2, 3, 4, 5, 0])]
        self.assertNotEqual(rc.spread_tag(k_auth, self.EPOCH, self.DEVNUM, 0, a),
                            rc.spread_tag(k_auth, self.EPOCH, self.DEVNUM, 0, b))

    def test_tag_byte_position_is_excluded_from_its_own_message(self):
        k_auth = self.keys()[rc.LABEL_AUTH]
        a = [bytes([0x01, 0, 1, 2, 3, 4, 5, 0x00]),
             bytes([0x01, 1, 1, 2, 3, 4, 5, 0x00])]
        b = [bytes([0x01, 0, 1, 2, 3, 4, 5, 0xFF]),
             bytes([0x01, 1, 1, 2, 3, 4, 5, 0xFF])]
        self.assertEqual(rc.spread_tag(k_auth, self.EPOCH, self.DEVNUM, 0, a),
                         rc.spread_tag(k_auth, self.EPOCH, self.DEVNUM, 0, b))


class TestDescriptorAuthTag(unittest.TestCase):
    """desc_auth_tag(), the descriptor authentication frame's MAC.

    The vector is the hidden-epoch set shared with tools/test_ant_pages.py
    and radiant/tests/src/test_profiles.c (frame 1 shows zero; the tag still
    binds epoch 0x0001E240)."""

    ROOT = bytes.fromhex("2b7e151628aed2a6abf7158809cf4f3c")
    BODIES = [bytes.fromhex(b) for b in (
        "1401ffff3940", "008000000000", "012818fe0100",
        "02271800010c", "034008000118", "04400800011c")]
    TAG = bytes.fromhex("9971a7acdfc7")

    def test_the_shared_vector(self):
        self.assertEqual(rc.desc_auth_tag(self.ROOT, 0x0001E240, 0xC61A,
                                          0x4D2E, 0x01, self.BODIES),
                         self.TAG)

    def test_every_input_is_bound(self):
        args = [self.ROOT, 0x0001E240, 0xC61A, 0x4D2E, 0x01, self.BODIES]
        for index, other in ((1, 0x0001E241), (2, 0xC61B), (3, 0x4D2F),
                             (4, 0x02), (5, self.BODIES[:-1])):
            with self.subTest(index=index):
                changed = list(args)
                changed[index] = other
                self.assertNotEqual(rc.desc_auth_tag(*changed), self.TAG)

    def test_a_body_is_six_bytes(self):
        with self.assertRaises(ValueError):
            rc.desc_auth_tag(self.ROOT, 1, 1, 1, 1, [bytes(8)])


class TestWindowArithmetic(unittest.TestCase):
    """D2: the window is derived from the counter, never from arrival order."""

    def test_window_start_and_tag_index(self):
        for window in rc.LEGAL_W:
            for counter in range(0, 300):
                start = rc.window_start(counter, window)
                self.assertEqual(start % window, 0)
                self.assertTrue(start <= counter < start + window)
                self.assertEqual(rc.tag_byte_index(counter, window),
                                 counter - start)

    def test_a_lost_packet_does_not_desynchronise_the_next_window(self):
        # Drop counter 5; counter 6 still lands where it belongs.
        window = 4
        self.assertEqual(rc.window_start(6, window), 4)
        self.assertEqual(rc.tag_byte_index(6, window), 2)

    def test_every_legal_w_divides_both_wrap_points(self):
        # Makes the scheme self-synchronising through a byte-counter wrap
        # and a 16-bit counter wrap alike; a future W of 3, 5 or 6 would
        # break resynchronisation silently.
        for window in rc.LEGAL_W:
            self.assertEqual(256 % window, 0)
            self.assertEqual(65536 % window, 0)


class TestCompatAttestation(unittest.TestCase):
    """docs/radiant-security-compat.md section 11.4 and ADR 0008, byte for byte.

    Every literal here also appears in
    radiant/tests/src/test_sec_compat.c; neither side computes the
    other's expected value, so agreeing is the assertion. There is no page
    or profile here - the subtype's separation of the two tiers is asserted
    by building the nonce inputs directly, since a test checking only a page
    byte would pass on an implementation that never put the subtype near
    the MAC.
    """

    K_AUTH = bytes(range(16))
    EPOCH = 0x11223344
    DEVNUM = 0xBEEF
    COUNTER = 0x0501

    #: Seven synthetic messages (N=8 means p_1..p_7), no profile meaning.
    #: Byte [0] differs from the rest of each so a skipped-byte-0
    #: implementation is caught.
    MSGS = [bytes([0x10 + i] + [i] * 7) for i in range(7)]

    def test_nonce_block_is_section_3_3_extended_at_position_9(self):
        got = rc.compat_nonce_block(self.EPOCH, self.DEVNUM, self.COUNTER,
                                    rc.COMPAT_SUBTYPE_TIER_I)
        self.assertEqual(got.hex(), "44332211efbe01050401000000000000")
        self.assertEqual(got[8], rc.COMPAT_DOM)
        self.assertEqual(got[9], rc.COMPAT_SUBTYPE_TIER_I)
        self.assertEqual(got[10:], bytes(6))

        got = rc.compat_nonce_block(self.EPOCH, self.DEVNUM, self.COUNTER,
                                    rc.COMPAT_SUBTYPE_TIER_II)
        self.assertEqual(got.hex(), "44332211efbe01050402000000000000")

    def test_the_compat_domain_byte_is_its_own(self):
        # Without it, a compat tag and a spread tag over the same (epoch,
        # devnum, counter) would be the same block.
        args = (self.EPOCH, self.DEVNUM, self.COUNTER)
        self.assertEqual(rc.COMPAT_DOM, 0x04)
        self.assertNotEqual(rc.compat_nonce_block(*args,
                                                  rc.COMPAT_SUBTYPE_TIER_I),
                            rc.nonce_block(*args, rc.DOM_SPREAD_MAC))

    def test_the_subtype_reaches_the_mac_and_not_only_the_page(self):
        # A subtype written only into a page byte is chosen by whoever sends
        # the page, so the two tiers' tags over one counter would be
        # interchangeable.
        args = (self.EPOCH, self.DEVNUM, self.COUNTER)
        one = rc.cmac(self.K_AUTH,
                      rc.compat_nonce_block(*args, rc.COMPAT_SUBTYPE_TIER_I))
        two = rc.cmac(self.K_AUTH,
                      rc.compat_nonce_block(*args, rc.COMPAT_SUBTYPE_TIER_II))
        self.assertEqual(one.hex(), "86a63d51149983aa9294ad0d7d007ad6")
        self.assertEqual(two.hex(), "18d0a91fa67558479b5e3415fe72854e")
        self.assertNotEqual(one, two)

        # The third subtype, unused elsewhere yet: pinned now so the value
        # cannot be spent twice before C8 exists.
        three = rc.compat_nonce_block(*args, rc.COMPAT_SUBTYPE_ANNOUNCE)
        self.assertEqual(three[9], 0x03)
        self.assertEqual(len({rc.COMPAT_SUBTYPE_TIER_I,
                              rc.COMPAT_SUBTYPE_TIER_II,
                              rc.COMPAT_SUBTYPE_ANNOUNCE}), 3)

    def test_an_illegal_subtype_is_refused(self):
        # The subtype is a nibble: it also has to fit in a page byte beside
        # something else.
        for sub in (0, 0x10, 0xFF, -1):
            with self.subTest(sub=sub), self.assertRaises(ValueError):
                rc.compat_nonce_block(self.EPOCH, self.DEVNUM, self.COUNTER,
                                      sub)

    def test_tier1_vector_shared_with_the_c_implementation(self):
        got = rc.compat_tier1_tag(self.K_AUTH, self.EPOCH, self.DEVNUM,
                                  self.COUNTER)
        self.assertEqual(got.hex(), "86a63d5114")
        # trunc40 takes the FIRST five bytes - the kind of detail two
        # implementations settle differently.
        self.assertEqual(
            got,
            rc.cmac(self.K_AUTH,
                    rc.compat_nonce_block(self.EPOCH, self.DEVNUM,
                                          self.COUNTER,
                                          rc.COMPAT_SUBTYPE_TIER_I))[:5])
        self.assertEqual(len(got) * 8, rc.COMPAT_TIER_I_TAG_BITS)
        self.assertEqual(rc.COMPAT_TIER_I_TAG_BITS, 40)

    def test_tier1_covers_the_counter_the_devnum_and_the_epoch(self):
        # Covers no payload, so these three are the whole of what it says.
        base = rc.compat_tier1_tag(self.K_AUTH, self.EPOCH, self.DEVNUM,
                                   self.COUNTER)
        for label, args in (
                ("counter", (self.EPOCH, self.DEVNUM, self.COUNTER + 1)),
                ("devnum", (self.EPOCH, self.DEVNUM ^ 1, self.COUNTER)),
                ("epoch", (self.EPOCH + 1, self.DEVNUM, self.COUNTER))):
            with self.subTest(field=label):
                self.assertNotEqual(base,
                                    rc.compat_tier1_tag(self.K_AUTH, *args))

    def test_tier1_is_key_bound(self):
        other = bytes.fromhex("ffeeddccbbaa99887766554433221100")
        self.assertNotEqual(
            rc.compat_tier1_tag(self.K_AUTH, self.EPOCH, self.DEVNUM,
                                self.COUNTER),
            rc.compat_tier1_tag(other, self.EPOCH, self.DEVNUM, self.COUNTER))

    def test_tier2_vectors_shared_with_the_c_implementation(self):
        self.assertEqual(
            rc.compat_tier2_tag(self.K_AUTH, self.EPOCH, self.DEVNUM,
                                self.COUNTER, self.MSGS).hex(),
            "b61aa9878f10")
        # A second window size: an implementation that hard-coded 8 would
        # pass everything above.
        self.assertEqual(
            rc.compat_tier2_tag(self.K_AUTH, self.EPOCH, self.DEVNUM, 0x0007,
                                self.MSGS[:3]).hex(),
            "dc941a16d23e")
        self.assertEqual(rc.COMPAT_TIER_II_TAG_BITS, 48)

    def test_tier2_index_past_65535_reaches_the_nonce(self):
        # The window index is 32 bits in the nonce, its high half at 10..11,
        # so 0x00010501 is not 0x0501 again. Pinned in test_sec_compat.c too.
        block = rc.compat_nonce_block(self.EPOCH, self.DEVNUM, 0x00010501,
                                      rc.COMPAT_SUBTYPE_TIER_II)
        self.assertEqual(block.hex(), "44332211efbe01050402010000000000")
        self.assertEqual(
            rc.compat_tier2_tag(self.K_AUTH, self.EPOCH, self.DEVNUM,
                                0x00010501, self.MSGS).hex(),
            "855394ad814f")

    def test_tier2_covers_every_byte_of_every_covered_message(self):
        flipped = list(self.MSGS)
        flipped[-1] = bytes([flipped[-1][0], flipped[-1][1] ^ 0x01]) \
            + flipped[-1][2:]
        self.assertEqual(
            rc.compat_tier2_tag(self.K_AUTH, self.EPOCH, self.DEVNUM,
                                self.COUNTER, flipped).hex(),
            "221f4a94dc76")

        # Byte [0] and byte [7] specifically. The spread tag excludes [7]
        # because that is where it rides; a compat tag rides on a page of
        # its own and covers all eight, since omitting [0] would let an
        # attacker flip the page number and reinterpret the same
        # authenticated bits against a different schema.
        base = rc.compat_tier2_tag(self.K_AUTH, self.EPOCH, self.DEVNUM,
                                   self.COUNTER, self.MSGS)
        for index in (0, 7):
            with self.subTest(byte=index):
                edited = list(self.MSGS)
                message = bytearray(edited[3])
                message[index] ^= 0x80
                edited[3] = bytes(message)
                self.assertNotEqual(
                    base,
                    rc.compat_tier2_tag(self.K_AUTH, self.EPOCH, self.DEVNUM,
                                        self.COUNTER, edited))

    def test_tier2_message_order_is_transmission_order(self):
        # A MAC over a set rather than a sequence would let an attacker
        # reorder a window's history and it would still verify.
        swapped = list(self.MSGS)
        swapped[0], swapped[-1] = swapped[-1], swapped[0]
        self.assertNotEqual(
            rc.compat_tier2_tag(self.K_AUTH, self.EPOCH, self.DEVNUM,
                                self.COUNTER, self.MSGS),
            rc.compat_tier2_tag(self.K_AUTH, self.EPOCH, self.DEVNUM,
                                self.COUNTER, swapped))

    def test_tier2_window_index_is_inside_the_tag(self):
        self.assertNotEqual(
            rc.compat_tier2_tag(self.K_AUTH, self.EPOCH, self.DEVNUM,
                                self.COUNTER, self.MSGS),
            rc.compat_tier2_tag(self.K_AUTH, self.EPOCH, self.DEVNUM,
                                self.COUNTER + 1, self.MSGS))

    def test_tier2_refuses_an_unenumerated_window(self):
        # N is simultaneously airtime cost, verification latency and DoS
        # amplification factor. `messages` is N-1 long, so these counts are
        # the illegal ones.
        for count in (0, 1, 2, 4, 5, 6, 8, 11, 23, 30, 32, 63):
            with self.subTest(messages=count), self.assertRaises(ValueError):
                rc.compat_tier2_tag(self.K_AUTH, self.EPOCH, self.DEVNUM,
                                    self.COUNTER, [bytes(8)] * count)

        # Every legal one is accepted, so the check above isn't just
        # refusing everything.
        for window in rc.COMPAT_WINDOW_SIZES:
            with self.subTest(n=window):
                tag = rc.compat_tier2_tag(self.K_AUTH, self.EPOCH, self.DEVNUM,
                                          self.COUNTER,
                                          [bytes(8)] * (window - 1))
                self.assertEqual(len(tag) * 8, rc.COMPAT_TIER_II_TAG_BITS)

    def test_tier2_refuses_a_message_that_is_not_eight_bytes(self):
        for bad in (b"", bytes(7), bytes(9)):
            with self.subTest(length=len(bad)), self.assertRaises(ValueError):
                rc.compat_tier2_tag(self.K_AUTH, self.EPOCH, self.DEVNUM,
                                    self.COUNTER, [bad] * 7)

    def test_the_enumerated_sets_are_what_adr_0008_pins(self):
        # scripts/check_profile_registry.py asserts the same values; stated
        # here too so a change fails a fast test, not just the registry check.
        self.assertEqual(rc.COMPAT_WINDOW_SIZES, (4, 8, 16, 32))
        self.assertEqual(rc.COMPAT_COUNTDOWN_LENGTHS, (16, 32, 64, 128))
        self.assertEqual(rc.COMPAT_DEFAULT_WINDOW, 8)
        self.assertIn(rc.COMPAT_DEFAULT_WINDOW, rc.COMPAT_WINDOW_SIZES)


class TestCompatLocator(unittest.TestCase):
    """docs/radiant-security-compat.md section 11.5, the derived locator.

    Every literal here also appears in
    radiant/tests/src/test_profile_private.c, under a channel keyed
    with the same root and provisioning device number, and neither side
    computes the other's expectation - a node and a keyholder deriving the
    private device number two different ways would not fail loudly, they'd
    simply never meet.

    K_ID is the "id" key of the root radiant/tests/src/test_profile_*.c
    pins, under that suite's NODE_DEVNUM. The class asserts the derivation as
    well as pinning the value, so a KDF change cannot quietly leave this file
    testing a key nothing uses.
    """

    ROOT = bytes(range(16))
    BASE_DEVNUM = 0x2C41
    K_ID = bytes.fromhex("985e1967bb36ff7436d9d2dc71b2cbca")

    #: The four candidates at the suites' epoch, in the order a searching
    #: keyholder tries them.
    EPOCH = 7
    CANDIDATES = (0xBB18, 0xB4B5, 0x8A57, 0x472C)

    #: The wildcard case, found rather than constructed: under this key, the
    #: unsuffixed derivation at epoch 1315 comes out 0x0000 (the ANT
    #: wildcard, illegal as a device number) - the one epoch in ~65000 where
    #: the exclusion rule does anything, so pinning it tests that rule
    #: against a real derivation rather than a mocked one.
    WILDCARD_EPOCH = 1315
    WILDCARD_FIRST = 0x50E2   # the suffix-0x00 derivation, promoted to first
    WILDCARD_SECOND = 0xDEAB  # the suffix-0x01 derivation

    def test_the_key_is_the_one_the_suites_use(self):
        self.assertEqual(rc.kdf(self.ROOT, rc.LABEL_ID, 0, self.BASE_DEVNUM),
                         self.K_ID)

    def test_the_candidates_are_pinned(self):
        for attempt, expected in enumerate(self.CANDIDATES):
            self.assertEqual(
                rc.compat_private_locator(self.K_ID, self.EPOCH, attempt),
                expected,
                f"candidate {attempt} moved")

    def test_the_message_is_priv_then_the_epoch(self):
        # Written out by hand: "trunc16(CMAC(K_id, "priv" || epoch))" has
        # three places to differ (label terminator, epoch byte order,
        # truncation), and a round trip through the module would agree
        # with itself in all three.
        message = b"priv" + (7).to_bytes(4, "little")
        self.assertEqual(rc.compat_private_locator(self.K_ID, 7, 0),
                         int.from_bytes(rc.cmac(self.K_ID, message)[:2],
                                        "little"))
        self.assertEqual(rc.compat_private_locator(self.K_ID, 7, 1),
                         int.from_bytes(
                             rc.cmac(self.K_ID, message + b"\x00")[:2],
                             "little"))

    def test_the_locator_is_read_in_tag_order(self):
        # A device number goes on the air low byte first, so reading the tag
        # little-endian means the two on-air bytes are the first two bytes
        # of the CMAC, in CMAC order - a capture is checkable without
        # reversing anything.
        message = b"priv" + (7).to_bytes(4, "little")
        tag = rc.cmac(self.K_ID, message)
        devnum = rc.compat_private_locator(self.K_ID, 7, 0)
        self.assertEqual(bytes([devnum & 0xFF, devnum >> 8]), tag[:2])

    def test_the_wildcard_is_excluded_and_the_suffix_takes_over(self):
        self.assertEqual(
            rc.compat_locator_derivation(self.K_ID, self.WILDCARD_EPOCH, 0),
            rc.COMPAT_LOCATOR_WILDCARD)
        # ...and the sequence a caller walks never shows it.
        self.assertEqual(
            rc.compat_private_locator(self.K_ID, self.WILDCARD_EPOCH, 0),
            self.WILDCARD_FIRST)
        self.assertEqual(
            rc.compat_private_locator(self.K_ID, self.WILDCARD_EPOCH, 1),
            self.WILDCARD_SECOND)
        self.assertEqual(
            rc.compat_locator_derivation(self.K_ID, self.WILDCARD_EPOCH, 1),
            self.WILDCARD_FIRST)

    def test_no_candidate_is_ever_the_wildcard(self):
        for epoch in range(0, 400):
            for attempt in range(rc.COMPAT_LOCATOR_TRIES):
                self.assertNotEqual(
                    rc.compat_private_locator(self.K_ID, epoch, attempt),
                    rc.COMPAT_LOCATOR_WILDCARD)

    def test_the_candidates_of_one_epoch_are_distinct(self):
        # Four CMACs of four different messages; a repeat would mean the
        # suffix never reached the block.
        got = {rc.compat_private_locator(self.K_ID, self.EPOCH, attempt)
               for attempt in range(rc.COMPAT_LOCATOR_TRIES)}
        self.assertEqual(len(got), rc.COMPAT_LOCATOR_TRIES)

    def test_the_locator_moves_with_the_epoch_and_with_the_key(self):
        # An observer without the key cannot predict it; a rebooted node is
        # somewhere else - both are the point of deriving it.
        self.assertNotEqual(rc.compat_private_locator(self.K_ID, 7),
                            rc.compat_private_locator(self.K_ID, 8))
        self.assertNotEqual(rc.compat_private_locator(self.K_ID, 7),
                            rc.compat_private_locator(b"\xa5" * 16, 7))

    def test_it_is_not_the_key_group_hint(self):
        # Both are CMACs under K_id over the epoch; only the "priv" prefix
        # keeps them apart. Without it, the beacon would broadcast the
        # private device number's bytes in every hint.
        hint = rc.compat_key_group_hint(self.K_ID, self.EPOCH)
        devnum = rc.compat_private_locator(self.K_ID, self.EPOCH, 0)
        self.assertNotEqual(bytes([devnum & 0xFF, devnum >> 8]), hint[:2])

    def test_the_walk_is_bounded(self):
        with self.assertRaises(ValueError):
            rc.compat_locator_derivation(self.K_ID, self.EPOCH,
                                         rc.COMPAT_LOCATOR_WALK)


class TestCompatCommand(unittest.TestCase):
    """The inbound command's tag - docs/radiant-security-compat.md section 11.6.

    Mirrored by radiant/tests/src/test_profile_private.c, which builds
    a command with these bytes, asserts the node accepts it, then mutates
    each byte in turn and asserts it does not.
    """

    ROOT = bytes(range(16))
    BASE_DEVNUM = 0x2C41
    EPOCH = 7
    DEVNUM = 0x2C41
    COUNTER = 0x0003
    COMMAND = bytes([0x70, 0x00, 0x01])

    def k_cmd(self) -> bytes:
        return rc.kdf(self.ROOT, rc.LABEL_CMD, self.EPOCH, self.BASE_DEVNUM)

    def test_the_tag_is_pinned(self):
        self.assertEqual(
            rc.compat_command_tag(self.k_cmd(), self.EPOCH, self.DEVNUM,
                                  self.COUNTER, self.COMMAND).hex(),
            "c3ff34889a")

    def test_it_is_forty_bits_under_k_cmd_and_subtype_four(self):
        self.assertEqual(rc.COMPAT_CMD_TAG_BITS, 40)
        self.assertEqual(rc.COMPAT_SUBTYPE_COMMAND, 0x04)
        block = rc.compat_nonce_block(self.EPOCH, self.DEVNUM, self.COUNTER,
                                      rc.COMPAT_SUBTYPE_COMMAND)
        self.assertEqual(block[9], 0x04)
        self.assertEqual(
            rc.compat_command_tag(self.k_cmd(), self.EPOCH, self.DEVNUM,
                                  self.COUNTER, self.COMMAND),
            rc.cmac(self.k_cmd(), block + self.COMMAND)[:5])

    def test_a_keyholder_who_can_verify_cannot_forge(self):
        # K_auth is held by every receiver; if it also signed commands, any
        # receiver could mute the sensor for every other one.
        k_auth = rc.kdf(self.ROOT, rc.LABEL_AUTH, self.EPOCH, self.BASE_DEVNUM)
        self.assertNotEqual(
            rc.compat_command_tag(k_auth, self.EPOCH, self.DEVNUM,
                                  self.COUNTER, self.COMMAND),
            rc.compat_command_tag(self.k_cmd(), self.EPOCH, self.DEVNUM,
                                  self.COUNTER, self.COMMAND))

    def test_a_replay_into_another_interval_fails(self):
        first = rc.compat_command_tag(self.k_cmd(), self.EPOCH, self.DEVNUM,
                                      self.COUNTER, self.COMMAND)
        later = rc.compat_command_tag(self.k_cmd(), self.EPOCH, self.DEVNUM,
                                      self.COUNTER + 1, self.COMMAND)
        self.assertNotEqual(first, later)

    def test_the_covered_length_is_fixed(self):
        with self.assertRaises(ValueError):
            rc.compat_command_tag(self.k_cmd(), self.EPOCH, self.DEVNUM,
                                  self.COUNTER, self.COMMAND + b"\x00")


class TestCounterReconstruction(unittest.TestCase):
    """D4 and D14: the counter comes from time, and a wrap moves the epoch."""

    def test_expected_index_at_four_hertz(self):
        # 8182 counts of 1/32768 s is the ANT+ 4 Hz period.
        period = 8182
        self.assertEqual(rc.expected_index(0, period), 0)
        one_second = 1000000
        self.assertAlmostEqual(rc.expected_index(10 * one_second, period), 40,
                               delta=1)

    def test_nearest_rollover_is_picked(self):
        # Byte 0x02 seen with an expected index of 0x00FF: the right answer
        # is 0x0102, not 0x0002.
        counter, delta = rc.resolve_counter(0x00FF, 0x02)
        self.assertEqual(counter, 0x0102)
        self.assertEqual(delta, 0)

    def test_a_wrap_reports_an_epoch_advance(self):
        counter, delta = rc.resolve_counter(0x10000, 0x00)
        self.assertEqual(counter, 0x0000)
        self.assertEqual(delta, 1)

    def test_mid_epoch_join_needs_no_arrival_history(self):
        # The normal case: a receiver that has heard nothing still resolves
        # the counter from the epoch phase alone.
        counter, _ = rc.resolve_counter(5000, 5000 & 0xFF)
        self.assertEqual(counter, 5000)

    def test_an_exact_128_period_tie_keeps_base_plus_low(self):
        # radiant_sec.c resolve_counter() starts from base + low and replaces
        # it only with a strictly nearer rollover, so a candidate exactly 128
        # periods away on either side loses to base + low (review 2026-11-17
        # item 3, LOW). Each case: (expected, byte, counter, epoch_delta).
        cases = (
            # Lower tie: 0x0090 and 0x0190 are both 0x80 from 0x0110.
            (0x0110, 0x90, 0x0190, 0),
            # Upper tie: 0x0110 and 0x0210 are both 0x80 from 0x0190.
            (0x0190, 0x10, 0x0110, 0),
            # Lower tie across the wrap: 0xFF90 and 0x10090 from 0x10010.
            # The C takes 0x10090 - one epoch advance, counter 0x0090.
            (0x10010, 0x90, 0x0090, 1),
        )
        for expected, low, counter, delta in cases:
            with self.subTest(expected=hex(expected), low=hex(low)):
                self.assertEqual(rc.resolve_counter(expected, low),
                                 (counter, delta))


class TestNodeIdentity(unittest.TestCase):
    """ADR 0009: what a node with no host derives from K_dev and a counter.

    Vectors radiant/tests/src/test_node_ident.c also asserts; the two
    implementations share no code, so agreement here is evidence rather than
    tautology.
    """

    K_DEV = bytes(range(16))
    TIER0_DEVNUM = 51235

    def test_tier0_device_number_is_derived_and_in_range(self):
        self.assertEqual(rc.node_tier0_devnum(self.K_DEV), self.TIER0_DEVNUM)
        # 0 is the ANT wildcard and must never come out.
        for byte in range(256):
            key = bytes([byte]) * 16
            devnum = rc.node_tier0_devnum(key)
            self.assertTrue(1 <= devnum <= 0xFFFF)

    def test_serial32_vectors(self):
        # radiant/tests/src/test_node_ident.c asserts the same two numbers.
        self.assertEqual(rc.node_serial32(self.K_DEV, self.TIER0_DEVNUM),
                         0x993BC823)
        self.assertEqual(rc.node_serial32(self.K_DEV, 1), 0x6B090001)
        # The lower half is the device number; the upper half is not the
        # devnum label's output.
        serial = rc.node_serial32(self.K_DEV, self.TIER0_DEVNUM)
        self.assertEqual(serial & 0xFFFF, self.TIER0_DEVNUM)
        id_hi = int.from_bytes(rc.kdf(self.K_DEV, rc.LABEL_ID, 0, 0)[:2],
                               "little")
        self.assertNotEqual(serial >> 16, id_hi)

    def test_pair_scalar_vectors(self):
        self.assertEqual(
            rc.node_pair_scalar(self.K_DEV, 1, self.TIER0_DEVNUM).hex(),
            "7f80f817776ac5264d9f45da009ce2fc"
            "8165d1dce83147783225e05edca6ef10")
        self.assertEqual(
            rc.node_pair_scalar(self.K_DEV, 2, self.TIER0_DEVNUM).hex(),
            "d4bd67bcfeb0441e4785983d30883619"
            "364122a1a942477b8f52a90eac9a0642")
        self.assertEqual(
            rc.node_pair_scalar(self.K_DEV, 7, self.TIER0_DEVNUM).hex(),
            "dc7b9e17f334145f4287aa805a4be02b"
            "49a819493dfa29f1f4085a66d1b5c438")

    def test_the_scalar_is_deterministic_in_the_counter(self):
        # The same counter is the same private key, which is why the
        # counter may never repeat.
        first = rc.node_pair_scalar(self.K_DEV, 4, 1)
        self.assertEqual(first, rc.node_pair_scalar(self.K_DEV, 4, 1))
        self.assertNotEqual(first, rc.node_pair_scalar(self.K_DEV, 5, 1))
        self.assertNotEqual(first, rc.node_pair_scalar(b"\xff" * 16, 4, 1))

    def test_the_two_halves_differ(self):
        # A 32-byte output from calling a 128-bit KDF twice with an
        # unchanged block would repeat the same 16 bytes.
        scalar = rc.node_pair_scalar(self.K_DEV, 3, 9)
        self.assertEqual(len(scalar), rc.NODE_PAIR_SCALAR_BYTES)
        self.assertNotEqual(scalar[:16], scalar[16:])

    def test_the_length_field_is_bound(self):
        # [L]_2 = 256 here vs. 128 in kdf_block(), so the first block of the
        # pairing derivation is NOT the 128-bit "pair" key - else a caller
        # reaching for the ordinary KDF would silently get half a scalar
        # that happened to match.
        self.assertNotEqual(
            rc.node_pair_scalar(self.K_DEV, 1, self.TIER0_DEVNUM)[:16],
            rc.kdf(self.K_DEV, rc.LABEL_PAIR, 1, self.TIER0_DEVNUM))

    def test_the_sp800_108_counter_is_rejected_out_of_range(self):
        with self.assertRaises(ValueError):
            rc.node_pair_block(0, 1, 1)
        with self.assertRaises(ValueError):
            rc.node_pair_block(3, 1, 1)



class TestPairCommitReveal(unittest.TestCase):
    """radiant_sec_pair.c's f4, g2 and root (docs/radiant-security.md 7.4).

    The keys are RFC 7748 section 6.1's Alice (A, initiator) and Bob (B,
    responder), whose scalars radiant/tests/src/test_sec_pair.c already uses,
    so the C test can reach these public keys through the real exchange. The
    commitment and fingerprint below appear there as literals: the C asserts
    values this independent implementation produced.
    """

    PKA = bytes.fromhex(
        "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a")
    PKB = bytes.fromhex(
        "de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f")
    SHARED = bytes.fromhex(
        "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742")
    NA = bytes(range(0x10, 0x20))
    NB = bytes(range(0xA0, 0xB0))

    # Shared with test_sec_pair.c (VEC_CB, VEC_FP, VEC_FP_UNCOMMITTED).
    CB = bytes.fromhex("87ec01f617e1f4d983c7fd3e6ad6859b")
    FP = 362706
    FP_UNCOMMITTED = 172078
    # Also in test_sec_pair.c (VEC_ROOT, VEC_ROOT_UNCOMMITTED): the C keys a
    # reference channel with each and proves the paired channel transforms a
    # page to the same bytes, which is a root-key cross-check without reading
    # the key back.
    ROOT = bytes.fromhex("9a6957177a6ad242f7c3c144a0bc9c08")
    ROOT_UNCOMMITTED = bytes.fromhex("9546beb5ead0029c8691d9453473888b")

    def test_the_commitment_vector(self):
        self.assertEqual(self.CB, rc.pair_f4(self.PKB, self.PKA, self.NB))

    def test_the_fingerprint_vector(self):
        self.assertEqual(self.FP,
                         rc.pair_g2(self.PKA, self.PKB, self.NA, self.NB))

    def test_the_root_vectors(self):
        self.assertEqual(self.ROOT, rc.pair_root(self.SHARED, self.PKA,
                                                 self.PKB, self.NA, self.NB))
        self.assertEqual((self.ROOT_UNCOMMITTED, self.FP_UNCOMMITTED),
                         rc.pair_uncommitted(self.SHARED, self.PKB, self.PKA))

    def test_the_two_modes_never_share_a_root(self):
        # Review 2026-11-13: with Na = Nb = 0 the committed mode used to equal
        # the uncommitted one. Zero nonces are now refused in committed mode
        # AND enrolment has its own label, so equal inputs still differ.
        lo, hi = sorted((self.PKA, self.PKB))
        zero = bytes(16)
        self.assertNotEqual(rc.pair_root(self.SHARED, lo, hi, zero, zero),
                            rc.pair_uncommitted(self.SHARED, lo, hi)[0])

    def test_either_nonce_changes_the_fingerprint(self):
        other = bytes(16)
        self.assertNotEqual(self.FP,
                            rc.pair_g2(self.PKA, self.PKB, other, self.NB))
        self.assertNotEqual(self.FP,
                            rc.pair_g2(self.PKA, self.PKB, self.NA, other))

    def test_the_roles_are_not_interchangeable(self):
        # The order is by role, not by value: the two ends must agree who is
        # A, which is the hosts' business, and getting it wrong shows as a
        # mismatch rather than as a silent agreement.
        self.assertNotEqual(self.FP,
                            rc.pair_g2(self.PKB, self.PKA, self.NA, self.NB))

    def test_the_commitment_binds_the_nonce_and_both_keys(self):
        self.assertNotEqual(self.CB, rc.pair_f4(self.PKB, self.PKA, self.NA))
        self.assertNotEqual(self.CB, rc.pair_f4(self.PKA, self.PKB, self.NB))

    def test_a_committed_attacker_cannot_steer_the_fingerprint(self):
        # The grinding attacker, modelled: it fixed Nm (and its key) when it
        # committed, and only then learns Na. Of every Nm it could have
        # committed to, about one in a million lands on a chosen target - and
        # it had to pick one before seeing Na. Here: for a fixed Na, how many
        # of 2000 pre-committed nonces hit a fixed six-digit target? Expected
        # 0.002; the assertion is the weak form, that the hit rate is nowhere
        # near the 1.0 an attacker choosing Nm after Na would have.
        target = rc.pair_g2(self.PKA, self.PKB, self.NA, self.NB)
        hits = sum(
            1 for i in range(2000)
            if rc.pair_g2(self.PKA, self.PKB, self.NA,
                          i.to_bytes(16, "little")) == target
            and i.to_bytes(16, "little") != self.NB)
        self.assertLessEqual(hits, 1)


class TestEnrolRootDelivery(unittest.TestCase):
    """Over-air enrolment's root wrap (radiant_sec.h, "the group root,
    delivered"; security review 2026-11-13, item 6). Same keys as
    TestPairCommitReveal. WRAPPED appears in test_sec_pair.c as VEC_WRAPPED:
    the C sensor, holding ROOT, must put exactly these 24 bytes on the air.
    """

    PKA = TestPairCommitReveal.PKA
    PKB = TestPairCommitReveal.PKB
    SHARED = TestPairCommitReveal.SHARED
    ROOT = bytes(range(16))
    WRAPPED = bytes.fromhex(
        "d143ed9537da9882caf0bdd2b690f3c06139175e49f3d3ff")

    def test_the_wrap_vector(self):
        self.assertEqual(self.WRAPPED, rc.pair_wrap_root(
            self.SHARED, self.PKA, self.PKB, self.ROOT))

    def test_both_ends_derive_the_same_wrap_keys(self):
        # Ordered by value, like the enrolment root: no roles to agree on.
        self.assertEqual(rc.pair_wrap_keys(self.SHARED, self.PKA, self.PKB),
                         rc.pair_wrap_keys(self.SHARED, self.PKB, self.PKA))

    def test_the_receiver_unwraps_the_sensor_root(self):
        self.assertEqual(self.ROOT, rc.pair_unwrap_root(
            self.SHARED, self.PKB, self.PKA, self.WRAPPED))

    def test_any_flipped_bit_is_refused(self):
        for i in range(rc.PAIR_WRAPPED_BYTES):
            bad = bytearray(self.WRAPPED)
            bad[i] ^= 0x01
            self.assertIsNone(rc.pair_unwrap_root(
                self.SHARED, self.PKA, self.PKB, bytes(bad)), i)

    def test_another_shared_secret_does_not_unwrap(self):
        # A man in the middle, or a second receiver, holds a different DH.
        other = bytes(31) + b"\x01"
        self.assertIsNone(rc.pair_unwrap_root(other, self.PKA, self.PKB,
                                              self.WRAPPED))

    def test_the_wrap_keys_are_not_the_enrolment_root(self):
        root, _ = rc.pair_uncommitted(self.SHARED, self.PKA, self.PKB)
        self.assertNotIn(root, rc.pair_wrap_keys(self.SHARED, self.PKA,
                                                 self.PKB))


if __name__ == "__main__":
    unittest.main()
