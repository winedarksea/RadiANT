/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Provenance: clean-room. See act.h.
 *
 * Component: a bidirectional RadiANT master (device type 0x74). It raises the
 * press line at a random time, holds it until a command from the remote
 * arrives and passes its tag, and records the press-to-execute time on its
 * own clock. A press with no command within the timeout is lost.
 *
 * Shifting figures (radiant-shifting.md section 8) add a gear changer model:
 *   - `act shift <chord_ms> <move_ms>`: a press acts when the chord window
 *     ends (0 = no chord entry, acts at once); a step moves the gear for
 *     move_ms; steps add to the target with one waiting step at most. The
 *     latency recorded is press edge to the action (the wait included); the
 *     time to a settled gear is kept apart (SETTLE).
 *   - `act standby <every> <idle_ms>`: after idle_ms with no command the
 *     master sends one slot in `every` (radiant_profile_standby); a command
 *     brings every slot back. The channel stays open and keeps its grid. (The
 *     Phase 0B `act sleep` closed and reopened the channel instead.)
 *   - `act fwd ri|track|master|ble|off [devnum]`: the primary forwards every action to a
 *     member (a front derailleur, another component image) over channel 1;
 *     the latency recorded is press edge to the member's acknowledgement.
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

#define ACT_CH_FWD 1u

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
static atomic_t n_tx, n_rx_data, n_closed, n_exec;
/* Beacons (EVENT_TX) between the press edge and the execute: which frame the remote used. */
static long tx_at_press;
static uint32_t slot_hist[8];
static K_SEM_DEFINE(closed_sem, 0, 1);

/* ── Gear changer model ────────────────────────────────────────────────── */

#define GEAR_MIN 1
#define GEAR_MAX 12
#define MAX_WAITING 1u
#define SETTLE_MAX 1000u

static bool shift_on;
static uint32_t chord_ms, move_ms;
static int gear = 6, target = 6;
static bool moving;
static uint64_t step_t[1u + MAX_WAITING];   /* press edge of the step in progress and waiting */
static int step_dir[1u + MAX_WAITING];
static uint32_t n_steps;
static uint32_t press_idx;      /* presses issued in this run */
static int64_t ctr_base;        /* remote counter of press 0, learnt at the first command */
static bool base_known;
static uint32_t sh_wrong, sh_limit, sh_busy, sh_extra, sh_moved;
static uint32_t settle[SETTLE_MAX], n_settle;
/* A command received and waiting for the chord window. */
static bool chord_pending;
static int chord_dir;
static uint32_t chord_ctr;

/* Standby beacon (under `lock`). */
static struct radiant_profile_standby sb;   /* zero = never goes to standby */
static bool press_asleep;
static uint32_t n_press_asleep, n_press_awake;
static uint32_t n_sb_enter, n_sb_wake, n_sb_err;

/* Forwarding to a member. */
/* FWD_MASTER: the member tracks this master's channel (it listens to it for
 * trim anyway) and the forwarded shift goes out as master acknowledged data
 * on channel 0; no second channel on the primary. */
enum fwd_mode { FWD_OFF = 0, FWD_RI, FWD_TRACK, FWD_MASTER, FWD_BLE };
static const char *const fwd_names[] = { "off", "ri", "track", "master", "ble" };
static atomic_t fwd_busy;
static enum fwd_mode fwd_mode;
static uint16_t fwd_dev = 30002u;
static uint8_t fwd_freq = ACT_FREQ;
static atomic_t fwd_open, fwd_synced;
static uint32_t fwd_ok, fwd_fail, fwd_retry;
static uint64_t fwd_sum_us;      /* action to member ACK */
static uint32_t fwd_max_us;

static void press_fn(struct k_timer *t);
static void report_fn(struct k_work *w);
static K_WORK_DEFINE(report_work, report_fn);
static void timeout_fn(struct k_timer *t);
static void chord_fn(struct k_timer *t);
static void move_fn(struct k_timer *t);
static K_TIMER_DEFINE(press_timer, press_fn, NULL);
static K_TIMER_DEFINE(timeout_timer, timeout_fn, NULL);
static K_TIMER_DEFINE(chord_timer, chord_fn, NULL);
static K_TIMER_DEFINE(move_timer, move_fn, NULL);
static void standby_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(standby_work, standby_fn);
static int open_channel(void);
static int close_channel(void);

