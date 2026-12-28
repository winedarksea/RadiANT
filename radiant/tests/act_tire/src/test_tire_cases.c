/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The tire against future-components section 5 through the BLE Control
 * Point, one case at a time: the target cases and the order of checks of
 * 5.6, the safety rules of 5.8, Maintain (5.7), presets and parameters
 * (5.4, 5.11), the pages (5.10) and the owner-pending rules the reference
 * model follows. Several tests re-state a scenario of
 * tests/vectors/ecomp/traces/tire.json (named in each) on the C.
 */
#include <string.h>

#include <zephyr/ztest.h>

#include "fixture.h"
#include "../../act_rx_sweep.h"

#define S(x) RADIANT_ACT_##x
#define R(x) RADIANT_ACT_R_##x

#define EXPECT(p, st, rs) expect_rs((p), (st), (rs), __LINE__)

static void expect_rs(const struct radiant_act_proc *p, uint8_t st, uint8_t rs,
		      int line)
{
	zassert_equal(p->state, st, "line %d: state %u reason %u, want %u %u",
		      line, p->state, p->reason, st, rs);
	zassert_equal(p->reason, rs, "line %d: state %u reason %u, want %u %u",
		      line, p->state, p->reason, st, rs);
}

static struct radiant_act_tire *tire(void)
{
	return &tf.tire;
}

static void measure(int32_t p)
{
	radiant_act_tire_measure(&tf.core, tf.now, p, true);
}

static void kind_param(uint8_t pid, int64_t v)
{
	zassert_ok(radiant_act_tire_set_param(&tf.core, pid, v, true));
}

static int count_events(uint8_t code)
{
	int n = 0;

	for (uint8_t i = 0; i < tf.core.ring_n; i++) {
		struct radiant_act_p34 ev;

		radiant_act_p34_decode(
			tf.core.ring[(tf.core.ring_head + i) %
				     RADIANT_ACT_EVENT_RING], &ev);
		n += ev.code == code;
	}
	return n;
}

static bool has_fault(uint8_t sev, uint8_t part, uint8_t failure)
{
	for (uint8_t i = 0; i < tf.core.nfaults; i++) {
		if (tf.core.faults[i].severity == sev &&
		    tf.core.faults[i].part == part &&
		    tf.core.faults[i].failure == failure) {
			return true;
		}
	}
	return false;
}

static struct radiant_act_tire_p1 p1(void)
{
	uint8_t raw[8];
	struct radiant_act_tire_p1 p;

	tf_page(1, raw);
	zassert_ok(radiant_act_tire_p1_decode(raw, &p));
	return p;
}

/* The newest event `code`'s data: true if there is one. */
static bool last_event(uint8_t code, uint8_t data[4])
{
	bool found = false;

	for (uint8_t i = 0; i < tf.core.ring_n; i++) {
		struct radiant_act_p34 ev;

		radiant_act_p34_decode(
			tf.core.ring[(tf.core.ring_head + i) %
				     RADIANT_ACT_EVENT_RING], &ev);
		if (ev.code == code) {
			memcpy(data, ev.data, 4);
			found = true;
		}
	}
	return found;
}

static void tire_before(void *f)
{
	ARG_UNUSED(f);
	tf_init(5, NULL);
}

/* Trace "device 5": both directions, the reservoir page, a static-only
 * reading after the settle time (5.8 rule 7). */
ZTEST(tire_cases, test_device5_static_settle)
{
	uint8_t ev[4];
	struct radiant_act_proc *up;
	struct radiant_act_proc *down;

	tf_control();
	up = tf_set_pressure(4000, 0xFF);
	EXPECT(up, S(EXECUTING), R(NONE));
	zassert_equal(p1().target, 4000);
	zassert_equal(radiant_act_tire_activity(&tf.core),
		      RADIANT_ACT_TIRE_INFLATING);
	tf_advance(10500);
	/* there, but a static-only device verifies after the settle time */
	EXPECT(up, S(EXECUTING), R(NONE));
	zassert_equal(radiant_act_tire_pressure(&tf.core), 4000);
	zassert_equal(radiant_act_tire_activity(&tf.core),
		      RADIANT_ACT_TIRE_MEASURING);
	tf_advance(2000);
	EXPECT(up, S(COMPLETED), S(BASIS_MEASURED));
	zassert_equal(p1().pressure, 4000);
	/* 5.14 event 16: from 3000, to 4000 */
	zassert_true(last_event(RADIANT_ACT_TIRE_EV_COMPLETED, ev));
	zassert_mem_equal(ev, ((uint8_t[]){ 0xB8, 0x0B, 0xA0, 0x0F }), 4);
	zassert_true(p1().target_set);
	down = tf_set_pressure(2000, 0xFF);
	EXPECT(down, S(EXECUTING), R(NONE));
	zassert_equal(radiant_act_tire_activity(&tf.core),
		      RADIANT_ACT_TIRE_DEFLATING);
	tf_advance(13000);
	EXPECT(down, S(COMPLETED), S(BASIS_MEASURED));
	/* finer than tolerance from where it is */
	EXPECT(tf_set_pressure(2003, 0xFF), S(COMPLETED), S(BASIS_ALREADY));
}

/* Progress and time remaining (page 33 bytes): 3000 -> 3500 hPa at
 * 100 hPa/s. */
ZTEST(tire_cases, test_progress_and_remaining)
{
	struct radiant_act_proc *p;

	tf_control();
	p = tf_set_pressure(3500, 0xFF);
	EXPECT(p, S(EXECUTING), R(NONE));
	zassert_equal(p->progress, 0);
	zassert_equal(p->remaining, 5, "remaining %u s", p->remaining);
	tf_advance(2000);
	zassert_equal(radiant_act_tire_pressure(&tf.core), 3200);
	/* the model's int(): 199.5 of 500 hPa is 39 % */
	zassert_true(p->progress >= 39 && p->progress <= 40, "progress %u",
		     p->progress);
	tf_advance(3000);
	/* there and settling; the model leaves the last tick's figure */
	EXPECT(p, S(EXECUTING), R(NONE));
	zassert_true(p->progress >= 99, "progress %u", p->progress);
	/* verified 2 s after the tick that got there */
	tf_advance(2100);
	EXPECT(p, S(COMPLETED), S(BASIS_MEASURED));
}

/* Trace "the order of checks" on device 7 (deflate only), plus the
 * battery at check 4. */
ZTEST(tire_cases, test_order_of_checks)
{
	struct radiant_act_proc *p;

	tf_init_unset(7);
	tf_control();
	kind_param(RADIANT_ACT_TIRE_P_INST_CEILING, 6000);
	/* 2: installation limits not set, before the range */
	EXPECT(tf_set_pressure(9000, 0xFF), S(BLOCKED), R(NOT_CONFIGURED));
	{
		uint8_t raw[8];
		struct radiant_act_tire_p3 p3;

		tf_page(3, raw);
		zassert_ok(radiant_act_tire_p3_decode(raw, &p3));
		zassert_equal(p3.floor, 0xFFFE);
		zassert_equal(p3.ceiling, 0xFFFE);
	}
	kind_param(RADIANT_ACT_TIRE_P_INST_FLOOR, 1500);
	/* 3: out of range, never clamped; 5.14 event 21 (target 9000, the
	 * ceiling 6000 it crossed) */
	EXPECT(tf_set_pressure(9000, 0xFF), S(REJECTED), R(OUT_OF_RANGE));
	zassert_false(tire()->has_target);
	{
		uint8_t ev[4];

		zassert_true(last_event(RADIANT_ACT_TIRE_EV_REFUSED_BY_LIMIT, ev));
		zassert_mem_equal(ev, ((uint8_t[]){ 0x28, 0x23, 0x70, 0x17 }), 4);
	}
	/* 5: an invalid reading */
	radiant_act_tire_measure(&tf.core, tf.now, -1, false);
	EXPECT(tf_set_pressure(3520, 0xFF), S(BLOCKED),
	       R(MEASUREMENT_STALE));
	/* 5.3: no valid reading and no fault raised: unavailable */
	zassert_equal(p1().validity, RADIANT_ACT_TIRE_V_UNAVAILABLE);
	measure(3500);
	/* 6 before 7: inside the tolerance, a deflate-only device completes */
	EXPECT(tf_set_pressure(3520, 0xFF), S(COMPLETED), S(BASIS_ALREADY));
	/* 7: direction */
	EXPECT(tf_set_pressure(3600, 0xFF), S(REJECTED), R(DIRECTION));
	EXPECT(tf_step(1), S(REJECTED), R(DIRECTION));
	/* 4 after 3: a critical battery blocks what is in range (owner
	 * ruling 44: a low one is a warning) */
	radiant_act_set_battery(&tf.core, 4);
	EXPECT(tf_set_pressure(9000, 0xFF), S(REJECTED), R(OUT_OF_RANGE));
	EXPECT(tf_set_pressure(3000, 0xFF), S(BLOCKED), R(BATTERY));
	radiant_act_set_battery(&tf.core, 80);
	measure(3500);
	p = tf_set_pressure(3000, 0xFF);
	EXPECT(p, S(EXECUTING), R(NONE));
	tf_advance(10500);
	EXPECT(p, S(COMPLETED), S(BASIS_MEASURED));
}

