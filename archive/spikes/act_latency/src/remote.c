/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Provenance: clean-room. See act.h.
 *
 * Remote: a RadiANT slave of the component's master. A rising press line is
 * a button press: the command goes out in the reverse slot as one acked
 * packet or a 2/3-packet burst, retried until acknowledged or 1 s old. In
 * the cold link the channel is closed between presses, so each press pays
 * the search first.
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/random/random.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/byteorder.h>
#include <radiant/radiant_ant.h>
#include <radiant/radiant_profile_standby.h>
#include <radiant/radiant_wire.h>

#include "act.h"

#define EV_PRESS  BIT(0)
#define EV_SYNC   BIT(1)
#define EV_DONE   BIT(2)
#define EV_FAIL   BIT(3)
#define EV_NEXT   BIT(4)
#define EV_CLOSED BIT(5)

/* How long a press is kept alive. A product reads the interval from the gear
 * changer's declaration 17; here it is the recommended 4 Hz standby beacon. */
#define STANDBY_BEACON_MS 250u
#define MAX_AGE_US (1000u * radiant_profile_standby_press_ms( \
			    radiant_profile_standby_beacon_byte(STANDBY_BEACON_MS)))

static K_EVENT_DEFINE(ev);
static uint16_t period = 4084u;
static enum act_link link = LINK_ACK;
static atomic_t ctr;
static atomic_t synced;
static atomic_t is_open;
static uint64_t t_edge;
static bool r1_mode;
static bool busy_mode; /* keep the RadiANT slave open during BLE arms */
static uint8_t last_rep;
static atomic_t n_rep;

static void pulse_end(struct k_timer *t)
{
	ARG_UNUSED(t);
	line_set(0);
}
static K_TIMER_DEFINE(pulse_timer, pulse_end, NULL);

/* R1: a new report counter reached us: pulse the line for 1 ms. */
void remote_report_seen(uint8_t rep)
{
	if (!r1_mode || rep == last_rep) {
		return;
	}
	last_rep = rep;
	line_set(1);
	atomic_inc(&n_rep);
	k_timer_start(&pulse_timer, K_MSEC(1), K_NO_WAIT);
}

/* Remote-side counters. */
static uint32_t r_press, r_ok, r_gaveup, r_attempts, r_nosync;
static uint64_t r_sync_sum_us;
static uint32_t r_sync_max_us, r_sync_n;
static uint32_t r_att_hist[4];
static int r_last_rc, r_last_blk;
static uint32_t r_rc_err;
/* RI stage timing, us after the press edge (host-callback time, not radio time). */
static uint64_t t_open_done, t_rx1, t_done;
static uint64_t ri_sum[3];
static uint32_t ri_max[3], ri_n, ri_second;

static void edge_cb(void);

/* Self-pressing lever (several-pairs run): presses at a random gap. */
static uint32_t auto_min_ms, auto_max_ms;
static void auto_fn(struct k_timer *t);
static K_TIMER_DEFINE(auto_timer, auto_fn, NULL);

/* The gap is drawn in the timer's ISR, where sys_rand32_get() may not be
 * called: on the nRF52832 it is the RNG driver's thread API, which waits on a
 * semaphore, and the lever went silent at its first random gap. A xorshift
 * seeded once from thread context (cmd_auto) is plenty for press timing. */
static uint32_t auto_rng = 0x9E3779B9u;

static uint32_t auto_rand(void)
{
	uint32_t x = auto_rng;

	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	auto_rng = x;
	return x;
}

static void auto_next(void)
{
	uint32_t span = auto_max_ms - auto_min_ms;

	if (auto_max_ms != 0u) {
		k_timer_start(&auto_timer,
			      K_MSEC(auto_min_ms + (span ? auto_rand() % span : 0u)), K_NO_WAIT);
	}
}

static void auto_fn(struct k_timer *t)
{
	ARG_UNUSED(t);
	edge_cb();
	auto_next();
}

/* The lever's contact: the first edge counts at once, and the line has to be
 * still high. Without it the bench wire gave up to 65 edges for 50 presses. */
#define DEBOUNCE_US 50000u

static void line_edge_cb(void)
{
	if (line_get() > 0 && act_now_us() - t_edge >= DEBOUNCE_US) {
		edge_cb();
	}
}

