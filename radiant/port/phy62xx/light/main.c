/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A RadiANT bike light on a PHY62xx module (the Ai-Thinker PB-03F), with no
 * operating system: apps/bike_light's light in one main loop.
 *
 * What it does is apps/bike_light's (docs/device-profiles.md 3.21): the
 * light's own 0x23 master channel, and the 0x24 shared channel when a head
 * unit puts it in a network (master as the main light, slave as a
 * secondary), with radiant_light_master deciding everything and the LED
 * following its pattern clock. The pattern clock, the dimming, the button,
 * the mode to wake up in and the order of ticks are apps/bike_light's own
 * headers, shared.
 *
 * Contexts: the radio's interrupts (radiant_radio_phy62xx.c) and this loop.
 * radiant_ant_on_message() runs in the loop, from radiant_ant_poll(), and so
 * does everything else here: no locks are needed. What bike_light does in a
 * work item or a timer is a due time checked each time round.
 *
 * Not here: group sync across riders. It needs a scan for any 0x23 light,
 * and this radio matches one device number at a time (its 4-byte sync word
 * holds part of it). The light keeps its own network's timing.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_light_master.h>
#include <radiant/radiant_profile_light.h>
#include <radiant/radiant_radio_hal.h>
#include <radiant/radiant_sched.h>
#include <radiant/radiant_wire.h>

#include "phy62xx_board.h"
#include "phy62xx_store.h"
#include "radiant_phy62xx.h"

#include "light_config.h"

/* apps/bike_light's pure helpers. Dimming is software PWM here, so the
 * light advertises the dimmed steady modes 2-5 as a PWM light does. */
#define CONFIG_BIKE_LIGHT_PWM 1
#include "light_button.h"
#include "light_clock.h"
#include "light_duty.h"
#include "light_glue.h"
#include "light_last.h"
#include "light_slot.h"
#include "light_wake.h"

#define LIGHT_CH  0u
#define SHARED_CH 1u
#define ANT_NETWORK 0u
/* Slave search before a secondary gives the main light up: 30 s. */
#define SHARED_SEARCH_TIMEOUT 12u
#define CLOSE_WAIT_STEPS 40
#define CLOSE_WAIT_US 50000u
#define SHARED_RETRY_US 1000000u
/* How far from half a period the shared master may open. */
#define SHARED_PHASE_SLACK_US 2000u
/* Software PWM: 500 Hz. */
#define PWM_PERIOD_US 2000u
/* How often the button and the store are looked at. */
#define HOUSE_LOOK_US 5000u
/* The most the light waits, already dark, for its network and its channels
 * to close. */
#define OFF_CLOSE_MS 3000u
/* A light sends 8 times a second: silent for this long, its radio hangs and
 * the watchdog is not fed any more. */
#define RADIO_DEAD_US 20000000u
#define NEVER RADIANT_TIME_NEVER

#define HAVE_BUTTON (LIGHT_BUTTON_GPIO >= 0)
_Static_assert(!HAVE_BUTTON || (LIGHT_BUTTON_GPIO <= 22 && LIGHT_BUTTON_GPIO != 2 &&
				LIGHT_BUTTON_GPIO != 3 && LIGHT_BUTTON_GPIO != LIGHT_LED_GPIO &&
				(!LIGHT_CONSOLE || (LIGHT_BUTTON_GPIO != PHY62XX_UART_TX_GPIO &&
						    LIGHT_BUTTON_GPIO != PHY62XX_UART_RX_GPIO))),
	       "LIGHT_BUTTON_GPIO: 0-22, not the debug port (2, 3), the LED or the console");

_Static_assert(BIKE_LIGHT_MODE_ADVERTISED(LIGHT_INITIAL_MODE),
	       "LIGHT_INITIAL_MODE must be a mode the light advertises: 0-7, 62 or 63");

static const uint8_t ant_plus_key[8] = {0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45};

static struct radiant_light_master lm;
static struct light_clock clk;
static uint8_t shown_intensity;

/* ── The shared channel: wanted (from the light's actions) and current ── */

enum shared_kind { SH_NONE = 0, SH_MASTER, SH_SLAVE };

static enum shared_kind want_kind;
static struct radiant_light_action_args want_args;
static enum shared_kind cur_kind;
static struct radiant_light_action_args cur_args;
static enum shared_kind open_kind; /* what the events may assume is open */
static bool closing;
static bool closed_seen;
static uint8_t close_waits;
static bool kick_wanted;

/* bike_light's work item and timer, as due times on the radio clock. */
static radiant_time_t shared_due = NEVER;
static radiant_time_t secondary_due = NEVER;
/* The light's own last 0x23 frame: the shared channel opens half a period
 * from it (shared_work()). */
static radiant_time_t light_tx_at;
/* A secondary: the main's last shared frame, and the 0x23 move. */
static radiant_time_t shared_rx_at;
static radiant_time_t phase_check_due;
static bool rephasing;       /* 0x23 closed (or closing) to move */
static radiant_time_t reopen_due; /* then: open it by this time anyway */
static unsigned int rephases;

