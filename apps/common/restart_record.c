/* SPDX-License-Identifier: Apache-2.0 */
/* restart_record.c - see restart_record.h. */
#include <stdio.h>
#include <string.h>

#include "restart_record.h"

#define MAGIC 0x52535431u /* "RST1" */

static uint32_t check_of(const struct restart_record *r)
{
	const uint8_t *p = (const uint8_t *)r;
	uint32_t h = 2166136261u; /* FNV-1a */

	for (size_t i = 0; i < offsetof(struct restart_record, check); i++) {
		h = (h ^ p[i]) * 16777619u;
	}
	return h;
}

static void seal(struct restart_record *r)
{
	r->magic = MAGIC;
	r->check = check_of(r);
}

/* A block that does not verify is a cold start, or was overwritten. */
static void open_record(struct restart_record *r)
{
	if (r->magic != MAGIC || r->check != check_of(r)) {
		memset(r, 0, sizeof(*r));
	}
}

void restart_record_fatal(struct restart_record *r, uint32_t reason, uint32_t pc, uint32_t lr,
			  const char *thread, uint32_t uptime_s)
{
	open_record(r);
	r->kind = RESTART_FATAL;
	r->fresh = 1u;
	r->reason = reason;
	r->pc = pc;
	r->lr = lr;
	r->uptime_s = uptime_s;
	r->waiting = 0u;
	memset(r->thread, 0, sizeof(r->thread));
	for (size_t i = 0; thread != NULL && i < sizeof(r->thread) - 1u && thread[i] != '\0'; i++) {
		r->thread[i] = thread[i] >= ' ' && thread[i] <= '~' ? thread[i] : '?';
	}
	seal(r);
}

bool restart_record_boot(struct restart_record *r, enum restart_kind kind, uint32_t waiting,
			 uint32_t uptime_s)
{
	bool fault = true;

	open_record(r);
	if (r->fresh != 0u) {
		/* the handler's own record says more than the reset cause: the
		 * watchdog may have ended a handler that hung */
		r->fresh = 0u;
		r->fatal++;
	} else if (kind == RESTART_HANG || kind == RESTART_LOCKUP) {
		r->kind = (uint8_t)kind;
		r->reason = 0u;
		r->pc = 0u;
		r->lr = 0u;
		r->waiting = waiting;
		r->uptime_s = uptime_s;
		memset(r->thread, 0, sizeof(r->thread));
		if (kind == RESTART_HANG) {
			r->hang++;
		} else {
			r->fatal++;
		}
	} else {
		fault = false;
		r->streak = 0u;
	}
	if (fault && r->streak < UINT8_MAX) {
		r->streak++;
	}
	seal(r);
	return fault;
}

void restart_record_steady(struct restart_record *r)
{
	open_record(r);
	r->streak = 0u;
	seal(r);
}

uint32_t restart_record_delay_ms(const struct restart_record *r)
{
	uint32_t n;

	if (r->streak < 3u) {
		return 0u;
	}
	n = r->streak - 3u;
	return n >= 4u ? 60000u : 5000u << n;
}

static const char *reason_name(uint32_t reason)
{
	/* K_ERR_* (zephyr/fatal_types.h) */
	static const char *const names[] = {
		"CPU exception", "unhandled interrupt", "stack overflow", "kernel oops",
		"kernel panic",
	};

	return reason < sizeof(names) / sizeof(names[0]) ? names[reason] : "fault";
}

int restart_record_text(const struct restart_record *r, char *buf, size_t len)
{
	static const char *const who[] = {
		"system work queue", "MPSL work queue", "Bluetooth receive queue", "radio",
		"start-up",
	};
	int n;

	n = snprintf(buf, len, "restarts since power-up: %u crashes, %u hangs", (unsigned)r->fatal,
		     (unsigned)r->hang);
	if (r->kind == RESTART_NONE || n < 0 || (size_t)n >= len) {
		return n;
	}
	buf += n;
	len -= (size_t)n;
	switch (r->kind) {
	case RESTART_FATAL:
		if (r->reason == RESTART_REASON_ASSERT) {
			if (r->uptime_s == 0u) { /* a dongle does not keep the time */
				return n + snprintf(buf, len, "\nlast: assert in %s", r->thread);
			}
			return n + snprintf(buf, len, "\nlast: assert in %s, after %u s", r->thread,
					    (unsigned)r->uptime_s);
		}
		return n + snprintf(buf, len, "\nlast: %s (%u) in %s, pc 0x%08x lr 0x%08x, after %u s",
				    reason_name(r->reason), (unsigned)r->reason,
				    r->thread[0] != '\0' ? r->thread : "?", (unsigned)r->pc,
				    (unsigned)r->lr, (unsigned)r->uptime_s);
	case RESTART_LOCKUP:
		if (r->uptime_s == 0u) { /* as above */
			return n + snprintf(buf, len, "\nlast: CPU lockup (a fault in a fault)");
		}
		return n + snprintf(buf, len, "\nlast: CPU lockup (a fault in a fault), after %u s",
				    (unsigned)r->uptime_s);
	default:
		break;
	}
	if ((r->waiting & RESTART_ON_ALL) == 0u) {
		return n + snprintf(buf, len, "\nlast: hang of the app thread, after %u s",
				    (unsigned)r->uptime_s);
	}
	{
		int m = snprintf(buf, len, "\nlast: hang after %u s, no answer from:",
				 (unsigned)r->uptime_s);

		for (size_t i = 0; i < sizeof(who) / sizeof(who[0]); i++) {
			if ((r->waiting & (1u << i)) != 0u && m >= 0 && (size_t)m < len) {
				m += snprintf(buf + m, len - (size_t)m, " [%s]", who[i]);
			}
		}
		return n + m;
	}
}

void restart_watch_init(struct restart_watch *w, int64_t now)
{
	memset(w, 0, sizeof(*w));
	w->started = now;
	w->next = now;
	w->radio_at = now;
}

uint32_t restart_watch_step(struct restart_watch *w, int64_t now, uint32_t waiting,
			    bool has_radio, bool radio_seen)
{
	uint32_t todo = 0u;

	if (radio_seen) {
		w->radio_at = now;
	}
	if (!w->steady && now - w->started >= RESTART_STEADY_MS) {
		w->steady = true;
		todo |= RESTART_DO_STEADY;
	}
	if (w->round && waiting == 0u) {
		if (has_radio && now - w->radio_at >= RESTART_RADIO_MS) {
			todo |= RESTART_DO_SILENT;
		} else {
			w->round = false;
			todo |= RESTART_DO_FEED;
		}
	}
	if (!w->round && now >= w->next) {
		w->round = true;
		w->next = now + RESTART_ROUND_MS;
		todo |= RESTART_DO_ASK;
	}
	return todo;
}
