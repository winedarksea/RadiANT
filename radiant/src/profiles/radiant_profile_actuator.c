/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_actuator.c - the Equipment Component Service's common page
 * codecs. See radiant_profile_actuator.h for the rules.
 *
 * Provenance: docs/radiant-actuator.md Part 3 (sections 11-22 and 28),
 * this project's own specification. No ANT+ document was read for it.
 *
 * No cryptography in this file and no call to radiant_sec; no kernel call.
 */
#include <errno.h>
#include <string.h>

#include <radiant/radiant_profile_actuator.h>

uint8_t radiant_act_device_type(uint8_t kind)
{
	static const uint8_t types[] = {
		0x00, 0x73, 0x74, 0x63, 0x64, 0x65, 0x66, 0x67, 0x62,
	};

	return kind < sizeof(types) ? types[kind] : 0u;
}

uint8_t radiant_act_cp_result(uint8_t state, uint8_t reason,
			      bool opcode_unknown)
{
	if (state <= RADIANT_ACT_COMPLETED) {
		return RADIANT_ACT_CP_SUCCESS;
	}
	if (state == RADIANT_ACT_REJECTED) {
		if (reason == RADIANT_ACT_R_NOT_SUPPORTED && opcode_unknown) {
			return RADIANT_ACT_CP_NOT_SUPPORTED;
		}
		if (reason == RADIANT_ACT_R_STALE_SESSION ||
		    reason == RADIANT_ACT_R_NOT_CONFIGURED ||
		    reason == RADIANT_ACT_R_CONTROLLERS_FULL) {
			return RADIANT_ACT_CP_FAILED;
		}
		if (reason == RADIANT_ACT_R_NOT_PERMITTED ||
		    reason == RADIANT_ACT_R_CONFIG_HELD) {
			return RADIANT_ACT_CP_NOT_PERMITTED;
		}
		return RADIANT_ACT_CP_INVALID_PARAMETER;
	}
	return RADIANT_ACT_CP_FAILED;
}

uint8_t radiant_act_common_class(uint8_t op)
{
	switch (op) {
	case RADIANT_ACT_OP_REQUEST_CONTROL:
	case RADIANT_ACT_OP_RELEASE_CONTROL:
	case RADIANT_ACT_OP_DESCRIBE:
		return RADIANT_ACT_CLS_SESSION;
	case RADIANT_ACT_OP_KEEP_ALIVE:
	case RADIANT_ACT_OP_STOP:
	case RADIANT_ACT_OP_CANCEL:
	case RADIANT_ACT_OP_MOVE_TO:
	case RADIANT_ACT_OP_SET_POSITION:
	case RADIANT_ACT_OP_STEP:
	case RADIANT_ACT_OP_TOGGLE:
	case RADIANT_ACT_OP_HOLD:
		return RADIANT_ACT_CLS_MOTION;
	case RADIANT_ACT_OP_SET_MODE:
	case RADIANT_ACT_OP_APPLY_PRESET:
	case RADIANT_ACT_OP_RESTORE_PREVIOUS:
	case RADIANT_ACT_OP_LOCK:
		return RADIANT_ACT_CLS_MODE;
	case RADIANT_ACT_OP_INPUT:
		return RADIANT_ACT_CLS_INPUT;
	case RADIANT_ACT_OP_UNLOCK:
	case RADIANT_ACT_OP_SET_PARAMETER:
	case RADIANT_ACT_OP_TEACH:
		return RADIANT_ACT_CLS_CONFIG;
	case RADIANT_ACT_OP_CLEAR_FAULT:
	case RADIANT_ACT_OP_CALIBRATE:
	case RADIANT_ACT_OP_RESET_COUNTERS:
		return RADIANT_ACT_CLS_SERVICE;
	case RADIANT_ACT_OP_ADD_CONTROLLER:
	case RADIANT_ACT_OP_REMOVE_CONTROLLER:
	case RADIANT_ACT_OP_SET_ROLE:
	case RADIANT_ACT_OP_OPEN_WINDOW:
		return RADIANT_ACT_CLS_CONTROLLERS;
	default:
		return RADIANT_ACT_CLS_QUERY;
	}
}

uint8_t radiant_act_type_length(uint8_t type)
{
	switch (type) {
	case RADIANT_ACT_T_U8:
	case RADIANT_ACT_T_S8:
	case RADIANT_ACT_T_ENUM:
	case RADIANT_ACT_T_BOOL:
		return 1u;
	case RADIANT_ACT_T_U16:
	case RADIANT_ACT_T_S16:
		return 2u;
	case RADIANT_ACT_T_U24:
		return 3u;
	case RADIANT_ACT_T_U32:
		return 4u;
	default:
		return 5u;
	}
}

/* ── Input ──────────────────────────────────────────────────────────────── */

bool radiant_act_press_is_new(uint8_t q, bool have_p, uint8_t p)
{
	uint8_t d;

	if (!have_p) {
		return true;
	}
	d = (uint8_t)(q - p);
	return d >= 1u && d <= 127u;
}