/* 5.6: a target finer than the resolution is taken at the nearest step
 * (half to even, as the model rounds). */
ZTEST(tire_cases, test_resolution)
{
	tf_control();
	EXPECT(tf_set_pressure(3504, 0xFF), S(EXECUTING), R(NONE));
	zassert_equal(tire()->target, 3500);
	EXPECT(tf_set_pressure(3516, 0xFF), S(EXECUTING), R(NONE));
	zassert_equal(tire()->target, 3520);
	zassert_equal(p1().target, 3520);
}

/* 5.8 rule 2: at most the maximum change per command. */
ZTEST(tire_cases, test_max_change)
{
	tf_control();
	kind_param(RADIANT_ACT_TIRE_P_MAX_CHANGE, 200);
	EXPECT(tf_set_pressure(3500, 0xFF), S(REJECTED), R(OUT_OF_RANGE));
	EXPECT(tf_set_pressure(3200, 0xFF), S(EXECUTING), R(NONE));
}

/* Trace "device 6": pending while waiting for wheel speed (5.8 rule 8),
 * then running; expired when the speed never comes, the earlier target
 * kept. */
ZTEST(tire_cases, test_device6_wheel_speed)
{
	struct radiant_act_proc *p;

	tf_init(6, NULL);
	tf_control();
	EXPECT(tf_param(RADIANT_ACT_P_DEFAULT_MAX_AGE, 500), S(COMPLETED), 0);
	p = tf_set_pressure(2700, 0xFF);
	EXPECT(p, S(PENDING), R(WAIT_WHEEL_SPEED));
	zassert_equal(radiant_act_tire_activity(&tf.core),
		      RADIANT_ACT_TIRE_PENDING);
	tf_advance(2000);
	EXPECT(p, S(PENDING), R(WAIT_WHEEL_SPEED));
	radiant_act_tire_set_wheel_speed(&tf.core, 40);
	tf_advance(100);
	EXPECT(p, S(EXECUTING), R(NONE));
	tf_advance(10500);
	EXPECT(p, S(COMPLETED), S(BASIS_MEASURED));
	zassert_equal(radiant_act_tire_pressure(&tf.core), 2700);
	radiant_act_tire_set_wheel_speed(&tf.core, 0);
	measure(-1);
	p = tf_set_pressure(3000, 0xFF);
	EXPECT(p, S(PENDING), R(WAIT_WHEEL_SPEED));
	tf_advance(5100);
	EXPECT(p, S(EXPIRED), R(NONE));
	/* expired, never started: the tire rests where it is, and the target
	 * it would have replaced is not put back (owner ruling 2026-12-19,
	 * 5.6) */
	zassert_false(tire()->has_target);
	zassert_false(tire()->target_set);
	zassert_equal(p1().target, 0xFFFF);
	EXPECT(tf_set_pressure(2000, 0xFF), S(REJECTED), R(DIRECTION));
	EXPECT(tf_step(-1), S(REJECTED), R(DIRECTION));
}

/* Trace "a tire STEP after the pressure drifted": the base is the
 * pressure, presses stack on a running change. */
ZTEST(tire_cases, test_step_base)
{
	struct radiant_act_proc *set;
	struct radiant_act_proc *step;
	struct radiant_act_proc *stack;

	tf_control();
	set = tf_set_pressure(3500, 0xFF);
	tf_advance(8000);
	EXPECT(set, S(COMPLETED), S(BASIS_MEASURED));
	measure(3200);
	step = tf_step(1);
	EXPECT(step, S(EXECUTING), R(NONE));
	zassert_equal(p1().pressure, 3200);
	zassert_equal(p1().target, 3300);
	stack = tf_step(1);
	EXPECT(stack, S(EXECUTING), R(NONE));
	EXPECT(step, S(SUPERSEDED), R(NONE));
	zassert_equal(tire()->target, 3400);
	tf_advance(5000);
	EXPECT(stack, S(COMPLETED), S(BASIS_MEASURED));
	zassert_equal(radiant_act_tire_pressure(&tf.core), 3400);
	/* idle and stale: no base */
	tf_advance(11000);
	EXPECT(tf_step(-1), S(BLOCKED), R(MEASUREMENT_STALE));
	/* the configured steps differ up and down */
	measure(3400);
	kind_param(RADIANT_ACT_TIRE_P_STEP_DOWN, 150);
	EXPECT(tf_step(-1), S(EXECUTING), R(NONE));
	zassert_equal(tire()->target, 3250, "target %d", tire()->target);
}

/* A duplicate relative command (same request sequence) runs once. */
ZTEST(tire_cases, test_duplicate_step)
{
	static const uint8_t step[] = { RADIANT_ACT_OP_STEP, 0x41, 1 };
	struct radiant_act_proc *p;

	tf_control();
	zassert_equal(tf_write(step, sizeof(step)), RADIANT_BLE_ECOMP_ATT_OK);
	p = tf_last();
	EXPECT(p, S(EXECUTING), R(NONE));
	zassert_equal(tire()->target, 3100);
	zassert_equal(tf_write(step, sizeof(step)), RADIANT_BLE_ECOMP_ATT_OK);
	zassert_equal(tf_last(), p);
	EXPECT(p, S(EXECUTING), R(NONE));
	zassert_equal(tire()->target, 3100);
	tf_advance(3500);
	EXPECT(p, S(COMPLETED), S(BASIS_MEASURED));
}

/* Supersession: a new target during a change applies from the current
 * state. */
ZTEST(tire_cases, test_supersession)
{
	struct radiant_act_proc *a;
	struct radiant_act_proc *b;

	tf_control();
	a = tf_set_pressure(4000, 0xFF);
	tf_advance(1000);
	b = tf_set_pressure(2500, 0x22);
	EXPECT(a, S(SUPERSEDED), R(NONE));
	EXPECT(b, S(EXECUTING), R(NONE));
	zassert_equal(radiant_act_tire_activity(&tf.core),
		      RADIANT_ACT_TIRE_DEFLATING);
	tf_advance(5000);
	EXPECT(b, S(COMPLETED), S(BASIS_MEASURED));
	zassert_equal(radiant_act_tire_pressure(&tf.core), 2500);
}

/* Trace "CANCEL in Maintain mode": the pressure reached becomes the
 * setpoint; nothing tops it back up. */
ZTEST(tire_cases, test_cancel_in_maintain)
{
	struct radiant_act_proc *p;
	struct radiant_act_proc *m;
	int autos;

	tf_control();
	p = tf_set_pressure(4000, 0xFF);
	tf_advance(13000);
	EXPECT(p, S(COMPLETED), S(BASIS_MEASURED));
	zassert_equal(tf_mode(RADIANT_ACT_TIRE_MAINTAIN)->state, S(COMPLETED));
	zassert_equal(tf.core.mode, RADIANT_ACT_TIRE_MAINTAIN);
	measure(3900);
	tf_advance(100);
	zassert_equal(count_events(S(EV_AUTOMATIC_CHANGE)), 1);
	m = radiant_act_motion(&tf.core);
	zassert_not_null(m);
	zassert_equal(m->state, S(EXECUTING));
	zassert_equal(tire()->target, 4000);
	tf_advance(200);
	EXPECT(tf_cmd1(RADIANT_ACT_OP_CANCEL), S(COMPLETED), 0);
	zassert_true(tire()->target >= 3920 && tire()->target <= 3940,
		     "target %d", tire()->target);
	autos = count_events(S(EV_AUTOMATIC_CHANGE));
	tf_advance(5000);
	zassert_true(radiant_act_tire_pressure(&tf.core) >= 3920 &&
		     radiant_act_tire_pressure(&tf.core) <= 3940);
	zassert_equal(count_events(S(EV_AUTOMATIC_CHANGE)), autos);
	/* in Maintain, STEP steps from the setpoint */
	EXPECT(tf_step(1), S(EXECUTING), R(NONE));
	zassert_true(tire()->target >= 4020 && tire()->target <= 4040,
		     "target %d", tire()->target);
}

/* Maintain: only an inflate-capable device takes it (5.7). */
ZTEST(tire_cases, test_maintain_needs_inflate)
{
	tf_init(7, NULL);
	tf_control();
	EXPECT(tf_mode(RADIANT_ACT_TIRE_MAINTAIN), S(REJECTED),
	       R(NOT_SUPPORTED));
	zassert_equal(tf_mode(RADIANT_ACT_MODE_SERVICE)->state, S(COMPLETED));
}

/* Maintain's guards (5.8 rules 5, 8 and the pump's heat and reservoir):
 * no top-up while any applies; one when they clear. */
