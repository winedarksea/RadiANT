/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The reference model's brake transcripts (tools/ec_kind_parity.py brake,
 * the generated brake_parity_corpus.h) replayed against radiant_act_core
 * with radiant_act_brake.c: the same inputs at the same times, the same
 * random draws asked for in the same order, every message byte-equal to the
 * model's, and after every sensor call the same Brake Data notifications
 * and the same Data value.
 */
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_brake.h>
#include <radiant/radiant_act_core.h>

#include "brake_parity_corpus.h"

struct replay {
	const struct parity_run *run;
	uint16_t next_draw;
	bool draw_mismatch;
	uint16_t mismatch_at;
	uint8_t want_bits;
	uint8_t got_bits;
	int notifies;
	uint8_t note[RADIANT_ACT_BRAKE_DATA_MAX];
	size_t note_len;
};

static struct replay rp;
static struct radiant_act_core core;
static struct radiant_act_brake brake;

static uint32_t draw(void *user, uint8_t bits)
{
	struct replay *r = user;
	const struct parity_draw *d;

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

static void note(void *user, const uint8_t *v, size_t len)
{
	struct replay *r = user;

	r->notifies++;
	memcpy(r->note, v, len);
	r->note_len = len;
}

static const struct radiant_act_io IO = { .user = &rp, .random = draw };

static int64_t now;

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

	for (size_t i = 0; i < n; i++) {
		out[2 * i] = h[b[i] >> 4];
		out[2 * i + 1] = h[b[i] & 15];
	}
	out[2 * n] = 0;
}

static int effort_of(const struct parity_step *s)
{
	return s->n == 0u || s->data[0] == 0xFFu ? -1 : s->data[0];
}

