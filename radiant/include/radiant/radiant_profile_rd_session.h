/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_rd_session.h - the Running Dynamics session-leader state
 * machines: the HR-RD strap's side (Fig 4-5), the HR-RD display's side
 * (Fig 4-6) and the standalone pod display's side (Fig 4-4), from
 * D00001679 Rev 1.1 section 4.4. The page layouts are radiant_profile_rd.h's.
 *
 * Pure and kernel-free, like the rest of the profile layer: no thread, no
 * timer, no channel. Each machine takes what was heard and the time, and
 * returns one action for the caller to carry out. The caller owns the ANT
 * channels and the clock (milliseconds, any origin, allowed to wrap: every
 * comparison is an unsigned difference).
 *
 * The strap's machine is the one that matters most and the simplest:
 *
 *   closed --valid 0x4A--> open(freq), 30 s for the first ping
 *   open   --0x10-------> open, 10 s to the next ping
 *   open   --0x4B, or a timer runs out--> closed, leader released
 *
 * A page 0x4A heard while a leader is held is ignored, whoever sent it: the
 * first display to ask is the leader (4.2). Page 4 byte [1] reports the
 * frequency enum while open and 0 while closed (_rf_enum()).
 *
 * The two display machines have a PASSIVE mode, which never transmits
 * anything to the sensor: the HR-RD display then only follows page 4 byte
 * [1] to find and receive the RD channel, and the pod display only
 * receives. That is the bridge's default, so it cannot disturb a watch that
 * is the leader.
 */

#ifndef RADIANT_PROFILE_RD_SESSION_H_
#define RADIANT_PROFILE_RD_SESSION_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_profile_rd.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── The HR-RD strap (sensor) ─────────────────────────────────────────── */

enum radiant_profile_rd_session_action {
	RADIANT_PROFILE_RD_SESSION_NONE = 0,
	/* Open the RD master: device type 0x1E, the heart-rate channel's
	 * device number and transmission type, period 8070, on
	 * session.rf_freq. */
	RADIANT_PROFILE_RD_SESSION_OPEN,
	/* Close the RD master. The leader is already released. */
	RADIANT_PROFILE_RD_SESSION_CLOSE,
};

struct radiant_profile_rd_session {
	bool     open;
	bool     pinged;      /* a page 0x10 has arrived since opening */
	uint32_t leader_24;   /* the leader's id from its page 0x4A */
	uint8_t  rf_freq;     /* 3, 39, 61 or 75 while open */
	uint32_t since_ms;    /* when opened, then when last pinged */
};

void radiant_profile_rd_session_init(struct radiant_profile_rd_session *s);

/*
 * A page 0x4A heard on the heart-rate channel. Validated through
 * radiant_profile_rd_decode_open_channel() plus the frequency and period
 * rules (6.9.1): device type 30, one of the four frequencies, period 8070.
 * An invalid command, or any command while a leader is held, returns NONE
 * and changes nothing. A valid one with no leader latches the leader and
 * returns OPEN.
 */
enum radiant_profile_rd_session_action
radiant_profile_rd_session_on_open_cmd(struct radiant_profile_rd_session *s,
				       const uint8_t *body, uint32_t now_ms);

/*
 * A message heard on the RD channel's back channel. Page 0x10 refreshes the
 * ping timer (the caller also hands it to radiant_profile_rd_apply_speed()
 * for the speed) and returns NONE. Page 0x4B returns CLOSE. Anything else,
 * or anything while closed, is NONE.
 */
enum radiant_profile_rd_session_action
radiant_profile_rd_session_on_backchannel(struct radiant_profile_rd_session *s,
					  const uint8_t *body, uint32_t now_ms);

/* Call at least once a second. CLOSE when the first ping has not come
 * within 30 s of opening, or a later one within 10 s of the last. */
enum radiant_profile_rd_session_action
radiant_profile_rd_session_tick(struct radiant_profile_rd_session *s, uint32_t now_ms);

/* End the session from outside (standby, BLE suppression): releases the
 * leader. Returns CLOSE if one was open, NONE otherwise. */
enum radiant_profile_rd_session_action
radiant_profile_rd_session_end(struct radiant_profile_rd_session *s);

/* Page 4 byte [1]: the frequency enum (1-4) while open, 0 while closed. An
 * RD-capable strap reports 0, not 0xFF, while its RD channel is closed. */
uint8_t radiant_profile_rd_session_rf_enum(const struct radiant_profile_rd_session *s);

/*
 * The page 0x4A a strap sends back on request (MD_HRR_002). Open: the
 * leader's id, device type 30, the frequency, period 8070. Closed: leader id
 * 0 ("reset"), device type 30, frequency 0xFF, period 8070 - a display
 * comparing ids then finds no match. Returns 0, or -EINVAL for a null
 * argument.
 */
int radiant_profile_rd_session_open_cmd_body(const struct radiant_profile_rd_session *s,
					     uint8_t *out);

/* ── The HR-RD display ────────────────────────────────────────────────── */

