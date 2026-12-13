/* SPDX-License-Identifier: Apache-2.0 */
/*
 * apps/bike_light - an ANT+ bike light on a board: radiant_light_master on
 * the 0x23 broadcast channel, the 0x24 shared channel when it joins a
 * network, and the LED driven by the pattern clock. The bench fixture for
 * the Bike Lights gates (docs/device-profiles.md 3.21): a controller (an
 * Edge, the dongle, tools/ant_light_control.py) connects it, forms a network
 * with it and changes its mode, and three of these flash in step.
 *
 * Channels: 0 is the light's own 0x23 master, 1 the 0x24 shared channel
 * (master on a main light, slave on a secondary), opened and closed as
 * radiant_light_master_action() asks.
 *
 * Contexts: radiant's event thread runs radiant_ant_on_message(), which
 * feeds the light and loads the next page; a work item makes the channel
 * changes; a timer ticks a secondary's pattern clock between the frames it
 * hears; the LED thread samples radiant_light_master_level() every 500 us.
 * `lock` covers the light, the clock, open_kind and the secondary's timer.
 * No radiant_ant_* call is made under it: a call that can change the light's
 * wanted channel only notes it (take_action), and the caller kicks the work
 * item after its own transmission (kick).
 *
 * LEDs: led0 is lit at any level but off, led1 (if the board has one) at
 * HIGH only, so Beacon + steady shows its base on led0 and its pulse on
 * led1.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>
#include <zephyr/spinlock.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_light_master.h>
#include <radiant/radiant_profile_light.h>
#include <radiant/radiant_wire.h>

#include "light_clock.h"
#include "light_glue.h"

LOG_MODULE_REGISTER(bike_light, LOG_LEVEL_INF);

#define LIGHT_CH    0u
#define SHARED_CH   1u
#define ANT_NETWORK 0u
/* Slave search before a secondary gives the main light up: 30 s (2.5 s
 * units), then radiant_light_master_shared_lost(). */
#define SHARED_SEARCH_TIMEOUT 12u
#define LED_POLL_US 500
/* The work item waits this long (50 ms steps) for EVENT_CHANNEL_CLOSED
 * before it unassigns anyway. */
#define CLOSE_WAIT_STEPS 40
/* A shared channel that would not open is tried again after this long, for
 * as long as the light still wants it. */
#define SHARED_RETRY_MS 1000

/* The channel period, 4084 / 32768 s: exact in ticks on a 32768 Hz clock. */
#if CONFIG_SYS_CLOCK_TICKS_PER_SEC == 32768
#define PERIOD_TIMEOUT K_TICKS(RADIANT_PROFILE_LIGHT_PERIOD)
#else
#define PERIOD_TIMEOUT K_USEC(LIGHT_CLOCK_PERIOD_US)
#endif

static const uint8_t ant_plus_key[8] = {0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45};

static struct radiant_light_master lm;
static struct light_clock clk;
static struct k_spinlock lock;

/* ── The shared channel: wanted (from the light's actions) and current ── */

enum shared_kind { SH_NONE = 0, SH_MASTER, SH_SLAVE };

static enum shared_kind want_kind;       /* under lock */
static struct radiant_light_action_args want_args;
static enum shared_kind cur_kind;        /* the work item's */
static struct radiant_light_action_args cur_args;
/* What the events may assume is open: set under `lock` once the channel
 * opened, cleared under `lock` before it is closed, so no event of a
 * channel on its way out is taken for the next one's. */
static enum shared_kind open_kind;
static bool closing;                     /* the work item's: a close started */
static atomic_t closed_seen;             /* EVENT_CHANNEL_CLOSED since then */
static uint8_t close_waits;
static bool kick_wanted;                 /* under lock: the work item must run */

static void shared_work_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(shared_work, shared_work_fn);
static void secondary_tick_fn(struct k_timer *t);
static K_TIMER_DEFINE(secondary_timer, secondary_tick_fn, NULL);

static uint32_t now_us(void)
{
	return (uint32_t)k_ticks_to_us_floor64(k_uptime_ticks());
}

