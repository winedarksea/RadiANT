/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The reference model's suspension transcripts (tools/ec_kind_parity.py
 * suspension, the generated susp_parity_corpus.h and
 * susp_ble_parity_corpus.h) replayed against radiant_act_core with
 * radiant_act_suspension.c, and on BLE with radiant_ble_ecomp_core.c on
 * top: the same inputs at the same times, the same random draws asked for
 * in the same order, every RadiANT message and standby-grid slot byte-equal
 * to the model's, every ATT result equal, after every BLE step the
 * binding's outbound queue equal to what the model sent, and every
 * Suspension Data value read equal. The replay is radiant/tests/fan's, with
 * the element built from the run's variant and the kind's own operations
 * (its automation, its travel sensor, Suspension Data, the grid).
 */
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_suspension.h>
#include <radiant/radiant_ble_ecomp.h>

#include "susp_parity_corpus.h"
#include "susp_ble_parity_corpus.h"

#define LINKS RADIANT_BLE_ECOMP_LINKS

struct replay {
	const struct susp_run *run;
	uint16_t next_draw;
	bool draw_mismatch;
	uint16_t mismatch_at;
	uint8_t want_bits;
	uint8_t got_bits;
};

static struct replay rp;
static struct radiant_act_core core;
static struct radiant_act_susp susp;
static struct radiant_ble_ecomp ecomp;
static int64_t now;
static uint8_t handle_of[LINKS];   /* link -> the model's handle, 0 free */

static uint32_t draw(void *user, uint8_t bits)
{
	struct replay *r = user;
	const struct susp_draw *d;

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

static void compare_ble(const struct susp_run *run, uint16_t i,
			const struct susp_step *s)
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
	return which == 0u ? radiant_act_susp_data(&core, out, cap) : 0;
}

static const struct radiant_ble_ecomp_kind susp_ble = { .data = ble_data };

static void build(const struct susp_run *run, bool ble)
{
	static const struct radiant_act_io app = { .user = &rp, .random = draw };
	const struct susp_variant *v = &susp_variants[run->variant];
	struct radiant_act_susp_config sc;
	struct radiant_act_config cfg;
	struct radiant_act_io io = app;
	struct radiant_ble_ecomp_msg m;

	memset(&rp, 0, sizeof(rp));
	memset(handle_of, 0, sizeof(handle_of));
	rp.run = run;
	now = 1000;
	radiant_act_susp_config_fork(&sc);
	sc.element_type = v->element_type;
	sc.nsettings = v->nsettings;
	for (uint8_t i = 0; i < v->nsettings; i++) {
		sc.settings[i].semantic = v->settings[i][0];
		sc.settings[i].rank = v->settings[i][1];
	}
	sc.fallback_setting = v->fallback_setting;
	sc.change_ms = v->change_ms;
	sc.power_loss = v->power_loss;
	sc.total_travel = v->total_travel;
	sc.travel = v->travel != 0u;
	zassert_ok(radiant_act_susp_init(&susp, &sc));
	radiant_act_config_defaults(&cfg, RADIANT_ACT_KIND_SUSPENSION);
	radiant_act_susp_configure(&sc, &cfg);
	cfg.has_battery = v->battery != 0xFFu;
	cfg.battery = v->battery;
	cfg.low_battery = v->low_battery;
	cfg.comm_loss = v->comm_loss;
	cfg.comm_loss_t_s = v->comm_loss_t_s;
	cfg.x_auth = (run->flags & SF_X_AUTH) != 0;
	cfg.ble_level4 = (run->flags & SF_LEVEL4) != 0;
	if (run->flags & SF_OPEN) {
		cfg.policy = RADIANT_ACT_POLICY_OPEN;
		cfg.open_role = RADIANT_ACT_ROLE_HEAD_UNIT;
	}
	if (ble) {
		radiant_ble_ecomp_init(&ecomp, &app, &susp_ble, &io);
	}
	zassert_ok(radiant_act_core_init(&core, &cfg, &radiant_act_susp_ops, &susp,
					 &io, now));
	if (ble) {
		radiant_ble_ecomp_attach(&ecomp, &core);
		while (radiant_ble_ecomp_pop(&ecomp, &m)) {
			/* the first session's event: the model's came before
			 * its transcript began */
		}
	}
}

