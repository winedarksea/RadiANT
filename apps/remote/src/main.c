/* SPDX-License-Identifier: Apache-2.0 */
/*
 * apps/remote - a lever or a button pod: the RadiANT controller of one
 * Equipment Component (docs/radiant-actuator.md), or of several
 * (CONFIG_REMOTE_MULTI, main_multi.c), on rm_multi (rm_multi.h).
 *
 * Provenance: this project's own specification; nothing here derives from
 * sdk-ant or an ANT+ document. The channel handling is the Phase 0B spike
 * remote's `ri` link (archive/spikes/act_latency/src/remote.c): a slave on
 * the component's channel, closed between presses, opened by a press with
 * the frame queued before the search finds the master, so it goes in the
 * reply slot of the first beacon heard. The spike's bench instrumentation
 * (latency samples, the press line, the BLE arms) is not carried over.
 *
 * There is one link more than places for a pairing, so a new pairing is made
 * beside the one it replaces (rm_multi.h). Link i is ANT channel i, and a press
 * opens only the channel of its route.
 *
 * Settings: link i's pairing is "rm/pair" (i 0) or "rm/pair<i>"; a pod's routes are
 * "rm/route".
 *
 * Controls 0-3 are the board's sw0-sw3 (those it has) with the functions
 * CONFIG_REMOTE_FN_SW0..3; `rm press` drives them from the shell.
 *
 * Contexts (rm_app.h): radiant's event thread and the button work items
 * post to `evq`; the `rm` thread runs everything else. It sleeps while there is
 * nothing to do (rm_wait.h).
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/random/random.h>
#include <zephyr/settings/settings.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_wire.h>

#include "app_restart.h"
#include "rm_app.h"
#include "rm_buttons.h"
#include "rm_wait.h"

LOG_MODULE_REGISTER(remote, CONFIG_REMOTE_LOG_LEVEL);

#define RM_LINKS     (RM_PLACES + 1u)
#define RM_NET       0u
#define RM_EXCLUDE   4u
#define RM_REVISION  1u    /* the control description's revision */

BUILD_ASSERT(RM_PLACES >= 1 && RM_PLACES <= RM_MULTI_MAX, "1-4 pairings");
#if defined(CONFIG_RADIANT_MAX_CHANNELS)
BUILD_ASSERT(RM_LINKS <= CONFIG_RADIANT_MAX_CHANNELS, "a channel for each link");
#endif

static const uint8_t ant_plus_key[8] = {
	0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45,
};

static const struct rm_control controls[] = {
	{ 0u, CONFIG_REMOTE_FN_SW0 },
	{ 1u, CONFIG_REMOTE_FN_SW1 },
	{ 2u, CONFIG_REMOTE_FN_SW2 },
	{ 3u, CONFIG_REMOTE_FN_SW3 },
};

static K_MUTEX_DEFINE(rm_mutex);
static struct rm_multi multi;
static struct rm_radio_counts counts;
extern const k_tid_t rm_thread;

struct rm_multi *rm_multi_lock(void)
{
	(void)k_mutex_lock(&rm_mutex, K_FOREVER);
	return &multi;
}

struct rm_link *rm_lock(void)
{
	struct rm_multi *m = rm_multi_lock();
	struct rm_link *l = rm_multi_at(m, 0u);

	if (m->fresh != RM_LINK_NONE) {
		return &m->link[m->fresh];
	}
	for (uint8_t i = 0; l == NULL && i < m->links; i++) {
		if (m->link[i].state != RM_UNPAIRED) {
			l = &m->link[i]; /* leaving */
		}
	}
	return l != NULL ? l : &m->link[0];
}

void rm_unlock(void)
{
	(void)k_mutex_unlock(&rm_mutex);
	if (k_current_get() != rm_thread) {
		rm_wake(); /* whatever was changed under it */
	}
}

const struct rm_radio_counts *rm_radio_counts(void)
{
	return &counts;
}

uint8_t rm_controls(void)
{
	return ARRAY_SIZE(controls);
}

/* ── Events ─────────────────────────────────────────────────────────────── */

enum ev_type {
	EV_TICK = 0,
	EV_INPUT,
	EV_RX,
	EV_BURST,
	EV_SENT,
	EV_FAILED,
	EV_NEXT_BLOCK,
	EV_CLOSED,
	EV_LOST,         /* back to search: whoever it finds next is asked */
};

struct ev {
	uint8_t type;
	uint8_t ch;      /* the channel (= link) */
	uint8_t a;       /* control index; burst sequence */
	uint8_t b;       /* pressed; burst last */
	uint8_t data[8];
};