/* After every call that can change the role, `lock` held. Notes what the
 * light wants; the caller calls kick() once it released the lock and sent
 * its frame. */
static void take_action(void)
{
	struct radiant_light_action_args a;
	enum radiant_light_action act = radiant_light_master_action(&lm, &a);

	switch (act) {
	case RADIANT_LIGHT_ACT_OPEN_SHARED_MASTER:
		want_kind = SH_MASTER;
		want_args = a;
		break;
	case RADIANT_LIGHT_ACT_OPEN_SHARED_SLAVE:
		want_kind = SH_SLAVE;
		want_args = a;
		break;
	case RADIANT_LIGHT_ACT_CLOSE_SHARED:
		want_kind = SH_NONE;
		break;
	default:
		return;
	}
	kick_wanted = true;
}

static void kick(void)
{
	bool k;
	k_spinlock_key_t key = k_spin_lock(&lock);

	k = kick_wanted;
	kick_wanted = false;
	k_spin_unlock(&lock, key);
	if (k) {
		(void)k_work_reschedule(&shared_work, K_NO_WAIT);
	}
}

static int shared_open(enum shared_kind kind, const struct radiant_light_action_args *a)
{
	uint8_t type = kind == SH_MASTER ? RADIANT_WIRE_CHANNEL_TYPE_SHARED_MASTER :
					   RADIANT_WIRE_CHANNEL_TYPE_SHARED_SLAVE;
	uint8_t body[8];
	bool acked = false;
	k_spinlock_key_t key;

	if (radiant_ant_channel_assign(SHARED_CH, type, ANT_NETWORK, 0u) != 0 ||
	    radiant_ant_channel_id_set(SHARED_CH, a->device_number,
				       RADIANT_PROFILE_LIGHT_SHARED_DEVICE_TYPE,
				       a->trans_type) != 0 ||
	    radiant_ant_channel_period_set(SHARED_CH, RADIANT_PROFILE_LIGHT_PERIOD) != 0 ||
	    radiant_ant_channel_radio_freq_set(SHARED_CH, RADIANT_PROFILE_LIGHT_RF_FREQ) != 0 ||
	    (kind == SH_SLAVE &&
	     radiant_ant_channel_search_timeout_set(SHARED_CH, SHARED_SEARCH_TIMEOUT) != 0)) {
		LOG_ERR("shared channel set-up refused");
		(void)radiant_ant_channel_unassign(SHARED_CH);
		return -EIO;
	}
	if (radiant_ant_channel_open(SHARED_CH) != 0) {
		LOG_ERR("shared channel open refused");
		(void)radiant_ant_channel_unassign(SHARED_CH);
		return -EIO;
	}
	/* The first frame once it is open (a write before is refused): a
	 * master's first message, a slave's reply buffer, which also sets its
	 * shared address. */
	key = k_spin_lock(&lock);
	(void)radiant_light_master_next_shared(&lm, body, &acked);
	take_action();
	open_kind = kind;
	k_spin_unlock(&lock, key);
	(void)radiant_ant_broadcast_message_tx(SHARED_CH, 8u, body);
	kick();
	LOG_INF("shared %s open: #%u tt 0x%02x",
		kind == SH_MASTER ? "master" : "slave", a->device_number, a->trans_type);
	return 0;
}

/* Brings the shared channel to what the light wants: close (and unassign,
 * which may need a few tries while the close completes), then open. */