uint8_t radiant_act_ri_press_id(uint8_t low2, uint8_t action, bool have_p,
				uint8_t p, bool have_open, uint8_t open_press)
{
	int base = have_p ? (int)p : -1;

	if (action != RADIANT_ACT_ACTION_PRESSED && have_open &&
	    (open_press & 3u) == low2) {
		return open_press;
	}
	/* P's own bits: P itself for a message of a press already accepted,
	 * whose gesture has ended; 4 ahead for a new press. */
	for (int d = have_p && action != RADIANT_ACT_ACTION_PRESSED ? 0 : 1;
	     d <= 4; d++) {
		if (((base + d) & 3) == (int)low2) {
			return (uint8_t)((base + d) & 0xFF);
		}
	}
	return 0u; /* unreachable: four consecutive values cover 2 bits */
}

uint32_t radiant_act_ri_full_counter(uint16_t low12, bool have_last,
				     uint32_t last)
{
	/* Python: base = (last + 1) & ~0xFFF; cand = base | low12; cand +=
	 * 0x1000 when cand <= last. Past 2^32 - 1 there is no such counter:
	 * 0, which no controller uses (counters start at 1), and the caller
	 * refuses it. */
	int64_t l = have_last ? (int64_t)last : -1;
	int64_t base = (l + 1) & ~(int64_t)0xFFF;
	int64_t cand = base | (int64_t)(low12 & 0xFFFu);

	if (cand <= l) {
		cand += 0x1000;
	}
	return cand > (int64_t)UINT32_MAX ? 0u : (uint32_t)cand;
}

/* ── Ages ───────────────────────────────────────────────────────────────── */

uint32_t radiant_act_max_age_ms(uint8_t code, uint32_t default_ms)
{
	if (code == 0u) {
		return default_ms;
	}
	return 10u * (1u << ((code & 0x0Fu) - 1u));
}

uint8_t radiant_act_max_age_code(uint32_t ms)
{
	for (uint8_t code = 1; code < 16u; code++) {
		if (10u * (1u << (code - 1u)) >= ms) {
			return code;
		}
	}
	return 15u;
}

uint8_t radiant_act_age_so_far_byte(uint32_t ms)
{
	uint32_t v;

	if (ms == 0u) {
		return 0u;
	}
	v = (ms + 9u) / 10u;
	return v >= RADIANT_ACT_MAX_AGE_SO_FAR ? RADIANT_ACT_MAX_AGE_SO_FAR
					       : (uint8_t)v;
}

uint8_t radiant_act_ri_age_code(uint32_t ms)
{
	uint32_t v;

	if (ms == 0u) {
		return 0u;
	}
	v = (ms + 99u) / 100u;
	return v >= 15u ? 15u : (uint8_t)v;
}

/* ── Page 32 ────────────────────────────────────────────────────────────── */

int radiant_act_cmd_encode(const struct radiant_act_cmd_head *h,
			   const uint8_t *body, size_t body_len,
			   uint8_t out[16])
{
	if (h == NULL || body == NULL || body_len == 0u ||
	    body_len > RADIANT_ACT_BODY_MAX) {
		return -EINVAL;
	}
	out[0] = RADIANT_ACT_PAGE_COMMAND;
	out[1] = (uint8_t)((h->slot & 0x0Fu) | ((h->max_age_code & 0x0Fu) << 4));
	out[2] = h->session_check;
	radiant_act_put_le(&out[3], h->counter, 4);
	out[7] = h->age;
	memset(&out[8], 0xFF, 8);
	memcpy(&out[8], body, body_len);
	return 0;
}

int radiant_act_cmd_decode(const uint8_t *burst, size_t len,
			   struct radiant_act_cmd_head *h)
{
	if (burst == NULL || h == NULL || len < 16u ||
	    burst[0] != RADIANT_ACT_PAGE_COMMAND) {
		return -EINVAL;
	}
	h->slot = burst[1] & 0x0Fu;
	h->max_age_code = burst[1] >> 4;
	h->session_check = burst[2];
	h->counter = (uint32_t)radiant_act_get_le(&burst[3], 4);
	h->age = burst[7];
	return 0;
}

/* ── Control Point bodies ───────────────────────────────────────────────── */

#define P1(w)      { (w), 0u }
#define PS(w)      { (w), RADIANT_ACT_PF_SIGNED }
#define POPT       { 1u, RADIANT_ACT_PF_OPTIONAL }
#define PREASON    { 1u, RADIANT_ACT_PF_OPTIONAL | RADIANT_ACT_PF_REASON }

static const struct radiant_act_layout L_REQUEST = { 3, { P1(1), P1(1), P1(1) } };
static const struct radiant_act_layout L_NONE = { 0, { { 0, 0 } } };
static const struct radiant_act_layout L_DESCRIBE = {
	7, { P1(1), P1(1), P1(1), P1(1), P1(1), P1(1), P1(1) } };
static const struct radiant_act_layout L_QUERY = {
	1, { { 7u, RADIANT_ACT_PF_RAW } } };
static const struct radiant_act_layout L_KEEP_ALIVE = { 1, { P1(2) } };
static const struct radiant_act_layout L_REASON = { 1, { PREASON } };
static const struct radiant_act_layout L_ONE_REASON = { 2, { P1(1), PREASON } };
static const struct radiant_act_layout L_INPUT = {
	6, { P1(1), P1(1), P1(1), P1(1), P1(1), P1(1) } };
static const struct radiant_act_layout L_ONE = { 1, { P1(1) } };
static const struct radiant_act_layout L_DESCRIPTOR = {
	3, { P1(1), POPT, POPT } };