/* The rider switched the light off: dark, and no controller changes it. */
static enum {
	OFF_NO = 0,
	OFF_NETWORK, /* the secondaries are told, the shared channel closes */
	OFF_RADIO,   /* the 0x23 channel closes */
	OFF_STORE,   /* the mode to wake up in is written */
	OFF_BUTTON,  /* until the button is up: then the chip goes off */
} off;
static bool off_wake; /* pressed again meanwhile: a restart, not off */
#if LIGHT_CONSOLE
static bool off_stay; /* the last look, at the hold `p`'s: quiet, not off */
#endif
static bool light_closed;         /* EVENT_CHANNEL_CLOSED on 0x23 */
static radiant_time_t radio_seen; /* the radio reported something */

static struct {
	unsigned int light_tx, shared_tx, shared_fail, shared_rx;
} counts;
/* The longest radiant_ant_poll(): it must stay well inside ANT's 1.56 ms
 * acknowledgement turnaround (phy62xx_board.h, PHY62XX_SYS_CLK). */
static uint32_t poll_max_us;

static uint32_t now_us(void)
{
	return (uint32_t)radiant_radio_now();
}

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
	if (kick_wanted) {
		kick_wanted = false;
		shared_due = 0u;
	}
}

static int shared_open(enum shared_kind kind, const struct radiant_light_action_args *a)
{
	uint8_t type = kind == SH_MASTER ? RADIANT_WIRE_CHANNEL_TYPE_SHARED_MASTER :
					   RADIANT_WIRE_CHANNEL_TYPE_SHARED_SLAVE;
	uint8_t body[8];
	bool acked = false;
	bool have;

	if (radiant_ant_channel_assign(SHARED_CH, type, ANT_NETWORK, 0u) != 0 ||
	    radiant_ant_channel_id_set(SHARED_CH, a->device_number,
				       RADIANT_PROFILE_LIGHT_SHARED_DEVICE_TYPE, a->trans_type) != 0 ||
	    radiant_ant_channel_period_set(SHARED_CH, RADIANT_PROFILE_LIGHT_PERIOD) != 0 ||
	    radiant_ant_channel_radio_freq_set(SHARED_CH, RADIANT_PROFILE_LIGHT_RF_FREQ) != 0 ||
	    radiant_ant_channel_radio_tx_power_set(SHARED_CH, LIGHT_TX_POWER_LEVEL, 0u) != 0 ||
	    (kind == SH_SLAVE &&
	     radiant_ant_channel_search_timeout_set(SHARED_CH, SHARED_SEARCH_TIMEOUT) != 0)) {
		phy62xx_uart_puts("shared open refused\r\n");
		(void)radiant_ant_channel_unassign(SHARED_CH);
		return -1;
	}
	if (radiant_ant_channel_open(SHARED_CH) != 0) {
		phy62xx_uart_puts("shared open refused\r\n");
		(void)radiant_ant_channel_unassign(SHARED_CH);
		return -1;
	}
	/* The first frame once it is open: a master's first message, a
	 * slave's reply buffer. */
	have = radiant_light_master_next_shared(&lm, body, &acked) == 0;
	take_action();
	open_kind = kind;
	if (have) {
		(void)radiant_ant_broadcast_message_tx(SHARED_CH, 8u, body);
	}
	kick();
	phy62xx_uart_printf("shared %s open: #%u tt 0x%02x\r\n",
			    kind == SH_MASTER ? "master" : "slave", a->device_number, a->trans_type);
	return 0;
}

/* Brings the shared channel to what the light wants (bike_light's work). */
static void shared_work(void)
{
	enum shared_kind kind = want_kind;
	struct radiant_light_action_args a = want_args;

	shared_due = NEVER;
	if (cur_kind != SH_NONE &&
	    (closing || kind != cur_kind || a.device_number != cur_args.device_number ||
	     a.trans_type != cur_args.trans_type)) {
		if (!closing) {
			bool lost = open_kind == SH_NONE; /* the slave closed itself */

			closing = true;
			close_waits = 0u;
			open_kind = SH_NONE;
			secondary_due = NEVER;
			shared_rx_at = 0u; /* the old main's grid is not the next one's */
			if (!lost) {
				(void)radiant_ant_channel_close(SHARED_CH);
			}
		}
		if ((!closed_seen && close_waits++ < CLOSE_WAIT_STEPS) ||
		    radiant_ant_channel_unassign(SHARED_CH) != 0) {
			shared_due = radiant_radio_now() + CLOSE_WAIT_US;
			return;
		}
		closed_seen = false;
		closing = false;
		cur_kind = SH_NONE;
		phy62xx_uart_puts("shared channel closed\r\n");
	}
	if (kind != SH_NONE && cur_kind == SH_NONE) {
		/* A master's first frame comes a period after it opens, and
		 * its phase stays: open half a period from the 0x23 channel's
		 * frame, so the two masters' slots (each a frame and a reply
		 * window) are as far apart as they can be. Opened just after
		 * a 0x23 frame, every shared slot fell inside the radio's arm
		 * lead behind the 0x23 channel's work and was missed (bench,
		 * 2026-12-17). A slave follows its master's phase: no wait. */
		if (kind == SH_MASTER && light_tx_at != 0u) {
			radiant_time_t now = radiant_radio_now();
			radiant_time_t at = light_tx_at + LIGHT_CLOCK_PERIOD_US / 2u;

			while (at + SHARED_PHASE_SLACK_US < now) {
				at += LIGHT_CLOCK_PERIOD_US;
			}
			if (now + SHARED_PHASE_SLACK_US < at) {
				shared_due = at;
				return;
			}
		}
		if (shared_open(kind, &a) == 0) {
			cur_kind = kind;
			cur_args = a;
		} else {
			shared_due = radiant_radio_now() + SHARED_RETRY_US;
		}
	}
}

