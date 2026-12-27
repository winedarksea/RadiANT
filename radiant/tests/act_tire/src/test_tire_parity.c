/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The reference model's tire transcripts (tools/ec_kind_parity.py tire, the
 * generated tire_parity_corpus.h) replayed against radiant_act_tire.c on
 * radiant_act_core, and for the BLE runs wrapped by
 * radiant_ble_ecomp_core.c: the same reference device (section 6, devices
 * 5-7), the same inputs at the same times (commands, the board's readings,
 * wheel speed, heat, an empty reservoir, leaks), the same random draws
 * asked for in the same order, every RadiANT message, page and Tire Data
 * value byte-equal, every ATT result equal, and after every BLE step the
 * binding's outbound queue equal to what the model sent on BLE.
 */
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_tire.h>
#include <radiant/radiant_ble_ecomp.h>

#include "tire_parity_corpus.h"

#define LINKS RADIANT_BLE_ECOMP_LINKS

struct replay {
	const struct tire_run *run;
	uint16_t next_draw;
	bool draw_mismatch;
	uint16_t mismatch_at;
	uint8_t want_bits;
	uint8_t got_bits;
};

static struct replay rp;
static struct radiant_act_core core;
static struct radiant_ble_ecomp ecomp;
static struct radiant_act_tire tire;
static int64_t now;
static bool ble;
static uint8_t handle_of[LINKS];

static uint32_t draw(void *user, uint8_t bits)
{
	struct replay *r = user;
	const struct tire_draw *d;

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

static int32_t le32(const uint8_t *b)
{
	return (int32_t)((uint32_t)b[0] | (uint32_t)b[1] << 8 |
			 (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24);
}

static void compare_ble(const struct tire_run *run, uint16_t i,
			const struct tire_step *s)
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
		zassert_true(pos < s->nb, "%s step %u t %d: extra value %d to "
			     "%u chr %u: %s", run->name, i, s->t, k, link,
			     m.chr, got);
		hexs(want, &s->ble[pos + 3], s->ble[pos + 2]);
		zassert_true(link == s->ble[pos] && m.chr == s->ble[pos + 1] &&
				     m.len == s->ble[pos + 2] &&
				     memcmp(m.data, &s->ble[pos + 3], m.len) == 0,
			     "%s step %u t %d op %u value %d: to %u chr %u %s, "
			     "want to %u chr %u %s", run->name, i, s->t, s->op,
			     k, link, m.chr, got, s->ble[pos], s->ble[pos + 1],
			     want);
		pos = (uint16_t)(pos + 3u + s->ble[pos + 2]);
		k++;
	}
	zassert_equal(pos, s->nb, "%s step %u t %d op %u: %d values, the "
		      "model sent more", run->name, i, s->t, s->op, k);
	while (radiant_ble_ecomp_pop_unpair(&ecomp, a)) {
	}
}

static void expect_bytes(const struct tire_run *run, uint16_t i,
			 const struct tire_step *s, const uint8_t *b, int n,
			 const char *what)
{
	char want[96];
	char got[96];

	hexs(want, s->expect, s->m);
	hexs(got, b, n > 0 ? (size_t)n : 0u);
	zassert_equal(n, s->m, "%s step %u t %d: %s %s, want %s", run->name, i,
		      s->t, what, got, want);
	if (n > 0) {
		zassert_mem_equal(b, s->expect, s->m, "%s step %u t %d: %s %s, want "
				  "%s", run->name, i, s->t, what, got, want);
	}
}