K_MSGQ_DEFINE(evq, sizeof(struct ev), 32, 4);

static atomic_t lost_end[RM_LINKS];    /* 1 sent, 2 failed */
static atomic_t lost_close[RM_LINKS];
static atomic_t lost_release;          /* controls, a bit each */
static atomic_t reopen;                /* channels to close, a bit each */

/* The queue is full: what may not be lost goes in a flag. */
static void keep(const struct ev *e)
{
	counts.queue_full++;
	if (e->type == EV_INPUT) {
		if (e->b == 0u) {
			/* a lost *released* would leave the button down for good */
			(void)atomic_set_bit(&lost_release, e->a);
		}
		return;
	}
	if (e->ch >= RM_LINKS) {
		return;
	}
	if (e->type == EV_SENT || e->type == EV_FAILED) {
		(void)atomic_set(&lost_end[e->ch], e->type == EV_SENT ? 1 : 2);
	} else if (e->type == EV_CLOSED) {
		(void)atomic_set(&lost_close[e->ch], 1);
	}
}

static void post(const struct ev *e)
{
	if (k_msgq_put(&evq, e, K_NO_WAIT) != 0) {
		keep(e);
	} else if (e->type == EV_INPUT && e->b != 0u) {
		(void)atomic_clear_bit(&lost_release, e->a); /* it ends the old press */
	}
	rm_wake();
}

void rm_post_input(uint8_t index, bool pressed)
{
	struct ev e = { .type = EV_INPUT, .a = index, .b = pressed };

	post(&e);
}

void radiant_ant_on_message(const struct radiant_ant_msg *msg)
{
	struct ev e = { 0 };

	if (msg == NULL || msg->data == NULL || msg->len < 1u) {
		return;
	}
	if (msg->id == RADIANT_WIRE_MESG_RESPONSE_EVENT_ID &&
	    msg->len >= RADIANT_WIRE_MESG_RESPONSE_EVENT_SIZE &&
	    msg->data[1] == RADIANT_WIRE_MESG_EVENT_ID) {
		if (msg->data[0] >= RM_LINKS) {
			return;
		}
		e.ch = msg->data[0];
		switch (msg->data[2]) {
		case RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED:
			e.type = EV_SENT;
			break;
		case RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED:
			e.type = EV_FAILED;
			break;
		case RADIANT_WIRE_EVENT_TRANSFER_NEXT_DATA_BLOCK:
			e.type = EV_NEXT_BLOCK;
			break;
		case RADIANT_WIRE_EVENT_CHANNEL_CLOSED:
			e.type = EV_CLOSED;
			break;
		case RADIANT_WIRE_EVENT_RX_FAIL_GO_TO_SEARCH:
			e.type = EV_LOST;
			break;
		default:
			return;
		}
	} else if (msg->len >= 9u &&
		   (msg->data[0] & RADIANT_WIRE_BURST_HEADER_CHANNEL_MASK) < RM_LINKS) {
		e.ch = msg->data[0] & RADIANT_WIRE_BURST_HEADER_CHANNEL_MASK;
		/* A component's pages are broadcasts. Acknowledged data here is not one of
		 * them: it is what another controller or a group member sends, or the
		 * last packet of a burst whose first one was missed, a tag. A tag that
		 * begins with 0x30 would read as page 48 with a wrong session. */
		if (msg->id == RADIANT_WIRE_MESG_BROADCAST_DATA_ID) {
			e.type = EV_RX;
		} else if (msg->id == RADIANT_WIRE_MESG_BURST_DATA_ID) {
			e.type = EV_BURST;
			e.a = (uint8_t)((msg->data[0] >> RADIANT_WIRE_BURST_HEADER_SEQ_SHIFT) &
					RADIANT_WIRE_BURST_HEADER_SEQ_MASK);
			e.b = (msg->data[0] & RADIANT_WIRE_BURST_HEADER_LAST) != 0u;
		} else {
			return;
		}
		memcpy(e.data, &msg->data[1], 8u);
	} else {
		return;
	}
	post(&e);
}

/* ── The channels ───────────────────────────────────────────────────────── */

/* One per link, under the link mutex. */
struct chan {
	bool open;
	bool closing;
	uint16_t master;
	uint16_t excluded[RM_EXCLUDE];
	uint8_t n_excluded;
	int64_t linger_until;
	uint8_t in_burst[16];
	uint8_t in_n;
	uint8_t out_blk[3][8];
	uint8_t out_next;
	uint8_t frame_buf[8];
	bool out_owned;
};

