/* SPDX-License-Identifier: Apache-2.0 */
/* ble_rand.c - see ble_rand.h. Section numbers: NIST SP 800-90B. */

#include <string.h>

#include "ble_rand.h"

/* For half a bit in a sample and a false alarm in 2^30 tests. The same sample this
 * often in a row (4.4.1), or this many like the first one in a window (4.4.2). */
#define RUN_MAX 61u
#define SAME_MAX 422u
#define WINDOW 512u
_Static_assert(BLE_RAND_MORE % WINDOW == 0u && BLE_RAND_START % WINDOW == 0u, "whole windows");
_Static_assert(BLE_RAND_MORE % BLE_RAND_CHUNK == 0u, "whole chunks");

static uint8_t state[16];
static enum { NOT_YET, READY, BROKEN } is;

bool ble_rand_ok(void)
{
	return is == READY;
}

static bool healthy(struct ble_rand_in *in, uint8_t v)
{
	in->run = in->n != 0u && v == in->last ? in->run + 1u : 1u;
	in->last = v;
	if (in->n % WINDOW == 0u) {
		in->first = v;
		in->same = 0u;
	}
	in->same += v == in->first;
	in->n++;
	return in->run < RUN_MAX && in->same < SAME_MAX;
}

static void broken(void)
{
	is = BROKEN;
	memset(state, 0, sizeof(state));
}

void ble_rand_open(struct ble_rand_in *in)
{
	memset(in, 0, sizeof(*in));
	/* Keyed by the old state, so that new noise can only add to it. */
	ble_cmac_begin(&in->mac, state);
}

bool ble_rand_more(struct ble_rand_in *in)
{
	uint8_t v[BLE_RAND_CHUNK];
	bool ok = is != BROKEN && ble_chip_noise(v, sizeof(v));

	for (uint8_t i = 0u; i < sizeof(v) && ok; i++) {
		ok = healthy(in, v[i]);
	}
	if (!ok) {
		broken();
		return true;
	}
	ble_cmac_add(&in->mac, v, sizeof(v));
	if (in->n < (is == READY ? BLE_RAND_MORE : BLE_RAND_START)) {
		return false;
	}
	ble_cmac_end(&in->mac);
	memcpy(state, in->mac.x, sizeof(state));
	is = READY;
	return true;
}

bool ble_rand_begin(void)
{
	struct ble_rand_in in;

	is = NOT_YET;
	ble_rand_open(&in);
	while (!ble_rand_more(&in)) {
	}
	return is == READY;
}

bool ble_rand(uint8_t *out, uint8_t blocks)
{
	uint8_t next[16] = {0};

	memset(out, 0, 16u * blocks);
	if (is != READY) {
		return false;
	}
	/* Block 0 is the next state, the others are given away. */
	for (uint8_t i = 1u; i <= blocks; i++) {
		out[0] = i;
		ble_aes(state, out);
		out += 16;
	}
	ble_aes(state, next);
	memcpy(state, next, sizeof(state));
	return true;
}
