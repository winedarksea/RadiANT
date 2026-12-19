/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_ctrl.c - the dongle as an ANT+ Bike Lights controller for its bound
 * lights (CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL). See light_ctrl.h for the
 * contexts; radiant_light_controller.h for the protocol.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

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
#define NO_SLOT    0xFFu
#define FAST_POLL_MS 125u
/* A Connect waits for the light's first page 1 (7.17.6) this long. */
#define PAGE1_WAIT_MS 5000u
/* A command waits this long for a controller still busy with one a
 * dropped request left behind (4 tries, 2 s apart). */
#define BUSY_WAIT_MS 10000u
#define CONTROLLER_ID 0x52u /* 7.17.3: no serial; fixed */

K_MSGQ_DEFINE(req_q, sizeof(struct light_ctrl_req), 4, 8);
static K_SEM_DEFINE(wake, 0, 1);

#if !defined(CONFIG_ANT_DONGLE_MQTT_SINK)
/* No MQTT in this image (a Matter one, CONFIG_RADIANT_MATTER_BIKE_LIGHT): a
 * result is the log line finish() writes, and a command's effect shows as the
 * light's own state on its OnOff attribute. */
void light_ctrl_publish_result(uint32_t source, uint64_t uuid, uint8_t op,
			       const char *result)
{
	ARG_UNUSED(source);
	ARG_UNUSED(uuid);
	ARG_UNUSED(op);
	ARG_UNUSED(result);
}
#endif

/*
 * One slot per light the dongle commands: its controller, and what the RX
 * tap copied for it. The tap's fields (src_tap, ch_tap, page, fresh,
 * tx_res) are written by the event thread, under slot_lock or atomically;
 * the rest belongs to the self-channel thread.
 */
struct light_slot {
	atomic_t src_tap;
	atomic_t ch_tap;
	atomic_t tx_res; /* 0 none, 1 completed, 2 failed */
	uint8_t  page[8];
	bool     fresh;

	struct radiant_light_ctrl ctl;
	uint32_t src;
	uint8_t  ch;
	uint16_t devnum;  /* the light the controller was set up for */
	uint64_t uuid;    /* ...and its binding's uuid */
	uint8_t  main;    /* secondary we connected: its main light's slot */
	/* Main light: the secondary index a join grew it for whose light never
	 * connected (failed, lost, refused), 0 none, and that light's binding
	 * uuid. That light's next join fills it rather than grow again: a
	 * network only grows (5.2.6.1), so a failed join cannot be rolled back,
	 * and each retry would cost an index. Another light's join grows as
	 * before: the first light may have joined unconfirmed, and two lights
	 * on one index is worse than one index unused. */
	uint8_t  spare;
	uint64_t spare_uuid;
};

static struct light_slot slots[LIGHT_CTRL_SLOTS];
static struct k_spinlock slot_lock;

