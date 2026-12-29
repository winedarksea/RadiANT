/* SPDX-License-Identifier: Apache-2.0 */
/* ble_ftms.c - see ble_ftms.h. The decisions are radiant_ble_ftms_core.c's. */

#include <errno.h>
#include <stddef.h>
#include <string.h>

#include <radiant/radiant_ble_ftms.h>
#include <radiant/radiant_ctrl_arbiter.h>

#include "ble_ftms.h"

#define FEATURE 0x2ACCu
#define BIKE_DATA 0x2AD2u
#define TRAINING_STATUS 0x2AD3u
#define RESISTANCE_RANGE 0x2AD6u
#define POWER_RANGE 0x2AD8u
#define CONTROL_POINT 0x2AD9u
#define MACHINE_STATUS 0x2ADAu

#define E_LENGTH 0x0Du
#define E_IN_PROGRESS 0xFEu /* Core Specification Supplement, Part B */
#define E_NOT_CONFIGURED 0xFDu

static const struct radiant_ble_ftms_machine *machine;
static bool in_control; /* the client asked for control and got it */

/* A request, until it has run; then its answer, until that is sent. */
static struct {
	uint8_t data[8];
	uint8_t len;
	uint32_t epoch;
	bool waits;
	bool answered;
	uint8_t op, result;
} cp;

/* Machine statuses to send, oldest first: one for each kind, the latest. */
#define STATUSES 4u
static struct {
	uint8_t len;
	uint8_t v[RADIANT_BLE_FTMS_STATUS_MAX];
} statuses[STATUSES];
static uint8_t n_statuses;

static uint8_t training = RADIANT_BLE_FTMS_TRAINING_IDLE;
static bool training_due, data_due;

uint8_t ble_ftms_read(uint16_t uuid, uint8_t *out)
{
	switch (uuid) {
	case FEATURE:
		return (uint8_t)radiant_ble_ftms_feature_encode(&machine->caps, out);
	case RESISTANCE_RANGE:
		return (uint8_t)radiant_ble_ftms_range_encode(&machine->caps.resistance, out);
	case POWER_RANGE:
		return (uint8_t)radiant_ble_ftms_range_encode(&machine->caps.power, out);
	case TRAINING_STATUS:
		out[0] = 0u; /* no text */
		out[1] = training;
		return 2u;
	default:
		return 0u;
	}
}

uint8_t ble_ftms_write(uint16_t uuid, const uint8_t *v, uint8_t len)
{
	(void)uuid; /* the Control Point is all there is to write */
	if (len == 0u) {
		return E_LENGTH;
	}
	/* From the request to the confirmation of its answer (4.16.3). */
	if (cp.waits || cp.answered || ble_att_indicating()) {
		return E_IN_PROGRESS;
	}
	if (!ble_att_wants(CONTROL_POINT, BLE_ATT_INDICATE)) {
		return E_NOT_CONFIGURED;
	}
	/* Too long a request keeps its true length, and the core refuses it. */
	memcpy(cp.data, v, len < sizeof(cp.data) ? len : sizeof(cp.data));
	cp.len = len;
	cp.epoch = machine->epoch(machine->ctx);
	cp.waits = true;
	return 0u;
}

void radiant_ble_ftms_notify_status(const uint8_t *msg, size_t len)
{
	uint8_t n = 0u;

	if (len == 0u || len > RADIANT_BLE_FTMS_STATUS_MAX ||
	    !ble_att_wants(MACHINE_STATUS, BLE_ATT_NOTIFY)) {
		return;
	}
	/* Without an older one of its kind; with none, without the oldest. */
	for (uint8_t i = 0u; i < n_statuses; i++) {
		if (statuses[i].v[0] != msg[0]) {
			statuses[n++] = statuses[i];
		}
	}
	if (n == STATUSES) {
		n--;
		memmove(&statuses[0], &statuses[1], n * sizeof(statuses[0]));
	}
	memcpy(statuses[n].v, msg, len);
	statuses[n].len = (uint8_t)len;
	n_statuses = n + 1u;
}

static void set_training(uint8_t to)
{
	if (training != to) {
		training = to;
		training_due = true;
	}
}

