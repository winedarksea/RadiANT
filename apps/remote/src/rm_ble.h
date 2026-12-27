/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rm_ble.h - the kernel-free half of the BLE lever (CONFIG_REMOTE_BLE):
 * one remote as a Bluetooth LE peripheral and GATT client of one
 * component's Equipment Component Service Control Point.
 *
 * Provenance: this project's own specification, docs/radiant-dual-radio.md
 * 5.4 (the BLE remote: the remote is the peripheral, the component the
 * central and GATT server; the link is kept while the bike is in use and
 * ends after a period without an input, not after each press; the next
 * press makes it again) and 5.5 (the pairing call: connectable, LE Limited
 * Discoverable, service data under one RadiANT UUID; reconnecting is not
 * pairing; ready for 30 s), docs/radiant-actuator.md 15.1 and the INPUT
 * body (0x08: request sequence, control id, function, action, press id,
 * press age), 16 (the control description) and 23.3/23.8 (the Control
 * Point response [0x80, opcode, result]; the call under alias 0x0007, one
 * byte, the role asked for). The join is rm_link's (Request Control naming
 * the description revision, the description when the component lacks it).
 *
 * What it does:
 *   - The call: rm_ble_pair() asks io.advertise(pairing true) for 30 s.
 *     Bonded, a press asks io.advertise(pairing false): connectable,
 *     without the call; the component connects only to remotes it knows.
 *   - One pairing replaces another (owner ruling 119, 2026-12-23): the old one's
 *     bond and record stay until the new one's Request Control is answered.
 *     Then one write of the record, with the new component's address, is the
 *     change, and the glue removes every other bond, also after a power loss.
 *     Until then a link on an old bond is ended and the call goes on: the old
 *     component connects to its lever whenever it advertises. When the call
 *     ends without a new pairing, the old one works as before. There is one
 *     link, so no input goes during the call.
 *   - The join, once the glue has the link encrypted, the Control Point
 *     found and its indications on (rm_ble_ready()): a new bond describes
 *     the controls (records 0, 1.., 7) then sends Request Control; a
 *     reconnection sends Request Control only, and describes once if that
 *     fails (BLE maps *rejected: not configured* to Operation Failed,
 *     23.3, so the remote cannot tell it from another refusal).
 *   - Inputs: INPUT (0x08) bodies, a new request sequence each, one
 *     write outstanding until its Control Point response. *held* at the
 *     keep-alive interval while a control is down. The age is checked at
 *     the one write boundary (send_head), whatever asks for the write: an
 *     input past it is given up, never written; a press given up before it
 *     was ever written takes its keep-alives and release with it. The
 *     *released* of a press that was written goes past its age too: the
 *     component may still hold that press. Its press age counts to the write,
 *     so a late one can end its press, and never run as a tap of its own.
 *   - A write not answered in RM_RETRY_MS is a miss (owner ruling 28). An
 *     INPUT missed is never written again (owner ruling 23: it may have run
 *     with its answer lost; the rider taps again): it is dropped and the
 *     next item goes. A missed *pressed* sends no keep-alives after it (a
 *     *held* only follows an answered *pressed*); its *released* still goes
 *     on that link, where its press id ends that press, or makes the one
 *     tap if the *pressed* never arrived (shifting 3.4 rule 5), never a
 *     second. A join item missed (a description record, Request Control)
 *     goes again unchanged: the component stores the same record or
 *     answers the same request again. RM_BLE_MISSES_RESET misses in a row
 *     reset the link; a response clears the count, and so does a new link.
 *     A late response to a write missed, given up or already answered is
 *     drained, in the order of the writes, never taken for the next one's.
 *   - A link that ends drops the INPUT written on it and unanswered, and
 *     every *released* or *held* whose *pressed* is not still queued
 *     unwritten: on the next link (a new Request Control) such a release
 *     would count as a press of its own (rule 5). A press never written
 *     goes on the next link inside its age.
 *   - Continuity over a restart of the lever: the request sequence and each
 *     control's press id advance from ends reserved in the record a block
 *     at a time (one record write per RM_BLE_SEQ_BLOCK sequences or
 *     RM_BLE_PRESS_BLOCK presses of a control, not one per press). A block
 *     is reserved when an INPUT past the stored end is written, not when it
 *     is made, so inputs that never reach the component (made offline,
 *     given up at their age) reserve nothing, and a press given up unwritten
 *     gives its id back. A restart begins at the ends, so it never reuses a
 *     sequence the component may still answer as a repeat, and a press id
 *     is at most RM_BLE_PRESS_BLOCK ahead of the component's newest however
 *     many restarts come between (the forward half of the 8-bit window,
 *     actuator 16.2).
 *   - A press that failed is shown (rm_ble_take_failed()), as on RadiANT
 *     (actuator 14.4.1): it was refused, its answer did not come, or it was
 *     never written. *Blocked: at limit* is none. The response says only
 *     Operation Failed for both; the Status record behind it has the reason
 *     (15.3), so with no such record nothing is shown. A press that was taken
 *     stays confirmed when its movement ends *blocked* or *failed* later, as on
 *     RadiANT; the one exception is an *expired* answer to its *released*.
 *   - Listening: the link has peripheral latency, so the lever sleeps through most
 *     connection events, and the answer to a write waits at the component until the
 *     lever listens again. io.listen(true) has it listen at every event from the
 *     connection until the join is done and while an item is queued or unanswered;
 *     then io.listen(false). A late answer to an item given up is not waited for:
 *     it may never come.
 *   - The end: RM_BLE_READY with nothing queued, nothing held and no input
 *     for idle_ms (CONFIG_REMOTE_BLE_IDLE_S) asks io.disconnect(). A press
 *     after that advertises again, its INPUT queued until the link is
 *     back (or its age runs out).
 */
