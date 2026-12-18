/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The fast-beacon timing offset: see radiant_fast_offset.h.
 *
 * The mix is the 32-bit finaliser of MurmurHash3 (public domain), applied to
 * one word holding the 20-bit device number and the slot. It is a bijection on
 * 32 bits, so two different (device, slot) words never mix to the same value;
 * the reduction to 0..1000 is where two patterns can meet, slot by slot.
 */
#include <radiant/radiant_fast_offset.h>

static uint32_t mix32(uint32_t x)
{
	x ^= x >> 16;
	x *= 0x85EBCA6Bu;
	x ^= x >> 13;
	x *= 0xC2B2AE35u;
	x ^= x >> 16;
	return x;
}

uint32_t radiant_fast_offset_us(uint16_t devnum, uint8_t tt, uint8_t slot)
{
	uint32_t word;

	if (slot == 0u || slot >= RADIANT_FAST_OFFSET_SLOTS) {
		return 0u;
	}
	/* Bits 0-15 the device number, 16-19 the transmission type's upper
	 * nibble (the extended device number), 24-28 the slot. The low nibble
	 * of the transmission type says what the channel carries, not who it
	 * is, so it stays out. */
	word = (uint32_t)devnum | ((uint32_t)(tt >> 4) << 16) | ((uint32_t)slot << 24);
	return mix32(word) % (RADIANT_FAST_OFFSET_MAX_US + 1u);
}
