/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * RadiANT heart-rate node: a NODE, not a dongle, and the manufacturer
 * reference design. P8a of the multiprotocol plan - the first image where
 * radiant transmits as an ANT+ master with a real profile on top, rather than
 * a dongle bridge.
 *
 * P8b pairs this with a SoftDevice Controller advertising the SIG Heart
 * Rate Service while ANT+ 0x78 keeps broadcasting, testing coexistence on
 * a MASTER channel (a dongle, as a slave, can't stand in for this - a
 * master owns its slot phase). P9 adds the suppression rule on top.
 *
 * No USB/serial bridge: the dongle app is a transparent bridge with no
 * profile logic; this is the opposite shape. The log is the only host
 * interface.
 *
 * WHAT IS NOT IN THIS FILE ANY MORE. The heart rate used to be
 * CONFIG_STRAP_HR_BPM, read straight out of the beat work handler here. It is
 * now behind src/hrm_sensor.h's seam, with the simulator as one implementation
 * of it, because that constant was the single thing standing between this
 * application and being a reference design. Read hrm_sensor.h before changing
 * anything about how beats reach radiant_profile_hr; the context rules are stated
 * there and they are not obvious.
 *
 * See docs/hrm-reference-design.md for the porting guide and the production
 * checklist.
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_wire.h>
#include <radiant/radiant_profile_hr.h>
#include <radiant/radiant_node_ident.h>
#include <radiant/radiant_product.h>
#include "hrm_bench.h"
#include "hrm_sensor.h"
#include <radiant/radiant_sensor_hr.h>
#include "hrm_standby.h"

#if defined(CONFIG_HRM_BLE_HRS)
#include "hrm_ble.h"
#endif
#if defined(CONFIG_HRM_RUNNING_DYNAMICS)
#include "hrm_rd.h"
#endif

LOG_MODULE_REGISTER(hrm, CONFIG_HRM_LOG_LEVEL);

/*
 * The public ANT+ network key, used by every ANT+ device on the air - not
 * the stack licence key (an sdk-ant concept radiant doesn't have).
 * Confusing the two produces a node that runs and is heard by nothing.
 */
static const uint8_t ant_plus_key[8] = {
	0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45
};

/*
 * ANT+ Heart Rate Monitor, device type 0x78. The period is the profile's, not a
 * choice: 8070 counts of 32768 Hz is 4.06 Hz, and a receiver that has been told
 * 8070 will not find a strap transmitting at anything else.
 */
#define HR_DEVICE_TYPE   0x78u
/* Transmission type 5, matching apps/sim and tools/ant_sim.py - part of the
 * channel id a receiver matches on. The RD channel copies it (hrm_rd.c). */
#define HR_TRANS_TYPE    5u
#define HR_PERIOD_COUNTS 8070u
#define HR_RF_FREQ       57u
#define HR_CHANNEL       0u
#define HR_NETWORK       0u

static struct radiant_profile_hr hr;

/*
 * The node's housekeeping cadence. It used to be the beat tick as well; now it
 * is only housekeeping - operating time, the stale check, the source's
 * optional poll, the channel owner and BLE - because beats arrive when the
 * source says they do. The rename is the point: nothing on this tick decides
 * when a heartbeat happened. The period is CONFIG_HRM_NODE_TICK_MS; its help
 * says what each consumer tolerates.
 *
 * It must divide the 1 Hz BLE notification period, so every notification
 * lands on a tick (radiant_sensor_hr_ble_step() accumulates the period).
 */
#define NODE_TICK_MS ((uint32_t)CONFIG_HRM_NODE_TICK_MS)
BUILD_ASSERT((RADIANT_SENSOR_HR_NOTIFY_MS % CONFIG_HRM_NODE_TICK_MS) == 0,
	     "CONFIG_HRM_NODE_TICK_MS must divide the 1000 ms BLE notification "
	     "period, or notifications jitter by up to a tick");

static void node_tick_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(node_tick, node_tick_fn);

/* Defined below with the EVENT_TX handler, because that is where the reasoning
 * about who paces the stream lives. */
static void load_next_page(void);

