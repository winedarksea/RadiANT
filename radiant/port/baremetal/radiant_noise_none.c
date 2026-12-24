/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_noise.h without the record, for an image that has nowhere to log it
 * (radiant_baremetal_add(... NO_NOISE_LOG)). radiant_noise.c is a diagnostic:
 * nothing in the core reads it back, it only ends in a log line. Without it
 * a bare-metal light is about 1 KB of SRAM smaller.
 */

#include <radiant/radiant_noise.h>

void radiant_noise_reset(void)
{
}

void radiant_noise_note(uint8_t rf_index, int8_t dbm)
{
	(void)rf_index;
	(void)dbm;
}

bool radiant_noise_get(uint8_t slot, struct radiant_noise_report *out)
{
	(void)slot;
	(void)out;
	return false;
}

void radiant_noise_clear(uint8_t slot)
{
	(void)slot;
}

uint32_t radiant_noise_unslotted(void)
{
	return 0u;
}
