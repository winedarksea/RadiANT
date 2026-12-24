/* SPDX-License-Identifier: Apache-2.0 */
/*
 * apps/remote, CONFIG_REMOTE_MULTI: a pod with several pairings, one
 * Equipment Component each (rm_multi.h), compiled instead of main.c.
 *
 * Provenance: this project's own specification; nothing here derives from
 * sdk-ant or an ANT+ document. It is main.c's channel handling (the Phase 0B
 * spike's `ri` link, archive/spikes/act_latency/src/remote.c) once per
 * pairing: pairing i is ANT channel i, a slave on its component's channel,
 * closed between presses and opened by the press routed to it. A press opens
 * only the channel of its route; the others stay closed.
 *
 * Settings: pairing 0 is "rm/pair" (main.c's, so a single-component pod
 * built again with this option keeps its pairing), pairing i "rm/pair<i>",
 * the routes and what was learned "rm/route".
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/random/random.h>
#include <zephyr/settings/settings.h>

#include <radiant/radiant_ant.h>
#include <radiant/radiant_wire.h>

#include "app_restart.h"
#include "rm_app.h"

LOG_MODULE_REGISTER(remote, CONFIG_REMOTE_LOG_LEVEL);

#define RM_LINKS     CONFIG_REMOTE_LINKS
#define RM_NET       0u
#define RM_EXCLUDE   4u
#define RM_REVISION  1u

BUILD_ASSERT(RM_LINKS >= 2 && RM_LINKS <= RM_MULTI_MAX, "REMOTE_LINKS 2-4");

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

struct rm_multi *rm_multi_lock(void)
{
	(void)k_mutex_lock(&rm_mutex, K_FOREVER);
	return &multi;
}

struct rm_link *rm_lock(void)
{
	return &rm_multi_lock()->link[0];
}

void rm_unlock(void)
{
	(void)k_mutex_unlock(&rm_mutex);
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
	EV_REOPEN,
};

struct ev {
	uint8_t type;
	uint8_t ch;      /* the channel (= pairing) */
	uint8_t a;       /* control index; burst sequence */
	uint8_t b;       /* pressed; burst last */
	uint8_t data[8];
};

K_MSGQ_DEFINE(evq, sizeof(struct ev), 32, 4);

static atomic_t lost_end[RM_LINKS];    /* 1 sent, 2 failed */
static atomic_t lost_close[RM_LINKS];

