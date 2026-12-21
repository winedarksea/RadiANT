/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_fan_sink.c - the bridge's RadiANT fan sink. See radiant_fan_sink.h.
 *
 * Provenance: this project's own specification (docs/radiant-bridge.md
 * 8.4a, docs/radiant-future-components.md section 12). No ANT+ document
 * was read.
 *
 * Two halves. The first is kernel-free (struct radiant_fan_sink, the time
 * passed in): the rule, the command pacing and the results. The second, under
 * CONFIG_RADIANT_BRIDGE_FAN_SINK, is the bus sink that feeds it the rule
 * outputs and the one instance the application drives.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_act_controller.h>
#include <radiant/radiant_fan_sink.h>
#include <radiant/radiant_profile_actuator.h>

#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif

/* Kconfig, with the documented defaults for a build without it. */
#ifndef CONFIG_RADIANT_BRIDGE_FAN_SINK_SPEED_REST
#define CONFIG_RADIANT_BRIDGE_FAN_SINK_SPEED_REST 0
#endif
#ifndef CONFIG_RADIANT_BRIDGE_FAN_SINK_SPEED_EASY
#define CONFIG_RADIANT_BRIDGE_FAN_SINK_SPEED_EASY 30
#endif
#ifndef CONFIG_RADIANT_BRIDGE_FAN_SINK_SPEED_ZONE2
#define CONFIG_RADIANT_BRIDGE_FAN_SINK_SPEED_ZONE2 60
#endif
#ifndef CONFIG_RADIANT_BRIDGE_FAN_SINK_SPEED_ZONE3
#define CONFIG_RADIANT_BRIDGE_FAN_SINK_SPEED_ZONE3 100
#endif
#ifndef CONFIG_RADIANT_BRIDGE_FAN_SINK_MIN_INTERVAL_S
#define CONFIG_RADIANT_BRIDGE_FAN_SINK_MIN_INTERVAL_S 10
#endif
#ifndef CONFIG_RADIANT_BRIDGE_FAN_SINK_STOP_AFTER_S
#define CONFIG_RADIANT_BRIDGE_FAN_SINK_STOP_AFTER_S 60
#endif

/* The fan's page 1 (future-components 12.8), byte 4: bit 4 operator
 * override active, bit 5 at fallback by rule. Spelled here rather than taken
 * from radiant_act_fan.h's decoder: that file is the fan itself, on the
 * component core, and a controller links neither. */
#define FAN_P1_STATUS_BYTE 4u
#define FAN_P1_OVERRIDE    0x10u
#define FAN_P1_FALLBACK    0x20u

/* Request Control (actuator 15.1): description revision 0xFF (none),
 * battery 0xFD (no battery: the bridge is mains powered), status 0xFF. */
static const uint8_t RC_BODY[4] = {
	RADIANT_ACT_OP_REQUEST_CONTROL, 0xFFu, 0xFDu, 0xFFu,
};

void radiant_fan_sink_cfg_defaults(struct radiant_fan_sink_cfg *cfg)
{
	cfg->speed[RADIANT_FAN_LEVEL_REST] = CONFIG_RADIANT_BRIDGE_FAN_SINK_SPEED_REST;
	cfg->speed[RADIANT_FAN_LEVEL_EASY] = CONFIG_RADIANT_BRIDGE_FAN_SINK_SPEED_EASY;
	cfg->speed[RADIANT_FAN_LEVEL_ZONE2] = CONFIG_RADIANT_BRIDGE_FAN_SINK_SPEED_ZONE2;
	cfg->speed[RADIANT_FAN_LEVEL_ZONE3] = CONFIG_RADIANT_BRIDGE_FAN_SINK_SPEED_ZONE3;
	cfg->min_interval_ms = 1000u * CONFIG_RADIANT_BRIDGE_FAN_SINK_MIN_INTERVAL_S;
	cfg->stop_after_ms = 1000u * CONFIG_RADIANT_BRIDGE_FAN_SINK_STOP_AFTER_S;
	cfg->source = RADIANT_FAN_SINK_ANY_SOURCE;
}

uint8_t radiant_fan_sink_level(uint8_t inputs)
{
	/* Zone 2 and 3 are gated on Worn by radiant_rules.c already; the test
	 * is repeated so a stray zone sample on an unworn source drives
	 * nothing. */
	if ((inputs & RADIANT_FAN_IN_WORN) == 0u) {
		return RADIANT_FAN_LEVEL_NONE;
	}
	if ((inputs & RADIANT_FAN_IN_ZONE3) != 0u) {
		return RADIANT_FAN_LEVEL_ZONE3;
	}
	if ((inputs & RADIANT_FAN_IN_ZONE2) != 0u) {
		return RADIANT_FAN_LEVEL_ZONE2;
	}
	if ((inputs & RADIANT_FAN_IN_REST) != 0u) {
		return RADIANT_FAN_LEVEL_REST;
	}
	return RADIANT_FAN_LEVEL_EASY;
}

