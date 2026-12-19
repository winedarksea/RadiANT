/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The reference model's BLE transcripts (tools/ec_core_parity.py --ble, the
 * generated ble_parity_corpus.h) replayed against radiant_act_core wrapped
 * by radiant_ble_ecomp_core.c: the same inputs at the same times, the same
 * random draws, every RadiANT message byte-equal, every ATT result equal,
 * and after every step the binding's outbound queue equal to what the
 * model sent on BLE during it - the same values to the same links (or to
 * every subscriber), in the same order. Feature and the advertising
 * service data are compared whole when the transcript reads them.
 *
 * The model's links are its connection handles; the replay gives each a
 * link index of its own and maps back.
 */
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_ble_ecomp.h>

#include "ble_parity_corpus.h"
#include "test_kind.h"

#define LINKS RADIANT_BLE_ECOMP_LINKS

struct replay {
	const struct ble_run *run;
	uint16_t next_draw;
	bool draw_mismatch;
	uint16_t mismatch_at;
	uint8_t want_bits;
	uint8_t got_bits;
};

static struct replay rp;
static struct radiant_act_core core;
static struct radiant_ble_ecomp ecomp;
static struct test_kind kind;
static int64_t now;
static uint8_t handle_of[LINKS];   /* link -> the model's handle, 0 free */

static uint32_t draw(void *user, uint8_t bits)
{
	struct replay *r = user;
	const struct ble_draw *d;

	if (r->next_draw >= r->run->ndraws) {
		if (!r->draw_mismatch) {
			r->draw_mismatch = true;
			r->mismatch_at = r->next_draw;
			r->want_bits = 0;
			r->got_bits = bits;
		}
		return 0;
	}
	d = &r->run->draws[r->next_draw++];
	if (d->bits != bits && !r->draw_mismatch) {
		r->draw_mismatch = true;
		r->mismatch_at = (uint16_t)(r->next_draw - 1u);
		r->want_bits = d->bits;
		r->got_bits = bits;
	}
	return d->value;
}

static void step_to(int64_t t)
{
	while (now < t) {
		now += (t - now) < 5 ? (t - now) : 5;
		radiant_act_advance(&core, now);
	}
}

static uint8_t link_of(uint8_t handle)
{
	for (uint8_t i = 0; i < LINKS; i++) {
		if (handle_of[i] == handle) {
			return i;
		}
	}
	zassert_unreachable("handle %u has no link", handle);
	return 0;
}

static uint8_t new_link(uint8_t handle)
{
	for (uint8_t i = 0; i < LINKS; i++) {
		if (handle_of[i] == 0u) {
			handle_of[i] = handle;
			return i;
		}
	}
	zassert_unreachable("more than %u links", LINKS);
	return 0;
}

static void hexs(char *out, const uint8_t *b, size_t n)
{
	static const char h[] = "0123456789ABCDEF";

	if (n > 40u) {
		n = 40u;
	}
	for (size_t i = 0; i < n; i++) {
		out[2 * i] = h[b[i] >> 4];
		out[2 * i + 1] = h[b[i] & 15];
	}
	out[2 * n] = 0;
}

/* The queue against the step's `ble` record. */
static void compare_ble(const struct ble_run *run, uint16_t i,
			const struct ble_step *s)
{
	struct radiant_ble_ecomp_msg m;
	uint8_t a[6];
	uint16_t pos = 0;
	int k = 0;
	char got[96];
	char want[96];

	while (radiant_ble_ecomp_pop(&ecomp, &m)) {
		uint8_t link = m.link == RADIANT_BLE_ECOMP_ALL
				       ? RADIANT_BLE_ECOMP_ALL
				       : handle_of[m.link];

		hexs(got, m.data, m.len);
		zassert_true(pos < s->nb, "seed %u step %u t %d: extra value %d "
			     "to %u chr %u: %s", run->seed, i, s->t, k, link,
			     m.chr, got);
		hexs(want, &s->ble[pos + 3], s->ble[pos + 2]);
		zassert_true(link == s->ble[pos] && m.chr == s->ble[pos + 1] &&
				     m.len == s->ble[pos + 2] &&
				     memcmp(m.data, &s->ble[pos + 3], m.len) == 0,
			     "seed %u step %u t %d op %u value %d: to %u chr %u "
			     "%s, want to %u chr %u %s", run->seed, i, s->t, s->op,
			     k, link, m.chr, got, s->ble[pos], s->ble[pos + 1],
			     want);
		pos = (uint16_t)(pos + 3u + s->ble[pos + 2]);
		k++;
	}
	zassert_equal(pos, s->nb, "seed %u step %u t %d op %u: %d values, the "
		      "model sent more", run->seed, i, s->t, s->op, k);
	while (radiant_ble_ecomp_pop_unpair(&ecomp, a)) {
		/* bt_unpair: the host drops the bond; the link stays up
		 * until the host disconnects it, as the model's does */
	}
}