static void setup(const struct tire_run *run)
{
	static const struct radiant_act_io app = { .user = &rp, .random = draw };
	struct radiant_act_tire_config tc;
	struct radiant_act_config cfg;
	struct radiant_act_io io = app;
	struct radiant_ble_ecomp_msg m;

	memset(&rp, 0, sizeof(rp));
	memset(handle_of, 0, sizeof(handle_of));
	rp.run = run;
	now = 1000;
	ble = (run->flags & TF_BLE) != 0;
	zassert_ok(radiant_act_tire_reference(&tc, run->device));
	radiant_act_config_defaults(&cfg, RADIANT_ACT_KIND_TIRE);
	radiant_act_tire_configure(&tc, &cfg);
	cfg.devnum = run->devnum;
	cfg.x_auth = (run->flags & TF_X_AUTH) != 0;
	cfg.ble_level4 = (run->flags & TF_LEVEL4) != 0;
	if (run->flags & TF_OPEN) {
		cfg.policy = RADIANT_ACT_POLICY_OPEN;
		cfg.open_role = RADIANT_ACT_ROLE_HEAD_UNIT;
	}
	radiant_act_tire_init(&tire, &tc, now);
	if (ble) {
		radiant_ble_ecomp_init(&ecomp, &app, NULL, &io);
	}
	zassert_ok(radiant_act_core_init(&core, &cfg, &radiant_act_tire_ops,
					 &tire, &io, now));
	if (ble) {
		radiant_ble_ecomp_attach(&ecomp, &core);
		while (radiant_ble_ecomp_pop(&ecomp, &m)) {
		}
	}
	/* tools/ec_reference.py: the installation limits, given directly */
	zassert_ok(radiant_act_tire_set_param(&core,
					      RADIANT_ACT_TIRE_P_INST_FLOOR,
					      RADIANT_ACT_TIRE_REF_FLOOR, true));
	zassert_ok(radiant_act_tire_set_param(&core,
					      RADIANT_ACT_TIRE_P_INST_CEILING,
					      RADIANT_ACT_TIRE_REF_CEILING,
					      true));
}

