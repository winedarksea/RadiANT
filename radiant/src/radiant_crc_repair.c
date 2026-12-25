/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_crc_repair.c - single-bit CRC repair for tracked frames.
 *
 * Provenance: clean-room. See radiant_crc_repair.h for the argument and for the
 * tracked-windows-only rule that bounds the false-accept rate.
 *
 * This file includes no Zephyr header and no HAL entry point, on the same terms
 * as radiant_channel.c and radiant_frame.c. Its gate is
 *
 *   arm-zephyr-eabi-gcc -c -std=c11 -Wall -Wextra -Werror \
 *       -I radiant/include -fsyntax-only \
 *       radiant/src/radiant_crc_repair.c
 *
 * ---------------------------------------------------------------------------
 * The arithmetic
 * ---------------------------------------------------------------------------
 * A CRC is linear over GF(2). For a fixed length, CRC_I(d) = L(d) + c(I), where
 * L is linear and c depends only on the initial value. So for any error vector
 * e of the same length:
 *
 *     CRC_I(d ^ e) ^ CRC_I(d) = L(e) = CRC_0(e)
 *
 * The initial value cancels. That is why RADIANT_CRC_INIT appears nowhere below
 * and why the table is built with a zero seed: the syndrome of an error is a
 * property of the error alone.
 *
 * Received frame: data d ^ e_d, CRC field crc(d) ^ e_c. Compute the CRC over
 * what arrived and subtract what arrived:
 *
 *     syndrome = crc_rx ^ crc_computed
 *              = (crc(d) ^ e_c) ^ (crc(d) ^ CRC_0(e_d))
 *              = e_c ^ CRC_0(e_d)
 *
 * For a single bit in the data at position p that is CRC_0(unit vector at p);
 * for a single bit q in the CRC field it is 1 << q. Both go in one table,
 * because both are equally valid explanations of the same syndrome and the
 * caller has to be told which one it got.
 *
 * CRC_0 of a unit vector depends only on how many bytes FOLLOW the flipped bit,
 * because a zero-seeded register fed zeros stays zero. That is what lets one
 * table serve every body length: positions are counted from the END.
 */

#include <string.h>

#include <radiant/radiant_crc_repair.h>

/* One entry per correctable bit. Sorted is not worth it: 240 entries is a
 * few microseconds of scan time on the rare CRC failure, and a linear scan
 * needs no ordering invariant to go wrong - same argument radiant_frame.c
 * makes for its bitwise CRC. */
struct repair_entry {
	uint16_t syndrome;
	/* Bit index counted from the END of the CRC-covered data, so entry i
	 * describes byte (i / 8) from the end and bit (i % 8) within it. The
	 * CRC field's own bits sit above the data's, at CRC_BIT_BASE. */
	uint16_t position;
};

#define CRC_BITS      ((uint16_t)(RADIANT_FRAME_CRC_BYTES * 8u))
#define DATA_BITS     ((uint16_t)((uint16_t)RADIANT_FRAME_BODY_MAX * 8u))
#define CRC_BIT_BASE  DATA_BITS

static struct repair_entry repair_table[RADIANT_CRC_REPAIR_ENTRIES];
static bool repair_built;
static bool repair_usable;

/* CRC_0 of the unit vector `bit` bits from the end of the data. Built by
 * running the real radiant_crc16() over an error vector, not a shortcut, so
 * this cannot disagree with the CRC the rest of the stack computes; the
 * duplicate check below notices if a polynomial/bit-order change broke it. */
static uint16_t syndrome_of_data_bit(uint16_t bit)
{
	uint8_t vector[RADIANT_FRAME_BODY_MAX];
	uint16_t byte_from_end = (uint16_t)(bit / 8u);
	uint16_t bit_in_byte = (uint16_t)(bit % 8u);
	size_t len = (size_t)byte_from_end + 1u;

	memset(vector, 0, sizeof(vector));
	/* Bit 0 is the LSB of the last byte (the bit that arrives last).
	 * Nothing here reverses anything - the numbering just has to be
	 * consistent with itself and the flip below. */
	vector[0] = (uint8_t)(1u << bit_in_byte);

	return radiant_crc16(0u, vector, len);
}

