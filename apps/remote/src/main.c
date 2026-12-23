/* SPDX-License-Identifier: Apache-2.0 */
/*
 * apps/remote - a lever or a button pod: the RadiANT controller of one
 * Equipment Component (docs/radiant-actuator.md), on rm_link (rm_link.h).
 *
 * Provenance: this project's own specification; nothing here derives from
 * sdk-ant or an ANT+ document. The channel handling is the Phase 0B spike
 * remote's `ri` link (archive/spikes/act_latency/src/remote.c): a slave on
 * the component's channel, closed between presses, opened by a press with
 * the frame queued before the search finds the master, so it goes in the
 * reply slot of the first beacon heard. The spike's bench instrumentation
 * (latency samples, the press line, the BLE arms) is not carried over.
 *
 * Controls 0-3 are the board's sw0-sw3 (those it has) with the functions
 * CONFIG_REMOTE_FN_SW0..3; `rm press` drives them from the shell.
 *
 * Contexts (rm_app.h): radiant's event thread and the button work items
 * post to `evq`; the `rm` thread runs everything else.
 */
#include <errno.h>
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

#define RM_CH        0u
#define RM_NET       0u
#define RM_EXCLUDE   4u
#define RM_REVISION  1u    /* the control description's revision */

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
static struct rm_link link;
static struct rm_radio_counts counts;

struct rm_link *rm_lock(void)
{
	(void)k_mutex_lock(&rm_mutex, K_FOREVER);
	return &link;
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
	uint8_t a;       /* control index; burst sequence */
	uint8_t b;       /* pressed; burst last */
	uint8_t data[8];
};

K_MSGQ_DEFINE(evq, sizeof(struct ev), 24, 4);

/* A terminal or a close the full queue could not take: the rm thread
 * picks it up from here, or the link would wait on it for ever. */
static atomic_t lost_end;    /* 1 sent, 2 failed */
static atomic_t lost_close;