/* ── The kernel-free half ───────────────────────────────────────────────── */

static void forget_fan_state(struct radiant_fan_sink *fs)
{
	fs->controlling = false;
	fs->had_control = false;
	fs->rc_refused = false;
	fs->sent = -1;
	fs->refused = -1;
	fs->overridden = false;
	fs->ov_by_refusal = false;
	fs->ka_out = false;
	fs->have_took = false;
}

void radiant_fan_sink_init(struct radiant_fan_sink *fs,
			   const struct radiant_fan_sink_cfg *cfg)
{
	memset(fs, 0, sizeof(*fs));
	if (cfg != NULL) {
		fs->cfg = *cfg;
	} else {
		radiant_fan_sink_cfg_defaults(&fs->cfg);
	}
	for (size_t i = 0; i < RADIANT_FAN_LEVELS; i++) {
		if (fs->cfg.speed[i] > 100u) {
			fs->cfg.speed[i] = 100u;
		}
	}
	fs->level = RADIANT_FAN_LEVEL_NONE;
	forget_fan_state(fs);
}

static bool own_counter(const struct radiant_fan_sink *fs, uint32_t counter)
{
	for (size_t i = 0; i < RADIANT_FAN_SINK_OWN; i++) {
		if (fs->own[i] != 0u && fs->own[i] == counter) {
			return true;
		}
	}
	return false;
}

/* The controller's resend after *rejected: stale session* (its io.send),
 * which it makes only once a tagged answer under the new session confirmed
 * it. One of the sink's own commands is not sent: the new session dropped
 * it (sync_session), and the sink sends Request Control and then the target
 * that holds then as a new command, so the resend would repeat that target
 * or send a stale one (and would go out ahead of Request Control). The
 * application's commands on a shared controller go out through the
 * application's channel like every other burst, and are not the sink's to
 * wait for. */
static void ctl_resend(void *user, const uint8_t burst[24], uint32_t counter)
{
	struct radiant_fan_sink *fs = user;

	(void)counter;
	if (fs->ctl != NULL && own_counter(fs, fs->ctl->resend_from)) {
		return;
	}
	if (!fs->lost && fs->io.send != NULL) {
		fs->io.send(fs->io.user, burst);
	}
}

/* The application's counter-block hook, under its own user pointer. */
static int ctl_persist(void *user, uint32_t end)
{
	struct radiant_fan_sink *fs = user;

	return fs->app_io.persist != NULL
		       ? fs->app_io.persist(fs->app_io.user, end)
		       : 0;
}

void radiant_fan_sink_attach(struct radiant_fan_sink *fs,
			     struct radiant_act_ctl *ctl,
			     const struct radiant_fan_sink_io *io)
{
	fs->ctl = ctl;
	if (io != NULL) {
		fs->io = *io;
	} else {
		memset(&fs->io, 0, sizeof(fs->io));
	}
	if (ctl != NULL) {
		if (ctl->io.send != ctl_resend) {
			fs->app_io = ctl->io; /* not a second attach */
		}
		ctl->io.user = fs;
		ctl->io.persist = ctl_persist;
		ctl->io.send = ctl_resend;
	}
	fs->have_sid = false;
	fs->pending = false;
	fs->backoff_ms = 0u;
	fs->hold_until_ms = 0;
	fs->have_cmd = false;
	fs->heard = false;
	fs->lost = false;
	fs->p1_override = false;
	fs->p1_fallback = false;
	fs->had_rider = false;
	fs->absent = false;
	fs->have_p1_seq = false;
	fs->comm_known = false;
	fs->comm_safe = false;
	fs->have_tx = false;
	fs->air_open = false;
	fs->air_copy = false;
	forget_fan_state(fs);
}

void radiant_fan_sink_detach(struct radiant_fan_sink *fs)
{
	if (fs->ctl != NULL && fs->ctl->io.user == fs) {
		fs->ctl->io = fs->app_io;
	}
	fs->ctl = NULL;
	fs->pending = false;
}

static void send_burst(struct radiant_fan_sink *fs, int64_t now,
		       const uint8_t burst[24])
{
	fs->air_ms = now;
	fs->air_open = true; /* until its answer (settle()) */
	fs->air_copy = false;
	if (fs->io.send != NULL) {
		fs->io.send(fs->io.user, burst);
	}
}