/* The gap is drawn with the lock held and from the timers' ISRs, where
 * sys_rand32_get() may not be called: on the nRF52832 it is the RNG
 * driver's thread API, which waits on a semaphore (it hung remote.c's
 * lever, 13ba857b). A xorshift seeded once from thread context (cmd_run)
 * is plenty for press timing. */
static uint32_t gap_rng = 0x9E3779B9u;

static uint32_t gap_rand(void)
{
	uint32_t x = gap_rng;

	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	gap_rng = x;
	return x;
}

/* Called with the lock held. */
static void schedule_next_locked(void)
{
	uint32_t span_us, gap_us;

	if (remaining == 0u) {
		return;
	}
	span_us = (gap_max_ms - gap_min_ms) * 1000u;
	gap_us = gap_min_ms * 1000u + ((span_us != 0u) ? gap_rand() % span_us : 0u);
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
		press_asleep = sb.standby;
#if defined(CONFIG_ACT_BLE)
		press_asleep = press_asleep || ble_comp_slow();
#endif
		line_set(1);
		k_timer_start(&timeout_timer, K_MSEC(timeout_ms), K_NO_WAIT);
	}
	k_spin_unlock(&lock, k);
}

/* Called with the lock held: the press is finished (acted or lost). */
static void press_done_locked(void)
{
	outstanding = false;
	press_idx++;
	remaining--;
	schedule_next_locked();
}

static void timeout_fn(struct k_timer *t)
{
	ARG_UNUSED(t);
	k_spinlock_key_t k = k_spin_lock(&lock);

	if (outstanding) {
		if (!r1_mode) {
			line_set(0);
		}
		chord_pending = false;
		stats_lost();
		press_done_locked();
	}
	k_spin_unlock(&lock, k);
}

/* ── Gear model (lock held) ── */

static void settle_add_locked(uint64_t t_edge)
{
	if (n_settle < SETTLE_MAX) {
		settle[n_settle++] = (uint32_t)(act_now_us() - t_edge);
	}
}

static void move_start_locked(void)
{
	moving = true;
	k_timer_start(&move_timer, K_MSEC(move_ms), K_NO_WAIT);
}

static void move_fn(struct k_timer *t)
{
	ARG_UNUSED(t);
	k_spinlock_key_t k = k_spin_lock(&lock);

	if (moving && n_steps > 0u) {
		gear += step_dir[0];
		sh_moved++;
		settle_add_locked(step_t[0]);
		for (uint32_t i = 1u; i < n_steps; i++) {
			step_t[i - 1u] = step_t[i];
			step_dir[i - 1u] = step_dir[i];
		}
		n_steps--;
		moving = false;
		if (n_steps > 0u) {
			move_start_locked();
		}
	}
	k_spin_unlock(&lock, k);
}

/* A step on this gear changer for the press made at t_edge. */
static void gear_step_locked(int dir, uint64_t t_edge)
{
	if (move_ms == 0u) {
		return;
	}
	if (target + dir < GEAR_MIN || target + dir > GEAR_MAX) {
		sh_limit++;      /* blocked: at limit */
		return;
	}
	if (n_steps >= 1u + MAX_WAITING) {
		sh_busy++;       /* blocked: busy */
		return;
	}
	target += dir;
	step_t[n_steps] = t_edge;
	step_dir[n_steps] = dir;
	n_steps++;
	if (!moving) {
		move_start_locked();
	}
}

/* ── Forwarding ── */

#define EV_FWD_GO     BIT(0)
#define EV_FWD_DONE   BIT(1)
#define EV_FWD_FAIL   BIT(2)
#define EV_FWD_CLOSED BIT(3)
#define EV_FWD_SYNC   BIT(4)
static K_EVENT_DEFINE(fwd_ev);
static int fwd_dir_q;
static uint32_t fwd_ctr_q;
static uint64_t fwd_t_edge, fwd_t_act;