#ifndef RM_BLE_H_
#define RM_BLE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rm_link.h"   /* struct rm_control, RM_* limits */

#ifdef __cplusplus
extern "C" {
#endif

#define RM_BLE_PAIR_MS       30000   /* the remote stays ready to pair (5.5) */
#define RM_BLE_PAIR_JOIN_MS  10000   /* then a join under way has this long */
#define RM_BLE_PEER_LEN      7u      /* an address type and an address */
/* OWNER-PENDING: how long a bonded remote advertises after a press while
 * the component has not connected. 10 s covers a component scanning every
 * 2 s several times over; the press itself is dropped at its maximum age. */
#define RM_BLE_RECONNECT_MS  10000
/* Outside the call, a link not encrypted and subscribed by then is ended: a stranger
 * could else hold the lever's only link. An input is given up at 1 s, so a later link
 * is of no use to it. */
#define RM_BLE_SECURE_MS     3000
/* And one not joined by then: a component may refuse a join write every time, and the
 * lever writes it again and listens at every event meanwhile. */
#define RM_BLE_JOIN_MS       10000
#define RM_BLE_QUEUE         8u
#define RM_BLE_BODY          8u
#define RM_BLE_CALL_ALIAS    0x0007u
#define RM_BLE_CALL_ROLE     0u      /* the rider (RADIANT_ACT_ROLE_RIDER) */

/* Writes in flight kept for matching their responses. */
#define RM_BLE_FLIGHT        8u
/* Writes in a row with no response in RM_RETRY_MS that reset the link
 * (owner ruling 28, 2026-12-19): one is a loss in crowded air and the lever
 * goes on; two back to back justify a new link. */
#define RM_BLE_MISSES_RESET  2u
/* The blocks reserved ahead in the record. The component keeps the last
 * RADIANT_ACT_RESULTS_KEPT (4) results by request sequence: restarts that
 * each begin a new block must not come round to one of them, so 4 blocks
 * stay under the 256 sequences. A press id after a restart is at most one
 * block ahead of the component's newest, inside the forward half (127). */
#define RM_BLE_SEQ_BLOCK     32u
#define RM_BLE_PRESS_BLOCK   64u

#define RM_BLE_RECORD_VERSION 1u

/* What survives a power cycle besides the host's bond. */
struct rm_ble_record {
	uint8_t version;
	uint8_t joined;       /* a bond whose Request Control was answered */
	uint8_t described;    /* the description's revision sent, 0 none */
	uint8_t seq;          /* the request sequences reserved end: a restart
			       * begins here */
	uint8_t press_end[RM_CONTROLS_MAX]; /* each control's press ids
					     * reserved end, likewise */
	uint8_t have_peer;
	uint8_t peer[RM_BLE_PEER_LEN]; /* the component joined */
};

/* A record stored before press_end: read as the first bytes, the rest 0.
 * That first restart after the upgrade has no continuity to go on (the old
 * seq was stored only at the join; press ids begin at 0), as before the
 * fix; every later restart has. */
#define RM_BLE_RECORD_BASE_LEN offsetof(struct rm_ble_record, press_end)
/* One stored before the component's address: the same way. The glue learns it from
 * the one bond there is, or at the next link. */
#define RM_BLE_RECORD_NO_PEER_LEN offsetof(struct rm_ble_record, have_peer)

struct rm_ble_io {
	void *user;
	/* Connectable advertising: `pairing` with the call (LE Limited
	 * Discoverable, service data under alias 0x0007), else without. */
	int (*advertise)(void *user, bool pairing);
	void (*stop_advertising)(void *user);
	void (*disconnect)(void *user);
	/* A Control Point write (with response). 0: sent. */
	int (*write_cp)(void *user, const uint8_t *body, size_t len);
	/* Store the record. 0, or a negative errno: a new pairing then fails. */
	int (*persist)(void *user, const struct rm_ble_record *r);
	/* Listen at every connection event (true), or sleep as the peripheral latency
	 * allows (false), which is how a new link starts. Only on a change. It may fail
	 * or be left out (NULL): the answers then come later, nothing else. */
	void (*listen)(void *user, bool on);
};

enum rm_ble_state {
	RM_BLE_IDLE = 0,       /* no link, not advertising */
	RM_BLE_ADVERTISING,
	RM_BLE_CONNECTED,      /* the glue: security, discovery, subscription */
	RM_BLE_JOINING,        /* the description and Request Control */
	RM_BLE_READY,
	RM_BLE_FAILED,         /* the join was refused; the link is ended */
};

/* The newest call. */
enum rm_ble_pair_end {
	RM_BLE_PAIR_NONE = 0,  /* none, or it was stopped */
	RM_BLE_PAIR_RUNS,
	RM_BLE_PAIR_JOINED,
	RM_BLE_PAIR_FAILED,
};

struct rm_ble_item {
	uint8_t len;
	uint8_t control;      /* an INPUT: the control index and the action */
	uint8_t action;
	uint8_t press;        /* an INPUT: its press id */
	bool input;
	bool sent;            /* written at least once, on any link */
	uint8_t body[RM_BLE_BODY];
	int64_t t0;
};

struct rm_ble_counts {
	uint32_t presses;
	uint32_t writes;       /* Control Point writes, resends included */
	uint32_t resends;
	uint32_t results;      /* Control Point responses to our writes */
	uint32_t refused;      /* responses other than Success */
	uint32_t expired;      /* inputs given up past their age */
	uint32_t dropped;      /* queue full */
	uint32_t connects;
	uint32_t idle_ends;    /* links ended for want of an input */
	uint32_t lost;         /* links ended by the other side or the air */
	uint32_t drained;      /* late responses to writes no longer the head's */
	uint32_t resets;       /* links reset: RM_BLE_MISSES_RESET misses in a
				* row, the writes in flight full, not secure in
				* RM_BLE_SECURE_MS or not joined in RM_BLE_JOIN_MS */
	uint32_t missed;       /* writes with no response in RM_RETRY_MS */
	uint32_t unknown;      /* INPUTs written, unanswered and dropped, never
				* written again (fate unknown, ruling 23) */
};

struct rm_ble {
	enum rm_ble_state state;
	struct rm_ble_record r;
	struct rm_ble_io io;
	const struct rm_control *controls;
	uint8_t ncontrols;
	uint8_t revision;
	uint16_t manufacturer;
	uint16_t model;
	uint32_t identity;
	uint8_t side;
	uint32_t keepalive_ms;
	uint32_t hold_max_ms;    /* a control held longer is stuck: no *held*, no release */
	uint32_t idle_ms;

	bool pairing;            /* the call is on (or the bond is new) */
	enum rm_ble_pair_end pair_end;
	uint8_t peer[RM_BLE_PEER_LEN]; /* of this link */
	int64_t pair_until;
	int64_t adv_until;
	int64_t link_t;          /* this link began */
	int64_t last_input;
	bool listening;          /* the last io.listen() on this link */
	/* Listen until then too: the glue waits for an answer of its own (a GATT
	 * discovery). The glue sets it, and 0 when it has it. */
	int64_t listen_until;

	/* the join: steps of 0xFF Request Control, or a record number */
	uint8_t plan[RM_JOIN_STEPS];
	uint8_t plan_n;
	uint8_t plan_i;
	bool retried_described;

	/* the queue; [head] is outstanding when `out` */
	struct rm_ble_item q[RM_BLE_QUEUE];
	uint8_t q_head;
	uint8_t q_n;
	bool out;
	int64_t out_t;

	/* the writes in flight on this link, oldest first, and whether the
	 * head waits for room in them (since gated_t) */
	uint8_t fl_op[RM_BLE_FLIGHT];
	bool fl_stale[RM_BLE_FLIGHT];
	uint8_t fl_n;
	bool gated;
	int64_t gated_t;
	/* misses in a row on this link; a reset asked for (since reset_t),
	 * nothing written until the link ends */
	uint8_t misses;
	bool resetting;
	int64_t reset_t;

	uint8_t seq;             /* the next request sequence */
	uint8_t press_id[RM_CONTROLS_MAX];
	bool down[RM_CONTROLS_MAX];
	int64_t press_t0[RM_CONTROLS_MAX];
	int64_t held_t[RM_CONTROLS_MAX];

	/* how the newest press of each control stands (enum press_end) */
	uint8_t press_state[RM_CONTROLS_MAX];
	bool press_failed;       /* rm_ble_take_failed() */
	/* an INPUT answered Operation Failed: its Status record is to come */
	bool why;
	uint8_t why_control;
	uint8_t why_action;
	uint8_t why_press;

	uint8_t store_tries;     /* the record forgotten could not be written */
	int64_t store_t;

	uint8_t last_result;
	struct rm_ble_counts n;
};

/* `record`: the stored one, or NULL. `idle_ms`: CONFIG_REMOTE_BLE_IDLE_S. */
void rm_ble_init(struct rm_ble *b, const struct rm_ble_io *io,
		 const struct rm_control *controls, uint8_t ncontrols, uint8_t revision,
		 uint32_t identity, uint32_t idle_ms, const struct rm_ble_record *record);

/* The remote's pairing action: the call for RM_BLE_PAIR_MS. A live link is
 * ended first; its pairing stays until a new one is joined. */
int rm_ble_pair(struct rm_ble *b, int64_t now);
/* End the call. Nothing is replaced. */
void rm_ble_pair_stop(struct rm_ble *b);
/* Forget the join (the glue removes the bond). */
void rm_ble_forget(struct rm_ble *b);

/* The component connected (advertising stopped with it). */
void rm_ble_connected(struct rm_ble *b, int64_t now);
/* Encrypted, the Control Point found and subscribed: start the join.
 * `bonded_now`: the bond was made on this connection, with `peer`. */
void rm_ble_ready(struct rm_ble *b, int64_t now, bool bonded_now,
		  const uint8_t peer[RM_BLE_PEER_LEN]);
/* The outstanding write's ATT outcome. false: the component refused the
 * write at the ATT layer, so it did not run and may go again; a write the
 * link took down with it is not refused (its fate is unknown), and the glue
 * passes it as true. */
void rm_ble_written(struct rm_ble *b, int64_t now, bool ok);
/* A Control Point indication. */
void rm_ble_cp_response(struct rm_ble *b, int64_t now, const uint8_t *v, size_t len);
/* An Equipment Component Status record (23.4): the reason behind a response. */
void rm_ble_status(struct rm_ble *b, const uint8_t *v, size_t len);
/* Once for each time presses failed: the rider is to see it. */
bool rm_ble_take_failed(struct rm_ble *b);
/* The link ended (either side). */
void rm_ble_disconnected(struct rm_ble *b, int64_t now);

/* Control `index` pressed or released. -ENOTCONN: not joined. */
int rm_ble_input(struct rm_ble *b, int64_t now, uint8_t index, bool pressed);
void rm_ble_tick(struct rm_ble *b, int64_t now);
/* True when rm_ble_tick() has nothing to do, however late it comes, until another call:
 * no link, no advertising, nothing queued, no control down, no record to store again. */
bool rm_ble_idle(const struct rm_ble *b);

/* The INPUT body (actuator 15.1): `age_ms` saturates at 0xFC x 10 ms. */
size_t rm_ble_input_body(uint8_t seq, const struct rm_control *c, uint8_t action,
			 uint8_t press_id, uint32_t age_ms, uint8_t out[RM_BLE_BODY]);

#ifdef __cplusplus
}
#endif

#endif /* RM_BLE_H_ */