/*
 * THE CHANNEL'S ONE OWNER (src/hrm_standby.h): open, close, and off-body
 * standby. Two rules want the channel closed - the BLE suppression rule
 * (CONFIG_HRM_SUPPRESS_ANT_WHEN_CONNECTED) and standby
 * (CONFIG_HRM_OFF_BODY_STANDBY) - and both are inputs to one decision taken on
 * the node tick, never from a BLE or radio callback: a connect callback runs
 * in controller context, the wrong place to be closing a radio channel, and
 * stopping an ANT+ channel is ANT+'s business, so the BLE module only reports
 * the fact.
 *
 * `sb` is touched only on the system workqueue (this tick and the sensor
 * worker). EVENT_CHANNEL_CLOSED arrives on radiant's event thread, so it only
 * sets `ant_closed_seen` and kicks the tick, which hands it to the machine.
 */
static struct hrm_standby sb;
static atomic_t ant_closed_seen;

static void node_kick(void)
{
	(void)k_work_reschedule(&node_tick, K_NO_WAIT);
}

static int ant_reopen(void);

static void ant_apply(uint32_t act)
{
	if ((act & HRM_SB_OPEN_ANT) != 0u) {
		/* A reopen, never a bare open: see ant_reopen(). A refusal is
		 * retried next tick. */
		if (ant_reopen() == 0) {
			hrm_standby_ch_opened(&sb);
			LOG_INF("ANT+ open");
		}
	}
	if ((act & HRM_SB_CLOSE_ANT) != 0u) {
		/* CLOSING before the call, so an EVENT_CHANNEL_CLOSED racing
		 * the return is never taken for a stray one. */
		hrm_standby_ch_closing(&sb);
		if (radiant_ant_channel_close(HR_CHANNEL) == RADIANT_WIRE_RESPONSE_NO_ERROR) {
			LOG_INF("ANT+ closing (%s)", hrm_standby_asleep(&sb) ?
				"off-body standby" : "BLE connected");
		} else {
			hrm_standby_ch_close_refused(&sb);
		}
	}
}

/*
 * The seam's other half, declared in hrm_sensor.h and implemented here.
 *
 * RUNS ON THE SYSTEM WORKQUEUE, and that is the whole reason it exists as a
 * separate function rather than being done inside hrm_sensor_report_beat().
 * radiant_profile_hr has no lock and is already reached from the radiant callback path
 * (radiant_ant_on_message -> load_next_page -> radiant_profile_hr_next). Doing the profile
 * work here keeps that at two contexts however the source is driven, including
 * from an ISR. hrm_sensor.h's header states the rule in full.
 *
 * ONE SNAPSHOT, TWO RADIOS (<radiant/radiant_sensor_hr.h>). Every report updates `pub`;
 * ANT+ byte 7 and the BLE measurement are both read from it, so a receiver on
 * either radio cannot see a rate the other does not - and BLE no longer
 * depends on whether the driver reports beats, rates or both.
 */
static struct radiant_sensor_hr pub;

/* The last byte 7 handed to radiant_profile_hr. */
static uint8_t applied_bpm = RADIANT_PROFILE_HR_INVALID_BPM;

static uint32_t now_ms(void)
{
	return (uint32_t)k_uptime_get();
}

/* Byte 7 follows the snapshot: the rate, or 0 when stale or without contact. */
static void apply_bpm(uint32_t now)
{
	uint8_t bpm = radiant_sensor_hr_bpm(&pub, now);

	if (bpm != applied_bpm) {
		applied_bpm = bpm;
		radiant_profile_hr_set_computed(&hr, bpm);
	}
}

void hrm_node_deliver_rate(uint8_t bpm)
{
	uint32_t now = now_ms();

	radiant_sensor_hr_rate(&pub, bpm, now);
	apply_bpm(now);
}

void hrm_node_deliver_beat(uint16_t seq, uint16_t event_time)
{
	uint32_t now = now_ms();
	uint16_t beats = radiant_sensor_hr_beat(&pub, seq, event_time, now);

	/*
	 * More than one only after a ring overflow, with the newest beat's
	 * instant. ONE profile update for all of them: the count advances by
	 * `beats`, the event time is the genuine newest instant, and page 4's
	 * previous event time stays at the last beat really delivered -
	 * replaying radiant_profile_hr_beat() would set prev == cur, a 0 ms
	 * R-R on the air. With no beats the count and time stay frozen, as
	 * the ANT+ HRM profile requires.
	 */
	radiant_profile_hr_beats(&hr, beats, event_time);
	apply_bpm(now);
}

void hrm_node_deliver_contact(bool detected)
{
	uint32_t now = now_ms();

	radiant_sensor_hr_contact(&pub, detected, now);
	LOG_INF("skin contact %s", detected ? "detected" : "lost");
	apply_bpm(now);

	/* A regain while asleep: there is no tick to wait for. */
	if (hrm_standby_contact(&sb, detected, now)) {
		node_kick();
	}
}

