/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_ctrl.c - the dongle as a RadiANT controller of its bound Equipment
 * Components (CONFIG_ANT_DONGLE_ECOMP_CONTROL). See act_ctrl.h for the
 * contexts; act_link.h, act_coord.h, act_relay.h and act_text.h for the
 * logic, which is tested on native_sim (tests/act_ctrl, tests/act_link).
 *
 * Provenance: this project's own specifications, docs/radiant-actuator.md
 * and docs/radiant-future-components.md (2.11 groups, 3.8 the relay).
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/random/random.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>
#include <zephyr/settings/settings.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_binding.h>
#include <radiant/radiant_bridge.h>
#include <radiant/radiant_profile_actuator.h>
#include <radiant/radiant_wire.h>

#include "act_coord.h"
#include "act_ctrl.h"
#include "act_kind.h"
#include "act_link.h"
#include "act_relay.h"
#include "act_text.h"
#include "act_tx.h"
#include "ant_serial_bridge.h"
#include "bridge_app.h"
#ifdef CONFIG_RADIANT_BRIDGE_FAN_SINK
#include <radiant/radiant_fan_sink.h>
#endif
#ifdef CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL
#include <radiant/radiant_profile_light.h>
#include "light_ctrl.h"
#endif

LOG_MODULE_REGISTER(act_ctrl, LOG_LEVEL_INF);

#define SLOTS        CONFIG_ANT_DONGLE_ECOMP_SLOTS
#define NO_CHANNEL   0xFFu
#define POLL_MS      125u
#define RX_RING      8u     /* broadcasts per slot between polls */
#define TAGGED_RING  2u
#define OUT_RING     8u     /* results waiting for the keepalive thread */
#define IN_DEPTH     2u
#define IN_TEXT      160u
#define STATE_MIN_MS 250    /* a state document at most this often */
#define REPOST_MS    10000u /* adapter: unchanged values again after this */
#define SILENT_MS    3000u  /* adapter: "available" 0 after this; the 1's
				   * keepalive is act_keepalive_ms() */
#define JSON_MAX     768u
#define CLEAR_RING   (SLOTS + 2u) /* retained state documents to clear */
#define GROUP_WORD   16u

/* ── The tap's side (event thread) ──────────────────────────────────────── */

struct ec_tap {
	atomic_t src;           /* binding index, or RADIANT_BINDING_NONE */
	atomic_t ch;
	atomic_t tx_res;        /* 0 none, 1 completed, 2 failed */
	atomic_t released;      /* the terminal's blocks_released */
	atomic_t next_block;    /* NEXT_DATA_BLOCK events not yet counted */
	atomic_t on_air;        /* 1 once a packet of the burst has gone out */
	uint8_t rx[RX_RING][8];
	uint8_t rx_n;
	uint8_t tagged[TAGGED_RING][16];
	uint8_t tagged_n;
	uint8_t burst[16];
	uint8_t burst_n;
	uint32_t rx_lost;
};

/* Per binding, the bridge adapter (event thread) and what the relay reads. */
struct ec_adapter {
	/* under adapter_lock: the event thread's, act_ctrl_source_bound()'s
	 * (self_channels.c's thread) and silence_poll()'s (the self thread) */
	struct act_pages pages; /* page 1, page 2: posted when changed */
	struct act_presence pres; /* "available", and its keepalive */
	atomic_t applied;       /* brake page 1: -1, 0 or 1 */
	atomic_t applied_seq;
	atomic_t refresh;       /* brake: the declared refresh interval, ms; 0 */
};

static struct ec_tap taps[SLOTS];
static struct ec_adapter adapters[RADIANT_BINDING_MAX];
#ifndef CONFIG_ANT_TOTAL_CHANNELS_ALLOCATED
#define CONFIG_ANT_TOTAL_CHANNELS_ALLOCATED 8 /* as rx_tap.c */
#endif
/* Per channel, under tap_lock: a master's repeat of its last burst packet
 * (act_repeat_drop()), and how many were kept off the page path. */
static struct act_repeat repeats[CONFIG_ANT_TOTAL_CHANNELS_ALLOCATED];
static uint32_t repeats_dropped;
static struct k_spinlock tap_lock;
static struct k_spinlock adapter_lock;
static K_SEM_DEFINE(wake, 0, 1);

/* ── The self thread's side (under ec_lock) ─────────────────────────────── */

struct ec_cmd {
	uint32_t tag;
	int32_t id;             /* the id= token, -1 none */
	char name[ACT_NAME_MAX];
	bool used;
};

struct ec_slot {
	uint32_t src;
	uint64_t uuid;
	uint16_t devnum;
	uint8_t ch;
	const struct act_kind *kind;
	struct act_link l;
	struct act_view view;
	struct ec_cmd cmds[ACT_LINK_CMDS];
	/* the transmit buffers, the radio's until it hands them back */
	struct act_tx tx;
	bool draining;          /* dropped while the radio held them */
	/* the state document */
	bool state_due;
	int64_t state_t;
	uint8_t last_link;
	/* a "pair" on MQTT: its end goes on act/result */
	bool pair_watch;
	int32_t pair_id;
#if defined(CONFIG_RADIANT_SEC_X25519)
	/* what the pairer did, for the log: its last state, and the pages
	 * and window pages heard while it ran */
	uint8_t pair_log;
	uint32_t pair_rx;
	uint32_t pair_p60;
	int64_t pair_log_t;
#endif
};

struct ec_out {
	uint64_t uuid;
	int32_t id;
	char name[ACT_NAME_MAX];
	uint8_t state;
	uint8_t reason;
	const char *transport;  /* lost, busy, no_component, refused; NULL */
};

static bool out_terminal(const struct ec_out *o)
{
	return o->transport != NULL || o->state == RADIANT_ACT_STATE_NONE ||
	       radiant_act_state_terminal(o->state);
}

struct ec_in {
	uint8_t group;          /* 0xFF: a component's topic */
	uint64_t uuid;
	uint8_t len;
	char text[IN_TEXT];
};

static K_MUTEX_DEFINE(ec_lock);
static struct ec_slot slots[SLOTS];
static struct ec_out outq[OUT_RING];
static uint8_t out_n;
static uint32_t out_lost;       /* progress results superseded or dropped */
static uint64_t clears[CLEAR_RING];
static uint8_t clear_n;
static struct act_coord coord;
static bool group_due[ACT_COORD_GROUPS];
static bool group_final[ACT_COORD_GROUPS];
static int group_refused[ACT_COORD_GROUPS];     /* the error, 0 none */
static char group_word[ACT_COORD_GROUPS][GROUP_WORD];
static struct act_relay relay;
static uint32_t brake_seq[RADIANT_BINDING_MAX];
static bool brake_extra_logged;
static uint32_t cmd_id;
static uint8_t text_seq;
K_MSGQ_DEFINE(in_q, sizeof(struct ec_in), IN_DEPTH, 8);

/* ── Kinds ──────────────────────────────────────────────────────────────── */

bool act_ctrl_is_component(uint8_t device_type)
{
	return act_kind_for_device_type(device_type) != NULL;
}

/* ── The tap ────────────────────────────────────────────────────────────── */

static void post(uint32_t source, uint8_t field_id, uint8_t type, int8_t exp, int64_t raw,
		 uint64_t t_us)
{
	struct radiant_sample s = {
		.source = source, .field_id = field_id, .field_type = type,
		.exp = exp, .raw = raw, .t_us = t_us,
	};

	radiant_bridge_post(&s);
}

