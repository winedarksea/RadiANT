/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The reference model's strength transcripts (tools/ec_strength_parity.py, the
 * generated strength_parity_corpus.h) replayed against radiant_act_core
 * with radiant_act_strength.c, wrapped by radiant_ble_ecomp_core.c: the
 * same inputs at the same times, the same random draws, every RadiANT
 * message byte-equal, every ATT result equal, and on a BLE run, after
 * every step, the binding's outbound queue equal to what the model sent on
 * BLE during it.
 */
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_strength.h>
#include <radiant/radiant_ble_ecomp.h>

#include "strength_parity_corpus.h"
#include "strength_fixture.h"

#define LINKS RADIANT_BLE_ECOMP_LINKS

struct replay {
	const struct sp_run *run;
	uint16_t next_draw;
	bool draw_mismatch;
	uint16_t mismatch_at;
	uint8_t want_bits;
	uint8_t got_bits;
};

static struct replay rp;
static struct radiant_act_core core;
static struct radiant_ble_ecomp ecomp;
static struct radiant_strength st;
static int64_t now;
static uint8_t handle_of[LINKS];

static uint32_t draw(void *user, uint8_t bits)
{
	struct replay *r = user;
	const struct sp_draw *d;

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

static void compare_ble(const struct sp_run *run, uint16_t i,
			const struct sp_step *s)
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

		if ((run->flags & SF_BLE) == 0u) {
			continue;   /* a RadiANT run: the model kept no BLE log */
		}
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
	}
}

static void attempt_in(const uint8_t *d, struct radiant_strength_attempt_in *in)
{
	radiant_act_strength_attempt_init(in);
	in->mcv = (uint16_t)(d[0] | d[1] << 8);
	in->counted = (d[2] & 1u) != 0u;
	in->partial = (d[2] & 2u) != 0u;
	in->failed = (d[2] & 4u) != 0u;
	in->assisted = (d[2] & 8u) != 0u;
	in->hold = (d[2] & 16u) != 0u;
	in->side = d[3];
	for (uint8_t g = 0; g < RADIANT_STRENGTH_D_COUNT; g++) {
		for (uint8_t f = 0; f < 3; f++) {
			const uint8_t *p = &d[4 + 6 * g + 2 * f];

			in->d[g][f] = (uint16_t)(p[0] | p[1] << 8);
		}
	}
}