static const struct radiant_act_layout L_TWO = { 2, { P1(1), P1(1) } };
static const struct radiant_act_layout L_TEACH = { 3, { P1(1), POPT, POPT } };
static const struct radiant_act_layout L_STEP = {
	3, { P1(1), PS(1), PREASON } };

const struct radiant_act_layout *radiant_act_common_layout(uint8_t op)
{
	switch (op) {
	case RADIANT_ACT_OP_REQUEST_CONTROL:
		return &L_REQUEST;
	case RADIANT_ACT_OP_RELEASE_CONTROL:
	case RADIANT_ACT_OP_UNLOCK:
	case RADIANT_ACT_OP_CLEAR_FAULT:
		return &L_NONE;
	case RADIANT_ACT_OP_DESCRIBE:
		return &L_DESCRIBE;
	case RADIANT_ACT_OP_QUERY:
		return &L_QUERY;
	case RADIANT_ACT_OP_KEEP_ALIVE:
		return &L_KEEP_ALIVE;
	case RADIANT_ACT_OP_STOP:
	case RADIANT_ACT_OP_CANCEL:
	case RADIANT_ACT_OP_RESTORE_PREVIOUS:
	case RADIANT_ACT_OP_LOCK:
	case RADIANT_ACT_OP_HOLD:
		return &L_REASON;
	case RADIANT_ACT_OP_SET_MODE:
	case RADIANT_ACT_OP_APPLY_PRESET:
	case RADIANT_ACT_OP_MOVE_TO:
	case RADIANT_ACT_OP_SET_POSITION:
	case RADIANT_ACT_OP_TOGGLE:
		return &L_ONE_REASON;
	case RADIANT_ACT_OP_INPUT:
		return &L_INPUT;
	case RADIANT_ACT_OP_CALIBRATE:
	case RADIANT_ACT_OP_RESET_COUNTERS:
	case RADIANT_ACT_OP_REMOVE_CONTROLLER:
	case RADIANT_ACT_OP_OPEN_WINDOW:
		return &L_ONE;
	case RADIANT_ACT_OP_GET_DESCRIPTOR:
		return &L_DESCRIPTOR;
	case RADIANT_ACT_OP_SET_ROLE:
		return &L_TWO;
	case RADIANT_ACT_OP_TEACH:
		return &L_TEACH;
	case RADIANT_ACT_OP_STEP:
		return &L_STEP;
	default:
		return NULL;
	}
}

static int32_t read_param(const uint8_t *p, uint8_t width, bool is_signed)
{
	uint32_t v = (uint32_t)radiant_act_get_le(p, width);

	if (is_signed && width < 4u && (v >> (8u * width - 1u)) != 0u) {
		return (int32_t)v - (int32_t)(1u << (8u * width));
	}
	return (int32_t)v;
}

int radiant_act_body_decode(const uint8_t *body, size_t len, bool radiant,
			    const struct radiant_act_layout *kind_layout,
			    radiant_act_param_lookup_fn lookup, void *user,
			    struct radiant_act_fields *out)
{
	const struct radiant_act_layout *lay;
	const uint8_t *rest;
	size_t n;
	size_t pos = 0;

	if (body == NULL || out == NULL || len == 0u) {
		return -EINVAL;
	}
	memset(out, 0, sizeof(*out));
	out->opcode = body[0];
	out->reason = 0xFFu;
	rest = body + 1;
	n = len - 1u;

