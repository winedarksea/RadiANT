/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Provenance: clean-room. See act.h.
 *
 * Component: a bidirectional RadiANT master (device type 0x74). It raises the
 * press line at a random time, holds it until a command from the remote
 * arrives and passes its tag, and records the press-to-execute time on its
 * own clock. A press with no command within the timeout is lost.
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/random/random.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/byteorder.h>
#include <radiant/radiant_ant.h>
#include <radiant/radiant_wire.h>

#include "act.h"

static struct k_spinlock lock;
static uint16_t period = 4084u;
static uint32_t remaining;
static uint32_t gap_min_ms = 150u, gap_max_ms = 450u;
static uint32_t timeout_ms = 2000u;
static bool outstanding;
static uint64_t t_press;
static uint32_t last_ctr = UINT32_MAX;
static enum act_link link = LINK_ACK;
static uint8_t seq;
static bool r1_mode;
static uint8_t rep_ctr;
static atomic_t n_tx, n_rx_data, n_closed;
/* Beacons (EVENT_TX) between the press edge and the execute: which frame the remote used. */
static long tx_at_press;
static uint32_t slot_hist[8];
static K_SEM_DEFINE(closed_sem, 0, 1);

static void press_fn(struct k_timer *t);
static void report_fn(struct k_work *w);
static K_WORK_DEFINE(report_work, report_fn);
static void timeout_fn(struct k_timer *t);
static K_TIMER_DEFINE(press_timer, press_fn, NULL);
static K_TIMER_DEFINE(timeout_timer, timeout_fn, NULL);

/* Called with the lock held. */
static void schedule_next_locked(void)
{
	uint32_t span_us, gap_us;

	if (remaining == 0u) {
		return;
	}
	span_us = (gap_max_ms - gap_min_ms) * 1000u;
	gap_us = gap_min_ms * 1000u + ((span_us != 0u) ? sys_rand32_get() % span_us : 0u);
	k_timer_start(&press_timer, K_USEC(gap_us), K_NO_WAIT);
}

static void press_fn(struct k_timer *t)
{
	ARG_UNUSED(t);
	k_spinlock_key_t k = k_spin_lock(&lock);

	if (remaining != 0u && !outstanding && r1_mode) {
		outstanding = true;
		t_press = act_now_us();
		rep_ctr++;
		k_work_submit(&report_work);
		k_timer_start(&timeout_timer, K_MSEC(timeout_ms), K_NO_WAIT);
	} else if (remaining != 0u && !outstanding) {
		outstanding = true;
		t_press = act_now_us();
		tx_at_press = atomic_get(&n_tx);
		line_set(1);
		k_timer_start(&timeout_timer, K_MSEC(timeout_ms), K_NO_WAIT);
	}
	k_spin_unlock(&lock, k);
}

static void timeout_fn(struct k_timer *t)
{
	ARG_UNUSED(t);
	k_spinlock_key_t k = k_spin_lock(&lock);

	if (outstanding) {
		outstanding = false;
		if (!r1_mode) {
			line_set(0);
		}
		stats_lost();
		remaining--;
		schedule_next_locked();
	}
	k_spin_unlock(&lock, k);
}

void comp_execute(uint32_t ctr, uint8_t via)
{
	ARG_UNUSED(via);
	uint64_t now = act_now_us();
	k_spinlock_key_t k = k_spin_lock(&lock);

	if (ctr == last_ctr) {
		stats_note("dup");
	} else {
		last_ctr = ctr;
		if (outstanding) {
			outstanding = false;
			line_set(0);
			k_timer_stop(&timeout_timer);
			stats_add((uint32_t)(now - t_press));
			slot_hist[MIN((unsigned long)(atomic_get(&n_tx) - tx_at_press), 7u)]++;
			remaining--;
			schedule_next_locked();
		} else {
			stats_note("late");
		}
	}
	k_spin_unlock(&lock, k);
}

/* ── Radio ─────────────────────────────────────────────────────────────── */

static void send_page(void)
{
	uint8_t page[8] = { 0x10u, seq++, rep_ctr, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu };

	(void)radiant_ant_broadcast_message_tx(ACT_CH, sizeof(page), page);
}

/* R1: the report goes out at once, replacing the queued page, as a brake
 * edge would; on BLE as a write to the remote when B1 is connected. */
static void report_fn(struct k_work *w)
{
	ARG_UNUSED(w);
#if defined(CONFIG_ACT_BLE)
	if (link == LINK_B1) {
		(void)ble_comp_report(rep_ctr);
		return;
	}
#endif
	send_page();
}

