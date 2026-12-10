/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_battery.c - the Zephyr glue of <radiant/radiant_battery.h>: the one
 * runtime battery state, its input (a fuel gauge, a voltage sensor or a manual
 * setter), and Zephyr's Battery Service. The decisions are the pure mapping in
 * radiant_battery_map.c; nothing here re-derives them.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/init.h>
#include <zephyr/logging/log.h>

#if defined(CONFIG_RADIANT_BATTERY_INPUT_FUEL_GAUGE)
#include <zephyr/drivers/fuel_gauge.h>
#endif
#if defined(CONFIG_RADIANT_BATTERY_INPUT_VOLTAGE)
#include <zephyr/drivers/sensor.h>
#endif
#if defined(CONFIG_BT_BAS)
#include <zephyr/bluetooth/services/bas.h>
#endif

#include <radiant/radiant_battery.h>

LOG_MODULE_REGISTER(radiant_battery, CONFIG_RADIANT_BATTERY_LOG_LEVEL);

#if defined(CONFIG_RADIANT_BATTERY_INPUT_FUEL_GAUGE) || \
	defined(CONFIG_RADIANT_BATTERY_INPUT_VOLTAGE)
#define BATTERY_POLLED 1
#define BATTERY_NODE   DT_CHOSEN(radiant_battery)
BUILD_ASSERT(DT_NODE_EXISTS(BATTERY_NODE),
	     "CONFIG_RADIANT_BATTERY_INPUT_FUEL_GAUGE/_VOLTAGE need a devicetree "
	     "chosen node `radiant,battery`");
static const struct device *const battery_dev = DEVICE_DT_GET(BATTERY_NODE);
#else
#define BATTERY_POLLED 0
#endif

static const struct radiant_battery_thresholds thresholds = {
	.new_pct = CONFIG_RADIANT_BATTERY_NEW_PCT,
	.ok_pct = CONFIG_RADIANT_BATTERY_OK_PCT,
	.low_pct = CONFIG_RADIANT_BATTERY_LOW_PCT,
	.critical_pct = CONFIG_RADIANT_BATTERY_CRITICAL_PCT,
};

static struct k_spinlock lock;
static struct radiant_battery_state state; /* guarded by lock */
static bool state_valid;                   /* guarded by lock: anything set */
static radiant_battery_listener_t listener; /* guarded by lock */
static void *listener_user;                 /* guarded by lock */
static bool force_publish;                  /* guarded by lock: a new listener */

#if defined(CONFIG_RADIANT_BATTERY_INPUT_VOLTAGE)
static int32_t ocv_table[RADIANT_BATTERY_OCV_POINTS]; /* guarded by lock */
#endif

/* Owned by the system workqueue (publish_work): what was last published. */
static struct radiant_battery_state published;
static enum radiant_battery_level published_level;
static bool published_once;
#if defined(CONFIG_BT_BAS)
static struct radiant_battery_bas bas_sent;
static bool bas_sent_once;
#endif

/* The application's own operating time wins; the uptime is only the fallback
 * for a state that has none (radiant_battery_operating_time()). */
static void fill_operating_time(struct radiant_battery_state *s)
{
	s->operating_time_s = radiant_battery_operating_time(
		s->operating_time_s, (uint32_t)k_uptime_seconds(),
		IS_ENABLED(CONFIG_RADIANT_BATTERY_OPERATING_TIME_UPTIME));
}

#if defined(CONFIG_BT_BAS)
/* Each BLS setter notifies or indicates every subscriber, so only a field
 * that changed is set. */