/* "available": a presence marker (radiant_bridge.h), which liveness keeps no
 * field slot for (owner ruling 69) and whose 1 re-arms the source there. */
static void post_available(uint32_t source, bool available, uint64_t t_us)
{
	struct radiant_sample s = {
		.source = source, .field_id = ACT_FIELD_AVAILABLE,
		.field_type = RADIANT_FIELD_BOOLEAN_STATE,
		.flags = RADIANT_SAMPLE_PRESENCE, .raw = available ? 1 : 0, .t_us = t_us,
	};

	radiant_bridge_post(&s);
}

/* The binding's channel period, which liveness expires the source against;
 * the kind's observer period while it is not known. */
static uint16_t liveness_period(uint32_t source, const struct act_kind *k)
{
	const struct radiant_binding *b = radiant_binding_get(source);

	return (b != NULL && b->period != 0u) ? b->period : k->period;
}

/* The bridge adapter: values of pages 1 and 2 when they change (and every
 * REPOST_MS), every measurement record as heard, "available" 1 on the first
 * page and again every act_keepalive_ms() while pages come (owner ruling
 * 68: an unchanging component must not read as gone to liveness). */
static void adapt(uint32_t source, const struct act_kind *k, const uint8_t *body)
{
	struct ec_adapter *a = &adapters[source];
	uint32_t now = k_uptime_get_32();
	uint64_t t_us = ant_bridge_now_us();
	struct act_value v[12];
	k_spinlock_key_t key;
	uint32_t beat_ms = act_keepalive_ms(liveness_period(source, k));
	bool fresh;
	uint8_t n;

	key = k_spin_lock(&adapter_lock);
	fresh = act_presence_heard(&a->pres, now, beat_ms);
	k_spin_unlock(&adapter_lock, key);
	if (fresh) {
		post_available(source, true, t_us);
	}
	if (k->record_page != 0u && body[0] == k->record_page) {
		struct radiant_act_record r;

		if (radiant_act_record_decode(body, &r) == 0 && act_record_value(&r, &v[0])) {
			post(source, v[0].field_id, v[0].field_type, v[0].exp, v[0].raw, t_us);
		}
		return;
	}
	if (k == &act_kind_brake && body[0] == RADIANT_ACT_PAGE_DECLARATION) {
		uint16_t ms = act_relay_refresh_of(body);

		if (ms != 0u) {
			(void)atomic_set(&a->refresh, ms); /* declaration 16 */
		}
	}
	if (body[0] == RADIANT_ACT_PAGE_STATE && k->applied != NULL) {
		(void)atomic_set(&a->applied, k->applied(body));
		(void)atomic_inc(&a->applied_seq);
	}
	if (body[0] == 1u || body[0] == 2u) {
		uint8_t i = body[0] - 1u;
		uint8_t p1[8];
		uint8_t p2[8];
		bool joined;
		bool have2;
		uint32_t since2;

		key = k_spin_lock(&adapter_lock);
		fresh = act_pages_heard(&a->pages, body, now, REPOST_MS);
		joined = i == 1u && act_pages_joined(k, &a->pages, now);
		memcpy(p1, a->pages.page[0], sizeof(p1));
		have2 = a->pages.have[1];
		memcpy(p2, a->pages.page[1], sizeof(p2));
		since2 = now - a->pages.heard[1];
		k_spin_unlock(&adapter_lock, key);
		if (joined) {
			/* the page 2 that joins a recent page 1 by SEQ and finds
			 * it fresh posts its headline: page 1 itself may have gone
			 * out before this page 2 came (the tire, review 12). A
			 * page 1 not heard within the kind's window does not join
			 * (review d55671e7 finding 09). */
			n = act_kind_page_values(k, p1, p2, 0u, v, ARRAY_SIZE(v));
			for (uint8_t j = 0u; j < n; j++) {
				if (v[j].field_id == ACT_FIELD_MAIN) {
					post(source, v[j].field_id, v[j].field_type, v[j].exp,
					     v[j].raw, t_us);
				}
			}
		}
		if (!fresh) {
			return;
		}
		/* page 1's headline only while page 2 says it is fresh, for a
		 * kind that has its age there (the tire, review 12) */
		n = act_kind_page_values(k, body, have2 ? p2 : NULL, since2, v, ARRAY_SIZE(v));
		for (uint8_t j = 0u; j < n; j++) {
			post(source, v[j].field_id, v[j].field_type, v[j].exp, v[j].raw, t_us);
		}
	}
}

void act_ctrl_source_bound(uint32_t source)
{
	if (source < RADIANT_BINDING_MAX) {
		struct ec_adapter *a = &adapters[source];
		k_spinlock_key_t key = k_spin_lock(&adapter_lock);

		act_pages_reset(&a->pages);
		memset(&a->pres, 0, sizeof(a->pres));
		(void)atomic_set(&a->applied, -1);
		(void)atomic_set(&a->refresh, 0);
		k_spin_unlock(&adapter_lock, key);
	}
}

static bool important(const uint8_t *body)
{
	return body[0] == RADIANT_ACT_PAGE_DISCOVERY || body[0] == RADIANT_ACT_PAGE_PAIRING;
}

void act_ctrl_on_page(uint32_t source, uint8_t channel, uint8_t device_type,
		      const uint8_t *body)
{
	const struct act_kind *k = act_kind_for_device_type(device_type);
	k_spinlock_key_t key;
	bool give = false;
	bool repeat = false;

	if (k == NULL || source >= RADIANT_BINDING_MAX) {
		return;
	}
	/* The component's repeat of its last burst packet (a tagged answer's
	 * tag, act_kind.h) is no page: kept from the adapter, the state
	 * document, the link and the fan sink alike. */
	key = k_spin_lock(&tap_lock);
	if (channel < ARRAY_SIZE(repeats)) {
		repeat = act_repeat_drop(&repeats[channel], body);
		repeats_dropped += repeat ? 1u : 0u;
	}
	k_spin_unlock(&tap_lock, key);
	if (repeat) {
		LOG_DBG("ch %u: a repeated burst packet (0x%02x) dropped, %u in all",
			channel, body[0], (unsigned int)repeats_dropped);
		return;
	}
	adapt(source, k, body);
	key = k_spin_lock(&tap_lock);
	for (size_t i = 0u; i < ARRAY_SIZE(taps); i++) {
		struct ec_tap *t = &taps[i];

		if (source != (uint32_t)atomic_get(&t->src)) {
			continue;
		}
		if (t->rx_n < RX_RING) {
			memcpy(t->rx[t->rx_n++], body, 8);
		} else {
			t->rx_lost++;
		}
		give = give || important(body) || t->rx_n >= RX_RING / 2u;
	}
	k_spin_unlock(&tap_lock, key);
	if (give) {
		k_sem_give(&wake);
	}
}