static struct chan chans[RM_LINKS];

static uint8_t ch_of(void *user)
{
	return (uint8_t)(uintptr_t)user;
}

static void burst_feed(uint8_t ch)
{
	struct chan *c = &chans[ch];

	while (c->out_next < 3u) {
		uint8_t seg = c->out_next == 0u ? RADIANT_ANT_BURST_SEGMENT_START
			      : c->out_next == 2u ? RADIANT_ANT_BURST_SEGMENT_END
						  : RADIANT_ANT_BURST_SEGMENT_CONTINUE;

		if (radiant_ant_burst_tx(ch, 8u, c->out_blk[c->out_next], seg) != 0) {
			return;
		}
		c->out_next++;
	}
}

#if defined(CONFIG_REMOTE_QUIET_LEVER)
/* Only for the bench: owner ruling 111 (2026-12-23) allows an answer filter for front gear
 * changers, not for levers. Off by default, and in every shipped configuration. */
static atomic_t own_slots[RM_LINKS];   /* rm_link_answers(); 0: everything is answered */
static volatile uint32_t left_alone;

/* In the radio's interrupt. */
static bool lever_answers(void *ctx, uint8_t ch, const uint8_t payload[8])
{
	ARG_UNUSED(ctx);
	if (rm_link_answers((uint16_t)atomic_get(&own_slots[ch]), payload)) {
		return true;
	}
	left_alone++;
	return false;
}

uint32_t rm_answers_left(void)
{
	return left_alone;
}
#endif

/* Before each frame goes, so before an answer to it can come: a slot that a pairing has
 * just given is known by then. Under the link mutex. */
static void slots_known(uint8_t ch)
{
#if defined(CONFIG_REMOTE_QUIET_LEVER)
	(void)atomic_set(&own_slots[ch], rm_multi_slots(&multi, ch));
#else
	ARG_UNUSED(ch);
#endif
}

static int io_send_frame(void *user, const uint8_t frame[8])
{
	uint8_t ch = ch_of(user);
	struct chan *c = &chans[ch];

	if (!c->open || c->closing) {
		return -ENOTCONN;
	}
	if (c->out_owned) {
		return -EBUSY;
	}
	memcpy(c->frame_buf, frame, sizeof(c->frame_buf));
	slots_known(ch);
	if (radiant_ant_acknowledge_message_tx(ch, 8u, c->frame_buf) != 0) {
		counts.refused++;
		return -EBUSY;
	}
	c->out_owned = true;
	return 0;
}

static int io_send_burst(void *user, const uint8_t burst[24])
{
	uint8_t ch = ch_of(user);
	struct chan *c = &chans[ch];

	if (!c->open || c->closing) {
		return -ENOTCONN;
	}
	if (c->out_owned) {
		return -EBUSY;
	}
	memcpy(c->out_blk, burst, sizeof(c->out_blk));
	slots_known(ch);
	if (radiant_ant_burst_tx(ch, 8u, c->out_blk[0], RADIANT_ANT_BURST_SEGMENT_START) != 0) {
		counts.refused++;
		return -EBUSY;
	}
	c->out_owned = true;
	c->out_next = 1u;
	burst_feed(ch);
	return 0;
}

#if defined(CONFIG_REMOTE_SETTINGS)
static void pair_key(uint8_t ch, char *buf, size_t len)
{
	if (ch == 0u) {
		(void)snprintf(buf, len, "rm/pair");
	} else {
		(void)snprintf(buf, len, "rm/pair%u", ch);
	}
}
#endif

static int io_persist(void *user, const struct rm_pairing *p)
{
#if defined(CONFIG_REMOTE_SETTINGS)
	char key[16];
	int rc;

	pair_key(ch_of(user), key, sizeof(key));
	rc = settings_save_one(key, p, sizeof(*p));
	if (rc != 0) {
		LOG_ERR("settings: pairing %u write failed (%d)", ch_of(user), rc);
	}
	return rc;
#else
	ARG_UNUSED(user);
	ARG_UNUSED(p);
	return 0;
#endif
}