/* Both channels closed, for good: nothing opens one again. */
static void radio_close(void)
{
	rephasing = false;      /* a CLOSED event must not reopen 0x23 */
	open_kind = SH_NONE;    /* nor count as the main light lost */
	shared_due = NEVER;
	secondary_due = NEVER;
	light_closed = false;
	(void)radiant_ant_channel_close(LIGHT_CH);
	if (cur_kind != SH_NONE) {
		(void)radiant_ant_channel_close(SHARED_CH);
	}
}

/* ── A secondary's 0x23 slot, away from its main's shared slot ───────── */

/* EVENT_CHANNEL_CLOSED on 0x23, or the wait for it timed out, or an open
 * was refused: open the channel again. A master's first frame is a period
 * after it opens, plus the offset (radiant_channel.h). Refused (still
 * closing), it is tried again a second later: the light must not stay off
 * the air. */
static void light_reopen(void)
{
	uint8_t body[8];
	uint32_t off_us;
	radiant_time_t now = radiant_radio_now();

	if (!rephasing) {
		return;
	}
	off_us = light_slot_reopen_us((uint32_t)now, (uint32_t)shared_rx_at);
	if (radiant_ant_channel_open_with_offset(LIGHT_CH, light_slot_offset_counts(off_us)) !=
		    RADIANT_WIRE_RESPONSE_NO_ERROR &&
	    radiant_ant_channel_open(LIGHT_CH) != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		reopen_due = now + SHARED_RETRY_US;
		phy62xx_uart_puts("0x23 reopen refused\r\n");
		return;
	}
	rephasing = false;
	light_tx_at = 0u;
	rephases++;
	/* A page for the first frame, as at start-up (main()). */
	radiant_light_master_next(&lm, body);
	take_action();
	(void)radiant_ant_broadcast_message_tx(LIGHT_CH, 8u, body);
	kick();
	phy62xx_uart_puts("0x23 moved from the shared slot\r\n");
}

/* Once a second (light_slot.h): a skipped slot keeps its grid, so the
 * last frame of each channel still places it. A move under way is seen
 * through even if the shared channel has gone meanwhile. */
static void phase_check(radiant_time_t now)
{
	if (rephasing) {
		if (now >= reopen_due) {
			light_reopen();
		}
		return;
	}
	if (open_kind != SH_SLAVE || now < phase_check_due) {
		return;
	}
	phase_check_due = now + LIGHT_SLOT_CHECK_US;
	if (!light_slot_crossing((uint32_t)now, (uint32_t)light_tx_at, (uint32_t)shared_rx_at)) {
		return;
	}
	if (radiant_ant_channel_close(LIGHT_CH) == RADIANT_WIRE_RESPONSE_NO_ERROR) {
		rephasing = true;
		/* EVENT_CHANNEL_CLOSED reopens it; if that event is lost,
		 * this does, as the shared channel's close does. */
		reopen_due = now + (radiant_time_t)CLOSE_WAIT_STEPS * CLOSE_WAIT_US;
	}
}

/* ── Radio events ─────────────────────────────────────────────────────── */

static bool is_data(uint8_t id)
{
	return id == RADIANT_WIRE_MESG_BROADCAST_DATA_ID ||
	       id == RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID ||
	       id == RADIANT_WIRE_MESG_BURST_DATA_ID;
}

static void on_light_tx(void)
{
	uint8_t body[8];

	/* The 0x23 channel is the reference while there is no shared master
	 * (a secondary has its own timer). The tick first: light_glue.h. */
	light_tx_at = radiant_radio_now();
	if (open_kind == SH_NONE) {
		light_tx_ticks(&lm, &clk, now_us());
	}
	radiant_light_master_next_at(&lm, body, light_group_tx_us(&clk, now_us()));
	take_action();
	(void)radiant_ant_broadcast_message_tx(LIGHT_CH, 8u, body);
	kick();
}

