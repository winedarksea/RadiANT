/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_sched_diag.c - BENCH DIAGNOSTIC: who took a lost slot. See
 * radiant/include/radiant/radiant_sched_diag.h. Built only with
 * CONFIG_RADIANT_SCHED_DIAG.
 *
 * Provenance: clean-room, this project's own scheduler bookkeeping.
 *
 * Counters only. Every writer takes radiant_event_crit_enter() for its few
 * stores (it nests, so a caller already inside one pays nothing more). The
 * reader copies one channel at a time under the same section, so the
 * interrupts-off span is one ~80-byte copy, not the table.
 */

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <radiant/radiant_event.h>
#include <radiant/radiant_sched.h>
#include <radiant/radiant_sched_diag.h>

static struct {
	struct radiant_sched_diag_loss last[RADIANT_SCHED_MAX_CHANNELS];
	/* Bit c: last[c] was ever written. */
	uint32_t                       seen;
	struct radiant_sched_diag_chan ch[RADIANT_SCHED_MAX_CHANNELS];
	struct radiant_sched_diag_event ring[RADIANT_SCHED_DIAG_RING];
	uint8_t                        head; /* next to pop */
	uint8_t                        n;
	uint32_t                       dropped;
	struct radiant_sched_diag_burst burst[RADIANT_SCHED_MAX_CHANNELS];
} sd;

_Static_assert(RADIANT_SCHED_MAX_CHANNELS <= 32u,
	       "radiant_sched_diag's seen mask holds 32 channels");

static void sat_inc(uint16_t *v)
{
	if (*v != UINT16_MAX) {
		(*v)++;
	}
}

/* enum radiant_sched_done -> table column; -1 for OK or anything unknown. */
static int why_index(enum radiant_sched_done why)
{
	switch (why) {
	case RADIANT_SCHED_DONE_MISSED:
		return (int)RADIANT_SCHED_DIAG_WHY_MISSED;
	case RADIANT_SCHED_DONE_ABORTED:
		return (int)RADIANT_SCHED_DIAG_WHY_ABORTED;
	case RADIANT_SCHED_DONE_DENIED:
		return (int)RADIANT_SCHED_DIAG_WHY_DENIED;
	case RADIANT_SCHED_DONE_FAILED:
		return (int)RADIANT_SCHED_DIAG_WHY_FAILED;
	case RADIANT_SCHED_DONE_OK:
	default:
		return -1;
	}
}

void radiant_sched_diag_reset(void)
{
	unsigned int key = radiant_event_crit_enter();

	memset(&sd, 0, sizeof(sd));
	radiant_event_crit_exit(key);
}

void radiant_sched_diag_loss(uint8_t ch, enum radiant_sched_done why,
			     enum radiant_sched_diag_win win, uint8_t win_ch)
{
	unsigned int key;

	if (ch >= RADIANT_SCHED_MAX_CHANNELS || why_index(why) < 0) {
		return;
	}
	key = radiant_event_crit_enter();
	sd.last[ch].why = (uint8_t)why;
	sd.last[ch].win = (uint8_t)win;
	sd.last[ch].win_ch = win_ch;
	sd.last[ch].fresh = 1u;
	sd.seen |= (uint32_t)1u << ch;
	radiant_event_crit_exit(key);
}

/* Charge one winner to a (channel, role) top list: an existing entry, else a
 * free one, else the rest. Never evicts: within an interval the first
 * RADIANT_SCHED_DIAG_TOP distinct winners keep their identity. */
static void top_add(struct radiant_sched_diag_chan *c, uint8_t r, uint8_t win,
		    uint8_t win_ch)
{
	struct radiant_sched_diag_top *t = c->top[r];
	uint32_t i;

	for (i = 0u; i < RADIANT_SCHED_DIAG_TOP; i++) {
		if (t[i].n != 0u && t[i].win == win && t[i].ch == win_ch) {
			sat_inc(&t[i].n);
			return;
		}
	}
	for (i = 0u; i < RADIANT_SCHED_DIAG_TOP; i++) {
		if (t[i].n == 0u) {
			t[i].win = win;
			t[i].ch = win_ch;
			t[i].n = 1u;
			return;
		}
	}
	sat_inc(&c->win_rest[r]);
}

void radiant_sched_diag_role(uint8_t ch, enum radiant_sched_diag_role role,
			     enum radiant_sched_done why)
{
	struct radiant_sched_diag_chan *c;
	unsigned int key;
	int w = why_index(why);
	uint8_t win = (uint8_t)RADIANT_SCHED_DIAG_WIN_NONE;
	uint8_t win_ch = RADIANT_SCHED_CH_NONE;