static void edge_cb(void)
{
	t_edge = act_now_us();
	atomic_inc(&ctr);
	k_event_post(&ev, EV_PRESS);
}

/* Member mode (a front derailleur tracking its primary's channel): a
 * forwarded shift arrives as the master's acknowledged data, tagged for
 * member_id. */
static uint16_t member_id;
static uint32_t m_exec, m_bad, m_dup;
static uint16_t m_last = 0xFFFFu;
static uint32_t m_lost, m_to_fast, m_to_slow;

/* `act member <id> follow`: every slot of the primary while shifts are seen,
 * the observer period once the primary is lost. It asks nothing of the primary:
 * a loss may be its standby or a fade, and 8190 counts is right for both. */
static bool m_follow;
static int m_gear = -1;
static uint16_t m_want;
static void member_retune(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(member_work, member_retune);

static void member_period(uint16_t want)
{
	if (m_follow && period != want) {
		m_want = want;
		/* The acknowledgement of the shift just heard goes out first. */
		(void)k_work_schedule(&member_work, K_MSEC(5));
	}
}

static void member_rx(const uint8_t *p)
{
	uint8_t m[6];

	m[0] = ACT_DEV_TYPE;
	sys_put_le16(member_id, &m[1]);
	memcpy(&m[3], p, 3u);
	if (act_tag_check(m, sizeof(m), &p[3], 5u) != 0) {
		m_bad++;
	} else if (sys_get_le16(&p[1]) == m_last) {
		m_dup++;
	} else {
		m_last = sys_get_le16(&p[1]);
		m_exec++;
		member_period(RADIANT_PROFILE_STANDBY_FAST_PERIOD);
	}
}

void radiant_ant_on_message(const struct radiant_ant_msg *msg)
{
	if (msg == NULL || msg->data == NULL || msg->len < 1u) {
		return;
	}
	if (msg->id == RADIANT_WIRE_MESG_RESPONSE_EVENT_ID &&
	    msg->len >= RADIANT_WIRE_MESG_RESPONSE_EVENT_SIZE &&
	    msg->data[1] == RADIANT_WIRE_MESG_EVENT_ID) {
		if (msg->data[0] != ACT_CH) {
			return;
		}
		switch (msg->data[2]) {
		case RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED:
			t_done = act_now_us();
			k_event_post(&ev, EV_DONE);
			break;
		case RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED:
			k_event_post(&ev, EV_FAIL);
			break;
		case RADIANT_WIRE_EVENT_TRANSFER_NEXT_DATA_BLOCK:
			k_event_post(&ev, EV_NEXT);
			break;
		case RADIANT_WIRE_EVENT_CHANNEL_CLOSED:
			atomic_set(&synced, 0);
			atomic_set(&is_open, 0);
			k_event_post(&ev, EV_CLOSED);
			break;
		case 0x08: /* EVENT_RX_FAIL_GO_TO_SEARCH */
			atomic_set(&synced, 0);
			m_lost++;
			member_period(RADIANT_PROFILE_STANDBY_OBSERVER_PERIOD);
			break;
		default:
			break;
		}
		return;
	}
	if (msg->id == RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID && msg->len >= 9u &&
	    msg->data[0] == ACT_CH && member_id != 0u &&
	    (msg->data[1] & 0xFEu) == ACT_OP_FWD) {
		member_rx(&msg->data[1]);
		return;
	}
	if (msg->id == RADIANT_WIRE_MESG_BROADCAST_DATA_ID && msg->len >= 9u &&
	    msg->data[0] == ACT_CH) {
		if (!atomic_set(&synced, 1)) {
			t_rx1 = act_now_us();
			k_event_post(&ev, EV_SYNC);
		}
		if (msg->data[1] == 0x10u) {
			remote_report_seen(msg->data[3]);
			if (m_gear >= 0 && m_gear != msg->data[4]) {
				member_period(RADIANT_PROFILE_STANDBY_FAST_PERIOD);
			}
			m_gear = msg->data[4];
		}
	}
}

/* `act offset`: track a master that sends the fast-beacon timing offset
 * (CONFIG_RADIANT_FAST_SLOT_OFFSET). Kept across reopens. */
static bool act_offset;

static int open_channel(void)
{
	int rc = radiant_ant_channel_assign(ACT_CH, RADIANT_WIRE_CHANNEL_TYPE_SLAVE, ACT_NET, 0u);

	if (rc == 0) {
		rc = radiant_ant_channel_id_set(ACT_CH, act_dev_num, ACT_DEV_TYPE, 0u);
	}
#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
	if (rc == 0) {
		rc = radiant_ant_fast_offset_set(ACT_CH, act_offset);
	}
#endif
	if (rc == 0) {
		rc = radiant_ant_channel_period_set(ACT_CH, period);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_radio_freq_set(ACT_CH, act_freq);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_search_timeout_set(ACT_CH, 255u);
	}
	if (rc == 0) {
		atomic_set(&synced, 0);
		k_event_clear(&ev, EV_SYNC | EV_CLOSED);
		rc = radiant_ant_channel_open(ACT_CH);
	}
	if (rc == 0) {
		atomic_set(&is_open, 1);
	}
	return rc;
}

static void close_channel(void)
{
	if (atomic_get(&is_open)) {
		k_event_clear(&ev, EV_CLOSED);
		if (radiant_ant_channel_close(ACT_CH) == 0) {
			(void)k_event_wait(&ev, EV_CLOSED, false, K_MSEC(2000));
		}
	}
	(void)radiant_ant_channel_unassign(ACT_CH);
	atomic_set(&is_open, 0);
	atomic_set(&synced, 0);
}

static void member_retune(struct k_work *w)
{
	ARG_UNUSED(w);
	if (period == m_want) {
		return;
	}
	close_channel();
	period = m_want;
	if (period == RADIANT_PROFILE_STANDBY_FAST_PERIOD) {
		m_to_fast++;
	} else {
		m_to_slow++;
	}
	(void)open_channel();
}

static uint8_t blk[3][8];

static int send_once(uint32_t c)
{
	uint8_t m[3 + 16];
	int rc;

	k_event_clear(&ev, EV_DONE | EV_FAIL | EV_NEXT);
	m[0] = ACT_DEV_TYPE;
	sys_put_le16(act_dev_num, &m[1]);
	if (link == LINK_ACK || link == LINK_COLD || link == LINK_RI) {
		uint8_t p[8] = { (act_dir_of(c) > 0) ? ACT_OP_ACK : ACT_OP_ACK_E };

		sys_put_le16((uint16_t)c, &p[1]);
		memcpy(&m[3], p, 3u);
		if (act_tag(m, 6u, &p[3], 5u) != 0) {
			return -EIO;
		}
		for (int tries = 0; tries < 50; tries++) {
			rc = radiant_ant_acknowledge_message_tx(ACT_CH, 8u, p);
			if (rc != RADIANT_WIRE_TRANSFER_IN_PROGRESS) {
				if (rc != 0) {
					r_last_rc = rc;
					r_last_blk = 0;
					r_rc_err++;
				}
				return rc;
			}
			k_sleep(K_MSEC(2));
		}
		return rc;
	}
	/* Bursts: body of 8 or 16 bytes, then an 8-byte tag. */
	{
		size_t nblk = (link == LINK_BURST2) ? 2u : 3u;
		size_t body = (nblk - 1u) * 8u;

		memset(blk, 0, sizeof(blk));
		blk[0][0] = (nblk == 2u) ? ACT_OP_BURST2 : ACT_OP_BURST3;
		sys_put_le32(c, &blk[0][1]);
		memcpy(&m[3], blk, body);
		if (act_tag(m, 3u + body, blk[nblk - 1u], 8u) != 0) {
			return -EIO;
		}
		for (size_t i = 0; i < nblk; i++) {
			uint8_t seg = (i == 0u) ? RADIANT_ANT_BURST_SEGMENT_START : 0u;

			if (i == nblk - 1u) {
				seg |= RADIANT_ANT_BURST_SEGMENT_END;
			}
			for (int tries = 0; tries < 100; tries++) {
				rc = radiant_ant_burst_tx(ACT_CH, 8u, blk[i], seg);
				if (rc != RADIANT_WIRE_TRANSFER_IN_PROGRESS) {
					break;
				}
				if (k_event_wait(&ev, EV_NEXT | EV_FAIL, false, K_MSEC(20)) & EV_FAIL) {
					return -EAGAIN;
				}
				k_event_clear(&ev, EV_NEXT);
			}
			if (rc != 0) {
				r_last_rc = rc;
				r_last_blk = (int)i;
				r_rc_err++;
				return (i == 0u) ? rc : -EAGAIN;
			}
		}
	}
	return 0;
}

static uint64_t bw_t0;

void remote_bw_done(int rc)
{
	if (rc == 0) {
		r_ok++;
		stats_add((uint32_t)(act_now_us() - bw_t0));
	} else {
		r_gaveup++;
		r_last_rc = rc;
	}
}

static void worker(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	for (;;) {
		uint32_t cur, attempts = 0u;
		uint64_t t0;
		bool ok = false;

		(void)k_event_wait(&ev, EV_PRESS, false, K_FOREVER);
		k_event_clear(&ev, EV_PRESS);
		cur = (uint32_t)atomic_get(&ctr);
		t0 = t_edge;
		r_press++;

		if (link == LINK_BW) {
#if defined(CONFIG_ACT_BLE)
			/* remote_bw_done() counts the answer. */
			bw_t0 = t0;
			if (ble_remote_send(cur) != 0) {
				r_gaveup++;
			}
#endif
			continue;
		}
		if (link == LINK_B1 || link == LINK_B3) {
#if defined(CONFIG_ACT_BLE)
			if (ble_remote_send(cur) == 0) {
				r_ok++;
			} else {
				r_gaveup++;
			}
#endif
			continue;
		}
		if ((link == LINK_COLD || link == LINK_RI) && !atomic_get(&is_open)) {
			t_rx1 = 0u;
			t_done = 0u;
			(void)open_channel();
			t_open_done = act_now_us();
		}
		/* RI queues the command at once: RadiANT holds it pending and sends
		 * it in the reply slot of the first master frame the search hears. */
		if (link != LINK_RI && !atomic_get(&synced)) {
			if ((k_event_wait(&ev, EV_SYNC, false, K_MSEC(3000)) & EV_SYNC) == 0u &&
			    !atomic_get(&synced)) {
				r_nosync++;
				if (link == LINK_COLD) {
					close_channel();
				}
				continue;
			}
			uint32_t s = (uint32_t)(act_now_us() - t0);

			r_sync_sum_us += s;
			r_sync_n++;
			if (s > r_sync_max_us) {
				r_sync_max_us = s;
			}
		}
		while (act_now_us() - t0 < MAX_AGE_US) {
			uint32_t got;
			int rc = send_once(cur);

			attempts++;
			if (rc != 0 && rc != -EAGAIN) {
				k_sleep(K_MSEC(5));
				continue;
			}
			got = k_event_wait(&ev, EV_DONE | EV_FAIL, false, K_MSEC(1000));
			if (got & EV_DONE) {
				ok = true;
				break;
			}
		}
		r_attempts += attempts;
		r_att_hist[MIN(attempts, 4u) - 1u]++;
		if (ok) {
			r_ok++;
			if (t_done > t0) {
				stats_add((uint32_t)(t_done - t0));   /* press to the ACK, lever time */
			}
		} else {
			r_gaveup++;
			stats_lost();
		}
		if (ok && link == LINK_RI && t_rx1 != 0u && t_done != 0u) {
			uint32_t v[3] = {(uint32_t)(t_open_done - t0), (uint32_t)(t_rx1 - t0),
					 (uint32_t)(t_done - t0)};

			for (int i = 0; i < 3; i++) {
				ri_sum[i] += v[i];
				ri_max[i] = MAX(ri_max[i], v[i]);
			}
			ri_n++;
			/* Sent from a later frame than the first one heard? */
			if (v[2] - v[1] > (uint32_t)period * 1000000u / 32768u / 2u) {
				ri_second++;
			}
		}
		if (link == LINK_COLD || link == LINK_RI) {
			close_channel();
		}
	}
}

K_THREAD_DEFINE(act_remote, 2048, worker, NULL, NULL, NULL,
		RADIANT_ANT_HOST_THREAD_PRIORITY, 0, 0);

int role_init(void)
{
	int rc = line_init(false);

	if (rc == 0) {
		rc = line_irq(true, line_edge_cb);
	}
	if (rc == 0) {
		rc = open_channel();
	}
	return rc;
}

/* ── Shell ─────────────────────────────────────────────────────────────── */

static int cmd_period(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		uint32_t p = strtoul(argv[1], NULL, 0);
		int rc = 0;

		if (p < 273u || p > 65535u) {
			shell_error(sh, "period 273..65535");
			return -EINVAL;
		}
		close_channel();
		period = (uint16_t)p;
		if (link != LINK_COLD && link != LINK_RI) {
			rc = open_channel();
		}
		shell_print(sh, "period %u reopen rc %d", period, rc);
		return rc;
	}
	shell_print(sh, "period %u", period);
	return 0;
}

