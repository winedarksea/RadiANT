/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rxb_core.h - rx_bench's logic with no hardware in it: the shuffled blocks,
 * the receive settings under test, and the one outcome of a window.
 * Tested on a PC by radiant/tests/phy62xx_rx_bench.
 */

#ifndef RXB_CORE_H_
#define RXB_CORE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* ── Shuffled blocks ────────────────────────────────────────────────────── */

/* A block of up to 32 entries, dealt in a new order each time round.
 * The generator (xorshift32) and the shuffle are ble1m_tx's
 * (archive/spikes/ble1m_tx), so b1m.py's schedule() predicts both. */
struct rxb_block {
	uint32_t rng;
	uint8_t  e[32];
	uint8_t  n;
	uint8_t  at;
};

static inline uint8_t rxb_block_next(struct rxb_block *b)
{
	uint8_t c;

	if (b->n == 0u) {
		return 0u;
	}
	if (b->at == 0u) {
		for (uint8_t i = (uint8_t)(b->n - 1u); i > 0u; i--) {
			uint8_t j;
			uint8_t t;

			b->rng ^= b->rng << 13;
			b->rng ^= b->rng >> 17;
			b->rng ^= b->rng << 5;
			j = (uint8_t)(b->rng % (i + 1u));
			t = b->e[i];
			b->e[i] = b->e[j];
			b->e[j] = t;
		}
	}
	c = b->e[b->at];
	b->at = (uint8_t)((b->at + 1u) % b->n);
	return c;
}

/* Deal these entries from the start: the same order for the same entries and
 * seed, whatever was dealt before (each deal shuffles the last one's order). */
static inline void rxb_block_start(struct rxb_block *b, const uint8_t *e, uint8_t n,
				   uint32_t seed)
{
	memset(b, 0, sizeof(*b));
	memcpy(b->e, e, n);
	b->n = n;
	b->rng = seed;
}

/* ── Numbered frames (ble1m_tx's page) ──────────────────────────────────── */

#define RXB_COND_VALID 0x80u
#define RXB_COND_BLE   0x08u /* labelled Ble_1Mbit, the modulation this chip has */
#define RXB_COND_POWER 0x07u

/* ble1m_tx's block for a power mask: every enabled power, labelled Ble_1Mbit;
 * with null_run, under both labels. */
static inline void rxb_block_powers(struct rxb_block *b, uint32_t seed, uint8_t mask,
				    uint8_t n_powers, bool null_run)
{
	memset(b, 0, sizeof(*b));
	b->rng = seed;
	for (uint8_t m = null_run ? 0u : 1u; m < 2u; m++) {
		for (uint8_t i = 0u; i < n_powers; i++) {
			if ((mask & (1u << i)) != 0u) {
				b->e[b->n++] = (uint8_t)(RXB_COND_VALID |
							 (m != 0u ? RXB_COND_BLE : 0u) | i);
			}
		}
	}
}

/* The condition a transmit body (trans type, control, d0..d7) carries, 0 if
 * it carries none. */
static inline uint8_t rxb_cond_of(const uint8_t *body, uint8_t len)
{
	if (len != 10u || body[2] != 0u || (body[5] & RXB_COND_VALID) == 0u) {
		return 0u;
	}
	return body[5];
}

/* ── Receive settings ───────────────────────────────────────────────────── */

/* The registers a console may touch, and which of their bits: receive only,
 * each described by a public source (rx_settings.py has the list). No supply
 * or bias bits: a wrong one could stress the part. */
struct rxb_reg {
	uint32_t addr;
	uint32_t bits;
};

static const struct rxb_reg rxb_regs[] = {
	{0x40030000u, 0xFF000000u}, /* sync threshold */
	{0x40030004u, 0x00007F00u}, /* set to 60 with the "diff demod" */
	{0x40030008u, 0x00000100u}, /* demodulator: 0 = "diff demod" */
	{0x40030050u, 0xFFFFFFFFu}, /* AGC control */
	{0x40030078u, 0xFFC00000u}, /* channel filter */
	{0x400300B4u, 0x00FF0000u}, /* receive frequency offset, 4 kHz a step */
	{0x400300E0u, 0x00000180u}, /* PGA bandwidth */
};
#define RXB_N_REGS (sizeof(rxb_regs) / sizeof(rxb_regs[0]))