static int fwd_open_ch(void)
{
	int rc = radiant_ant_channel_assign(ACT_CH_FWD, RADIANT_WIRE_CHANNEL_TYPE_SLAVE, ACT_NET, 0u);

	if (rc == 0) {
		rc = radiant_ant_channel_id_set(ACT_CH_FWD, fwd_dev, ACT_DEV_TYPE, 0u);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_period_set(ACT_CH_FWD, 273u);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_radio_freq_set(ACT_CH_FWD, fwd_freq);
	}
	if (rc == 0) {
		rc = radiant_ant_channel_search_timeout_set(ACT_CH_FWD, 255u);
	}
	if (rc == 0) {
		atomic_set(&fwd_synced, 0);
		k_event_clear(&fwd_ev, EV_FWD_CLOSED | EV_FWD_SYNC);
		rc = radiant_ant_channel_open(ACT_CH_FWD);
	}
	if (rc == 0) {
		atomic_set(&fwd_open, 1);
	}
	return rc;
}

static void fwd_close_ch(void)
{
	if (atomic_get(&fwd_open)) {
		k_event_clear(&fwd_ev, EV_FWD_CLOSED);
		if (radiant_ant_channel_close(ACT_CH_FWD) == 0) {
			(void)k_event_wait(&fwd_ev, EV_FWD_CLOSED, false, K_MSEC(2000));
		}
	}
	(void)radiant_ant_channel_unassign(ACT_CH_FWD);
	atomic_set(&fwd_open, 0);
	atomic_set(&fwd_synced, 0);
}

#if defined(CONFIG_ACT_BLE)
void fwd_ble_done(int rc)
{
	k_event_post(&fwd_ev, rc == 0 ? EV_FWD_DONE : EV_FWD_FAIL);
}
#endif

static void fwd_worker(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	for (;;) {
		uint8_t m[6], p[8];
		bool ok = false;
		uint64_t t0;

		(void)k_event_wait(&fwd_ev, EV_FWD_GO, false, K_FOREVER);
		k_event_clear(&fwd_ev, EV_FWD_GO);
		t0 = fwd_t_act;
		if (fwd_mode < FWD_MASTER && !atomic_get(&fwd_open)) {
			(void)fwd_open_ch();
		}
		p[0] = (uint8_t)(ACT_OP_FWD | (fwd_dir_q > 0 ? 1u : 0u));
		sys_put_le16((uint16_t)fwd_ctr_q, &p[1]);
		m[0] = ACT_DEV_TYPE;
		sys_put_le16(fwd_dev, &m[1]);
		memcpy(&m[3], p, 3u);
		if (act_tag(m, sizeof(m), &p[3], 5u) != 0) {
			continue;
		}
		while (act_now_us() - t0 < 1000000u) {
			int rc;

			k_event_clear(&fwd_ev, EV_FWD_DONE | EV_FWD_FAIL);
			if (fwd_mode == FWD_MASTER) {
				atomic_set(&fwd_busy, 1);
				rc = radiant_ant_acknowledge_message_tx(ACT_CH, 8u, p);
#if defined(CONFIG_ACT_BLE)
			} else if (fwd_mode == FWD_BLE) {
				rc = ble_fwd_send(fwd_ctr_q);
#endif
			} else {
				rc = radiant_ant_acknowledge_message_tx(ACT_CH_FWD, 8u, p);
			}
			if (rc != 0) {
				k_sleep(K_MSEC(2));
				continue;
			}
			uint32_t got = k_event_wait(&fwd_ev, EV_FWD_DONE | EV_FWD_FAIL, false,
						    K_MSEC(1000));

			if (got & EV_FWD_DONE) {
				ok = true;
				break;
			}
			fwd_retry++;
		}
		uint64_t now = act_now_us();
		k_spinlock_key_t k;

		atomic_set(&fwd_busy, 0);
		k = k_spin_lock(&lock);
		if (ok) {
			uint32_t d = (uint32_t)(now - t0);

			fwd_ok++;
			fwd_sum_us += d;
			fwd_max_us = MAX(fwd_max_us, d);
			if (outstanding) {
				k_timer_stop(&timeout_timer);
				stats_add((uint32_t)(now - fwd_t_edge));
				press_done_locked();
			}
		} else {
			fwd_fail++;
		}
		k_spin_unlock(&lock, k);
		if (fwd_mode == FWD_RI) {
			fwd_close_ch();
		}
	}
}