static void replay(const struct susp_run *run, bool ble)
{
	char want[96];
	char got[96];

	build(run, ble);
	for (uint16_t i = 0; i < run->nsteps; i++) {
		const struct susp_step *s = &run->steps[i];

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
				      "seed %u step %u: BLE pair %d, want %d",
				      run->seed, i, got_slot,
				      (int8_t)s->expect[0]);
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
		case S_ADV: {
			uint8_t ad[RADIANT_BLE_ECOMP_ADV_LEN];

			radiant_ble_ecomp_adv_data(&ecomp, ad);
			zassert_equal(s->m, 4);
			zassert_mem_equal(&ad[16], s->expect, 4,
					  "seed %u step %u: advertising", run->seed,
					  i);
			break;
		}
		case S_KIND_AUTO: {
			bool ok = radiant_act_susp_automatic(&core, now, s->a,
							     s->data[0]);

			zassert_equal(ok, s->expect[0] != 0u,
				      "seed %u step %u: automatic change to %u: %d",
				      run->seed, i, s->a, ok);
			break;
		}
		case S_KIND_TRAVEL:
			radiant_act_susp_travel(&core, (uint16_t)(s->data[0] |
								  (s->data[1] << 8)));
			break;
		case S_KIND_DATA: {
			uint8_t v[32];
			int n = radiant_act_susp_data(&core, v, sizeof(v));

			hexs(got, v, n > 0 ? (size_t)n : 0u);
			hexs(want, s->expect, s->m);
			zassert_equal(n, s->m, "seed %u step %u t %d: Suspension "
				      "Data %s, want %s", run->seed, i, s->t, got,
				      want);
			zassert_mem_equal(v, s->expect, s->m,
					  "seed %u step %u t %d: Suspension Data "
					  "%s, want %s", run->seed, i, s->t, got,
					  want);
			break;
		}
		case S_KIND_SLOT: {
			struct radiant_act_tx tx;
			uint8_t buf[16];

			radiant_act_radiant_slot(&core, now, &tx);
			memcpy(buf, tx.packets[0], 8);
			memcpy(&buf[8], tx.packets[1], 8);
			hexs(want, s->expect, s->m);
			hexs(got, buf, 8u * tx.npackets);
			zassert_equal(8u * tx.npackets, s->m,
				      "seed %u step %u t %d: slot %s, want %s",
				      run->seed, i, s->t, got, want);
			zassert_mem_equal(buf, s->expect, s->m,
					  "seed %u step %u t %d: slot %s, want %s",
					  run->seed, i, s->t, got, want);
			break;
		}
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

ZTEST(act_susp_parity, test_reference_transcripts)
{
	for (size_t i = 0; i < SUSP_RUNS; i++) {
		TC_PRINT("seed %u (variant %u): %u steps, %u draws, flags %u\n",
			 susp_runs[i].seed, susp_runs[i].variant, susp_runs[i].nsteps,
			 susp_runs[i].ndraws, susp_runs[i].flags);
		replay(&susp_runs[i], false);
	}
}

ZTEST(act_susp_parity, test_reference_ble_transcripts)
{
	for (size_t i = 0; i < SUSP_BLE_RUNS; i++) {
		TC_PRINT("BLE seed %u (variant %u): %u steps, %u draws, flags %u\n",
			 susp_ble_runs[i].seed, susp_ble_runs[i].variant,
			 susp_ble_runs[i].nsteps, susp_ble_runs[i].ndraws,
			 susp_ble_runs[i].flags);
		replay(&susp_ble_runs[i], true);
	}
}

ZTEST_SUITE(act_susp_parity, NULL, NULL, NULL, NULL, NULL);