static int cmd_link(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		int l = act_link_parse(argv[1]);

		if (l < 0) {
			shell_error(sh, "unknown link");
			return -EINVAL;
		}
#if defined(CONFIG_ACT_BLE)
		/* `act link ri keep`: the BLE link stays up beside ri. */
		if (argc < 3 || strcmp(argv[2], "keep") != 0) {
			ble_remote_stop();
		}
#endif
		close_channel();
		link = (enum act_link)l;
		if (l == LINK_B1 || l == LINK_B3 || l == LINK_BW) {
#if defined(CONFIG_ACT_BLE)
			int rc = ble_remote_start(link);

			if (rc != 0) {
				shell_error(sh, "ble start %d", rc);
				return rc;
			}
#else
			shell_error(sh, "built without BLE");
			return -ENOTSUP;
#endif
			if (busy_mode) {
				(void)open_channel();
			}
		} else if (l != LINK_COLD && l != LINK_RI) {
			(void)open_channel();
		}
	}
	shell_print(sh, "link %s", act_link_names[link]);
	return 0;
}

static int cmd_busy(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		busy_mode = strcmp(argv[1], "on") == 0;
		if ((link == LINK_B1 || link == LINK_B3)) {
			if (busy_mode) {
				(void)open_channel();
			} else {
				close_channel();
			}
		}
	}
	shell_print(sh, "busy %s open=%ld synced=%ld", busy_mode ? "on" : "off",
		    atomic_get(&is_open), atomic_get(&synced));
	return 0;
}