static void bas_apply(const struct radiant_battery_state *s, enum radiant_battery_level level)
{
	struct radiant_battery_bas b;
	int err;

	radiant_battery_bas(s, level, &b);

	/* Always set, including the 0 % stand-in for "not known": Zephyr's
	 * Battery Level starts at a fabricated 100 % (radiant_battery.h). */
	if (!bas_sent_once || b.level_pct != bas_sent.level_pct) {
		err = bt_bas_set_battery_level(b.level_pct);
		if (err != 0 && err != -ENOTCONN) {
			LOG_DBG("bt_bas_set_battery_level(%u): %d", b.level_pct, err);
		}
	}
#if defined(CONFIG_BT_BAS_BLS)
	if (!bas_sent_once || b.present != bas_sent.present) {
		bt_bas_bls_set_battery_present((enum bt_bas_bls_battery_present)b.present);
	}
	if (!bas_sent_once || b.wired != bas_sent.wired) {
		bt_bas_bls_set_wired_external_power_source(
			(enum bt_bas_bls_wired_power_source)b.wired);
	}
	if (!bas_sent_once || b.charge_state != bas_sent.charge_state) {
		bt_bas_bls_set_battery_charge_state(
			(enum bt_bas_bls_battery_charge_state)b.charge_state);
	}
	/* With CONFIG_BT_BAS_BCS, Zephyr raises/clears the Battery Critical
	 * Status bit from this call (BAS 1.1 3.4.1.1) - but clears it only on
	 * a KNOWN non-critical level, so Critical -> Unknown would leave it
	 * set. Its BCS setter is internal, so pass through Low (which clears
	 * it) on the way to Unknown. */
#if defined(CONFIG_BT_BAS_BCS)
	if (bas_sent_once && bas_sent.charge_level == RADIANT_BATTERY_BAS_LEVEL_CRITICAL &&
	    b.charge_level == RADIANT_BATTERY_BAS_LEVEL_UNKNOWN) {
		bt_bas_bls_set_battery_charge_level(BT_BAS_BLS_CHARGE_LEVEL_LOW);
	}
#endif
	if (!bas_sent_once || b.charge_level != bas_sent.charge_level) {
		bt_bas_bls_set_battery_charge_level(
			(enum bt_bas_bls_battery_charge_level)b.charge_level);
	}
#endif
	bas_sent = b;
	bas_sent_once = true;
}

BUILD_ASSERT(RADIANT_BATTERY_WIRED_UNKNOWN == 2 && RADIANT_BATTERY_CHARGE_IDLE == 3 &&
	     RADIANT_BATTERY_BAS_LEVEL_CRITICAL == 3, "BAS 1.1 numbering");
#if defined(CONFIG_BT_BAS_BLS)
BUILD_ASSERT((int)BT_BAS_BLS_WIRED_POWER_UNKNOWN == (int)RADIANT_BATTERY_WIRED_UNKNOWN &&
	     (int)BT_BAS_BLS_CHARGE_STATE_DISCHARGING_INACTIVE ==
		     (int)RADIANT_BATTERY_CHARGE_IDLE &&
	     (int)BT_BAS_BLS_CHARGE_LEVEL_CRITICAL == (int)RADIANT_BATTERY_BAS_LEVEL_CRITICAL,
	     "radiant_battery_bas() numbers as Zephyr's BAS does");
#endif
#endif /* CONFIG_BT_BAS */

static void publish_handler(struct k_work *work)
{
	struct radiant_battery_state s;
	enum radiant_battery_level level;
	radiant_battery_listener_t cb;
	void *user;
	bool force;
	bool valid;
	k_spinlock_key_t key;

	ARG_UNUSED(work);

	key = k_spin_lock(&lock);
	s = state;
	valid = state_valid;
	force = force_publish;
	force_publish = false;
	cb = listener;
	user = listener_user;
	k_spin_unlock(&lock, key);

	if (!valid) {
		/* Nothing known yet (the boot-time submit): BAS still gets the
		 * defined "unknown" pair instead of Zephyr's 100 %, the
		 * listener hears nothing until there is a reading. */
#if defined(CONFIG_BT_BAS)
		if (!bas_sent_once) {
			radiant_battery_state_init(&s);
			bas_apply(&s, RADIANT_BATTERY_LEVEL_UNKNOWN);
		}
#endif
		return;
	}
	fill_operating_time(&s);
	level = radiant_battery_level(&s, &thresholds);

	/* Operating time moves every second; it alone is not a change. */
	if (!force && published_once && level == published_level && s.soc_pct == published.soc_pct &&
	    s.mv == published.mv && s.present == published.present &&
	    s.charge == published.charge && s.wired == published.wired) {
		return;
	}
	published = s;
	published_level = level;
	published_once = true;

#if defined(CONFIG_BT_BAS)
	bas_apply(&s, level);
#endif
	if (cb != NULL) {
		cb(&s, level, user);
	}
}

