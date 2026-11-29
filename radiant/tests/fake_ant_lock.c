/* SPDX-License-Identifier: Apache-2.0 */
/*
 * fake_ant_lock.c - radiant_ant_provenance_locked() for the unit-test image,
 * which links no radiant_ant.c (CONFIG_RADIANT_ANT_API is off here).
 *
 * Provenance: include/radiant/radiant_ant.h (the wrapper's contract). The
 * real wrapper takes api_lock; this one takes a mutex of its own and counts
 * every take, so a suite can assert "zero lock takes" (the provenance goal
 * gate's compiled-in-with-no-verifier check) and "this ran under the lock".
 */

#include <zephyr/kernel.h>

#include <radiant/radiant_ant.h>

static K_MUTEX_DEFINE(fake_api_lock);

uint32_t fake_ant_lock_takes;

/* Set by a suite to play "a channel is open". */
bool fake_ant_radio_open;

bool radiant_ant_provenance_radio_quiet(void)
{
	return !fake_ant_radio_open;
}

bool fake_ant_lock_held(void)
{
	return fake_api_lock.lock_count > 0u && fake_api_lock.owner == k_current_get();
}

radiant_ant_err_t radiant_ant_provenance_locked(void (*fn)(void *arg), void *arg)
{
	if (fn == NULL || k_is_in_isr()) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE;
	}
	fake_ant_lock_takes++;
	k_mutex_lock(&fake_api_lock, K_FOREVER);
	fn(arg);
	k_mutex_unlock(&fake_api_lock);
	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}