static void shared_work_fn(struct k_work *w)
{
	enum shared_kind kind;
	struct radiant_light_action_args a;
	k_spinlock_key_t key;

	ARG_UNUSED(w);
	key = k_spin_lock(&lock);
	kind = want_kind;
	a = want_args;
	k_spin_unlock(&lock, key);

	if (cur_kind != SH_NONE &&
	    (kind != cur_kind || a.device_number != cur_args.device_number ||
	     a.trans_type != cur_args.trans_type)) {
		if (!closing) {
			bool lost;

			closing = true;
			close_waits = 0u;
			key = k_spin_lock(&lock);
			lost = open_kind == SH_NONE; /* the slave closed itself */
			open_kind = SH_NONE;         /* 0x23 is the reference again */
			k_timer_stop(&secondary_timer);
			k_spin_unlock(&lock, key);
			if (!lost) {
				(void)radiant_ant_channel_close(SHARED_CH);
			}
		}
		/* Unassign only after its EVENT_CHANNEL_CLOSED went by, so
		 * no event of this channel is read as the next one's. */
		if ((atomic_get(&closed_seen) == 0 && close_waits++ < CLOSE_WAIT_STEPS) ||
		    radiant_ant_channel_unassign(SHARED_CH) != 0) {
			(void)k_work_reschedule(&shared_work, K_MSEC(50));
			return;
		}
		(void)atomic_set(&closed_seen, 0);
		closing = false;
		cur_kind = SH_NONE;
		LOG_INF("shared channel closed");
	}
	if (kind != SH_NONE && cur_kind == SH_NONE) {
		if (shared_open(kind, &a) == 0) {
			cur_kind = kind;
			cur_args = a;
		} else {
			/* Nothing else would run this again until the light
			 * changes its mind: the role would stay unserved. */
			(void)k_work_reschedule(&shared_work, K_MSEC(SHARED_RETRY_MS));
		}
	}
}

/* ── Pattern clock ────────────────────────────────────────────────────── */

/* `lock` held. */
static void clock_event(bool rx)
{
	if (light_clock_event(&clk, now_us(), rx)) {
		radiant_light_master_tick(&lm);
	}
}

static void secondary_tick_fn(struct k_timer *t)
{
	k_spinlock_key_t key = k_spin_lock(&lock);

	ARG_UNUSED(t);
	clock_event(false);
	k_spin_unlock(&lock, key);
}

/* ── Radio events (radiant's event thread) ────────────────────────────── */

static bool is_data(uint8_t id)
{
	return id == RADIANT_WIRE_MESG_BROADCAST_DATA_ID ||
	       id == RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID ||
	       id == RADIANT_WIRE_MESG_BURST_DATA_ID;
}

/* `lock` held: a transmission of the reference channel. */
static void clock_tx(void)
{
	light_tx_ticks(&lm, &clk, now_us());
}

static void on_light_tx(void)
{
	uint8_t body[8];
	k_spinlock_key_t key = k_spin_lock(&lock);

	/* The 0x23 channel is the reference while there is no shared master
	 * (a secondary has its timer). The tick first: light_glue.h. */
	if (open_kind == SH_NONE) {
		clock_tx();
	}
	radiant_light_master_next(&lm, body);
	take_action();
	k_spin_unlock(&lock, key);
	(void)radiant_ant_broadcast_message_tx(LIGHT_CH, 8u, body);
	kick();
}

static void on_shared_master_tx(void)
{
	uint8_t body[8];
	bool acked = false;
	bool have;
	radiant_ant_err_t rc = RADIANT_WIRE_RESPONSE_NO_ERROR;
	k_spinlock_key_t key = k_spin_lock(&lock);

	if (open_kind != SH_MASTER) {
		k_spin_unlock(&lock, key);
		return;
	}
	have = light_main_shared_tx(&lm, &clk, now_us(), body, &acked) == 0;
	take_action();
	k_spin_unlock(&lock, key);
	if (have) {
		rc = acked ? radiant_ant_acknowledge_message_tx(SHARED_CH, 8u, body) :
			     radiant_ant_broadcast_message_tx(SHARED_CH, 8u, body);
	}
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_DBG("shared frame 0x%02x refused: %d", body[1], (int)rc);
	}
	kick();
}