ZTEST(tire_cases, test_maintain_guards)
{
	tf_control();
	EXPECT(tf_set_pressure(3000, 0xFF), S(COMPLETED), S(BASIS_ALREADY));
	zassert_equal(tf_mode(RADIANT_ACT_TIRE_MAINTAIN)->state, S(COMPLETED));
	radiant_act_tire_set_too_hot(&tf.core, true);
	measure(2900);
	tf_advance(100);
	zassert_is_null(radiant_act_motion(&tf.core));
	radiant_act_tire_set_too_hot(&tf.core, false);
	radiant_act_tire_set_reservoir_empty(&tf.core, true);
	tf_advance(100);
	zassert_is_null(radiant_act_motion(&tf.core));
	radiant_act_tire_set_reservoir_empty(&tf.core, false);
	tf_advance(100);
	zassert_not_null(radiant_act_motion(&tf.core));
	zassert_equal(count_events(S(EV_AUTOMATIC_CHANGE)), 1);
	tf_advance(4000);
	zassert_equal(radiant_act_tire_pressure(&tf.core), 3000);
}

/* A wheel-driven pump in Maintain waits for its wheel speed. */
ZTEST(tire_cases, test_maintain_wheel_speed)
{
	tf_init(6, NULL);
	tf_control();
	EXPECT(tf_set_pressure(2500, 0xFF), S(COMPLETED), S(BASIS_ALREADY));
	zassert_equal(tf_mode(RADIANT_ACT_TIRE_MAINTAIN)->state, S(COMPLETED));
	measure(2400);
	tf_advance(100);
	zassert_is_null(radiant_act_motion(&tf.core));
	radiant_act_tire_set_wheel_speed(&tf.core, 40);
	tf_advance(100);
	zassert_not_null(radiant_act_motion(&tf.core));
}

/* OWNER-PENDING (a failed Maintain top-up drops the setpoint): the
 * model's rule, and target set cleared with it. */
ZTEST(tire_cases, test_maintain_failed_top_up)
{
	struct radiant_act_proc *m;

	tf_control();
	EXPECT(tf_set_pressure(3000, 0xFF), S(COMPLETED), S(BASIS_ALREADY));
	zassert_equal(tf_mode(RADIANT_ACT_TIRE_MAINTAIN)->state, S(COMPLETED));
	measure(2900);
	tf_advance(100);
	m = radiant_act_motion(&tf.core);
	zassert_not_null(m);
	zassert_true(m->internal);
	radiant_act_tire_measure(&tf.core, tf.now, -1, false);
	EXPECT(m, S(FAILED), R(SENSOR));
	zassert_false(tire()->has_target);
	zassert_false(p1().target_set);
	zassert_equal(p1().target, 0xFFFF);
	radiant_act_clear_faults(&tf.core);
	measure(2700);
	tf_advance(1000);
	zassert_is_null(radiant_act_motion(&tf.core));
}

/* Trace "a pump that pauses to cool": executing too hot, then on; a
 * pause past the execution limit fails too hot; a start while hot waits
 * pending. */
ZTEST(tire_cases, test_too_hot)
{
	struct radiant_act_proc *up;
	struct radiant_act_proc *hot;

	tf_control();
	up = tf_set_pressure(4000, 0xFF);
	tf_advance(3000);
	radiant_act_tire_set_too_hot(&tf.core, true);
	tf_advance(100);
	EXPECT(up, S(EXECUTING), R(TOO_HOT));
	tf_advance(3000);
	zassert_true(radiant_act_tire_pressure(&tf.core) >= 3290 &&
		     radiant_act_tire_pressure(&tf.core) <= 3320);
	radiant_act_tire_set_too_hot(&tf.core, false);
	tf_advance(100);
	EXPECT(up, S(EXECUTING), R(NONE));
	tf_advance(10000);
	EXPECT(up, S(COMPLETED), S(BASIS_MEASURED));
	hot = tf_set_pressure(3000, 0xFF);
	EXPECT(hot, S(EXECUTING), R(NONE));
	radiant_act_tire_set_too_hot(&tf.core, true);
	kind_param(RADIANT_ACT_TIRE_P_EXEC_LIMIT, 5);
	tf_advance(100);
	EXPECT(hot, S(EXECUTING), R(TOO_HOT));
	tf_advance(5000);
	EXPECT(hot, S(FAILED), R(TOO_HOT));
	/* R11 (owner ruling 2026-12-19): a failed change rests, no target
	 * restored */
	zassert_false(tire()->has_target);
	zassert_false(tire()->target_set);
	measure(-1);
	EXPECT(tf_set_pressure(3000, 0xFF), S(PENDING), R(TOO_HOT));
}

/* 5.6: a change past its execution limit fails timeout. */
ZTEST(tire_cases, test_execution_limit)
{
	struct radiant_act_proc *p;

	tf_init(6, NULL);
	tf_control();
	radiant_act_tire_set_wheel_speed(&tf.core, 40);
	kind_param(RADIANT_ACT_TIRE_P_EXEC_LIMIT, 2);
	p = tf_set_pressure(3000, 0xFF);
	EXPECT(p, S(EXECUTING), R(NONE));
	tf_advance(1900);
	EXPECT(p, S(EXECUTING), R(NONE));
	tf_advance(200);
	EXPECT(p, S(FAILED), R(TIMEOUT));
	/* the tire rests where it is (owner ruling 2026-12-19, 5.6) */
	zassert_false(tire()->has_target);
	zassert_false(tire()->target_set);
	/* valves closed: the pressure stays where it got to */
	{
		uint16_t at = radiant_act_tire_pressure(&tf.core);

		tf_advance(1000);
		zassert_equal(radiant_act_tire_pressure(&tf.core), at);
	}
}

/* Trace "a sensor that fails mid-change; a stale reading; an empty
 * reservoir". */
ZTEST(tire_cases, test_sensor_stale_reservoir)
{
	struct radiant_act_proc *p;
	struct radiant_act_tire_p1 s;

	tf_control();
	p = tf_set_pressure(4000, 0xFF);
	tf_advance(2000);
	radiant_act_tire_measure(&tf.core, tf.now, -1, false);
	EXPECT(p, S(FAILED), R(SENSOR));
	zassert_true(has_fault(RADIANT_ACT_TIRE_FAULT_SENSOR_SEV,
			       RADIANT_ACT_TIRE_FAULT_SENSOR_PART,
			       RADIANT_ACT_TIRE_FAULT_SENSOR_FAIL));
	s = p1();
	/* 5.3: the sensor fault raised: faulted */
	zassert_equal(s.validity, RADIANT_ACT_TIRE_V_FAULTED);
	zassert_true(s.fault);
	zassert_false(s.target_set);
	measure(3200);
	radiant_act_clear_faults(&tf.core);
	zassert_equal(tf.core.nfaults, 0);
	tf_advance(11000);
	EXPECT(tf_set_pressure(4000, 0xFF), S(BLOCKED), R(MEASUREMENT_STALE));
	/* a valid reading grown old is still valid on page 1: its age goes on
	 * page 2 (triage 2026-12-19) */
	zassert_equal(p1().validity, RADIANT_ACT_TIRE_V_VALID);
	measure(3200);
	p = tf_set_pressure(4000, 0xFF);
	tf_advance(1000);
	radiant_act_tire_set_reservoir_empty(&tf.core, true);
	tf_advance(100);
	EXPECT(p, S(FAILED), R(RESERVOIR_EMPTY));
	zassert_true(radiant_act_tire_pressure(&tf.core) >= 3290 &&
		     radiant_act_tire_pressure(&tf.core) <= 3320);
}

/* Trace "a leak faster than the threshold" (5.8 rule 6): the leak event
 * 17 and fault (degraded, other, leaking); a loss that outruns the pump
 * keeps it inflating for the leak effort (owner ruling 2026-12-19, 120 s by
 * default, past the execution limit), then the change fails *leak* with
 * event 18 and the tire rests; a slow leak raises nothing. */
ZTEST(tire_cases, test_leak)
{
	struct radiant_act_proc *p;

	zassert_equal(tf.cfg.features, 9371717u);
	zassert_equal(tf.tc.leak_effort_s, 120);
	tf_control();
	p = tf_set_pressure(4000, 0xFF);
	EXPECT(p, S(EXECUTING), R(NONE));
	tf_advance(1000);
	radiant_act_tire_set_leak(&tf.core, 1500);
	tf_advance(100);
	EXPECT(p, S(EXECUTING), R(NONE));
	zassert_equal(count_events(RADIANT_ACT_TIRE_EV_PUNCTURE), 0);
	tf_advance(119800);
	EXPECT(p, S(EXECUTING), R(NONE));
	tf_advance(200);
	EXPECT(p, S(FAILED), R(LEAK));
	zassert_equal(count_events(RADIANT_ACT_TIRE_EV_PUNCTURE), 1);
	zassert_false(tire()->has_target);
	zassert_equal(count_events(RADIANT_ACT_TIRE_EV_LEAK), 1);
	zassert_true(count_events(S(EV_FAULT_RAISED)) >= 1);
	zassert_true(has_fault(RADIANT_ACT_TIRE_FAULT_LEAK_SEV,
			       RADIANT_ACT_TIRE_FAULT_LEAK_PART,
			       RADIANT_ACT_TIRE_FAULT_LEAK_FAIL));
	zassert_equal(tf.core.mode, RADIANT_ACT_MODE_MANUAL);
	zassert_false(tire()->target_set);
	/* two minutes on: the bike is still at rest (the stationary hold is
	 * 60 s) and the tire pumped back by hand, so the refusal is the
	 * fault's */
	radiant_act_tire_set_leak(&tf.core, 0);
	measure(2900);
	radiant_act_confirm_stationary(&tf.core, tf.now);
	EXPECT(tf_set_pressure(3000, 0xFF), S(BLOCKED), R(FAULT));
	/* the event and fault are raised once */
	tf_advance(1000);
	zassert_equal(count_events(RADIANT_ACT_TIRE_EV_LEAK), 1);
}