static void replay(const struct parity_run *run)
{
	struct radiant_act_config cfg;
	char want[72];
	char got[72];
	int notes_before = 0;

	memset(&rp, 0, sizeof(rp));
	rp.run = run;
	now = 1000;
	if (run->device == 1u) {
		zassert_ok(radiant_act_brake_init(&brake, false,
						  RADIANT_ACT_BRAKE_DEMAND_SWITCH,
						  RADIANT_ACT_BRAKE_SRC_NONE,
						  RADIANT_ACT_BRAKE_SRC_NONE, 0));
	} else {
		zassert_ok(radiant_act_brake_init(&brake, true,
						  RADIANT_ACT_BRAKE_DEMAND_SWITCH,
						  RADIANT_ACT_BRAKE_ENGAGE_PRESSURE,
						  RADIANT_ACT_BRAKE_EFFORT_PRESSURE,
						  8000));
	}
	/* device 3: device 2 with its maker's ABS off by command (3.1) */
	brake.abs_off_by_command = run->device == 3u;
	brake.notify = note;
	brake.notify_user = &rp;
	radiant_act_config_defaults(&cfg, RADIANT_ACT_KIND_BRAKE);
	radiant_act_brake_configure(&brake, &cfg);
	cfg.position = run->device == 1u ? 0x0201u : 0x0101u; /* scheme 1 */
	cfg.x_auth = run->x_auth != 0;
	zassert_ok(radiant_act_core_init(&core, &cfg, &radiant_act_brake_ops,
					 &brake, &IO, now));
	for (uint16_t i = 0; i < run->nsteps; i++) {
		const struct parity_step *s = &run->steps[i];

		step_to(s->t);
		switch (s->op) {
		case P_RX:
			radiant_act_radiant_receive(&core, now, s->data, s->n);
			break;
		case P_MSG: {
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
		case P_STEP:
			break;
		case P_SLEEP:
			radiant_act_sleep(&core, now);
			break;
		case P_WAKE:
			radiant_act_wake(&core, now, s->a != 0);
			break;
		case P_POWER:
			radiant_act_power_loss(&core, now, s->a);
			break;
		case P_LOCK:
			radiant_act_lock_now(&core, RADIANT_ACT_LOCAL);
			break;
		case P_SENSOR:
			radiant_act_set_sensor(&core, now,
					       s->a == 0xFF ? -1 : (int8_t)s->a);
			break;
		case P_CONFIRM:
			radiant_act_confirm_stationary(&core, now);
			break;
		case P_BATTERY:
			radiant_act_set_battery(&core, s->a);
			break;
		case P_FAULT: {
			struct radiant_act_fault f = {
				.severity = s->data[0],
				.part = s->data[1],
				.failure = s->data[2],
				.maker_code = 0xFF,
			};

			radiant_act_raise_fault(&core, &f, true);
			break;
		}
		case P_CLEAR_FAULTS:
			radiant_act_clear_faults(&core);
			break;
		case P_PAIR: {
			int got_slot = radiant_act_pair_radiant(
				&core, now, s->data, RADIANT_ACT_ROUTE_APP,
				s->a, false);

			zassert_equal((uint8_t)got_slot, s->expect[0],
				      "seed %u step %u: pair %d", run->seed, i,
				      got_slot);
			break;
		}
		case P_LEVER:
			notes_before = rp.notifies;
			radiant_act_brake_lever(&core, now, s->a != 0, effort_of(s));
			break;
		case P_ENGAGE:
			notes_before = rp.notifies;
			radiant_act_brake_engage(&core, now, s->a != 0, effort_of(s));
			break;
		case P_APPLY:
			notes_before = rp.notifies;
			radiant_act_brake_apply(&core, now, s->a != 0, effort_of(s));
			break;
		case P_SENSOR_OK:
			notes_before = rp.notifies;
			radiant_act_brake_engagement_sensor(&core, now, s->a != 0,
							    s->data[0] != 0u);
			break;
		case P_ABS_CYCLE:
			notes_before = rp.notifies;
			radiant_act_brake_abs_cycle(&core, now);
			break;
		case P_ABS_END:
			notes_before = rp.notifies;
			radiant_act_brake_abs_end(&core, now);
			break;
		case P_WHEEL_LIFT:
			notes_before = rp.notifies;
			radiant_act_brake_wheel_lift(&core);
			break;
		case P_DATA: {
			uint8_t v[RADIANT_ACT_BRAKE_DATA_MAX];
			int n = radiant_act_brake_data(&core, v, sizeof(v));

			zassert_equal(rp.notifies - notes_before, s->a,
				      "seed %u step %u: %d notifications, want %u",
				      run->seed, i, rp.notifies - notes_before, s->a);
			zassert_equal(n, s->n, "seed %u step %u: Data length",
				      run->seed, i);
			hexs(want, s->data, s->n);
			hexs(got, v, (size_t)n);
			zassert_mem_equal(v, s->data, s->n,
					  "seed %u step %u: Data %s, want %s",
					  run->seed, i, got, want);
			if (s->a != 0u) {
				zassert_equal(rp.note_len, s->m);
				zassert_mem_equal(rp.note, s->expect, s->m,
						  "seed %u step %u: notified",
						  run->seed, i);
			}
			break;
		}
		default:
			zassert_unreachable("op %u", s->op);
		}
		zassert_false(rp.draw_mismatch,
			      "seed %u step %u: draw %u asked %u bits, the model "
			      "%u", run->seed, i, rp.mismatch_at, rp.got_bits,
			      rp.want_bits);
	}
	zassert_equal(rp.next_draw, run->ndraws, "seed %u: %u of %u draws",
		      run->seed, rp.next_draw, run->ndraws);
	zassert_equal(core.dropped, 0, "seed %u: a queue overflowed",
		      run->seed);
	zassert_equal(brake.sum_dropped, 0, "seed %u: summaries dropped",
		      run->seed);
}

ZTEST(act_brake_parity, test_reference_transcripts)
{
	for (size_t i = 0; i < PARITY_RUNS; i++) {
		TC_PRINT("seed %u: device %u, %u steps, %u draws, X_AUTH %u\n",
			 parity_runs[i].seed, parity_runs[i].device,
			 parity_runs[i].nsteps, parity_runs[i].ndraws,
			 parity_runs[i].x_auth);
		replay(&parity_runs[i]);
	}
}

ZTEST_SUITE(act_brake_parity, NULL, NULL, NULL, NULL, NULL);