static void on_shared_rx(const uint8_t *frame)
{
	uint8_t reply[8];
	bool acked;
	bool have_reply = false;
	k_spinlock_key_t key = k_spin_lock(&lock);

	if (open_kind == SH_NONE) {
		k_spin_unlock(&lock, key);
		return;
	}
	if (open_kind == SH_SLAVE) {
		/* Its message counted, then the frame (light_glue.h). */
		(void)light_secondary_rx(&lm, &clk, now_us(), frame);
	} else {
		(void)radiant_light_master_rx_shared(&lm, frame);
	}
	take_action();
	if (open_kind == SH_SLAVE) {
		have_reply = radiant_light_master_next_shared(&lm, reply, &acked) == 0;
		take_action();
		/* Re-lock the timer to this frame (one addressed to this
		 * light or to every light; the others never reach us): the
		 * next message is a period on, heard or not. Under the lock,
		 * so a close cannot stop it in between. */
		k_timer_start(&secondary_timer, PERIOD_TIMEOUT, PERIOD_TIMEOUT);
	}
	k_spin_unlock(&lock, key);
	if (have_reply) {
		(void)radiant_ant_broadcast_message_tx(SHARED_CH, 8u, reply);
	}
	kick();
}

void radiant_ant_on_message(const struct radiant_ant_msg *msg)
{
	if (msg == NULL || msg->data == NULL || msg->len < 1u) {
		return;
	}
	if (msg->id == RADIANT_WIRE_MESG_RESPONSE_EVENT_ID &&
	    msg->len >= RADIANT_WIRE_MESG_RESPONSE_EVENT_SIZE &&
	    msg->data[1] == RADIANT_WIRE_MESG_EVENT_ID) {
		uint8_t ch = msg->data[0];
		uint8_t code = msg->data[2];

		if (ch == LIGHT_CH && code == RADIANT_WIRE_EVENT_TX) {
			on_light_tx();
		} else if (ch == SHARED_CH &&
			   (code == RADIANT_WIRE_EVENT_TX ||
			    code == RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED ||
			    code == RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED)) {
			/* An acknowledged message ends in a transfer event
			 * instead of EVENT_TX (and none comes while it is in
			 * flight: clock_tx counts the periods). */
			on_shared_master_tx();
		} else if (ch == SHARED_CH && code == RADIANT_WIRE_EVENT_CHANNEL_CLOSED) {
			k_spinlock_key_t key = k_spin_lock(&lock);

			if (open_kind == SH_SLAVE) {
				/* Not closed by us (that clears open_kind
				 * first): its search timed out, the main light
				 * is gone (5.2.5). */
				LOG_INF("shared slave lost the main light");
				open_kind = SH_NONE;
				k_timer_stop(&secondary_timer);
				radiant_light_master_shared_lost(&lm);
				take_action();
			}
			k_spin_unlock(&lock, key);
			(void)atomic_set(&closed_seen, 1);
			kick();
		}
		return;
	}
	if (is_data(msg->id) && msg->len >= 9u) {
		if (msg->data[0] == LIGHT_CH) {
			k_spinlock_key_t key = k_spin_lock(&lock);
			int rc = radiant_light_master_rx(&lm, &msg->data[1]);

			take_action();
			k_spin_unlock(&lock, key);
			kick();
			LOG_DBG("controller page 0x%02x: %d", msg->data[1], rc);
		} else if (msg->data[0] == SHARED_CH) {
			on_shared_rx(&msg->data[1]);
		}
	}
}

/* ── LEDs ─────────────────────────────────────────────────────────────── */

#if DT_NODE_HAS_STATUS(DT_ALIAS(led0), okay)
static const struct gpio_dt_spec led_on = GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);
#define HAVE_LED_ON 1
#endif
#if DT_NODE_HAS_STATUS(DT_ALIAS(led1), okay)
static const struct gpio_dt_spec led_high = GPIO_DT_SPEC_GET(DT_ALIAS(led1), gpios);
#define HAVE_LED_HIGH 1
#endif

static void led_thread_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
#if defined(HAVE_LED_ON)
	(void)gpio_pin_configure_dt(&led_on, GPIO_OUTPUT_INACTIVE);
#endif
#if defined(HAVE_LED_HIGH)
	(void)gpio_pin_configure_dt(&led_high, GPIO_OUTPUT_INACTIVE);