K_THREAD_DEFINE(act_fwd, 2048, fwd_worker, NULL, NULL, NULL,
		RADIANT_ANT_HOST_THREAD_PRIORITY, 0, 0);

/* ── The action: the chord wait is over, or there was none (lock held). ── */

static void act_locked(int dir)
{
	uint64_t now = act_now_us();

	line_set(0);
	if (fwd_mode != FWD_OFF && dir != 0) {
		/* The press stays outstanding until the member acknowledges. */
		fwd_dir_q = dir;
		fwd_ctr_q = chord_ctr;
		fwd_t_edge = t_press;
		fwd_t_act = now;
		k_event_post(&fwd_ev, EV_FWD_GO);
		return;
	}
	k_timer_stop(&timeout_timer);
	stats_add((uint32_t)(now - t_press));
	slot_hist[MIN((unsigned long)(atomic_get(&n_tx) - tx_at_press), 7u)]++;
	if (press_asleep) {
		n_press_asleep++;
	} else {
		n_press_awake++;
	}
	if (dir != 0) {
		gear_step_locked(dir, t_press);
	}
	press_done_locked();
}

static void chord_fn(struct k_timer *t)
{
	ARG_UNUSED(t);
	k_spinlock_key_t k = k_spin_lock(&lock);

	if (chord_pending && outstanding) {
		chord_pending = false;
		act_locked(chord_dir);
	}
	k_spin_unlock(&lock, k);
}

/* ── Standby beacon ── */

/* Hands the policy's divisor to the radio. The call cannot be made under the
 * spinlock, so an input and the work item can overtake each other between the
 * policy and the radio: read the policy again afterwards, until both agree. */
static void standby_apply(void)
{
	uint8_t every = 0u;

	for (;;) {
		k_spinlock_key_t k = k_spin_lock(&lock);
		uint8_t want = radiant_profile_standby_divisor(&sb);

		k_spin_unlock(&lock, k);
		if (want == every) {
			return;
		}
		every = want;
		if (radiant_ant_master_slot_every_set(ACT_CH, every) != 0) {
			n_sb_err++;
		}
	}
}

/* Goes to standby when the time is up, and sleeps until then. An input in
 * between only moves the deadline: this wakes, finds time left and waits on. */
static void standby_fn(struct k_work *w)
{
	uint32_t due;
	uint8_t every;
	k_spinlock_key_t k = k_spin_lock(&lock);

	ARG_UNUSED(w);
	every = radiant_profile_standby_poll(&sb, k_uptime_get_32());
	due = radiant_profile_standby_due_ms(&sb, k_uptime_get_32());
	n_sb_enter += (every != 0u);
	k_spin_unlock(&lock, k);
	if (every != 0u) {
		standby_apply();
	} else if (due != UINT32_MAX) {
		k_work_reschedule(&standby_work, K_MSEC(due));
	}
}

void comp_execute_dir(uint32_t ctr, uint8_t via, int dir)
{
	ARG_UNUSED(via);
	uint8_t every = 0u;
	k_spinlock_key_t k = k_spin_lock(&lock);

	atomic_inc(&n_exec);
	if (ctr == last_ctr) {
		stats_note("dup");
	} else {
		last_ctr = ctr;
		/* Its tag passed and it is new: the only thing that wakes. */
		every = radiant_profile_standby_on_input(&sb, k_uptime_get_32());
		n_sb_wake += (every != 0u);
		if (outstanding && !chord_pending) {
			if (shift_on) {
				if (!base_known) {
					ctr_base = (int64_t)ctr - press_idx;
					base_known = true;
				}
				if (dir != act_dir_of((uint32_t)(ctr_base + press_idx))) {
					sh_wrong++;
				}
			}
			if (shift_on && chord_ms != 0u) {
				chord_pending = true;
				chord_dir = dir;
				chord_ctr = ctr;
				k_timer_start(&chord_timer, K_MSEC(chord_ms), K_NO_WAIT);
			} else {
				chord_ctr = ctr;
				act_locked(shift_on ? dir : 0);
			}
		} else {
			stats_note("late");
			if (shift_on) {
				sh_extra++;   /* a real gear changer would move for it */
			}
		}
	}
	k_spin_unlock(&lock, k);
	if (every != 0u) {
		standby_apply();
		k_work_reschedule(&standby_work, K_NO_WAIT);
	}
#if defined(CONFIG_ACT_BLE)
	ble_comp_input();
#endif
}