int light_ctrl_request(const struct light_ctrl_req *r)
{
	if (k_msgq_put(&req_q, r, K_NO_WAIT) != 0) {
		light_ctrl_publish_result(r->source, r->uuid, r->op, "busy");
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
	/* The source is checked under the lock a slot switches it under, so
	 * a page of the previous light cannot land after the switch. */
	key = k_spin_lock(&slot_lock);
	for (size_t i = 0u; i < ARRAY_SIZE(slots); i++) {
		if (source == (uint32_t)atomic_get(&slots[i].src_tap)) {
			memcpy(slots[i].page, body, sizeof(slots[i].page));
			slots[i].fresh = true;
		}
	}
	k_spin_unlock(&slot_lock, key);
}

void light_ctrl_on_event(const struct radiant_ant_msg *msg)
{
	/* data[0] channel, data[1] MESG_EVENT_ID (0x01) for a channel event,
	 * data[2] the code. */
	if (msg->len < 3u || msg->data[1] != RADIANT_WIRE_MESG_EVENT_ID) {
		return;
	}
	for (size_t i = 0u; i < ARRAY_SIZE(slots); i++) {
		if (msg->data[0] != (uint8_t)atomic_get(&slots[i].ch_tap)) {
			continue;
		}
		if (msg->data[2] == RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED) {
			(void)atomic_set(&slots[i].tx_res, 1);
		} else if (msg->data[2] == RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED) {
			(void)atomic_set(&slots[i].tx_res, 2);
		}
	}
}

/* ── The poll's state (self-channel thread only) ──────────────────────── */

/* The request in flight, one at a time. A join runs as two commands: the
 * main light's Connect with one more secondary (on the main's slot), then
 * the joining light's Connect as that secondary (on its own slot), as the
 * Edge forms a network (5.2.3, 5.2.6.1). */
static struct light_ctrl_req cur;
static bool cur_active;             /* taken, its result not published */
static bool cur_issued;             /* handed to a controller */
static uint8_t cur_slot = NO_SLOT;  /* ...this one */
static uint8_t cur_light = NO_SLOT; /* the request's own light */
static uint8_t cur_main = NO_SLOT;  /* join: the main light's slot */
static uint8_t cur_join_stage;      /* join: 0 grow the main, 1 connect */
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
	/* Under the uuid it was queued for: the index may name another light
	 * by now. */
	light_ctrl_publish_result(cur.source, cur.uuid, cur.op, result);
	cur_active = false;
	cur_issued = false;
	cur_slot = NO_SLOT;
	cur_light = NO_SLOT;
	cur_main = NO_SLOT;
}

static void on_done(void *ctx, enum radiant_light_ctrl_cmd cmd,
		    enum radiant_light_ctrl_result r)
{
	uint8_t i = (uint8_t)(uintptr_t)ctx;

