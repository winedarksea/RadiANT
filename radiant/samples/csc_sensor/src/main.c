/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A bike speed and cadence sensor on ANT+, BLE or both, from one snapshot.
 *
 * Wheel and crank revolutions arrive as GPIO edges (sw0 and sw1 on a DK stand
 * in for a reed switch and a crank magnet) or from a simulator timer. The ISR
 * counts the edge and keeps its timestamp for the system workqueue, because
 * radiant_sensor_csc is driven from one context and never from an ISR. The workqueue updates the snapshot and gives each radio its view:
 * the ANT+ master its newest events, the BLE service a Measurement a second.
 */

#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/spinlock.h>
#include <string.h>

#include <radiant/radiant_sensor_csc.h>

#include "csc.h"

#define HAS_WHEEL (!IS_ENABLED(CONFIG_CSC_SENSOR_CADENCE))
#define HAS_CRANK (!IS_ENABLED(CONFIG_CSC_SENSOR_SPEED))

/* A reed switch bounces for a few ms. 100 km/h on a 2 m wheel is 72 ms a
 * revolution, so 20 ms rejects bounce and no real revolution. */
#define DEBOUNCE_TICKS k_ms_to_ticks_ceil32(20)

enum rev_kind { REV_WHEEL, REV_CRANK };

/* Edges the workqueue has not taken yet, per kind. A count, not a queue of
 * edges: however late the workqueue runs, no revolution is lost, and the
 * snapshot gets them all with the newest edge's time. */
struct rev_pending {
	uint16_t revs;
	uint16_t time_1024; /* the newest edge, in 1/1024 s */
};

static struct rev_pending rev_pending[2];
static struct k_spinlock rev_lock;

static struct radiant_sensor_csc csc;

static uint16_t now_1024(void)
{
	return (uint16_t)((k_uptime_ticks() * 1024) / CONFIG_SYS_CLOCK_TICKS_PER_SEC);
}

static void rev_work_fn(struct k_work *w)
{
	struct rev_pending got[2];
	k_spinlock_key_t key;

	ARG_UNUSED(w);
	key = k_spin_lock(&rev_lock);
	memcpy(got, rev_pending, sizeof(got));
	rev_pending[REV_WHEEL].revs = 0u;
	rev_pending[REV_CRANK].revs = 0u;
	k_spin_unlock(&rev_lock, key);

	if (got[REV_WHEEL].revs != 0u) {
		(void)radiant_sensor_csc_wheel(&csc, got[REV_WHEEL].revs,
					       got[REV_WHEEL].time_1024);
	}
	if (got[REV_CRANK].revs != 0u) {
		(void)radiant_sensor_csc_crank(&csc, got[REV_CRANK].revs,
					       got[REV_CRANK].time_1024);
	}
#if defined(CONFIG_CSC_SENSOR_ANT)
	csc_ant_update(&csc, k_uptime_seconds());
#endif
}
static K_WORK_DEFINE(rev_work, rev_work_fn);

/* ISR context: count, timestamp, wake the workqueue. The count saturates
 * rather than wrap; 65535 edges is minutes of a stalled workqueue. */
static void rev_isr(enum rev_kind kind)
{
	k_spinlock_key_t key = k_spin_lock(&rev_lock);
	struct rev_pending *p = &rev_pending[kind];

	if (p->revs != UINT16_MAX) {
		p->revs++;
	}
	p->time_1024 = now_1024();
	k_spin_unlock(&rev_lock, key);
	k_work_submit(&rev_work);
}

#if CONFIG_CSC_SENSOR_SIM_KMH > 0
/* ms per wheel revolution = circumference (m) / speed (m/s). */
#define SIM_WHEEL_US ((uint32_t)((uint64_t)CONFIG_CSC_SENSOR_WHEEL_MM * 3600u / \
				 CONFIG_CSC_SENSOR_SIM_KMH))
#define SIM_CRANK_US (60000000u / CONFIG_CSC_SENSOR_SIM_RPM)

static void sim_wheel(struct k_timer *t) { ARG_UNUSED(t); rev_isr(REV_WHEEL); }
static void sim_crank(struct k_timer *t) { ARG_UNUSED(t); rev_isr(REV_CRANK); }
static K_TIMER_DEFINE(sim_wheel_timer, sim_wheel, NULL);
static K_TIMER_DEFINE(sim_crank_timer, sim_crank, NULL);