#if defined(CONFIG_HRM_BLE_HRS)
/*
 * The 1 Hz BLE notification, while a collector is subscribed: the snapshot
 * plus the pending RR-Intervals, oldest first; those the ATT MTU cannot carry
 * stay pending for the next one. Pending RR is cleared whenever nobody is
 * subscribed or a link drops, so a collector never gets an interval from
 * before it subscribed.
 */
static void ble_publish(uint32_t now)
{
	struct radiant_ble_hrs_meas m;
	size_t rr_sent = 0u;

	/* The decision is radiant_sensor_hr_ble_step() (kernel-free, tested); this
	 * is only the radio half. */
	if (!radiant_sensor_hr_ble_step(&pub, now, hrm_ble_subscribed(),
				  hrm_ble_take_disconnect(), &m)) {
		return;
	}
	/* HRS 1.0 3.1.1.5: what did not fit waits for the next notification,
	 * and a failed notification consumes nothing. */
	if (hrm_ble_notify(&m, &rr_sent) > 0) {
		radiant_sensor_hr_rr_consume(&pub, rr_sent);
	}
}
#endif

/* Off-body standby begins: the collectors have had the grace to see the
 * invalid rate. BLE goes first so no collector is left connected to a node
 * that has stopped notifying; the channel closes through ant_apply(). */
static void standby_enter(void)
{
	LOG_INF("off-body standby: no skin contact for %u s",
		(unsigned)(sb.cfg.grace_ms / 1000u));
#if defined(CONFIG_HRM_BLE_HRS)
	hrm_ble_standby_enter();
#endif
	hrm_sensor_suspend();
}

static void standby_leave(void)
{
	LOG_INF("off-body standby ends: skin contact back");
	hrm_sensor_resume();
#if defined(CONFIG_HRM_BLE_HRS)
	hrm_ble_standby_leave();
#endif
}

static void node_tick_fn(struct k_work *w)
{
	uint32_t now = now_ms();
	uint32_t act;

	ARG_UNUSED(w);

	if (atomic_clear(&ant_closed_seen)) {
		hrm_standby_ch_closed(&sb);
	}
#if defined(CONFIG_HRM_BLE_HRS)
	hrm_standby_ble(&sb, hrm_ble_connected());
#endif
	act = hrm_standby_step(&sb, now);
	if ((act & HRM_SB_ENTER) != 0u) {
		standby_enter();
	}
	if ((act & HRM_SB_LEAVE) != 0u) {
		standby_leave();
	}
	ant_apply(act);

#if defined(CONFIG_HRM_RUNNING_DYNAMICS)
	/* The RD channel follows the heart-rate channel: standby and BLE
	 * suppression end the session (src/hrm_rd.h). */
	hrm_rd_tick(&hr, now, sb.ch == HRM_CH_OPEN);
#endif

	/* Awake time only (page 1 counts the monitor's ACTIVE time; see
	 * src/hrm_standby.h). An uptime delta, not a count of wake-ups: a
	 * sum of tick periods drifted slow by every late wake-up. */
	radiant_profile_hr_set_operating_time(&hr, hrm_standby_operating_s(&sb, now));

	if (!hrm_standby_asleep(&sb)) {
		/* A rate nobody refreshed within CONFIG_HRM_BPM_STALE_MS goes
		 * invalid on both radios here. */
		if (radiant_sensor_hr_tick(&pub, now)) {
			LOG_INF("heart rate stale: no report for %u ms",
				(unsigned)CONFIG_HRM_BPM_STALE_MS);
		}
		apply_bpm(now);

		/* Contact detection, AGC, battery - the slow, level-valued
		 * things a source may want a thread context for. Never beats;
		 * see the seam. */
		hrm_sensor_poll();

#if defined(CONFIG_HRM_BLE_HRS)
		/* The advertising watchdog (radiant_ble_adv.h): cheap unless a
		 * probe is due, and the backstop for advertising ending unseen. */
		hrm_ble_tick();
		ble_publish(now);
#endif
	}

	/* Asleep with the channel closed, nothing is left for a tick to do:
	 * the next run is a contact regain's node_kick(). */
	if (hrm_standby_ticking(&sb)
#if defined(CONFIG_HRM_RUNNING_DYNAMICS)
	    || !hrm_rd_channel_closed()
#endif
	    ) {
		k_work_schedule(&node_tick, K_MSEC(NODE_TICK_MS));
	}
}

