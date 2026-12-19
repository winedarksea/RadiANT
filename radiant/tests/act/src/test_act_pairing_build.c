/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The RADIANT_SEC split (owner ruling 2026-12-19): a pairing build
 * (RADIANT_ACT_PAIRING) takes the primitives alone - RADIANT_SEC_CRYPTO and
 * RADIANT_SEC_X25519 - and not RADIANT_SEC. This suite is built that way
 * (CMakeLists.txt) and checks that the pairing did not compile out with it:
 * the exchange runs (RFC 7748 section 6.1's keys), both sides derive the
 * same K_slot, and the controller's pairer is linked.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_auth.h>
#include <radiant/radiant_act_controller.h>
#include <radiant/radiant_sec.h>

#if !defined(CONFIG_RADIANT_ACT_PAIRING) || !defined(CONFIG_RADIANT_SEC_X25519)
#error "radiant/tests/act is the pairing build: ACT_PAIRING and SEC_X25519"
#endif

#if defined(CONFIG_RADIANT_SEC) || defined(CONFIG_RADIANT_SEC_PAIRING_X25519)
#error "radiant/tests/act is the pairing build without RADIANT_SEC"
#endif

/* RFC 7748 section 6.1. */
static const uint8_t ALICE[32] = {
	0x77, 0x07, 0x6d, 0x0a, 0x73, 0x18, 0xa5, 0x7d,
	0x3c, 0x16, 0xc1, 0x72, 0x51, 0xb2, 0x66, 0x45,
	0xdf, 0x4c, 0x2f, 0x87, 0xeb, 0xc0, 0x99, 0x2a,
	0xb1, 0x77, 0xfb, 0xa5, 0x1d, 0xb9, 0x2c, 0x2a,
};
static const uint8_t ALICE_PUB[32] = {
	0x85, 0x20, 0xf0, 0x09, 0x89, 0x30, 0xa7, 0x54,
	0x74, 0x8b, 0x7d, 0xdc, 0xb4, 0x3e, 0xf7, 0x5a,
	0x0d, 0xbf, 0x3a, 0x0d, 0x26, 0x38, 0x1a, 0xf4,
	0xeb, 0xa4, 0xa9, 0x8e, 0xaa, 0x9b, 0x4e, 0x6a,
};
static const uint8_t BOB[32] = {
	0x5d, 0xab, 0x08, 0x7e, 0x62, 0x4a, 0x8a, 0x4b,
	0x79, 0xe1, 0x7f, 0x8b, 0x83, 0x80, 0x0e, 0xe6,
	0x6f, 0x3b, 0xb1, 0x29, 0x26, 0x18, 0xb6, 0xfd,
	0x1c, 0x2f, 0x8b, 0x27, 0xff, 0x88, 0xe0, 0xeb,
};
static const uint8_t BOB_PUB[32] = {
	0xde, 0x9e, 0xdb, 0x7d, 0x7b, 0x7d, 0xc1, 0xb4,
	0xd3, 0x5b, 0x61, 0xc2, 0xec, 0xe4, 0x35, 0x37,
	0x3f, 0x83, 0x43, 0xc8, 0x5b, 0x78, 0x67, 0x4d,
	0xad, 0xfc, 0x7e, 0x14, 0x6f, 0x88, 0x2b, 0x4f,
};

ZTEST(act_pairing_build, test_public_keys)
{
	uint8_t pub[32];

	zassert_ok(radiant_act_public_key(ALICE, pub));
	zassert_mem_equal(pub, ALICE_PUB, sizeof(pub));
	zassert_ok(radiant_act_public_key(BOB, pub));
	zassert_mem_equal(pub, BOB_PUB, sizeof(pub));
}

ZTEST(act_pairing_build, test_both_sides_derive_one_k_slot)
{
	uint8_t a[16];
	uint8_t b[16];
	uint8_t zero[32] = { 0 };

	zassert_ok(radiant_act_k_slot_exchange(ALICE, NULL, BOB_PUB, a));
	zassert_ok(radiant_act_k_slot_exchange(BOB, BOB_PUB, ALICE_PUB, b));
	zassert_mem_equal(a, b, sizeof(a));
	/* 28.1.6: a small-order key (all zero) is refused */
	zassert_equal(radiant_act_k_slot_exchange(ALICE, NULL, zero, a), -EINVAL);
}

ZTEST(act_pairing_build, test_primitive_reported_and_pairer_linked)
{
	zassert_true(radiant_sec_caps()->has_x25519, "the primitive is built");
	/* referenced, so a pairer compiled out is a link failure here */
	zassert_not_null((void *)radiant_act_pairer_init);
	zassert_not_null((void *)radiant_act_pairer_hear);
	zassert_not_null((void *)radiant_act_pairer_tick);
}

ZTEST_SUITE(act_pairing_build, NULL, NULL, NULL, NULL, NULL);