#endif
	for (;;) {
		k_spinlock_key_t key = k_spin_lock(&lock);
		uint8_t level = radiant_light_master_level(&lm, light_clock_since(&clk, now_us()),
							   NULL);

		k_spin_unlock(&lock, key);
#if defined(HAVE_LED_ON)
		(void)gpio_pin_set_dt(&led_on, level != RADIANT_PROFILE_LIGHT_LEVEL_OFF);
#endif
#if defined(HAVE_LED_HIGH)
		(void)gpio_pin_set_dt(&led_high, level == RADIANT_PROFILE_LIGHT_LEVEL_HIGH);
#endif
		ARG_UNUSED(level);
		k_usleep(LED_POLL_US);
	}
}

K_THREAD_DEFINE(led_thread, 1024, led_thread_fn, NULL, NULL, NULL, K_PRIO_COOP(2), 0,
		0);

/* ── Shell ────────────────────────────────────────────────────────────── */

static const char *role_name(enum radiant_light_role r)
{
	switch (r) {
	case RADIANT_LIGHT_MAIN:      return "main";
	case RADIANT_LIGHT_SECONDARY: return "secondary";
	default:                      return "unconnected";
	}
}

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	k_spinlock_key_t key = k_spin_lock(&lock);
	enum radiant_light_role role = lm.role;
	uint8_t index = lm.index;
	uint8_t mode = lm.mode;
	uint8_t n_sec = lm.n_secondaries;
	uint32_t tick = lm.tick;
	uint32_t origin = lm.phase_origin;

	k_spin_unlock(&lock, key);
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(sh, "#%u tt 0x%02x: %s, index %u, mode %u, %u secondaries, "
		    "network count %u, shared %s", CONFIG_BIKE_LIGHT_DEVICE_NUMBER,
		    CONFIG_BIKE_LIGHT_TRANS_TYPE, role_name(role), index, mode, n_sec,
		    (unsigned int)(uint16_t)(tick - origin),
		    open_kind == SH_MASTER ? "master" : open_kind == SH_SLAVE ? "slave" : "none");
	return 0;
}

/* `light mode <n>`: as a Light Settings for every light from a controller
 * would, so the LED can be checked without one (it counts as a controller
 * message, 5.2.5). */
static int cmd_mode(const struct shell *sh, size_t argc, char **argv)
{
	struct radiant_profile_light_settings s;
	uint8_t body[8];
	unsigned long v;
	char *end;
	int rc;
	k_spinlock_key_t key;

	v = strtoul(argv[1], &end, 10);
	if (argc != 2 || *end != '\0' || v > 63u) {
		shell_error(sh, "mode 0-63 (0: beam off)");
		return -EINVAL;
	}
	memset(&s, 0, sizeof(s));
	s.light_index = 0u;
	s.controller_id = 0xFEu;
	s.light_type = RADIANT_PROFILE_LIGHT_CMD_TYPE_ANY;
	s.adjustment = 0xFFu;
	s.beam = v == 0u ? RADIANT_PROFILE_LIGHT_BEAM_OFF : RADIANT_PROFILE_LIGHT_BEAM_LOW;
	s.mode = (uint8_t)v;
	key = k_spin_lock(&lock);
	s.seq = (uint8_t)((lm.seq + 1u) % RADIANT_PROFILE_LIGHT_SEQ_UNINIT);
	rc = radiant_profile_light_encode_settings(&s, body);
	if (rc == 0) {
		rc = radiant_light_master_rx(&lm, body);
		take_action();
	}
	k_spin_unlock(&lock, key);
	kick();
	if (rc != 0) {
		shell_error(sh, "refused: %d", rc);
	}
	return rc;
}

SHELL_STATIC_SUBCMD_SET_CREATE(light_cmds,
	SHELL_CMD_ARG(status, NULL, "role, index, mode, pattern clock", cmd_status, 1, 0),
	SHELL_CMD_ARG(mode, NULL, "<0-63>: set the mode as a controller would", cmd_mode, 2, 0),
	SHELL_SUBCMD_SET_END);
SHELL_CMD_REGISTER(light, &light_cmds, "bike light", NULL);