bool radiant_crc_repair_init(void)
{
	size_t i;
	size_t j;

	if (repair_built) {
		return repair_usable;
	}

	for (i = 0u; i < DATA_BITS; i++) {
		repair_table[i].syndrome = syndrome_of_data_bit((uint16_t)i);
		repair_table[i].position = (uint16_t)i;
	}
	for (i = 0u; i < CRC_BITS; i++) {
		repair_table[DATA_BITS + i].syndrome = (uint16_t)(1u << i);
		repair_table[DATA_BITS + i].position =
			(uint16_t)(CRC_BIT_BASE + i);
	}

	/* No duplicates, and no zero: a duplicate would make "repair" a coin
	 * toss between two errors, and a zero syndrome means an error is
	 * invisible to the CRC (a broken polynomial). Neither can happen for
	 * CRC-16/CCITT over 136 bits, so this loop exists only to catch a
	 * future change to the polynomial or frame geometry. */
	repair_usable = true;
	for (i = 0u; i < RADIANT_CRC_REPAIR_ENTRIES && repair_usable; i++) {
		if (repair_table[i].syndrome == 0u) {
			repair_usable = false;
			break;
		}
		for (j = i + 1u; j < RADIANT_CRC_REPAIR_ENTRIES; j++) {
			if (repair_table[i].syndrome == repair_table[j].syndrome) {
				repair_usable = false;
				break;
			}
		}
	}

	repair_built = true;
	return repair_usable;
}

bool radiant_crc_repair_ready(void)
{
	return repair_built && repair_usable;
}

static int position_of(uint16_t syndrome, uint16_t *out)
{
	size_t i;

	for (i = 0u; i < RADIANT_CRC_REPAIR_ENTRIES; i++) {
		if (repair_table[i].syndrome == syndrome) {
			*out = repair_table[i].position;
			return 0;
		}
	}
	return -1;
}

int radiant_crc_repair(enum radiant_frame_cfg cfg, const uint8_t *addr,
		       uint8_t addr_len, uint8_t *body, uint8_t body_len,
		       uint32_t crc_rx)
{
	uint16_t computed;
	uint16_t syndrome;
	uint16_t position = 0u;
	uint16_t byte_from_end;
	uint16_t bit_in_byte;

	/* TRACKING ONLY, decided here and not by the caller: the false-accept
	 * rate (1 in 138 for three wrong bits) is tolerable after a full 5-byte address match but
	 * not against noise-triggered 3-byte matches - see the header. */
	if (cfg != RADIANT_FRAME_CFG_TRACKING) {
		return RADIANT_CRC_REPAIR_EINVAL;
	}
	if (addr == NULL || body == NULL || body_len == 0u ||
	    body_len > RADIANT_FRAME_BODY_MAX ||
	    addr_len > RADIANT_FRAME_ADDR_MAX) {
		return RADIANT_CRC_REPAIR_EINVAL;
	}
	if (!radiant_crc_repair_ready()) {
		return RADIANT_CRC_REPAIR_ESTATE;
	}

	/* The CRC covers the address and then the body, chained, exactly as
	 * radiant_frame.c computes it for transmission. */
	computed = radiant_crc16(RADIANT_CRC_INIT, addr, addr_len);
	computed = radiant_crc16(computed, body, body_len);

	syndrome = (uint16_t)((uint16_t)crc_rx ^ computed);
	if (syndrome == 0u) {
		/* Backend flagged a CRC failure but the software CRC agrees -
		 * a configuration fault (wrong polynomial/coverage), not an
		 * unrepairable frame; the two have different fixes. */
		return RADIANT_CRC_REPAIR_EAGREE;
	}

	if (position_of(syndrome, &position) != 0) {
		return RADIANT_CRC_REPAIR_ENONE;
	}

	if (position >= CRC_BIT_BASE) {
		/* The damage was in the CRC field. The body is already what was
		 * transmitted, so there is nothing to flip. */
		return RADIANT_CRC_REPAIR_IN_CRC;
	}

	byte_from_end = (uint16_t)(position / 8u);
	bit_in_byte = (uint16_t)(position % 8u);
	if (byte_from_end >= body_len) {
		/* The syndrome names a bit in the ADDRESS, which can't have
		 * happened (a flipped address bit wouldn't match the filter).
		 * A coincidence from a multi-bit error - "unrepairable" beats
		 * writing past the front of the buffer. */
		return RADIANT_CRC_REPAIR_ENONE;
	}

	body[body_len - 1u - byte_from_end] ^= (uint8_t)(1u << bit_in_byte);
	return RADIANT_CRC_REPAIR_BODY;
}

/* ---------------------------------------------------------------------------
 * The payload history (the rule is in the header)
 * ---------------------------------------------------------------------------
 */

#define PAGE_MASK 0x7Fu /* byte 0 without the bit some profiles toggle */
#define HELD_MAX  15u   /* a nibble */

/* Byte i as it is compared. */
static uint8_t hist_byte(const uint8_t *payload, unsigned int i)
{
	return (i == 0u) ? (uint8_t)(payload[0] & PAGE_MASK) : payload[i];
}