void radiant_ble_ftms_session_changed(enum radiant_ble_ftms_run prev,
				      enum radiant_ble_ftms_run next)
{
	uint8_t msg[2];
	size_t n = radiant_ble_ftms_session_status(prev, next, msg);

	set_training(radiant_ble_ftms_training_status(next));
	radiant_ble_ftms_notify_status(msg, n);
}

void radiant_ble_ftms_notify_data(void)
{
	data_due = true;
}

void ble_ftms_poll(uint32_t now_ms)
{
	const struct radiant_ble_ftms_cp_request req = {
		.data = cp.data, .len = cp.len, .epoch = cp.epoch};
	struct radiant_ble_ftms_session session = {0};
	struct radiant_ble_ftms_cp_decision d;
	struct radiant_ble_ftms_cp_outcome o;

	if (!cp.waits) {
		return;
	}
	machine->session(&session, machine->ctx);
	d = radiant_ble_ftms_cp_decide(&req, &session, &machine->caps,
				       in_control ? RADIANT_BLE_FTMS_OWNER_SELF
						  : RADIANT_BLE_FTMS_OWNER_NONE,
				       &machine->auth);
	o = radiant_ble_ftms_cp_execute(&d, &machine->ops);
	if (o.grant) {
		(void)radiant_ctrl_claim(RADIANT_CTRL_BLE, true, now_ms);
		in_control = true;
	}
	if (o.release) {
		radiant_ctrl_release(RADIANT_CTRL_BLE);
		in_control = false;
	}
	if (o.reset_view) {
		machine->reset_done(machine->ctx);
		set_training(RADIANT_BLE_FTMS_TRAINING_IDLE);
	}
	cp.op = o.op;
	cp.result = o.result;
	cp.waits = false;
	cp.answered = true;
	radiant_ble_ftms_notify_status(o.status, o.status_len);
}

uint8_t ble_ftms_indication(uint16_t *uuid, uint8_t *out)
{
	if (!cp.answered) {
		return 0u;
	}
	cp.answered = false;
	*uuid = CONTROL_POINT;
	out[0] = RADIANT_BLE_FTMS_OP_RESPONSE_CODE;
	out[1] = cp.op;
	out[2] = cp.result;
	return 3u;
}

uint8_t ble_ftms_notification(uint16_t *uuid, uint8_t *out)
{
	uint8_t len;
	int n;

	/* The client may have ended its subscription since they were queued. */
	if (!ble_att_wants(MACHINE_STATUS, BLE_ATT_NOTIFY)) {
		n_statuses = 0u;
	}
	if (n_statuses != 0u) {
		*uuid = MACHINE_STATUS;
		len = statuses[0].len;
		memcpy(out, statuses[0].v, len);
		n_statuses--;
		memmove(&statuses[0], &statuses[1], n_statuses * sizeof(statuses[0]));
		return len;
	}
	if (training_due) {
		training_due = false;
		if (ble_att_wants(TRAINING_STATUS, BLE_ATT_NOTIFY)) {
			*uuid = TRAINING_STATUS;
			return ble_ftms_read(TRAINING_STATUS, out);
		}
	}
	if (data_due) {
		data_due = false;
		if (ble_att_wants(BIKE_DATA, BLE_ATT_NOTIFY)) {
			*uuid = BIKE_DATA;
			n = machine->encode_data(out, BLE_ATT_NOTIFY_MAX, machine->ctx);
			return n > 0 ? (uint8_t)n : 0u;
		}
	}
	return 0u;
}

void ble_ftms_closed(void)
{
	/* A lost client loses control, and what it asked for last does not run.
	 * The machine goes on as it was. */
	if (in_control) {
		radiant_ctrl_release(RADIANT_CTRL_BLE);
	}
	in_control = false;
	cp.waits = false;
	cp.answered = false;
	n_statuses = 0u;
	training_due = false;
	data_due = false;
}

int radiant_ble_ftms_register(const struct radiant_ble_ftms_machine *m)
{
	struct radiant_ble_ftms_session s = {0};

	if (m == NULL) {
		return -EINVAL;
	}
	machine = m;
	m->session(&s, m->ctx);
	training = radiant_ble_ftms_training_status(s.run);
	return 0;
}