	ARG_UNUSED(cmd);
	if (!cur_active || !cur_issued || i != cur_slot) {
		return;
	}
	if (cur.op == LIGHT_CTRL_OP_JOIN && cur_join_stage == 0u &&
	    r == RADIANT_LIGHT_CTRL_OK) {
		/* The main light now polls one more (its controller keeps
		 * the count): connect the light. */
		cur_join_stage = 1u;
		cur_issued = false;
		cur_slot = NO_SLOT;
		slots[cur_main].spare = (uint8_t)(slots[cur_main].ctl.n_secondaries + 1u);
		slots[cur_main].spare_uuid = slots[cur_light].uuid;
		return;
	}
	if (cur.op == LIGHT_CTRL_OP_JOIN && r == RADIANT_LIGHT_CTRL_OK) {
		slots[cur_light].main = cur_main;
		slots[cur_main].spare = 0u;
		slots[cur_main].spare_uuid = 0u;
	}
	finish(result_name(r));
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

/* The self channel of a bound ANT bike light, or NO_CHANNEL. */
static uint8_t light_channel(uint32_t source)
{
	const struct radiant_binding *b = radiant_binding_get(source);

	if (b == NULL || b->devtype != RADIANT_PROFILE_LIGHT_DEVICE_TYPE ||
	    b->transport != RADIANT_BINDING_TRANSPORT_ANT) {
		return NO_CHANNEL;
	}
	return channel_of(source);
}

static void set_tap(struct light_slot *s, uint32_t src, uint8_t ch)
{
	k_spinlock_key_t key = k_spin_lock(&slot_lock);

	(void)atomic_set(&s->src_tap, (atomic_val_t)src);
	s->fresh = false;
	k_spin_unlock(&slot_lock, key);
	(void)atomic_set(&s->ch_tap, ch);
	(void)atomic_set(&s->tx_res, 0); /* after the switch: none of the old */
}

static void drop_slot(uint8_t i)
{
	struct light_slot *s = &slots[i];

	s->src = RADIANT_BINDING_NONE;
	s->ch = NO_CHANNEL;
	set_tap(s, RADIANT_BINDING_NONE, NO_CHANNEL);
	/* Ends the command it carries "lost" (on_done). */
	radiant_light_ctrl_lost(&s->ctl);
	s->main = NO_SLOT;
	s->spare = 0u;
	s->spare_uuid = 0u;
	for (size_t k = 0u; k < ARRAY_SIZE(slots); k++) {
		if (slots[k].main == i) {
			slots[k].main = NO_SLOT;
		}
	}
	if (cur_active && (cur_light == i || cur_main == i)) {
		finish("lost");
	}
}

static uint8_t slot_of(uint32_t source)
{
	for (size_t i = 0u; i < ARRAY_SIZE(slots); i++) {
		if (slots[i].src == source) {
			return (uint8_t)i;
		}
	}
	return NO_SLOT;
}

/* The slot for a bound light on channel `ch`: its own, else a free one,
 * else one whose light is neither connected nor busy. NO_SLOT when every
 * slot holds a connected light: refused rather than let a network lapse
 * (5.2.5). */
static uint8_t slot_for(uint32_t source, uint8_t ch, uint32_t now)
{
	uint8_t i = slot_of(source);

	if (i == NO_SLOT) {
		for (size_t k = 0u; k < ARRAY_SIZE(slots) && i == NO_SLOT; k++) {
			if (slots[k].src == RADIANT_BINDING_NONE) {
				i = (uint8_t)k;
			}
		}
		for (size_t k = 0u; k < ARRAY_SIZE(slots) && i == NO_SLOT; k++) {
			if (!slots[k].ctl.connected && !radiant_light_ctrl_busy(&slots[k].ctl) &&
			    slots[k].ctl.tx == RADIANT_LIGHT_CTRL_TX_NONE) {
				i = (uint8_t)k;
				drop_slot(i);
			}
		}
		if (i == NO_SLOT) {
			return NO_SLOT;
		}
	}
	if (slots[i].src != source) {
		const struct radiant_binding *b = radiant_binding_get(source);
		struct radiant_light_ctrl_cfg cfg = {
			.controller_id = CONTROLLER_ID,
			.done = on_done,
			.ctx = (void *)(uintptr_t)i,
		};

		(void)radiant_light_ctrl_init(&slots[i].ctl, &cfg, now);
		(void)radiant_light_ctrl_set_light(&slots[i].ctl, b->devnum, b->trans_type);
		slots[i].src = source;
		slots[i].devnum = b->devnum;
		slots[i].uuid = b->uuid;
		slots[i].main = NO_SLOT;
		slots[i].spare = 0u;
		slots[i].spare_uuid = 0u;
		slots[i].ch = NO_CHANNEL;
	}
	if (slots[i].ch != ch) {
		slots[i].ch = ch;
		set_tap(&slots[i], source, ch);
	}
	return i;
}

static bool take(uint32_t now)
{
	struct light_ctrl_req r;
	uint8_t ch;

	if (k_msgq_get(&req_q, &r, K_NO_WAIT) != 0) {
		return false;
	}
	cur = r;
	cur_active = true;
	cur_issued = false;
	cur_slot = NO_SLOT;
	cur_main = NO_SLOT;
	cur_join_stage = 0u;
	cur_since = now;
	ch = light_channel(r.source);
	if (ch != NO_CHANNEL && r.uuid != 0u) {
		/* Queued for one light, and the index may have been rebound to
		 * another since (an unbind, a pairing): not that one. */
		const struct radiant_binding *b = radiant_binding_get(r.source);

		if (b == NULL || b->uuid != r.uuid) {
			ch = NO_CHANNEL;
		}
	}
	cur_light = ch == NO_CHANNEL ? NO_SLOT : slot_for(r.source, ch, now);
	if (cur_light == NO_SLOT) {
		finish(ch == NO_CHANNEL ? "no_light" : "busy");
		return true;
	}
	if (r.op == LIGHT_CTRL_OP_JOIN) {
		const struct radiant_binding *mb = radiant_binding_get(r.main_source);

		/* slot_of(NONE) would find a free slot. The main light is
		 * checked as the light is: still the binding it named. */
		cur_main = (r.main_source == RADIANT_BINDING_NONE || r.main_source == r.source) ?
				   NO_SLOT : slot_of(r.main_source);
		if (cur_main != NO_SLOT && r.main_uuid != 0u &&
		    (mb == NULL || mb->uuid != r.main_uuid ||
		     slots[cur_main].uuid != r.main_uuid)) {
			cur_main = NO_SLOT;
		}
		if (cur_main == NO_SLOT ||
		    slots[cur_main].ctl.role != RADIANT_LIGHT_CTRL_ROLE_MAIN) {
			/* A network this dongle formed: "connect" the main
			 * light first (5.2.3). */
			finish("no_network");
		}
	}
	return true;
}

/* Settings for the request's light: through its main light with its index
 * if it is a secondary we connected (the Edge's way, 5.4.1), else on its
 * own channel with its own index; " all": index 0 through a main light. */
static int issue_settings(struct radiant_profile_light_settings *s)
{
	struct light_slot *l = &slots[cur_light];
	uint8_t via = cur_light;

	if (cur.all) {
		if (l->ctl.role != RADIANT_LIGHT_CTRL_ROLE_MAIN) {
			return -EINVAL;
		}
		s->light_index = 0u;
	} else if (l->ctl.role == RADIANT_LIGHT_CTRL_ROLE_SECONDARY &&
		   l->main != NO_SLOT &&
		   slots[l->main].ctl.role == RADIANT_LIGHT_CTRL_ROLE_MAIN) {
		via = l->main;
		s->light_index = l->ctl.own_index;
	} else if (l->ctl.role != 0u) {
		s->light_index = l->ctl.own_index;
	} else {
		/* Unconnected: index 0 (it ignores any other). On a network a
		 * head unit formed this reaches every light of it. */
		s->light_index = (l->ctl.state_valid &&
				  l->ctl.state.light_index == RADIANT_PROFILE_LIGHT_INDEX_MAIN) ?
					 RADIANT_PROFILE_LIGHT_INDEX_MAIN : 0u;
	}
	cur_slot = via;
	return radiant_light_ctrl_settings(&slots[via].ctl, s);
}

static int issue_join(void)
{
	struct light_slot *l = &slots[cur_light];
	struct light_slot *m = &slots[cur_main];

	if (m->ctl.role != RADIANT_LIGHT_CTRL_ROLE_MAIN) {
		return -EINVAL;
	}
	if (cur_join_stage == 0u) {
		/* Everything stage 1 needs, before the main light grows: the
		 * light's page 1 (its type, 7.17.6) and no role of ours. */
		if (!l->ctl.state_valid) {
			return -EAGAIN;
		}
		if (l->ctl.role != 0u) {
			return -EINVAL;
		}
		if (m->spare != 0u && m->spare == m->ctl.n_secondaries + 1u &&
		    m->spare_uuid == l->uuid) {
			/* This light's earlier join grew it and never
			 * connected: its index is still its own. Fill it. */
			cur_join_stage = 1u;
			goto secondary;
		}
		if (m->ctl.n_secondaries >= RADIANT_PROFILE_LIGHT_INDEX_MAX - 1u) {
			return -EINVAL;
		}
		/* 5.2.6.1: the main light first, with one more secondary. */
		cur_slot = cur_main;
		return radiant_light_ctrl_connect_main(
			&m->ctl, RADIANT_PROFILE_LIGHT_CONNECT_STATE_KEEP,
			(uint8_t)(m->ctl.n_secondaries + 1u));
	}
secondary:
	/* Then the light, on its own channel: the new highest index (n
	 * secondaries are 2 .. n + 1) and the main light's channel ID. */
	return radiant_light_ctrl_connect_secondary(
		&l->ctl, RADIANT_PROFILE_LIGHT_CONNECT_STATE_KEEP,
		(uint8_t)(m->ctl.n_secondaries + 1u), m->devnum, m->ctl.trans_type);
}

static void issue(uint32_t now)
{
	struct radiant_profile_light_settings s;
	struct light_slot *l = &slots[cur_light];
	int rc;

	memset(&s, 0, sizeof(s));
	s.light_type = RADIANT_PROFILE_LIGHT_CMD_TYPE_ANY;
	s.adjustment = 0xFFu;
	cur_slot = cur_light;
	switch (cur.op) {
	case LIGHT_CTRL_OP_CONNECT:
		/* With the count it already polls: 0xFF would ask a main
		 * light with secondaries for fewer, which it refuses. */
		rc = radiant_light_ctrl_connect_main(&l->ctl,
						     RADIANT_PROFILE_LIGHT_CONNECT_STATE_KEEP,
						     l->ctl.n_secondaries);
		break;
	case LIGHT_CTRL_OP_MODE:
		s.beam = RADIANT_PROFILE_LIGHT_BEAM_LOW;
		s.mode = cur.mode;
		rc = issue_settings(&s);
		break;
	case LIGHT_CTRL_OP_OFF:
		s.beam = RADIANT_PROFILE_LIGHT_BEAM_OFF;
		rc = issue_settings(&s);
		break;
	case LIGHT_CTRL_OP_DISCONNECT:
		/* Index 0 to a main light takes every light of its network.
		 * Removing one secondary (5.2.6.2) is not offered. */
		rc = l->ctl.role == RADIANT_LIGHT_CTRL_ROLE_SECONDARY ?
			     -EINVAL : radiant_light_ctrl_disconnect(&l->ctl);
		break;
	case LIGHT_CTRL_OP_JOIN:
		rc = issue_join();
		break;
	case LIGHT_CTRL_OP_SYNC:
		/* On the light's own channel, under its own index: a main light
		 * (index 1) takes it for its whole network and does not forward
		 * it, so a secondary's goes to it directly. */
		rc = radiant_light_ctrl_group_sync(&l->ctl, cur.sync_on);
		break;
	default:
		rc = -EINVAL;
		break;
	}
	if (rc == 0) {
		cur_issued = true;
	} else if (rc == -EAGAIN && (uint32_t)(now - cur_since) < PAGE1_WAIT_MS) {
		/* No page 1 yet: again next poll. */
	} else if (rc == -EBUSY && (uint32_t)(now - cur_since) < BUSY_WAIT_MS) {
		/* A command a dropped request left on this controller: it
		 * ends within its tries. */
	} else {
		finish(rc == -EAGAIN ? "lost" : "refused");
	}
}

static void poll_slot(struct light_slot *s, uint32_t now)
{
	k_spinlock_key_t key;
	uint8_t page[8];
	bool fresh;
	atomic_val_t res;
	uint8_t body[8];

	key = k_spin_lock(&slot_lock);
	fresh = s->fresh;
	s->fresh = false;
	memcpy(page, s->page, sizeof(page));
	k_spin_unlock(&slot_lock, key);
	if (fresh) {
		radiant_light_ctrl_rx(&s->ctl, page, now);
	}
	if (s->ctl.role != RADIANT_LIGHT_CTRL_ROLE_SECONDARY) {
		s->main = NO_SLOT;
	}
	if (s->ctl.role != RADIANT_LIGHT_CTRL_ROLE_MAIN) {
		s->spare = 0u;
		s->spare_uuid = 0u;
	}
	res = atomic_set(&s->tx_res, 0);
	if (res != 0) {
		radiant_light_ctrl_tx_result(&s->ctl, res == 1, now);
	}
	if (radiant_light_ctrl_next(&s->ctl, now, body) == 1) {
		radiant_ant_err_t rc;

		(void)atomic_set(&s->tx_res, 0);
		rc = radiant_ant_acknowledge_message_tx(s->ch, 8u, body);
		if (rc != RADIANT_WIRE_RESPONSE_NO_ERROR) {
			/* Refused here, never on air (a transfer in progress):
			 * a command waits confirm_ms as if unanswered rather
			 * than burning its tries 125 ms apart; a keep-alive is
			 * retried confirm_ms later either way. */
			radiant_light_ctrl_tx_result(&s->ctl,
						     s->ctl.tx == RADIANT_LIGHT_CTRL_TX_CMD, now);
		}
	}
}

static void poll(uint32_t now)
{
	for (uint8_t i = 0u; i < ARRAY_SIZE(slots); i++) {
		const struct radiant_binding *b;

		if (slots[i].src == RADIANT_BINDING_NONE) {
			continue;
		}
		b = radiant_binding_get(slots[i].src);
		if (channel_of(slots[i].src) != slots[i].ch || b == NULL ||
		    b->devnum != slots[i].devnum || b->uuid != slots[i].uuid) {
			/* Released, evicted, re-pinned elsewhere or re-bound to
			 * another light. */
			drop_slot(i);
		}
	}
	if (!cur_active) {
		(void)take(now);
	}
	if (cur_active && !cur_issued) {
		issue(now);
	}
	for (uint8_t i = 0u; i < ARRAY_SIZE(slots); i++) {
		if (slots[i].src != RADIANT_BINDING_NONE) {
			poll_slot(&slots[i], now);
		}
	}
	if (cur_active && !cur_issued) {
		issue(now); /* a join's second command, right after the first */
	}
}

static bool busy(void)
{
	if (cur_active || k_msgq_num_used_get(&req_q) > 0u) {
		return true;
	}
	for (size_t i = 0u; i < ARRAY_SIZE(slots); i++) {
		if (slots[i].src != RADIANT_BINDING_NONE &&
		    (slots[i].ctl.tx != RADIANT_LIGHT_CTRL_TX_NONE ||
		     radiant_light_ctrl_busy(&slots[i].ctl))) {
			return true;
		}
	}
	return false;
}

static int slots_init(void)
{
	for (size_t i = 0u; i < ARRAY_SIZE(slots); i++) {
		slots[i].src = RADIANT_BINDING_NONE;
		slots[i].ch = NO_CHANNEL;
		slots[i].main = NO_SLOT;
		(void)atomic_set(&slots[i].src_tap, (atomic_val_t)RADIANT_BINDING_NONE);
		(void)atomic_set(&slots[i].ch_tap, NO_CHANNEL);
	}
	return 0;
}

SYS_INIT(slots_init, APPLICATION, 0);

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

#ifdef CONFIG_ANT_DONGLE_ECOMP_CONTROL
/* The brake-light relay's command (act_ctrl.c; future-components 3.8 rule
 * 1, own bike only): page 34 with only the brake override set, index 0, to
 * each main light this dongle connected, which takes it for its whole
 * network. A light whose controller is busy misses this one; the relay
 * sends again (a force within 1 s, a cancel three times). */
int light_ctrl_brake(uint8_t setting)
{
	int sent = 0;
	int mains = 0;

	for (size_t i = 0u; i < ARRAY_SIZE(slots); i++) {
		struct light_slot *l = &slots[i];
		struct radiant_profile_light_settings s;

		if (l->src == RADIANT_BINDING_NONE ||
		    l->ctl.role != RADIANT_LIGHT_CTRL_ROLE_MAIN) {
			continue;
		}
		mains++;
		if (radiant_light_ctrl_busy(&l->ctl) || l->ctl.tx != RADIANT_LIGHT_CTRL_TX_NONE) {
			continue;
		}
		memset(&s, 0, sizeof(s));
		s.light_index = 0u;
		s.light_type = RADIANT_PROFILE_LIGHT_CMD_TYPE_ANY;
		s.beam = RADIANT_PROFILE_LIGHT_BEAM_KEEP;
		s.brake_setting = setting;
		s.adjustment = 0xFFu;
		if (radiant_light_ctrl_settings(&l->ctl, &s) == 0) {
			sent++;
		}
	}
	return sent > 0 ? sent : mains > 0 ? -EBUSY : 0;
}
#endif
