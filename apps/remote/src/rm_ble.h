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
 *   - The join, once the glue has the link encrypted, the Control Point
 *     found and its indications on (rm_ble_ready()): a new bond describes
 *     the controls (records 0, 1.., 7) then sends Request Control; a
 *     reconnection sends Request Control only, and describes once if that
 *     fails (BLE maps *rejected: not configured* to Operation Failed,
 *     23.3, so the remote cannot tell it from another refusal).
 *   - Inputs: INPUT (0x08) bodies, a new request sequence each, one
 *     write outstanding until its Control Point response; a write not
 *     answered in RM_RETRY_MS goes again unchanged (a repeat of a request
 *     sequence is answered, never run twice), until RM_INPUT_MAX_AGE_MS.
 *     *held* at the keep-alive interval while a control is down.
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
/* OWNER-PENDING: how long a bonded remote advertises after a press while
 * the component has not connected. 10 s covers a component scanning every
 * 2 s several times over; the press itself is dropped at its maximum age. */
#define RM_BLE_RECONNECT_MS  10000
#define RM_BLE_QUEUE         8u
#define RM_BLE_BODY          8u
#define RM_BLE_CALL_ALIAS    0x0007u
#define RM_BLE_CALL_ROLE     0u      /* the rider (RADIANT_ACT_ROLE_RIDER) */

#define RM_BLE_RECORD_VERSION 1u

/* What survives a power cycle besides the host's bond. */
struct rm_ble_record {
	uint8_t version;
	uint8_t joined;       /* a bond whose Request Control was answered */
	uint8_t described;    /* the description's revision sent, 0 none */
	uint8_t seq;          /* the next request sequence */
};

struct rm_ble_io {
	void *user;
	/* Connectable advertising: `pairing` with the call (LE Limited
	 * Discoverable, service data under alias 0x0007), else without. */
	int (*advertise)(void *user, bool pairing);
	void (*stop_advertising)(void *user);
	void (*disconnect)(void *user);
	/* A Control Point write (with response). 0: sent. */
	int (*write_cp)(void *user, const uint8_t *body, size_t len);
	void (*persist)(void *user, const struct rm_ble_record *r);
};

enum rm_ble_state {
	RM_BLE_IDLE = 0,       /* no link, not advertising */
	RM_BLE_ADVERTISING,
	RM_BLE_CONNECTED,      /* the glue: security, discovery, subscription */
	RM_BLE_JOINING,        /* the description and Request Control */
	RM_BLE_READY,
	RM_BLE_FAILED,         /* the join was refused; the link is ended */
};

struct rm_ble_item {
	uint8_t len;
	uint8_t control;      /* an INPUT: the control index and the action */
	uint8_t action;
	bool input;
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
	uint32_t idle_ms;

	bool pairing;            /* the call is on (or the bond is new) */
	bool new_bond;
	int64_t pair_until;
	int64_t adv_until;
	int64_t last_input;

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

	uint8_t press_id[RM_CONTROLS_MAX];
	bool down[RM_CONTROLS_MAX];
	int64_t press_t0[RM_CONTROLS_MAX];
	int64_t held_t[RM_CONTROLS_MAX];

	uint8_t last_result;
	struct rm_ble_counts n;
};

/* `record`: the stored one, or NULL. `idle_ms`: CONFIG_REMOTE_BLE_IDLE_S. */
void rm_ble_init(struct rm_ble *b, const struct rm_ble_io *io,
		 const struct rm_control *controls, uint8_t ncontrols, uint8_t revision,
		 uint32_t identity, uint32_t idle_ms, const struct rm_ble_record *record);

/* The remote's pairing action: the call for RM_BLE_PAIR_MS. A live link is
 * ended first (one component; the new bond replaces it). */
int rm_ble_pair(struct rm_ble *b, int64_t now);
/* Forget the join (the glue removes the bond). */
void rm_ble_forget(struct rm_ble *b);

/* The component connected (advertising stopped with it). */
void rm_ble_connected(struct rm_ble *b, int64_t now);
/* Encrypted, the Control Point found and subscribed: start the join.
 * `bonded_now`: the bond was made on this connection. */
void rm_ble_ready(struct rm_ble *b, int64_t now, bool bonded_now);
/* The outstanding write's ATT outcome: false ends it as not answered. */
void rm_ble_written(struct rm_ble *b, int64_t now, bool ok);
/* A Control Point indication. */
void rm_ble_cp_response(struct rm_ble *b, int64_t now, const uint8_t *v, size_t len);
/* The link ended (either side). */
void rm_ble_disconnected(struct rm_ble *b, int64_t now);

/* Control `index` pressed or released. -ENOTCONN: not joined. */
int rm_ble_input(struct rm_ble *b, int64_t now, uint8_t index, bool pressed);
void rm_ble_tick(struct rm_ble *b, int64_t now);

/* The INPUT body (actuator 15.1): `age_ms` saturates at 0xFC x 10 ms. */
size_t rm_ble_input_body(uint8_t seq, const struct rm_control *c, uint8_t action,
			 uint8_t press_id, uint32_t age_ms, uint8_t out[RM_BLE_BODY]);

#ifdef __cplusplus
}
#endif

#endif /* RM_BLE_H_ */
