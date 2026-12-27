/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Arbitrary input into an Equipment Component of any kind: what a stranger can
 * send (a forged or random frame of any length), and what a paired controller
 * can (any body under a good tag, page 35 inputs, Control Point writes). The
 * kinds' suites call act_rx_sweep() on a component they have started.
 */
#ifndef ACT_RX_SWEEP_H_
#define ACT_RX_SWEEP_H_

#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_auth.h>
#include <radiant/radiant_act_core.h>
#include <radiant/radiant_profile_actuator.h>

#include "rx_sweep.h"

/* What must hold after any input. */
static inline void act_rx_check(const struct radiant_act_core *c)
{
	zassert_true(c->motion == RADIANT_ACT_NO_PROC || c->motion < RADIANT_ACT_PROCS);
	zassert_true(c->last_proc == RADIANT_ACT_NO_PROC || c->last_proc < RADIANT_ACT_PROCS);
	zassert_true(c->nfaults <= RADIANT_ACT_FAULTS_MAX);
	zassert_true(c->ring_n <= RADIANT_ACT_EVENT_RING);
	zassert_true(c->mode <= RADIANT_ACT_MODE_STORAGE, "mode %u", c->mode);
	zassert_true(c->tagged_q.n <= RADIANT_ACT_TAGGED_Q);
	zassert_true(c->public_q.n <= RADIANT_ACT_PUBLIC_Q);
	zassert_true(c->status_q.n <= RADIANT_ACT_REPEAT_Q);
	zassert_true(c->event_q.n <= RADIANT_ACT_REPEAT_Q);
	zassert_true(c->cadence_q.n <= RADIANT_ACT_CADENCE_Q);
	for (uint8_t i = 0u; i < RADIANT_ACT_SLOTS; i++) {
		zassert_true(c->slots[i].nresults <= RADIANT_ACT_RESULTS_KEPT);
		zassert_true(c->slots[i].newest_n <= RADIANT_ACT_CONTROLS);
	}
}

/* A body: three in four an opcode the component takes. */
static inline uint8_t act_rx_body(const struct radiant_act_core *c, uint32_t *seed, uint8_t *b,
				  uint8_t max)
{
	uint8_t len = (uint8_t)(1u + sweep_rnd(seed) % max);

	sweep_bytes(seed, b, len);
	b[0] = (uint8_t)sweep_rnd(seed);
	if ((sweep_rnd(seed) & 3u) != 0u) {
		do {
			b[0] = (uint8_t)(sweep_rnd(seed) % 0x30u);
		} while (!radiant_act_takes(c, b[0]));
	}
	return len;
}

/* The slots of the sweep: a rider, a head unit, a configuration app and, with
 * a window open, a Bluetooth bond. A command may have removed any of them. */
static inline void act_rx_pair(struct radiant_act_core *c, int64_t now, int radiant[3], int *ble)
{
	static const uint8_t roles[3] = { RADIANT_ACT_ROLE_RIDER, RADIANT_ACT_ROLE_HEAD_UNIT,
					  RADIANT_ACT_ROLE_CONFIG_APP };
	static const uint8_t addr[6] = { 1, 2, 3, 4, 5, 0xC0 };

	(void)radiant_act_forget_all(c, now, true);
	for (uint8_t i = 0u; i < 3u; i++) {
		uint8_t k[16] = { 0x5Eu, i };

		radiant[i] = radiant_act_pair_radiant(c, now, k, RADIANT_ACT_ROUTE_APP, roles[i],
						      false);
	}
	radiant_act_confirm_stationary(c, now);
	*ble = -1;
	if (radiant_act_open_window(c, now, RADIANT_ACT_WINDOW_REMOTE, RADIANT_ACT_LOCAL) == 0) {
		*ble = radiant_act_ble_pair(c, now, addr);
	}
	c->locked = false;
}

/*
 * `rounds` inputs of every sort to `core`, whose clock is `now`; `after` (may
 * be NULL) runs after each, to drain what the binding queued.
 */