static int cmd_r1(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		bool on = strcmp(argv[1], "on") == 0;

		if (on) {
			(void)line_irq(false, NULL);
			last_rep = 0u;
			(void)line_init(true);     /* drives low */
			r1_mode = true;
		} else {
			r1_mode = false;
			(void)line_init(false);    /* input first, then the edge IRQ */
			(void)line_irq(true, line_edge_cb);
		}
	}
	shell_print(sh, "r1 %s reports=%ld", r1_mode ? "on" : "off", atomic_get(&n_rep));
	return 0;
}

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argv);
	shell_print(sh, "STATUS remote period=%u link=%s open=%ld synced=%ld presses=%u ok=%u "
		    "gaveup=%u nosync=%u attempts=%u hist=%u/%u/%u/%u sync_mean=%u sync_max=%u "
		    "(us) line=%d rc_err=%u last_rc=0x%02x blk=%d",
		    period, act_link_names[link], atomic_get(&is_open), atomic_get(&synced),
		    r_press, r_ok, r_gaveup, r_nosync, r_attempts, r_att_hist[0], r_att_hist[1],
		    r_att_hist[2], r_att_hist[3],
		    r_sync_n ? (uint32_t)(r_sync_sum_us / r_sync_n) : 0u, r_sync_max_us,
		    line_get(), r_rc_err, r_last_rc, r_last_blk);
	if (member_id != 0u) {
		shell_print(sh, "MEMBER id=%u exec=%u dup=%u bad=%u lost=%u to_fast=%u to_slow=%u",
			    member_id, m_exec, m_dup, m_bad, m_lost, m_to_fast, m_to_slow);
	}
	if (ri_n != 0u) {
		shell_print(sh, "RI n=%u open=%u/%u rx1=%u/%u done=%u/%u second=%u (mean/max us)",
			    ri_n, (uint32_t)(ri_sum[0] / ri_n), ri_max[0],
			    (uint32_t)(ri_sum[1] / ri_n), ri_max[1],
			    (uint32_t)(ri_sum[2] / ri_n), ri_max[2], ri_second);
	}
	pwr_print(sh, argc > 1);
