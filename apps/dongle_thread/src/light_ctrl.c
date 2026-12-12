/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_ctrl.c - the dongle as an ANT+ Bike Lights controller for one bound
 * light (CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL). See light_ctrl.h for the
 * contexts; radiant_light_controller.h for the protocol.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/atomic.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_wire.h>
#include <radiant/radiant_binding.h>
#include <radiant/radiant_light_controller.h>
#include <radiant/radiant_profile_light.h>

#include "ant_serial_bridge.h"
#include "bridge_app.h"
#include "light_ctrl.h"

LOG_MODULE_REGISTER(light_ctrl, LOG_LEVEL_INF);

#define NO_CHANNEL 0xFFu
#define FAST_POLL_MS 125u
/* A Connect waits for the light's first page 1 (7.17.6) this long. */
#define PAGE1_WAIT_MS 5000u

K_MSGQ_DEFINE(req_q, sizeof(struct light_ctrl_req), 4, 4);
static K_SEM_DEFINE(wake, 0, 1);

/* ── Copied by the event thread, read by the poll ─────────────────────── */

static atomic_t src_tap = ATOMIC_INIT(RADIANT_BINDING_NONE);
static atomic_t ch_tap = ATOMIC_INIT(NO_CHANNEL);
static atomic_t tx_res; /* 0 none, 1 completed, 2 failed */
static struct k_spinlock slot_lock;
static uint8_t slot_page[8];
static bool slot_fresh;

int light_ctrl_request(const struct light_ctrl_req *r)
{
	if (k_msgq_put(&req_q, r, K_NO_WAIT) != 0) {
		light_ctrl_publish_result(r->source, r->op, "busy");
		return -ENOBUFS;
	}
	k_sem_give(&wake);
	return 0;
}

void light_ctrl_on_page(uint32_t source, const uint8_t *body)
{
	k_spinlock_key_t key;

	if (body[0] != RADIANT_PROFILE_LIGHT_PAGE_STATE) {
		return;
	}
	/* The source is checked under the lock take() switches it under, so
	 * a page of the previous light cannot land after the switch. */
	key = k_spin_lock(&slot_lock);
	if (source == (uint32_t)atomic_get(&src_tap)) {
		memcpy(slot_page, body, sizeof(slot_page));
		slot_fresh = true;
	}
	k_spin_unlock(&slot_lock, key);
}

void light_ctrl_on_event(const struct radiant_ant_msg *msg)
{
	/* data[0] channel, data[1] MESG_EVENT_ID (0x01) for a channel event,
	 * data[2] the code. */
	if (msg->len < 3u || msg->data[1] != RADIANT_WIRE_MESG_EVENT_ID ||
	    msg->data[0] != (uint8_t)atomic_get(&ch_tap)) {
		return;
	}
	if (msg->data[2] == RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED) {
		(void)atomic_set(&tx_res, 1);
	} else if (msg->data[2] == RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED) {
		(void)atomic_set(&tx_res, 2);
	}
}

/* ── The poll's state (self-channel thread only) ──────────────────────── */

static struct radiant_light_ctrl ctl;
static uint32_t cur_src = RADIANT_BINDING_NONE;
static uint8_t cur_ch = NO_CHANNEL;
static uint16_t cur_devnum;  /* the light the controller was set up for */
static struct light_ctrl_req cur;
static bool cur_active;  /* a request taken, its result not published */
static bool cur_issued;  /* handed to the controller */
static uint32_t cur_since;

static const char *result_name(enum radiant_light_ctrl_result r)
{
	switch (r) {
	case RADIANT_LIGHT_CTRL_OK:     return "ok";
	case RADIANT_LIGHT_CTRL_FAILED: return "failed";
	default:                        return "lost";
	}
}

static void finish(const char *result)
{
	LOG_INF("light %u: %s %s", cur.source, light_ctrl_op_name(cur.op), result);
	light_ctrl_publish_result(cur.source, cur.op, result);
	cur_active = false;
	cur_issued = false;
}

static void on_done(void *ctx, enum radiant_light_ctrl_cmd cmd,
		    enum radiant_light_ctrl_result r)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(cmd);
	if (cur_active && cur_issued) {
		finish(result_name(r));
	}
}

static uint8_t channel_of(uint32_t source)
{
	for (int ch = ANT_BRIDGE_SELF_CHANNEL_TOP; ch >= 0; ch--) {
		if (ant_bridge_channel_source((uint8_t)ch) == source) {
			return (uint8_t)ch;
		}
	}
	return NO_CHANNEL;
}

static void drop_light(void)
{
	radiant_light_ctrl_lost(&ctl); /* publishes "lost" for one in flight */
	cur_src = RADIANT_BINDING_NONE;
	cur_ch = NO_CHANNEL;
	(void)atomic_set(&src_tap, RADIANT_BINDING_NONE);
	(void)atomic_set(&ch_tap, NO_CHANNEL);
}