/* R1: the remote pulses the line when the report reaches it. */
static void r1_edge(void)
{
	uint64_t now = act_now_us();
	k_spinlock_key_t k = k_spin_lock(&lock);

	if (outstanding) {
		outstanding = false;
		k_timer_stop(&timeout_timer);
		stats_add((uint32_t)(now - t_press));
		remaining--;
		schedule_next_locked();
	} else {
		stats_note("late");
	}
	k_spin_unlock(&lock, k);
}

static uint8_t burst_buf[32];

static void on_ack(const uint8_t *p)
{
	uint8_t m[6];
	uint32_t ctr;

	if (p[0] != ACT_OP_ACK) {
		return;
	}
	ctr = sys_get_le16(&p[1]);
	m[0] = ACT_DEV_TYPE;
	sys_put_le16(ACT_DEV_NUM, &m[1]);
	m[3] = p[0];
	sys_put_le16((uint16_t)ctr, &m[4]);
	if (act_tag_check(m, sizeof(m), &p[3], 5u) != 0) {
		stats_note("badtag");
		return;
	}
	comp_execute(ctr, 0);
}

static void on_burst(uint8_t chan_byte, const uint8_t *p)
{
	uint8_t s = (uint8_t)((chan_byte >> RADIANT_WIRE_BURST_HEADER_SEQ_SHIFT) & 0x03u);
	bool last = (chan_byte & RADIANT_WIRE_BURST_HEADER_LAST) != 0u;
	static uint8_t npk;
	uint8_t m[3 + 24];
	size_t body;

	if (s == 0u) {
		npk = 0u;
	}
	if (npk >= 3u) {
		return;
	}
	memcpy(&burst_buf[npk * 8u], p, 8u);
	npk++;
	if (!last) {
		return;
	}
	if ((burst_buf[0] == ACT_OP_BURST2 && npk == 2u) ||
	    (burst_buf[0] == ACT_OP_BURST3 && npk == 3u)) {
		body = (npk - 1u) * 8u;
		m[0] = ACT_DEV_TYPE;
		sys_put_le16(ACT_DEV_NUM, &m[1]);
		memcpy(&m[3], burst_buf, body);
		if (act_tag_check(m, 3u + body, &burst_buf[body], 8u) != 0) {
			stats_note("badtag");
		} else {
			comp_execute(sys_get_le32(&burst_buf[1]), 1);
		}
	}
	npk = 0u;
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
		if (msg->data[2] == RADIANT_WIRE_EVENT_TX) {
			atomic_inc(&n_tx);
			send_page();
		} else if (msg->data[2] == RADIANT_WIRE_EVENT_CHANNEL_CLOSED) {
			atomic_inc(&n_closed);
			k_sem_give(&closed_sem);
		}
		return;
	}
	if (msg->len < 9u || (msg->data[0] & 0x1Fu) != ACT_CH) {
		return;
	}
	if (msg->id == RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID ||
	    msg->id == RADIANT_WIRE_MESG_BROADCAST_DATA_ID) {
		atomic_inc(&n_rx_data);
		on_ack(&msg->data[1]);
	} else if (msg->id == RADIANT_WIRE_MESG_BURST_DATA_ID) {
		atomic_inc(&n_rx_data);
		on_burst(msg->data[0], &msg->data[1]);
	}
}

static int open_channel(void)
{
	int rc = radiant_ant_channel_assign(ACT_CH, RADIANT_WIRE_CHANNEL_TYPE_MASTER, ACT_NET, 0u);

	if (rc == 0) {
		rc = radiant_ant_channel_id_set(ACT_CH, ACT_DEV_NUM, ACT_DEV_TYPE, ACT_TX_TYPE);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_period_set(ACT_CH, period);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_radio_freq_set(ACT_CH, ACT_FREQ);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_open(ACT_CH);
	}
	return rc;
}

static int close_channel(void)
{
	k_sem_reset(&closed_sem);
	if (radiant_ant_channel_close(ACT_CH) == 0) {
		(void)k_sem_take(&closed_sem, K_MSEC(2000));
	}
	return radiant_ant_channel_unassign(ACT_CH);
}

int role_init(void)
{
	int rc = line_init(true);

	if (rc != 0) {
		return rc;
	}
	return open_channel();
}

/* ── Shell ─────────────────────────────────────────────────────────────── */

static int cmd_period(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		uint32_t p = strtoul(argv[1], NULL, 0);
		int rc;

		if (p < 273u || p > 65535u) {
			shell_error(sh, "period 273..65535");
			return -EINVAL;
		}
		(void)close_channel();
		period = (uint16_t)p;
		rc = open_channel();
		shell_print(sh, "period %u (%u.%02u Hz) reopen rc %d", period,
			    32768u / period, (3276800u / period) % 100u, rc);
		return rc;
	}
	shell_print(sh, "period %u", period);
	return 0;
}