/* ── Start ────────────────────────────────────────────────────────────── */

/* radiant_light_master_init() refuses a power-up mode the light does not
 * advertise, and the light would never reach the air. */
BUILD_ASSERT(BIKE_LIGHT_MODE_ADVERTISED(CONFIG_BIKE_LIGHT_INITIAL_MODE),
	     "CONFIG_BIKE_LIGHT_INITIAL_MODE must be 0, 1, 6, 7, 62 or 63 (light_glue.h)");

static void apply(void *ctx, uint8_t mode, bool high_beam, uint8_t intensity)
{
	ARG_UNUSED(ctx);
	LOG_INF("mode %u%s, intensity %u", mode, high_beam ? ", high beam" : "", intensity);
}

int main(void)
{
	struct radiant_light_master_cfg cfg;
	uint8_t body[8];
	int err;

	memset(&cfg, 0, sizeof(cfg));
	cfg.light_type = CONFIG_BIKE_LIGHT_TYPE;
	cfg.std_modes = BIKE_LIGHT_STD_MODES;
	cfg.beacon_modes = BIKE_LIGHT_BEACON_MODES;
	cfg.battery_capacity = 0xFFu;
	cfg.battery = RADIANT_PROFILE_LIGHT_BATTERY_GOOD;
	cfg.initial_mode = CONFIG_BIKE_LIGHT_INITIAL_MODE;
	cfg.id.hw_revision = 1u;
	cfg.id.manufacturer_id = CONFIG_BIKE_LIGHT_MANUFACTURER_ID;
	cfg.id.model_number = 1u;
	cfg.id.sw_revision_main = 1u;
	cfg.id.sw_revision_supplemental = 0xFFu;
	cfg.id.serial_number = CONFIG_BIKE_LIGHT_DEVICE_NUMBER;
	cfg.device_number = CONFIG_BIKE_LIGHT_DEVICE_NUMBER;
	cfg.trans_type = CONFIG_BIKE_LIGHT_TRANS_TYPE;
	cfg.apply = apply;
	(void)atomic_set(&closed_seen, 0);
	err = radiant_light_master_init(&lm, &cfg);
	if (err != 0) {
		LOG_ERR("radiant_light_master_init: %d", err);
		return 0;
	}
	LOG_INF("RadiANT bike light: ANT+ 0x23 #%u tt 0x%02x, manufacturer %u",
		CONFIG_BIKE_LIGHT_DEVICE_NUMBER, CONFIG_BIKE_LIGHT_TRANS_TYPE,
		CONFIG_BIKE_LIGHT_MANUFACTURER_ID);

	if (radiant_ant_init() != RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    radiant_ant_network_address_set(ANT_NETWORK, ant_plus_key) !=
		    RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    radiant_ant_channel_assign(LIGHT_CH, RADIANT_WIRE_CHANNEL_TYPE_MASTER, ANT_NETWORK,
				       0u) != RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    radiant_ant_channel_id_set(LIGHT_CH, CONFIG_BIKE_LIGHT_DEVICE_NUMBER,
				       RADIANT_PROFILE_LIGHT_DEVICE_TYPE,
				       CONFIG_BIKE_LIGHT_TRANS_TYPE) != RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    radiant_ant_channel_period_set(LIGHT_CH, RADIANT_PROFILE_LIGHT_PERIOD) !=
		    RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    radiant_ant_channel_radio_freq_set(LIGHT_CH, RADIANT_PROFILE_LIGHT_RF_FREQ) !=
		    RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("0x23 channel set-up refused");
		return 0;
	}
	if (radiant_ant_channel_open(LIGHT_CH) != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("0x23 channel open refused");
		return 0;
	}
	/* The first page once it is open (a write before is refused). */
	{
		k_spinlock_key_t key = k_spin_lock(&lock);

		radiant_light_master_next(&lm, body);
		take_action();
		k_spin_unlock(&lock, key);
	}
	(void)radiant_ant_broadcast_message_tx(LIGHT_CH, 8u, body);
	kick();
	return 0;
}