static void replay(const struct ble_run *run)
{
	static const struct radiant_act_io app = { .user = &rp, .random = draw };
	struct radiant_act_config cfg;
	struct radiant_act_io io;
	struct radiant_ble_ecomp_msg m;
	char want[96];
	char got[96];

	memset(&rp, 0, sizeof(rp));
	memset(&kind, 0, sizeof(kind));
	memset(handle_of, 0, sizeof(handle_of));
	rp.run = run;
	now = 1000;
	test_kind_config(&cfg);
	cfg.x_auth = (run->flags & BF_X_AUTH) != 0;
	cfg.ble_level4 = (run->flags & BF_LEVEL4) != 0;
	if (run->flags & BF_OPEN) {
		cfg.policy = RADIANT_ACT_POLICY_OPEN;
		cfg.open_role = RADIANT_ACT_ROLE_HEAD_UNIT;
	}
	radiant_ble_ecomp_init(&ecomp, &app, NULL, &io);
	zassert_ok(radiant_act_core_init(&core, &cfg, &test_kind_ops, &kind, &io,
					 now));
	radiant_ble_ecomp_attach(&ecomp, &core);
	/* the maker's level 4 for everything (10.2) */
	ecomp.l4_all = (run->flags & BF_L4_ALL) != 0;
	while (radiant_ble_ecomp_pop(&ecomp, &m)) {
		/* the first session's event: the model's came before its
		 * transcript began */
	}
	for (uint16_t i = 0; i < run->nsteps; i++) {
		const struct ble_step *s = &run->steps[i];

		step_to(s->t);
		switch (s->op) {
		case B_RX:
			radiant_act_radiant_receive(&core, now, s->data, s->n);
			break;
		case B_MSG: {
			struct radiant_act_tx tx;
			uint8_t buf[16];

			radiant_act_radiant_message(&core, now, &tx);
			memcpy(buf, tx.packets[0], 8);
			memcpy(&buf[8], tx.packets[1], 8);
			hexs(want, s->expect, s->m);
			hexs(got, buf, 8u * tx.npackets);
			zassert_equal(8u * tx.npackets, s->m,
				      "seed %u step %u t %d: %s, want %s",
				      run->seed, i, s->t, got, want);
			zassert_mem_equal(buf, s->expect, s->m,
					  "seed %u step %u t %d: %s, want %s",
					  run->seed, i, s->t, got, want);
			break;
		}
		case B_STEP:
			break;
		case B_SLEEP:
			radiant_act_sleep(&core, now);
			break;
		case B_WAKE:
			radiant_act_wake(&core, now, s->a != 0);
			break;
		case B_POWER:
			radiant_act_power_loss(&core, now, s->a);
			break;
		case B_LOCK:
			radiant_act_lock_now(&core, RADIANT_ACT_LOCAL);
			break;
		case B_SENSOR:
			radiant_act_set_sensor(&core, now,
					       s->a == 0xFF ? -1 : (int8_t)s->a);
			break;
		case B_CONFIRM:
			radiant_act_confirm_stationary(&core, now);
			break;
		case B_BATTERY:
			radiant_act_set_battery(&core, s->a);
			break;
		case B_FAULT: {
			struct radiant_act_fault f = {
				.severity = s->data[0],
				.part = s->data[1],
				.failure = s->data[2],
				.maker_code = 0xFF,
			};

			radiant_act_raise_fault(&core, &f, true);
			break;
		}
		case B_CLEAR_FAULTS:
			radiant_act_clear_faults(&core);
			break;
		case B_PAIR: {
			int got_slot = radiant_act_pair_radiant(
				&core, now, s->data, RADIANT_ACT_ROUTE_APP,
				s->a, false);

			zassert_equal((uint8_t)got_slot, s->expect[0],
				      "seed %u step %u: pair %d", run->seed, i,
				      got_slot);
			break;
		}
		case B_OPEN_WINDOW:
			zassert_ok(radiant_act_open_window(&core, now, s->a,
							   RADIANT_ACT_LOCAL));
			break;
		case B_CONNECT: {
			uint8_t l = new_link(s->a);
			bool bonded = s->data[6] != 0;

			radiant_ble_ecomp_connected(&ecomp, l, s->data, bonded);
			radiant_ble_ecomp_security(&ecomp, l, s->data[8],
						   s->data[7] != 0, bonded);
			for (uint8_t c = 0; c < RADIANT_BLE_ECOMP_CHR_COUNT; c++) {
				radiant_ble_ecomp_subscribe(&ecomp, l, c, true);
			}
			break;
		}
		case B_BLE_PAIR: {
			uint8_t l = link_of(s->a);
			int got_slot = radiant_ble_ecomp_bonded(
				&ecomp, now, l, ecomp.links[l].address, true,
				s->data[0]);

			zassert_equal((uint8_t)got_slot, s->expect[0],
				      "seed %u step %u: BLE pair %d, want %d",
				      run->seed, i, got_slot,
				      (int8_t)s->expect[0]);
			break;
		}
		case B_WRITE: {
			uint8_t att = radiant_ble_ecomp_write(&ecomp, now,
							      link_of(s->a),
							      s->data[0],
							      &s->data[1],
							      s->n - 1u);

			hexs(got, &s->data[1], s->n - 1u);
			zassert_equal(att, s->expect[0],
				      "seed %u step %u t %d: write chr %u %s: "
				      "ATT 0x%02X, want 0x%02X", run->seed, i,
				      s->t, s->data[0], got, att, s->expect[0]);
			break;
		}
		case B_DISCONNECT: {
			uint8_t l = link_of(s->a);

			radiant_ble_ecomp_disconnected(&ecomp, now, l);
			handle_of[l] = 0;
			break;
		}
		case B_FEATURE: {
			uint8_t v[256];
			int n = radiant_ble_ecomp_feature(&ecomp, v, sizeof(v));

			hexs(got, v, n > 0 ? (size_t)n : 0u);
			hexs(want, s->expect, s->m);
			zassert_equal(n, s->m, "seed %u step %u: Feature %s, want %s",
				      run->seed, i, got, want);
			zassert_mem_equal(v, s->expect, s->m,
					  "seed %u step %u: Feature %s, want %s",
					  run->seed, i, got, want);
			break;
		}
		case B_ADV: {
			uint8_t ad[RADIANT_BLE_ECOMP_ADV_LEN];

			radiant_ble_ecomp_adv_data(&ecomp, ad);
			zassert_equal(s->m, 4);
			zassert_mem_equal(&ad[16], s->expect, 4,
					  "seed %u step %u: advertising", run->seed,
					  i);
			break;
		}
		default:
			zassert_unreachable("op %u", s->op);
		}
		zassert_false(rp.draw_mismatch,
			      "seed %u step %u: draw %u asked %u bits, the model "
			      "%u", run->seed, i, rp.mismatch_at, rp.got_bits,
			      rp.want_bits);
		compare_ble(run, i, s);
	}
	zassert_equal(rp.next_draw, run->ndraws, "seed %u: %u of %u draws",
		      run->seed, rp.next_draw, run->ndraws);
	zassert_equal(core.dropped, 0, "seed %u: a core queue overflowed",
		      run->seed);
	zassert_equal(ecomp.dropped, 0, "seed %u: the BLE queue overflowed",
		      run->seed);
}

ZTEST(ecomp_parity, test_reference_ble_transcripts)
{
	for (size_t i = 0; i < BLE_RUNS; i++) {
		TC_PRINT("seed %u: %u steps, %u draws, flags %u\n",
			 ble_runs[i].seed, ble_runs[i].nsteps,
			 ble_runs[i].ndraws, ble_runs[i].flags);
		replay(&ble_runs[i]);
	}
}

ZTEST_SUITE(ecomp_parity, NULL, NULL, NULL, NULL, NULL);