void comp_execute(uint32_t ctr, uint8_t via)
{
	comp_execute_dir(ctr, via, 0);
}

/* ── Radio ─────────────────────────────────────────────────────────────── */

static void send_page(void)
{
	uint8_t page[8] = { 0x10u, seq++, rep_ctr, (uint8_t)gear, 0xFFu, 0xFFu, 0xFFu, 0xFFu };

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
		k_timer_stop(&timeout_timer);
		stats_add((uint32_t)(now - t_press));
		press_done_locked();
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
	int dir = 0;

	if (p[0] == ACT_OP_ACK) {
		dir = 1;
	} else if (p[0] == ACT_OP_ACK_E) {
		dir = -1;
	} else if ((p[0] & 0xFEu) == ACT_OP_FWD) {
		dir = (p[0] & 1u) ? 1 : -1;
	} else {
		return;
	}
	ctr = sys_get_le16(&p[1]);
	m[0] = ACT_DEV_TYPE;
	sys_put_le16(act_dev_num, &m[1]);
	m[3] = p[0];
	sys_put_le16((uint16_t)ctr, &m[4]);
	if (act_tag_check(m, sizeof(m), &p[3], 5u) != 0) {
		stats_note("badtag");
		return;
	}
	comp_execute_dir(ctr, 0, dir);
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
		sys_put_le16(act_dev_num, &m[1]);
		memcpy(&m[3], burst_buf, body);
		if (act_tag_check(m, 3u + body, &burst_buf[body], 8u) != 0) {
			stats_note("badtag");
		} else {
			comp_execute(sys_get_le32(&burst_buf[1]), 1);
		}
	}
	npk = 0u;
}

