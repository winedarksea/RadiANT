/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The HR-RD strap's running dynamics channel. src/hrm_rd.h states the
 * protocol and the context rules; this file is the channel and the glue.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/atomic.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_wire.h>
#include <radiant/radiant_profile_rd.h>
#include <radiant/radiant_profile_rd_session.h>

#include "hrm_rd.h"
#include "hrm_rd_metrics.h"
#include "rd_sensor.h"

LOG_MODULE_REGISTER(hrm_rd, CONFIG_HRM_LOG_LEVEL);

/* The heart-rate master (src/main.c). */
#define HR_CHANNEL 0u
#define RD_NETWORK 0u

static struct radiant_profile_rd rdp;
static struct radiant_profile_rd_session rds;
static const struct rd_sensor_api *src;
static uint16_t rd_devnum;
static uint8_t  rd_trans_type;
static void (*node_kick)(void);

/* ── The inbox: event thread in, workqueue out ───────────────────────── */

#define INBOX_LEN 4u

struct inbox_msg {
	uint8_t channel;
	uint8_t body[8];
};

static struct k_spinlock inbox_lock;
static struct inbox_msg inbox[INBOX_LEN];
static uint8_t inbox_head;
static uint8_t inbox_count;

/* The pages this module acts on; everything else is not queued. */
static bool wanted(uint8_t channel, const uint8_t *body)
{
	uint8_t page = body[0];

	if (channel == HR_CHANNEL) {
		/* A display's page 0x4A, or its page 70 (for page 0x4A or a
		 * common page). The toggle bit is the strap's own, but a
		 * display might echo it. */
		return (page & 0x7Fu) == RADIANT_PROFILE_RD_PAGE_OPEN_CHANNEL ||
		       page == RADIANT_PROFILE_COMMON_PAGE_70;
	}
	if (channel == HRM_RD_CHANNEL) {
		return page == RADIANT_PROFILE_RD_PAGE_SPEED ||
		       page == RADIANT_PROFILE_RD_PAGE_CLOSE_SESSION ||
		       page == RADIANT_PROFILE_COMMON_PAGE_70;
	}
	return false;
}

void hrm_rd_rx(uint8_t channel, const uint8_t *body)
{
	k_spinlock_key_t key;
	bool queued = false;

	if (body == NULL || !wanted(channel, body)) {
		return;
	}
	key = k_spin_lock(&inbox_lock);
	if (inbox_count < INBOX_LEN) {
		struct inbox_msg *m = &inbox[(inbox_head + inbox_count) % INBOX_LEN];

		m->channel = channel;
		memcpy(m->body, body, sizeof(m->body));
		inbox_count++;
		queued = true;
	}
	k_spin_unlock(&inbox_lock, key);

	/* A full inbox drops the newest: every page here is repeated by its
	 * sender (pings at 1 Hz, retried 0x4A and page 70). */
	if (queued && node_kick != NULL) {
		node_kick();
	}
}

static bool inbox_pop(struct inbox_msg *out)
{
	k_spinlock_key_t key = k_spin_lock(&inbox_lock);
	bool got = inbox_count != 0u;

	if (got) {
		*out = inbox[inbox_head];
		inbox_head = (uint8_t)((inbox_head + 1u) % INBOX_LEN);
		inbox_count--;
	}
	k_spin_unlock(&inbox_lock, key);
	return got;
}

/* ── The RD master ────────────────────────────────────────────────────── */

enum rd_ch_state { RD_CH_CLOSED, RD_CH_OPEN, RD_CH_CLOSING };

/* Workqueue only, except rd_closed_seen (set on the event thread). */
static enum rd_ch_state rd_ch;
static bool rd_assigned;
static uint8_t rd_open_freq;
static atomic_t rd_closed_seen;

/* The next RD page, on EVENT_TX: the same shape as main.c's
 * load_next_page() - lock for the encode only, never the send. */
static void load_rd_page(void)
{
	uint8_t body[8];
	enum radiant_profile_slot_kind kind;

	k_sched_lock();
	kind = radiant_profile_rd_next(&rdp, body);
	k_sched_unlock();
	if (kind == RADIANT_PROFILE_SLOT_IDLE) {
		return;
	}
	(void)radiant_ant_broadcast_message_tx(HRM_RD_CHANNEL, sizeof(body), body);
}

bool hrm_rd_on_event(uint8_t channel, uint8_t code)
{
	if (channel != HRM_RD_CHANNEL) {
		return false;
	}
	if (code == RADIANT_WIRE_EVENT_TX) {
		load_rd_page();
	} else if (code == RADIANT_WIRE_EVENT_CHANNEL_CLOSED) {
		(void)atomic_set(&rd_closed_seen, 1);
		if (node_kick != NULL) {
			node_kick();
		}
	}
	return true;
}