static void on_shared_master_tx(void)
{
	uint8_t body[8];
	bool acked = false;

	if (open_kind != SH_MASTER) {
		return;
	}
	if (light_main_shared_tx(&lm, &clk, now_us(), body, &acked) == 0) {
		take_action();
		(void)(acked ? radiant_ant_acknowledge_message_tx(SHARED_CH, 8u, body)
			     : radiant_ant_broadcast_message_tx(SHARED_CH, 8u, body));
	} else {
		take_action();
	}
	kick();
}

static void on_shared_rx(const uint8_t *frame)
{
	uint8_t reply[8];
	bool acked;
	bool have_reply = false;

	if (open_kind == SH_NONE) {
		return;
	}
	if (open_kind == SH_SLAVE) {
		shared_rx_at = radiant_radio_now();
		(void)light_secondary_rx(&lm, &clk, now_us(), frame);
	} else {
		(void)radiant_light_master_rx_shared(&lm, frame);
	}
	take_action();
	if (open_kind == SH_SLAVE) {
		have_reply = radiant_light_master_next_shared(&lm, reply, &acked) == 0;
		take_action();
		/* The next message is a period on, heard or not. */
		secondary_due = radiant_radio_now() + LIGHT_CLOCK_PERIOD_US;
	}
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
	radio_seen = radiant_radio_now();
	if (msg->id == RADIANT_WIRE_MESG_RESPONSE_EVENT_ID &&
	    msg->len >= RADIANT_WIRE_MESG_RESPONSE_EVENT_SIZE &&
	    msg->data[1] == RADIANT_WIRE_MESG_EVENT_ID) {
		uint8_t ch = msg->data[0];
		uint8_t code = msg->data[2];

		if (ch == LIGHT_CH && code == RADIANT_WIRE_EVENT_TX) {
			counts.light_tx++;
			on_light_tx();
		} else if (ch == SHARED_CH &&
			   (code == RADIANT_WIRE_EVENT_TX ||
			    code == RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED ||
			    code == RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED)) {
			if (code == RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED) {
				counts.shared_fail++;
			} else {
				counts.shared_tx++;
			}
			on_shared_master_tx();
		} else if (ch == LIGHT_CH && code == RADIANT_WIRE_EVENT_CHANNEL_CLOSED) {
			light_closed = true;
			light_reopen();
		} else if (ch == SHARED_CH && code == RADIANT_WIRE_EVENT_CHANNEL_CLOSED) {
			if (open_kind == SH_SLAVE) {
				/* Not closed by us: its search timed out, the main
				 * light is gone (5.2.5). */
				phy62xx_uart_puts("shared slave lost the main light\r\n");
				open_kind = SH_NONE;
				secondary_due = NEVER;
				shared_rx_at = 0u;
				radiant_light_master_shared_lost(&lm);
				take_action();
			}
			closed_seen = true;
			kick();
		}
		return;
	}
	if (is_data(msg->id) && msg->len >= 9u) {
		if (msg->data[0] == LIGHT_CH && off == OFF_NO) {
			(void)radiant_light_master_rx(&lm, &msg->data[1]);
			take_action();
			kick();
		} else if (msg->data[0] == SHARED_CH) {
			counts.shared_rx++;
			on_shared_rx(&msg->data[1]);
		}
	}
}

/* ── Light ────────────────────────────────────────────────────────────── */

static void apply(void *ctx, uint8_t mode, bool high_beam, uint8_t intensity)
{
	(void)ctx;
	shown_intensity = intensity;
	phy62xx_uart_printf("mode %u%s, intensity %u\r\n", mode, high_beam ? ", high beam" : "",
			    intensity);
}

#if LIGHT_CONSOLE
/* The LED's duty as it was driven, since the last `s`. */
static uint32_t duty_on_us, duty_all_us;

static void duty_count(uint32_t now, bool on)
{
	static uint32_t at;
	static bool was;

	duty_all_us += now - at;
	duty_on_us += was ? now - at : 0u;
	/* Hours without an `s`: older time counts less, and neither wraps. */
	if ((duty_all_us >> 31) != 0u) {
		duty_all_us >>= 1;
		duty_on_us >>= 1;
	}
	at = now;
	was = on;
}
#endif

/* The LED, by software PWM: the duty the pattern asks for, this instant. */
static void led_update(radiant_time_t now)
{
	bool on;
	uint8_t level = radiant_light_master_output(&lm, light_clock_since(&clk, (uint32_t)now));
	uint8_t duty = light_duty(lm.mode, level, shown_intensity,
				  radiant_light_master_overrides(&lm));
	uint32_t pos = (uint32_t)(now % PWM_PERIOD_US);

	on = off == OFF_NO && pos * LIGHT_DUTY_MAX < (uint32_t)duty * PWM_PERIOD_US;
	phy62xx_gpio_set(LIGHT_LED_GPIO, on);
#if LIGHT_CONSOLE
	duty_count((uint32_t)now, on);
#endif
}

/* ── Button, off and the mode to wake up in ───────────────────────────── */

static struct light_button button;
#if LIGHT_CONSOLE
static uint32_t press_end; /* `p`: the button counts as down until then */
static enum { PRESS_NONE = 0, PRESS_P, PRESS_O } pressing;