/* One new command; false when the controller refused to make it. */
static bool command(struct radiant_fan_sink *fs, int64_t now,
		    const uint8_t *body, size_t len, int16_t value)
{
	uint8_t burst[24];
	uint32_t counter;

	if (radiant_act_ctl_command(fs->ctl, now, body, len,
				    RADIANT_FAN_SINK_MAX_AGE_CODE, burst,
				    &counter) != 0) {
		return false;
	}
	fs->own[fs->own_i] = counter;
	fs->own_i = (uint8_t)((fs->own_i + 1u) % RADIANT_FAN_SINK_OWN);
	fs->have_tx = true;
	fs->last_tx_ms = now;
	fs->ka_out = false; /* this one keeps the fan's timer now */
	fs->pending = true;
	fs->pend_counter = counter;
	fs->pend_op = body[0];
	fs->pend_value = value;
	fs->pend_last_tx_ms = now;
	fs->pend_answered = false;
	send_burst(fs, now, burst);
	return true;
}

/* Nothing useful came back: the next command waits the minimum interval,
 * doubling each time, to RADIANT_FAN_SINK_BACKOFF_MAX_MS. */
static void back_off(struct radiant_fan_sink *fs, int64_t now)
{
	fs->backoff_ms = fs->backoff_ms == 0u
				 ? (fs->cfg.min_interval_ms != 0u
					    ? fs->cfg.min_interval_ms
					    : RADIANT_FAN_SINK_RETRY_MS)
				 : MIN(2u * fs->backoff_ms,
				       (uint32_t)RADIANT_FAN_SINK_BACKOFF_MAX_MS);
	fs->hold_until_ms = now + fs->backoff_ms;
}

static bool is_speed_op(uint8_t op)
{
	return op == RADIANT_ACT_OP_MOVE_TO || op == RADIANT_ACT_OP_STOP;
}

/* A refusal that is not repeated: the speed refused, so the same target is
 * not sent again. A STOP refused is no target: it never holds back a later
 * target of 0 % (REST). */
static void refused(struct radiant_fan_sink *fs)
{
	if (fs->pend_op == RADIANT_ACT_OP_MOVE_TO) {
		fs->refused = fs->pend_value;
	}
	fs->sent = -1;
}

/* A STOP the fan never ran is still owed (stop_due needs had_rider). */
static void stop_owed(struct radiant_fan_sink *fs)
{
	if (fs->pend_op == RADIANT_ACT_OP_STOP) {
		fs->had_rider = true;
	}
}

/* The result of the command in flight. */
static void settle(struct radiant_fan_sink *fs, int64_t now, uint8_t state,
		   uint8_t reason)
{
	/* the command before this one of the same opcode expired too: a fan
	 * that keeps them waiting is not sent one a second */
	bool expired_again = state == RADIANT_ACT_EXPIRED &&
			     fs->st.last_state == RADIANT_ACT_EXPIRED &&
			     fs->st.last_opcode == fs->pend_op;

	fs->pending = false;
	if (!fs->air_copy) {
		/* the answer to the last burst: its window is past */
		fs->air_open = false;
	}
	fs->st.last_opcode = fs->pend_op;
	fs->st.last_state = state;
	fs->st.last_reason = reason;

	if (fs->pend_op == RADIANT_ACT_OP_REQUEST_CONTROL) {
		fs->backoff_ms = 0u; /* it answered */
		if (state <= RADIANT_ACT_COMPLETED) {
			fs->controlling = true;
			fs->had_control = true;
			fs->rc_refused = false;
		} else if ((state == RADIANT_ACT_FAILED &&
			    reason == RADIANT_ACT_R_RESTART) ||
			   state == RADIANT_ACT_EXPIRED) {
			/* a restart, or a burst that came too late: not a
			 * refusal. Request Control goes again at once (bench
			 * 2026-12-21, B5: *expired* taken as a refusal held it
			 * back 30 s, twice, and the fan stopped by rule) */
			if (expired_again) {
				back_off(fs, now);
			}
		} else {
			fs->rc_refused = true;
			fs->rc_refused_ms = now;
			fs->had_control = false;
		}
		return;
	}
	if (!is_speed_op(fs->pend_op)) {
		return;
	}
	switch (state) {
	case RADIANT_ACT_ACCEPTED:
	case RADIANT_ACT_PENDING:
	case RADIANT_ACT_EXECUTING:
	case RADIANT_ACT_COMPLETED:
		/* Taken. A procedure the fan's own controls later supersede
		 * is page 1's business (override), not a reason to resend. */
		fs->sent = fs->pend_value;
		fs->refused = -1;
		break;
	case RADIANT_ACT_SUPERSEDED:
		/* Answered superseded before it was taken: only the fan's own
		 * controls supersede the bridge's slot, so it is not the speed
		 * the fan holds. Assert the target again; page 1's override,
		 * if the fan shows one, holds the sink meanwhile. */
		fs->sent = -1;
		fs->refused = -1;
		break;
	case RADIANT_ACT_BLOCKED:
		if (reason == RADIANT_ACT_R_OVERRIDDEN) {
			/* 12.3: the fan's own controls hold it. Wait; the
			 * override ends on a page 1 newer than this refusal. */
			fs->overridden = true;
			fs->overridden_ms = now;
			fs->ov_by_refusal = true;
			fs->ov_have_seq = fs->have_p1_seq;
			fs->ov_seq = fs->p1_seq;
			fs->sent = -1;
			if (fs->pend_op == RADIANT_ACT_OP_STOP) {
				/* STOP is obeyed through an override (12.5);
				 * a fan that blocks it anyway is asked again,
				 * backing off */
				stop_owed(fs);
				back_off(fs, now);
				return;
			}
			break;
		}
		refused(fs);
		break;
	case RADIANT_ACT_EXPIRED:
		/* Heard, too late to run: it ran nothing, so it goes again at
		 * once, and the minimum interval runs from the command before
		 * it (bench 2026-12-21, B5: each *expired* backed off 10 s,
		 * then 20 s, the fan at 0 % meanwhile). */
		fs->sent = -1;
		stop_owed(fs);
		if (!expired_again) {
			fs->have_cmd = fs->prev_have_cmd;
			fs->last_cmd_ms = fs->prev_cmd_ms;
		}
		break;
	case RADIANT_ACT_REJECTED:
		if (reason == RADIANT_ACT_R_STALE_SESSION) {
			/* no Request Control in this session after all: never
			 * ran */
			fs->controlling = false;
			fs->had_control = false;
			fs->sent = -1;
			stop_owed(fs);
			break;
		}
		refused(fs);
		break;
	case RADIANT_ACT_FAILED:
		if (reason == RADIANT_ACT_R_RESTART) {
			/* the new session is sync_session()'s */
			fs->sent = -1;
			stop_owed(fs);
			break;
		}
		refused(fs);
		break;
	default:
		/* cancelled, expired, partial: unknown where it stands, and
		 * not a reason to answer at the full rate */
		fs->sent = -1;
		back_off(fs, now);
		return;
	}
	fs->backoff_ms = 0u; /* a real answer */
}

