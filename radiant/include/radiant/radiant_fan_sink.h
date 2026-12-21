/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_fan_sink.h - the bridge's RadiANT fan sink: the rule evaluator's
 * heart-rate zones drive a fan of the Equipment Component Service (kind 8,
 * device type 0x62) as an ordinary head-unit controller
 * (docs/radiant-bridge.md section 8.4a; docs/radiant-future-components.md
 * section 12.2).
 *
 * Provenance: this project's own specification. No ANT+ document was read.
 *
 * WHAT IT IS. A bus sink (CONFIG_RADIANT_BRIDGE_FAN_SINK) that reads the
 * DERIVED occupancy outputs radiant_rules.c posts - Worn, At Rest, Zone 2,
 * Zone 3 - turns them into one speed, and sends that speed to the fan through
 * a radiant_act_controller slot the application paired with the head-unit
 * role. The Matter fan of section 8.4a is a different fan and a different
 * sink; nothing here touches it.
 *
 * THE RULE. The highest level any worn strap reaches (or the one source
 * named in the configuration) picks a speed:
 *
 *   no strap worn      -> nothing sent; STOP after T (below)
 *   worn, at rest      -> speed[RADIANT_FAN_LEVEL_REST]   (default 0 %)
 *   worn, below zone 2 -> speed[RADIANT_FAN_LEVEL_EASY]   (default 30 %)
 *   zone 2             -> speed[RADIANT_FAN_LEVEL_ZONE2]  (default 60 %)
 *   zone 3             -> speed[RADIANT_FAN_LEVEL_ZONE3]  (default 100 %)
 *
 * WHAT IT SENDS, and the rules it keeps (future-components 12.2-12.6 and
 * the actuator common model, sections 8, 9 and 12.7):
 *   - Request Control first in every session of the fan (description
 *     revision 0xFF: none; battery 0xFD: the bridge has none).
 *   - SET_SPEED (MOVE_TO 0x28) with the command reason 0x25: class 2,
 *     external automation, detail 5, physiology. Only when the target
 *     changes, never per sample, and no closer together than the minimum
 *     interval: a target that moves inside the interval is sent once, as its
 *     newest value, when the interval ends. The fan rounds a stepped or
 *     floored target up (12.3); the sink sends the percentage and never
 *     compares it with the rounded value the fan reports.
 *   - The fan's own controls override a head unit (12.3). A SET_SPEED
 *     answered *blocked: overridden*, or page 1 showing *operator override*,
 *     stops the sink: it sends nothing until page 1 shows the override has
 *     ended (the fan's override timeout, 10 min by default), and then sends
 *     the target it holds now, once. Refused as overridden with no page 1
 *     showing the override, it tries again once after
 *     RADIANT_FAN_SINK_OVERRIDE_RETRY_MS.
 *   - Any other refusal (battery, fault, mode, ...) is not repeated: the
 *     same target is not sent again until it changes or the fan's session
 *     does. A SET_SPEED answered *superseded* (only the fan's own controls
 *     supersede the bridge's slot) is asserted again; page 1's override
 *     then holds the sink as above. An override learned from a refusal ends
 *     only on a page 1 newer than the refusal (its SEQ moved on).
 *   - Stop after T (12.6: "a head unit or app that drives a fan sends STOP
 *     when its activity ends"): once no strap has been worn for T - the
 *     strap was taken off, or went off the air, which radiant_rules.c turns
 *     into Worn false at once - the sink sends STOP (0x05, reason 0x20:
 *     external automation, other), once. Only after it has driven the fan
 *     for a rider: a bridge that boots with nobody there leaves alone a fan
 *     someone switched on by hand. A STOP the fan never ran (given up, lost
 *     to a restart or a new session, refused *stale session*, or blocked as
 *     overridden) is owed again; a STOP refused otherwise is not repeated,
 *     and never stops a later target of 0 % from being sent.
 *   - Keep-alive (owner ruling 2026-12-19: any controller whose role may
 *     command motion keeps the fan's communication-loss timer alive). A fan
 *     that declares *safe position after T* on page 49 stops by rule when
 *     nothing comes from its controllers for T, and the sink sends only on a
 *     change; so while a strap is worn and the sink holds control it sends a
 *     Query of page 49 subpage 1 (no motion, no record, nothing a fan does
 *     differently) whenever nothing else has gone out for T/6 (at least 250 ms),
 *     the hold after a given-up command included.
 *     The fan stays at its zone speed. The query's answer is the policy
 *     itself: until one is heard (page 49 subpage 1 comes only every few
 *     minutes in the rotation) the sink asks every
 *     RADIANT_FAN_SINK_POLICY_ASK_MS. A fan that holds on communication loss
 *     is sent no keep-alive. A keep-alive is copied, as a command is, until
 *     its tagged answer is heard (bench 2026-12-21, B5: with copies never
 *     sent, two keep-alives lost in a row let T pass; the fan stopped by
 *     rule, the third cleared *at fallback* before any page 1 showed it,
 *     and the sink held "sent 100" over a stopped fan). And whenever two
 *     commands the fan is known to have taken (tagged answers) were first
 *     sent T or more apart, the fan may have stopped by rule unseen: the
 *     target goes again (a fan already there completes it as *already*).
 *   - A command is retransmitted every RADIANT_FAN_SINK_RETRY_MS until the
 *     fan answers it (any tagged page 33) or the controller gives it up at
 *     2.52 s, and no burst of the sink's goes out within that time of one
 *     whose answer has not come (the fan's answer window is left clear);
 *     after one given up the next waits the minimum interval,
 *     doubling while nothing answers (to RADIANT_FAN_SINK_BACKOFF_MAX_MS),
 *     and starts with Request Control. Every command carries the maximum
 *     age RADIANT_FAN_SINK_MAX_AGE_CODE (2.56 s), so the last copy can still
 *     run. One answered *expired* ran nothing and goes again at once (a
 *     second in a row waits the minimum interval); Request Control answered
 *     *expired* is no refusal. A fan unheard for RADIANT_FAN_SINK_LOST_MS is lost: nothing is
 *     sent until it is heard again, and then its current target is sent
 *     again once (after a fallback stop, or a restart's Request Control).
 *   - A new session of the fan: the command in flight is dropped, Request
 *     Control goes first, and then the target that holds then, as a new
 *     command. The controller's own resend of a sink command after
 *     *rejected: stale session* is never sent (it would repeat that target
 *     or send a stale one); a resend of the application's commands on a
 *     shared controller goes out through io as before.
 *
 * THE APPLICATION'S PART. The sink owns no radio and no keys. The
 * application pairs the fan (head-unit role), keeps its struct
 * radiant_act_ctl (K_slot, the counter blocks), opens the fan's channel, and:
 *   - radiant_fan_sink_attach() once the controller is initialised;
 *   - radiant_fan_sink_heard() with every page it receives from the fan, IN
 *     PLACE OF radiant_act_ctl_hear() (the sink calls it, once; the return
 *     value and counter are that call's, for the application's own
 *     commands on the same controller);
 *   - radiant_fan_sink_run() once a channel period or so;
 *   - sends each 24-byte burst io.send is given as a page 32 burst.
 *
 * The struct API below is kernel-free and takes the time as milliseconds;
 * the native_sim tests drive it directly. The radiant_fan_sink_* calls with
 * no struct are the bus sink's one instance, behind a mutex: thread context
 * only, and io.send and the controller's persist hook run with it held, so
 * they must not block for long or call back into the sink.
 */
#ifndef RADIANT_FAN_SINK_H_
#define RADIANT_FAN_SINK_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_act_controller.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Levels, the index of radiant_fan_sink_cfg.speed. */
#define RADIANT_FAN_LEVEL_NONE  0xFFu /* no strap worn: no target */
#define RADIANT_FAN_LEVEL_REST  0u
#define RADIANT_FAN_LEVEL_EASY  1u
#define RADIANT_FAN_LEVEL_ZONE2 2u
#define RADIANT_FAN_LEVEL_ZONE3 3u
#define RADIANT_FAN_LEVELS      4u

/* Command reasons (actuator 12.7): class << 4 | detail. */
#define RADIANT_FAN_REASON_PHYSIOLOGY 0x25u /* external automation, physiology */
#define RADIANT_FAN_REASON_OTHER      0x20u /* external automation, other */

/* Any source: the highest level over every source. */
#define RADIANT_FAN_SINK_ANY_SOURCE 0xFFFFFFFFu

/* Timing that is not configuration. */
/* A command's copy, and any burst of the sink's after one whose answer has
 * not come, waits this long after the last burst. The fan sends a tagged
 * answer once, in its next message (one fan period, 250 ms, after the
 * burst it answers), and a burst of ours in that same window breaks both:
 * the answer is lost for good and the copy never reaches the fan, so copies
 * one period apart never let an answer through (bench 2026-12-21, B5:
 * 6 commands ran at the fan, 64 bursts broken, no answer heard). Four fan
 * periods, the controller's ask gap (RADIANT_ACT_CTL_ASK_GAP_MS): copies
 * at 0, 1 and 2 s inside the 2.52 s a burst can carry. */
#define RADIANT_FAN_SINK_RETRY_MS          1000
#define RADIANT_FAN_SINK_LOST_MS           5000  /* 20 fan periods unheard */
#define RADIANT_FAN_SINK_RC_BACKOFF_MS     30000 /* a refused Request Control */
/* An unanswered command waits the minimum interval, doubling to this. */
#define RADIANT_FAN_SINK_BACKOFF_MAX_MS    300000
/* The maximum age code of every command the sink sends (actuator 14.1):
 * 10 ms x 2^8 = 2.56 s, past the last copy at 2 s (copies stop at 2.52 s).
 * With code 0 the fan's default applies, 1 s for the reference fan: a copy
 * a second or more after the first arrives *expired* and runs nothing, so a
 * command whose first burst broke could never run (bench 2026-12-21, B5:
 * Request Control and SET_SPEED answered *expired* again and again, 44 %
 * of the bridge's bursts broken). A fan speed 2.5 s late is not a wrong
 * one. */
#define RADIANT_FAN_SINK_MAX_AGE_CODE      9
/* The keep-alive of a fan with *safe position after T*: every T / this,
 * and never more often than RADIANT_FAN_SINK_KEEPALIVE_MIN_MS. Five
 * keep-alives (fifteen bursts with their copies) must all break before T
 * passes; at T/3 six did, and on a link losing 44 % of its bursts in runs
 * that happened in a 20-minute ride (bench 2026-12-21, B5 b5_s1d). */
#define RADIANT_FAN_SINK_KEEPALIVE_DIV     6
#define RADIANT_FAN_SINK_KEEPALIVE_MIN_MS  250   /* one fan period */
/* The policy not yet heard: the keep-alive query asks for it this often. */
#define RADIANT_FAN_SINK_POLICY_ASK_MS     5000
/* The sink's own recent counters, to tell its resends from the app's. */
#define RADIANT_FAN_SINK_OWN               4
/* The fan's override timeout (12.3, 600 s by default) and a margin: when no
 * page 1 tells the sink the override ended. */
#define RADIANT_FAN_SINK_OVERRIDE_RETRY_MS 630000

/* The derived inputs of one source, as bits (radiant_fan_sink_level()). */
#define RADIANT_FAN_IN_WORN  0x1u
#define RADIANT_FAN_IN_REST  0x2u
#define RADIANT_FAN_IN_ZONE2 0x4u
#define RADIANT_FAN_IN_ZONE3 0x8u

struct radiant_fan_sink_cfg {
	uint8_t speed[RADIANT_FAN_LEVELS]; /* %, 0-100 */
	uint32_t min_interval_ms;          /* between two speed commands */
	uint32_t stop_after_ms;            /* T: no strap worn, then STOP */
	uint32_t source;                   /* RADIANT_FAN_SINK_ANY_SOURCE or one */
};

struct radiant_fan_sink_io {
	void *user;
	/* Send a page 32 burst to the fan (the application's channel). */
	void (*send)(void *user, const uint8_t burst[24]);
};

/* What the sink last did, for a status line or MQTT. */
struct radiant_fan_sink_status {
	bool attached;
	bool controlling;      /* Request Control completed in this session */
	bool fan_heard;        /* heard within RADIANT_FAN_SINK_LOST_MS */
	bool overridden;       /* waiting for the fan's own controls to let go */
	uint8_t level;         /* RADIANT_FAN_LEVEL_* */
	int16_t target;        /* the rule's speed now, -1 none */
	int16_t sent;          /* the speed last accepted by the fan, -1 none */
	uint8_t last_opcode;   /* of the last command answered */
	uint8_t last_state;    /* its result (enum radiant_act_state) */
	uint8_t last_reason;
	uint32_t commands;     /* speed and stop commands sent (not retries) */
	uint32_t retries;
	uint32_t keepalives;   /* page 49 queries sent to keep the fan's timer */
	/* T or more between two commands the fan is known to have taken: it
	 * may have stopped by rule unseen, so the target went again */
	uint32_t comm_gaps;
};

struct radiant_fan_sink {
	struct radiant_fan_sink_cfg cfg;
	struct radiant_act_ctl *ctl;
	struct radiant_fan_sink_io io;
	struct radiant_act_ctl_io app_io; /* the controller's, before attach */

	bool have_sid;
	uint32_t sid;            /* the session the sink last acted in */
	bool controlling;
	/* control was taken in this session and not refused or lost to a
	 * stale session since: the keep-alive goes on while a given-up
	 * command's hold and the Request Control after it run */
	bool had_control;
	bool rc_refused;
	int64_t rc_refused_ms;

	/* the command in flight: one at a time */
	bool pending;
	uint32_t pend_counter;
	uint8_t pend_op;
	int16_t pend_value;      /* speed, 0 for STOP */
	int64_t pend_last_tx_ms;
	bool pend_answered;
	uint32_t own[RADIANT_FAN_SINK_OWN]; /* the sink's newest counters */
	uint8_t own_i;

	uint32_t backoff_ms;     /* after an unanswered command, 0 none */
	int64_t hold_until_ms;

	bool have_cmd;
	int64_t last_cmd_ms;     /* the last speed or stop command first sent */
	bool prev_have_cmd;      /* the two before it: back when it expired */
	int64_t prev_cmd_ms;
	int16_t sent;            /* the speed the fan took, -1 unknown */
	int16_t refused;         /* a speed refused (not overridden), -1 none */

	bool overridden;
	int64_t overridden_ms;
	bool ov_by_refusal;      /* learned from *blocked: overridden* */
	bool ov_have_seq;
	uint8_t ov_seq;          /* page 1's SEQ when that refusal came */
	bool p1_override;        /* page 1 byte 4 bit 4, as last heard */
	bool p1_fallback;        /* bit 5 */
	bool have_p1_seq;
	uint8_t p1_seq;          /* byte 1 bits 0-3, as last heard */

	/* page 49 subpage 1: the fan's communication-loss behaviour */
	bool comm_known;         /* heard since attach */
	bool comm_safe;          /* *safe position after T* */
	uint16_t comm_t_s;
	bool have_tx;
	int64_t last_tx_ms;      /* the last command first sent, any kind */
	/* the keep-alive whose answer has not been heard: copies of it */
	bool ka_out;
	uint32_t ka_counter;
	int64_t ka_tx_ms;        /* its last copy */
	/* the newest command a tagged answer shows the fan took, and when it
	 * was first sent: no later than the fan took it */
	bool have_took;
	uint32_t took_counter;
	int64_t took_ms;
	/* the last burst of any kind (a copy too), and whether its answer may
	 * still be on its way: the next burst leaves that window clear */
	int64_t air_ms;
	bool air_open;
	bool air_copy;           /* that burst a copy: an answer heard may be
				  * the first one's, the copy's still to come */

	bool heard;
	int64_t heard_ms;
	bool lost;

	uint8_t level;
	bool had_rider;          /* a rider since the last STOP */
	bool absent;
	int64_t absent_ms;       /* when the last strap stopped being worn */

	struct radiant_fan_sink_status st;
};

/* The Kconfig defaults (or the documented ones without Kconfig). */
void radiant_fan_sink_cfg_defaults(struct radiant_fan_sink_cfg *cfg);

/* The level of one source's inputs (RADIANT_FAN_IN_* bits). */
uint8_t radiant_fan_sink_level(uint8_t inputs);

/* Not on a sink that is attached: detach it first (init zeroes the
 * application's io it holds). */
void radiant_fan_sink_init(struct radiant_fan_sink *fs,
			   const struct radiant_fan_sink_cfg *cfg);
/* Drive the fan behind `ctl` (paired with the head-unit role, initialised by
 * the application). The controller's io is taken over while attached: a
 * resend after a stale session goes out through `io`, and io.persist still
 * reaches the application's hook with its own user pointer. Detach gives
 * the controller its io back. */
void radiant_fan_sink_attach(struct radiant_fan_sink *fs,
			     struct radiant_act_ctl *ctl,
			     const struct radiant_fan_sink_io *io);
void radiant_fan_sink_detach(struct radiant_fan_sink *fs);
/* A page of the fan (8 bytes, or 16 for a tagged one): radiant_act_ctl_hear()
 * once, its return value and counter. */
int radiant_fan_sink_hear(struct radiant_fan_sink *fs, int64_t now_ms,
			  const uint8_t *data, size_t len, uint32_t *counter);
/* Run the rule at `level` (RADIANT_FAN_LEVEL_*): send what is due. */
void radiant_fan_sink_tick(struct radiant_fan_sink *fs, int64_t now_ms,
			   uint8_t level);
void radiant_fan_sink_get_status(const struct radiant_fan_sink *fs,
				 struct radiant_fan_sink_status *out);

/* ── The bus sink's instance (CONFIG_RADIANT_BRIDGE_FAN_SINK) ────────────── */

/* The level the rule outputs give now (the configured source, or the
 * highest over every source). */
uint8_t radiant_fan_sink_input_level(void);
void radiant_fan_sink_attach_ctl(struct radiant_act_ctl *ctl,
				 const struct radiant_fan_sink_io *io);
void radiant_fan_sink_detach_ctl(void);
int radiant_fan_sink_heard(int64_t now_ms, const uint8_t *data, size_t len,
			   uint32_t *counter);
void radiant_fan_sink_run(int64_t now_ms);
void radiant_fan_sink_status_now(struct radiant_fan_sink_status *out);
/* Test hook: the inputs and the instance back to boot. */
void radiant_fan_sink_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_FAN_SINK_H_ */