static void go_quiet(void);
#endif
#if LIGHT_LAST_MODE
static struct light_last last;
static uint8_t writing;
static bool off_wrote;
#endif

static uint8_t last_mode(void)
{
#if LIGHT_LAST_MODE
	return last.mode;
#else
	return 0u;
#endif
}

static uint8_t start_mode(void)
{
#if LIGHT_LAST_MODE
	uint8_t stored = 0u;

	(void)phy62xx_store_begin(&stored);
	light_last_init(&last, stored);
	/* A stored mode this build no longer has is not kept. */
	if (last.mode != 0u && BIKE_LIGHT_MODE_ADVERTISED(last.mode)) {
		return last.mode;
	}
	light_last_init(&last, 0u);
#endif
	return LIGHT_INITIAL_MODE;
}

static bool button_down(uint32_t ms)
{
#if LIGHT_CONSOLE
	if (off == OFF_NO) {
		off_stay = pressing == PRESS_P;
	}
	if (pressing != PRESS_NONE) {
		if ((int32_t)(press_end - ms) <= 0) {
			pressing = PRESS_NONE;
		}
		return true;
	}
#else
	(void)ms;
#endif
#if HAVE_BUTTON
	return phy62xx_button_down(LIGHT_BUTTON_GPIO, LIGHT_BUTTON_ACTIVE_LOW);
#else
	return false;
#endif
}

static void button_press(void)
{
	static const uint8_t modes[] = {LIGHT_BUTTON_MODES};
	uint8_t mode = lm.mode;
	uint8_t back = last_mode();

	/* A mode of the list that the light does not have is passed over. */
	for (uint8_t i = 0u; i < sizeof(modes); i++) {
		mode = light_button_next(modes, sizeof(modes), mode, back);
		if (radiant_light_master_set_local_mode(&lm, mode) == 0) {
			break;
		}
		back = 0u;
	}
	take_action();
	kick();
}

static void off_begin(void)
{
	off = OFF_NETWORK;
	phy62xx_uart_puts("off\r\n");
	radiant_light_master_leave(&lm);
	take_action();
	kick();
}

/* Dark since off_begin(). The secondaries are told first, or they search for
 * this light for 30 s; then the radio, the store and the chip. */
static void off_step(uint32_t ms, bool stored)
{
	static uint32_t since;
	static bool timed;
	bool late;

	if (!timed) {
		timed = true;
		since = ms;
	}
	late = (uint32_t)(ms - since) >= OFF_CLOSE_MS;
	switch (off) {
	case OFF_NETWORK:
		if (late || (want_kind == SH_NONE && cur_kind == SH_NONE && !kick_wanted &&
			     lm.role == RADIANT_LIGHT_UNCONNECTED && !rephasing)) {
			radio_close();
			off = OFF_RADIO;
			timed = false;
		}
		break;
	case OFF_RADIO:
		if (late || light_closed) {
			off = OFF_STORE;
		}
		break;
	case OFF_STORE:
		if (stored) {
			off = OFF_BUTTON;
		}
		break;
	default:
		if (off_wake || light_button_is_up(&button)) {
			(void)radiant_radio_disable();
			phy62xx_uart_flush();
			if (off_wake) {
				phy62xx_reset();
			}
#if LIGHT_CONSOLE
			/* Nobody may be there to press the button: the chip and
			 * the console stay on (`O 1` is the real thing). */
			if (off_stay) {
				go_quiet();
				break;
			}
#endif
#if HAVE_BUTTON
			phy62xx_power_off(LIGHT_BUTTON_GPIO, LIGHT_BUTTON_ACTIVE_LOW);
#endif
		}
		break;
	}
}

/* Nothing here waits: the flash works beside the loop (phy62xx_store.h). */
static bool last_step(uint32_t ms)
{
#if LIGHT_LAST_MODE
	bool ending = off == OFF_STORE;

	if (off == OFF_NO) {
		light_last_note(&last, lm.mode, ms);
	}
	switch (phy62xx_store_poll(ms)) {
	case PHY62XX_STORE_IDLE:
		if (!light_last_changed(&last) || (ending && off_wrote)) {
			return true;
		}
		if (ending || light_last_due(&last, ms)) {
			off_wrote = ending; /* one try, then off without it */
			writing = last.mode;
			if (!phy62xx_store_write(writing)) {
				light_last_retry(&last, ms);
			}
		}
		break;
	case PHY62XX_STORE_DONE:
		light_last_written(&last, writing);
		break;
	case PHY62XX_STORE_FAILED:
		light_last_retry(&last, ms);
		phy62xx_uart_puts("mode not stored\r\n");
		break;
	default:
		break;
	}
	return false;
#else
	(void)ms;
	return true;
#endif
}