static void replay(const struct tire_run *run)
{
	char want[96];
	char got[96];

	setup(run);
	for (uint16_t i = 0; i < run->nsteps; i++) {
		const struct tire_step *s = &run->steps[i];

		step_to(s->t);
		switch (s->op) {
		case T_RX:
			radiant_act_radiant_receive(&core, now, s->data, s->n);
			break;
		case T_MSG: {
			struct radiant_act_tx tx;
			uint8_t buf[16];

			radiant_act_radiant_message(&core, now, &tx);
			memcpy(buf, tx.packets[0], 8);
			memcpy(&buf[8], tx.packets[1], 8);
			hexs(want, s->expect, s->m);
			hexs(got, buf, 8u * tx.npackets);
			zassert_equal(8u * tx.npackets, s->m, "%s step %u t %d: "
				      "%s, want %s", run->name, i, s->t, got,
				      want);
			zassert_mem_equal(buf, s->expect, s->m, "%s step %u t "
					  "%d: %s, want %s", run->name, i, s->t,
					  got, want);
			break;
		}
		case T_STEP:
			break;
		case T_SLEEP:
			radiant_act_sleep(&core, now);
			break;
		case T_WAKE:
			radiant_act_wake(&core, now, s->a != 0);
			break;
		case T_POWER:
			radiant_act_power_loss(&core, now, s->a);
			break;
		case T_LOCK:
			radiant_act_lock_now(&core, RADIANT_ACT_LOCAL);
			break;
		case T_SENSOR:
			radiant_act_set_sensor(&core, now,
					       s->a == 0xFF ? -1 : (int8_t)s->a);
			break;
		case T_CONFIRM:
			radiant_act_confirm_stationary(&core, now);
			break;
		case T_BATTERY:
			radiant_act_set_battery(&core, s->a);
			break;
		case T_FAULT: {
			struct radiant_act_fault f = {
				.severity = s->data[0],
				.part = s->data[1],
				.failure = s->data[2],
				.maker_code = 0xFF,
			};

			radiant_act_raise_fault(&core, &f, true);
			break;
		}
		case T_CLEAR_FAULTS:
			radiant_act_clear_faults(&core);
			break;
		case T_PAIR: {
			int got_slot = radiant_act_pair_radiant(
				&core, now, s->data, RADIANT_ACT_ROUTE_APP,
				s->a, false);

			zassert_equal((uint8_t)got_slot, s->expect[0],
				      "%s step %u: pair %d", run->name, i,
				      got_slot);
			break;
		}
		case T_OPEN_WINDOW:
			zassert_ok(radiant_act_open_window(&core, now, s->a,
							   RADIANT_ACT_LOCAL));
			break;
		case T_CONNECT: {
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
		case T_BLE_PAIR: {
			uint8_t l = link_of(s->a);
			int got_slot = radiant_ble_ecomp_bonded(
				&ecomp, now, l, ecomp.links[l].address, true,
				s->data[0]);

			zassert_equal((uint8_t)got_slot, s->expect[0],
				      "%s step %u: BLE pair %d, want %d",
				      run->name, i, got_slot,
				      (int8_t)s->expect[0]);
			break;
		}
		case T_WRITE: {
			uint8_t att = radiant_ble_ecomp_write(&ecomp, now,
							      link_of(s->a),
							      s->data[0],
							      &s->data[1],
							      s->n - 1u);

			hexs(got, &s->data[1], s->n - 1u);
			zassert_equal(att, s->expect[0], "%s step %u t %d: "
				      "write chr %u %s: ATT 0x%02X, want 0x%02X",
				      run->name, i, s->t, s->data[0], got, att,
				      s->expect[0]);
			break;
		}
		case T_DISCONNECT: {
			uint8_t l = link_of(s->a);

			radiant_ble_ecomp_disconnected(&ecomp, now, l);
			handle_of[l] = 0;
			break;
		}
		case T_FEATURE: {
			uint8_t v[256];
			int n = radiant_ble_ecomp_feature(&ecomp, v, sizeof(v));

			expect_bytes(run, i, s, v, n, "Feature");
			break;
		}
		case T_ADV: {
			uint8_t ad[RADIANT_BLE_ECOMP_ADV_LEN];

			radiant_ble_ecomp_adv_data(&ecomp, ad);
			zassert_equal(s->m, 4);
			zassert_mem_equal(&ad[16], s->expect, 4,
					  "%s step %u: advertising", run->name,
					  i);
			break;
		}
		case T_MEASURE:
			radiant_act_tire_measure(&core, now, le32(s->data),
						 s->a != 0);
			break;
		case T_WHEEL:
			radiant_act_tire_set_wheel_speed(&core, s->a);
			break;
		case T_HOT:
			radiant_act_tire_set_too_hot(&core, s->a != 0);
			break;
		case T_EMPTY:
			radiant_act_tire_set_reservoir_empty(&core, s->a != 0);
			break;
		case T_LEAK:
			radiant_act_tire_set_leak(&core, le32(s->data));
			break;
		case T_DATA: {
			uint8_t v[32];
			int n = radiant_act_tire_data(&core, v, sizeof(v));

			expect_bytes(run, i, s, v, n, "Tire Data");
			break;
		}
		case T_PAGE: {
			uint8_t pg[8];
			bool sent;

			if (s->a == 1u) {
				radiant_act_tire_ops.page1(&core, pg);
				sent = true;
			} else {
				sent = radiant_act_tire_ops.kind_page(&core,
								      s->a, pg);
			}
			expect_bytes(run, i, s, pg, sent ? 8 : 0, "page");
			break;
		}
		default:
			zassert_unreachable("op %u", s->op);
		}
		zassert_false(rp.draw_mismatch, "%s step %u: draw %u asked %u "
			      "bits, the model %u", run->name, i,
			      rp.mismatch_at, rp.got_bits, rp.want_bits);
		if (ble) {
			compare_ble(run, i, s);
		}
	}
	zassert_equal(rp.next_draw, run->ndraws, "%s: %u of %u draws",
		      run->name, rp.next_draw, run->ndraws);
	zassert_equal(core.dropped, 0, "%s: a core queue overflowed",
		      run->name);
	if (ble) {
		zassert_equal(ecomp.dropped, 0, "%s: the BLE queue overflowed",
			      run->name);
	}
}

ZTEST(tire_parity, test_reference_transcripts)
{
	for (size_t i = 0; i < TIRE_RUNS; i++) {
		TC_PRINT("%s: device %u, %u steps, %u draws, flags %u\n",
			 tire_runs[i].name, tire_runs[i].device,
			 tire_runs[i].nsteps, tire_runs[i].ndraws,
			 tire_runs[i].flags);
		replay(&tire_runs[i]);
	}
}

ZTEST_SUITE(tire_parity, NULL, NULL, NULL, NULL, NULL);