static int channel_open(uint8_t ch)
{
	struct chan *c = &chans[ch];
	const struct rm_pairing *p = &multi.link[ch].p;
	uint16_t period = rm_channel_period(p, CONFIG_REMOTE_PERIOD);
	int rc = radiant_ant_channel_assign(ch, RADIANT_WIRE_CHANNEL_TYPE_SLAVE, RM_NET, 0u);

	if (rc == 0) {
		rc = radiant_ant_channel_id_set(ch, p->devnum, p->device_type, 0u);
	}
	if (rc == 0 && p->devnum == 0u && c->n_excluded != 0u) {
		for (uint8_t i = 0; i < c->n_excluded && rc == 0; i++) {
			uint8_t id[4] = { (uint8_t)c->excluded[i], (uint8_t)(c->excluded[i] >> 8),
					  p->device_type, 0u };

			rc = radiant_ant_id_list_add(ch, id, i);
		}
		if (rc == 0) {
			rc = radiant_ant_id_list_config(ch, c->n_excluded, 1u);
		}
	}
	if (rc == 0) {
		rc = radiant_ant_channel_period_set(ch, period);
	}
#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
	if (rc == 0 && period == RADIANT_ACT_PERIOD_AWAKE) {
		/* every slot of a component on the standby grid */
		rc = radiant_ant_fast_offset_set(ch, true);
	}
#endif
	if (rc == 0) {
		rc = radiant_ant_channel_radio_freq_set(ch, 57u);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_search_timeout_set(ch, 12u); /* 30 s */
	}
	if (rc == 0) {
		rc = radiant_ant_channel_open(ch);
	}
	if (rc == 0) {
		c->open = true;
		c->master = p->devnum;
		c->in_n = 0u;
		counts.opens++;
	} else {
		(void)radiant_ant_channel_unassign(ch);
	}
	return rc;
}

static void channel_close(uint8_t ch)
{
	if (radiant_ant_channel_close(ch) == 0) {
		chans[ch].closing = true;
	} else {
		(void)radiant_ant_channel_unassign(ch);
		chans[ch].open = false;
	}
}

static void exclude(uint8_t ch, uint16_t devnum)
{
	struct chan *c = &chans[ch];

	if (c->n_excluded < RM_EXCLUDE) {
		c->excluded[c->n_excluded++] = devnum;
	} else {
		memmove(&c->excluded[0], &c->excluded[1], sizeof(c->excluded[0]) * (RM_EXCLUDE - 1u));
		c->excluded[RM_EXCLUDE - 1u] = devnum;
	}
	counts.excluded++;
}

static void heard(uint8_t ch, int64_t now, const uint8_t *data, size_t len)
{
	struct chan *c = &chans[ch];
	struct rm_link *l = &multi.link[ch];

	if (c->closing) {
		return; /* what was queued before the close */
	}
	if (c->master == 0u) {
		uint8_t type;
		uint8_t tt;

		if (radiant_ant_channel_id_get(ch, &c->master, &type, &tt) != 0 || c->master == 0u) {
			return;
		}
		if (l->p.devnum != 0u && c->master != l->p.devnum) {
			c->master = 0u; /* another one found: ours by number */
			channel_close(ch);
			return;
		}
#if defined(CONFIG_RADIANT_SEC_X25519)
		if (l->state == RM_PAIRING && l->p.devnum == 0u &&
		    !rm_link_candidate(l, now, c->master)) {
			exclude(ch, c->master);
			c->master = 0u;
			channel_close(ch);
			return;
		}
#endif
	}
	counts.heard++;
	rm_multi_hear(&multi, ch, now, c->master, data, len);
}

/* The pairer of `ch` left its candidate: the radio is to find another one, so it is
 * excluded and the channel closed. */
static void leave_dropped(uint8_t ch)
{
#if defined(CONFIG_RADIANT_SEC_X25519)
	uint16_t devnum = rm_link_take_dropped(&multi.link[ch]);

	if (devnum == 0u) {
		return;
	}
	exclude(ch, devnum);
	chans[ch].master = 0u;
	if (chans[ch].open && !chans[ch].closing) {
		channel_close(ch);
	}
#else
	ARG_UNUSED(ch);
#endif
}

/* ── Pairing and the stored records ─────────────────────────────────────── */

#if defined(CONFIG_RADIANT_SEC_X25519)
/* A pairing that waits for one that leaves (at most RM_LEAVE_MS): one of them at a
 * time has the radio. Under the link mutex. */
static struct {
	bool have;
	bool app;
	uint8_t device_type;
	uint8_t scalar[32];
} next_pair;