/* A result the controller holds for the command in flight. */
static void check_pending(struct radiant_fan_sink *fs, int64_t now)
{
	uint8_t state;
	uint8_t reason;

	if (!fs->pending ||
	    !radiant_act_ctl_result(fs->ctl, fs->pend_counter, &state,
				    &reason)) {
		return;
	}
	settle(fs, now, state, reason);
}

/* A new session of the fan (a restart, a sleep that lost its RAM): Request
 * Control again, and what the fan held is unknown. The command in flight
 * belongs to the old session: dropped (a STOP stays owed), and its target
 * goes again after Request Control, as a new command. */
static void sync_session(struct radiant_fan_sink *fs)
{
	if (!fs->ctl->have_session) {
		return;
	}
	if (fs->have_sid && fs->sid == fs->ctl->session_id) {
		return;
	}
	if (fs->have_sid && fs->pending) {
		fs->pending = false;
		stop_owed(fs);
	}
	fs->have_sid = true;
	fs->sid = fs->ctl->session_id;
	forget_fan_state(fs);
}

/* A tagged answer shows the fan took `counter` (on this slot, the sink's or
 * the application's: either keeps the fan's timer). The fan's communication
 * loss runs from the last command it took; that command was first sent no
 * later, and this answer comes no sooner than the next one taken. So two
 * taken commands first sent T or more apart may have let T pass at the fan
 * - it stopped by rule - though page 1 never showed it: the next command
 * taken clears *at fallback* at once, perhaps before any page 1 goes (bench
 * 2026-12-21, B5: the fan at 0 % from 100 % at run time 437 s, the sink
 * holding "sent 100"). The target goes again; a fan still at it completes
 * it as *already there*. */
static void fan_took(struct radiant_fan_sink *fs, int64_t now, uint32_t counter)
{
	int64_t t0 = -1;

	if (counter == fs->ka_counter) {
		fs->ka_out = false;
	}
	for (size_t i = 0; i < RADIANT_ACT_CTL_PROCS; i++) {
		const struct radiant_act_ctl_proc *p = &fs->ctl->procs[i];

		if (p->used && p->counter == counter) {
			t0 = p->t0_ms;
		}
	}
	if (t0 < 0 || (fs->have_took && counter <= fs->took_counter)) {
		return; /* unknown, or a later answer of one counted */
	}
	/* Only a keep-alive's: a speed command sets the speed itself, and the
	 * application's on a shared controller is not the sink's to undo. */
	if (fs->have_took && counter == fs->ka_counter && fs->comm_safe &&
	    fs->sent > 0 && now - fs->took_ms >= 1000 * (int64_t)fs->comm_t_s) {
		fs->sent = -1;
		fs->st.comm_gaps++;
	}
	fs->have_took = true;
	fs->took_counter = counter;
	fs->took_ms = t0;
}