	if (ch >= RADIANT_SCHED_MAX_CHANNELS || w < 0 ||
	    (uint32_t)role >= (uint32_t)RADIANT_SCHED_DIAG_ROLE_COUNT) {
		return;
	}
	key = radiant_event_crit_enter();
	c = &sd.ch[ch];
	sat_inc(&c->lost[role][w]);
	/* The scheduler's record for this very report: same outcome, not yet
	 * charged. Otherwise the loss came from somewhere that recorded none. */
	if (sd.last[ch].fresh != 0u && sd.last[ch].why == (uint8_t)why) {
		win = sd.last[ch].win;
		win_ch = sd.last[ch].win_ch;
		sd.last[ch].fresh = 0u;
	}
	if (role == RADIANT_SCHED_DIAG_ROLE_TRACK ||
	    role == RADIANT_SCHED_DIAG_ROLE_XFER) {
		top_add(c, (role == RADIANT_SCHED_DIAG_ROLE_TRACK) ? 0u : 1u,
			win, win_ch);
	}
	radiant_event_crit_exit(key);
}

bool radiant_sched_diag_last(uint8_t ch, struct radiant_sched_diag_loss *out)
{
	unsigned int key;
	bool ok;

	if (ch >= RADIANT_SCHED_MAX_CHANNELS || out == NULL) {
		return false;
	}
	key = radiant_event_crit_enter();
	ok = (sd.seen & ((uint32_t)1u << ch)) != 0u;
	if (ok) {
		*out = sd.last[ch];
	}
	radiant_event_crit_exit(key);
	return ok;
}

void radiant_sched_diag_air_booked(uint8_t ch, enum radiant_sched_diag_air air)
{
	unsigned int key;

	if (ch >= RADIANT_SCHED_MAX_CHANNELS ||
	    (uint32_t)air >= (uint32_t)RADIANT_SCHED_DIAG_AIR_COUNT) {
		return;
	}
	key = radiant_event_crit_enter();
	sat_inc(&sd.ch[ch].air_booked[air]);
	radiant_event_crit_exit(key);
}

void radiant_sched_diag_air_sent(uint8_t ch, enum radiant_sched_diag_air air,
				 uint8_t near_ch, int32_t near_us)
{
	unsigned int key;

	if (ch >= RADIANT_SCHED_MAX_CHANNELS ||
	    (uint32_t)air >= (uint32_t)RADIANT_SCHED_DIAG_AIR_COUNT) {
		return;
	}
	key = radiant_event_crit_enter();
	sat_inc(&sd.ch[ch].air_sent[air]);
	memset(&sd.burst[ch], 0, sizeof(sd.burst[ch]));
	sd.burst[ch].air = (uint8_t)air;
	sd.burst[ch].near_ch = near_ch;
	sd.burst[ch].near_us = near_us;
	radiant_event_crit_exit(key);
}

void radiant_sched_diag_air_short(uint8_t ch, bool held, int32_t short_us)
{
	unsigned int key;

	if (ch >= RADIANT_SCHED_MAX_CHANNELS) {
		return;
	}
	key = radiant_event_crit_enter();
	sd.burst[ch].held = held ? 1u : 0u;
	sd.burst[ch].short_us = held ? short_us : 0;
	radiant_event_crit_exit(key);
}

void radiant_sched_diag_xfer_fail(uint8_t ch, enum radiant_sched_diag_sub sub,
				  uint8_t acked, uint8_t on_air, bool from_loss,
				  uint32_t t_ms)
{
	struct radiant_sched_diag_event *e;
	struct radiant_sched_diag_chan *c;
	unsigned int key;

	if (ch >= RADIANT_SCHED_MAX_CHANNELS ||
	    (uint32_t)sub >= (uint32_t)RADIANT_SCHED_DIAG_SUB_COUNT) {
		return;
	}
	key = radiant_event_crit_enter();
	c = &sd.ch[ch];
	sat_inc(&c->fail[sub]);
	c->fail_pkts_on_air = (uint16_t)((UINT16_MAX - c->fail_pkts_on_air < on_air) ?
					 UINT16_MAX : c->fail_pkts_on_air + on_air);

	if (on_air != 0u) {
		sat_inc(&c->air_lost[sd.burst[ch].air]);
	}

	if (sd.n >= RADIANT_SCHED_DIAG_RING) {
		sd.dropped++;
		radiant_event_crit_exit(key);
		return;
	}
	e = &sd.ring[(sd.head + sd.n) % RADIANT_SCHED_DIAG_RING];
	sd.n++;
	memset(e, 0, sizeof(*e));
	e->t_ms = t_ms;
	e->ch = ch;
	e->sub = (uint8_t)sub;
	e->acked = acked;
	e->on_air = on_air;
	e->win = (uint8_t)RADIANT_SCHED_DIAG_WIN_NONE;
	e->win_ch = RADIANT_SCHED_CH_NONE;
	e->why = (uint8_t)RADIANT_SCHED_DONE_OK;
	e->burst = sd.burst[ch];
	if (from_loss && (sd.seen & ((uint32_t)1u << ch)) != 0u) {
		e->has_loss = 1u;
		e->why = sd.last[ch].why;
		e->win = sd.last[ch].win;
		e->win_ch = sd.last[ch].win_ch;
	}
	radiant_event_crit_exit(key);
}