/* Under the link mutex. -EAGAIN: later. */
static int pair_now(const uint8_t scalar[32], uint8_t device_type, bool app)
{
	int rc = rm_multi_pair(&multi, k_uptime_get(),
			       app ? RADIANT_ACT_WINDOW_APP : RADIANT_ACT_WINDOW_REMOTE, 0u,
			       scalar, device_type,
			       rm_period_for(device_type, CONFIG_REMOTE_PERIOD));

	if (rc < 0) {
		return rc;
	}
	chans[rc].n_excluded = 0u;
	(void)atomic_or(&reopen, BIT(rc));
	for (uint8_t ch = 0; ch < RM_LINKS; ch++) {
		chans[ch].linger_until = 0; /* the search needs the radio */
	}
	return 0;
}

/* The pairing that waited, once nothing leaves any more. In the rm thread, under the
 * link mutex. */
static void pair_next(void)
{
	int rc;

	if (!next_pair.have || rm_multi_leaving(&multi)) {
		return;
	}
	rc = pair_now(next_pair.scalar, next_pair.device_type, next_pair.app);
	memset(&next_pair, 0, sizeof(next_pair));
	if (rc != 0) {
		LOG_ERR("pair: %d", rc);
		rm_buttons_show(EQ_LIGHT_FAILED);
	}
}
#endif

int rm_pair_start(uint8_t device_type, bool app)
{
#if defined(CONFIG_RADIANT_SEC_X25519)
	uint8_t scalar[32];
	int rc;

	if (device_type == 0u) {
		device_type = CONFIG_REMOTE_DEVICE_TYPE;
	}
	if (device_type == 0u) {
		return -EINVAL;
	}
	rc = sys_csrand_get(scalar, sizeof(scalar));
	if (rc != 0) {
		return rc;
	}
	(void)rm_multi_lock();
	counts.pairings++;
	memset(&next_pair, 0, sizeof(next_pair));
	rc = pair_now(scalar, device_type, app);
	if (rc == -EAGAIN) {
		next_pair.have = true;
		next_pair.app = app;
		next_pair.device_type = device_type;
		memcpy(next_pair.scalar, scalar, sizeof(scalar));
		rc = 0;
	}
	rm_unlock();
	radiant_sec_wipe(scalar, sizeof(scalar));
	return rc;
#else
	ARG_UNUSED(device_type);
	ARG_UNUSED(app);
	return -ENOTSUP;
#endif
}

void rm_pair_stop(void)
{
#if defined(CONFIG_RADIANT_SEC_X25519)
	(void)rm_multi_lock();
	memset(&next_pair, 0, sizeof(next_pair));
	rm_multi_pair_stop(&multi, k_uptime_get());
	rm_unlock();
#endif
}

void rm_forget_one(uint8_t place)
{
	rm_multi_leave(rm_multi_lock(), place, k_uptime_get());
	rm_unlock();
}

void rm_forget(void)
{
	(void)rm_multi_lock();
	rm_pair_stop();
	for (uint8_t i = 0; i < RM_PLACES; i++) {
		rm_forget_one(i);
	}
	rm_unlock();
	rm_buttons_show(EQ_LIGHT_CLEARED);
}

enum rm_left rm_forget_wait(uint8_t place)
{
	enum rm_left left;
	bool leaving;

	for (;;) {
		left = rm_multi_left(rm_multi_lock(), place, &leaving);
		rm_unlock();
		if (!leaving) {
			return left;
		}
		k_sleep(K_MSEC(20));
	}
}

/* ── What the buttons do, and the light ─────────────────────────────────── */

static atomic_t to_do;          /* enum rm_btn_do, a bit each */

void rm_button_do(enum rm_btn_do what)
{
	(void)atomic_or(&to_do, BIT(what));
	rm_wake();
}

/* The component type a button pairs with: the build's, else that of the newest
 * pairing. 0: there is none to go by. */
static uint8_t button_device_type(void)
{
	uint8_t type = CONFIG_REMOTE_DEVICE_TYPE;
	uint32_t seq = 0u;

	for (uint8_t i = 0; type == 0u && i < RM_PLACES; i++) {
		const struct rm_link *l = rm_multi_at(&multi, i);

		if (l != NULL && l->p.seq >= seq) {
			seq = l->p.seq;
			type = l->p.device_type;
		}
	}
	return type;
}

/* In the rm thread, under the link mutex. */
static void run_buttons(void)
{
	static uint32_t mine;           /* the pairing a hold began */
	atomic_val_t what = atomic_clear(&to_do);

	if ((what & BIT(RM_BTN_PAIR)) != 0) {
		int rc = rm_pair_start(button_device_type(), false);

		mine = counts.pairings;
		LOG_INF("buttons: ready to pair for 30 s (%d)", rc);
		if (rc != 0) {
			rm_buttons_show(EQ_LIGHT_FAILED);
		}
	}
	if ((what & BIT(RM_BTN_WARN)) != 0 && mine == counts.pairings) {
		rm_pair_stop();
	}
	if ((what & BIT(RM_BTN_FORGET)) != 0) {
		LOG_WRN("buttons: every pairing is forgotten");
		rm_forget();
	}
}