/* Gauge pressure: a tire leaks down to ambient, never below 0. */
ZTEST(tire_cases, test_leak_to_ambient)
{
	radiant_act_tire_set_leak(&tf.core, 2500);
	tf_advance(13000);
	zassert_equal(radiant_act_tire_pressure(&tf.core), 0);
	zassert_equal(p1().pressure, 0);
}

ZTEST(tire_cases, test_slow_leak)
{
	uint16_t before;

	before = radiant_act_tire_pressure(&tf.core);
	/* 1 hPa/s = 600 in 0.1 hPa/min, under the default 1000 */
	radiant_act_tire_set_leak(&tf.core, 10);
	tf_advance(2000);
	zassert_equal(radiant_act_tire_pressure(&tf.core), before - 2);
	zassert_equal(count_events(RADIANT_ACT_TIRE_EV_LEAK), 0);
	zassert_equal(tf.core.nfaults, 0);
	/* a lower threshold (parameter 27) makes it a leak */
	kind_param(RADIANT_ACT_TIRE_P_LEAK, 500);
	tf_advance(100);
	zassert_equal(count_events(RADIANT_ACT_TIRE_EV_LEAK), 1);
}

/* 5.8 rule 5: low battery stops a change (failed: battery), the target
 * becomes the pressure; new changes are blocked once the battery is
 * critical (owner ruling 44: until then a low battery is a warning). */
ZTEST(tire_cases, test_low_battery)
{
	struct radiant_act_proc *p;

	tf_control();
	p = tf_set_pressure(4000, 0xFF);
	tf_advance(1000);
	radiant_act_set_battery(&tf.core, 5);
	EXPECT(p, S(FAILED), R(BATTERY));
	zassert_equal(tire()->target, 3100);
	radiant_act_set_battery(&tf.core, 4);
	EXPECT(tf_set_pressure(3500, 0xFF), S(BLOCKED), R(BATTERY));
	/* HOLD passes only check 1: always obeyed */
	EXPECT(tf_cmd1(RADIANT_ACT_OP_HOLD), S(COMPLETED), 0);
}

/* Owner ruling 44: the tire's HOLD runs once when the battery becomes low
 * ("rest where it is"); a later rider command at low overrides it, and the
 * next reading of the same level does not stop it. A critical battery
 * stops it (the HOLD again) and refuses the next; HOLD, the safe state,
 * is still obeyed. */
ZTEST(tire_cases, test_r44_rider_overrides_the_low_hold)
{
	struct radiant_act_proc *p;

	tf_control();
	p = tf_set_pressure(4000, 0xFF);
	tf_advance(1000);
	radiant_act_set_battery(&tf.core, 8);
	EXPECT(p, S(FAILED), R(BATTERY));
	zassert_equal(tire()->target, 3100);
	p = tf_set_pressure(4000, 0xFF);
	EXPECT(p, S(EXECUTING), R(NONE));
	zassert_equal(tire()->target, 4000);
	tf_advance(500);
	radiant_act_set_battery(&tf.core, 8);   /* the same level: goes on */
	EXPECT(p, S(EXECUTING), R(NONE));
	radiant_act_set_battery(&tf.core, 3);
	EXPECT(p, S(FAILED), R(BATTERY));
	EXPECT(tf_set_pressure(4000, 0xFF), S(BLOCKED), R(BATTERY));
	EXPECT(tf_cmd1(RADIANT_ACT_OP_HOLD), S(COMPLETED), 0);
}

/* Owner ruling 43: the low-battery HOLD runs when the level is reached
 * (low, then critical), not at every reading of it. */
ZTEST(tire_cases, test_r43_hold_when_the_level_is_reached)
{
	int32_t held;

	tf_control();
	(void)tf_set_pressure(4000, 0xFF);
	tf_advance(500);
	radiant_act_set_battery(&tf.core, 8);
	held = tire()->target;
	measure(held - 300);
	radiant_act_set_battery(&tf.core, 8);   /* the same level: nothing */
	zassert_equal(tire()->target, held);
	radiant_act_set_battery(&tf.core, 3);   /* critical: HOLD again */
	zassert_equal(tire()->target, held - 300);
}

/* HOLD and STOP: valves closed, the target the last valid pressure;
 * obeyed with a stale reading. */
ZTEST(tire_cases, test_hold)
{
	struct radiant_act_proc *p;

	tf_control();
	p = tf_set_pressure(4000, 0xFF);
	tf_advance(1000);
	EXPECT(tf_cmd1(RADIANT_ACT_OP_HOLD), S(COMPLETED), 0);
	EXPECT(p, S(CANCELLED), R(NONE));
	zassert_equal(tire()->target, 3100);
	tf_advance(1000);
	zassert_equal(radiant_act_tire_pressure(&tf.core), 3100);
	tf_advance(11000);
	EXPECT(tf_cmd1(RADIANT_ACT_OP_STOP), S(COMPLETED), 0);
	EXPECT(tf_cmd1(RADIANT_ACT_OP_CANCEL), S(COMPLETED), 0);
}

/* Presets (parameter 29, a list) and APPLY_PRESET. */
ZTEST(tire_cases, test_presets)
{
	tf_control();
	EXPECT(tf_list(RADIANT_ACT_TIRE_P_PRESETS, 1, 4000), S(COMPLETED), 0);
	EXPECT(tf_preset(1), S(EXECUTING), R(NONE));
	zassert_equal(tire()->target, 4000);
	EXPECT(tf_preset(2), S(REJECTED), R(OUT_OF_RANGE));
	/* a stored preset outside the limits is still range-checked */
	EXPECT(tf_list(RADIANT_ACT_TIRE_P_PRESETS, 3, 7000), S(COMPLETED), 0);
	EXPECT(tf_preset(3), S(REJECTED), R(OUT_OF_RANGE));
}

/* 5.4: installation limits inside the hardware's, operating inside the
 * installation's, floor not above ceiling; the effective limits. */
ZTEST(tire_cases, test_limit_parameters)
{
	int64_t lo;
	int64_t hi;

	tf_control();
	EXPECT(tf_param(RADIANT_ACT_TIRE_P_INST_FLOOR, 400), S(REJECTED),
	       R(OUT_OF_RANGE));
	EXPECT(tf_param(RADIANT_ACT_TIRE_P_INST_FLOOR, 7000), S(REJECTED),
	       R(OUT_OF_RANGE));
	EXPECT(tf_param(RADIANT_ACT_TIRE_P_OP_FLOOR, 1000), S(REJECTED),
	       R(OUT_OF_RANGE));
	EXPECT(tf_param(RADIANT_ACT_TIRE_P_OP_FLOOR, 2000), S(COMPLETED), 0);
	/* 5.14 event 22 on an installation limit, not an operating one */
	zassert_equal(count_events(RADIANT_ACT_TIRE_EV_LIMITS_CHANGED), 0);
	EXPECT(tf_param(RADIANT_ACT_TIRE_P_INST_FLOOR, 1600), S(COMPLETED), 0);
	{
		uint8_t ev[4];

		zassert_true(last_event(RADIANT_ACT_TIRE_EV_LIMITS_CHANGED, ev));
		zassert_mem_equal(ev, ((uint8_t[]){ 0x40, 0x06, 0x70, 0x17 }), 4);
	}
	EXPECT(tf_param(RADIANT_ACT_TIRE_P_OP_CEILING, 5000), S(COMPLETED), 0);
	zassert_true(radiant_act_tire_limits(&tf.core, &lo, &hi));
	zassert_equal(lo, 2000);
	zassert_equal(hi, 5000);
	EXPECT(tf_set_pressure(1800, 0xFF), S(REJECTED), R(OUT_OF_RANGE));
	EXPECT(tf_set_pressure(5200, 0xFF), S(REJECTED), R(OUT_OF_RANGE));
	{
		uint8_t raw[8];
		struct radiant_act_tire_p3 p3;

		tf_page(3, raw);
		zassert_ok(radiant_act_tire_p3_decode(raw, &p3));
		zassert_equal(p3.floor, 2000);
		zassert_equal(p3.ceiling, 5000);
		zassert_equal(p3.tolerance, 50);
	}
}