/*
 * Open on `freq`, always from a fresh assign: a close leaves the broadcast
 * buffer holding the last session's page (main.c's ant_reopen() says why
 * that matters), and the first slot should carry nothing stale.
 */
static int rd_open(uint8_t freq)
{
	radiant_ant_err_t rc;

	if (rd_assigned) {
		rc = radiant_ant_channel_unassign(HRM_RD_CHANNEL);
		if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
			LOG_ERR("RD unassign: %d", (int)rc);
			return -EIO;
		}
		rd_assigned = false;
	}
	rc = radiant_ant_channel_assign(HRM_RD_CHANNEL, RADIANT_WIRE_CHANNEL_TYPE_MASTER,
					RD_NETWORK, 0u);
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("RD assign: %d", (int)rc);
		return -EIO;
	}
	rd_assigned = true;

	/*
	 * The heart-rate channel's device number AND transmission type. 4.2
	 * says transmission type 1, but a Garmin watch does not find an RD
	 * channel whose type differs from the heart-rate one: on the
	 * 2026-12-11 bench it sent 0x4A every 10 s and never pinged a tt 1 RD
	 * channel beside a tt 5 heart rate, and pinged at once when both were
	 * 5. A Garmin HRM-Pro puts 0xD1 on both. Devices over the document
	 * (docs/device-profiles.md 3.13).
	 */
	rc = radiant_ant_channel_id_set(HRM_RD_CHANNEL, rd_devnum, RADIANT_PROFILE_RD_DEVICE_TYPE,
					rd_trans_type);
	if (rc == RADIANT_WIRE_RESPONSE_NO_ERROR) {
		rc = radiant_ant_channel_period_set(HRM_RD_CHANNEL,
						    RADIANT_PROFILE_RD_PERIOD_HR_RD);
	}
	if (rc == RADIANT_WIRE_RESPONSE_NO_ERROR) {
		rc = radiant_ant_channel_radio_freq_set(HRM_RD_CHANNEL, freq);
	}
#if defined(CONFIG_HRM_RD_BENCH_OPEN_DELAY)
	/* The open sets the slots' phase against the heart-rate master. */
	k_msleep((int32_t)(rds.leader_24 & 0xFFu));
#endif
	if (rc == RADIANT_WIRE_RESPONSE_NO_ERROR) {
		rc = radiant_ant_channel_open(HRM_RD_CHANNEL);
	}
	if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
		LOG_ERR("RD channel setup: %d", (int)rc);
		return -EIO;
	}
	return 0;
}

/* Bring the channel to what the session wants. Called every tick, so a
 * refusal is retried and a close that has not completed yet is waited for
 * (a new session's open waits for EVENT_CHANNEL_CLOSED). */
static void rd_reconcile(bool hr_on_air)
{
	uint8_t want = (rds.open && hr_on_air) ? rds.rf_freq : 0u;

	/* Taken in any state, not only CLOSING: a close nobody asked for
	 * (a stack reset) leaves the channel closed whatever this file
	 * thought, and the code below then reopens it if a session wants it. */
	if (atomic_clear(&rd_closed_seen)) {
		rd_ch = RD_CH_CLOSED;
	}

	if (rd_ch == RD_CH_OPEN && want != rd_open_freq) {
		rd_ch = RD_CH_CLOSING;
		if (radiant_ant_channel_close(HRM_RD_CHANNEL) != RADIANT_WIRE_RESPONSE_NO_ERROR) {
			rd_ch = RD_CH_OPEN;
		} else {
			LOG_INF("RD channel closing");
		}
		return;
	}
	if (rd_ch == RD_CH_CLOSED && want != 0u) {
		if (rd_open(want) == 0) {
			rd_ch = RD_CH_OPEN;
			rd_open_freq = want;
			LOG_INF("RD channel open: %u (24%02u MHz), leader 0x%06x", want,
				(unsigned)want, (unsigned)rds.leader_24);
		}
	}
}

/* ── The figures ──────────────────────────────────────────────────────── */

static struct hrm_rd_steps steps;

/* The source's reading onto the profile (src/hrm_rd_metrics.h does the
 * arithmetic), with the leader's speed for step length while a session
 * has one. */