void act_ctrl_on_burst(const struct radiant_ant_msg *msg)
{
	uint8_t ch;
	uint8_t seq;
	bool last;
	k_spinlock_key_t key;
	bool give = false;

	if (msg->id != RADIANT_WIRE_MESG_BURST_DATA_ID || msg->len < 9u) {
		return;
	}
	ch = msg->data[0] & RADIANT_WIRE_BURST_HEADER_CHANNEL_MASK;
	seq = (msg->data[0] >> RADIANT_WIRE_BURST_HEADER_SEQ_SHIFT) &
	      RADIANT_WIRE_BURST_HEADER_SEQ_MASK;
	last = (msg->data[0] & RADIANT_WIRE_BURST_HEADER_LAST) != 0u;
	key = k_spin_lock(&tap_lock);
	if (ch < ARRAY_SIZE(repeats)) {
		act_repeat_burst(&repeats[ch], seq, &msg->data[1]);
	}
	for (size_t i = 0u; i < ARRAY_SIZE(taps); i++) {
		struct ec_tap *t = &taps[i];

		if (ch != (uint8_t)atomic_get(&t->ch)) {
			continue;
		}
		/* A tagged page and its tag packet (14.3). */
		if (seq == 0u) {
			t->burst_n = 0u;
		}
		if (t->burst_n < 2u) {
			memcpy(&t->burst[t->burst_n * 8u], &msg->data[1], 8);
		}
		t->burst_n++;
		if (last) {
			if (t->burst_n == 2u && t->tagged_n < TAGGED_RING) {
				memcpy(t->tagged[t->tagged_n++], t->burst, 16);
				give = true;
			}
			t->burst_n = 0u;
		}
	}
	k_spin_unlock(&tap_lock, key);
	if (give) {
		k_sem_give(&wake);
	}
}

void act_ctrl_on_event(const struct radiant_ant_msg *msg)
{
	if (msg->len < 3u || msg->data[1] != RADIANT_WIRE_MESG_EVENT_ID) {
		return;
	}
	for (size_t i = 0u; i < ARRAY_SIZE(taps); i++) {
		struct ec_tap *t = &taps[i];

		if (msg->data[0] != (uint8_t)atomic_get(&t->ch)) {
			continue;
		}
		switch (msg->data[2]) {
		case RADIANT_WIRE_EVENT_TRANSFER_TX_START:
			(void)atomic_set(&t->on_air, 1); /* a burst's packet 0 went out */
			break;
		case RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED:
			(void)atomic_add(&t->released, msg->blocks_released);
			(void)atomic_set(&t->tx_res, 1);
			k_sem_give(&wake);
			break;
		case RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED:
			(void)atomic_add(&t->released, msg->blocks_released);
			(void)atomic_set(&t->tx_res, 2);
			k_sem_give(&wake);
			break;
		case RADIANT_WIRE_EVENT_TRANSFER_NEXT_DATA_BLOCK:
			/* Packet 0 was acknowledged, should TX_START be lost: a
			 * command that may have run never reads as unsent. */
			(void)atomic_set(&t->on_air, 1);
			(void)atomic_inc(&t->next_block);
			k_sem_give(&wake);
			break;
		default:
			break;
		}
	}
}

/* ── Results out (ec_lock held) ─────────────────────────────────────────── */

/* A result for act/result. Full: a terminal one takes the place of the
 * newest progress result waiting (a later state supersedes it anyway); a
 * progress result, or a terminal one with only terminal ones waiting, is
 * dropped with a warning, never silently. */
static void out_push(uint64_t uuid, const char *name, int32_t id, uint8_t state,
		     uint8_t reason, const char *transport)
{
	struct ec_out n = {
		.uuid = uuid, .id = id, .state = state, .reason = reason,
		.transport = transport,
	};

	(void)strncpy(n.name, name, sizeof(n.name) - 1u);
	if (out_n >= OUT_RING) {
		int k = -1;

		if (out_terminal(&n)) {
			for (int i = (int)out_n - 1; i >= 0 && k < 0; i--) {
				if (!out_terminal(&outq[i])) {
					k = i;
				}
			}
		}
		out_lost++;
		if (k < 0) {
			LOG_WRN("%016llx: result \"%s\" %u/%u dropped, %u waiting",
				(unsigned long long)uuid, n.name, state, reason, OUT_RING);
			return;
		}
		memmove(&outq[k], &outq[k + 1], (size_t)(out_n - 1u - (uint8_t)k) * sizeof(outq[0]));
		out_n--;
	}
	outq[out_n++] = n;
}

/* An empty retained act/state for `uuid`: its old document is cleared. */
static void clear_push(uint64_t uuid)
{
	for (uint8_t i = 0u; i < clear_n; i++) {
		if (clears[i] == uuid) {
			return;
		}
	}
	if (clear_n >= CLEAR_RING) {
		LOG_WRN("%016llx: retained state not cleared, %u waiting", (unsigned long long)uuid,
			CLEAR_RING);
		return;
	}
	clears[clear_n++] = uuid;
}

/* ── A slot's radio (self thread) ───────────────────────────────────────── */

static int radio_burst(void *user, uint8_t *block, uint8_t index)
{
	struct ec_slot *s = user;
	uint8_t seg = index == 0u ? RADIANT_ANT_BURST_SEGMENT_START
		      : index == 2u ? RADIANT_ANT_BURST_SEGMENT_END
				    : RADIANT_ANT_BURST_SEGMENT_CONTINUE;

	return radiant_ant_burst_tx(s->ch, 8u, block, seg) != 0 ? -EBUSY : 0;
}

static int radio_frame(void *user, const uint8_t frame[8])
{
	struct ec_slot *s = user;

	/* copied before it returns (radiant_ant.h) */
	return radiant_ant_acknowledge_message_tx(s->ch, 8u, (uint8_t *)frame) != 0 ? -EBUSY : 0;
}

static struct act_tx_io tx_io(struct ec_slot *s)
{
	return (struct act_tx_io){ .user = s, .burst = radio_burst, .frame = radio_frame };
}

static void tap_tx_reset(uint8_t i)
{
	(void)atomic_set(&taps[i].tx_res, 0);
	(void)atomic_set(&taps[i].released, 0);
	(void)atomic_set(&taps[i].next_block, 0);
	(void)atomic_set(&taps[i].on_air, 0);
}

static int io_send_frame(void *user, const uint8_t frame[8])
{
	struct ec_slot *s = user;
	struct act_tx_io io = tx_io(s);

	if (s->ch == NO_CHANNEL || s->draining) {
		return -ENOTCONN;
	}
	if (act_tx_free(&s->tx)) {
		tap_tx_reset((uint8_t)(s - slots));
	}
	return act_tx_frame(&s->tx, &io, frame);
}

static int io_send_burst(void *user, const uint8_t burst[24])
{
	struct ec_slot *s = user;
	struct act_tx_io io = tx_io(s);

	if (s->ch == NO_CHANNEL || s->draining) {
		return -ENOTCONN;
	}
	if (act_tx_free(&s->tx)) {
		tap_tx_reset((uint8_t)(s - slots));
	}
	return act_tx_burst(&s->tx, &io, burst);
}

/* The radio's events for the slot's buffers: blocks back, the terminal.
 * True when a terminal came that is the link's: `ok` its outcome, `on_air`
 * whether a packet of the burst went out (a frame's failure never says so). */
static bool tx_events(struct ec_slot *s, bool *ok, bool *on_air)
{
	struct ec_tap *t = &taps[s - slots];
	struct act_tx_io io = tx_io(s);
	atomic_val_t n = atomic_set(&t->next_block, 0);
	atomic_val_t res;

	while (n-- > 0) {
		act_tx_next_block(&s->tx);
	}
	if (act_tx_feeding(&s->tx)) {
		act_tx_feed(&s->tx, &io);
	}
	res = atomic_set(&t->tx_res, 0);
	if (res == 0) {
		return false;
	}
	*ok = res == 1;
	*on_air = *ok || atomic_get(&t->on_air) != 0;
	return act_tx_terminal(&s->tx, (uint8_t)atomic_set(&t->released, 0));
}

#define KEY_MAX 32