/* 5.10 page 2: byte 4 in 1 s, byte 7 in 0.25 s; page 4 only for a
 * reservoir; the rotation. */
ZTEST(tire_cases, test_pages)
{
	uint8_t raw[8];
	struct radiant_act_tire_p2 p2;
	struct radiant_act_tire_p4 p4;

	tf_advance(3100);
	tf_page(2, raw);
	zassert_ok(radiant_act_tire_p2_decode(raw, &p2));
	zassert_equal(p2.verified, 3000);
	zassert_equal(p2.verified_age, 3);
	zassert_equal(p2.measurement_age, 12);
	zassert_true(p2.limits_set);
	radiant_act_tire_set_reservoir(&tf.core, 37, 1234, 2, 480);
	tf_page(4, raw);
	zassert_ok(radiant_act_tire_p4_decode(raw, &p4));
	zassert_equal(p4.level, 37);
	zassert_equal(p4.reservoir_pressure, 1234);
	zassert_equal(p4.cartridges, 2);
	zassert_equal(p4.capacity, 480);
	zassert_equal(radiant_act_tire_ops.rotation(&tf.core, 8), 4);
	zassert_equal(radiant_act_tire_ops.rotation(&tf.core, 4), 2);
	zassert_equal(radiant_act_tire_ops.rotation(&tf.core, 12), 3);
	zassert_equal(radiant_act_tire_ops.rotation(&tf.core, 1), 1);
	tf_init(6, NULL);
	zassert_false(radiant_act_tire_ops.kind_page(&tf.core, 4, raw));
	zassert_equal(radiant_act_tire_ops.rotation(&tf.core, 8), 1);
	zassert_false(radiant_act_tire_ops.kind_page(&tf.core, 5, raw));
}

/* Tire Data, through the BLE binding's data hook. */
ZTEST(tire_cases, test_ble_data_hook)
{
	uint8_t a[32];
	uint8_t b[32];

	zassert_equal(radiant_act_tire_ble_data(&tf.core, 0, a, sizeof(a)), 21);
	zassert_equal(radiant_act_tire_data(&tf.core, b, sizeof(b)), 21);
	zassert_mem_equal(a, b, 21);
	zassert_equal(radiant_act_tire_ble_data(&tf.core, 1, a, sizeof(a)), 0);
	zassert_true(radiant_act_tire_ble_data(&tf.core, 0, a, 20) < 0);
}

/* Review H1 (5.4, 5.8 rules 2-3): the limits are checked on every change,
 * as they are now; lowered under a change in flight, the change fails. */
ZTEST(tire_cases, test_h1_limits_lowered_mid_change)
{
	struct radiant_act_proc *p;

	tf_control();
	p = tf_set_pressure(4000, 0xFF);
	tf_advance(500);
	EXPECT(p, S(EXECUTING), R(NONE));
	kind_param(RADIANT_ACT_TIRE_P_INST_CEILING, 3500);
	tf_advance(100);
	EXPECT(p, S(FAILED), R(OUT_OF_RANGE));
	zassert_true(radiant_act_tire_pressure(&tf.core) < 3200);
}

/* Review H1: Maintain makes no top-up to a setpoint now outside the
 * limits. */
ZTEST(tire_cases, test_h1_maintain_no_top_up_outside_limits)
{
	struct radiant_act_proc *p;

	tf_control();
	p = tf_set_pressure(4000, 0xFF);
	tf_advance(13000);
	EXPECT(p, S(COMPLETED), S(BASIS_MEASURED));
	zassert_equal(tf_mode(RADIANT_ACT_TIRE_MAINTAIN)->state, S(COMPLETED));
	kind_param(RADIANT_ACT_TIRE_P_INST_CEILING, 3500);
	measure(3000);
	tf_advance(5000);
	zassert_equal(radiant_act_tire_pressure(&tf.core), 3000);
}

static void real_sensor(struct radiant_act_tire_config *tc)
{
	tc->simulated_sensor = false;
	tc->static_only = false;
}

/* Review H4 (5.6): with no reading the pressure is unknown, never the
 * configured start; H2: a change on a real sensor completes on a reading
 * and fails *sensor* when the readings stop. */
ZTEST(tire_cases, test_h2_h4_real_sensor)
{
	struct radiant_act_proc *p;

	tf_init(5, real_sensor);
	tf_control();
	zassert_equal(p1().validity, RADIANT_ACT_TIRE_V_UNAVAILABLE);
	zassert_equal(radiant_act_tire_pressure(&tf.core), 0);
	EXPECT(tf_set_pressure(3500, 0xFF), S(BLOCKED), R(MEASUREMENT_STALE));
	measure(3000);
	p = tf_set_pressure(3500, 0xFF);
	EXPECT(p, S(EXECUTING), R(NONE));
	tf_advance(2000);
	zassert_equal(radiant_act_tire_pressure(&tf.core), 3000,
		      "nothing dead-reckoned");
	measure(3500);
	tf_advance(50);
	EXPECT(p, S(COMPLETED), S(BASIS_MEASURED));
	p = tf_set_pressure(4000, 0xFF);
	EXPECT(p, S(EXECUTING), R(NONE));
	tf_advance(11000);
	EXPECT(p, S(FAILED), R(SENSOR));
	zassert_true(has_fault(RADIANT_ACT_TIRE_FAULT_SENSOR_SEV,
			       RADIANT_ACT_TIRE_FAULT_SENSOR_PART,
			       RADIANT_ACT_TIRE_FAULT_SENSOR_FAIL));
}

/* Review M4 (5.3) and L5 (5.8 rule 4): a tolerance below the declared
 * minimum, and a communication-loss behaviour other than Hold, refused. */
ZTEST(tire_cases, test_m4_l5_parameter_refusals)
{
	tf_control();
	EXPECT(tf_param(RADIANT_ACT_TIRE_P_TOLERANCE,
			tire()->cfg.min_tolerance - 1u),
	       S(REJECTED), R(OUT_OF_RANGE));
	EXPECT(tf_param(RADIANT_ACT_TIRE_P_TOLERANCE, tire()->cfg.min_tolerance),
	       S(COMPLETED), 0);
	/* the behaviour is one byte: tf_param's two would be malformed */
	zassert_equal(tf_write((const uint8_t[]){
				       RADIANT_ACT_OP_SET_PARAMETER,
				       RADIANT_ACT_P_COMM_LOSS_BEHAVIOUR,
				       RADIANT_ACT_COMM_SAFE_AFTER_T }, 3),
		      RADIANT_BLE_ECOMP_ATT_OK);
	EXPECT(tf_last(), S(REJECTED), R(NOT_SUPPORTED));
	zassert_equal(tf_write((const uint8_t[]){
				       RADIANT_ACT_OP_SET_PARAMETER,
				       RADIANT_ACT_P_COMM_LOSS_BEHAVIOUR,
				       RADIANT_ACT_COMM_HOLD }, 3),
		      RADIANT_BLE_ECOMP_ATT_OK);
	EXPECT(tf_last(), S(COMPLETED), 0);
}

/* Review L2 (5.14): STEP's n is +1 or -1. */
ZTEST(tire_cases, test_l2_step_one)
{
	tf_control();
	EXPECT(tf_step(2), S(REJECTED), R(OUT_OF_RANGE));
	EXPECT(tf_step(-3), S(REJECTED), R(OUT_OF_RANGE));
}

/* Review L4 (5.6): HOLD with an invalid reading holds the last valid
 * pressure; L12: declaration 18's resolution is the one targets use. */
ZTEST(tire_cases, test_l4_hold_last_valid_l12_resolution)
{
	measure(3200);
	radiant_act_tire_measure(&tf.core, tf.now, -1, false);
	tf_control();
	EXPECT(tf_cmd1(RADIANT_ACT_OP_HOLD), S(COMPLETED), 0);
	zassert_equal(tire()->target, 3200);
	zassert_equal(tire()->cfg.quality_resolution, tire()->cfg.resolution);
}

/* Review 05 (5.6): an exhausted reservoir or cartridge fails a change on a
 * real sensor while inflation is still needed, *failed: reservoir empty*,
 * the reading kept; the target is cleared (the tire rests, R11). */
ZTEST(tire_cases, test_review05_real_sensor_reservoir_empty)
{
	struct radiant_act_proc *p;

	tf_init(5, real_sensor);
	tf_control();
	measure(3000);
	p = tf_set_pressure(3500, 0xFF);
	EXPECT(p, S(EXECUTING), R(NONE));
	tf_advance(100);
	measure(3100);
	radiant_act_tire_set_reservoir_empty(&tf.core, true);
	tf_advance(100);
	EXPECT(p, S(FAILED), R(RESERVOIR_EMPTY));
	zassert_equal(radiant_act_tire_pressure(&tf.core), 3100,
		      "the real reading kept");
	zassert_equal(p1().validity, RADIANT_ACT_TIRE_V_VALID);
	zassert_false(tire()->has_target, "the tire rests where it is");
}