static void apply_reading(uint32_t now_ms)
{
	struct rd_sensor_reading r;
	struct radiant_profile_rd_metrics m;
	uint16_t speed = RADIANT_PROFILE_RD_SPEED_INVALID;
	uint32_t whole;

	if (src == NULL || src->read(now_ms, &r) != 0) {
		memset(&r, 0, sizeof(r));
	}
	if (rdp.have_leader_speed) {
		speed = rdp.leader_speed_256;
	}

	whole = hrm_rd_steps_advance(&steps, r.cadence_x100, now_ms);
	if (whole != 0u) {
		radiant_profile_rd_add_steps(&rdp, (uint8_t)(whole & 0x7Fu));
	}
	hrm_rd_metrics_from_reading(&r, speed, &m);
	m.step_count = rdp.m.step_count; /* the accumulator is the profile's */
	radiant_profile_rd_set_metrics(&rdp, &m);
}

/* ── The tick ─────────────────────────────────────────────────────────── */

static void handle(struct radiant_profile_hr *hr, const struct inbox_msg *msg, uint32_t now_ms,
		   bool hr_on_air)
{
	if (msg->channel == HR_CHANNEL) {
		if (msg->body[0] == RADIANT_PROFILE_COMMON_PAGE_70) {
			(void)radiant_profile_hr_handle_request(hr, msg->body);
		} else if (hr_on_air &&
			   radiant_profile_rd_session_on_open_cmd(&rds, msg->body, now_ms) ==
				   RADIANT_PROFILE_RD_SESSION_OPEN) {
			LOG_INF("RD session: leader 0x%06x asks for %u",
				(unsigned)rds.leader_24, rds.rf_freq);
		}
		return;
	}

	/* The RD channel's back channel. */
	if (msg->body[0] == RADIANT_PROFILE_COMMON_PAGE_70) {
		(void)radiant_profile_rd_handle_request(&rdp, msg->body);
		return;
	}
	if (msg->body[0] == RADIANT_PROFILE_RD_PAGE_SPEED) {
		(void)radiant_profile_rd_apply_speed(&rdp, msg->body, now_ms);
	}
	if (radiant_profile_rd_session_on_backchannel(&rds, msg->body, now_ms) ==
	    RADIANT_PROFILE_RD_SESSION_CLOSE) {
		LOG_INF("RD session closed by the leader");
	}
}

void hrm_rd_tick(struct radiant_profile_hr *hr, uint32_t now_ms, bool hr_on_air)
{
	struct inbox_msg msg;

	while (inbox_pop(&msg)) {
		handle(hr, &msg, now_ms, hr_on_air);
	}

	if (radiant_profile_rd_session_tick(&rds, now_ms) == RADIANT_PROFILE_RD_SESSION_CLOSE) {
		LOG_INF("RD session timed out: no ping from the leader");
	}
	if (!hr_on_air) {
		if (radiant_profile_rd_session_end(&rds) == RADIANT_PROFILE_RD_SESSION_CLOSE) {
			LOG_INF("RD session ended with the heart-rate channel");
		}
		/* The tick stops in standby: the first one after it must not
		 * integrate the whole gap at the last cadence as steps. */
		steps.started = false;
	}
	if (!rds.open) {
		/* Session over: the next leader's speed is its own. */
		rdp.have_leader_speed = false;
		rdp.leader_speed_256 = RADIANT_PROFILE_RD_SPEED_INVALID;
	}

	apply_reading(now_ms);
	radiant_profile_hr_set_page4_byte1(hr, radiant_profile_rd_session_rf_enum(&rds));
	rd_reconcile(hr_on_air);
}

bool hrm_rd_channel_closed(void)
{
	return rd_ch == RD_CH_CLOSED;
}

int hrm_rd_hr_request_page(uint8_t page, uint8_t *body, void *user)
{
	ARG_UNUSED(user);
	if (page != RADIANT_PROFILE_RD_PAGE_OPEN_CHANNEL) {
		return -ENOTSUP;
	}
	return radiant_profile_rd_session_open_cmd_body(&rds, body);
}

int hrm_rd_init(const struct radiant_profile_common_id *id, uint16_t devnum,
		uint8_t trans_type, void (*kick)(void))
{
	struct radiant_profile_rd_cfg cfg;
	int err;

	if (id == NULL) {
		return -EINVAL;
	}
	memset(&cfg, 0, sizeof(cfg));
	cfg.id = *id;
	cfg.hr_rd = true;
	err = radiant_profile_rd_init(&rdp, &cfg);
	if (err != 0) {
		return err;
	}
	radiant_profile_rd_session_init(&rds);
	rd_devnum = devnum;
	rd_trans_type = trans_type;
	node_kick = kick;

	src = rd_sensor_get();
	if (src == NULL || src->start == NULL || src->read == NULL) {
		src = NULL;
		LOG_ERR("no running-dynamics source: every field goes out invalid");
		return 0;
	}
	err = src->start();
	if (err != 0) {
		LOG_ERR("running-dynamics source did not start: %d", err);
		src = NULL;
	}
	return 0;
}