static void replay(const struct sp_run *run)
{
	static const struct radiant_act_io app = { .user = &rp, .random = draw };
	static const struct radiant_ble_ecomp_kind ble_kind = {
		.data = radiant_act_strength_ble_data,
		.racp = radiant_act_strength_ble_racp,
		.racp_next = radiant_act_strength_ble_racp_next,
		.user = &core,
	};
	struct radiant_act_config cfg;
	struct radiant_act_io io;
	struct radiant_ble_ecomp_msg m;
	char want[96];
	char got[96];

	memset(&rp, 0, sizeof(rp));
	memset(handle_of, 0, sizeof(handle_of));
	rp.run = run;
	now = 1000;
	strength_fixture_config(run->config, &cfg, &st);
	cfg.x_auth = (run->flags & SF_X_AUTH) != 0;
	cfg.ble_level4 = (run->flags & SF_LEVEL4) != 0;
	if (run->flags & SF_OPEN) {
		cfg.policy = RADIANT_ACT_POLICY_OPEN;
		cfg.open_role = RADIANT_ACT_ROLE_HEAD_UNIT;
	}
	st.notify = radiant_act_strength_ble_notify;
	st.user = &ecomp;
	radiant_ble_ecomp_init(&ecomp, &app, &ble_kind, &io);
	zassert_ok(radiant_act_core_init(&core, &cfg, &radiant_act_strength_ops,
					 &st, &io, now));
	radiant_ble_ecomp_attach(&ecomp, &core);
	while (radiant_ble_ecomp_pop(&ecomp, &m)) {
		/* the first session's event: before the transcript began */
	}
	for (uint16_t i = 0; i < run->nsteps; i++) {
		const struct sp_step *s = &run->steps[i];

		step_to(s->t);
		switch (s->op) {
		case S_RX:
			radiant_act_radiant_receive(&core, now, s->data, s->n);
			break;
		case S_MSG: {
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
		case S_STEP:
			break;
		case S_SLEEP:
			radiant_act_sleep(&core, now);
			break;
		case S_WAKE:
			radiant_act_wake(&core, now, s->a != 0);
			break;
		case S_POWER:
			radiant_act_power_loss(&core, now, s->a);
			break;
		case S_LOCK:
			radiant_act_lock_now(&core, RADIANT_ACT_LOCAL);
			break;
		case S_SENSOR:
			radiant_act_set_sensor(&core, now,
					       s->a == 0xFF ? -1 : (int8_t)s->a);
			break;
		case S_CONFIRM:
			radiant_act_confirm_stationary(&core, now);
			break;
		case S_BATTERY:
			radiant_act_set_battery(&core, s->a);
			break;
		case S_FAULT: {
			struct radiant_act_fault f = {
				.severity = s->data[0],
				.part = s->data[1],
				.failure = s->data[2],
				.maker_code = 0xFF,
			};

			radiant_act_raise_fault(&core, &f, true);
			break;
		}
		case S_CLEAR_FAULTS:
			radiant_act_clear_faults(&core);
			break;
		case S_PAIR: {
			int got_slot = radiant_act_pair_radiant(
				&core, now, s->data, RADIANT_ACT_ROUTE_APP,
				s->a, false);

			zassert_equal((uint8_t)got_slot, s->expect[0],
				      "seed %u step %u: pair %d", run->seed, i,
				      got_slot);
			break;
		}
		case S_OPEN_WINDOW:
			zassert_ok(radiant_act_open_window(&core, now, s->a,
							   RADIANT_ACT_LOCAL));
			break;
		case S_CONNECT: {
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
		case S_BLE_PAIR: {
			uint8_t l = link_of(s->a);
			int got_slot = radiant_ble_ecomp_bonded(
				&ecomp, now, l, ecomp.links[l].address, true,
				s->data[0]);

			zassert_equal((uint8_t)got_slot, s->expect[0],
				      "seed %u step %u: BLE pair %d", run->seed, i,
				      got_slot);
			break;
		}
		case S_WRITE: {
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
		case S_DISCONNECT: {
			uint8_t l = link_of(s->a);

			radiant_ble_ecomp_disconnected(&ecomp, now, l);
			handle_of[l] = 0;
			break;
		}
		case S_FEATURE: {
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
		case S_ATTEMPT: {
			struct radiant_strength_attempt_in in;

			attempt_in(s->data, &in);
			(void)radiant_act_strength_attempt(&core, now, &in);
			break;
		}
		case S_BEGIN:
			radiant_act_strength_begin_attempt(&core, now);
			break;
		case S_START_SET:
			(void)radiant_act_strength_start_set(&core, now, s->a);
			break;
		case S_END_SET:
			(void)radiant_act_strength_end_set(&core, now, s->a);
			break;
		case S_PHASE:
			radiant_act_strength_set_phase(&core, s->a);
			break;
		case S_LIVE:
			radiant_act_strength_live(&core, now, s->data[0],
						  (uint16_t)(s->data[1] |
							     s->data[2] << 8));
			break;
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
	zassert_equal(st.dropped, 0, "seed %u: a schedule queue overflowed",
		      run->seed);
}

ZTEST(strength_parity, test_reference_transcripts)
{
	for (size_t i = 0; i < SP_RUNS; i++) {
		TC_PRINT("seed %u: %u steps, %u draws, flags %u\n",
			 sp_runs[i].seed, sp_runs[i].nsteps, sp_runs[i].ndraws,
			 sp_runs[i].flags);
		replay(&sp_runs[i]);
	}
}

ZTEST_SUITE(strength_parity, NULL, NULL, NULL, NULL, NULL);