static void real_static(struct radiant_act_tire_config *tc)
{
	tc->simulated_sensor = false;
	tc->static_only = true;
	tc->settle_ms = 2000;
}

/* Review 05: a target already reached settles and completes though the
 * reservoir is now empty; a deflation does not need it at all. */
ZTEST(tire_cases, test_review05_reached_target_settles)
{
	struct radiant_act_proc *p;

	tf_init(5, real_static);
	tf_control();
	measure(3000);
	p = tf_set_pressure(3500, 0xFF);
	tf_advance(100);
	measure(3500);
	radiant_act_tire_set_reservoir_empty(&tf.core, true);
	tf_advance(100);
	EXPECT(p, S(EXECUTING), R(NONE));
	tf_advance(2000);
	measure(3500);
	tf_advance(100);
	EXPECT(p, S(COMPLETED), S(BASIS_MEASURED));

	tf_init(5, real_sensor);
	tf_control();
	measure(4000);
	p = tf_set_pressure(3500, 0xFF);
	radiant_act_tire_set_reservoir_empty(&tf.core, true);
	tf_advance(100);
	measure(3800);
	tf_advance(100);
	EXPECT(p, S(EXECUTING), R(NONE));
}

static void cartridge(struct radiant_act_tire_config *tc)
{
	tc->source = RADIANT_ACT_TIRE_SRC_CARTRIDGE;
}

static void cartridge_vent(struct radiant_act_tire_config *tc)
{
	tc->source = RADIANT_ACT_TIRE_SRC_CARTRIDGE;
	tc->inflate = false;
}

/* Review 15 (5.9, 5.10): a single-use cartridge declares bit 19 and sends
 * page 4 in its rotation, as a reservoir does; a device that cannot
 * inflate does not. */
ZTEST(tire_cases, test_review15_cartridge_reservoir_page)
{
	uint8_t raw[8];

	tf_init(5, cartridge);
	zassert_true(tf.core.cfg.features & RADIANT_ACT_TIRE_FB_RESERVOIR);
	zassert_true(radiant_act_tire_ops.kind_page(&tf.core, 4, raw));
	zassert_equal(raw[0], 4);
	zassert_equal(radiant_act_tire_ops.rotation(&tf.core, 8), 4);
	tf_init(5, cartridge_vent);
	zassert_false(tf.core.cfg.features & RADIANT_ACT_TIRE_FB_RESERVOIR);
	zassert_false(radiant_act_tire_ops.kind_page(&tf.core, 4, raw));
	zassert_equal(radiant_act_tire_ops.rotation(&tf.core, 8), 1);
}

static void real_leak2(struct radiant_act_tire_config *tc)
{
	tc->simulated_sensor = false;
	tc->leak_effort_s = 2;
}

static void real_leak2_live(struct radiant_act_tire_config *tc)
{
	real_leak2(tc);
	tc->static_only = false;
}

static void leak2(struct radiant_act_tire_config *tc)
{
	tc->leak_effort_s = 2;
}

/* Review d55671e7 02 (5.8 rule 6): on a real sensor a loss the pump cannot
 * outrun while inflation is still needed has the same bounded leak effort
 * as on a simulated one: *failed: leak* and event 18 after it, and the
 * real reading is never lowered by the simulated loss. */
ZTEST(tire_cases, test_d55671e7_02_real_sensor_leak_effort)
{
	struct radiant_act_proc *p;
	int i;

	tf_init(5, real_leak2);
	tf_control();
	measure(3000);
	p = tf_set_pressure(3500, 0xFF);
	EXPECT(p, S(EXECUTING), R(NONE));
	tf_advance(100);
	radiant_act_tire_set_leak(&tf.core, 1500);
	for (i = 0; i < 30 && p->state == S(EXECUTING); i++) {
		measure(3000 - 5 * i);
		tf_advance(100);
		zassert_equal(radiant_act_tire_pressure(&tf.core), 3000 - 5 * i,
			      "the reading as measured");
	}
	EXPECT(p, S(FAILED), R(LEAK));
	zassert_true(i <= 22, "ended at %d", i);
	zassert_equal(count_events(RADIANT_ACT_TIRE_EV_PUNCTURE), 1);
	zassert_false(tire()->has_target);
}

/* Review d55671e7 02: a loss that stops before the effort is spent lets
 * the change go on and complete on a reading; an empty reservoir still
 * fails it first. */
ZTEST(tire_cases, test_d55671e7_02_real_sensor_leak_stops)
{
	struct radiant_act_proc *p;

	tf_init(5, real_leak2_live);
	tf_control();
	measure(3000);
	p = tf_set_pressure(3500, 0xFF);
	tf_advance(100);
	radiant_act_tire_set_leak(&tf.core, 1500);
	measure(2990);
	tf_advance(1000);
	zassert_true(tire()->ch_has_leak_t);
	radiant_act_tire_set_leak(&tf.core, 0);
	measure(3200);
	tf_advance(2000);
	EXPECT(p, S(EXECUTING), R(NONE));
	zassert_false(tire()->ch_has_leak_t);
	measure(3500);
	tf_advance(100);
	EXPECT(p, S(COMPLETED), S(BASIS_MEASURED));
	zassert_equal(count_events(RADIANT_ACT_TIRE_EV_PUNCTURE), 0);

	tf_init(5, real_leak2_live);
	tf_control();
	measure(3000);
	p = tf_set_pressure(3500, 0xFF);
	tf_advance(100);
	radiant_act_tire_set_leak(&tf.core, 1500);
	measure(2990);
	tf_advance(100);
	radiant_act_tire_set_reservoir_empty(&tf.core, true);
	tf_advance(100);
	EXPECT(p, S(FAILED), R(RESERVOIR_EMPTY));
}

/* Review d55671e7 07 (2.7, 5.8 rule 6): a pause to cool does not hold a
 * leak effort open: with the heat kept on, the change fails *leak* when
 * the effort is spent, with event 18, and the tire rests. */
ZTEST(tire_cases, test_d55671e7_07_heat_past_the_leak_effort)
{
	struct radiant_act_proc *p;

	tf_init(5, leak2);
	tf_control();
	p = tf_set_pressure(4000, 0xFF);
	EXPECT(p, S(EXECUTING), R(NONE));
	tf_advance(100);
	radiant_act_tire_set_leak(&tf.core, 1500);
	tf_advance(100);
	zassert_true(tire()->ch_has_leak_t);
	radiant_act_tire_set_too_hot(&tf.core, true);
	tf_advance(1000);
	EXPECT(p, S(EXECUTING), R(TOO_HOT));
	tf_advance(1200);
	EXPECT(p, S(FAILED), R(LEAK));
	zassert_equal(count_events(RADIANT_ACT_TIRE_EV_PUNCTURE), 1);
	zassert_false(tire()->has_target);
	tf_advance(180000);
	zassert_equal(count_events(RADIANT_ACT_TIRE_EV_PUNCTURE), 1);
	zassert_false(tire()->has_target);
}

/* Review d55671e7 07: the heat gone before the effort is spent, with the
 * loss stopped, the change runs again and completes. */
ZTEST(tire_cases, test_d55671e7_07_heat_recovered_before_the_limit)
{
	struct radiant_act_proc *p;

	tf_init(5, leak2);
	tf_control();
	p = tf_set_pressure(3500, 0xFF);
	tf_advance(100);
	radiant_act_tire_set_leak(&tf.core, 1500);
	tf_advance(100);
	radiant_act_tire_set_too_hot(&tf.core, true);
	tf_advance(500);
	EXPECT(p, S(EXECUTING), R(TOO_HOT));
	radiant_act_tire_set_too_hot(&tf.core, false);
	radiant_act_tire_set_leak(&tf.core, 0);
	tf_advance(100);
	EXPECT(p, S(EXECUTING), R(NONE));
	zassert_false(tire()->ch_has_leak_t);
	tf_advance(20000);
	zassert_equal(p->state, S(COMPLETED), "state %u reason %u", p->state,
		      p->reason);
	zassert_equal(count_events(RADIANT_ACT_TIRE_EV_PUNCTURE), 0);
}

/* 5.6: HOLD is CANCEL, and always obeyed: while riding, outside service mode, in teach
 * and through an override; not an observer's. */