static int cmd_run(const struct shell *sh, size_t argc, char **argv)
{
	k_spinlock_key_t k;

	k_timer_stop(&press_timer);
	k_timer_stop(&timeout_timer);
	stats_reset();
	k = k_spin_lock(&lock);
	remaining = (argc > 1) ? strtoul(argv[1], NULL, 0) : 100u;
	if (argc > 3) {
		gap_min_ms = strtoul(argv[2], NULL, 0);
		gap_max_ms = strtoul(argv[3], NULL, 0);
	}
	if (argc > 4) {
		timeout_ms = strtoul(argv[4], NULL, 0);
	}
	if (gap_max_ms < gap_min_ms) {
		gap_max_ms = gap_min_ms;
	}
	outstanding = false;
	last_ctr = UINT32_MAX;
	line_set(0);
	schedule_next_locked();
	k_spin_unlock(&lock, k);
	shell_print(sh, "RUN %u gap %u..%u ms timeout %u ms", remaining, gap_min_ms,
		    gap_max_ms, timeout_ms);
	return 0;
}

static int cmd_stop(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	k_spinlock_key_t k = k_spin_lock(&lock);

	remaining = 0u;
	outstanding = false;
	line_set(0);
	k_timer_stop(&press_timer);
	k_timer_stop(&timeout_timer);
	k_spin_unlock(&lock, k);
	shell_print(sh, "stopped");
	return 0;
}

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argv);
	shell_print(sh, "STATUS component r1=%d period=%u link=%s remaining=%u outstanding=%d "
		    "tx=%ld rx=%ld closed=%ld line=%d",
		    r1_mode, period, act_link_names[link], remaining, outstanding,
		    atomic_get(&n_tx), atomic_get(&n_rx_data), atomic_get(&n_closed), line_get());
	shell_print(sh, "SLOTS %u %u %u %u %u %u %u %u", slot_hist[0], slot_hist[1],
		    slot_hist[2], slot_hist[3], slot_hist[4], slot_hist[5], slot_hist[6],
		    slot_hist[7]);
	if (argc > 1) {
		memset(slot_hist, 0, sizeof(slot_hist));
	}
#if defined(CONFIG_ACT_BLE)
	ble_status(sh);
#endif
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

static int cmd_r1(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		bool on = strcmp(argv[1], "on") == 0;
		k_spinlock_key_t k = k_spin_lock(&lock);

		remaining = 0u;
		outstanding = false;
		k_timer_stop(&press_timer);
		k_timer_stop(&timeout_timer);
		k_spin_unlock(&lock, k);
		if (on) {
			/* input first: the remote drives the line in R1 */
			(void)line_init(false);
			(void)line_irq(true, r1_edge);
		} else {
			(void)line_irq(false, NULL);
			(void)line_init(true);
		}
		r1_mode = on;
	}
	shell_print(sh, "r1 %s", r1_mode ? "on" : "off");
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
		ble_comp_stop();
		if (l == LINK_B1 || l == LINK_B3) {
			int rc = ble_comp_start((enum act_link)l);

			if (rc != 0) {
				shell_error(sh, "ble start %d", rc);
				return rc;
			}
		}
#else
		if (l == LINK_B1 || l == LINK_B3) {
			shell_error(sh, "built without BLE");
			return -ENOTSUP;
		}
#endif
		link = (enum act_link)l;
	}
	shell_print(sh, "link %s", act_link_names[link]);
	return 0;
}

SHELL_SUBCMD_ADD((act), period, NULL, "[counts]: master period (reopens)", cmd_period, 1, 1);
SHELL_SUBCMD_ADD((act), r1, NULL, "[on|off]: report direction (line becomes an input)", cmd_r1,
		 1, 1);
SHELL_SUBCMD_ADD((act), run, NULL, "[n [gapmin gapmax [timeout]]] ms: start presses", cmd_run,
		 1, 4);
SHELL_SUBCMD_ADD((act), stop, NULL, "stop presses", cmd_stop, 1, 0);
SHELL_SUBCMD_ADD((act), status, NULL, "[reset]: state", cmd_status, 1, 1);
SHELL_SUBCMD_ADD((act), stats, NULL, "[reset]: latency statistics", cmd_stats, 1, 1);
SHELL_SUBCMD_ADD((act), dump, NULL, "every sample, us", cmd_dump, 1, 0);
SHELL_SUBCMD_ADD((act), link, NULL, "[name]: link under test (b1/b3 start BLE)", cmd_link, 1,
		 1);
