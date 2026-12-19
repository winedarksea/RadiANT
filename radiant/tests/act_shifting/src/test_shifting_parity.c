/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The reference model's gear changer transcripts (tools/ec_kind_parity.py
 * shifting, the generated shifting_parity_corpus.h) replayed against
 * radiant_act_core with radiant_act_shifting.c, and on BLE with
 * radiant_ble_ecomp_core.c on top: the same inputs at the same times, the
 * same random draws asked for in the same order, every RadiANT message
 * byte-equal to the model's, every ATT result equal, after every BLE step
 * the binding's outbound queue equal to what the model sent (Gear Changer
 * Data notifications among it), every Data value read equal, and what the
 * primary sent its member (body and max age) equal to what the model's
 * member link saw.
 */
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_shifting.h>
#include <radiant/radiant_ble_ecomp.h>

#include "shifting_parity_corpus.h"

#define LINKS RADIANT_BLE_ECOMP_LINKS

struct replay {
	const struct gp_run *run;
	uint16_t next_draw;
	bool draw_mismatch;
	uint16_t mismatch_at;
	uint8_t want_bits;
	uint8_t got_bits;
};

/* tools/ec_shifting_parity.py FakeMember, in C. */
struct fake_member {
	bool reachable;
	bool retrans;
	uint8_t n;
	bool has[256];
	uint8_t state[256];
	uint8_t reason[256];
	uint8_t log[2048];
	uint16_t nlog;
};

static struct replay rp;
static struct radiant_act_core core;
static struct radiant_act_shifting gc;
static struct radiant_ble_ecomp ecomp;
static struct fake_member member;
static struct radiant_act_shifting_gear table[8];
static uint32_t mask;
static int64_t now;
static bool ble_on;
static uint8_t handle_of[LINKS];   /* link -> the model's handle, 0 free */