static void house(radiant_time_t now)
{
	static radiant_time_t due;
	enum light_button_event e;
	bool stored;
	uint32_t ms;

	if (now < due) {
		return;
	}
	due = now + HOUSE_LOOK_US;
	ms = (uint32_t)(now / 1000u);
	e = light_button_look(&button, ms, button_down(ms));
	stored = last_step(ms);
	if (off != OFF_NO) {
		off_wake = off_wake || light_wake_pressed(&button, e);
		off_step(ms, stored);
	} else if (e == LIGHT_BUTTON_PRESS) {
		button_press();
	} else if (e == LIGHT_BUTTON_HOLD) {
		off_begin();
	}
}

/* ── Quiet and RAM loader (console q, L, J) ───────────────────────────── */

#if LIGHT_CONSOLE
/* `q`, or the end of an off that `p` began: the light stops being a light, so
 * that `L` and `J` have the radio and the stack to themselves
 * (loader/README.md). Only a reset (`R`) brings it back. */
static bool quiet;

static bool channels_closed(void)
{
	uint8_t a = 0xFFu, b = 0xFFu;

	/* Channel status bits 1:0: 0 unassigned, 1 assigned, 2 searching,
	 * 3 tracking. Anything below 2 is not on the air. */
	(void)radiant_ant_channel_status_get(LIGHT_CH, &a);
	(void)radiant_ant_channel_status_get(SHARED_CH, &b);
	return (a & 3u) < 2u && (b & 3u) < 2u;
}

static void go_quiet(void)
{
	if (!quiet) {
		quiet = true;
		radio_close();
		phy62xx_gpio_set(LIGHT_LED_GPIO, false);
	}
	phy62xx_uart_printf("quiet, channels %s (R to reset)\r\n",
			    channels_closed() ? "closed" : "closing");
}

/* `L <len> <sum>` (hex, as the bench's s2load.py sends them) and `J`. */
static void console_loader(char c, const uint32_t *a, int n)
{
	int rc;

	if (!quiet || !channels_closed()) {
		phy62xx_uart_puts("L/J: refused unless quiet (q first)\r\n");
		return;
	}
	if (c == 'L') {
		if (n != 2) {
			phy62xx_uart_puts("L <len> <sum>, hex\r\n");
			return;
		}
		rc = phy62xx_loader_take(a[0], a[1]);
		phy62xx_uart_printf("%s %d\r\n", rc == 0 ? "ok" : "bad", rc);
		return;
	}
	(void)radiant_radio_disable();
	phy62xx_uart_puts("jump\r\n");
	rc = phy62xx_loader_jump();
	/* Refused: the radio stays off; `R` brings the light back. */
	phy62xx_uart_printf("bad %d\r\n", rc);
}

/* Up to `max` numbers in `base` from p. */
static int parse_nums(const char *p, uint32_t *out, int max, uint32_t base)
{
	int n = 0;

	while (*p != '\0' && n < max) {
		uint32_t v = 0u;
		bool any = false;

		while (*p == ' ') {
			p++;
		}
		for (;; p++) {
			uint32_t d;

			if (*p >= '0' && *p <= '9') {
				d = (uint32_t)(*p - '0');
			} else if (base == 16u && *p >= 'a' && *p <= 'f') {
				d = (uint32_t)(*p - 'a' + 10);
			} else if (base == 16u && *p >= 'A' && *p <= 'F') {
				d = (uint32_t)(*p - 'A' + 10);
			} else {
				break;
			}
			v = v * base + d;
			any = true;
		}
		if (!any) {
			break;
		}
		out[n++] = v;
	}
	return n;
}
#endif

/* ── Console ──────────────────────────────────────────────────────────── */

#if LIGHT_CONSOLE
static const char *role_name(enum radiant_light_role r)
{
	return r == RADIANT_LIGHT_MAIN ? "main" : r == RADIANT_LIGHT_SECONDARY ? "secondary"
									: "unconnected";
}

/* As a Light Settings for every light from a controller would. */
static void console_mode(uint32_t v)
{
	struct radiant_profile_light_settings s;
	uint8_t body[8];

	memset(&s, 0, sizeof(s));
	s.controller_id = 0xFEu;
	s.light_type = RADIANT_PROFILE_LIGHT_CMD_TYPE_ANY;
	s.adjustment = 0xFFu;
	s.beam = v == 0u ? RADIANT_PROFILE_LIGHT_BEAM_OFF : RADIANT_PROFILE_LIGHT_BEAM_LOW;
	s.mode = (uint8_t)v;
	s.seq = (uint8_t)((lm.seq + 1u) % RADIANT_PROFILE_LIGHT_SEQ_UNINIT);
	if (radiant_profile_light_encode_settings(&s, body) != 0 ||
	    radiant_light_master_rx(&lm, body) != 0) {
		phy62xx_uart_puts("refused\r\n");
	}
	take_action();
	kick();
}