#if defined(CONFIG_ACT_BLE)
	ble_status(sh);
#endif
	if (argc > 1) {
		stats_reset();
		ri_n = ri_second = 0u;
		memset(ri_sum, 0, sizeof(ri_sum));
		memset(ri_max, 0, sizeof(ri_max));
		r_press = r_ok = r_gaveup = r_nosync = r_attempts = 0u;
		r_sync_sum_us = 0u;
		r_sync_max_us = r_sync_n = 0u;
		r_rc_err = 0u;
		memset(r_att_hist, 0, sizeof(r_att_hist));
	}
	return 0;
}

static int cmd_devnum(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		bool was_open = atomic_get(&is_open) != 0;

		close_channel();
		act_dev_num = (uint16_t)strtoul(argv[1], NULL, 0);
		if (was_open) {
			(void)open_channel();
		}
	}
	shell_print(sh, "devnum %u", act_dev_num);
	return 0;
}

static int cmd_freq(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		bool was_open = atomic_get(&is_open) != 0;

		close_channel();
		act_freq = (uint8_t)strtoul(argv[1], NULL, 0);
		if (was_open) {
			(void)open_channel();
		}
	}
	shell_print(sh, "freq %u", act_freq);
	return 0;
}

static int cmd_member(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		member_id = (uint16_t)strtoul(argv[1], NULL, 0);
		m_follow = argc > 2 && strcmp(argv[2], "follow") == 0;
		m_exec = m_bad = m_dup = 0u;
		m_lost = m_to_fast = m_to_slow = 0u;
	}
	shell_print(sh, "member %u%s", member_id, m_follow ? " follow" : "");
	return 0;
}