enum radiant_profile_rd_hrrd_kind {
	RADIANT_PROFILE_RD_HRRD_NONE = 0,
	/* Send `body` (a page 0x4A) acknowledged on the heart-rate channel and
	 * report the outcome with _on_open_cmd_result(). */
	RADIANT_PROFILE_RD_HRRD_SEND_OPEN_CMD,
	/* Open an RD slave: device type 0x1E, period 8070, `rf_freq`. */
	RADIANT_PROFILE_RD_HRRD_OPEN_RD_SLAVE,
	/* Send `body` (a page 70 asking for page 0x4A) on the heart-rate
	 * channel; feed any page 0x4A heard there to _on_open_cmd_reply(). */
	RADIANT_PROFILE_RD_HRRD_REQUEST_4A,
	/* Send `body` (a page 0x10) on the RD channel. */
	RADIANT_PROFILE_RD_HRRD_PING,
	/* Close the RD slave. */
	RADIANT_PROFILE_RD_HRRD_CLOSE_RD_SLAVE,
};

struct radiant_profile_rd_hrrd_action {
	enum radiant_profile_rd_hrrd_kind kind;
	uint8_t rf_freq;
	uint8_t body[8];
};

enum radiant_profile_rd_hrrd_state {
	RADIANT_PROFILE_RD_HRRD_WAIT,       /* no page 4 byte [1] seen yet / nothing to do */
	RADIANT_PROFILE_RD_HRRD_SENDING,    /* page 0x4A in flight */
	RADIANT_PROFILE_RD_HRRD_WAIT_ENUM,  /* acknowledged; waiting for byte [1] */
	RADIANT_PROFILE_RD_HRRD_VERIFY,     /* RD slave open, asking who leads */
	RADIANT_PROFILE_RD_HRRD_LEADER,     /* we lead: pinging */
	RADIANT_PROFILE_RD_HRRD_FOLLOW,     /* RD slave open, receive only */
	RADIANT_PROFILE_RD_HRRD_NOT_RD,     /* byte [1] is not an RD value */
};

struct radiant_profile_rd_hrrd_cfg {
	/* Never send anything: follow byte [1] and receive. */
	bool     passive;
	/* Our page 0x4A leader id (low 24 bits of a serial) and the frequency
	 * we ask for. Unused when passive. */
	uint32_t leader_24;
	uint8_t  rf_freq;
};

struct radiant_profile_rd_hrrd {
	struct radiant_profile_rd_hrrd_cfg cfg;
	enum radiant_profile_rd_hrrd_state state;
	uint8_t  open_tries;     /* page 0x4A attempts made */
	uint8_t  request_tries;  /* page 70 requests for 0x4A made */
	uint8_t  rd_freq;        /* the RD slave's frequency while open, else 0 */
	uint32_t last_ms;        /* when the last attempt/request/ping went */
	uint16_t speed_256;      /* what the next ping reports */
};

/* -EINVAL for a null argument, or (active) a frequency outside the four or
 * a leader id of 0 or above 24 bits. */
int radiant_profile_rd_hrrd_init(struct radiant_profile_rd_hrrd *d,
				 const struct radiant_profile_rd_hrrd_cfg *cfg);

/*
 * Page 4 byte [1] heard on the paired heart-rate channel.
 *   0         RD-capable, RD closed: an active display sends page 0x4A.
 *   1..4      RD open on that frequency: open the RD slave there.
 *   anything  else: not an RD strap (or not interpretable) - nothing.
 * Byte [1] going back to 0 or out of range while the RD slave is open
 * closes it.
 */
void radiant_profile_rd_hrrd_on_page4(struct radiant_profile_rd_hrrd *d, uint8_t byte1,
				      uint32_t now_ms,
				      struct radiant_profile_rd_hrrd_action *act);

/* The outcome of a SEND_OPEN_CMD. */
void radiant_profile_rd_hrrd_on_open_cmd_result(struct radiant_profile_rd_hrrd *d, bool acked,
						uint32_t now_ms);

/* A page 0x4A heard from the strap (its reply to REQUEST_4A). Our id means
 * we lead; any other id means we only receive. Byte [0] may carry the heart
 * rate page toggle; it is masked here. */
void radiant_profile_rd_hrrd_on_open_cmd_reply(struct radiant_profile_rd_hrrd *d,
					       const uint8_t *body);

/* The RD slave closed by itself (search timeout): back to following byte
 * [1], which reopens it if the strap still reports a frequency. */
void radiant_profile_rd_hrrd_on_rd_closed(struct radiant_profile_rd_hrrd *d);

/* What the next ping reports, 1/256 m/s or RADIANT_PROFILE_RD_SPEED_INVALID. */
void radiant_profile_rd_hrrd_set_speed(struct radiant_profile_rd_hrrd *d, uint16_t speed_256);

/* Call at least every 100 ms or so: re-sends page 0x4A after OPEN_WAIT_MS,
 * re-requests 0x4A once a second up to REQUEST_4A_TRIES, pings at 1 Hz
 * while leading. */