static uint32_t hist_held(const struct radiant_crc_repair_page *p, unsigned int i)
{
	return (p->held >> (4u * i)) & HELD_MAX;
}

/* The index of the channel's page `payload` is on, or RADIANT_CRC_REPAIR_PAGES.
 * Runs for every clean tracked frame, in the radio callback, so it does nothing
 * else. */
static unsigned int
hist_find(const struct radiant_crc_repair_history *h, uint8_t channel,
	  const uint8_t *payload)
{
	uint8_t      page = hist_byte(payload, 0u);
	unsigned int i;

	for (i = 0u; i < RADIANT_CRC_REPAIR_PAGES; i++) {
		if (h->page[i].owner == (uint8_t)(channel + 1u) &&
		    h->page[i].last[0] == page) {
			break;
		}
	}
	return i;
}

/* An entry for a new page: the channel's own least recently heard one if it has
 * its share, else a free one, else the table's least recently heard. */
static struct radiant_crc_repair_page *
hist_claim(struct radiant_crc_repair_history *h, uint8_t channel)
{
	unsigned int n_mine = 0u;
	unsigned int mine = 0u;
	unsigned int any = 0u;
	uint32_t     mine_age = 0u;
	uint32_t     any_age = 0u;
	unsigned int i;

	for (i = 0u; i < RADIANT_CRC_REPAIR_PAGES; i++) {
		/* + 1 so that every entry beats the 0 above; a free one is older
		 * than any. */
		uint32_t age = (h->page[i].owner == 0u)
				       ? UINT32_MAX
				       : (uint32_t)(uint16_t)(h->clock - h->page[i].heard) + 1u;

		if (age > any_age) {
			any = i;
			any_age = age;
		}
		if (h->page[i].owner == (uint8_t)(channel + 1u)) {
			n_mine++;
			if (age > mine_age) {
				mine = i;
				mine_age = age;
			}
		}
	}
	return &h->page[(n_mine >= RADIANT_CRC_REPAIR_CHAN_PAGES) ? mine : any];
}

void radiant_crc_repair_note(struct radiant_crc_repair_history *h, uint8_t channel,
			     const uint8_t *payload, uint8_t len)
{
	struct radiant_crc_repair_page *p;
	uint32_t     held = 0u;
	unsigned int i;

	if (h == NULL || payload == NULL || len != RADIANT_CRC_REPAIR_PAYLOAD_LEN) {
		return;
	}

	h->clock++;
	i = hist_find(h, channel, payload);
	if (i < RADIANT_CRC_REPAIR_PAGES) {
		p = &h->page[i];
	} else {
		p = hist_claim(h, channel);
		p->owner = (uint8_t)(channel + 1u);
		p->held = 0u; /* whatever was here counts for nothing */
	}
	for (i = 0u; i < RADIANT_CRC_REPAIR_PAYLOAD_LEN; i++) {
		uint8_t  b = hist_byte(payload, i);
		uint32_t k = hist_held(p, i);

		if (k == 0u || b != p->last[i]) {
			k = 1u;
		} else if (k < HELD_MAX) {
			k++;
		}
		p->last[i] = b;
		held |= k << (4u * i);
	}
	p->held = held;
	p->heard = h->clock;
}

bool radiant_crc_repair_agrees(const struct radiant_crc_repair_history *h,
			       uint8_t channel, const uint8_t *payload, uint8_t len)
{
	const struct radiant_crc_repair_page *p;
	unsigned int still = 0u; /* bytes that held their value, and still do */
	bool same = true;        /* the last clean payload of this page again */
	unsigned int i;

	if (h == NULL || payload == NULL || len != RADIANT_CRC_REPAIR_PAYLOAD_LEN) {
		return false;
	}
	i = hist_find(h, channel, payload);
	if (i >= RADIANT_CRC_REPAIR_PAGES) {
		return false;
	}
	p = &h->page[i];
	for (i = 0u; i < RADIANT_CRC_REPAIR_PAYLOAD_LEN; i++) {
		bool held = hist_held(p, i) >= RADIANT_CRC_REPAIR_STILL_FRAMES;

		if (hist_byte(payload, i) == p->last[i]) {
			still += held ? 1u : 0u;
		} else if (held) {
			return false;
		} else {
			same = false;
		}
	}
	return same || still >= RADIANT_CRC_REPAIR_STILL_BYTES;
}

void radiant_crc_repair_forget(struct radiant_crc_repair_history *h, uint8_t channel)
{
	unsigned int i;

	for (i = 0u; h != NULL && i < RADIANT_CRC_REPAIR_PAGES; i++) {
		if (h->page[i].owner == (uint8_t)(channel + 1u)) {
			h->page[i].owner = 0u;
		}
	}
}