bool radiant_sched_diag_take(uint8_t ch, struct radiant_sched_diag_chan *out)
{
	static const struct radiant_sched_diag_chan zero;
	unsigned int key;
	bool any;

	if (ch >= RADIANT_SCHED_MAX_CHANNELS || out == NULL) {
		return false;
	}
	key = radiant_event_crit_enter();
	*out = sd.ch[ch];
	memset(&sd.ch[ch], 0, sizeof(sd.ch[ch]));
	radiant_event_crit_exit(key);
	any = memcmp(out, &zero, sizeof(zero)) != 0;
	return any;
}

bool radiant_sched_diag_event_pop(struct radiant_sched_diag_event *out)
{
	unsigned int key;
	bool ok = false;

	if (out == NULL) {
		return false;
	}
	key = radiant_event_crit_enter();
	if (sd.n != 0u) {
		*out = sd.ring[sd.head];
		sd.head = (uint8_t)((sd.head + 1u) % RADIANT_SCHED_DIAG_RING);
		sd.n--;
		ok = true;
	}
	radiant_event_crit_exit(key);
	return ok;
}

uint32_t radiant_sched_diag_events_dropped(void)
{
	unsigned int key = radiant_event_crit_enter();
	uint32_t n = sd.dropped;

	sd.dropped = 0u;
	radiant_event_crit_exit(key);
	return n;
}

const char *radiant_sched_diag_win_name(uint8_t win)
{
	static const char *const names[RADIANT_SCHED_DIAG_WIN_COUNT] = {
		[RADIANT_SCHED_DIAG_WIN_NONE] = "none",
		[RADIANT_SCHED_DIAG_WIN_RX] = "rx",
		[RADIANT_SCHED_DIAG_WIN_TX] = "tx",
		[RADIANT_SCHED_DIAG_WIN_SCAN] = "scan",
		[RADIANT_SCHED_DIAG_WIN_ED] = "ed",
		[RADIANT_SCHED_DIAG_WIN_OWN] = "own",
		[RADIANT_SCHED_DIAG_WIN_ARBITER] = "arb",
		[RADIANT_SCHED_DIAG_WIN_BACKEND] = "hal",
		[RADIANT_SCHED_DIAG_WIN_LATE] = "late",
		[RADIANT_SCHED_DIAG_WIN_STALE] = "stale",
		[RADIANT_SCHED_DIAG_WIN_REPOST] = "repost",
		[RADIANT_SCHED_DIAG_WIN_BOOKED] = "ownbk",
	};

	return (win < (uint8_t)RADIANT_SCHED_DIAG_WIN_COUNT) ? names[win] : "?";
}

const char *radiant_sched_diag_sub_name(uint8_t sub)
{
	static const char *const names[RADIANT_SCHED_DIAG_SUB_COUNT] = {
		[RADIANT_SCHED_DIAG_SUB_TX] = "tx",
		[RADIANT_SCHED_DIAG_SUB_ACKWIN] = "ackwin",
		[RADIANT_SCHED_DIAG_SUB_ARM] = "arm",
		[RADIANT_SCHED_DIAG_SUB_WATCHDOG] = "wdog",
		[RADIANT_SCHED_DIAG_SUB_ACKDATA] = "ackdata",
	};

	return (sub < (uint8_t)RADIANT_SCHED_DIAG_SUB_COUNT) ? names[sub] : "?";
}

const char *radiant_sched_diag_air_name(uint8_t air)
{
	static const char *const names[RADIANT_SCHED_DIAG_AIR_COUNT] = {
		[RADIANT_SCHED_DIAG_AIR_NONE] = "none",
		[RADIANT_SCHED_DIAG_AIR_FULL] = "full",
		[RADIANT_SCHED_DIAG_AIR_NEAR] = "near",
		[RADIANT_SCHED_DIAG_AIR_JOIN] = "join",
	};

	return (air < (uint8_t)RADIANT_SCHED_DIAG_AIR_COUNT) ? names[air] : "?";
}

const char *radiant_sched_diag_why_name(uint8_t why)
{
	switch (why) {
	case RADIANT_SCHED_DONE_OK:
		return "-";
	case RADIANT_SCHED_DONE_MISSED:
		return "missed";
	case RADIANT_SCHED_DONE_ABORTED:
		return "aborted";
	case RADIANT_SCHED_DONE_DENIED:
		return "denied";
	case RADIANT_SCHED_DONE_FAILED:
		return "failed";
	default:
		return "?";
	}
}