static void on_fwd_event(uint8_t code)
{
	switch (code) {
	case RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED:
		k_event_post(&fwd_ev, EV_FWD_DONE);
		break;
	case RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED:
		k_event_post(&fwd_ev, EV_FWD_FAIL);
		break;
	case RADIANT_WIRE_EVENT_CHANNEL_CLOSED:
		atomic_set(&fwd_synced, 0);
		atomic_set(&fwd_open, 0);
		k_event_post(&fwd_ev, EV_FWD_CLOSED);
		break;
	case 0x08: /* EVENT_RX_FAIL_GO_TO_SEARCH */
		atomic_set(&fwd_synced, 0);
		break;
	default:
		break;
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
		if (msg->data[0] == ACT_CH_FWD) {
			on_fwd_event(msg->data[2]);
			return;
		}
		if (msg->data[0] != ACT_CH) {
			return;
		}
		if (msg->data[2] == RADIANT_WIRE_EVENT_TX) {
			atomic_inc(&n_tx);
			if (!atomic_get(&fwd_busy)) {
				send_page();
			}
		} else if (fwd_mode == FWD_MASTER &&
			   (msg->data[2] == RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED ||
			    msg->data[2] == RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED)) {
			on_fwd_event(msg->data[2]);
		} else if (msg->data[2] == RADIANT_WIRE_EVENT_CHANNEL_CLOSED) {
			atomic_inc(&n_closed);
			k_sem_give(&closed_sem);
		}
		return;
	}
	if (msg->len >= 9u && (msg->data[0] & 0x1Fu) == ACT_CH_FWD &&
	    msg->id == RADIANT_WIRE_MESG_BROADCAST_DATA_ID) {
		if (!atomic_set(&fwd_synced, 1)) {
			k_event_post(&fwd_ev, EV_FWD_SYNC);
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

/* `act offset`: the fast-beacon timing offset on the master channel
 * (CONFIG_RADIANT_FAST_SLOT_OFFSET, radiant_fast_offset.h). Kept across
 * reopens; assign clears it in the core, so open_channel() sets it again. */
static bool act_offset;

static int open_channel(void)
{
	int rc = radiant_ant_channel_assign(ACT_CH, RADIANT_WIRE_CHANNEL_TYPE_MASTER, ACT_NET, 0u);

	if (rc == 0) {
		rc = radiant_ant_channel_id_set(ACT_CH, act_dev_num, ACT_DEV_TYPE, ACT_TX_TYPE);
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

static int cmd_devnum(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		(void)close_channel();
		act_dev_num = (uint16_t)strtoul(argv[1], NULL, 0);
		shell_print(sh, "devnum %u reopen rc %d", act_dev_num, open_channel());
		return 0;
	}
	shell_print(sh, "devnum %u", act_dev_num);
	return 0;
}

static void shift_reset_locked(void)
{
	k_timer_stop(&move_timer);
	k_timer_stop(&chord_timer);
	gear = target = 6;
	moving = false;
	chord_pending = false;
	n_steps = 0u;
	press_idx = 0u;
	base_known = false;
	sh_wrong = sh_limit = sh_busy = sh_extra = sh_moved = 0u;
	n_settle = 0u;
	n_press_asleep = n_press_awake = 0u;
	fwd_ok = fwd_fail = fwd_retry = 0u;
	fwd_sum_us = 0u;
	fwd_max_us = 0u;
}

static int cmd_run(const struct shell *sh, size_t argc, char **argv)
{
	k_spinlock_key_t k;

	k_timer_stop(&press_timer);
	k_timer_stop(&timeout_timer);
	stats_reset();
	gap_rng = sys_rand32_get() | 1u;   /* thread context, before the lock */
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
	shift_reset_locked();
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
	chord_pending = false;
	line_set(0);
	k_timer_stop(&press_timer);
	k_timer_stop(&timeout_timer);
	k_spin_unlock(&lock, k);
	shell_print(sh, "stopped");
	return 0;
}

static int cmp_u32(const void *a, const void *b)
{
	uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;

	return (x > y) - (x < y);
}

static uint32_t settle_sorted[SETTLE_MAX];

static uint32_t settle_pct(uint32_t n, uint32_t p)
{
	uint32_t r = (p * n + 99u) / 100u;

	return settle_sorted[(r == 0u) ? 0u : r - 1u];
}

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argv);
	uint32_t n;

	shell_print(sh, "STATUS component r1=%d period=%u link=%s remaining=%u outstanding=%d "
		    "tx=%ld rx=%ld closed=%ld exec=%ld line=%d devnum=%u freq=%u asleep=%d",
		    r1_mode, period, act_link_names[link], remaining, outstanding,
		    atomic_get(&n_tx), atomic_get(&n_rx_data), atomic_get(&n_closed),
		    atomic_get(&n_exec), line_get(), act_dev_num, act_freq, sb.standby);
	shell_print(sh, "SLOTS %u %u %u %u %u %u %u %u", slot_hist[0], slot_hist[1],
		    slot_hist[2], slot_hist[3], slot_hist[4], slot_hist[5], slot_hist[6],
		    slot_hist[7]);
	if (shift_on) {
		k_spinlock_key_t k = k_spin_lock(&lock);

		n = n_settle;
		memcpy(settle_sorted, settle, n * sizeof(settle[0]));
		k_spin_unlock(&lock, k);
		qsort(settle_sorted, n, sizeof(settle_sorted[0]), cmp_u32);
		shell_print(sh, "SHIFT chord=%u move=%u gear=%d target=%d moved=%u wrong=%u "
			    "limit=%u busy=%u extra=%u settle_n=%u settle_p50=%u settle_p95=%u "
			    "settle_p99=%u settle_max=%u",
			    chord_ms, move_ms, gear, target, sh_moved, sh_wrong, sh_limit, sh_busy,
			    sh_extra, n, n ? settle_pct(n, 50) : 0u, n ? settle_pct(n, 95) : 0u,
			    n ? settle_pct(n, 99) : 0u, n ? settle_sorted[n - 1u] : 0u);
	}
	if (sb.awake_ms != 0u || link == LINK_BW) {
		shell_print(sh, "SLEEP every=%u idle_ms=%u asleep_presses=%u awake_presses=%u "
			    "enter=%u wake=%u err=%u",
			    sb.every, sb.awake_ms, n_press_asleep, n_press_awake, n_sb_enter,
			    n_sb_wake, n_sb_err);
	}
	pwr_print(sh, argc > 1);
	if (fwd_mode != FWD_OFF) {
		shell_print(sh, "FWD mode=%s dev=%u ok=%u fail=%u retry=%u hop_mean=%u hop_max=%u "
			    "open=%ld synced=%ld",
			    fwd_names[fwd_mode],
			    fwd_dev, fwd_ok, fwd_fail,
			    fwd_retry, fwd_ok ? (uint32_t)(fwd_sum_us / fwd_ok) : 0u, fwd_max_us,
			    atomic_get(&fwd_open), atomic_get(&fwd_synced));
	}
	if (argc > 1) {
		memset(slot_hist, 0, sizeof(slot_hist));
		atomic_set(&n_exec, 0);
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
		/* `act link ri keep`: the BLE link to the lever stays up beside ri. */
		if (argc < 3 || strcmp(argv[2], "keep") != 0) {
			ble_comp_stop();
		}
		if (l == LINK_B1 || l == LINK_B3 || l == LINK_BW) {
			int rc = ble_comp_start((enum act_link)l);

			if (rc != 0) {
				shell_error(sh, "ble start %d", rc);
				return rc;
			}
		}
#else
		if (l == LINK_B1 || l == LINK_B3 || l == LINK_BW) {
			shell_error(sh, "built without BLE");
			return -ENOTSUP;
		}
#endif
		link = (enum act_link)l;
	}
	shell_print(sh, "link %s", act_link_names[link]);
	return 0;
}

static int cmd_shift(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		k_spinlock_key_t k = k_spin_lock(&lock);

		if (strcmp(argv[1], "off") == 0) {
			shift_on = false;
		} else {
			shift_on = true;
			chord_ms = strtoul(argv[1], NULL, 0);
			move_ms = (argc > 2) ? strtoul(argv[2], NULL, 0) : 60u;
		}
		shift_reset_locked();
		k_spin_unlock(&lock, k);
	}
	shell_print(sh, "shift %s chord %u ms move %u ms", shift_on ? "on" : "off", chord_ms,
		    move_ms);
	return 0;
}

static int cmd_standby(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		bool on = strcmp(argv[1], "on") == 0;
		uint32_t every = on ? RADIANT_PROFILE_STANDBY_EVERY : strtoul(argv[1], NULL, 0);
		uint32_t ms = RADIANT_PROFILE_STANDBY_AWAKE_S * 1000u;
		k_spinlock_key_t k;

		if (every > 255u) {
			shell_error(sh, "on, or one slot in 0..255");
			return -EINVAL;
		}
		if (argc > 2) {
			ms = strtoul(argv[2], NULL, 0);
		}
		k = k_spin_lock(&lock);
		radiant_profile_standby_init(&sb, 1u, (uint8_t)every, k_uptime_get_32());
		sb.awake_ms = (every > 1u) ? ms : 0u;   /* the bench wants under a second */
		n_sb_enter = n_sb_wake = n_sb_err = 0u;
		k_spin_unlock(&lock, k);
		standby_apply();
		k_work_reschedule(&standby_work, K_NO_WAIT);
	}
	shell_print(sh, "standby every %u idle %u ms now %d", sb.every, sb.awake_ms, sb.standby);
	return 0;
}