int radiant_fan_sink_hear(struct radiant_fan_sink *fs, int64_t now_ms,
			  const uint8_t *data, size_t len, uint32_t *counter)
{
	uint32_t got = 0;
	int r;

	if (fs->ctl == NULL) {
		return -ENODEV;
	}
	r = radiant_act_ctl_hear(fs->ctl, now_ms, data, len, &got);
	if (r < 0) {
		return r;
	}
	if (r == 1 && counter != NULL) {
		*counter = got;
	}
	fs->heard = true;
	fs->heard_ms = now_ms;
	if (fs->lost) {
		/* Back after a gap: whatever it did meanwhile (a fallback stop
		 * after T, a restart), send the current target again once. */
		fs->lost = false;
		fs->sent = -1;
	}
	sync_session(fs);
	if (data[0] == RADIANT_ACT_PAGE_STATE && len >= 8u) {
		bool ov = (data[FAN_P1_STATUS_BYTE] & FAN_P1_OVERRIDE) != 0u;
		bool fb = (data[FAN_P1_STATUS_BYTE] & FAN_P1_FALLBACK) != 0u;
		uint8_t seq = data[1] & 0x0Fu;
		/* An override learned from a refusal ends only on a page 1
		 * newer than the refusal (its SEQ moved on): an older one,
		 * still in flight, would end it at once and the next speed be
		 * refused again, every minimum interval. */
		bool newer;

		if (fs->ov_by_refusal && !fs->ov_have_seq) {
			/* no page 1 heard before the refusal: this one may be
			 * older than it, so it is the reference, not the end */
			fs->ov_have_seq = true;
			fs->ov_seq = seq;
		}
		/* one channel delivers in order: a page 1 whose SEQ moved on
		 * from the one at the refusal was made after it */
		newer = !fs->ov_by_refusal || seq != fs->ov_seq;

		if (ov && !fs->overridden) {
			fs->overridden = true;
			fs->overridden_ms = now_ms;
			fs->ov_by_refusal = false;
		} else if (ov) {
			fs->ov_by_refusal = false; /* page 1 shows it now */
		} else if (fs->overridden && newer) {
			/* the override ended (its timeout, or the rider's
			 * next command): the head unit's loop comes back */
			fs->overridden = false;
			fs->ov_by_refusal = false;
			fs->sent = -1;
		}
		if (fb && !fs->p1_fallback) {
			fs->sent = -1; /* stopped by rule: not our speed */
		}
		fs->p1_override = ov;
		fs->p1_fallback = fb;
		fs->have_p1_seq = true;
		fs->p1_seq = seq;
	}
	if (data[0] == RADIANT_ACT_PAGE_DISCOVERY_2 && len >= 8u &&
	    data[1] == 1u) {
		struct radiant_act_p49 p49;

		if (radiant_act_p49_decode(data, &p49) == 0) {
			fs->comm_known = true;
			fs->comm_safe = p49.policy.comm_loss ==
						RADIANT_ACT_COMM_SAFE_AFTER_T &&
					p49.policy.t_s != 0u &&
					p49.policy.t_s != 0xFFFFu;
			fs->comm_t_s = p49.policy.t_s;
		}
		/* a keep-alive's answer is the page it asked for, tagged */
		if (len == 16u && fs->ka_counter != 0u &&
		    radiant_act_ctl_tagged(fs->ctl, fs->ka_counter, data)) {
			fan_took(fs, now_ms, fs->ka_counter);
		}
	}
	if (r == 1) {
		fan_took(fs, now_ms, got);
	}
	check_pending(fs, now_ms);
	return r;
}

static void retransmit(struct radiant_fan_sink *fs, int64_t now)
{
	uint8_t burst[24];
	int r;

	if (now - fs->pend_last_tx_ms < RADIANT_FAN_SINK_RETRY_MS) {
		return;
	}
	r = radiant_act_ctl_retransmit(fs->ctl, now, fs->pend_counter, burst);
	if (r == 0) {
		fs->pend_last_tx_ms = now;
		if (!fs->lost) {
			fs->st.retries++;
			send_burst(fs, now, burst);
			fs->air_copy = true;
		}
		return;
	}
	/* Given up (2.52 s), or retired by a resend under a new session: the
	 * fan's answer never came, and nothing is known about it. Perhaps it
	 * dropped the session, so control is taken again before the next
	 * command; and the next waits, doubling each time nothing answers, so
	 * a fan that is heard but does not hear us is not sent a burst train
	 * every 2.5 s. */
	fs->pending = false;
	fs->sent = -1;
	fs->controlling = false;
	if (fs->pend_op == RADIANT_ACT_OP_STOP) {
		fs->had_rider = true; /* the STOP is still owed */
	}
	back_off(fs, now);
}

static bool rate_ok(const struct radiant_fan_sink *fs, int64_t now)
{
	return !fs->have_cmd ||
	       now - fs->last_cmd_ms >= (int64_t)fs->cfg.min_interval_ms;
}

