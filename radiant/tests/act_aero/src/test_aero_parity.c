/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The reference model's aero transcripts (tools/ec_kind_parity.py aero, the
 * generated aero_parity_corpus.h and aero_ble_parity_corpus.h) replayed
 * against radiant_act_core with radiant_act_aero.c, and on BLE with
 * radiant_ble_ecomp_core.c on top: the same inputs at the same times, the
 * same random draws asked for in the same order, every RadiANT message
 * byte-equal to the model's, every ATT result equal, after every BLE step
 * the binding's outbound queue equal to what the model sent, and every Aero
 * Element Data value read equal. The replay is radiant/tests/fan's, with
 * the element built from the run's variant and the kind's own operations
 * (its control, its lock control, its automation, its inputs, a jam, its
 * mode switch, Aero Element Data).
 */
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_aero.h>
#include <radiant/radiant_ble_ecomp.h>

#include "aero_parity_corpus.h"
#include "aero_ble_parity_corpus.h"

#define LINKS RADIANT_BLE_ECOMP_LINKS

struct replay {
	const struct aero_run *run;
	uint16_t next_draw;
	bool draw_mismatch;
	uint16_t mismatch_at;
	uint8_t want_bits;
	uint8_t got_bits;
};

static struct replay rp;
static struct radiant_act_core core;
static struct radiant_act_aero aero;
static struct radiant_ble_ecomp ecomp;
static int64_t now;
static uint8_t handle_of[LINKS];   /* link -> the model's handle, 0 free */

static uint32_t draw(void *user, uint8_t bits)
{
	struct replay *r = user;
	const struct aero_draw *d;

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

static void compare_ble(const struct aero_run *run, uint16_t i,
			const struct aero_step *s)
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
	}
}

static int ble_data(void *user, uint8_t which, uint8_t *out, size_t cap)
{
	(void)user;
	return which == 0u ? radiant_act_aero_data(&core, out, cap) : 0;
}

static const struct radiant_ble_ecomp_kind aero_ble = { .data = ble_data };

static void build(const struct aero_run *run, bool ble)
{
	static const struct radiant_act_io app = { .user = &rp, .random = draw };
	const struct aero_variant *v = &aero_variants[run->variant];
	struct radiant_act_aero_config ac;
	struct radiant_act_config cfg;
	struct radiant_act_io io = app;
	struct radiant_ble_ecomp_msg m;

	memset(&rp, 0, sizeof(rp));
	memset(handle_of, 0, sizeof(handle_of));
	rp.run = run;
	now = 1000;
	radiant_act_aero_config_defaults(&ac);
	ac.npositions = v->npositions;
	for (uint8_t i = 0; i < v->npositions; i++) {
		ac.positions[i].semantic = v->positions[i][0];
		ac.positions[i].position = v->positions[i][1];
	}
	ac.resolution = v->resolution;
	ac.feedback = v->feedback;
	ac.fallback_position = v->fallback;
	ac.lock_position = v->lock;
	ac.power_loss_moves_to = v->moves_to;
	ac.element_type = v->element_type;
	ac.home_to_full_ms = v->up_ms;
	ac.full_to_home_ms = v->home_ms;
	ac.input_records = v->records != 0u;
	radiant_act_aero_init(&aero, &ac);
	radiant_act_config_defaults(&cfg, RADIANT_ACT_KIND_AERO);
	radiant_act_aero_configure(&ac, &cfg);
	cfg.has_battery = v->battery != 0xFFu;
	cfg.battery = v->battery;
	cfg.low_battery = v->low_battery;
	cfg.comm_loss = v->comm_loss;
	cfg.comm_loss_t_s = v->comm_loss_t_s;
	cfg.x_auth = (run->flags & AF_X_AUTH) != 0;
	cfg.ble_level4 = (run->flags & AF_LEVEL4) != 0;
	if (run->flags & AF_OPEN) {
		cfg.policy = RADIANT_ACT_POLICY_OPEN;
		cfg.open_role = RADIANT_ACT_ROLE_HEAD_UNIT;
	}
	if (ble) {
		radiant_ble_ecomp_init(&ecomp, &app, &aero_ble, &io);
	}
	zassert_ok(radiant_act_core_init(&core, &cfg, &radiant_act_aero_ops, &aero,
					 &io, now));
	if (ble) {
		radiant_ble_ecomp_attach(&ecomp, &core);
		while (radiant_ble_ecomp_pop(&ecomp, &m)) {
			/* the first session's event: the model's came before
			 * its transcript began */
		}
	}
}