static int cmd_fwd(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		fwd_close_ch();
		if (strcmp(argv[1], "ri") == 0) {
			fwd_mode = FWD_RI;
		} else if (strcmp(argv[1], "track") == 0) {
			fwd_mode = FWD_TRACK;
		} else if (strcmp(argv[1], "master") == 0) {
			fwd_mode = FWD_MASTER;
#if defined(CONFIG_ACT_BLE)
		} else if (strcmp(argv[1], "ble") == 0) {
			fwd_mode = FWD_BLE;
			(void)ble_fwd_start();
		} else if (strcmp(argv[1], "drop") == 0) {
			fwd_mode = FWD_OFF;
			ble_fwd_drop();
#endif
		} else {
			fwd_mode = FWD_OFF;   /* a BLE link to the member stays up */
		}
		if (argc > 2) {
			fwd_dev = (uint16_t)strtoul(argv[2], NULL, 0);
		}
		if (argc > 3) {
			fwd_freq = (uint8_t)strtoul(argv[3], NULL, 0);
		}
		if (fwd_mode == FWD_TRACK) {
			(void)fwd_open_ch();
		}
	}
	shell_print(sh, "fwd %s dev %u freq %u", fwd_names[fwd_mode], fwd_dev, fwd_freq);
	return 0;
}