static uint32_t draw(void *user, uint8_t bits)
{
	struct replay *r = user;
	const struct gp_draw *d;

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

static bool m_send(void *user, const uint8_t *body, size_t len,
		   int64_t max_age_ms, uint32_t *handle)
{
	struct fake_member *m = user;

	zassert_true(m->nlog + len + 3u <= sizeof(m->log), "member log full");
	if (!m->reachable) {
		m->log[m->nlog++] = 0;
		return false;
	}
	m->n = (uint8_t)(m->n + 1u);
	if (m->n == 0u) {
		m->n = 1;
	}
	m->log[m->nlog++] = (uint8_t)len;
	memcpy(&m->log[m->nlog], body, len);
	m->nlog = (uint16_t)(m->nlog + len);
	m->log[m->nlog++] = (uint8_t)(max_age_ms & 0xFF);
	m->log[m->nlog++] = (uint8_t)((max_age_ms >> 8) & 0xFF);
	*handle = m->n;
	return true;
}

static bool m_result(void *user, uint32_t handle, uint8_t *state,
		     uint8_t *reason)
{
	struct fake_member *m = user;

	if (handle > 255u || !m->has[handle]) {
		return false;
	}
	*state = m->state[handle];
	*reason = m->reason[handle];
	return true;
}

static bool m_retransmit(void *user, uint32_t handle)
{
	struct fake_member *m = user;

	(void)handle;
	return m->retrans && m->reachable;
}

static const struct radiant_act_shifting_link member_link = {
	.send = m_send, .result = m_result, .retransmit = m_retransmit,
};

static bool protect(void *user, uint8_t g)
{
	(void)user;
	return g < 32u && ((mask >> g) & 1u) != 0u;
}

static void notify(void *user, const uint8_t *v, size_t len)
{
	(void)user;
	if (ble_on) {
		(void)radiant_ble_ecomp_notify_data(&ecomp, 0, v, len);
	}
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

static void compare_ble(const struct gp_run *run, uint16_t i,
			const struct gp_step *s)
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
	return which == 0u ? radiant_act_shifting_data(&core, out, cap) : 0;
}

static const struct radiant_ble_ecomp_kind gc_ble = { .data = ble_data };

static void build(const struct gp_run *run)
{
	static const struct radiant_act_io app = { .user = &rp, .random = draw };
	const uint8_t *v = run->config;
	struct radiant_act_shifting_config sc;
	struct radiant_act_config cfg;
	struct radiant_act_io io = app;
	struct radiant_ble_ecomp_msg m;
	bool ble = (run->flags & GF_BLE) != 0;

	memset(&rp, 0, sizeof(rp));
	memset(handle_of, 0, sizeof(handle_of));
	memset(&member, 0, sizeof(member));
	member.reachable = true;
	member.retrans = true;
	mask = 0;
	ble_on = ble;
	rp.run = run;
	now = 1000;
	radiant_act_shifting_config_defaults(&sc);
	sc.type = v[0];
	sc.max_gears = v[1];
	sc.max_per_command = v[2];
	sc.shift_time_ms = (uint16_t)(v[3] | v[4] << 8);
	sc.max_waiting = v[5];
	sc.trim_steps = v[6];
	sc.primary = (v[7] & 0x01u) != 0u;
	sc.accepts_routed = (v[7] & 0x02u) != 0u;
	sc.local_control = (v[7] & 0x04u) != 0u;
	sc.recover = (v[7] & 0x08u) != 0u;
	sc.measured = (v[7] & 0x10u) != 0u;
	sc.stationary_shift = (v[7] & 0x20u) != 0u;
	if (v[7] & 0x40u) {
		for (uint8_t i = 0; i < ARRAY_SIZE(gp_hub_table); i++) {
			table[i].value_kind = 1;
			table[i].value = gp_hub_table[i];
		}
		sc.table = table;
		sc.table_n = ARRAY_SIZE(gp_hub_table);
	}
	sc.gear_count = v[8];
	sc.gear = v[9];
	zassert_ok(radiant_act_shifting_init(&gc, &sc));
	gc.protection = protect;
	gc.notify = notify;
	radiant_act_config_defaults(&cfg, RADIANT_ACT_KIND_GEAR_CHANGER);
	radiant_act_shifting_configure(&sc, &cfg);
	cfg.devnum = (uint16_t)(v[10] | v[11] << 8);
	cfg.battery = v[15];
	cfg.low_battery = v[16];
	cfg.x_auth = (run->flags & GF_X_AUTH) != 0;
	cfg.ble_level4 = (run->flags & GF_LEVEL4) != 0;
	if (run->flags & GF_OPEN) {
		cfg.policy = RADIANT_ACT_POLICY_OPEN;
		cfg.open_role = RADIANT_ACT_ROLE_HEAD_UNIT;
	}
	if (ble) {
		radiant_ble_ecomp_init(&ecomp, &app, &gc_ble, &io);
	}
	zassert_ok(radiant_act_core_init(&core, &cfg, &radiant_act_shifting_ops,
					 &gc, &io, now));
	radiant_act_shifting_start(&core);
	if (v[12] != 0u) {
		zassert_ok(radiant_act_shifting_attach_member(
			&core, v[12], v[13], v[14] != 0u, &member_link, &member));
	}
	if (ble) {
		radiant_ble_ecomp_attach(&ecomp, &core);
		while (radiant_ble_ecomp_pop(&ecomp, &m)) {
			/* the first session's event: the model's came before
			 * its transcript began */
		}
	}
}

static void replay(const struct gp_run *run)
{
	char want[96];
	char got[96];
	bool ble = (run->flags & GF_BLE) != 0;

	build(run);
	for (uint16_t i = 0; i < run->nsteps; i++) {
		const struct gp_step *s = &run->steps[i];

		step_to(s->t);
		switch (s->op) {
		case G_RX:
			radiant_act_radiant_receive(&core, now, s->data, s->n);
			break;
		case G_MSG: {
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
		case G_STEP:
			break;
		case G_SLEEP:
			radiant_act_sleep(&core, now);
			break;
		case G_WAKE:
			radiant_act_wake(&core, now, s->a != 0);
			break;
		case G_POWER:
			radiant_act_power_loss(&core, now, s->a);
			break;
		case G_LOCK:
			radiant_act_lock_now(&core, RADIANT_ACT_LOCAL);
			break;
		case G_SENSOR:
			radiant_act_set_sensor(&core, now,
					       s->a == 0xFF ? -1 : (int8_t)s->a);
			break;
		case G_CONFIRM:
			radiant_act_confirm_stationary(&core, now);
			break;
		case G_BATTERY:
			radiant_act_set_battery(&core, s->a);
			break;
		case G_FAULT: {
			struct radiant_act_fault f = {
				.severity = s->data[0],
				.part = s->data[1],
				.failure = s->data[2],
				.maker_code = 0xFF,
			};

			radiant_act_raise_fault(&core, &f, true);
			break;
		}
		case G_CLEAR_FAULTS:
			radiant_act_clear_faults(&core);
			break;
		case G_PAIR: {
			int got_slot = radiant_act_pair_radiant(
				&core, now, s->data, RADIANT_ACT_ROUTE_APP,
				s->a, s->n > 16u && s->data[16] != 0u);

			zassert_equal((uint8_t)got_slot, s->expect[0],
				      "seed %u step %u: pair %d", run->seed, i,
				      got_slot);
			break;
		}
		case G_FLASH:
			radiant_act_set_flash_ok(&core, s->a != 0);
			break;
		case G_OPEN_WINDOW:
			zassert_ok(radiant_act_open_window(&core, now, s->a,
							   RADIANT_ACT_LOCAL));
			break;
		case G_CONNECT: {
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
		case G_BLE_PAIR: {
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
		case G_WRITE: {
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
		case G_DISCONNECT: {
			uint8_t l = link_of(s->a);

			radiant_ble_ecomp_disconnected(&ecomp, now, l);
			handle_of[l] = 0;
			break;
		}
		case G_FEATURE: {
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
		case G_ADV: {
			uint8_t ad[RADIANT_BLE_ECOMP_ADV_LEN];

			radiant_ble_ecomp_adv_data(&ecomp, ad);
			zassert_equal(s->m, 4);
			zassert_mem_equal(&ad[16], s->expect, 4,
					  "seed %u step %u: advertising", run->seed,
					  i);
			break;
		}
		case G_IMPACT:
			radiant_act_shifting_impact(&core, now);
			break;
		case G_AUTO: {
			bool ok = radiant_act_shifting_automatic(&core, now, s->a,
								 s->data[0]);

			zassert_equal(ok, s->expect[0] != 0u,
				      "seed %u step %u: automatic shift to %u: %d",
				      run->seed, i, s->a, ok);
			break;
		}
		case G_DATA: {
			uint8_t v[RADIANT_ACT_SHIFTING_DATA_MAX];
			int n = radiant_act_shifting_data(&core, v, sizeof(v));

			hexs(got, v, n > 0 ? (size_t)n : 0u);
			hexs(want, s->expect, s->m);
			zassert_equal(n, s->m, "seed %u step %u t %d: Data %s, "
				      "want %s", run->seed, i, s->t, got, want);
			zassert_mem_equal(v, s->expect, s->m,
					  "seed %u step %u t %d: Data %s, want %s",
					  run->seed, i, s->t, got, want);
			break;
		}
		case G_PROTECT:
			mask = (uint32_t)s->data[0] | (uint32_t)s->data[1] << 8 |
			       (uint32_t)s->data[2] << 16 |
			       (uint32_t)s->data[3] << 24;
			break;
		case G_HEAR:
			radiant_act_shifting_hear_member(&core, now, s->data,
							 10 * (int64_t)s->a);
			break;
		case G_TRIM: {
			int t = radiant_act_shifting_front_trim(&core, now);

			zassert_equal((uint8_t)t, s->expect[0],
				      "seed %u step %u t %d: front trim %d, want %u",
				      run->seed, i, s->t, t, s->expect[0]);
			break;
		}
		case G_LINK:
			member.reachable = (s->a & 1u) != 0u;
			member.retrans = (s->a & 2u) != 0u;
			break;
		case G_RESULT:
			member.has[s->a] = true;
			member.state[s->a] = s->data[0];
			member.reason[s->a] = s->data[1];
			break;
		case G_SENT:
			hexs(got, member.log, member.nlog);
			hexs(want, s->expect, s->m);
			zassert_equal(member.nlog, s->m, "seed %u step %u t %d: the "
				      "member was sent %s, want %s", run->seed, i,
				      s->t, got, want);
			zassert_mem_equal(member.log, s->expect, s->m,
					  "seed %u step %u t %d: the member was "
					  "sent %s, want %s", run->seed, i, s->t,
					  got, want);
			member.nlog = 0;
			break;
		case G_PRIMARY:
			radiant_act_shifting_set_primary_slot(&core, s->a);
			break;
		case G_LEADER: {
			/* the 0x22 leader's fill (section 9): a = 1 with the
			 * other gear changer's pages of LEADER_MEMBER */
			static const uint8_t mp1[8] = { 1, 0, 1, 0xFF, 2, 0, 0, 0xFF };
			static const uint8_t mp2[8] = { 2, 0, 0x82, 3, 4, 5, 0xFF, 0 };
			struct radiant_act_shifting_leader l;
			uint8_t v[RADIANT_ACT_SHIFTING_LEADER_BYTES];

			radiant_act_shifting_leader(&core, s->a ? mp1 : NULL,
						    s->a ? mp2 : NULL, &l);
			radiant_act_shifting_leader_pack(&l, v);
			hexs(got, v, sizeof(v));
			hexs(want, s->expect, s->m);
			zassert_equal(s->m, sizeof(v), "seed %u step %u: leader "
				      "length %u", run->seed, i, s->m);
			zassert_mem_equal(v, s->expect, sizeof(v),
					  "seed %u step %u t %d: leader %s, want %s",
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
	zassert_equal(member.nlog, 0, "seed %u: the member was sent %u bytes "
		      "the model's was not", run->seed, member.nlog);
	zassert_equal(rp.next_draw, run->ndraws, "seed %u: %u of %u draws",
		      run->seed, rp.next_draw, run->ndraws);
	zassert_equal(core.dropped, 0, "seed %u: a core queue overflowed",
		      run->seed);
	zassert_equal(gc.dropped, 0, "seed %u: the kind dropped a procedure",
		      run->seed);
	if (ble) {
		zassert_equal(ecomp.dropped, 0, "seed %u: the BLE queue "
			      "overflowed", run->seed);
	}
}

ZTEST(shifting_parity, test_reference_transcripts)
{
	for (size_t i = 0; i < GP_RUNS; i++) {
		TC_PRINT("seed %u: %u steps, %u draws, flags %u\n",
			 gp_runs[i].seed, gp_runs[i].nsteps, gp_runs[i].ndraws,
			 gp_runs[i].flags);
		replay(&gp_runs[i]);
	}
}

ZTEST_SUITE(shifting_parity, NULL, NULL, NULL, NULL, NULL);