static void post(const struct ev *e)
{
	if (k_msgq_put(&evq, e, K_NO_WAIT) != 0) {
		counts.queue_full++;
		if (e->ch >= RM_LINKS) {
			return;
		}
		if (e->type == EV_SENT || e->type == EV_FAILED) {
			(void)atomic_set(&lost_end[e->ch], e->type == EV_SENT ? 1 : 2);
		} else if (e->type == EV_CLOSED) {
			(void)atomic_set(&lost_close[e->ch], 1);
		}
	}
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
		if (msg->id == RADIANT_WIRE_MESG_BROADCAST_DATA_ID ||
		    msg->id == RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID) {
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

/* One per pairing; only the rm thread touches them. */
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

static void io_persist(void *user, const struct rm_pairing *p)
{
#if defined(CONFIG_REMOTE_SETTINGS)
	char key[16];
	int rc;

	pair_key(ch_of(user), key, sizeof(key));
	rc = settings_save_one(key, p, sizeof(*p));
	if (rc != 0) {
		LOG_ERR("settings: pairing %u write failed (%d)", ch_of(user), rc);
	}
#else
	ARG_UNUSED(user);
	ARG_UNUSED(p);
#endif
}

static void io_persist_route(void *user, const struct rm_route_record *r)
{
	ARG_UNUSED(user);
#if defined(CONFIG_REMOTE_SETTINGS)
	int rc = settings_save_one("rm/route", r, sizeof(*r));

	if (rc != 0) {
		LOG_ERR("settings: route write failed (%d)", rc);
	}
#else
	ARG_UNUSED(r);
#endif
}

static int channel_open(uint8_t ch)
{
	struct chan *c = &chans[ch];
	const struct rm_pairing *p = &multi.link[ch].p;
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
		rc = radiant_ant_channel_period_set(
			ch, rm_channel_period(p, CONFIG_REMOTE_PERIOD));
	}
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

/* A device number another pairing holds is not this one's to pair with. */
static bool held_elsewhere(uint8_t ch, uint16_t devnum, uint8_t device_type)
{
	for (uint8_t i = 0; i < RM_LINKS; i++) {
		const struct rm_pairing *p = &multi.link[i].p;

		if (i != ch && p->valid && p->devnum == devnum && p->device_type == device_type) {
			return true;
		}
	}
	return false;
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
		    (held_elsewhere(ch, c->master, l->p.device_type) ||
		     !rm_link_candidate(l, now, c->master))) {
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

/* The pairer of `ch` left its candidate: as main.c. */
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

/* ── Buttons ────────────────────────────────────────────────────────────── */

#define SW_SPEC(n) GPIO_DT_SPEC_GET_OR(DT_ALIAS(sw##n), gpios, {0})

static const struct gpio_dt_spec buttons[4] = { SW_SPEC(0), SW_SPEC(1), SW_SPEC(2), SW_SPEC(3) };
static struct gpio_callback button_cb[4];
static struct k_work_delayable button_work[4];
static bool button_level[4];

static void button_settle(struct k_work *w)
{
	struct k_work_delayable *d = k_work_delayable_from_work(w);
	uint8_t i = (uint8_t)(d - button_work);
	bool level = gpio_pin_get_dt(&buttons[i]) > 0;

	if (level != button_level[i]) {
		button_level[i] = level;
		rm_post_input(i, level);
	}
}

static void button_isr(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
	uint8_t i = (uint8_t)(cb - button_cb);

	ARG_UNUSED(dev);
	ARG_UNUSED(pins);
	(void)k_work_reschedule(&button_work[i], K_MSEC(15));
}

static void buttons_init(void)
{
	for (uint8_t i = 0; i < ARRAY_SIZE(buttons); i++) {
		k_work_init_delayable(&button_work[i], button_settle);
		if (buttons[i].port == NULL || !gpio_is_ready_dt(&buttons[i]) ||
		    gpio_pin_configure_dt(&buttons[i], GPIO_INPUT) != 0) {
			continue;
		}
		gpio_init_callback(&button_cb[i], button_isr, BIT(buttons[i].pin));
		if (gpio_add_callback(buttons[i].port, &button_cb[i]) == 0) {
			(void)gpio_pin_interrupt_configure_dt(&buttons[i], GPIO_INT_EDGE_BOTH);
		}
	}
}

/* ── Pairing and the stored records ─────────────────────────────────────── */

static void reopen(uint8_t ch)
{
	struct ev e = { .type = EV_REOPEN, .ch = ch };

	post(&e);
}

#if defined(CONFIG_RADIANT_SEC_X25519)
/* A pairing that waits for the place `ch` to be left (at most RM_LEAVE_MS). Under
 * the link mutex. */
static struct {
	bool have;
	bool app;
	uint8_t ch;
	uint8_t device_type;
	uint8_t scalar[32];
} next_pair;

static int pair_now(uint8_t ch, const uint8_t scalar[32], uint8_t device_type, bool app)
{
	multi.r.gc_type[ch] = RM_GC_UNKNOWN;
	chans[ch].n_excluded = 0u;
	return rm_link_pair(&multi.link[ch], k_uptime_get(),
			    app ? RADIANT_ACT_WINDOW_APP : RADIANT_ACT_WINDOW_REMOTE, 0u,
			    scalar, device_type,
			    rm_period_for(device_type, CONFIG_REMOTE_PERIOD));
}
#endif

/* Pairing `ch` has left: a pairing that waited for its place begins. In the rm
 * thread, under the link mutex. */
static void has_left(uint8_t ch)
{
	LOG_INF("remote: pairing %u forgotten%s", ch,
		multi.link[ch].left == RM_LEFT_FREED ? ", the component freed its slot"
						     : ", the component did not confirm");
#if defined(CONFIG_RADIANT_SEC_X25519)
	if (next_pair.have && next_pair.ch == ch) {
		int rc = pair_now(ch, next_pair.scalar, next_pair.device_type, next_pair.app);

		memset(&next_pair, 0, sizeof(next_pair));
		if (rc != 0) {
			LOG_ERR("pair: %d", rc);
		}
	}
#endif
	if (chans[ch].open && !chans[ch].closing) {
		channel_close(ch); /* its number is gone */
	}
}

int rm_pair_start(uint8_t device_type, bool app)
{
#if defined(CONFIG_RADIANT_SEC_X25519)
	uint8_t scalar[32];
	int rc;
	int i;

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
	/* A free pairing: a full pod refuses, it never drops one. */
	i = rm_multi_free(&multi);
	if (i >= 0) {
		rc = pair_now((uint8_t)i, scalar, device_type, app);
	} else {
		rc = rm_multi_leaving(&multi);
		if (rc >= 0) {
			next_pair.have = true;
			next_pair.app = app;
			next_pair.ch = (uint8_t)rc;
			next_pair.device_type = device_type;
			memcpy(next_pair.scalar, scalar, sizeof(scalar));
			rc = 0;
		}
	}
	rm_unlock();
	memset(scalar, 0, sizeof(scalar));
	if (i >= 0) {
		reopen((uint8_t)i);
	}
	return rc;
#else
	ARG_UNUSED(device_type);
	ARG_UNUSED(app);
	return -ENOTSUP;
#endif
}

void rm_forget_one(uint8_t i)
{
	if (i >= RM_LINKS) {
		return;
	}
	(void)rm_multi_lock();
#if defined(CONFIG_RADIANT_SEC_X25519)
	if (next_pair.ch == i) {
		memset(&next_pair, 0, sizeof(next_pair));
	}
#endif
	rm_multi_leave(&multi, i, k_uptime_get());
	if (multi.link[i].state != RM_LEAVING) {
		reopen(i);
	}
	rm_unlock();
}

enum rm_left rm_forget_wait(uint8_t i)
{
	enum rm_left left;
	bool leaving;

	if (i >= RM_LINKS) {
		return RM_LEFT_NOTHING;
	}
	for (;;) {
		leaving = rm_multi_lock()->link[i].state == RM_LEAVING;
		left = multi.link[i].left;
		rm_unlock();
		if (!leaving) {
			return left;
		}
		k_sleep(K_MSEC(20));
	}
}

void rm_forget(void)
{
	for (uint8_t i = 0; i < RM_LINKS; i++) {
		rm_forget_one(i);
	}
}

#if defined(CONFIG_REMOTE_SETTINGS)
static struct rm_pairing stored[RM_LINKS];
static bool stored_have[RM_LINKS];
static struct rm_route_record stored_route;
static bool stored_route_have;

static int h_set(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg)
{
	const char *next;

	if (settings_name_steq(name, "route", &next) && next == NULL) {
		if (len != sizeof(stored_route)) {
			return -EINVAL;
		}
		stored_route_have = read_cb(cb_arg, &stored_route, sizeof(stored_route)) ==
				    (ssize_t)sizeof(stored_route);
		return stored_route_have ? 0 : -EIO;
	}
	for (uint8_t i = 0; i < RM_LINKS; i++) {
		char key[8];

		if (i == 0u) {
			(void)snprintf(key, sizeof(key), "pair");
		} else {
			(void)snprintf(key, sizeof(key), "pair%u", i);
		}
		if (settings_name_steq(name, key, &next) && next == NULL) {
			if (len != sizeof(stored[i])) {
				return -EINVAL;
			}
			stored_have[i] = read_cb(cb_arg, &stored[i], sizeof(stored[i])) ==
					 (ssize_t)sizeof(stored[i]);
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
	uint32_t v = 0x52414E54u;

	for (ssize_t i = 0; i + 3 < n; i += 4) {
		v ^= (uint32_t)id[i] | ((uint32_t)id[i + 1] << 8) |
		     ((uint32_t)id[i + 2] << 16) | ((uint32_t)id[i + 3] << 24);
	}
	return v;
}

/* ── The rm thread ──────────────────────────────────────────────────────── */

static void out_ended(uint8_t ch, int64_t now, bool ok)
{
	struct chan *c = &chans[ch];

	if (!c->out_owned) {
		return;
	}
	c->out_owned = false;
	c->out_next = 3u;
	rm_link_sent(&multi.link[ch], now, ok);
}

static void ch_closed(uint8_t ch, int64_t now)
{
	struct chan *c = &chans[ch];

	(void)radiant_ant_channel_unassign(ch);
	c->open = false;
	c->closing = false;
	counts.closes++;
	if (c->out_owned) {
		c->out_owned = false;
		c->out_next = 3u;
		rm_link_sent(&multi.link[ch], now, false);
	}
}

static void rm_thread_fn(void *a, void *b, void *c_)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c_);

	for (;;) {
		struct ev e;
		bool leaving[RM_LINKS];
		bool want[RM_LINKS];
		int64_t now;
		int rc = k_msgq_get(&evq, &e, K_MSEC(20));

		if (rc != 0) {
			e.type = EV_TICK;
			e.ch = 0u;
		}
		now = k_uptime_get();
		app_restart_alive(now, false); /* no channel between presses */
		(void)rm_multi_lock();
		for (uint8_t ch = 0; ch < RM_LINKS; ch++) {
			leaving[ch] = multi.link[ch].state == RM_LEAVING;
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
			uint8_t to = e.b != 0u ? rm_multi_route(&multi, e.a)
					       : (e.a < RM_CONTROLS_MAX ? multi.pressed_to[e.a]
									 : RM_ROUTE_NONE);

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
		case EV_REOPEN:
			if (chans[e.ch].open && !chans[e.ch].closing) {
				channel_close(e.ch);
			}
			break;
		default:
			break;
		}
		rm_multi_tick(&multi, now);
		for (uint8_t ch = 0; ch < RM_LINKS; ch++) {
			if (leaving[ch] && multi.link[ch].state != RM_LEAVING) {
				has_left(ch);
			}
			leave_dropped(ch);
			want[ch] = rm_link_busy(&multi.link[ch]) || now < chans[ch].linger_until;
		}
		rm_unlock();

		counts.open = false;
		for (uint8_t ch = 0; ch < RM_LINKS; ch++) {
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
	}
}

K_THREAD_DEFINE(rm_thread, 4096, rm_thread_fn, NULL, NULL, NULL, K_PRIO_PREEMPT(2), 0,
		SYS_FOREVER_MS);

int main(void)
{
	struct rm_io io[RM_LINKS];
	const struct rm_pairing *restored[RM_LINKS] = { 0 };
	const struct rm_route_record *route = NULL;
	const struct rm_multi_io mio = { .persist_route = io_persist_route };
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
	route = stored_route_have ? &stored_route : NULL;
#endif
	(void)rm_multi_lock();
	rm_multi_init(&multi, RM_LINKS, io, controls, ARRAY_SIZE(controls), RM_REVISION,
		      identity(), restored, route, &mio);
	for (uint8_t i = 0; i < RM_LINKS; i++) {
		multi.link[i].keepalive_ms = CONFIG_REMOTE_KEEPALIVE_MS;
		multi.link[i].side = CONFIG_REMOTE_SIDE;
	}
	rm_unlock();

	rc = radiant_ant_init();
	if (rc == 0) {
		rc = radiant_ant_network_address_set(RM_NET, ant_plus_key);
	}
	if (rc != 0) {
		LOG_ERR("radiant init failed (0x%02x)", rc);
		app_restart_idle();
		return 0;
	}
	buttons_init();
	k_thread_start(rm_thread);
	for (uint8_t i = 0; i < RM_LINKS; i++) {
		const struct rm_link *l = &multi.link[i];

		if (l->state == RM_READY) {
			LOG_INF("remote: pairing %u: 0x%02x #%u, slot %u", i, l->p.device_type,
				l->p.devnum, l->p.slot);
		}
	}
	LOG_INF("remote: %u pairings (`rm pair <device type>` takes a free one)", RM_LINKS);
	return 0;
}