static void console_line(const char *l)
{
	const struct radiant_phy62xx_stats *st = radiant_phy62xx_stats_get();
	uint32_t v = 0u;

	for (const char *p = l + 1; (*p >= '0' && *p <= '9') || *p == ' '; p++) {
		if (*p != ' ') {
			v = v * 10u + (uint32_t)(*p - '0');
		}
	}
	switch (l[0]) {
	case 's':
		phy62xx_uart_printf("#%u tt 0x%02x: %s, index %u, mode %u, %u secondaries, "
				    "count %u, shared %s\r\n",
				    LIGHT_DEVICE_NUMBER, LIGHT_TRANS_TYPE, role_name(lm.role), lm.index,
				    lm.mode, lm.n_secondaries, (unsigned int)(uint16_t)(lm.tick - lm.phase_origin),
				    open_kind == SH_MASTER ? "master" : open_kind == SH_SLAVE ? "slave" : "none");
		phy62xx_uart_printf("duty %u/1000, wakes up in %u, button %u, start %u\r\n",
				    (unsigned int)(duty_on_us / (duty_all_us / 1000u + 1u)),
				    last_mode(), button.raw,
				    (unsigned int)phy62xx_start_cause());
		duty_on_us = 0u;
		duty_all_us = 0u;
		break;
	case 'c':
		phy62xx_uart_printf("0x23 tx %u moved %u, 0x24 tx %u failed %u rx %u | radio tx %u/%u "
				    "rx %u crc %u other %u drop %u late %u lost %u\r\n",
				    counts.light_tx, rephases, counts.shared_tx, counts.shared_fail,
				    counts.shared_rx, (unsigned int)st->tx_ok,
				    (unsigned int)st->tx_failed, (unsigned int)st->rx_ok,
				    (unsigned int)st->rx_crc_fail, (unsigned int)st->rx_other,
				    (unsigned int)st->window_drops, (unsigned int)st->late,
				    (unsigned int)st->engine_lost);
		phy62xx_uart_printf("irqs radio %u alarm %u, aborts %u spurious %u busy %u "
				    "toolate %u empty %u, longest poll %u us, stack never used %u B\r\n",
				    (unsigned int)st->radio_irqs, (unsigned int)st->alarm_irqs,
				    (unsigned int)st->aborts, (unsigned int)st->spurious,
				    (unsigned int)st->arm_busy, (unsigned int)st->arm_late,
				    (unsigned int)st->rx_empty, (unsigned int)poll_max_us,
				    (unsigned int)phy62xx_stack_unused());
		poll_max_us = 0u;
		break;
	case 'm':
		console_mode(v);
		break;
	case 'k': {
		const struct radiant_sched_stats *k = radiant_sched_stats_get();
		uint8_t st0 = 0xFFu, st1 = 0xFFu;

		(void)radiant_ant_channel_status_get(LIGHT_CH, &st0);
		(void)radiant_ant_channel_status_get(SHARED_CH, &st1);
		phy62xx_uart_printf("sched: tx %u win %u missed %u ebusy %u rej %u "
				    "| status 0x%02x 0x%02x\r\n",
				    (unsigned int)k->tx_armed, (unsigned int)k->windows_armed,
				    (unsigned int)k->missed, (unsigned int)k->arm_ebusy,
				    (unsigned int)k->arm_rejected, st0, st1);
		break;
	}
	case 'b':
		(void)radiant_light_master_override(&lm, RADIANT_LIGHT_OVR_BRAKE_LOCAL,
						    v != 0u ? RADIANT_PROFILE_LIGHT_LEVEL_HIGH
							    : RADIANT_PROFILE_LIGHT_LEVEL_OFF,
						    v != 0u ? LIGHT_BRAKE_TIMEOUT_MS : 0u);
		break;
#if HAVE_BUTTON
	case 'O':
		/* Off for real: only the button or RST starts the chip again. */
		if (v != 1u) {
			goto help;
		}
		v = LIGHT_BUTTON_HOLD_MS + 100u;
		__attribute__((fallthrough));
#endif
	case 'p':
		press_end = (uint32_t)(radiant_radio_now() / 1000u) + (v != 0u ? v : 200u);
		pressing = l[0] == 'p' ? PRESS_P : PRESS_O;
		break;
	case 'X':
		phy62xx_uart_puts("hang\r\n");
		phy62xx_uart_flush();
		for (;;) {
		}
	case 'R':
		phy62xx_reset();
		break;
	case 'q':
		go_quiet();
		break;
	case 'L':
	case 'J': {
		uint32_t a[2];

		console_loader(l[0], a, parse_nums(l + 1, a, 2, 16u));
		break;
	}
	default:
#if HAVE_BUTTON
	help:
#endif
		phy62xx_uart_puts("s c k m b p O X R q L J (README.md)\r\n");
		break;
	}
}

static void console_poll(void)
{
	static char line[24];
	static uint8_t n;
	int c = phy62xx_uart_getc();

	if (c < 0) {
		return;
	}
	if (c == '\r' || c == '\n') {
		if (n != 0u) {
			line[n] = '\0';
			n = 0u;
			console_line(line);
		}
	} else if (n < sizeof(line) - 1u) {
		line[n++] = (char)c;
	}
}
#endif