SHELL_SUBCMD_ADD((act), period, NULL, "[counts]: master period (reopens)", cmd_period, 1, 1);
SHELL_SUBCMD_ADD((act), devnum, NULL, "[n]: master device number (reopens)", cmd_devnum, 1, 1);
SHELL_SUBCMD_ADD((act), r1, NULL, "[on|off]: report direction (line becomes an input)", cmd_r1,
		 1, 1);
SHELL_SUBCMD_ADD((act), run, NULL, "[n [gapmin gapmax [timeout]]] ms: start presses", cmd_run,
		 1, 4);
SHELL_SUBCMD_ADD((act), stop, NULL, "stop presses", cmd_stop, 1, 0);
SHELL_SUBCMD_ADD((act), status, NULL, "[reset]: state", cmd_status, 1, 1);
SHELL_SUBCMD_ADD((act), stats, NULL, "[reset]: latency statistics", cmd_stats, 1, 1);
SHELL_SUBCMD_ADD((act), dump, NULL, "every sample, us", cmd_dump, 1, 0);
SHELL_SUBCMD_ADD((act), link, NULL, "[name [keep]]: link under test (b1/b3/bw start BLE)", cmd_link,
		 1, 2);
SHELL_SUBCMD_ADD((act), shift, NULL, "[off | chord_ms [move_ms]]: gear changer model",
		 cmd_shift, 1, 2);
SHELL_SUBCMD_ADD((act), standby, NULL,
		 "[on | every [idle_ms]]: one slot in every after idle_ms (0 = off)", cmd_standby, 1,
		 2);
SHELL_SUBCMD_ADD((act), fwd, NULL, "[ri|track|master|ble|off|drop [devnum [freq]]]: forward to a member",
		 cmd_fwd, 1, 3);

static int cmd_freq(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		(void)close_channel();
		act_freq = (uint8_t)strtoul(argv[1], NULL, 0);
		shell_print(sh, "freq %u reopen rc %d", act_freq, open_channel());
		return 0;
	}
	shell_print(sh, "freq %u", act_freq);
	return 0;
}
/* `act rate`: see rate_shim.h. */
int act_rate_us;

static int cmd_rate(const struct shell *sh, size_t argc, char **argv)
{
	if (argc > 1) {
		int us = (int)strtol(argv[1], NULL, 10);

		if (us < -1 || us > 1) {
			shell_error(sh, "rate -1, 0 or 1");
			return -EINVAL;
		}
		act_rate_us = us;
	}
	shell_print(sh, "rate %d us", act_rate_us);
	return 0;
}
SHELL_SUBCMD_ADD((act), rate, NULL, "[-1|0|1]: us added to each period of 273 counts",
		 cmd_rate, 1, 1);

SHELL_SUBCMD_ADD((act), freq, NULL, "[rf]: RF channel of the master (reopens)", cmd_freq, 1, 1);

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
SHELL_SUBCMD_ADD((act), offset, NULL, "[on|off]: fast-beacon timing offset on the master",
		 cmd_offset, 1, 1);
#endif

/* The BLE arms measure the link alone: no master beside it. */
static int cmd_master(const struct shell *sh, size_t argc, char **argv)
{
	int rc = 0;

	if (argc > 1) {
		(void)close_channel();
		if (strcmp(argv[1], "on") == 0) {
			rc = open_channel();
		}
	}
	shell_print(sh, "master %s rc %d", argc > 1 ? argv[1] : "?", rc);
	return rc;
}
SHELL_SUBCMD_ADD((act), master, NULL, "on|off: the RadiANT master", cmd_master, 2, 0);