#define RXB_N_CFG 11u /* 0 = as the backend leaves it, 1..10 under test */

/* Setting c changes mask[c][r] of register r to val[c][r]. */
struct rxb_settings {
	uint32_t base[RXB_N_REGS]; /* what the backend left there */
	uint32_t used[RXB_N_REGS]; /* bits any setting changes */
	uint32_t mask[RXB_N_CFG][RXB_N_REGS];
	uint32_t val[RXB_N_CFG][RXB_N_REGS];
};

/* 0, or -1 for a register or bits not in the list, or a setting out of range. */
static inline int rxb_setting_add(struct rxb_settings *s, uint32_t cfg, uint32_t addr,
				  uint32_t mask, uint32_t val)
{
	if (cfg == 0u || cfg >= RXB_N_CFG || mask == 0u || (val & ~mask) != 0u) {
		return -1;
	}
	for (size_t r = 0u; r < RXB_N_REGS; r++) {
		if (rxb_regs[r].addr == addr) {
			if ((mask & ~rxb_regs[r].bits) != 0u) {
				return -1;
			}
			s->val[cfg][r] = (s->val[cfg][r] & ~mask) | val;
			s->mask[cfg][r] |= mask;
			s->used[r] |= mask;
			return 0;
		}
	}
	return -1;
}

/* Forget setting cfg. */
static inline void rxb_setting_drop(struct rxb_settings *s, uint32_t cfg)
{
	for (size_t r = 0u; r < RXB_N_REGS; r++) {
		s->mask[cfg][r] = 0u;
		s->val[cfg][r] = 0u;
		s->used[r] = 0u;
		for (uint32_t c = 1u; c < RXB_N_CFG; c++) {
			s->used[r] |= s->mask[c][r];
		}
	}
}

/* Register r's `used` bits under setting cfg; the rest of the register is
 * never the bench's to change. */
static inline uint32_t rxb_setting_bits(const struct rxb_settings *s, uint32_t cfg, size_t r)
{
	uint32_t m = s->mask[cfg][r];

	return ((s->base[r] & ~m) | (s->val[cfg][r] & m)) & s->used[r];
}

/* ── One window, one outcome ────────────────────────────────────────────── */

/* Ordered: a window with several frames keeps the highest. */
enum rxb_outcome {
	RXB_ABORTED,     /* N: the window was cut short; not a slot */
	RXB_UNHEARD,     /* U: no frame */
	RXB_OUTSIDE,     /* W: a frame, but not at this window's time */
	RXB_OTHER,       /* A: the fifth address byte differs */
	RXB_FAILED,      /* X: CRC failed, not one bit */
	RXB_REFUTED,     /* T: repaired, then control byte or type refused it */
	RXB_IMPLAUSIBLE, /* P: repaired, then the payload check refused it */
	RXB_REPAIRED,    /* R: repaired and delivered */
	RXB_CLEAN,       /* C */
	RXB_N_OUTCOMES
};

static inline char rxb_letter(enum rxb_outcome o)
{
	return "NUWAXTPRC"[(unsigned int)o < (unsigned int)RXB_N_OUTCOMES ? o : 0];
}

/* The stack's repair counters. */
struct rxb_repair {
	uint32_t repaired;
	uint32_t refuted;
	uint32_t implausible;
};

/* What the stack made of a failed frame: its counters before and after. */
static inline enum rxb_outcome rxb_verdict(const struct rxb_repair *a,
					   const struct rxb_repair *b)
{
	if (b->repaired != a->repaired) {
		return RXB_REPAIRED;
	}
	if (b->implausible != a->implausible) {
		return RXB_IMPLAUSIBLE;
	}
	if (b->refuted != a->refuted) {
		return RXB_REFUTED;
	}
	return RXB_FAILED;
}

#endif /* RXB_CORE_H_ */