/* A press nobody answered, that never went, or that was refused: the rider presses again
 * if the gear did not change. While a pairing runs the light belongs to it, and the same
 * blink would say that the pairing failed: then the log and `rm status` have the press
 * alone. In the rm thread, under the link mutex, before show_pairing(). */
static void show_presses(void)
{
	bool pairing = multi.fresh != RM_LINK_NONE;

	if (!rm_multi_take_failed(&multi)) {
		return;
	}
#if defined(CONFIG_RADIANT_SEC_X25519)
	pairing = pairing || next_pair.have;
#endif
	LOG_WRN("remote: a press was not confirmed (`rm status`)");
	if (!pairing) {
		rm_buttons_show(EQ_LIGHT_FAILED);
	}
}

/* How the newest pairing went, once, and what the light shows meanwhile. In the rm
 * thread, under the link mutex. */
static void show_pairing(void)
{
	static enum rm_pair_end was;
	bool pairing = multi.fresh != RM_LINK_NONE;
	bool paired = false;

#if defined(CONFIG_RADIANT_SEC_X25519)
	pairing = pairing || next_pair.have;
#endif
	for (uint8_t i = 0; i < RM_PLACES; i++) {
		const struct rm_link *l = rm_multi_at(&multi, i);

		paired = paired || l != NULL;
	}
	if (multi.pair_end != was) {
		was = multi.pair_end;
		if (was == RM_PAIR_JOINED) {
			rm_buttons_show(EQ_LIGHT_JOINED);
		} else if (was == RM_PAIR_FAILED) {
			LOG_WRN("remote: pairing failed%s", paired ? ", nothing replaced" : "");
			rm_buttons_show(EQ_LIGHT_FAILED);
		}
	}
	rm_buttons_state(paired, pairing);
}

#if defined(CONFIG_REMOTE_SETTINGS)
static struct rm_pairing stored[RM_LINKS];
static bool stored_have[RM_LINKS];

static int h_set(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg)
{
	const char *next;

#if defined(CONFIG_REMOTE_MULTI)
	if (settings_name_steq(name, "route", &next) && next == NULL) {
		return rm_route_set(len, read_cb, cb_arg);
	}
#endif
	for (uint8_t i = 0; i < RM_LINKS; i++) {
		char key[8];

		if (i == 0u) {
			(void)snprintf(key, sizeof(key), "pair");
		} else {
			(void)snprintf(key, sizeof(key), "pair%u", i);
		}
		if (settings_name_steq(name, key, &next) && next == NULL) {
			/* one from before `seq` and `place` ends there (the same
			 * version; beta structures stay at v1) */
			if (len != sizeof(stored[i]) && len != RM_PAIRING_BASE_LEN) {
				return -EINVAL;
			}
			memset(&stored[i], 0, sizeof(stored[i]));
			stored_have[i] = read_cb(cb_arg, &stored[i], len) == (ssize_t)len;
			return stored_have[i] ? 0 : -EIO;
		}
	}
	return -ENOENT;
}

SETTINGS_STATIC_HANDLER_DEFINE(rm, "rm", NULL, h_set, NULL, NULL);
#endif

static uint32_t identity(void)
{
	uint8_t id[16];
	ssize_t n = hwinfo_get_device_id(id, sizeof(id));
	uint32_t v = 0x52414E54u; /* a fixed fallback: no id, one value */

	for (ssize_t i = 0; i + 3 < n; i += 4) {
		v ^= (uint32_t)id[i] | ((uint32_t)id[i + 1] << 8) |
		     ((uint32_t)id[i + 2] << 16) | ((uint32_t)id[i + 3] << 24);
	}
	return v;
}

/* ── The rm thread ──────────────────────────────────────────────────────── */

/* A terminal of ours. One with nothing out (a late one, after the close
 * already handed the frame back) is not the current item's. */
static void out_ended(uint8_t ch, int64_t now, bool ok)
{
	struct chan *c = &chans[ch];

	if (!c->out_owned) {
		return;
	}
	c->out_owned = false;
	c->out_next = 3u;
	rm_multi_sent(&multi, ch, now, ok);
}