	if (out->opcode == RADIANT_ACT_OP_SET_PARAMETER) {
		uint8_t type = 0, vlen = 0;
		bool is_list = false;
		bool known;

		if (n == 0u) {
			out->incomplete = true;
			return 0;
		}
		out->param = rest[0];
		known = lookup != NULL && lookup(user, rest[0], &type, &vlen,
						  &is_list);
		pos = 1;
		if (known && is_list) {
			if (n < 2u) {
				out->incomplete = true;
				return 0;
			}
			out->has_index = true;
			out->index = rest[1];
			pos = 2;
		}
		if (!known) {
			vlen = (uint8_t)(n - pos);
		}
		if (vlen > 5u) {
			vlen = 5u;
		}
		out->value_len = vlen;
		if (n < pos + vlen) {
			out->incomplete = true;
			out->value = radiant_act_get_le(rest + pos, (unsigned)(n - pos));
		} else {
			out->value = radiant_act_get_le(rest + pos, vlen);
			/* The value's length is fixed by the parameter's type
			 * (15.1): more bytes on BLE, or a byte other than the
			 * 0xFF padding after it on RadiANT, is malformed. */
			for (size_t i = pos + vlen; known && i < n; i++) {
				if (!radiant || rest[i] != 0xFFu) {
					out->incomplete = true;
					break;
				}
			}
		}
		return 0;
	}
	if (out->opcode == RADIANT_ACT_OP_GET_PARAMETER) {
		uint8_t type = 0, vlen = 0;
		bool is_list = false;
		bool known;

		if (n == 0u) {
			out->incomplete = true;
			return 0;
		}
		out->param = rest[0];
		known = lookup != NULL && lookup(user, rest[0], &type, &vlen,
						  &is_list);
		if (n > 1u && (!known || is_list) &&
		    !(radiant && rest[1] == 0xFFu)) {
			out->has_index = true;
			out->index = rest[1];
		}
		return 0;
	}
	if (out->opcode == RADIANT_ACT_OP_ADD_CONTROLLER) {
		if (n < 2u || n < (rest[1] == RADIANT_ACT_TRANSPORT_RADIANT ? 18u
									       : 41u)) {
			out->incomplete = true;
			return 0;
		}
		out->role = rest[0];
		out->transport = rest[1];
		if (rest[1] == RADIANT_ACT_TRANSPORT_RADIANT) {
			memcpy(out->key, rest + 2, 16);
		} else {
			out->address_type = rest[2];
			memcpy(out->address, rest + 3, 6);
		}
		return 0;
	}
	lay = (out->opcode >= RADIANT_ACT_OP_KIND_FIRST &&
	       out->opcode <= RADIANT_ACT_OP_KIND_LAST)
		      ? kind_layout
		      : radiant_act_common_layout(out->opcode);
	if (lay == NULL) {
		out->no_layout = true;
		return 0;
	}
	for (uint8_t i = 0; i < lay->count; i++) {
		const struct radiant_act_param_spec *s = &lay->p[i];

		if (pos + s->width > n) {
			if ((s->flags & RADIANT_ACT_PF_OPTIONAL) == 0u) {
				out->incomplete = true;
			}
			break;
		}
		if (s->flags & RADIANT_ACT_PF_RAW) {
			memcpy(out->raw, rest + pos, s->width > 7u ? 7u : s->width);
		} else {
			out->p[i] = read_param(rest + pos, s->width,
					       (s->flags & RADIANT_ACT_PF_SIGNED) != 0u);
		}
		out->present |= (uint8_t)(1u << i);
		out->count = (uint8_t)(i + 1u);
		pos += s->width;
	}
	if (radiant) {
		/* A trailing optional parameter that is 0xFF is absent (15.1). */
		for (int i = (int)lay->count - 1; i >= 0; i--) {
			const struct radiant_act_param_spec *s = &lay->p[i];

			if ((s->flags & RADIANT_ACT_PF_OPTIONAL) == 0u ||
			    (out->present & (1u << i)) == 0u) {
				break;
			}
			if (out->p[i] == 0xFF || out->p[i] == -1) {
				out->present &= (uint8_t)~(1u << i);
			} else {
				break;
			}
		}
	}
	for (uint8_t i = 0; i < lay->count; i++) {
		if ((lay->p[i].flags & RADIANT_ACT_PF_REASON) &&
		    (out->present & (1u << i))) {
			out->reason = (uint8_t)out->p[i];
		}
	}
	return 0;
}

int radiant_act_cp_response_encode(uint8_t opcode, uint8_t result,
				   const uint8_t *resp, size_t resp_len,
				   uint8_t *out, size_t cap)
{
	if (out == NULL || cap < 3u + resp_len) {
		return -EINVAL;
	}
	out[0] = RADIANT_ACT_CP_RESPONSE;
	out[1] = opcode;
	out[2] = result;
	if (resp_len != 0u) {
		memcpy(out + 3, resp, resp_len);
	}
	return (int)(3u + resp_len);
}

void radiant_act_status_proc_encode(const struct radiant_act_status_proc *s,
				    uint8_t out[9])
{
	out[0] = 1u;
	out[1] = s->slot;
	radiant_act_put_le(&out[2], s->procedure, 2);
	out[4] = s->request_opcode;
	out[5] = s->state;
	out[6] = s->reason;
	out[7] = s->progress;
	out[8] = s->remaining;
}

/* ── Pages 33, 34, 35 ───────────────────────────────────────────────────── */

void radiant_act_p33_encode(const struct radiant_act_p33 *p, uint8_t out[8])
{
	out[0] = RADIANT_ACT_PAGE_STATUS;
	out[1] = (uint8_t)((p->state & 0x0Fu) | ((p->slot & 0x0Fu) << 4));
	radiant_act_put_le(&out[2], p->procedure, 2);
	out[4] = p->reason;
	out[5] = p->progress;
	out[6] = p->remaining;
	out[7] = (uint8_t)((p->seq & 0x0Fu) | ((p->reason_class & 0x0Fu) << 4));
}

int radiant_act_p33_decode(const uint8_t page[8], struct radiant_act_p33 *p)
{
	if (page[0] != RADIANT_ACT_PAGE_STATUS) {
		return -EINVAL;
	}
	p->state = page[1] & 0x0Fu;
	p->slot = page[1] >> 4;
	p->procedure = (uint16_t)radiant_act_get_le(&page[2], 2);
	p->reason = page[4];
	p->progress = page[5];
	p->remaining = page[6];
	p->seq = page[7] & 0x0Fu;
	p->reason_class = page[7] >> 4;
	return 0;
}

void radiant_act_p34_encode(const struct radiant_act_p34 *p, uint8_t out[8])
{
	out[0] = RADIANT_ACT_PAGE_EVENT;
	radiant_act_put_le(&out[1], p->event, 2);
	out[3] = p->code;
	memcpy(&out[4], p->data, 4);
}

int radiant_act_p34_decode(const uint8_t page[8], struct radiant_act_p34 *p)
{
	if (page[0] != RADIANT_ACT_PAGE_EVENT) {
		return -EINVAL;
	}
	p->event = (uint16_t)radiant_act_get_le(&page[1], 2);
	p->code = page[3];
	memcpy(p->data, &page[4], 4);
	return 0;
}