static bool take(uint32_t now)
{
	struct light_ctrl_req r;
	const struct radiant_binding *b;
	uint8_t ch;

	if (k_msgq_get(&req_q, &r, K_NO_WAIT) != 0) {
		return false;
	}
	cur = r;
	cur_active = true;
	cur_issued = false;
	cur_since = now;
	b = radiant_binding_get(r.source);
	ch = channel_of(r.source);
	if (b == NULL || b->devtype != RADIANT_PROFILE_LIGHT_DEVICE_TYPE ||
	    b->transport != RADIANT_BINDING_TRANSPORT_ANT || ch == NO_CHANNEL) {
		finish("no_light");
		return true;
	}
	if (r.source != cur_src) {
		struct radiant_light_ctrl_cfg cfg = {
			.controller_id = 0x52u, /* 7.17.3: no serial; fixed */
			.done = on_done,
		};
		k_spinlock_key_t key;

		(void)radiant_light_ctrl_init(&ctl, &cfg, now);
		(void)radiant_light_ctrl_set_light(&ctl, b->devnum, b->trans_type);
		cur_src = r.source;
		cur_devnum = b->devnum;
		key = k_spin_lock(&slot_lock);
		(void)atomic_set(&src_tap, (atomic_val_t)r.source);
		slot_fresh = false;
		k_spin_unlock(&slot_lock, key);
	}
	if (ch != cur_ch) {
		cur_ch = ch;
		(void)atomic_set(&ch_tap, ch);
		(void)atomic_set(&tx_res, 0); /* after the switch: none of the old */
	}
	return true;
}

static void issue(uint32_t now)
{
	struct radiant_profile_light_settings s;
	int rc;

	memset(&s, 0, sizeof(s));
	/* This light: index 1 once it is a main light, 0 while unconnected
	 * (it ignores any other index). Index 0 on a network a head unit
	 * formed would reach every light of it. */
	s.light_index = (ctl.state_valid &&
			 ctl.state.light_index == RADIANT_PROFILE_LIGHT_INDEX_MAIN) ?
				RADIANT_PROFILE_LIGHT_INDEX_MAIN : 0u;
	s.light_type = RADIANT_PROFILE_LIGHT_CMD_TYPE_ANY;
	s.adjustment = 0xFFu;
	switch (cur.op) {
	case LIGHT_CTRL_OP_CONNECT:
		rc = radiant_light_ctrl_connect(&ctl, RADIANT_PROFILE_LIGHT_CONNECT_STATE_KEEP);
		break;
	case LIGHT_CTRL_OP_MODE:
		s.beam = RADIANT_PROFILE_LIGHT_BEAM_LOW;
		s.mode = cur.mode;
		rc = radiant_light_ctrl_settings(&ctl, &s);
		break;
	case LIGHT_CTRL_OP_OFF:
		s.beam = RADIANT_PROFILE_LIGHT_BEAM_OFF;
		rc = radiant_light_ctrl_settings(&ctl, &s);
		break;
	case LIGHT_CTRL_OP_DISCONNECT:
		rc = radiant_light_ctrl_disconnect(&ctl);
		break;
	default:
		rc = -EINVAL;
		break;
	}
	if (rc == 0) {
		cur_issued = true;
	} else if (rc == -EAGAIN && (uint32_t)(now - cur_since) < PAGE1_WAIT_MS) {
		/* No page 1 yet: try again next poll. */
	} else {
		finish(rc == -EAGAIN ? "lost" : "refused");
	}
}

static void poll(uint32_t now)
{
	k_spinlock_key_t key;
	uint8_t page[8];
	bool fresh;
	atomic_val_t res;
	uint8_t body[8];

	if (cur_src != RADIANT_BINDING_NONE &&
	    (channel_of(cur_src) != cur_ch || radiant_binding_get(cur_src) == NULL ||
	     radiant_binding_get(cur_src)->devnum != cur_devnum)) {
		/* Released, evicted, re-pinned elsewhere or re-bound to another
		 * light mid-session. */
		drop_light();
		if (cur_active && !cur_issued) {
			finish("lost");
		}
	}
	if (!cur_active) {
		(void)take(now);
	}
	if (cur_src == RADIANT_BINDING_NONE) {
		return;
	}
	key = k_spin_lock(&slot_lock);
	fresh = slot_fresh;
	slot_fresh = false;
	memcpy(page, slot_page, sizeof(page));
	k_spin_unlock(&slot_lock, key);
	if (fresh) {
		radiant_light_ctrl_rx(&ctl, page, now);
	}
	res = atomic_set(&tx_res, 0);
	if (res != 0) {
		radiant_light_ctrl_tx_result(&ctl, res == 1, now);
	}
	if (cur_active && !cur_issued) {
		issue(now);
	}
	if (radiant_light_ctrl_next(&ctl, now, body) == 1) {
		radiant_ant_err_t rc;

		(void)atomic_set(&tx_res, 0);
		rc = radiant_ant_acknowledge_message_tx(cur_ch, 8u, body);
		if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
			/* Refused here, never on air (a transfer in progress):
			 * a command waits confirm_ms as if unanswered rather
			 * than burning its tries 125 ms apart; a keep-alive is
			 * retried confirm_ms later either way. */
			radiant_light_ctrl_tx_result(&ctl,
						     ctl.tx == RADIANT_LIGHT_CTRL_TX_CMD, now);
		}
	}
}

static bool busy(void)
{
	return cur_active || ctl.tx != RADIANT_LIGHT_CTRL_TX_NONE ||
	       k_msgq_num_used_get(&req_q) > 0u;
}

void light_ctrl_idle(uint32_t ms)
{
	int64_t end = k_uptime_get() + ms;

	for (;;) {
		int64_t rem = end - k_uptime_get();

		if (rem <= 0) {
			break;
		}
		if (busy()) {
			k_sleep(K_MSEC(MIN(rem, (int64_t)FAST_POLL_MS)));
		} else {
			(void)k_sem_take(&wake, K_MSEC(rem));
		}
		poll(k_uptime_get_32());
	}
}