static void ch_closed(uint8_t ch, int64_t now)
{
	struct chan *c = &chans[ch];

	(void)radiant_ant_channel_unassign(ch);
	c->open = false;
	c->closing = false;
	counts.closes++;
	if (c->out_owned) {
		c->out_owned = false; /* the unassign hands every block back */
		c->out_next = 3u;
		rm_multi_sent(&multi, ch, now, false); /* whatever was out is lost */
	}
}

/* Nothing in the links has a time or waits for the radio. The channels are asked apart.
 * Under the link mutex. */
static bool links_idle(void)
{
#if defined(CONFIG_RADIANT_SEC_X25519)
	if (next_pair.have) {
		return false;
	}
#endif
	return rm_multi_idle(&multi);
}

static void rm_thread_fn(void *a, void *b, void *c_)
{
	bool idle = false;

	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c_);

	for (;;) {
		struct ev e;
		uint8_t left;
		bool want[RM_LINKS];
		int64_t now;
		int rc;

		if (!rm_wait(&evq, &e, idle)) {
			e.type = EV_TICK;
			e.ch = 0u;
		}
		now = k_uptime_get();
		app_restart_alive(now, false); /* no channel between presses */
		(void)rm_multi_lock();
		for (uint8_t ch = 0; ch < RM_LINKS; ch++) {
			if (atomic_set(&lost_close[ch], 0) != 0) {
				(void)atomic_set(&lost_end[ch], 0);
				if (chans[ch].open) {
					ch_closed(ch, now);
				}
			}
			switch (atomic_set(&lost_end[ch], 0)) {
			case 1:
				out_ended(ch, now, true);
				break;
			case 2:
				out_ended(ch, now, false);
				break;
			default:
				break;
			}
		}
		switch (e.type) {
		case EV_INPUT: {
			uint8_t to = RM_LINK_NONE;

			if (e.b != 0u) {
				uint8_t place = rm_multi_route(&multi, e.a);

				to = place < RM_PLACES ? multi.at[place] : RM_LINK_NONE;
			} else if (e.a < RM_CONTROLS_MAX) {
				to = multi.pressed_to[e.a];
				if (to < RM_LINKS && !multi.link[to].down[e.a]) {
					to = RM_LINK_NONE; /* it was stuck: nothing goes */
				}
			}
			if (to < RM_LINKS) {
				chans[to].linger_until = now + CONFIG_REMOTE_LINGER_MS;
			}
			rc = rm_multi_input(&multi, now, e.a, e.b != 0u);
			if (rc != 0 && rc != -EAGAIN) {
				LOG_WRN("input %u: %d", e.a, rc);
			}
			break;
		}
		case EV_RX:
			heard(e.ch, now, e.data, 8u);
			break;
		case EV_BURST: {
			struct chan *c = &chans[e.ch];

			if (e.a == 0u) {
				c->in_n = 0u;
			}
			if (c->in_n < 2u) {
				memcpy(&c->in_burst[c->in_n * 8u], e.data, 8u);
				c->in_n++;
			}
			if (e.b != 0u) {
				if (c->in_n == 2u) {
					heard(e.ch, now, c->in_burst, 16u);
				}
				c->in_n = 0u;
			}
			break;
		}
		case EV_SENT:
		case EV_FAILED:
			out_ended(e.ch, now, e.type == EV_SENT);
			break;
		case EV_NEXT_BLOCK:
			burst_feed(e.ch);
			break;
		case EV_CLOSED:
			ch_closed(e.ch, now);
			break;
		case EV_LOST:
			chans[e.ch].master = 0u;
			break;
		default:
			break;
		}
		if (k_msgq_num_used_get(&evq) == 0u) { /* after the press it ends */
			atomic_val_t up = atomic_clear(&lost_release);

			for (uint8_t i = 0; up != 0 && i < ARRAY_SIZE(controls); i++) {
				if ((up & BIT(i)) != 0) {
					(void)rm_multi_input(&multi, now, i, false);
				}
			}
		}
		run_buttons();
		rm_multi_tick(&multi, now);
		left = rm_multi_take_left(&multi);
		for (uint8_t ch = 0; ch < RM_LINKS; ch++) {
			if ((left & BIT(ch)) != 0u) {
				LOG_INF("remote: a pairing has gone%s",
					multi.link[ch].left == RM_LEFT_FREED
						? ", its component freed the slot"
						: ", its component did not confirm");
				chans[ch].linger_until = 0;
				if (chans[ch].open && !chans[ch].closing) {
					channel_close(ch); /* its number is gone */
				}
			}
			leave_dropped(ch);
			slots_known(ch);
		}
#if defined(CONFIG_RADIANT_SEC_X25519)
		pair_next();
#endif
		show_presses();
		show_pairing();
		for (uint8_t ch = 0; ch < RM_LINKS; ch++) {
			if (atomic_test_and_clear_bit(&reopen, ch) && chans[ch].open &&
			    !chans[ch].closing) {
				channel_close(ch);
			}
			want[ch] = rm_multi_want(&multi, ch) || now < chans[ch].linger_until;
		}
		idle = links_idle();
		rm_unlock();

		counts.open = false;
		for (uint8_t ch = 0; ch < RM_LINKS; ch++) {
			idle = idle && !want[ch];
			if (want[ch] && !chans[ch].open) {
				rc = channel_open(ch);
				if (rc != 0) {
					LOG_ERR("channel %u open refused (0x%02x)", ch, rc);
					k_sleep(K_MSEC(500));
				}
			} else if (!want[ch] && chans[ch].open && !chans[ch].closing) {
				channel_close(ch);
			}
			counts.open = counts.open || chans[ch].open;
		}
		idle = idle && !counts.open; /* one that closes is open still */
	}
}