void radiant_act_p35_head(const struct radiant_act_p35 *p, uint8_t out[4])
{
	uint16_t word = (uint16_t)((p->counter_lo & 0xFFFu) |
				   ((uint16_t)(p->age_code & 0x0Fu) << 12));

	out[0] = RADIANT_ACT_PAGE_INPUT;
	out[1] = (uint8_t)((p->control & 0x0Fu) | ((p->action & 3u) << 4) |
			   ((p->press_lo & 3u) << 6));
	radiant_act_put_le(&out[2], word, 2);
}

int radiant_act_p35_decode(const uint8_t page[8], struct radiant_act_p35 *p)
{
	uint16_t word;

	if (page[0] != RADIANT_ACT_PAGE_INPUT) {
		return -EINVAL;
	}
	word = (uint16_t)radiant_act_get_le(&page[2], 2);
	p->control = page[1] & 0x0Fu;
	p->action = (page[1] >> 4) & 3u;
	p->press_lo = page[1] >> 6;
	p->counter_lo = word & 0xFFFu;
	p->age_code = (uint8_t)(word >> 12);
	return 0;
}

/* ── Pages 48 and 49 ────────────────────────────────────────────────────── */

void radiant_act_p48_encode(const struct radiant_act_p48 *p, uint8_t out[8])
{
	out[0] = RADIANT_ACT_PAGE_DISCOVERY;
	out[1] = p->kind;
	radiant_act_put_le(&out[2], p->session_id, 4);
	out[6] = p->config_rev;
	out[7] = p->state_rev;
}

int radiant_act_p48_decode(const uint8_t page[8], struct radiant_act_p48 *p)
{
	if (page[0] != RADIANT_ACT_PAGE_DISCOVERY) {
		return -EINVAL;
	}
	p->kind = page[1];
	p->session_id = (uint32_t)radiant_act_get_le(&page[2], 4);
	p->config_rev = page[6];
	p->state_rev = page[7];
	return 0;
}

uint8_t radiant_act_policy_byte(const struct radiant_act_p49_policy *p)
{
	return (uint8_t)((p->pairing_policy & 3u) |
			 ((p->button_window ? 1u : 0u) << 2) |
			 ((p->app_route ? 1u : 0u) << 3) |
			 ((p->ble_level4 ? 1u : 0u) << 4) |
			 ((p->has_ble ? 1u : 0u) << 5) |
			 ((p->has_radiant ? 1u : 0u) << 6) |
			 ((p->x_auth ? 1u : 0u) << 7));
}

int radiant_act_p49_encode(const struct radiant_act_p49 *p, uint8_t out[8])
{
	out[0] = RADIANT_ACT_PAGE_DISCOVERY_2;
	out[1] = p->subpage;
	switch (p->subpage) {
	case 0:
		radiant_act_put_le(&out[2], p->features.features, 4);
		out[6] = p->features.profile_version;
		out[7] = p->features.table_size;
		return 0;
	case 1:
		out[2] = radiant_act_policy_byte(&p->policy);
		out[3] = p->policy.open_role;
		out[4] = (uint8_t)((p->policy.latency_radiant & 0x0Fu) |
				   ((p->policy.latency_ble & 0x0Fu) << 4));
		out[5] = p->policy.comm_loss;
		radiant_act_put_le(&out[6], p->policy.t_s, 2);
		return 0;
	case 2:
		radiant_act_put_le(&out[2], p->commands.set_00, 2);
		radiant_act_put_le(&out[4], p->commands.set_10, 2);
		radiant_act_put_le(&out[6], p->commands.set_20, 2);
		return 0;
	case 3:
		out[2] = p->anchor.generation;
		radiant_act_put_le(&out[3], p->anchor.key_epoch, 2);
		radiant_act_put_le(&out[5], p->anchor.message_index & 0xFFFFFFu, 3);
		return 0;
	default:
		memset(out, 0xFF, 8);
		return -EINVAL;
	}
}

int radiant_act_p49_decode(const uint8_t page[8], struct radiant_act_p49 *p)
{
	if (page[0] != RADIANT_ACT_PAGE_DISCOVERY_2) {
		return -EINVAL;
	}
	memset(p, 0, sizeof(*p));
	p->subpage = page[1];
	switch (page[1]) {
	case 0:
		p->features.features = (uint32_t)radiant_act_get_le(&page[2], 4);
		p->features.profile_version = page[6];
		p->features.table_size = page[7];
		return 0;
	case 1:
		p->policy.pairing_policy = page[2] & 3u;
		p->policy.button_window = (page[2] >> 2) & 1u;
		p->policy.app_route = (page[2] >> 3) & 1u;
		p->policy.ble_level4 = (page[2] >> 4) & 1u;
		p->policy.has_ble = (page[2] >> 5) & 1u;
		p->policy.has_radiant = (page[2] >> 6) & 1u;
		p->policy.x_auth = (page[2] >> 7) & 1u;
		p->policy.open_role = page[3];
		p->policy.latency_radiant = page[4] & 0x0Fu;
		p->policy.latency_ble = page[4] >> 4;
		p->policy.comm_loss = page[5];
		p->policy.t_s = (uint16_t)radiant_act_get_le(&page[6], 2);
		return 0;
	case 2:
		p->commands.set_00 = (uint16_t)radiant_act_get_le(&page[2], 2);
		p->commands.set_10 = (uint16_t)radiant_act_get_le(&page[4], 2);
		p->commands.set_20 = (uint16_t)radiant_act_get_le(&page[6], 2);
		return 0;
	case 3:
		p->anchor.generation = page[2];
		p->anchor.key_epoch = (uint16_t)radiant_act_get_le(&page[3], 2);
		p->anchor.message_index = (uint32_t)radiant_act_get_le(&page[5], 3);
		return 0;
	default:
		return -EINVAL;
	}
}