static void act_rx_sweep(struct radiant_act_core *core, int64_t *now, uint32_t rounds,
			 void (*after)(void))
{
	static uint8_t burst[RADIANT_ACT_BURST_BYTES];
	static uint8_t page[8];
	static uint8_t cp[20];
	uint32_t seed = 0xAC7u + core->cfg.kind;
	uint32_t counter = 1u;
	unsigned int run = 0u;
	unsigned int run_ble = 0u;
	int slots[3];
	int ble;

	/* Whichever radio the kind ships with, both are swept. */
	core->cfg.has_radiant = true;
	core->cfg.has_ble = true;
	act_rx_pair(core, *now, slots, &ble);

	for (uint32_t i = 0u; i < rounds; i++) {
		const struct radiant_act_slot *s;
		struct radiant_act_peer peer;
		struct radiant_act_proc *p;
		struct radiant_act_tx tx;
		uint32_t r = sweep_rnd(&seed);
		uint8_t body[8];
		uint8_t len;
		uint8_t res;
		int slot;

		*now += (r & 0x3FFu) == 0u ? 60000 : (int64_t)((r >> 10) % 120u);
		radiant_act_advance(core, *now);
		if (i % 256u == 255u) {
			act_rx_pair(core, *now, slots, &ble);
			counter = 1u;
		}
		if ((i & 15u) == 0u) {
			radiant_act_set_sensor(core, *now, (int8_t)(sweep_rnd(&seed) % 3u) - 1);
			core->locked = false;
		}

		/* A stranger: any bytes, any length the radio delivers. */
		sweep_bytes(&seed, burst, sizeof(burst));
		len = (uint8_t)(8u * (1u + sweep_rnd(&seed) % 3u));
		burst[sizeof(burst) - len] =
			(r & 1u) != 0u ? RADIANT_ACT_PAGE_COMMAND : (uint8_t)(r >> 1);
		p = radiant_act_radiant_receive(core, *now, &burst[sizeof(burst) - len], len);
		zassert_is_null(p, "a random frame ran");

		/* The open pages: a request, and a pairing reply. */
		sweep_bytes(&seed, &page[1], 7u);
		page[0] = (r & 2u) != 0u ? RADIANT_ACT_PAGE_REQUEST
					 : RADIANT_ACT_PAGE_PAIRING_REPLY;
		if (page[0] == RADIANT_ACT_PAGE_REQUEST && (r & 4u) != 0u) {
			page[7] = RADIANT_ACT_REQ_DATA_PAGE;
		}
		zassert_is_null(radiant_act_radiant_receive(core, *now, page, sizeof(page)));

		/* A controller: any body under a good tag, and the same frame
		 * with one bit changed. */
		slot = slots[sweep_rnd(&seed) % 3u];
		s = slot >= 0 ? radiant_act_slot_of(core, (uint8_t)slot) : NULL;
		if (s != NULL && s->has_key) {
			struct radiant_act_cmd_head h = {
				.slot = (uint8_t)slot,
				.max_age_code = (uint8_t)(r >> 20) & 15u,
				.session_check = (uint8_t)core->session_id,
				.counter = ++counter,
				.age = (uint8_t)((r & 0x70000u) == 0u ? r >> 24 : 0u),
			};
			unsigned int bit = sweep_rnd(&seed) % (8u * sizeof(burst));

			peer = (struct radiant_act_peer){
				.device_type = core->device_type,
				.devnum = core->cfg.devnum,
				.session_id = core->session_id,
				.slot = (uint8_t)slot,
			};
			len = act_rx_body(core, &seed, body, sizeof(body));
			zassert_ok(radiant_act_cmd_encode(&h, body, len, burst));
			zassert_ok(radiant_act_burst_seal(&s->k_sess, &peer, burst));
			burst[bit / 8u] ^= (uint8_t)(1u << (bit % 8u));
			zassert_is_null(radiant_act_radiant_receive(core, *now, burst,
								    sizeof(burst)),
					"bit %u changed and it ran", bit);
			burst[bit / 8u] ^= (uint8_t)(1u << (bit % 8u));
			p = radiant_act_radiant_receive(core, *now, burst, sizeof(burst));
			run += p != NULL;
		}
		act_rx_check(core);

		s = slots[0] >= 0 ? radiant_act_slot_of(core, (uint8_t)slots[0]) : NULL;
		if (s != NULL && s->has_key && (r & 8u) != 0u) {
			struct radiant_act_p35 in = {
				.control = (uint8_t)(r >> 8) & 15u,
				.action = (uint8_t)(r >> 12) & 3u,
				.press_lo = (uint8_t)(r >> 14) & 3u,
				.counter_lo = (uint16_t)(++counter & 0xFFFu),
				.age_code = (uint8_t)(r >> 17) & 1u,
			};

			peer = (struct radiant_act_peer){
				.device_type = core->device_type,
				.devnum = core->cfg.devnum,
				.session_id = core->session_id,
				.slot = (uint8_t)slots[0],
			};
			radiant_act_p35_head(&in, page);
			zassert_ok(radiant_act_ri_seal(&s->k_sess, &peer, counter, page));
			(void)radiant_act_radiant_receive(core, *now, page, sizeof(page));
		}

		/* The Control Point, from the bond and from no slot at all. */
		len = act_rx_body(core, &seed, cp, sizeof(cp));
		memmove(&cp[sizeof(cp) - len], cp, len);
		p = radiant_act_ble_command(core, *now,
					    ble >= 0 && (r & 0x30u) != 0u ? (uint8_t)ble : 0xFFu,
					    &cp[sizeof(cp) - len], len, &res);
		run_ble += p != NULL;
		act_rx_check(core);

		radiant_act_radiant_message(core, *now, &tx);
		zassert_true(tx.npackets == 1u || tx.npackets == 2u, "%u packets", tx.npackets);
		if (after != NULL) {
			after();
		}
	}
	zassert_true(run > rounds / 8u, "%u of %u commands ran", run, rounds);
	zassert_true(run_ble > rounds / 16u, "%u of %u writes ran", run_ble, rounds);
}