/* Owner ruling 2026-12-19: a head unit's commands keep the fan's
 * communication-loss timer alive. A fan with *safe position after T* (page 49)
 * stops by rule after T without one, and the sink sends only on a change; so
 * while a rider is there it sends a Query of page 49 subpage 1 (no motion,
 * nothing the fan records) whenever nothing else went out for T/6. Its answer
 * is the policy itself, heard like any page 49: the rotation carries subpage 1
 * only every few minutes, so until it is known the query asks for it every
 * RADIANT_FAN_SINK_POLICY_ASK_MS. Not waited for (a speed command due goes
 * ahead of it), but copied until its tagged answer is heard. */
static void keep_alive(struct radiant_fan_sink *fs, int64_t now, int16_t target)
{
	struct radiant_act_p70 q = {
		.command_type = RADIANT_ACT_REQ_DATA_PAGE,
		.serial = 0xFFFFu,
		.descriptor_1 = 1u, /* subpage 1: communication loss */
		.descriptor_2 = 0xFFu,
		.page = RADIANT_ACT_PAGE_DISCOVERY_2,
		.times = 1u,
	};
	uint8_t page[8];
	uint8_t body[8];
	uint8_t burst[24];
	uint32_t counter;
	uint32_t every;

	if ((fs->comm_known && !fs->comm_safe) || !fs->had_control ||
	    target < 0) {
		return;
	}
	if (fs->ka_out) {
		/* Its answer not heard: a copy under the same counter, as a
		 * command's, until 2.52 s. A copy of one the fan took is
		 * answered from its result; one it never took keeps its timer
		 * as the first would have (bench 2026-12-21, B5: 27 of 60
		 * bursts broken, and a keep-alive sent once). */
		if (now - fs->ka_tx_ms < RADIANT_FAN_SINK_RETRY_MS) {
			return;
		}
		if (radiant_act_ctl_retransmit(fs->ctl, now, fs->ka_counter,
					       burst) == 0) {
			fs->ka_tx_ms = now;
			fs->st.retries++;
			send_burst(fs, now, burst);
			return;
		}
		fs->ka_out = false;
	}
	if (!fs->comm_known) {
		every = RADIANT_FAN_SINK_POLICY_ASK_MS;
	} else {
		every = (uint32_t)fs->comm_t_s * 1000u /
			RADIANT_FAN_SINK_KEEPALIVE_DIV;
		if (every < RADIANT_FAN_SINK_KEEPALIVE_MIN_MS) {
			every = RADIANT_FAN_SINK_KEEPALIVE_MIN_MS;
		}
	}
	if (fs->have_tx && now - fs->last_tx_ms < (int64_t)every) {
		return;
	}
	if (radiant_act_p70_encode(&q, page) != 0) {
		return;
	}
	body[0] = RADIANT_ACT_OP_QUERY;
	memcpy(&body[1], &page[1], 7);
	if (radiant_act_ctl_command(fs->ctl, now, body, sizeof(body),
				    RADIANT_FAN_SINK_MAX_AGE_CODE, burst,
				    &counter) != 0) {
		return;
	}
	fs->own[fs->own_i] = counter;
	fs->own_i = (uint8_t)((fs->own_i + 1u) % RADIANT_FAN_SINK_OWN);
	fs->have_tx = true;
	fs->last_tx_ms = now;
	fs->ka_out = true;
	fs->ka_counter = counter;
	fs->ka_tx_ms = now;
	fs->st.keepalives++;
	send_burst(fs, now, burst);
}