/*
 * Load the next page, paced by EVENT_TX rather than a wall clock: the stack
 * raises this exactly when a payload just went on air, which is when the
 * next one should be staged. A timer-driven load would drift against the
 * channel period and, under an arbiter, stage for slots never granted.
 */
static void load_next_page(void)
{
	uint8_t body[8];
	enum radiant_profile_slot_kind kind;

	/* This runs on the (preemptible) event thread; the source publishes
	 * from the cooperative system workqueue, which can preempt it mid-
	 * encode and hand this page half old and half new fields. Lock for
	 * the encode only - not the send, which takes a mutex. */
	k_sched_lock();
	kind = radiant_profile_hr_next(&hr, (uint64_t)k_uptime_get() * 1000u, body);
	k_sched_unlock();
	if (kind == RADIANT_PROFILE_SLOT_IDLE) {
		/* A sparse node's silent slot. The radio stays off and the
		 * channel period keeps running; nothing to stage. */
		return;
	}

	(void)radiant_ant_broadcast_message_tx(HR_CHANNEL, sizeof(body), body);
}

/*
 * The backend's only way up. The dongle implements this by forwarding to USB;
 * a node implements it by being the application the messages were for.
 */
void radiant_ant_on_message(const struct radiant_ant_msg *msg)
{
	if (msg == NULL || msg->data == NULL) {
		return;
	}

#if defined(CONFIG_HRM_RUNNING_DYNAMICS)
	/* A display's pages: page 0x4A and page 70 on the heart-rate channel,
	 * pings, page 0x4B and page 70 on the RD channel. Queued for the node
	 * tick; nothing else in this node listens on its masters. */
	if ((msg->id == RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID ||
	     msg->id == RADIANT_WIRE_MESG_EXT_ACKNOWLEDGED_DATA_ID ||
	     msg->id == RADIANT_WIRE_MESG_BROADCAST_DATA_ID ||
	     msg->id == RADIANT_WIRE_MESG_EXT_BROADCAST_DATA_ID) &&
	    msg->len >= 9u) {
		hrm_rd_rx(msg->data[0], &msg->data[1]);
		return;
	}
#endif

	if (msg->id == RADIANT_WIRE_MESG_RESPONSE_EVENT_ID &&
	    msg->len >= RADIANT_WIRE_MESG_RESPONSE_EVENT_SIZE) {
		/* data[0] channel, data[1] the message id being responded to
		 * (0 for an event), data[2] the code. */
#if defined(CONFIG_HRM_RUNNING_DYNAMICS)
		if (hrm_rd_on_event(msg->data[0], msg->data[2])) {
			return;
		}
#endif
		if (msg->data[0] != HR_CHANNEL) {
			return;
		}
		if (msg->data[2] == RADIANT_WIRE_EVENT_TX) {
			load_next_page();
		} else if (msg->data[2] == RADIANT_WIRE_EVENT_CHANNEL_CLOSED) {
			/* The close is complete. The owner lives on the
			 * workqueue; hand it over there. */
			(void)atomic_set(&ant_closed_seen, 1);
			node_kick();
		}
	}
}

/* The channel id's device number, for every setup (boot and each reopen). */
static uint16_t hr_devnum;
/* The channel is assigned: set by a successful assign, cleared by a successful
 * unassign. A reopen that failed part-way therefore starts over cleanly. */
static bool hr_assigned;

/* Assign and configure the channel (the network key is set once, at boot). */
static int ant_setup(void)
{
	radiant_ant_err_t rc;

	rc = radiant_ant_channel_assign(HR_CHANNEL, RADIANT_WIRE_CHANNEL_TYPE_MASTER,
				 HR_NETWORK, 0u);
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("assign: %d", (int)rc);
		return -EIO;
	}
	hr_assigned = true;

	rc = radiant_ant_channel_id_set(HR_CHANNEL, hr_devnum, HR_DEVICE_TYPE, HR_TRANS_TYPE);
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("channel id: %d", (int)rc);
		return -EIO;
	}

	rc = radiant_ant_channel_period_set(HR_CHANNEL, HR_PERIOD_COUNTS);
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("period: %d", (int)rc);
		return -EIO;
	}

	rc = radiant_ant_channel_radio_freq_set(HR_CHANNEL, HR_RF_FREQ);
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("rf freq: %d", (int)rc);
		return -EIO;
	}
	return 0;
}

