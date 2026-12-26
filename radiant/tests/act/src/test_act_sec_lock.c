/* SPDX-License-Identifier: Apache-2.0 */
/*
 * CONFIG_RADIANT_ACT_SEC_LOCK (scenario radiant.act.sec_lock): the image that also has
 * channel security. Another thread may use the shared AES key schedule whenever this
 * code is outside the lock: here it does so before and after every call, under all the
 * suite's vectors and flows.
 */
#include <zephyr/ztest.h>

#include <radiant/radiant_act_auth.h>
#include <radiant/radiant_sec.h>

static struct radiant_sec_key other;
static int depth, deepest, locks;

static void other_thread(void)
{
	static const uint8_t raw[16] = { 0xA5u };
	uint8_t block[16] = { 0u };

	if (other.serial == 0u) {
		(void)radiant_sec_key_import(&other, raw, 128);
	}
	(void)radiant_sec_aes_ecb(&other, block, block);
}

void radiant_act_port_sec_lock(void)
{
	if (depth == 0) {
		other_thread();
	}
	locks++;
	depth++;
	deepest = MAX(deepest, depth);
}

void radiant_act_port_sec_unlock(void)
{
	depth--;
	if (depth == 0) {
		other_thread();
	}
}

ZTEST(act_sec_lock, test_each_call_takes_the_lock)
{
	struct radiant_act_peer peer = { .device_type = 0x67u, .devnum = 7u, .session_id = 9u };
	struct radiant_sec_key k;
	uint8_t k_slot[16] = { 1u };
	uint8_t frame[8] = { 35u };
	int was = locks;

	zassert_ok(radiant_act_k_sess(k_slot, 9u, 7u, &k));
	zassert_equal(locks, was + 3, "import, kdf, destroy: %d", locks - was);
	was = locks;
	zassert_ok(radiant_act_ri_seal(&k, &peer, 0u, frame));
	zassert_equal(locks, was + 4, "init, two updates, final: %d", locks - was);
	zassert_true(radiant_act_ri_verify(&k, &peer, 0u, frame));
	zassert_equal(depth, 0);
	zassert_equal(deepest, 1, "the last lock taken: nothing calls back inside it");
}

ZTEST_SUITE(act_sec_lock, NULL, NULL, NULL, NULL, NULL);