/* ── Start ────────────────────────────────────────────────────────────── */

/* Says so until the watchdog resets the chip, about 2 s later. */
static void start_refused(void)
{
	phy62xx_uart_puts("start refused\r\n");
	for (;;) {
		phy62xx_uart_drain();
	}
}

int main(void)
{
	struct radiant_light_master_cfg cfg;
	uint8_t body[8];

	phy62xx_board_init();
	phy62xx_gpio_out_init(LIGHT_LED_GPIO);
#if HAVE_BUTTON
	phy62xx_button_init(LIGHT_BUTTON_GPIO, LIGHT_BUTTON_ACTIVE_LOW);
#endif
	light_button_init(&button, 0u);
	phy62xx_uart_printf("\r\nRadiANT light on PHY62xx: #%u tt 0x%02x type %u\r\n",
			    LIGHT_DEVICE_NUMBER, LIGHT_TRANS_TYPE, LIGHT_TYPE);

	memset(&cfg, 0, sizeof(cfg));
	cfg.light_type = LIGHT_TYPE;
	cfg.std_modes = BIKE_LIGHT_STD_MODES;
	cfg.beacon_modes = BIKE_LIGHT_BEACON_MODES;
	cfg.battery_capacity = 0xFFu;
	cfg.battery = RADIANT_PROFILE_LIGHT_BATTERY_GOOD;
	cfg.initial_mode = start_mode();
	cfg.id.hw_revision = 1u;
	cfg.id.manufacturer_id = LIGHT_MANUFACTURER_ID;
	cfg.id.model_number = 1u;
	cfg.id.sw_revision_main = 1u;
	cfg.id.sw_revision_supplemental = 0xFFu;
	cfg.id.serial_number = LIGHT_DEVICE_NUMBER;
	cfg.device_number = LIGHT_DEVICE_NUMBER;
	cfg.trans_type = LIGHT_TRANS_TYPE;
	cfg.group_sync = false;
	cfg.sync_brake = LIGHT_SYNC_BRAKE;
	cfg.auto_intensity = false;
	cfg.intensity_capable = true;
	cfg.brake_timeout_ms = LIGHT_BRAKE_TIMEOUT_MS;
	cfg.apply = apply;
	if (radiant_light_master_init(&lm, &cfg) != 0) {
		start_refused();
	}
	shown_intensity = lm.intensity;

	if (radiant_ant_init() != RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    radiant_ant_network_address_set(ANT_NETWORK, ant_plus_key) !=
		    RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    radiant_ant_channel_assign(LIGHT_CH, RADIANT_WIRE_CHANNEL_TYPE_MASTER, ANT_NETWORK, 0u) !=
		    RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    radiant_ant_channel_id_set(LIGHT_CH, LIGHT_DEVICE_NUMBER, RADIANT_PROFILE_LIGHT_DEVICE_TYPE,
				       LIGHT_TRANS_TYPE) != RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    radiant_ant_channel_period_set(LIGHT_CH, RADIANT_PROFILE_LIGHT_PERIOD) !=
		    RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    radiant_ant_channel_radio_freq_set(LIGHT_CH, RADIANT_PROFILE_LIGHT_RF_FREQ) !=
		    RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    radiant_ant_channel_radio_tx_power_set(LIGHT_CH, LIGHT_TX_POWER_LEVEL, 0u) !=
		    RADIANT_WIRE_RESPONSE_NO_ERROR ||
	    radiant_ant_channel_open(LIGHT_CH) != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		start_refused();
	}
	/* The first page once it is open (a write before is refused). */
	radiant_light_master_next(&lm, body);
	take_action();
	(void)radiant_ant_broadcast_message_tx(LIGHT_CH, 8u, body);
	kick();
	phy62xx_uart_puts("0x23 open\r\n");

	for (;;) {
		radiant_time_t now;
		radiant_time_t t_poll = radiant_radio_now();

		(void)radiant_ant_poll();
		now = radiant_radio_now();
#if LIGHT_CONSOLE
		if (quiet) {
			phy62xx_wdt_feed();
		}
#endif
		if (off != OFF_NO || now - radio_seen < RADIO_DEAD_US) {
			phy62xx_wdt_feed();
		}
		if (now - t_poll > poll_max_us) {
			poll_max_us = (uint32_t)(now - t_poll);
		}
#if LIGHT_CONSOLE
		if (quiet) {
			console_poll();
			phy62xx_uart_drain();
			continue;
		}
#endif
		if (shared_due <= now) {
			shared_work();
		}
		/* A secondary's pattern clock between the frames it hears. */
		if (open_kind == SH_SLAVE && secondary_due <= now) {
			if (light_clock_event(&clk, (uint32_t)now, false)) {
				radiant_light_master_tick(&lm);
			}
			secondary_due += LIGHT_CLOCK_PERIOD_US;
		}
		phase_check(now);
		house(now);
		led_update(now);
#if LIGHT_CONSOLE
		console_poll();
#endif
		phy62xx_uart_drain();
	}
}