static int cmd_auto(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		k_timer_stop(&auto_timer);
		auto_min_ms = strtoul(argv[1], NULL, 0);
		auto_max_ms = (argc > 2) ? strtoul(argv[2], NULL, 0) : auto_min_ms;
		if (auto_max_ms < auto_min_ms) {
			auto_max_ms = auto_min_ms;
		}
		auto_rng = sys_rand32_get() | 1u;   /* thread context: may block */
		auto_next();
	}
	shell_print(sh, "auto %u..%u ms", auto_min_ms, auto_max_ms);
	return 0;
}

static int cmd_stats(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argv);
	stats_print(sh);
	if (argc > 1) {
		stats_reset();
	}
	return 0;
}

static int cmd_dump(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	stats_dump(sh);
	return 0;
}

#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
static int cmd_offset(const struct shell *sh, size_t argc, char **argv)
{
	int rc = 0;

	if (argc > 1) {
		act_offset = strcmp(argv[1], "on") == 0;
		rc = radiant_ant_fast_offset_set(ACT_CH, act_offset);
	}
	shell_print(sh, "offset %s (rc %d)", act_offset ? "on" : "off", rc);
	return rc;
}
SHELL_SUBCMD_ADD((act), offset, NULL, "[on|off]: the master sends the fast-beacon timing offset",
		 cmd_offset, 1, 1);
#endif
SHELL_SUBCMD_ADD((act), period, NULL, "[counts]: channel period (reopens)", cmd_period, 1, 1);
SHELL_SUBCMD_ADD((act), devnum, NULL, "[n]: device number of the master", cmd_devnum, 1, 1);
SHELL_SUBCMD_ADD((act), freq, NULL, "[rf]: RF channel", cmd_freq, 1, 1);
SHELL_SUBCMD_ADD((act), member, NULL, "[id [follow]]: take forwarded shifts tagged for id (0 = off)",
		 cmd_member, 1, 2);
SHELL_SUBCMD_ADD((act), auto, NULL, "[min_ms [max_ms]]: press by itself (0 = off)", cmd_auto,
		 1, 2);
SHELL_SUBCMD_ADD((act), stats, NULL, "[reset]: press-to-ACK on the lever's clock", cmd_stats,
		 1, 1);
SHELL_SUBCMD_ADD((act), dump, NULL, "every sample, us", cmd_dump, 1, 0);
SHELL_SUBCMD_ADD((act), link, NULL, "[name [keep]]: ack|burst2|burst3|cold|b1|b3|ri|bw",
		 cmd_link, 1, 2);
SHELL_SUBCMD_ADD((act), status, NULL, "[reset]: remote counters", cmd_status, 1, 1);
SHELL_SUBCMD_ADD((act), busy, NULL, "[on|off]: RadiANT slave open during BLE arms", cmd_busy, 1, 1);
SHELL_SUBCMD_ADD((act), r1, NULL, "[on|off]: report direction (line becomes an output)", cmd_r1,
		 1, 1);