ZTEST(tire_cases, test_hold_of_every_role_while_riding)
{
	static const uint8_t request[] = { RADIANT_ACT_OP_REQUEST_CONTROL, 0xFF, 90, 0 };
	static const uint8_t fill[] = { RADIANT_ACT_OP_TIRE_SET_PRESSURE, 0x88, 0x13 };
	static const uint8_t addr[6] = { 0xC0, 0xFF, 0xEE, 0, 0, 9 };
	static const uint8_t roles[] = {
		RADIANT_ACT_ROLE_CONFIG_APP, RADIANT_ACT_ROLE_SERVICE,
		RADIANT_ACT_ROLE_HEAD_UNIT, RADIANT_ACT_ROLE_OBSERVER,
	};

	for (size_t i = 0; i < 2u * ARRAY_SIZE(roles); i++) {
		uint8_t role = roles[i % ARRAY_SIZE(roles)];
		struct radiant_act_proc *p, *h;
		uint8_t cp;
		int rider;

		tf_init(5, NULL);
		measure(4000);
		tf_control();
		zassert_ok(radiant_act_open_window(&tf.core, tf.now,
						   RADIANT_ACT_WINDOW_REMOTE,
						   RADIANT_ACT_LOCAL));
		rider = radiant_act_ble_pair(&tf.core, tf.now, addr);
		zassert_true(rider > 0, "%d", rider);
		(void)radiant_act_ble_command(&tf.core, tf.now, (uint8_t)rider, request,
					      sizeof(request), &cp);
		tf.core.slots[0].role = role;
		radiant_act_set_sensor(&tf.core, tf.now, 1);
		tf.core.has_target_rank = true;
		tf.core.target_rank = RADIANT_ACT_RANK_CONTROLLER;
		p = radiant_act_ble_command(&tf.core, tf.now, (uint8_t)rider, fill,
					    sizeof(fill), &cp);
		zassert_not_null(p);
		EXPECT(p, S(EXECUTING), R(NONE));
		zassert_true(tf.core.override);
		if (i >= ARRAY_SIZE(roles)) {
			radiant_act_local_teach(&tf.core, tf.now, 0);
		}
		h = tf_cmd1(RADIANT_ACT_OP_HOLD);
		if (role == RADIANT_ACT_ROLE_OBSERVER) {
			EXPECT(h, S(REJECTED), R(NOT_PERMITTED));
			EXPECT(p, S(EXECUTING), R(NONE));
			continue;
		}
		EXPECT(h, S(COMPLETED), 0);
		EXPECT(p, S(CANCELLED), R(NONE));
	}
}

/* 16.6: in teach Maintain tops nothing up and a change that waits does not start. */
ZTEST(tire_cases, test_nothing_starts_in_teach)
{
	struct radiant_act_proc *p;

	tf_control();
	EXPECT(tf_set_pressure(3000, 0xFF), S(COMPLETED), S(BASIS_ALREADY));
	zassert_equal(tf_mode(RADIANT_ACT_TIRE_MAINTAIN)->state, S(COMPLETED));
	radiant_act_local_teach(&tf.core, tf.now, 0);
	tf.core.mode = RADIANT_ACT_TIRE_MAINTAIN;
	measure(2900);
	tf_advance(1000);
	zassert_is_null(radiant_act_motion(&tf.core));
	radiant_act_local_teach(&tf.core, tf.now, 3);
	tf_advance(100);
	zassert_not_null(radiant_act_motion(&tf.core));

	tf_init(6, NULL);
	tf_control();
	EXPECT(tf_param(RADIANT_ACT_P_DEFAULT_MAX_AGE, 500), S(COMPLETED), 0);
	p = tf_set_pressure(2700, 0xFF);
	EXPECT(p, S(PENDING), R(WAIT_WHEEL_SPEED));
	radiant_act_local_teach(&tf.core, tf.now, 0);
	radiant_act_tire_set_wheel_speed(&tf.core, 40);
	tf_advance(1000);
	EXPECT(p, S(PENDING), R(WAIT_WHEEL_SPEED));
	radiant_act_local_teach(&tf.core, tf.now, 3);
	tf_advance(100);
	EXPECT(p, S(EXECUTING), R(NONE));
}

/* A rider in control, Maintain on at 3000 hPa. */
static void maintain_3000(void)
{
	tf_init(5, NULL);
	tf_control();
	EXPECT(tf_list(RADIANT_ACT_TIRE_P_PRESETS, 1, 3400), S(COMPLETED), 0);
	tf.core.slots[0].role = RADIANT_ACT_ROLE_RIDER;
	EXPECT(tf_set_pressure(3000, 0xFF), S(COMPLETED), S(BASIS_ALREADY));
	(void)tf_mode(RADIANT_ACT_TIRE_MAINTAIN);
}

/* Maintain is on, nobody has overridden it, and it keeps `target`. */
static void maintains(int32_t target, int line)
{
	int autos = count_events(S(EV_AUTOMATIC_CHANGE));

	zassert_equal(tf.core.mode, RADIANT_ACT_TIRE_MAINTAIN, "line %d", line);
	zassert_false(tf.core.override, "line %d", line);
	zassert_equal(tire()->target, target, "line %d: %d", line, tire()->target);
	tf_advance(5000);
	zassert_equal(radiant_act_tire_pressure(&tf.core), target, "line %d", line);
	zassert_equal(count_events(S(EV_AUTOMATIC_CHANGE)), autos, "line %d", line);
	measure(target - 100);
	tf_advance(5000);
	zassert_equal(radiant_act_tire_pressure(&tf.core), target, "line %d", line);
	zassert_equal(count_events(S(EV_AUTOMATIC_CHANGE)), autos + 1, "line %d", line);
}

/* 5.6, 5.7 (owner ruling 2026-12-27): Maintain serves the pressure the rider chose. A
 * HOLD, CANCEL or STOP, at rest, in a top-up or in a change, makes the pressure reached
 * the setpoint, and Maintain goes on from there. */
ZTEST(tire_cases, test_a_riders_hold_and_maintain)
{
	static const uint8_t ops[] = { RADIANT_ACT_OP_HOLD, RADIANT_ACT_OP_CANCEL,
				       RADIANT_ACT_OP_STOP };

	for (size_t i = 0; i < 3u * ARRAY_SIZE(ops); i++) {
		int32_t at;

		maintain_3000();
		if (i % 3u == 0u) {
			measure(2970);
		} else if (i % 3u == 1u) {
			measure(2900);
			tf_advance(300);
			zassert_not_null(radiant_act_motion(&tf.core), "it tops up");
		} else {
			EXPECT(tf_set_pressure(4000, 0xFF), S(EXECUTING), R(NONE));
			tf_advance(1000);
		}
		at = radiant_act_tire_pressure(&tf.core);
		zassert_true(at != 3000 && at < 4000, "%d", at);
		EXPECT(tf_cmd1(ops[i / 3u]), S(COMPLETED), 0);
		maintains(at, (int)i);
	}
}

/* So does a new pressure, a step from the setpoint, or a preset. A SET_MODE ends it. */
ZTEST(tire_cases, test_maintain_takes_the_riders_pressure)
{
	static const int32_t want[] = { 3300, 2700, 3100, 2900, 3400 };

	for (size_t i = 0; i < ARRAY_SIZE(want); i++) {
		struct radiant_act_proc *p;

		maintain_3000();
		measure(2960);          /* a drift inside the band */
		p = i < 2u   ? tf_set_pressure((uint16_t)want[i], 0xFF)
		    : i < 4u ? tf_step(i == 2u ? 1 : -1)
			     : tf_preset(1);
		EXPECT(p, S(EXECUTING), R(NONE));
		tf_advance(9000);
		EXPECT(p, S(COMPLETED), S(BASIS_MEASURED));
		maintains(want[i], (int)i);
	}
	zassert_equal(tf_mode(RADIANT_ACT_MODE_MANUAL)->state, S(COMPLETED));
	measure(3300);
	tf_advance(1000);
	zassert_is_null(radiant_act_motion(&tf.core));
}

static void real_continuous(struct radiant_act_tire_config *tc)
{
	real_sensor(tc);
	tc->settle_ms = 0xFFFD;         /* none declared: 3 s */
}

/* A tire with a real sensor, in Maintain at 3200 hPa, that tops up from 3100 and reads
 * 3140 while the air flows. */
static void topping_up(bool static_only)
{
	tf_init(5, static_only ? real_static : real_continuous);
	tf_control();
	measure(3200);
	EXPECT(tf_set_pressure(3200, 0xFF), S(COMPLETED), S(BASIS_ALREADY));
	(void)tf_mode(RADIANT_ACT_TIRE_MAINTAIN);
	measure(3100);
	tf_advance(1000);
	measure(3140);
	tf_advance(100);
	zassert_not_null(radiant_act_motion(&tf.core), "it tops up");
}

/* The tire reads `p` for 5 s, nothing starts, and `p` is the setpoint. */
static void rests_at(int32_t p, int line)
{
	uint32_t top_ups = tire()->top_ups;

	for (int i = 0; i < 10; i++) {
		measure(p);
		tf_advance(500);
		zassert_is_null(radiant_act_motion(&tf.core), "line %d: %d", line, i);
	}
	zassert_equal(p1().target, p, "line %d: %u", line, p1().target);
	zassert_equal(tire()->top_ups, top_ups, "line %d", line);
	zassert_false(tire()->settling, "line %d", line);
	/* and Maintain goes on from there */
	measure(p - 40);
	tf_advance(500);
	zassert_is_null(radiant_act_motion(&tf.core), "line %d", line);
	if (!tire()->cfg.inflate || radiant_act_battery_low(&tf.core)) {
		return;
	}
	measure(p - 60);
	tf_advance(500);
	zassert_not_null(radiant_act_motion(&tf.core), "line %d", line);
	zassert_equal(tire()->target, p, "line %d", line);
}