/* ── Pages 50 and 51 ────────────────────────────────────────────────────── */

void radiant_act_p50_form_encode(const struct radiant_act_p50_form *p,
				 uint8_t out[8])
{
	out[0] = RADIANT_ACT_PAGE_DESCRIPTOR;
	out[1] = p->parameter;
	out[2] = 0u;
	out[3] = p->type;
	out[4] = (uint8_t)((p->writable ? 1u : 0u) | ((p->list ? 1u : 0u) << 1) |
			   ((p->stationary ? 1u : 0u) << 2) |
			   ((p->persists ? 1u : 0u) << 3) |
			   ((p->set_class & 7u) << 4));
	out[5] = p->unit;
	out[6] = p->list_length;
	out[7] = p->value_length;
}

int radiant_act_p50_form_decode(const uint8_t page[8],
				struct radiant_act_p50_form *p)
{
	if (page[0] != RADIANT_ACT_PAGE_DESCRIPTOR || page[2] != 0u) {
		return -EINVAL;
	}
	p->parameter = page[1];
	p->type = page[3];
	p->writable = page[4] & 1u;
	p->list = (page[4] >> 1) & 1u;
	p->stationary = (page[4] >> 2) & 1u;
	p->persists = (page[4] >> 3) & 1u;
	p->set_class = (page[4] >> 4) & 7u;
	p->unit = page[5];
	p->list_length = page[6];
	p->value_length = page[7];
	return 0;
}

void radiant_act_p50_value_encode(uint8_t parameter, uint8_t subpage,
				  const uint8_t *data, size_t len,
				  uint8_t out[8])
{
	out[0] = RADIANT_ACT_PAGE_DESCRIPTOR;
	out[1] = parameter;
	out[2] = subpage;
	memset(&out[3], 0xFF, 5);
	if (data != NULL && len != 0u) {
		memcpy(&out[3], data, len > 5u ? 5u : len);
	}
}

void radiant_act_p50_name_encode(uint8_t parameter, uint8_t subpage,
				 uint8_t entry, const uint8_t chunk[4],
				 uint8_t out[8])
{
	out[0] = RADIANT_ACT_PAGE_DESCRIPTOR;
	out[1] = parameter;
	out[2] = subpage;
	out[3] = entry;
	memcpy(&out[4], chunk, 4);
}

void radiant_act_p51_encode(uint8_t parameter, uint8_t index,
			    const uint8_t *data, size_t len, uint8_t out[8])
{
	out[0] = RADIANT_ACT_PAGE_VALUE;
	out[1] = parameter;
	out[2] = index;
	memset(&out[3], 0xFF, 5);
	if (data != NULL && len != 0u) {
		memcpy(&out[3], data, len > 5u ? 5u : len);
	}
}

/* ── Pages 52, 53, 57 ───────────────────────────────────────────────────── */

void radiant_act_p52_summary_encode(const struct radiant_act_p52_summary *p,
				    uint8_t out[8])
{
	out[0] = RADIANT_ACT_PAGE_SESSIONS;
	out[1] = 0xFFu;
	out[2] = p->activity;
	out[3] = p->used;
	out[4] = p->total;
	out[5] = p->authority;
	out[6] = p->window;
	out[7] = 0xFFu;
}

void radiant_act_p52_row_encode(const struct radiant_act_p52_row *p,
				uint8_t out[8])
{
	out[0] = RADIANT_ACT_PAGE_SESSIONS;
	out[1] = p->row;
	out[2] = (uint8_t)((p->role & 0x0Fu) | ((p->transport & 1u) << 4) |
			   ((p->session_active ? 1u : 0u) << 5) |
			   ((p->description_held ? 1u : 0u) << 6));
	radiant_act_put_le(&out[3], p->key_id_lo, 2);
	out[5] = p->battery;
	out[6] = p->battery_status;
	out[7] = p->description_rev;
}

void radiant_act_p53_fault_encode(uint8_t index, uint8_t count,
				  const struct radiant_act_fault *f,
				  uint8_t out[8])
{
	out[0] = RADIANT_ACT_PAGE_FAULTS;
	out[1] = 0u;
	out[2] = (uint8_t)((index & 0x0Fu) | ((count & 0x0Fu) << 4));
	out[3] = f->severity;
	out[4] = f->part;
	out[5] = f->failure;
	out[6] = f->maker_code;
	out[7] = 0xFFu;
}

void radiant_act_p53_failed_encode(uint8_t slot, uint32_t failed,
				   uint8_t rate_capped, uint8_t out[8])
{
	out[0] = RADIANT_ACT_PAGE_FAULTS;
	out[1] = 0x10u;
	out[2] = slot;
	radiant_act_put_le(&out[3], failed & 0xFFFFFFu, 3);
	out[6] = rate_capped;
	out[7] = 0xFFu;
}