/*
 * No pre-open stage. It was here to stop the first frame going out empty, and
 * it never could: radiant_ant_broadcast_message_tx() refuses a channel that is
 * not open yet (NOT_OPENED, by design), so the call only consumed a page for
 * nothing. open() posts the first slot from whatever the buffer holds, and
 * EVENT_TX after that slot starts the real stream.
 */
static int ant_open(void)
{
	radiant_ant_err_t rc = radiant_ant_channel_open(HR_CHANNEL);

	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("open: %d", (int)rc);
		return -EIO;
	}
	return 0;
}

/*
 * Back on air after a close (BLE suppression or off-body standby). A close
 * does NOT clear the broadcast buffer - only unassign does (radiant_ant.c;
 * radiant/tests/api/src/test_api_sec.c's
 * test_sec_only_unassign_clears_a_masters_broadcast_buffer) - and the closed
 * channel cannot be written (NOT_OPENED). A bare open would therefore replay
 * the last page from before the close as the first slot: after a suppression
 * that closed the channel with a valid rate, a rate possibly hours stale. So
 * unassign and set the channel up again, as apps/power_meter's meter_reopen()
 * does: the first slot carries the unwritten buffer, zeros, exactly as at boot
 * (HR's computed 0 reads as "invalid" to a receiver).
 */
static int ant_reopen(void)
{
	if (hr_assigned) {
		radiant_ant_err_t rc = radiant_ant_channel_unassign(HR_CHANNEL);

		if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
			LOG_ERR("unassign: %d", (int)rc);
			return -EIO;
		}
		hr_assigned = false;
	}
	if (ant_setup() != 0) {
		return -EIO;
	}
	return ant_open();
}

static int ant_start(uint16_t devnum)
{
	radiant_ant_err_t rc;

	rc = radiant_ant_network_address_set(HR_NETWORK, ant_plus_key);
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("network key: %d", (int)rc);
		return -EIO;
	}

	hr_devnum = devnum;
	if (ant_setup() != 0) {
		return -EIO;
	}
	/* Zeros at boot: the buffer was never written. */
	return ant_open();
}