K_THREAD_DEFINE(rm_thread, 4096, rm_thread_fn, NULL, NULL, NULL, K_PRIO_PREEMPT(2), 0,
		SYS_FOREVER_MS);

int main(void)
{
	struct rm_io io[RM_LINKS];
	const struct rm_pairing *restored[RM_LINKS] = { 0 };
	const struct rm_route_record *route = NULL;
#if defined(CONFIG_REMOTE_MULTI)
	const struct rm_multi_io mio = { .persist_route = rm_route_persist };
#else
	const struct rm_multi_io mio = { 0 };
#endif
	bool paired = false;
	int rc;

	/* Under the lock: after repeated crashes the start waits, and no `rm`
	 * command but `rm status` and `rm uf2` reaches a link not set up. */
	(void)rm_multi_lock();
	(void)app_restart_begin();
	app_restart_wait();
	rm_unlock();

	for (uint8_t i = 0; i < RM_LINKS; i++) {
		io[i] = (struct rm_io){
			.user = (void *)(uintptr_t)i,
			.send_frame = io_send_frame,
			.send_burst = io_send_burst,
			.persist = io_persist,
		};
	}
#if defined(CONFIG_REMOTE_SETTINGS)
	rc = settings_subsys_init();
	if (rc == 0) {
		rc = settings_load_subtree("rm");
	}
	if (rc != 0) {
		LOG_WRN("settings: load %d, starting unpaired", rc);
	}
	for (uint8_t i = 0; i < RM_LINKS; i++) {
		restored[i] = stored_have[i] ? &stored[i] : NULL;
	}
#if defined(CONFIG_REMOTE_MULTI)
	route = rm_route_stored();
#endif
#endif
	(void)rm_multi_lock();
	rm_multi_init(&multi, RM_PLACES, io, controls, ARRAY_SIZE(controls), RM_REVISION,
		      identity(), restored, route, &mio);
	for (uint8_t i = 0; i < RM_LINKS; i++) {
		multi.link[i].keepalive_ms = CONFIG_REMOTE_KEEPALIVE_MS;
		multi.link[i].hold_max_ms = CONFIG_REMOTE_HOLD_MAX_S * 1000u;
		multi.link[i].side = CONFIG_REMOTE_SIDE;
	}
	rm_unlock();

	rc = radiant_ant_init();
	if (rc == 0) {
		rc = radiant_ant_network_address_set(RM_NET, ant_plus_key);
	}
#if defined(CONFIG_REMOTE_QUIET_LEVER)
	for (uint8_t ch = 0; ch < RM_LINKS && rc == 0; ch++) {
		rc = radiant_ant_answer_filter_set(ch, lever_answers, NULL);
	}
#endif
	if (rc != 0) {
		LOG_ERR("radiant init failed (0x%02x)", rc);
		app_restart_idle();
		return 0;
	}
	for (uint8_t i = 0; i < RM_PLACES; i++) {
		const struct rm_link *l = rm_multi_at(&multi, i);

		if (l != NULL) {
			paired = true;
			LOG_INF("remote: pairing %u: 0x%02x #%u, slot %u", i, l->p.device_type,
				l->p.devnum, l->p.slot);
		}
	}
	if (!paired) {
		LOG_INF("remote: not paired (`rm pair <device type>` during a window)");
	}
	rm_buttons_state(paired, false);
	rm_buttons_start();
	k_thread_start(rm_thread);
	return 0;
}