void radiant_profile_rd_hrrd_tick(struct radiant_profile_rd_hrrd *d, uint32_t now_ms,
				  struct radiant_profile_rd_hrrd_action *act);

/* ── The standalone pod display ───────────────────────────────────────── */

enum radiant_profile_rd_pod_kind {
	RADIANT_PROFILE_RD_POD_NONE = 0,
	/* Send `body` (a page 0x20) acknowledged; report the outcome with
	 * _on_ack_result(). */
	RADIANT_PROFILE_RD_POD_SEND_LEADER_REQUEST,
	/* Send `body` (a page 0x10) as the reply to this message. */
	RADIANT_PROFILE_RD_POD_SEND_SPEED,
};

struct radiant_profile_rd_pod_action {
	enum radiant_profile_rd_pod_kind kind;
	uint8_t body[8];
};

struct radiant_profile_rd_pod {
	bool     request;        /* false: receive only, never send */
	uint16_t my_id;
	bool     bidirectional;  /* the pod's page 0x00 flag, as last heard */
	bool     in_flight;      /* a page 0x20 awaits its outcome */
	bool     leader;         /* the pod reports my_id as its leader */
	uint8_t  tries;          /* page 0x20 attempts made */
	uint8_t  hold;           /* messages to wait after an acknowledged 0x20 */
	uint8_t  rx_count;       /* messages heard while leading */
	uint16_t speed_256;
};

/* `request` false gives a receive-only display. -EINVAL for a null pod, or
 * request with my_id 0 (6.7.1: never transmitted). */
int radiant_profile_rd_pod_init(struct radiant_profile_rd_pod *d, bool request, uint16_t my_id);

/*
 * One message heard from the pod. Fig 4-4: with the pod's bidirectional
 * flag set (SD_RD_001), no leader, and requesting enabled, send page 0x20
 * (at most LEADER_REQ_TRIES attempts). Once the pod names us leader, answer
 * every other message with page 0x10 (SD_RD_004, ~2 Hz at 8 Hz). A leader
 * that is another display: receive only.
 */
void radiant_profile_rd_pod_on_page(struct radiant_profile_rd_pod *d, const uint8_t *body,
				    struct radiant_profile_rd_pod_action *act);

void radiant_profile_rd_pod_on_ack_result(struct radiant_profile_rd_pod *d, bool acked);

void radiant_profile_rd_pod_set_speed(struct radiant_profile_rd_pod *d, uint16_t speed_256);

/* ── The passive RD-channel hunt ──────────────────────────────────────── */

/*
 * Where a receive-only HR-RD display should listen when page 4 byte [1]
 * does not say. Seen on a Garmin HRM-Pro (receive-only capture,
 * 2026-12-11): the RD channel moves between the four frequencies, and
 * page 4 can be absent for minutes while a watch leads, so following byte
 * [1] alone can wait indefinitely. The RD channel uses the heart-rate
 * channel's device number, so a slave with that number can step through
 * the four frequencies until one is heard.
 *
 *   byte [1] names a frequency   listen there (it always wins)
 *   byte [1] is not an RD value  close: not an RD strap
 *   heard within LOST_MS         stay
 *   otherwise                    step to the next frequency every DWELL_MS;
 *                                after all four unheard, close for PAUSE_MS
 *                                (an RD-less strap costs one sweep a minute)
 */
#define RADIANT_PROFILE_RD_HUNT_DWELL_MS 2500u
#define RADIANT_PROFILE_RD_HUNT_LOST_MS  5000u
#define RADIANT_PROFILE_RD_HUNT_PAUSE_MS 60000u

struct radiant_profile_rd_hunt {
	uint8_t  freq;        /* where to listen: 3/39/61/75, or 0 = closed */
	uint8_t  byte1_freq;  /* what page 4 last said, 0 if nothing */
	bool     not_rd;      /* page 4 byte [1] was manufacturer data */
	uint8_t  index;       /* the hunt's place in the four */
	uint8_t  misses;      /* frequencies tried unheard */
	bool     paused;
	bool     heard;
	uint32_t since_ms;    /* tuned or paused at */
	uint32_t heard_ms;
};

void radiant_profile_rd_hunt_init(struct radiant_profile_rd_hunt *h);

/* Page 4 byte [1] from the strap. */
void radiant_profile_rd_hunt_on_byte1(struct radiant_profile_rd_hunt *h, uint8_t byte1);

/* The RD slave heard the strap (or is tracking it) at `now_ms`. */
void radiant_profile_rd_hunt_on_heard(struct radiant_profile_rd_hunt *h, uint32_t now_ms);

/* Where to listen now: a frequency, or 0 for closed. Call at least once a
 * second; a change from the last call means retune. */
uint8_t radiant_profile_rd_hunt_tick(struct radiant_profile_rd_hunt *h, uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_PROFILE_RD_SESSION_H_ */