static K_WORK_DEFINE(publish_work, publish_handler);

int radiant_battery_set(const struct radiant_battery_state *s)
{
	k_spinlock_key_t key;

	if (s == NULL || (s->soc_pct > 100u && s->soc_pct != RADIANT_BATTERY_SOC_UNKNOWN)) {
		return -EINVAL;
	}
	key = k_spin_lock(&lock);
	state = *s;
	state_valid = true;
	k_spin_unlock(&lock, key);
	(void)k_work_submit(&publish_work);
	return 0;
}

void radiant_battery_get(struct radiant_battery_state *out)
{
	k_spinlock_key_t key;
	bool valid;

	if (out == NULL) {
		return;
	}
	key = k_spin_lock(&lock);
	*out = state;
	valid = state_valid;
	k_spin_unlock(&lock, key);
	if (!valid) {
		radiant_battery_state_init(out);
	}
	fill_operating_time(out);
}

enum radiant_battery_level radiant_battery_get_level(void)
{
	struct radiant_battery_state s;

	radiant_battery_get(&s);
	return radiant_battery_level(&s, &thresholds);
}

void radiant_battery_get_ant82(uint8_t battery_count, uint8_t battery_index,
			       struct radiant_profile_common_battery *out)
{
	struct radiant_battery_state s;

	radiant_battery_get(&s);
	radiant_battery_ant82(&s, radiant_battery_level(&s, &thresholds), battery_count,
			      battery_index, out);
}

uint8_t radiant_battery_get_sdm(void)
{
	struct radiant_battery_state s;

	radiant_battery_get(&s);
	return radiant_battery_sdm(&s, radiant_battery_level(&s, &thresholds));
}

void radiant_battery_set_listener(radiant_battery_listener_t cb, void *user)
{
	k_spinlock_key_t key = k_spin_lock(&lock);

	listener = cb;
	listener_user = user;
	/* The new listener hears the current state once. */
	force_publish = true;
	k_spin_unlock(&lock, key);
	(void)k_work_submit(&publish_work);
}

void radiant_battery_set_ocv_table(const int32_t ocv_uv[RADIANT_BATTERY_OCV_POINTS])
{
#if defined(CONFIG_RADIANT_BATTERY_INPUT_VOLTAGE)
	k_spinlock_key_t key = k_spin_lock(&lock);

	memcpy(ocv_table, (ocv_uv != NULL) ? ocv_uv : radiant_battery_ocv_li_ion,
	       sizeof(ocv_table));
	k_spin_unlock(&lock, key);
#else
	ARG_UNUSED(ocv_uv);
#endif
}

#if BATTERY_POLLED

/* Owned by poll_work (the system workqueue): polls in a row with a failure. */
static uint8_t read_fails;

/* The input's reading, merged into the state: it owns soc_pct, mv and
 * present; charge, wired and operating time stay as radiant_battery_set()
 * left them. A failed field keeps its last good value
 * (radiant_battery_merge_read()). */
static void merge_reading(const struct radiant_battery_read *r)
{
	k_spinlock_key_t key = k_spin_lock(&lock);

	if (!state_valid) {
		radiant_battery_state_init(&state);
		state_valid = true;
	}
	radiant_battery_merge_read(&state, r, &read_fails, RADIANT_BATTERY_READ_FAIL_LIMIT);
	k_spin_unlock(&lock, key);
	(void)k_work_submit(&publish_work);
}

/* A device that was not ready at boot may come up later (a regulator, a
 * deferred init): checked on every poll, logged once per outage. */
static bool input_ready(void)
{
	static bool warned;

	if (device_is_ready(battery_dev)) {
		warned = false;
		return true;
	}
	if (!warned) {
		LOG_WRN("radiant,battery device %s not ready; polling on", battery_dev->name);
		warned = true;
	}
	return false;
}