void radiant_fan_sink_tick(struct radiant_fan_sink *fs, int64_t now_ms,
			   uint8_t level)
{
	int16_t target;
	bool stop_due;
	bool speed_due;

	if (fs->ctl == NULL) {
		return;
	}
	if (level >= RADIANT_FAN_LEVELS) {
		level = RADIANT_FAN_LEVEL_NONE;
	}
	fs->level = level;
	target = level == RADIANT_FAN_LEVEL_NONE ? -1
						 : (int16_t)fs->cfg.speed[level];
	if (level != RADIANT_FAN_LEVEL_NONE) {
		fs->had_rider = true;
		fs->absent = false;
	} else if (!fs->absent) {
		fs->absent = true;
		fs->absent_ms = now_ms;
	}
	if (fs->heard && !fs->lost &&
	    now_ms - fs->heard_ms >= RADIANT_FAN_SINK_LOST_MS) {
		fs->lost = true;
	}
	sync_session(fs);
	check_pending(fs, now_ms);
	if (fs->pending) {
		retransmit(fs, now_ms);
		return; /* one command at a time */
	}
	if (!fs->heard || fs->lost || !fs->ctl->have_session) {
		return;
	}
	if (fs->air_open && now_ms - fs->air_ms < RADIANT_FAN_SINK_RETRY_MS) {
		/* an answer to the last burst may still come, in the fan's next
		 * message: a burst of ours there would break it */
		return;
	}
	if (now_ms < fs->hold_until_ms) {
		/* A given-up command's hold holds back commands, not the
		 * fan's timer: with nothing sent for T the fan stops by rule
		 * (bench 2026-12-21, B5: a 10 s hold, then Request Control
		 * held back, and the fan fell back in zone 3). */
		keep_alive(fs, now_ms, target);
		return;
	}
	if (fs->overridden && !fs->p1_override &&
	    now_ms - fs->overridden_ms >= RADIANT_FAN_SINK_OVERRIDE_RETRY_MS) {
		/* refused as overridden, and no page 1 heard saying so: try
		 * once more */
		fs->overridden = false;
		fs->sent = -1;
	}

	/* 12.6: activity ended - no strap worn for T - so STOP, once. STOP is
	 * obeyed during an override too (12.5), which is the point: the rider
	 * has gone. */
	stop_due = target < 0 && fs->had_rider && fs->absent &&
		   now_ms - fs->absent_ms >= (int64_t)fs->cfg.stop_after_ms;
	speed_due = target >= 0 && !fs->overridden && target != fs->sent &&
		    target != fs->refused;
	if ((!stop_due && !speed_due) || !rate_ok(fs, now_ms)) {
		keep_alive(fs, now_ms, target);
		return;
	}
	if (!fs->controlling) {
		if (fs->rc_refused &&
		    now_ms - fs->rc_refused_ms < RADIANT_FAN_SINK_RC_BACKOFF_MS) {
			return;
		}
		(void)command(fs, now_ms, RC_BODY, sizeof(RC_BODY), -1);
		return;
	}
	if (stop_due) {
		const uint8_t body[2] = { RADIANT_ACT_OP_STOP,
					  RADIANT_FAN_REASON_OTHER };
		bool had = fs->have_cmd;
		int64_t was = fs->last_cmd_ms;

		if (command(fs, now_ms, body, sizeof(body), 0)) {
			fs->prev_have_cmd = had;
			fs->prev_cmd_ms = was;
			fs->had_rider = false;
			fs->have_cmd = true;
			fs->last_cmd_ms = now_ms;
			fs->st.commands++;
		}
		return;
	}
	{
		/* SET_SPEED is the common MOVE_TO (12.15): percent, reason. */
		const uint8_t body[3] = { RADIANT_ACT_OP_MOVE_TO, (uint8_t)target,
					  RADIANT_FAN_REASON_PHYSIOLOGY };
		bool had = fs->have_cmd;
		int64_t was = fs->last_cmd_ms;

		if (command(fs, now_ms, body, sizeof(body), target)) {
			fs->prev_have_cmd = had;
			fs->prev_cmd_ms = was;
			fs->have_cmd = true;
			fs->last_cmd_ms = now_ms;
			fs->st.commands++;
		}
	}
}

void radiant_fan_sink_get_status(const struct radiant_fan_sink *fs,
				 struct radiant_fan_sink_status *out)
{
	*out = fs->st;
	out->attached = fs->ctl != NULL;
	out->controlling = fs->controlling;
	out->fan_heard = fs->heard && !fs->lost;
	out->overridden = fs->overridden;
	out->level = fs->level;
	out->target = fs->level == RADIANT_FAN_LEVEL_NONE
			      ? -1
			      : (int16_t)fs->cfg.speed[fs->level];
	out->sent = fs->sent;
}

/* ── The bus sink (CONFIG_RADIANT_BRIDGE_FAN_SINK) ──────────────────────── */

#if defined(CONFIG_RADIANT_BRIDGE_FAN_SINK)

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <radiant/radiant_binding.h>
#include <radiant/radiant_bridge.h>
#include <radiant/radiant_rules.h>

#define IN_BITS 4u
BUILD_ASSERT(RADIANT_BINDING_MAX * IN_BITS <= 32u,
	     "the rule inputs are one atomic_t");

/* RADIANT_FAN_IN_* of every source, IN_BITS each. Written by the pump thread
 * (publish), read by whoever runs the instance: one word, no lock. */
static atomic_t inputs;

static K_MUTEX_DEFINE(lock);
static struct radiant_fan_sink inst;
static bool inst_ready;

static void ready_locked(void)
{
	if (!inst_ready) {
		radiant_fan_sink_init(&inst, NULL);
		inst_ready = true;
	}
}

static uint8_t input_bit(uint8_t field_id)
{
	switch (field_id) {
	case RADIANT_RULE_FIELD_WORN:
		return RADIANT_FAN_IN_WORN;
	case RADIANT_RULE_FIELD_AT_REST:
		return RADIANT_FAN_IN_REST;
	case RADIANT_RULE_FIELD_ZONE2:
		return RADIANT_FAN_IN_ZONE2;
	case RADIANT_RULE_FIELD_ZONE3:
		return RADIANT_FAN_IN_ZONE3;
	default:
		return 0u;
	}
}