static void key_of(uint64_t uuid, bool old, char out[KEY_MAX])
{
	char hex[17];

	act_text_uuid(uuid, hex);
	(void)snprintf(out, KEY_MAX, "ecomp/%s%s", hex, old ? "/old" : "");
}

/* The pairing record, the counter block's end with it: a failure goes
 * back to act_link (a command needing a new block is then refused, never
 * sent under a counter the store does not cover). */
static int store(const struct ec_slot *s, bool old, const struct act_pairing *p)
{
	char key[KEY_MAX];
	int rc;

	key_of(s->uuid, old, key);
	rc = p->valid ? settings_save_one(key, p, sizeof(*p)) : settings_delete(key);
	if (rc != 0) {
		LOG_ERR("%s: pairing not stored (%d)", key, rc);
	}
	return rc;
}

static int io_persist(void *user, const struct act_pairing *p)
{
	return store(user, false, p);
}

/* The pairing whose old slot is still to be removed (act_link.h). */
static int io_persist_old(void *user, const struct act_pairing *p)
{
	return store(user, true, p);
}

static void io_result(void *user, uint32_t tag, uint8_t state, uint8_t reason)
{
	struct ec_slot *s = user;

	if (radiant_act_state_terminal(state)) {
		/* the state document waits for a page 1 heard after it */
		act_view_result(&s->view, k_uptime_get());
	}
	if (act_coord_is_tag(tag)) {
		(void)act_coord_member_result(&coord, tag, state, reason);
		return;
	}
	for (uint8_t i = 0u; i < ACT_LINK_CMDS; i++) {
		struct ec_cmd *c = &s->cmds[i];

		if (c->used && c->tag == tag) {
			out_push(s->uuid, c->name, c->id, state, reason, NULL);
			if (state == RADIANT_ACT_STATE_NONE || radiant_act_state_terminal(state)) {
				c->used = false;
			}
			if (reason == RADIANT_ACT_R_RESTART) {
				LOG_WRN("%016llx: command %u failed restart, not sent again",
					(unsigned long long)s->uuid, tag);
			}
			return;
		}
	}
}

static int load_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
		   void *param)
{
	struct act_pairing *p = param;

	if ((key == NULL || *key == '\0') && len == sizeof(*p) &&
	    read_cb(cb_arg, p, sizeof(*p)) == (ssize_t)sizeof(*p)) {
		return 0;
	}
	return 0;
}

static void load_pairing(const struct ec_slot *s, bool old, struct act_pairing *p)
{
	char key[KEY_MAX];

	memset(p, 0, sizeof(*p));
	key_of(s->uuid, old, key);
	(void)settings_load_subtree_direct(key, load_cb, p);
	if (p->valid && p->devnum != s->devnum) {
		p->valid = 0u; /* another device under this uuid */
	}
}

static void slot_link_start(struct ec_slot *s)
{
	const struct act_link_io io = {
		.user = s, .send_frame = io_send_frame, .send_burst = io_send_burst,
		.persist = io_persist, .persist_old = io_persist_old, .result = io_result,
	};
	struct act_pairing p;
	struct act_pairing old;

	load_pairing(s, false, &p);
	load_pairing(s, true, &old);
	act_link_init(&s->l, &io, p.valid ? &p : NULL, old.valid ? &old : NULL);
	memset(&p, 0, sizeof(p)); /* the slot keys */
	memset(&old, 0, sizeof(old));
}

/* The air a component's channel holds in each tracked window for a burst
 * (radiant_ant_channel_burst_air_set()): a page 32 command is 3 packets, a
 * tagged answer 2. On the MPSL gate beside Thread a burst gets no other air
 * past its first packet (every grant extension is refused there): without
 * this, commands and answers went out and came back only while a scan's tail
 * happened to hold the air, as in the bridge's pairing window. */
#define BURST_AIR_PACKETS 3u

static void burst_air(uint8_t ch, uint8_t packets)
{
#if defined(CONFIG_ANT_DONGLE_RADIO_CORE)
	if (ch != NO_CHANNEL) {
		(void)radiant_ant_channel_burst_air_set(ch, packets);
	}
#else
	ARG_UNUSED(ch);
	ARG_UNUSED(packets);
#endif
}

