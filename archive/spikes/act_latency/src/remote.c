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
#include <zephyr/shell/shell.h>
#include <zephyr/sys/byteorder.h>
#include <radiant/radiant_ant.h>
#include <radiant/radiant_wire.h>

#include "act.h"

#define EV_PRESS  BIT(0)
#define EV_SYNC   BIT(1)
#define EV_DONE   BIT(2)
#define EV_FAIL   BIT(3)
#define EV_NEXT   BIT(4)
#define EV_CLOSED BIT(5)

#define MAX_AGE_US 1000000u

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

static void edge_cb(void)
{
	t_edge = act_now_us();
	atomic_inc(&ctr);
	k_event_post(&ev, EV_PRESS);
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
			break;
		default:
			break;
		}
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
		}
	}
}

static int open_channel(void)
{
	int rc = radiant_ant_channel_assign(ACT_CH, RADIANT_WIRE_CHANNEL_TYPE_SLAVE, ACT_NET, 0u);

	if (rc == 0) {
		rc = radiant_ant_channel_id_set(ACT_CH, ACT_DEV_NUM, ACT_DEV_TYPE, 0u);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_period_set(ACT_CH, period);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_radio_freq_set(ACT_CH, ACT_FREQ);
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

static uint8_t blk[3][8];

static int send_once(uint32_t c)
{
	uint8_t m[3 + 16];
	int rc;

	k_event_clear(&ev, EV_DONE | EV_FAIL | EV_NEXT);
	m[0] = ACT_DEV_TYPE;
	sys_put_le16(ACT_DEV_NUM, &m[1]);
	if (link == LINK_ACK || link == LINK_COLD || link == LINK_RI) {
		uint8_t p[8] = { ACT_OP_ACK };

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
		} else {
			r_gaveup++;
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
		rc = line_irq(true, edge_cb);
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
		ble_remote_stop();
#endif
		close_channel();
		link = (enum act_link)l;
		if (l == LINK_B1 || l == LINK_B3) {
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
			(void)line_irq(true, edge_cb);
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
	if (ri_n != 0u) {
		shell_print(sh, "RI n=%u open=%u/%u rx1=%u/%u done=%u/%u second=%u (mean/max us)",
			    ri_n, (uint32_t)(ri_sum[0] / ri_n), ri_max[0],
			    (uint32_t)(ri_sum[1] / ri_n), ri_max[1],
			    (uint32_t)(ri_sum[2] / ri_n), ri_max[2], ri_second);
	}
#if defined(CONFIG_ACT_BLE)
	ble_status(sh);
#endif
	if (argc > 1) {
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

SHELL_SUBCMD_ADD((act), period, NULL, "[counts]: channel period (reopens)", cmd_period, 1, 1);
SHELL_SUBCMD_ADD((act), link, NULL, "[name]: ack|burst2|burst3|cold|b1|b3", cmd_link, 1, 1);
SHELL_SUBCMD_ADD((act), status, NULL, "[reset]: remote counters", cmd_status, 1, 1);
SHELL_SUBCMD_ADD((act), busy, NULL, "[on|off]: RadiANT slave open during BLE arms", cmd_busy, 1, 1);
SHELL_SUBCMD_ADD((act), r1, NULL, "[on|off]: report direction (line becomes an output)", cmd_r1,
		 1, 1);