static void post(const struct ev *e)
{
	if (k_msgq_put(&evq, e, K_NO_WAIT) != 0) {
		counts.queue_full++;
		if (e->type == EV_SENT || e->type == EV_FAILED) {
			(void)atomic_set(&lost_end, e->type == EV_SENT ? 1 : 2);
		} else if (e->type == EV_CLOSED) {
			(void)atomic_set(&lost_close, 1);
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
		if (msg->data[0] != RM_CH) {
			return;
		}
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
		   (msg->data[0] & RADIANT_WIRE_BURST_HEADER_CHANNEL_MASK) == RM_CH) {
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

/* ── The channel ────────────────────────────────────────────────────────── */

/* Only the rm thread touches these. */
static bool ch_open;
static bool ch_closing;
static uint16_t master;          /* the device number tracked, 0 unknown */
static uint16_t excluded[RM_EXCLUDE];
static uint8_t n_excluded;
static int64_t linger_until;
static uint8_t in_burst[16];
static uint8_t in_n;
static uint8_t out_blk[3][8];
static uint8_t out_next;
static uint8_t frame_buf[8];
/* frame_buf or out_blk is the radio's until its terminal (or the close):
 * nothing is copied into them before, whatever rm_link thinks. */
static bool out_owned;

static void burst_feed(void)
{
	while (out_next < 3u) {
		uint8_t seg = out_next == 0u ? RADIANT_ANT_BURST_SEGMENT_START
			      : out_next == 2u ? RADIANT_ANT_BURST_SEGMENT_END
					       : RADIANT_ANT_BURST_SEGMENT_CONTINUE;

		if (radiant_ant_burst_tx(RM_CH, 8u, out_blk[out_next], seg) != 0) {
			return; /* the rest after NEXT_DATA_BLOCK */
		}
		out_next++;
	}
}

static int io_send_frame(void *user, const uint8_t frame[8])
{
	ARG_UNUSED(user);
	if (!ch_open || ch_closing) {
		return -ENOTCONN;
	}
	if (out_owned) {
		return -EBUSY;
	}
	memcpy(frame_buf, frame, sizeof(frame_buf));
	if (radiant_ant_acknowledge_message_tx(RM_CH, 8u, frame_buf) != 0) {
		counts.refused++;
		return -EBUSY;
	}
	out_owned = true;
	return 0;
}

static int io_send_burst(void *user, const uint8_t burst[24])
{
	ARG_UNUSED(user);
	if (!ch_open || ch_closing) {
		return -ENOTCONN;
	}
	if (out_owned) {
		return -EBUSY;
	}
	memcpy(out_blk, burst, sizeof(out_blk));
	if (radiant_ant_burst_tx(RM_CH, 8u, out_blk[0], RADIANT_ANT_BURST_SEGMENT_START) != 0) {
		counts.refused++;
		return -EBUSY;
	}
	out_owned = true;
	out_next = 1u;
	burst_feed();
	return 0;
}

static void io_persist(void *user, const struct rm_pairing *p)
{
	ARG_UNUSED(user);
#if defined(CONFIG_REMOTE_SETTINGS)
	/* In the rm thread, before the counter block it reserves is used. */
	int rc = settings_save_one("rm/pair", p, sizeof(*p));

	if (rc != 0) {
		LOG_ERR("settings: pairing write failed (%d)", rc);
	}
#else
	ARG_UNUSED(p);
#endif
}

static int channel_open(void)
{
	const struct rm_pairing *p = &link.p;
	int rc = radiant_ant_channel_assign(RM_CH, RADIANT_WIRE_CHANNEL_TYPE_SLAVE, RM_NET, 0u);

	if (rc == 0) {
		rc = radiant_ant_channel_id_set(RM_CH, p->devnum, p->device_type, 0u);
	}
	if (rc == 0 && p->devnum == 0u && n_excluded != 0u) {
		for (uint8_t i = 0; i < n_excluded && rc == 0; i++) {
			uint8_t id[4] = { (uint8_t)excluded[i], (uint8_t)(excluded[i] >> 8),
					  p->device_type, 0u };

			rc = radiant_ant_id_list_add(RM_CH, id, i);
		}
		if (rc == 0) {
			rc = radiant_ant_id_list_config(RM_CH, n_excluded, 1u);
		}
	}
	if (rc == 0) {
		rc = radiant_ant_channel_period_set(
			RM_CH, rm_channel_period(p, CONFIG_REMOTE_PERIOD));
	}
	if (rc == 0) {
		rc = radiant_ant_channel_radio_freq_set(RM_CH, 57u);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_search_timeout_set(RM_CH, 12u); /* 30 s */
	}
	if (rc == 0) {
		rc = radiant_ant_channel_open(RM_CH);
	}
	if (rc == 0) {
		ch_open = true;
		master = p->devnum;
		in_n = 0u;
		counts.opens++;
	} else {
		(void)radiant_ant_channel_unassign(RM_CH);
	}
	counts.open = ch_open;
	return rc;
}

static void channel_close(void)
{
	if (radiant_ant_channel_close(RM_CH) == 0) {
		ch_closing = true;
	} else {
		/* A search that timed out is closed already. */
		(void)radiant_ant_channel_unassign(RM_CH);
		ch_open = false;
	}
	counts.open = ch_open;
}

/* The pairer turns a master down: keep it out of the next search. */
static void exclude(uint16_t devnum)
{
	if (n_excluded < RM_EXCLUDE) {
		excluded[n_excluded++] = devnum;
	} else {
		memmove(&excluded[0], &excluded[1], sizeof(excluded[0]) * (RM_EXCLUDE - 1u));
		excluded[RM_EXCLUDE - 1u] = devnum;
	}
	counts.excluded++;
}

/* A page from the master: find out who it is while pairing, then hear it. */
static void heard(int64_t now, const uint8_t *data, size_t len)
{
	if (ch_closing) {
		return; /* what was queued before the close */
	}
	if (master == 0u) {
		uint8_t type;
		uint8_t tt;

		if (radiant_ant_channel_id_get(RM_CH, &master, &type, &tt) != 0 || master == 0u) {
			return;
		}
		if (link.p.devnum != 0u && master != link.p.devnum) {
			/* lost and another one found: look for ours by number */
			master = 0u;
			channel_close();
			return;
		}
#if defined(CONFIG_RADIANT_SEC_X25519)
		if (link.state == RM_PAIRING && link.p.devnum == 0u &&
		    !rm_link_candidate(&link, now, master)) {
			exclude(master);
			master = 0u;
			channel_close(); /* reopened by the loop, with the exclusion */
			return;
		}
#endif
	}
	counts.heard++;
	rm_link_hear(&link, now, master, data, len);
}

/* The pairer left its candidate (no window in time, or the wrong one): the
 * channel still tracks it, so it is closed, and the loop opens it again with
 * the exclusion. */
static void leave_dropped(void)
{
#if defined(CONFIG_RADIANT_SEC_X25519)
	uint16_t devnum = rm_link_take_dropped(&link);

	if (devnum == 0u) {
		return;
	}
	exclude(devnum);
	master = 0u;
	if (ch_open && !ch_closing) {
		channel_close();
	}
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

/* ── Pairing and the stored record ──────────────────────────────────────── */

static void reopen(void)
{
	struct ev e = { .type = EV_REOPEN };

	post(&e);
}

#if defined(CONFIG_RADIANT_SEC_X25519)
/* A pairing that waits for the old one to leave (at most RM_LEAVE_MS). Under the
 * link mutex. */
static struct {
	bool have;
	bool app;
	uint8_t device_type;
	uint8_t scalar[32];
} next_pair;

static int pair_now(const uint8_t scalar[32], uint8_t device_type, bool app)
{
	n_excluded = 0u;
	return rm_link_pair(&link, k_uptime_get(),
			    app ? RADIANT_ACT_WINDOW_APP : RADIANT_ACT_WINDOW_REMOTE, 0u,
			    scalar, device_type,
			    rm_period_for(device_type, CONFIG_REMOTE_PERIOD));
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
	(void)rm_lock();
	if (link.p.valid != 0u) {
		rm_link_leave(&link, k_uptime_get());
	}
	next_pair.have = link.state == RM_LEAVING;
	if (next_pair.have) {
		next_pair.app = app;
		next_pair.device_type = device_type;
		memcpy(next_pair.scalar, scalar, sizeof(scalar));
	} else {
		rc = pair_now(scalar, device_type, app);
		reopen();
	}
	rm_unlock();
	memset(scalar, 0, sizeof(scalar));
	return rc;
#else
	ARG_UNUSED(device_type);
	ARG_UNUSED(app);
	return -ENOTSUP;
#endif
}

void rm_forget(void)
{
	(void)rm_lock();
#if defined(CONFIG_RADIANT_SEC_X25519)
	memset(&next_pair, 0, sizeof(next_pair));
#endif
	rm_link_leave(&link, k_uptime_get());
	if (link.state != RM_LEAVING) {
		reopen();
	}
	rm_unlock();
}

enum rm_left rm_forget_wait(uint8_t i)
{
	enum rm_left left;
	bool leaving;

	ARG_UNUSED(i);
	for (;;) {
		leaving = rm_lock()->state == RM_LEAVING;
		left = link.left;
		rm_unlock();
		if (!leaving) {
			return left;
		}
		k_sleep(K_MSEC(20));
	}
}

/* The old pairing has left: its channel goes, and a pairing that waited for
 * that begins. In the rm thread, under the link mutex. */
static void has_left(void)
{
	LOG_INF("remote: pairing forgotten%s", link.left == RM_LEFT_FREED
						       ? ", the component freed its slot"
						       : ", the component did not confirm");
#if defined(CONFIG_RADIANT_SEC_X25519)
	if (next_pair.have) {
		int rc = pair_now(next_pair.scalar, next_pair.device_type, next_pair.app);

		memset(&next_pair, 0, sizeof(next_pair));
		if (rc != 0) {
			LOG_ERR("pair: %d", rc);
		}
	}
#endif
	if (ch_open && !ch_closing) {
		channel_close();
	}
}

#if defined(CONFIG_REMOTE_SETTINGS)
static struct rm_pairing stored;
static bool stored_have;

static int h_set(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg)
{
	const char *next;

	if (settings_name_steq(name, "pair", &next) && next == NULL) {
		if (len != sizeof(stored)) {
			return -EINVAL;
		}
		stored_have = read_cb(cb_arg, &stored, sizeof(stored)) == (ssize_t)sizeof(stored);
		return stored_have ? 0 : -EIO;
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
static void out_ended(int64_t now, bool ok)
{
	if (!out_owned) {
		return;
	}
	out_owned = false;
	out_next = 3u;
	rm_link_sent(&link, now, ok);
}

static void ch_closed(int64_t now)
{
	(void)radiant_ant_channel_unassign(RM_CH);
	ch_open = false;
	ch_closing = false;
	counts.closes++;
	counts.open = false;
	if (out_owned) {
		out_owned = false; /* the unassign hands every block back */
		out_next = 3u;
		rm_link_sent(&link, now, false); /* whatever was out is lost */
	}
}

static void rm_thread_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	for (;;) {
		struct ev e;
		bool leaving;
		bool want;
		int64_t now;
		int rc = k_msgq_get(&evq, &e, K_MSEC(20));

		if (rc != 0) {
			e.type = EV_TICK;
		}
		now = k_uptime_get();
		app_restart_alive(now, false); /* no channel between presses */
		(void)rm_lock();
		if (atomic_set(&lost_close, 0) != 0) {
			(void)atomic_set(&lost_end, 0);
			if (ch_open) {
				ch_closed(now);
			}
		}
		leaving = link.state == RM_LEAVING;
		switch (atomic_set(&lost_end, 0)) {
		case 1:
			out_ended(now, true);
			break;
		case 2:
			out_ended(now, false);
			break;
		default:
			break;
		}
		switch (e.type) {
		case EV_INPUT:
			linger_until = now + CONFIG_REMOTE_LINGER_MS;
			rc = rm_link_input(&link, now, e.a, e.b != 0u);
			if (rc != 0 && rc != -EAGAIN) {
				LOG_WRN("input %u: %d", e.a, rc);
			}
			break;
		case EV_RX:
			heard(now, e.data, 8u);
			break;
		case EV_BURST:
			/* A tagged page and its tag packet (14.3). */
			if (e.a == 0u) {
				in_n = 0u;
			}
			if (in_n < 2u) {
				memcpy(&in_burst[in_n * 8u], e.data, 8u);
				in_n++;
			}
			if (e.b != 0u) {
				if (in_n == 2u) {
					heard(now, in_burst, 16u);
				}
				in_n = 0u;
			}
			break;
		case EV_SENT:
		case EV_FAILED:
			out_ended(now, e.type == EV_SENT);
			break;
		case EV_NEXT_BLOCK:
			burst_feed();
			break;
		case EV_CLOSED:
			ch_closed(now);
			break;
		case EV_LOST:
			master = 0u;
			break;
		case EV_REOPEN:
			if (ch_open && !ch_closing) {
				channel_close();
			}
			break;
		default:
			break;
		}
		rm_link_tick(&link, now);
		if (leaving && link.state != RM_LEAVING) {
			has_left();
		}
		leave_dropped();
		want = rm_link_busy(&link) || now < linger_until;
		rm_unlock();

		if (want && !ch_open) {
			rc = channel_open();
			if (rc != 0) {
				LOG_ERR("channel open refused (0x%02x)", rc);
				k_sleep(K_MSEC(500));
			}
		} else if (!want && ch_open && !ch_closing) {
			channel_close();
		}
	}
}

K_THREAD_DEFINE(rm_thread, 4096, rm_thread_fn, NULL, NULL, NULL, K_PRIO_PREEMPT(2), 0,
		SYS_FOREVER_MS);

int main(void)
{
	const struct rm_io io = {
		.send_frame = io_send_frame,
		.send_burst = io_send_burst,
		.persist = io_persist,
	};
	const struct rm_pairing *restored = NULL;
	int rc;

	/* Under the lock: after repeated crashes the start waits, and no `rm`
	 * command but `rm status` and `rm uf2` reaches a link not set up. */
	(void)rm_lock();
	(void)app_restart_begin();
	app_restart_wait();
	rm_unlock();

#if defined(CONFIG_REMOTE_SETTINGS)
	rc = settings_subsys_init();
	if (rc == 0) {
		rc = settings_load_subtree("rm");
	}
	if (rc != 0) {
		LOG_WRN("settings: load %d, starting unpaired", rc);
	}
	restored = stored_have ? &stored : NULL;
#endif
	(void)rm_lock();
	rm_link_init(&link, &io, controls, ARRAY_SIZE(controls), RM_REVISION, identity(),
		     restored);
	link.keepalive_ms = CONFIG_REMOTE_KEEPALIVE_MS;
	link.side = CONFIG_REMOTE_SIDE;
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
	if (link.state == RM_READY) {
		LOG_INF("remote: paired with 0x%02x #%u, slot %u", link.p.device_type,
			link.p.devnum, link.p.slot);
	} else {
		LOG_INF("remote: not paired (`rm pair <device type>` during a window)");
	}
	return 0;
}