static void replay(const struct aero_run *run, bool ble)
{
	char want[96];
	char got[96];

	build(run, ble);
	for (uint16_t i = 0; i < run->nsteps; i++) {
		const struct aero_step *s = &run->steps[i];

		step_to(s->t);
		switch (s->op) {
		case A_RX:
			radiant_act_radiant_receive(&core, now, s->data, s->n);
			break;
		case A_MSG: {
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
		case A_STEP:
			break;
		case A_SLEEP:
			radiant_act_sleep(&core, now);
			break;
		case A_WAKE:
			radiant_act_wake(&core, now, s->a != 0);
			break;
		case A_POWER:
			radiant_act_power_loss(&core, now, s->a);
			break;
		case A_LOCK:
			/* the element's lock control: the lock motion */
			radiant_act_aero_lock_local(&core, now);
			break;
		case A_SENSOR:
			radiant_act_set_sensor(&core, now,
					       s->a == 0xFF ? -1 : (int8_t)s->a);
			break;
		case A_CONFIRM:
			radiant_act_confirm_stationary(&core, now);
			break;
		case A_BATTERY:
			radiant_act_set_battery(&core, s->a);
			break;
		case A_FAULT: {
			struct radiant_act_fault f = {
				.severity = s->data[0],
				.part = s->data[1],
				.failure = s->data[2],
				.maker_code = 0xFF,
			};

			radiant_act_raise_fault(&core, &f, true);
			break;
		}
		case A_CLEAR_FAULTS:
			radiant_act_clear_faults(&core);
			break;
		case A_PAIR: {
			int got_slot = radiant_act_pair_radiant(
				&core, now, s->data, RADIANT_ACT_ROUTE_APP,
				s->a, false);

			zassert_equal((uint8_t)got_slot, s->expect[0],
				      "seed %u step %u: pair %d", run->seed, i,
				      got_slot);
			break;
		}
		case A_OPEN_WINDOW:
			zassert_ok(radiant_act_open_window(&core, now, s->a,
							   RADIANT_ACT_LOCAL));
			break;
		case A_CONNECT: {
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
		case A_BLE_PAIR: {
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
		case A_WRITE: {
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
		case A_DISCONNECT: {
			uint8_t l = link_of(s->a);

			radiant_ble_ecomp_disconnected(&ecomp, now, l);
			handle_of[l] = 0;
			break;
		}
		case A_FEATURE: {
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
		case A_ADV: {
			uint8_t ad[RADIANT_BLE_ECOMP_ADV_LEN];

			radiant_ble_ecomp_adv_data(&ecomp, ad);
			zassert_equal(s->m, 4);
			zassert_mem_equal(&ad[16], s->expect, 4,
					  "seed %u step %u: advertising", run->seed,
					  i);
			break;
		}
		case A_AERO_LOCAL:
			(void)radiant_act_aero_local_move(&core, now, s->a);
			break;
		case A_AERO_AUTO: {
			bool ok = radiant_act_aero_automatic(
				&core, now, s->a, s->data[0],
				s->data[1] == 0xFFu ? -1 : (int)s->data[1]);

			zassert_equal(ok, s->expect[0] != 0u,
				      "seed %u step %u t %d: automatic change %u: %d",
				      run->seed, i, s->t, s->a, ok);
			break;
		}
		case A_AERO_DATA: {
			uint8_t v[RADIANT_ACT_AERO_DATA_MAX];
			int n = radiant_act_aero_data(&core, v, sizeof(v));

			hexs(got, v, n > 0 ? (size_t)n : 0u);
			hexs(want, s->expect, s->m);
			zassert_equal(n, s->m, "seed %u step %u t %d: Aero Data %s, "
				      "want %s", run->seed, i, s->t, got, want);
			zassert_mem_equal(v, s->expect, s->m,
					  "seed %u step %u t %d: Aero Data %s, "
					  "want %s", run->seed, i, s->t, got, want);
			break;
		}
		case A_AERO_HEAR:
			zassert_true(radiant_act_aero_hear_input(
					     &core, now, s->a,
					     (uint16_t)(s->data[0] | (s->data[1] << 8)),
					     s->data[2],
					     (uint32_t)(s->data[4] | (s->data[5] << 8)),
					     s->data[3] != 0u),
				     "seed %u step %u: the input table is full",
				     run->seed, i);
			break;
		case A_AERO_STALE:
			radiant_act_aero_inputs(&core, now, false);
			break;
		case A_AERO_JAM:
			radiant_act_aero_jam(&core, now);
			break;
		case A_AERO_MODE:
			core.now = now;
			(void)radiant_act_set_mode(&core, s->a, RADIANT_ACT_LOCAL,
						   RADIANT_ACT_CR_NONE);
			break;
		default:
			zassert_unreachable("op %u", s->op);
		}
		zassert_false(rp.draw_mismatch,
			      "seed %u step %u: draw %u asked %u bits, the model "
			      "%u", run->seed, i, rp.mismatch_at, rp.got_bits,
			      rp.want_bits);
		if (ble) {
			compare_ble(run, i, s);
		}
	}
	zassert_equal(rp.next_draw, run->ndraws, "seed %u: %u of %u draws",
		      run->seed, rp.next_draw, run->ndraws);
	zassert_equal(core.dropped, 0, "seed %u: a core queue overflowed",
		      run->seed);
	if (ble) {
		zassert_equal(ecomp.dropped, 0, "seed %u: the BLE queue "
			      "overflowed", run->seed);
	}
}

ZTEST(aero_parity, test_reference_transcripts)
{
	for (size_t i = 0; i < AERO_RUNS; i++) {
		TC_PRINT("seed %u (variant %u): %u steps, %u draws, flags %u\n",
			 aero_runs[i].seed, aero_runs[i].variant, aero_runs[i].nsteps,
			 aero_runs[i].ndraws, aero_runs[i].flags);
		replay(&aero_runs[i], false);
	}
}

ZTEST(aero_parity, test_reference_ble_transcripts)
{
	for (size_t i = 0; i < AERO_BLE_RUNS; i++) {
		TC_PRINT("BLE seed %u (variant %u): %u steps, %u draws, flags %u\n",
			 aero_ble_runs[i].seed, aero_ble_runs[i].variant,
			 aero_ble_runs[i].nsteps, aero_ble_runs[i].ndraws,
			 aero_ble_runs[i].flags);
		replay(&aero_ble_runs[i], true);
	}
}

ZTEST_SUITE(aero_parity, NULL, NULL, NULL, NULL, NULL);