/* 5.7: a reading taken while air flows is off. After a stop the setpoint is the pressure
 * the tire comes to rest at, so a pump that the rider stopped stays stopped. */
ZTEST(tire_cases, test_a_stop_keeps_the_pressure_at_rest)
{
	static const uint8_t ops[] = { RADIANT_ACT_OP_HOLD, RADIANT_ACT_OP_CANCEL,
				       RADIANT_ACT_OP_STOP };

	for (int i = 0; i < 2 * (int)ARRAY_SIZE(ops); i++) {
		bool st = (i & 1) != 0;
		uint8_t seq;

		topping_up(st);
		EXPECT(tf_cmd1(ops[i / 2]), S(COMPLETED), 0);
		zassert_equal(p1().target, 3140);
		zassert_true(p1().target_set);
		/* it follows the readings, one before the settle time is not the last */
		seq = tf.core.seq;
		tf_advance(500);
		measure(3080);
		zassert_equal(p1().target, 3080);
		zassert_not_equal(tf.core.seq, seq);
		tf_advance(st ? 1490 : 2490);
		measure(3060);
		zassert_true(tire()->settling, "%d", i);
		tf_advance(10);
		measure(3040);
		zassert_false(tire()->settling, "%d", i);
		rests_at(3040, i);

		/* a stopped deflation settles higher, and nothing lets it out again */
		topping_up(st);
		EXPECT(tf_set_pressure(2500, 0xFF), S(EXECUTING), R(NONE));
		tf_advance(500);
		measure(2800);
		tf_advance(100);
		EXPECT(tf_cmd1(ops[i / 2]), S(COMPLETED), 0);
		rests_at(2900, i);
	}
	/* 5.8 rule 5: a low battery stops as HOLD does, also for the time after it */
	topping_up(false);
	radiant_act_set_battery(&tf.core, 8);
	zassert_is_null(radiant_act_motion(&tf.core));
	zassert_equal(tire()->target, 3140);
	radiant_act_set_battery(&tf.core, 80);
	rests_at(3040, 0);
}

/* What comes while the pressure settles after a stop. */
ZTEST(tire_cases, test_commands_while_the_pressure_settles)
{
	for (int i = 0; i < 12; i++) {
		topping_up((i & 1) != 0);
		(void)tf_cmd1(RADIANT_ACT_OP_STOP);
		tf_advance(500);
		measure(3080);
		tf_advance(500);
		switch (i / 2) {
		case 0:                 /* a second stop */
			(void)tf_cmd1(RADIANT_ACT_OP_STOP);
			rests_at(3020, i);
			break;
		case 1:                 /* a step: from the newest reading */
			EXPECT(tf_step(1), S(EXECUTING), R(NONE));
			zassert_equal(tire()->target, 3180);
			tf_advance(500);
			measure(3120);
			tf_advance(4000);
			zassert_equal(tire()->target, 3180);
			break;
		case 2:                 /* a new pressure wins, also one already there */
			EXPECT(tf_set_pressure(3120, 0xFF), S(COMPLETED),
			       S(BASIS_ALREADY));
			measure(3040);
			tf_advance(100);
			zassert_not_null(radiant_act_motion(&tf.core));
			zassert_equal(tire()->target, 3120);
			break;
		case 3:                 /* one that is refused changes nothing */
			EXPECT(tf_set_pressure(9000, 0xFF), S(REJECTED), R(OUT_OF_RANGE));
			rests_at(3020, i);
			break;
		case 4:                 /* Manual and back, then teach */
			(void)tf_mode(RADIANT_ACT_MODE_MANUAL);
			(void)tf_mode(RADIANT_ACT_TIRE_MAINTAIN);
			radiant_act_local_teach(&tf.core, tf.now, 0);
			measure(3020);
			tf_advance(100);
			radiant_act_local_teach(&tf.core, tf.now, 3);
			zassert_equal(tf.core.mode, RADIANT_ACT_TIRE_MAINTAIN);
			rests_at(3020, i);
			break;
		default:                /* no reading comes, then a low one */
			tf_advance(60000);
			radiant_act_tire_measure(&tf.core, tf.now, 2900, false);
			tf_advance(5000);
			zassert_is_null(radiant_act_motion(&tf.core));
			zassert_equal(tire()->target, 3080);
			rests_at(2900, i);
			break;
		}
	}
	/* a stop in Manual counts too, for the Maintain that follows */
	topping_up(false);
	(void)tf_mode(RADIANT_ACT_MODE_MANUAL);
	(void)tf_cmd1(RADIANT_ACT_OP_STOP);
	(void)tf_mode(RADIANT_ACT_TIRE_MAINTAIN);
	rests_at(3040, 0);
}

/* A stop with nothing in flight: the air of the change before it may still settle. Where
 * none flowed, the reading in hand is one at rest. */
ZTEST(tire_cases, test_a_stop_with_no_air_flowing)
{
	struct radiant_act_proc *p;

	for (int i = 0; i < 2; i++) {
		topping_up(i != 0);
		radiant_act_tire_set_reservoir_empty(&tf.core, true);
		tf_advance(100);
		zassert_false(tire()->has_target, "the top-up failed");
		radiant_act_tire_set_reservoir_empty(&tf.core, false);
		(void)tf_cmd1(RADIANT_ACT_OP_STOP);
		zassert_equal(tire()->target, 3140);
		rests_at(3040, i);
	}

	tf_init(6, real_sensor);        /* a wheel-driven pump */
	tf_control();
	measure(2500);
	p = tf_set_pressure(2700, 0xFF);
	EXPECT(p, S(PENDING), R(WAIT_WHEEL_SPEED));
	(void)tf_mode(RADIANT_ACT_TIRE_MAINTAIN);
	tf_advance(200);
	EXPECT(tf_cmd1(RADIANT_ACT_OP_STOP), S(COMPLETED), 0);
	EXPECT(p, S(CANCELLED), R(NONE));
	zassert_equal(tire()->target, 2500);
	zassert_false(tire()->settling);
	radiant_act_tire_set_wheel_speed(&tf.core, 40);
	measure(2440);
	tf_advance(100);
	zassert_not_null(radiant_act_motion(&tf.core));
	zassert_equal(tire()->target, 2500);
}

/* 8 rules 1 and 4: against a lower rank's pressure the rider's command starts an
 * override, as on every kind, but Maintain stays on, also when that ends. */
ZTEST(tire_cases, test_override_and_maintain)
{
	for (int resume = 0; resume < 2; resume++) {
		maintain_3000();
		tf.core.cfg.resume_after_override = resume != 0;
		tf.core.target_rank = RADIANT_ACT_RANK_CONTROLLER;
		EXPECT(tf_step(1), S(EXECUTING), R(NONE));
		zassert_true(tf.core.override);
		zassert_false(tf.core.override_auto_before);
		zassert_equal(tf.core.mode, RADIANT_ACT_TIRE_MAINTAIN);
		tf.core.slots[0].role = RADIANT_ACT_ROLE_HEAD_UNIT;
		EXPECT(tf_set_pressure(3500, 0xFF), S(BLOCKED), R(OVERRIDDEN));
		tf.core.slots[0].role = RADIANT_ACT_ROLE_RIDER;
		EXPECT(tf_preset(1), S(EXECUTING), R(NONE));
		tf_advance(9000);
		maintains(3400, resume);
	}
}

static void decode_all(const uint8_t page[8], const uint8_t *data, size_t len)
{
	ACT_RX_PAGE(page, radiant_act_tire_p1, radiant_act_tire_p1_decode,
		    radiant_act_tire_p1_encode);
	ACT_RX_PAGE(page, radiant_act_tire_p2, radiant_act_tire_p2_decode,
		    radiant_act_tire_p2_encode);
	ACT_RX_PAGE(page, radiant_act_tire_p3, radiant_act_tire_p3_decode,
		    radiant_act_tire_p3_encode);
	ACT_RX_PAGE(page, radiant_act_tire_p4, radiant_act_tire_p4_decode,
		    radiant_act_tire_p4_encode);
	ACT_RX_DATA(data, len, 0, radiant_act_tire_data, radiant_act_tire_data_decode,
		    radiant_act_tire_data_encode);
}

ZTEST(tire_cases, test_arbitrary_pages_to_the_decoders)
{
	act_rx_decode(decode_all);
}

static void sweep_drain(void)
{
	(void)tf_drain();
}

/* Arbitrary frames and arbitrary commands (act_rx_sweep.h). */
ZTEST(tire_cases, test_arbitrary_input)
{
	for (uint8_t device = 5u; device <= 7u; device++) {
		tf_init(device, NULL);
		act_rx_sweep(&tf.core, &tf.now, 4000u, sweep_drain);
	}
}

ZTEST_SUITE(tire_cases, NULL, NULL, tire_before, NULL, NULL);