static unsigned int act_rx_same; /* long values taken (Data, records) */

/*
 * A kind's decoders. ACT_RX_PAGE and ACT_RX_DATA decode `b` and, if it was
 * taken, check that what was read survives an encode and a second decode.
 */
#define ACT_RX_PAGE(b, type, dec, enc)                                                             \
	do {                                                                                       \
		struct type v_ = { 0 };                                                            \
		uint8_t x_[8];                                                                     \
		uint8_t y_[8];                                                                     \
                                                                                                   \
		if (dec(b, &v_) == 0) {                                                            \
			enc(&v_, x_);                                                              \
			zassert_ok(dec(x_, &v_));                                                  \
			enc(&v_, y_);                                                              \
			zassert_mem_equal(x_, y_, 8u);                                             \
		}                                                                                  \
	} while (0)

#define ACT_RX_DATA(b, len, type, dec, enc)                                                        \
	do {                                                                                       \
		struct type v_ = { 0 };                                                            \
		uint8_t x_[64];                                                                    \
		uint8_t y_[64];                                                                    \
                                                                                                   \
		if (dec(b, len, &v_) >= 0) {                                                       \
			int n_ = enc(&v_, x_, sizeof(x_));                                         \
                                                                                                   \
			if (n_ < 0) {                                                              \
				break; /* a flag the kind does not know */                         \
			}                                                                          \
			act_rx_same++;                                                             \
			zassert_true(dec(x_, (size_t)n_, &v_) >= 0);                               \
			zassert_equal(enc(&v_, y_, sizeof(y_)), n_);                               \
			zassert_mem_equal(x_, y_, (size_t)n_);                                     \
		}                                                                                  \
	} while (0)

/* Random bytes to `one`: 8 for the page decoders, 0 to 40 for the Data
 * characteristic's. Both end where their object does, so ASan sees one byte
 * too far. */
static inline void act_rx_decode(void (*one)(const uint8_t page[8], const uint8_t *data,
					     size_t len))
{
	static uint8_t page[8];
	static uint8_t data[40];
	uint32_t seed = 0xDECu;

	for (uint32_t i = 0u; i < 20000u; i++) {
		size_t len = sweep_rnd(&seed) % (sizeof(data) + 1u);
		uint8_t *d = &data[sizeof(data) - len];

		sweep_bytes(&seed, page, sizeof(page));
		sweep_bytes(&seed, data, sizeof(data));
		if (len >= 2u && (i & 3u) != 0u) {
			d[0] &= 7u; /* the flags a kind knows */
			d[1] = 0u;
		}
		one(page, d, len);
	}
	zassert_true(act_rx_same > 100u, "%u Data values", act_rx_same);
}

#endif /* ACT_RX_SWEEP_H_ */