static void set_tap(uint8_t i, uint32_t src, uint8_t ch)
{
	uint8_t old = (uint8_t)atomic_get(&taps[i].ch);
	k_spinlock_key_t key = k_spin_lock(&tap_lock);

	(void)atomic_set(&taps[i].src, (atomic_val_t)src);
	(void)atomic_set(&taps[i].ch, ch);
	taps[i].rx_n = 0u;
	taps[i].tagged_n = 0u;
	taps[i].burst_n = 0u;
	k_spin_unlock(&tap_lock, key);
	tap_tx_reset(i);
	if (old != ch) {
		burst_air(old, 0u);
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

/* ── The bridge's fan sink (CONFIG_RADIANT_BRIDGE_FAN_SINK) ──────────────
 *
 * radiant_fan_sink.h: heart-rate zones drive a kind-8 fan as a head unit.
 * It shares the fan slot's controller: it hears the fan's pages in place of
 * radiant_act_ctl_hear() (act_link_io.hear_ctl), its bursts go out on the
 * slot's link, and it runs every poll. One fan at a time, the first paired
 * one with the head-unit role. */
#ifdef CONFIG_RADIANT_BRIDGE_FAN_SINK
static int fan_slot = -1;

static int fan_hear(void *user, int64_t now, const uint8_t *data, size_t len,
		    uint32_t *counter)
{
	ARG_UNUSED(user);
	return radiant_fan_sink_heard(now, data, len, counter);
}

static void fan_send(void *user, const uint8_t burst[24])
{
	struct ec_slot *s = user;

	if (act_link_send_raw(&s->l, burst) != 0) {
		LOG_WRN("fan sink: a burst dropped, the link queue is full");
	}
}

static void fan_detach(int i)
{
	if (fan_slot < 0 || fan_slot != i) {
		return;
	}
	radiant_fan_sink_detach_ctl();
	act_link_ctl_shared(&slots[i].l, false);
	slots[i].l.io.hear_ctl = NULL;
	fan_slot = -1;
}

/* The sink's decisions in the log, at info: each change of what it drives
 * toward, holds or last heard back (not its retries or keep-alives, which
 * ride along in the line). Rare: a level moves with the rider's zone, and
 * commands are at least the minimum interval apart. */
static void fan_trace(void)
{
	static struct radiant_fan_sink_status last;
	static bool have_last;
	struct radiant_fan_sink_status st;

	radiant_fan_sink_status_now(&st);
	if (have_last && st.attached == last.attached && st.level == last.level &&
	    st.controlling == last.controlling && st.fan_heard == last.fan_heard &&
	    st.overridden == last.overridden && st.sent == last.sent &&
	    st.last_opcode == last.last_opcode && st.last_state == last.last_state &&
	    st.last_reason == last.last_reason && st.commands == last.commands &&
	    st.comm_gaps == last.comm_gaps) {
		return;
	}
	last = st;
	have_last = true;
	LOG_INF("fan sink: level %u target %d sent %d, control %u heard %u override %u; "
		"last 0x%02x %u/%u; commands %u retries %u keep-alives %u gaps %u",
		st.level, st.target, st.sent, st.controlling, st.fan_heard, st.overridden,
		st.last_opcode, st.last_state, st.last_reason, (unsigned int)st.commands,
		(unsigned int)st.retries, (unsigned int)st.keepalives,
		(unsigned int)st.comm_gaps);
}

static void fan_poll(int64_t now)
{
	if (fan_slot >= 0) {
		const struct ec_slot *s = &slots[fan_slot];

		if (s->src == RADIANT_BINDING_NONE || s->l.state != ACT_READY || !s->l.ctl_ready) {
			LOG_INF("%016llx: the fan sink lets this fan go",
				(unsigned long long)s->uuid);
			fan_detach(fan_slot);
		}
	}
	for (int i = 0; i < SLOTS && fan_slot < 0; i++) {
		struct ec_slot *s = &slots[i];

		if (s->src != RADIANT_BINDING_NONE && s->kind == &act_kind_fan &&
		    s->l.state == ACT_READY && s->l.ctl_ready &&
		    s->l.p.role == RADIANT_ACT_ROLE_HEAD_UNIT && s->l.p.role_set) {
			const struct radiant_fan_sink_io fio = { .user = s, .send = fan_send };

			radiant_fan_sink_attach_ctl(&s->l.ctl, &fio);
			act_link_ctl_shared(&s->l, true);
			s->l.io.hear_ctl = fan_hear;
			fan_slot = i;
			LOG_INF("%016llx: the fan sink drives this fan",
				(unsigned long long)s->uuid);
		}
	}
	radiant_fan_sink_run(now);
	fan_trace();
}
#else
static inline void fan_detach(int i)
{
	ARG_UNUSED(i);
}
#endif

static void drop_slot(uint8_t i, int64_t now)
{
	struct ec_slot *s = &slots[i];
	struct act_link_io io;

	fan_detach(i);
	io = s->l.io;

	/* What was outstanding ends with no answer; the stored pairing stays
	 * (persist is off for the forget). */
	io.persist = NULL;
	io.persist_old = NULL;
	s->l.io = io;
	act_link_forget(&s->l);
	LOG_INF("%016llx: released", (unsigned long long)s->uuid);
	clear_push(s->uuid);
	if (s->pair_watch) {
		out_push(s->uuid, "pair", s->pair_id, RADIANT_ACT_FAILED, 0u, NULL);
		s->pair_watch = false;
	}
	s->src = RADIANT_BINDING_NONE;
	s->uuid = 0u;
	s->kind = NULL;
	memset(s->cmds, 0, sizeof(s->cmds));
	if (act_tx_drop(&s->tx, now)) {
		set_tap(i, RADIANT_BINDING_NONE, NO_CHANNEL);
		s->ch = NO_CHANNEL;
		return;
	}
	/* The radio still holds a block or owes a terminal (radiant_ant.h
	 * B1-B5): the tap keeps the channel for its events, pages go nowhere,
	 * and the slot is not reused until drain_slot() frees it. */
	{
		k_spinlock_key_t key = k_spin_lock(&tap_lock);

		(void)atomic_set(&taps[i].src, (atomic_val_t)RADIANT_BINDING_NONE);
		k_spin_unlock(&tap_lock, key);
	}
	s->draining = true;
}

/* A dropped slot whose buffers the radio still had: feed what is left of
 * the burst, count blocks back, and free it once all is back. */
static void drain_slot(uint8_t i, int64_t now)
{
	struct ec_slot *s = &slots[i];
	bool ok;
	bool on_air;

	(void)tx_events(s, &ok, &on_air); /* a dropped slot's result is no one's */
	if (act_tx_drained(&s->tx, now)) {
		act_tx_init(&s->tx);
		set_tap(i, RADIANT_BINDING_NONE, NO_CHANNEL);
		s->ch = NO_CHANNEL;
		s->draining = false;
		LOG_DBG("slot %u drained", i);
	}
}

/* A channel a draining slot still listens on is not given to another. */
static bool channel_draining(uint8_t ch)
{
	for (uint8_t i = 0u; i < SLOTS; i++) {
		if (slots[i].draining && slots[i].ch == ch) {
			return true;
		}
	}
	return false;
}

static int start_pairing(struct ec_slot *s, int64_t now, uint8_t role)
{
#if defined(CONFIG_RADIANT_SEC_X25519)
	uint8_t scalar[32];
	int rc = sys_csrand_get(scalar, sizeof(scalar));

	if (rc == 0) {
		rc = act_link_pair(&s->l, now, s->kind->kind, scalar, s->kind->device_type,
				   s->kind->period, role);
	}
	memset(scalar, 0, sizeof(scalar));
	/* The candidate is named by the page 60 frame 0 that offers the
	 * window wanted, and matched on that same frame (act_link_hear()):
	 * a lost frame 0 waits for the next, until the pairer's 30 s. */
	LOG_INF("%016llx: pairing %s (%d)", (unsigned long long)s->uuid,
		rc == 0 ? "started" : "not started", rc);
	return rc;
#else
	ARG_UNUSED(s);
	ARG_UNUSED(now);
	ARG_UNUSED(role);
	return -ENOTSUP;
#endif
}

/* Bound components to slots, released ones out. */
static void assign(int64_t now)
{
	for (uint8_t i = 0u; i < SLOTS; i++) {
		struct ec_slot *s = &slots[i];
		const struct radiant_binding *b;

		if (s->src == RADIANT_BINDING_NONE) {
			continue;
		}
		b = radiant_binding_get(s->src);
		if (b == NULL || b->uuid != s->uuid || b->devnum != s->devnum ||
		    channel_of(s->src) != s->ch) {
			drop_slot(i, now);
		}
	}
	for (uint32_t src = 0u; src < RADIANT_BINDING_MAX; src++) {
		const struct radiant_binding *b = radiant_binding_get(src);
		const struct act_kind *k;
		uint8_t ch;
		uint8_t free_i = 0xFFu;
		bool have = false;

		if (b == NULL || b->transport != RADIANT_BINDING_TRANSPORT_ANT) {
			continue;
		}
		k = act_kind_for_device_type(b->devtype);
		if (k == NULL) {
			continue;
		}
		for (uint8_t i = 0u; i < SLOTS; i++) {
			if (slots[i].src == src) {
				have = true;
			} else if (slots[i].src == RADIANT_BINDING_NONE && !slots[i].draining &&
				   free_i == 0xFFu) {
				free_i = i;
			}
		}
		ch = channel_of(src);
		if (have || ch == NO_CHANNEL || free_i == 0xFFu || channel_draining(ch)) {
			continue;
		}
		slots[free_i].src = src;
		slots[free_i].uuid = b->uuid;
		slots[free_i].devnum = b->devnum;
		slots[free_i].ch = ch;
		slots[free_i].kind = k;
		act_tx_init(&slots[free_i].tx);
		slots[free_i].state_due = true;
		slots[free_i].last_link = 0xFFu;
		memset(slots[free_i].cmds, 0, sizeof(slots[free_i].cmds));
#if defined(CONFIG_RADIANT_SEC_X25519)
		slots[free_i].pair_log = 0xFFu;
		slots[free_i].pair_rx = 0u;
		slots[free_i].pair_p60 = 0u;
#endif
		act_view_init(&slots[free_i].view, k);
		slot_link_start(&slots[free_i]);
		set_tap(free_i, src, ch);
		LOG_INF("%016llx: %s %u on channel %u, %s", (unsigned long long)b->uuid, k->name,
			b->devnum, ch, slots[free_i].l.p.valid ? "paired" : "unpaired");
		/* Bound in the pairing window and not paired yet: pair now
		 * (the component's configuration window must be open too). */
		if (!slots[free_i].l.p.valid && self_channels_pairing_window_open()) {
			(void)start_pairing(&slots[free_i], now, RADIANT_ACT_ROLE_HEAD_UNIT);
		}
	}
}

/* The pairer's progress in the log: each change of its state (a window is
 * rare, so at info), and at debug every 5 s what it heard. */
static void pair_trace(struct ec_slot *s, int64_t now)
{
#if defined(CONFIG_RADIANT_SEC_X25519)
	uint8_t st = s->l.pairer_on ? (uint8_t)s->l.pairer.state : 0xFFu;

	if (st != s->pair_log) {
		LOG_INF("%016llx: pairer %u -> %u (link %u, heard %u, page 60 %u, "
			"frames %u acked %u failed)",
			(unsigned long long)s->uuid, s->pair_log, st, (unsigned int)s->l.state,
			s->pair_rx, s->pair_p60, s->l.n.frames, s->l.n.failed);
		s->pair_log = st;
		s->pair_log_t = now;
		if (st == 0xFFu) {
			s->pair_rx = 0u;
			s->pair_p60 = 0u;
		}
	} else if (st != 0xFFu && now - s->pair_log_t >= 5000) {
		s->pair_log_t = now;
		LOG_DBG("%016llx: pairer %u: heard %u, page 60 %u, frames %u/%u",
			(unsigned long long)s->uuid, st, s->pair_rx, s->pair_p60,
			s->l.n.frames, s->l.n.failed);
	}
#else
	ARG_UNUSED(s);
	ARG_UNUSED(now);
#endif
}

static void poll_slot(uint8_t i, int64_t now)
{
	struct ec_slot *s = &slots[i];
	struct ec_tap *t = &taps[i];
	uint8_t rx[RX_RING][8];
	uint8_t tagged[TAGGED_RING][16];
	uint8_t nrx;
	uint8_t ntag;
	k_spinlock_key_t key;
	bool ok;
	bool on_air;

	key = k_spin_lock(&tap_lock);
	nrx = t->rx_n;
	ntag = t->tagged_n;
	memcpy(rx, t->rx, (size_t)nrx * 8u);
	memcpy(tagged, t->tagged, (size_t)ntag * 16u);
	t->rx_n = 0u;
	t->tagged_n = 0u;
	k_spin_unlock(&tap_lock, key);

	for (uint8_t k = 0u; k < nrx; k++) {
		act_view_hear(&s->view, now, rx[k]);
#if defined(CONFIG_RADIANT_SEC_X25519)
		if (s->l.pairer_on) {
			s->pair_rx++;
			s->pair_p60 += rx[k][0] == RADIANT_ACT_PAGE_PAIRING ? 1u : 0u;
		}
#endif
		/* the window's frame 0 names the candidate (act_link_hear()) */
		act_link_hear(&s->l, now, s->devnum, rx[k], 8u);
	}
	for (uint8_t k = 0u; k < ntag; k++) {
		act_link_hear(&s->l, now, s->devnum, tagged[k], 16u);
	}
	if (tx_events(s, &ok, &on_air)) {
		if (on_air) {
			act_link_sent(&s->l, now, ok);
		} else {
			act_link_unsent(&s->l, now);
		}
	}
	act_link_tick(&s->l, now);
	/* Every poll: an unassign (a host reset, a re-pin) clears it. */
	burst_air(s->ch, BURST_AIR_PACKETS);
	pair_trace(s, now);
	if (s->pair_watch) {
		/* a "pair" from MQTT: its end on act/result */
		if (s->l.pair_failed || s->l.state == ACT_UNPAIRED) {
			/* the link may be ready all the same: on the pairing
			 * it had before */
			LOG_INF("%016llx: pairing failed, %s", (unsigned long long)s->uuid,
				s->l.p.valid ? "back to the one before" : "none left");
			out_push(s->uuid, "pair", s->pair_id, RADIANT_ACT_FAILED,
				 s->l.pair_reason, NULL);
			s->pair_watch = false;
		} else if (s->l.state == ACT_READY && s->l.step == ACT_STEP_DONE) {
			LOG_INF("%016llx: paired; old slots removed %u, left %u since start",
				(unsigned long long)s->uuid, (unsigned int)s->l.n.old_removed,
				(unsigned int)s->l.n.old_left);
			out_push(s->uuid, "pair", s->pair_id, RADIANT_ACT_COMPLETED, 0u, NULL);
			s->pair_watch = false;
		}
	}
	if (s->view.changed || s->l.state != s->last_link) {
		s->last_link = (uint8_t)s->l.state;
		s->state_due = true;
	}
}

/* The relay: every bound brake's page 1 (rule 2: any brake). */
static void relay_poll(int64_t now)
{
	enum act_relay_action a;

	for (uint32_t src = 0u; src < RADIANT_BINDING_MAX; src++) {
		const struct radiant_binding *b = radiant_binding_get(src);
		uint32_t seq;

		if (b == NULL || b->devtype != act_kind_brake.device_type) {
			if (brake_seq[src] != 0u) {
				act_relay_forget(&relay, src);
				brake_seq[src] = 0u;
			}
			continue;
		}
		seq = (uint32_t)atomic_get(&adapters[src].applied_seq);
		if (seq != brake_seq[src]) {
			brake_seq[src] = seq;
			/* the refresh interval the brake declared (16), or 0:
			 * the default */
			if (!act_relay_brake(&relay, src, now,
					     (int)atomic_get(&adapters[src].applied),
					     (uint16_t)atomic_get(&adapters[src].refresh)) &&
			    !brake_extra_logged) {
				brake_extra_logged = true;
				LOG_WRN("brake on binding %u not relayed: %u brakes already are",
					src, ACT_RELAY_BRAKES);
			}
		}
	}
	a = act_relay_tick(&relay, now);
#ifdef CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL
	if (a != ACT_RELAY_NONE) {
		int rc = light_ctrl_brake(a == ACT_RELAY_FORCE ? RADIANT_PROFILE_LIGHT_BRAKE_FORCE
							      : RADIANT_PROFILE_LIGHT_BRAKE_CANCEL);

		if (rc == -EBUSY) {
			/* every main light's controller busy: again soon */
			act_relay_missed(&relay, now, a);
		} else if (rc == 0) {
			LOG_DBG("brake relay: no main light connected");
		}
	}
#else
	ARG_UNUSED(a);
#endif
}

/* "available" 0 for a component not heard for SILENT_MS. */
static void silence_poll(void)
{
	uint32_t now = k_uptime_get_32();

	for (uint32_t src = 0u; src < RADIANT_BINDING_MAX; src++) {
		struct ec_adapter *a = &adapters[src];
		k_spinlock_key_t key = k_spin_lock(&adapter_lock);
		bool gone = act_presence_silent(&a->pres, now, SILENT_MS);

		if (gone) {
			/* neither cached page joins one heard after the silence
			 * (review d55671e7 finding 09) */
			act_pages_reset(&a->pages);
		}
		k_spin_unlock(&adapter_lock, key);
		if (gone) {
			post_available(src, false, ant_bridge_now_us());
		}
	}
}

/* ── Commands in (self thread) ──────────────────────────────────────────── */

static struct ec_slot *slot_of_uuid(uint64_t uuid)
{
	for (uint8_t i = 0u; i < SLOTS; i++) {
		if (slots[i].src != RADIANT_BINDING_NONE && slots[i].uuid == uuid) {
			return &slots[i];
		}
	}
	return NULL;
}

static const struct act_kind *kind_of(void *user, uint64_t uuid)
{
	struct ec_slot *s = slot_of_uuid(uuid);

	ARG_UNUSED(user);
	return s != NULL ? s->kind : NULL;
}

static int coord_send(void *user, uint64_t uuid, const uint8_t *body, size_t len, uint32_t tag)
{
	struct ec_slot *s = slot_of_uuid(uuid);

	ARG_UNUSED(user);
	if (s == NULL) {
		return -ENOTCONN;
	}
	return act_link_command(&s->l, k_uptime_get(), body, len, tag);
}

static void coord_outcome(void *user, uint8_t group, const struct act_coord_group *g,
			  bool final)
{
	ARG_UNUSED(user);
	ARG_UNUSED(g);
	if (group < ACT_COORD_GROUPS) {
		group_due[group] = true;
		group_final[group] = group_final[group] || final;
	}
}

static void component_req(const struct ec_in *in, int64_t now)
{
	struct ec_slot *s = slot_of_uuid(in->uuid);
	struct act_text_req r;
	uint32_t id = ++cmd_id & ~ACT_COORD_TAG_BIT;
	int rc;

	rc = act_text_component(in->text, in->len, s != NULL ? s->kind : NULL, ++text_seq, &r);
	if (s == NULL) {
		/* no component bound on that uuid: named and numbered all the same */
		out_push(in->uuid, r.name, r.id, 0u, 0u, "no_component");
		return;
	}
	if (rc != 0) {
		out_push(s->uuid, r.name, r.id, 0u, 0u, "refused");
		return;
	}
	switch (r.op) {
	case ACT_TEXT_PAIR:
		fan_detach((int)(s - slots));
		if (s->pair_watch) {
			/* the pairing this one replaces */
			out_push(s->uuid, "pair", s->pair_id, RADIANT_ACT_SUPERSEDED, 0u, NULL);
		}
		rc = start_pairing(s, now, r.role);
		s->pair_watch = rc == 0;
		s->pair_id = r.id;
		out_push(s->uuid, r.name, r.id, rc == 0 ? RADIANT_ACT_ACCEPTED : RADIANT_ACT_FAILED,
			 0u, NULL);
		s->state_due = true;
		return;
	case ACT_TEXT_FORGET:
		fan_detach((int)(s - slots));
		if (s->pair_watch) {
			out_push(s->uuid, "pair", s->pair_id, RADIANT_ACT_CANCELLED, 0u, NULL);
			s->pair_watch = false;
		}
		act_link_forget(&s->l);
		out_push(s->uuid, r.name, r.id, RADIANT_ACT_COMPLETED, 0u, NULL);
		/* the old document said paired: cleared, then the new one */
		clear_push(s->uuid);
		s->state_due = true;
		return;
	case ACT_TEXT_COMMAND:
		break;
	default:
		return;
	}
	for (uint8_t i = 0u; i < ACT_LINK_CMDS; i++) {
		if (!s->cmds[i].used) {
			/* In place first: a result can come back inside the call. */
			s->cmds[i] = (struct ec_cmd){ .tag = id, .id = r.id, .used = true };
			memcpy(s->cmds[i].name, r.name, sizeof(r.name));
			rc = act_link_command(&s->l, now, r.body, r.len, id);
			if (rc != 0) {
				s->cmds[i].used = false;
				/* not paired: no slot reaches the component */
				out_push(s->uuid, r.name, r.id, 0u, 0u,
					 rc == -ENOTCONN ? "no_component" : "busy");
			}
			return;
		}
	}
	out_push(s->uuid, r.name, r.id, 0u, 0u, "busy");
}

static void group_req(const struct ec_in *in)
{
	struct act_coord_group *g = &coord.g[in->group];
	struct act_text_req r;
	int rc = -EINVAL;

	if (act_text_group(in->text, in->len, g, kind_of, NULL, ++text_seq, &r) == 0) {
		switch (r.op) {
		case ACT_TEXT_MEMBERS:
			rc = act_coord_set_members(&coord, in->group, r.uuids, r.n);
			break;
		case ACT_TEXT_PRESET:
			rc = 0;
			for (uint8_t i = 0u; i < g->n && rc == 0; i++) {
				rc = act_coord_set_preset(&coord, in->group, r.preset, i,
							  r.bodies[i].body, r.bodies[i].len);
			}
			break;
		case ACT_TEXT_APPLY:
		case ACT_TEXT_DO: {
			bool was = group_final[in->group];

			group_final[in->group] = false;
			rc = r.op == ACT_TEXT_APPLY
				     ? act_coord_apply(&coord, in->group, r.preset)
				     : act_coord_do_each(&coord, in->group, r.bodies);
			if (rc != 0) {
				group_final[in->group] = was; /* the running one's */
			}
			break;
		}
		default:
			break;
		}
	}
	if (rc != 0) {
		size_t n = MIN((size_t)in->len, (size_t)GROUP_WORD - 1u);

		LOG_WRN("group %u: \"%.*s\" refused (%d)", in->group, (int)MIN(in->len, 40u),
			in->text, rc);
		/* on the group's result topic (act_text_group_refused()) */
		if (group_refused[in->group] != 0) {
			LOG_WRN("group %u: refusal of \"%s\" (%d) superseded, not published",
				in->group, group_word[in->group], group_refused[in->group]);
		}
		memcpy(group_word[in->group], in->text, n);
		group_word[in->group][n] = '\0';
		group_refused[in->group] = rc;
	}
}

static bool __maybe_unused feeding(void)
{
	for (uint8_t i = 0u; i < SLOTS; i++) {
		if (act_tx_feeding(&slots[i].tx)) {
			return true;
		}
	}
	return false;
}

static bool __maybe_unused busy(void)
{
	if (act_relay_busy(&relay) || k_msgq_num_used_get(&in_q) > 0u) {
		return true;
	}
	for (uint8_t i = 0u; i < SLOTS; i++) {
		if (slots[i].draining || (slots[i].src != RADIANT_BINDING_NONE &&
					  (!act_tx_free(&slots[i].tx) ||
					   act_link_busy(&slots[i].l)))) {
			return true;
		}
	}
	return false;
}

static void poll(void)
{
	int64_t now = k_uptime_get();
	struct ec_in in;

	k_mutex_lock(&ec_lock, K_FOREVER);
	assign(now);
	while (k_msgq_get(&in_q, &in, K_NO_WAIT) == 0) {
		if (in.group == 0xFFu) {
			component_req(&in, now);
		} else if (in.group < ACT_COORD_GROUPS) {
			group_req(&in);
		}
	}
	for (uint8_t i = 0u; i < SLOTS; i++) {
		if (slots[i].src != RADIANT_BINDING_NONE) {
			poll_slot(i, now);
		} else if (slots[i].draining) {
			drain_slot(i, now);
		}
	}
	act_coord_tick(&coord);  /* group members the full queue held back */
	relay_poll(now);
	silence_poll();
#ifdef CONFIG_RADIANT_BRIDGE_FAN_SINK
	fan_poll(now);
#endif
	k_mutex_unlock(&ec_lock);
}

void act_ctrl_idle(uint32_t ms)
{
	int64_t end = k_uptime_get() + ms;

	for (;;) {
		int64_t rem = end - k_uptime_get();
		uint32_t step;

		if (rem <= 0) {
			break;
		}
		step = (uint32_t)MIN(rem, (int64_t)POLL_MS);
#ifdef CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL
		if (feeding()) {
			/* A burst's last block waits for NEXT_DATA_BLOCK: at
			 * once, not at the light controller's next poll. */
			(void)k_sem_take(&wake, K_MSEC(MIN(step, 5u)));
		} else {
			/* The light controller's own wait, a poll at a time. */
			light_ctrl_idle(step);
			(void)k_sem_take(&wake, K_NO_WAIT);
		}
#else
		(void)k_sem_take(&wake, busy() ? K_MSEC(step) : K_MSEC(rem));
#endif
		poll();
	}
}

/* ── MQTT (keepalive thread) ────────────────────────────────────────────── */

static char sub_component[64];
static char sub_group[64];

const char *act_ctrl_mqtt_sub(uint8_t i)
{
	if (sub_component[0] == '\0') {
		(void)snprintf(sub_component, sizeof(sub_component), "radiant/%s/+/act/set",
			       CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID);
		(void)snprintf(sub_group, sizeof(sub_group), "radiant/%s/act/group/+/set",
			       CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID);
	}
	return i == 0u ? sub_component : i == 1u ? sub_group : NULL;
}

bool act_ctrl_mqtt_topic(const char *topic, size_t len)
{
	uint64_t uuid;
	uint8_t g;

	return act_text_topic_component(topic, len, CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID, &uuid) ==
		       0 ||
	       act_text_topic_group(topic, len, CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID, &g) == 0;
}

void act_ctrl_mqtt_in(const char *topic, size_t topic_len, const char *payload, size_t len)
{
	struct ec_in in;

	memset(&in, 0, sizeof(in));
	if (len > sizeof(in.text)) {
		LOG_WRN("ecomp: a command of %u bytes ignored", (unsigned int)len);
		return;
	}
	if (act_text_topic_component(topic, topic_len, CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID,
				     &in.uuid) == 0) {
		in.group = 0xFFu;
	} else if (act_text_topic_group(topic, topic_len, CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID,
					&in.group) != 0 || in.group >= ACT_COORD_GROUPS) {
		return;
	}
	memcpy(in.text, payload, len);
	in.len = (uint8_t)len;
	if (k_msgq_put(&in_q, &in, K_NO_WAIT) != 0) {
		LOG_WRN("ecomp: command queue full");
		return;
	}
	k_sem_give(&wake);
}

static const char *link_name(const struct act_link *l)
{
	switch (l->state) {
	case ACT_PAIRING: return "pairing";
	case ACT_JOINING: return "joining";
	case ACT_READY:   return "ready";
	case ACT_FAILED:  return "pairing_failed";
	default:          return "unpaired";
	}
}

/* The next thing due, formatted into `topic` and `json` (ec_lock held):
 * false when nothing is. Results first, then group outcomes, then state
 * documents. Taken off its queue or flag here, so the caller publishes
 * with the lock released. */
static bool next_out(int64_t now, char *topic, size_t tcap, char *json, size_t jcap,
		     bool *retain)
{
	char uuid[17];

	*retain = false;
	while (out_n > 0u) {
		struct ec_out o = outq[0];

		out_n--;
		memmove(&outq[0], &outq[1], (size_t)out_n * sizeof(outq[0]));
		act_text_uuid(o.uuid, uuid);
		(void)snprintf(topic, tcap, "radiant/%s/%s/act/result",
			       CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID, uuid);
		if (act_text_result(o.name, o.state, o.reason, o.transport, o.id, json, jcap) >
		    0) {
			return true;
		}
		LOG_WRN("%s: result \"%s\" %u/%u not formatted", uuid, o.name, o.state, o.reason);
	}
	for (uint8_t g = 0u; g < ACT_COORD_GROUPS; g++) {
		if (group_refused[g] == 0) {
			continue;
		}
		(void)snprintf(topic, tcap, "radiant/%s/act/group/%u/result",
			       CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID, g);
		if (act_text_group_refused(g, group_word[g], group_refused[g], json, jcap) > 0) {
			group_refused[g] = 0;
			return true;
		}
		group_refused[g] = 0;
	}
	if (clear_n > 0u) {
		act_text_uuid(clears[0], uuid);
		clear_n--;
		memmove(&clears[0], &clears[1], (size_t)clear_n * sizeof(clears[0]));
		(void)snprintf(topic, tcap, "radiant/%s/%s/act/state",
			       CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID, uuid);
		json[0] = '\0';     /* empty and retained: the broker forgets it */
		*retain = true;
		return true;
	}
	for (uint8_t g = 0u; g < ACT_COORD_GROUPS; g++) {
		if (!group_due[g]) {
			continue;
		}
		group_due[g] = false;
		(void)snprintf(topic, tcap, "radiant/%s/act/group/%u/result",
			       CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID, g);
		if (act_coord_outcome_json(g, &coord.g[g], group_final[g], json, jcap) > 0) {
			return true;
		}
	}
	for (uint8_t i = 0u; i < SLOTS; i++) {
		struct ec_slot *s = &slots[i];

		if (s->src == RADIANT_BINDING_NONE || !s->state_due ||
		    now - s->state_t < STATE_MIN_MS || act_view_held(&s->view, now)) {
			continue;
		}
		s->state_due = false;
		s->state_t = now;
		act_text_uuid(s->uuid, uuid);
		(void)snprintf(topic, tcap, "radiant/%s/%s/act/state",
			       CONFIG_ANT_DONGLE_MQTT_BRIDGE_ID, uuid);
		if (act_view_json(&s->view, now, s->devnum, link_name(&s->l), s->l.p.role, json,
				  jcap) > 0) {
			*retain = true;
			return true;
		}
		/* the old one would stand for it: cleared instead */
		LOG_WRN("%s: state document over %u bytes, retained one cleared", uuid, JSON_MAX);
		json[0] = '\0';
		*retain = true;
		return true;
	}
	return false;
}

void act_ctrl_mqtt_out(int (*publish)(const char *topic, const char *payload, bool retain))
{
	/* this thread's alone (mqtt_sink.c's keepalive thread) */
	static char json[JSON_MAX];
	static char topic[80];
	int64_t now = k_uptime_get();

	for (;;) {
		bool retain;
		bool due;
		int rc;

		/* Formatted under the lock, published without it: a slow broker
		 * write must not hold up the self thread's radio work. */
		k_mutex_lock(&ec_lock, K_FOREVER);
		due = next_out(now, topic, sizeof(topic), json, sizeof(json), &retain);
		k_mutex_unlock(&ec_lock);
		if (!due) {
			break;
		}
		rc = publish(topic, json, retain);
		if (rc != 0) {
			/* not silent: a result lost here is logged with its text */
			LOG_WRN("%s \"%s\": not published (%d)", topic, json, rc);
		}
	}
}

/* ── Start ──────────────────────────────────────────────────────────────── */

static int act_ctrl_init(void)
{
	static const struct act_coord_io cio = { .send = coord_send, .outcome = coord_outcome };

	for (uint8_t i = 0u; i < SLOTS; i++) {
		slots[i].src = RADIANT_BINDING_NONE;
		slots[i].ch = NO_CHANNEL;
		act_tx_init(&slots[i].tx);
		(void)atomic_set(&taps[i].src, (atomic_val_t)RADIANT_BINDING_NONE);
		(void)atomic_set(&taps[i].ch, NO_CHANNEL);
	}
	for (uint32_t src = 0u; src < RADIANT_BINDING_MAX; src++) {
		(void)atomic_set(&adapters[src].applied, -1);
	}
	act_coord_init(&coord, &cio);
	act_relay_init(&relay);
	return 0;
}

SYS_INIT(act_ctrl_init, APPLICATION, 0);