static void input_start(void)
{
	if (HAS_WHEEL) {
		k_timer_start(&sim_wheel_timer, K_USEC(SIM_WHEEL_US), K_USEC(SIM_WHEEL_US));
	}
	if (HAS_CRANK) {
		k_timer_start(&sim_crank_timer, K_USEC(SIM_CRANK_US), K_USEC(SIM_CRANK_US));
	}
	printk("Simulating %u km/h, %u rpm\n", CONFIG_CSC_SENSOR_SIM_KMH,
	       CONFIG_CSC_SENSOR_SIM_RPM);
}
#else
/* The reed switch: any GPIO with a pull-up, named by the sw0 / sw1 aliases
 * (see boards/ for how to point them at your own pins). */
struct rev_input {
	struct gpio_dt_spec pin;
	struct gpio_callback cb;
	uint32_t last;
	enum rev_kind kind;
};

static struct rev_input inputs[] = {
	{ .pin = GPIO_DT_SPEC_GET_OR(DT_ALIAS(sw0), gpios, {0}), .kind = REV_WHEEL },
	{ .pin = GPIO_DT_SPEC_GET_OR(DT_ALIAS(sw1), gpios, {0}), .kind = REV_CRANK },
};

static void edge(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
	struct rev_input *in = CONTAINER_OF(cb, struct rev_input, cb);
	uint32_t now = (uint32_t)k_uptime_ticks();

	ARG_UNUSED(dev);
	ARG_UNUSED(pins);
	if (now - in->last >= DEBOUNCE_TICKS) {
		in->last = now;
		rev_isr(in->kind);
	}
}

static void input_start(void)
{
	for (size_t i = 0; i < ARRAY_SIZE(inputs); i++) {
		struct rev_input *in = &inputs[i];
		bool used = (in->kind == REV_WHEEL) ? HAS_WHEEL : HAS_CRANK;

		if (!used || in->pin.port == NULL || !gpio_is_ready_dt(&in->pin)) {
			continue;
		}
		in->last = 0u - DEBOUNCE_TICKS;
		(void)gpio_pin_configure_dt(&in->pin, GPIO_INPUT);
		(void)gpio_pin_interrupt_configure_dt(&in->pin, GPIO_INT_EDGE_TO_ACTIVE);
		gpio_init_callback(&in->cb, edge, BIT(in->pin.pin));
		(void)gpio_add_callback(in->pin.port, &in->cb);
	}
	printk("sw0 is the wheel, sw1 the crank\n");
}
#endif

#if defined(CONFIG_CSC_SENSOR_BLE)
static void tick_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(tick, tick_fn);

static void tick_fn(struct k_work *w)
{
	ARG_UNUSED(w);
	csc_ble_tick(&csc);
	k_work_schedule(&tick, K_SECONDS(1));
}
#endif

/* The unit's serial: the last four bytes of the hardware device ID (FICR on
 * nRF), as RadiANT's own backend reports it. The ANT+ device number is its
 * low 16 bits, never 0 (the wildcard). */
static uint32_t unit_serial(void)
{
	uint8_t id[8] = {0};
	ssize_t n = hwinfo_get_device_id(id, sizeof(id));

	return (n >= 4) ? sys_get_be32(&id[n - 4]) : 0x00003039u;
}

int main(void)
{
	uint32_t serial = unit_serial();
	uint16_t devnum = ((uint16_t)serial != 0u) ? (uint16_t)serial : 1u;
	int err = 0;

	radiant_sensor_csc_init(&csc, HAS_WHEEL, HAS_CRANK);

#if defined(CONFIG_CSC_SENSOR_ANT)
	err = csc_ant_start(devnum, serial);
	if (err != 0) {
		printk("ANT+ start failed: %d\n", err);
		return 0;
	}
	printk("ANT+ device type 0x%02x, device number %u\n",
	       CONFIG_CSC_SENSOR_DEVICE_TYPE, devnum);
#endif
#if defined(CONFIG_CSC_SENSOR_BLE)
	/* Registration may call Set Cumulative Value with a stored count. That
	 * is the snapshot's one call from this thread, made before any input
	 * runs; every later one is on the system workqueue. */
	err = csc_ble_start(&csc, devnum, serial);
	if (err != 0) {
		printk("BLE start failed: %d\n", err);
		return 0;
	}
	k_work_schedule(&tick, K_SECONDS(1));
#endif
	input_start();
	return 0;
}
