/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_sensor_settings_flush() against a write pass already in flight.
 *
 * The pass takes each dirty entry (clearing its dirty mark) before saving it.
 * A flush that only looked at the dirty marks saw nothing to do and returned
 * 0 while that save was still blocked, so a controlled shutdown right after
 * the flush could lose the value. Here a custom settings backend holds the
 * first save open on a semaphore while a second flush runs.
 */

#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/ztest.h>

#include <radiant/radiant_sensor_settings.h>

static K_SEM_DEFINE(save_entered, 0, 1);
static K_SEM_DEFINE(save_release, 0, 1);
static atomic_t saves;
static atomic_t hold_next;
static uint16_t last_val;

static int be_load(struct settings_store *cs, const struct settings_load_arg *arg)
{
	ARG_UNUSED(cs);
	ARG_UNUSED(arg);
	return 0;
}

static int be_save(struct settings_store *cs, const char *name, const char *value,
		   size_t val_len)
{
	ARG_UNUSED(cs);
	ARG_UNUSED(name);
	if (atomic_cas(&hold_next, 1, 0)) {
		k_sem_give(&save_entered);
		(void)k_sem_take(&save_release, K_FOREVER);
	}
	if (value != NULL && val_len == sizeof(last_val)) {
		memcpy(&last_val, value, sizeof(last_val));
	}
	atomic_inc(&saves);
	return 0;
}

static const struct settings_store_itf be_itf = {
	.csi_load = be_load,
	.csi_save = be_save,
};

static struct settings_store be_store = { .cs_itf = &be_itf };

int settings_backend_init(void)
{
	settings_dst_register(&be_store);
	settings_src_register(&be_store);
	return 0;
}

#define STACK 2048
K_THREAD_STACK_DEFINE(a_stack, STACK);
K_THREAD_STACK_DEFINE(b_stack, STACK);
static struct k_thread a_thread;
static struct k_thread b_thread;
static int rc_a;
static int rc_b;
static atomic_t done_b;

static void flush_a(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	rc_a = radiant_sensor_settings_flush();
}

static void flush_b(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	rc_b = radiant_sensor_settings_flush();
	atomic_set(&done_b, 1);
}

static void *setup(void)
{
	zassert_ok(settings_subsys_init());
	return NULL;
}

static void before(void *f)
{
	ARG_UNUSED(f);
	(void)radiant_sensor_settings_flush();
	atomic_set(&saves, 0);
	atomic_set(&hold_next, 0);
	atomic_set(&done_b, 0);
	k_sem_reset(&save_entered);
	k_sem_reset(&save_release);
	rc_a = -1;
	rc_b = -1;
}

ZTEST_SUITE(sensor_settings_glue, NULL, setup, before, NULL, NULL);

/* Starts flush A and returns once A is blocked inside its save. */
static void start_held_flush(void)
{
	atomic_set(&hold_next, 1);
	k_thread_create(&a_thread, a_stack, STACK, flush_a, NULL, NULL, NULL,
			K_PRIO_PREEMPT(1), 0, K_NO_WAIT);
	zassert_ok(k_sem_take(&save_entered, K_SECONDS(2)), "flush A never saved");
}

static void start_flush_b(void)
{
	k_thread_create(&b_thread, b_stack, STACK, flush_b, NULL, NULL, NULL,
			K_PRIO_PREEMPT(1), 0, K_NO_WAIT);
	k_sleep(K_MSEC(100));
}

static void finish(void)
{
	k_sem_give(&save_release);
	zassert_ok(k_thread_join(&a_thread, K_SECONDS(2)));
	zassert_ok(k_thread_join(&b_thread, K_SECONDS(2)));
}

ZTEST(sensor_settings_glue, test_a_flush_waits_for_a_write_already_in_flight)
{
	uint16_t v = 170u;

	zassert_ok(radiant_sensor_settings_set("crank", &v, sizeof(v)));
	start_held_flush();
	start_flush_b();
	zassert_false(atomic_get(&done_b),
		      "flush returned %d while the write it depends on was still "
		      "in flight", rc_b);
	finish();
	zassert_equal(rc_a, 0);
	zassert_equal(rc_b, 0);
	zassert_equal(atomic_get(&saves), 1, "the value was written twice");
	zassert_equal(last_val, 170u);
}

ZTEST(sensor_settings_glue, test_a_value_set_during_a_write_is_stored_by_the_next_flush)
{
	uint16_t v = 172u;

	zassert_ok(radiant_sensor_settings_set("crank", &v, sizeof(v)));
	start_held_flush();
	v = 175u;
	zassert_ok(radiant_sensor_settings_set("crank", &v, sizeof(v)));
	start_flush_b();
	finish();
	zassert_equal(rc_b, 0);
	zassert_equal(last_val, 175u, "the value set mid-write never reached storage");
}