static uint16_t uv_to_mv(int64_t uv)
{
	if (uv <= 0) {
		return RADIANT_BATTERY_MV_UNKNOWN;
	}
	uv = (uv + 500) / 1000;
	return (uv > 0xFFFF) ? 0xFFFFu : (uint16_t)uv;
}

#if defined(CONFIG_RADIANT_BATTERY_INPUT_FUEL_GAUGE)
static void read_input(void)
{
	union fuel_gauge_prop_val v;
	/* Presence is optional in fuel gauge drivers: not wanted, so its
	 * absence is not a failure. */
	struct radiant_battery_read r = {
		.want = RADIANT_BATTERY_READ_SOC | RADIANT_BATTERY_READ_MV,
	};

	if (input_ready()) {
		if (fuel_gauge_get_prop(battery_dev, FUEL_GAUGE_RELATIVE_STATE_OF_CHARGE, &v) == 0 &&
		    v.relative_state_of_charge <= 100u) {
			r.soc_pct = v.relative_state_of_charge;
			r.ok |= RADIANT_BATTERY_READ_SOC;
		}
		if (fuel_gauge_get_prop(battery_dev, FUEL_GAUGE_VOLTAGE, &v) == 0) {
			r.mv = uv_to_mv(v.voltage);
			r.ok |= RADIANT_BATTERY_READ_MV;
		}
		if (fuel_gauge_get_prop(battery_dev, FUEL_GAUGE_PRESENT_STATE, &v) == 0) {
			r.present = v.present_state;
			r.ok |= RADIANT_BATTERY_READ_PRESENT;
		}
	}
	merge_reading(&r);
}
#else /* CONFIG_RADIANT_BATTERY_INPUT_VOLTAGE */
static void read_input(void)
{
	struct sensor_value val;
	int32_t table[RADIANT_BATTERY_OCV_POINTS];
	struct radiant_battery_read r = {
		.want = RADIANT_BATTERY_READ_SOC | RADIANT_BATTERY_READ_MV,
	};
	k_spinlock_key_t key;
	int64_t uv;
	int err = -ENODEV;

	if (input_ready()) {
		err = sensor_sample_fetch_chan(battery_dev, SENSOR_CHAN_VOLTAGE);
		if (err == 0) {
			err = sensor_channel_get(battery_dev, SENSOR_CHAN_VOLTAGE, &val);
		}
	}
	if (err != 0) {
		LOG_DBG("voltage read: %d", err);
		merge_reading(&r);
		return;
	}
	uv = sensor_value_to_micro(&val);
	key = k_spin_lock(&lock);
	memcpy(table, ocv_table, sizeof(table));
	k_spin_unlock(&lock, key);
	r.soc_pct = radiant_battery_soc_from_ocv(table, (uv > 0) ? (uint32_t)uv : 0u);
	r.mv = uv_to_mv(uv);
	r.ok = RADIANT_BATTERY_READ_SOC | RADIANT_BATTERY_READ_MV;
	merge_reading(&r);
}
#endif

static void poll_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(poll_work, poll_handler);

static void poll_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	read_input();
	(void)k_work_schedule(&poll_work, K_SECONDS(CONFIG_RADIANT_BATTERY_POLL_S));
}

void radiant_battery_poll_now(void)
{
	(void)k_work_reschedule(&poll_work, K_NO_WAIT);
}

static void battery_poll_start(void)
{
#if defined(CONFIG_RADIANT_BATTERY_INPUT_VOLTAGE)
	memcpy(ocv_table, radiant_battery_ocv_li_ion, sizeof(ocv_table));
#endif
	/* Not gated on device_is_ready(): read_input() checks every poll, so
	 * a device that comes up late is picked up. */
	(void)k_work_schedule(&poll_work, K_NO_WAIT);
}

#else /* !BATTERY_POLLED */

void radiant_battery_poll_now(void)
{
}

static void battery_poll_start(void)
{
}

#endif /* BATTERY_POLLED */

static int battery_sys_init(void)
{
	battery_poll_start();
	/* BAS gets the defined "unknown" pair before any reading. */
	(void)k_work_submit(&publish_work);
	return 0;
}

SYS_INIT(battery_sys_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