void radiant_act_p57_encode(uint8_t id, const uint8_t *value, size_t len,
			    uint8_t out[8])
{
	out[0] = RADIANT_ACT_PAGE_DECLARATION;
	out[1] = id;
	memset(&out[2], 0xFF, 6);
	if (value != NULL && len != 0u) {
		memcpy(&out[2], value, len > 6u ? 6u : len);
	}
}

/* ── Pages 60 and 61 ────────────────────────────────────────────────────── */

void radiant_act_p60_beacon_encode(const struct radiant_act_p60_beacon *p,
				   uint8_t out[8])
{
	out[0] = RADIANT_ACT_PAGE_PAIRING;
	out[1] = 0x06u;
	out[2] = p->kind;
	out[3] = (uint8_t)((p->window & 3u) | ((p->has_ble ? 1u : 0u) << 2) |
			   ((p->x_auth ? 1u : 0u) << 3));
	radiant_act_put_le(&out[4], p->position, 2);
	out[6] = p->room;
	out[7] = p->remaining_s;
}

void radiant_act_p60_result_encode(uint8_t status, uint8_t slot,
				   uint32_t key_id, uint8_t out[8])
{
	out[0] = RADIANT_ACT_PAGE_PAIRING;
	out[1] = 0x00u;
	out[2] = status;
	out[3] = slot;
	radiant_act_put_le(&out[4], key_id, 4);
}

int radiant_act_key_frame_encode(uint8_t page, uint8_t index,
				 const uint8_t set[36], uint8_t out[8])
{
	uint8_t chunk, count;

	if (page == RADIANT_ACT_PAGE_PAIRING) {
		if (index < 1u || index > RADIANT_ACT_PAIR_KEY_FRAMES) {
			return -EINVAL;
		}
		chunk = (uint8_t)(index - 1u);
		count = RADIANT_ACT_PAIR_BEACON_COUNT;
	} else if (page == RADIANT_ACT_PAGE_PAIRING_REPLY) {
		if (index >= RADIANT_ACT_PAIR_KEY_FRAMES) {
			return -EINVAL;
		}
		chunk = index;
		count = RADIANT_ACT_PAIR_KEY_FRAMES;
	} else {
		return -EINVAL;
	}
	out[0] = page;
	out[1] = (uint8_t)((index << 4) | (count - 1u));
	memcpy(&out[2], set + 6u * chunk, 6);
	return 0;
}

int radiant_act_root_frame_encode(uint8_t index, const uint8_t set[30],
				  uint8_t out[8])
{
	if (index >= RADIANT_ACT_PAIR_ROOT_FRAMES) {
		return -EINVAL;
	}
	out[0] = RADIANT_ACT_PAGE_PAIRING;
	out[1] = (uint8_t)((index << 4) | (RADIANT_ACT_PAIR_ROOT_FRAMES - 1u));
	memcpy(&out[2], set + 6u * index, 6);
	return 0;
}

void radiant_act_pair_decode(const uint8_t page[8],
			     struct radiant_act_pair_decoded *out)
{
	uint8_t b1 = page[1];
	uint8_t index = b1 >> 4;
	uint8_t count = (uint8_t)((b1 & 0x0Fu) + 1u);

	memset(out, 0, sizeof(*out));
	out->page = page[0];
	out->frame = RADIANT_ACT_PF_NONE;
	if (page[0] == RADIANT_ACT_PAGE_PAIRING && b1 == 0x06u) {
		out->frame = RADIANT_ACT_PF_BEACON;
		out->beacon.kind = page[2];
		out->beacon.window = page[3] & 3u;
		out->beacon.has_ble = (page[3] >> 2) & 1u;
		out->beacon.x_auth = (page[3] >> 3) & 1u;
		out->beacon.position = (uint16_t)radiant_act_get_le(&page[4], 2);
		out->beacon.room = page[6];
		out->beacon.remaining_s = page[7];
	} else if (page[0] == RADIANT_ACT_PAGE_PAIRING && b1 == 0x00u) {
		out->frame = RADIANT_ACT_PF_RESULT;
		out->status = page[2];
		out->slot = page[3];
		out->key_id = (uint32_t)radiant_act_get_le(&page[4], 4);
	} else if (page[0] == RADIANT_ACT_PAGE_PAIRING &&
		   count == RADIANT_ACT_PAIR_BEACON_COUNT && index >= 1u &&
		   index <= RADIANT_ACT_PAIR_KEY_FRAMES) {
		out->frame = RADIANT_ACT_PF_KEY;
	} else if (page[0] == RADIANT_ACT_PAGE_PAIRING &&
		   count == RADIANT_ACT_PAIR_ROOT_FRAMES &&
		   index < RADIANT_ACT_PAIR_ROOT_FRAMES) {
		out->frame = RADIANT_ACT_PF_ROOT;
	} else if (page[0] == RADIANT_ACT_PAGE_PAIRING_REPLY &&
		   count == RADIANT_ACT_PAIR_KEY_FRAMES &&
		   index < RADIANT_ACT_PAIR_KEY_FRAMES) {
		out->frame = RADIANT_ACT_PF_KEY;
	}
	if (out->frame == RADIANT_ACT_PF_KEY || out->frame == RADIANT_ACT_PF_ROOT) {
		out->index = index;
		memcpy(out->chunk, &page[2], 6);
	}
}