int main(void)
{
	struct radiant_profile_hr_cfg cfg;
	const struct radiant_product *product = radiant_product_get();
	struct radiant_product_unit unit;
	uint16_t devnum;
	int err;

	LOG_INF("RadiANT heart-rate node: ANT+ 0x78");

	if (radiant_ant_init() != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("radiant_ant_init failed");
		return 0;
	}

	/*
	 * Device number and serial from the identity record (ADR 0009). On the
	 * first boot of a part with no record, radiant_node_ident_boot()
	 * generates K_dev from the on-chip TRNG and stores it first (ADR 0020,
	 * CONFIG_RADIANT_NODE_IDENT_SELF_PROVISION), so every unit flashed from
	 * one build gets its own number with no factory step.
	 *
	 * radiant_product_unit_boot() owns the failure branch. A development
	 * build falls back to CONFIG_HRM_DEVICE_NUMBER with no transforms,
	 * logged at error level on every boot because a strap on that branch
	 * shares its identity with every other unit built from the same image.
	 * A strict build (CONFIG_RADIANT_PRODUCT_STRICT) does not return until
	 * the identity boots - no channel is open yet, so that is staying off
	 * the air rather than transmitting on the shared number.
	 */
	(void)radiant_product_unit_boot(CONFIG_HRM_DEVICE_NUMBER, &unit);
	devnum = unit.devnum;

	/*
	 * cfg.id is the common-page identity (0x50/0x51), not the ANT channel
	 * id set in ant_start() - conflating them produces a strap that's
	 * found and then misidentifies itself. It comes from radiant_product
	 * (CONFIG_RADIANT_PRODUCT_*), the same record the BLE DIS strings come
	 * from, and the unit's 32-bit serial.
	 *
	 * Page 0x02 is the legacy manufacturer page with narrower fields: the
	 * low bytes of the manufacturer id and model number, and the UPPER 16
	 * bits of the serial - whose lower 16 are the device number, which
	 * radiant_node_ident_serial32() guarantees, so pages 0x02 and 0x51
	 * name the same serial.
	 */
	memset(&cfg, 0, sizeof(cfg));
	(void)radiant_product_fill_common_id(product, unit.serial, &cfg.id);
	cfg.manufacturer_id_8 = (uint8_t)(product->manufacturer_id & 0xFFu);
	cfg.serial_upper16 = (uint16_t)(unit.serial >> 16);
	cfg.model_number_8 = (uint8_t)(product->model_number & 0xFFu);
	cfg.hw_version = product->hw_rev;
	cfg.sw_version = product->sw_rev_main;
	cfg.common_82_every = 0u; /* no battery page rotation on a DK */
#if defined(CONFIG_HRM_RUNNING_DYNAMICS)
	/* Page 70 for page 0x4A: a display asking who leads (MD_HRR_002). */
	cfg.request_page = hrm_rd_hr_request_page;
#endif

	err = radiant_profile_hr_init(&hr, &cfg);
	if (err != 0) {
		LOG_ERR("radiant_profile_hr_init: %d", err);
		return 0;
	}

#if defined(CONFIG_HRM_RUNNING_DYNAMICS)
	/* Before the heart-rate channel opens: a display may send page 0x4A
	 * at its first slot. Page 4 byte [1] reads 0 from here on - "RD
	 * capable, RD closed" - instead of 0xFF. */
	err = hrm_rd_init(&cfg.id, devnum, HR_TRANS_TYPE, node_kick);
	if (err != 0) {
		LOG_ERR("hrm_rd_init: %d", err);
		return 0;
	}
	radiant_profile_hr_set_page4_byte1(&hr, RADIANT_PROFILE_RD_RF_ENUM_INVALID);
#endif

	/* The snapshot both radios read, before the first report can arrive:
	 * a source may report from its start(), and the workqueue that
	 * delivers it preempts this thread. Contact support is the driver's
	 * declared capability and never changes after this. */
	radiant_sensor_hr_init(&pub, hrm_sensor_contact_supported(), CONFIG_HRM_BPM_STALE_MS);

	/* The channel owner, before the source starts for the same reason:
	 * its first contact report lands here. Standby needs a source that
	 * can say contact is back while suspended (hrm_sensor.h). */
	{
		struct hrm_standby_cfg sbc = {
			.standby = IS_ENABLED(CONFIG_HRM_OFF_BODY_STANDBY) &&
				   hrm_sensor_standby_capable(),
#if defined(CONFIG_HRM_OFF_BODY_STANDBY)
			.grace_ms = (uint32_t)CONFIG_HRM_OFF_BODY_GRACE_S * 1000u,
#endif
			.suppress_when_connected =
				IS_ENABLED(CONFIG_HRM_SUPPRESS_ANT_WHEN_CONNECTED),
		};

		if (IS_ENABLED(CONFIG_HRM_OFF_BODY_STANDBY) && !sbc.standby) {
			LOG_WRN("off-body standby off: the source cannot report "
				"contact while suspended (no contact support, or a "
				"poll() without a suspend())");
		}
		hrm_standby_init(&sb, &sbc, now_ms());
	}

	/*
	 * Between radiant_profile_hr_init() and ant_start(), which is the only correct
	 * window: the profile must exist before a beat can be delivered into
	 * it, and the source must be running before the channel opens so the
	 * first staged page can already carry a rate.
	 *
	 * The name is logged rather than the option, so that a manufacturer
	 * reads THEIR driver's name at boot - or the reference simulator's, and
	 * there is no third answer. A -ENODEV here is the deliberate
	 * CONFIG_HRM_SENSOR_CUSTOM failure; the node keeps running and
	 * transmits RADIANT_PROFILE_HR_INVALID_BPM, which is visible from the receiving
	 * end in a way that a silent simulator fallback would not be.
	 */
	err = hrm_sensor_start();
	if (err != 0) {
		LOG_ERR("heart-rate source did not start: %d", err);
	} else {
		LOG_INF("heart-rate source: %s", hrm_sensor_name());
	}

	err = ant_start(devnum);
	if (err != 0) {
		return 0;
	}
	/* ant_start() opened it; from here on the owner decides. */
	hrm_standby_ch_opened(&sb);

	k_work_schedule(&node_tick, K_MSEC(NODE_TICK_MS));
	LOG_INF("transmitting: device #%u, type 0x%02x", devnum, HR_DEVICE_TYPE);
#if defined(CONFIG_HRM_BENCH_SHELL)
	hrm_bench_set_device(devnum);
#endif

#if defined(CONFIG_HRM_BLE_HRS)
	/* P8b, started last: bringing the controller up after the ANT+
	 * channel means a failure to advertise can't be mistaken for a
	 * failure to transmit. */
	(void)hrm_ble_start(devnum, unit.serial);
#endif

	return 0;
}