static bool fan_want(const struct radiant_sample *s)
{
	/* Only radiant_rules.c's own outputs: DERIVED occupancy on a bound
	 * source's index. The source's raw samples are the rule's business. */
	return (s->flags & RADIANT_SAMPLE_DERIVED) != 0u &&
	       s->field_type == RADIANT_FIELD_OCCUPANCY &&
	       s->source < RADIANT_BINDING_MAX && input_bit(s->field_id) != 0u;
}

static void fan_publish(const struct radiant_sample *s)
{
	uint8_t bit;
	atomic_val_t mask;

	if (!fan_want(s)) {
		return; /* a caller that skipped want() (the tests) */
	}
	bit = input_bit(s->field_id);
	mask = (atomic_val_t)bit << (s->source * IN_BITS);
	if (s->raw != 0) {
		(void)atomic_or(&inputs, mask);
	} else {
		(void)atomic_and(&inputs, ~mask);
	}
}

static void fan_binding_changed(uint32_t source, const struct radiant_binding *b)
{
	ARG_UNUSED(b);
	if (source < RADIANT_BINDING_MAX) {
		/* radiant_rules.c starts the source afresh too */
		(void)atomic_and(&inputs, ~((atomic_val_t)0xFu
					    << (source * IN_BITS)));
	}
}

RADIANT_SINK_DEFINE(radiant_fan_sink, fan_want, fan_publish,
		    fan_binding_changed);

static uint8_t level_of(uint32_t source, atomic_val_t all)
{
	uint8_t in = (uint8_t)((all >> (source * IN_BITS)) & 0xFu);

	return radiant_fan_sink_level(in);
}

uint8_t radiant_fan_sink_input_level(void)
{
	atomic_val_t all = atomic_get(&inputs);
	uint32_t source;
	uint8_t best = RADIANT_FAN_LEVEL_NONE;

	k_mutex_lock(&lock, K_FOREVER);
	ready_locked();
	source = inst.cfg.source;
	k_mutex_unlock(&lock);

	if (source != RADIANT_FAN_SINK_ANY_SOURCE) {
		return source < RADIANT_BINDING_MAX ? level_of(source, all)
						    : RADIANT_FAN_LEVEL_NONE;
	}
	for (uint32_t i = 0u; i < RADIANT_BINDING_MAX; i++) {
		uint8_t l = level_of(i, all);

		if (l != RADIANT_FAN_LEVEL_NONE &&
		    (best == RADIANT_FAN_LEVEL_NONE || l > best)) {
			best = l;
		}
	}
	return best;
}

void radiant_fan_sink_attach_ctl(struct radiant_act_ctl *ctl,
				 const struct radiant_fan_sink_io *io)
{
	k_mutex_lock(&lock, K_FOREVER);
	ready_locked();
	radiant_fan_sink_attach(&inst, ctl, io);
	k_mutex_unlock(&lock);
}

void radiant_fan_sink_detach_ctl(void)
{
	k_mutex_lock(&lock, K_FOREVER);
	ready_locked();
	radiant_fan_sink_detach(&inst);
	k_mutex_unlock(&lock);
}

int radiant_fan_sink_heard(int64_t now_ms, const uint8_t *data, size_t len,
			   uint32_t *counter)
{
	int r;

	k_mutex_lock(&lock, K_FOREVER);
	ready_locked();
	r = radiant_fan_sink_hear(&inst, now_ms, data, len, counter);
	k_mutex_unlock(&lock);
	return r;
}

void radiant_fan_sink_run(int64_t now_ms)
{
	uint8_t level = radiant_fan_sink_input_level();

	k_mutex_lock(&lock, K_FOREVER);
	ready_locked();
	radiant_fan_sink_tick(&inst, now_ms, level);
	k_mutex_unlock(&lock);
}

void radiant_fan_sink_status_now(struct radiant_fan_sink_status *out)
{
	k_mutex_lock(&lock, K_FOREVER);
	ready_locked();
	radiant_fan_sink_get_status(&inst, out);
	k_mutex_unlock(&lock);
}

void radiant_fan_sink_reset(void)
{
	k_mutex_lock(&lock, K_FOREVER);
	(void)atomic_set(&inputs, 0);
	/* the controller gets its own io back first: init would zero the
	 * application's io the sink holds while the controller still points
	 * here (its persist hook lost) */
	if (inst_ready) {
		radiant_fan_sink_detach(&inst);
	}
	radiant_fan_sink_init(&inst, NULL);
	inst_ready = true;
	k_mutex_unlock(&lock);
}

#endif /* CONFIG_RADIANT_BRIDGE_FAN_SINK */