/* ── Page 70 ────────────────────────────────────────────────────────────── */

int radiant_act_p70_encode(const struct radiant_act_p70 *p, uint8_t out[8])
{
	uint8_t times = (uint8_t)((p->times & 0x7Fu) |
				  ((p->acknowledged ? 1u : 0u) << 7));

	out[0] = RADIANT_ACT_PAGE_REQUEST;
	if (p->command_type == RADIANT_ACT_REQ_DATA_PAGE) {
		radiant_act_put_le(&out[1], p->serial, 2);
		out[3] = p->descriptor_1;
		out[4] = p->descriptor_2;
		out[5] = times;
		out[6] = p->page;
		out[7] = RADIANT_ACT_REQ_DATA_PAGE;
		return 0;
	}
	if (p->command_type == RADIANT_ACT_REQ_RECORDS) {
		radiant_act_put_le(&out[1], p->operand, 2);
		out[3] = p->racp_opcode;
		out[4] = p->op;
		out[5] = times;
		out[6] = p->filter_type;
		out[7] = RADIANT_ACT_REQ_RECORDS;
		return 0;
	}
	return -EINVAL;
}

int radiant_act_p70_decode(const uint8_t page[8], struct radiant_act_p70 *p)
{
	if (page[0] != RADIANT_ACT_PAGE_REQUEST) {
		return -EINVAL;
	}
	memset(p, 0, sizeof(*p));
	p->command_type = page[7];
	if (page[7] == RADIANT_ACT_REQ_DATA_PAGE) {
		p->serial = (uint16_t)radiant_act_get_le(&page[1], 2);
		p->descriptor_1 = page[3];
		p->descriptor_2 = page[4];
		p->page = page[6];
	} else if (page[7] == RADIANT_ACT_REQ_RECORDS) {
		p->operand = (uint16_t)radiant_act_get_le(&page[1], 2);
		p->racp_opcode = page[3];
		p->op = page[4];
		p->filter_type = page[6];
	} else {
		return 0;
	}
	p->times = page[5] & 0x7Fu;
	p->acknowledged = (page[5] >> 7) & 1u;
	return 0;
}

/* ── Pages 80-82 ────────────────────────────────────────────────────────── */

void radiant_act_p80_encode(uint8_t out[8])
{
	static const uint8_t p80[8] = {80, 0xFF, 0xFF, 1, 0xFF, 0x00, 0x01, 0x00};

	memcpy(out, p80, 8);
}

void radiant_act_p81_encode(uint16_t devnum, uint8_t out[8])
{
	out[0] = 81u;
	out[1] = 0xFFu;
	out[2] = 0xFFu;
	out[3] = 1u;
	radiant_act_put_le(&out[4], devnum, 4);
}

void radiant_act_p82_encode(uint8_t level, uint8_t out[8])
{
	memset(out, 0xFF, 8);
	out[0] = 82u;
	out[6] = level;
}

/* ── Measurement record ─────────────────────────────────────────────────── */

void radiant_act_record_encode(uint8_t page, const struct radiant_act_record *r,
			       uint8_t out[8])
{
	out[0] = page;
	out[1] = r->quantity;
	radiant_act_put_le(&out[2], r->value, 2);
	out[4] = (uint8_t)((r->validity & 3u) | ((r->source & 3u) << 2) |
			   ((r->calibration & 3u) << 4) |
			   ((r->used ? 1u : 0u) << 6) |
			   ((r->triggered ? 1u : 0u) << 7));
	radiant_act_put_le(&out[5], r->age_ms, 2);
	out[7] = r->seq & 0x0Fu;
}

int radiant_act_record_decode(const uint8_t data[8],
			      struct radiant_act_record *r)
{
	r->quantity = data[1];
	r->value = (uint16_t)radiant_act_get_le(&data[2], 2);
	r->validity = data[4] & 3u;
	r->source = (data[4] >> 2) & 3u;
	r->calibration = (data[4] >> 4) & 3u;
	r->used = (data[4] >> 6) & 1u;
	r->triggered = (data[4] >> 7) & 1u;
	r->age_ms = (uint16_t)radiant_act_get_le(&data[5], 2);
	r->seq = data[7] & 0x0Fu;
	return 0;
}

/* ── Burst assembly ─────────────────────────────────────────────────────── */

void radiant_act_burst_asm_reset(struct radiant_act_burst_asm *a)
{
	a->n = 0u;
	a->expect = 0u;
}

size_t radiant_act_burst_asm_feed(struct radiant_act_burst_asm *a,
				  uint8_t seq, bool last,
				  const uint8_t payload[8])
{
	size_t len;

	if (seq == 0u) {
		a->n = 0u;
		a->expect = 1u;
	} else if (seq != a->expect || a->n == 0u) {
		radiant_act_burst_asm_reset(a);
		return 0u;
	} else {
		a->expect = (uint8_t)(1u + seq % 3u);
	}
	if (a->n >= 3u) {
		radiant_act_burst_asm_reset(a);
		return 0u;
	}
	memcpy(&a->buf[8u * a->n], payload, 8);
	a->n++;
	if (!last) {
		return 0u;
	}
	len = 8u * a->n;
	a->n = 0u;
	a->expect = 0u;
	return len;
}