/* snprintf that never runs past the end: returns the new length. */
static size_t put(char *buf, size_t len, size_t at, const char *fmt, ...)
	__attribute__((format(printf, 4, 5)));

static size_t put(char *buf, size_t len, size_t at, const char *fmt, ...)
{
	va_list ap;
	int n;

	if (at + 1u >= len) {
		return at;
	}
	va_start(ap, fmt);
	n = vsnprintf(&buf[at], len - at, fmt, ap);
	va_end(ap);
	if (n < 0) {
		return at;
	}
	return ((size_t)n >= len - at) ? len - 1u : at + (size_t)n;
}

size_t radiant_sched_diag_format(uint8_t ch, const struct radiant_sched_diag_chan *c,
				 char *buf, size_t len)
{
	static const char *const role_names[RADIANT_SCHED_DIAG_ROLE_COUNT] = {
		"trk", "xfer", "mtx", "oth",
	};
	size_t at = 0u;
	uint32_t r;
	uint32_t i;

	if (buf == NULL || len == 0u) {
		return 0u;
	}
	buf[0] = '\0';
	if (c == NULL) {
		return 0u;
	}

	at = put(buf, len, at, "ch=%u", (unsigned int)ch);
	/* Lost slots by role, as missed/aborted/denied/failed. */
	for (r = 0u; r < (uint32_t)RADIANT_SCHED_DIAG_ROLE_COUNT; r++) {
		const uint16_t *l = c->lost[r];

		if ((l[0] | l[1] | l[2] | l[3]) == 0u) {
			continue;
		}
		at = put(buf, len, at, " %s=%u/%u/%u/%u", role_names[r],
			 (unsigned int)l[0], (unsigned int)l[1],
			 (unsigned int)l[2], (unsigned int)l[3]);
	}
	/* Winners, for the tracked window and the transfer. */
	for (r = 0u; r < 2u; r++) {
		const struct radiant_sched_diag_top *t = c->top[r];

		if (t[0].n == 0u && c->win_rest[r] == 0u) {
			continue;
		}
		at = put(buf, len, at, " | %s", (r == 0u) ? "trk_win" : "xfer_win");
		for (i = 0u; i < RADIANT_SCHED_DIAG_TOP; i++) {
			if (t[i].n == 0u) {
				continue;
			}
			if (t[i].ch != RADIANT_SCHED_CH_NONE) {
				at = put(buf, len, at, " %s%u:%u",
					 radiant_sched_diag_win_name(t[i].win),
					 (unsigned int)t[i].ch, (unsigned int)t[i].n);
			} else {
				at = put(buf, len, at, " %s:%u",
					 radiant_sched_diag_win_name(t[i].win),
					 (unsigned int)t[i].n);
			}
		}
		if (c->win_rest[r] != 0u) {
			at = put(buf, len, at, " rest:%u", (unsigned int)c->win_rest[r]);
		}
	}
	/* FAIL_RADIO by sub-reason. */
	{
		const uint16_t *f = c->fail;
		uint32_t sum = 0u;

		for (i = 0u; i < (uint32_t)RADIANT_SCHED_DIAG_SUB_COUNT; i++) {
			sum += f[i];
		}
		if (sum != 0u) {
			at = put(buf, len, at,
				 " | fail tx=%u ackwin=%u arm=%u wdog=%u ackdata=%u "
				 "on_air=%u",
				 (unsigned int)f[RADIANT_SCHED_DIAG_SUB_TX],
				 (unsigned int)f[RADIANT_SCHED_DIAG_SUB_ACKWIN],
				 (unsigned int)f[RADIANT_SCHED_DIAG_SUB_ARM],
				 (unsigned int)f[RADIANT_SCHED_DIAG_SUB_WATCHDOG],
				 (unsigned int)f[RADIANT_SCHED_DIAG_SUB_ACKDATA],
				 (unsigned int)c->fail_pkts_on_air);
		}
	}
	/* A burst's air: windows booked:packets 0 sent/bursts lost after one. */
	{
		bool any = false;

		for (i = 0u; i < (uint32_t)RADIANT_SCHED_DIAG_AIR_COUNT; i++) {
			if ((c->air_booked[i] | c->air_sent[i] | c->air_lost[i]) == 0u) {
				continue;
			}
			at = put(buf, len, at, "%s %s=%u:%u/%u", any ? "" : " | air",
				 radiant_sched_diag_air_name((uint8_t)i),
				 (unsigned int)c->air_booked[i],
				 (unsigned int)c->air_sent[i],
				 (unsigned int)c->air_lost[i]);
			any = true;
		}
	}
	return at;
}
