/* SPDX-License-Identifier: Apache-2.0 */
/* ble_att.c - see ble_att.h. */

#include <stddef.h>
#include <string.h>

#include "ble_att.h"

#define PRIMARY 0x2800u
#define CHARACTERISTIC 0x2803u
#define CLIENT_CONFIG 0x2902u

enum {
	E_HANDLE = 0x01,
	E_READ = 0x02,
	E_WRITE = 0x03,
	E_PDU = 0x04,
	E_REQUEST = 0x06,
	E_OFFSET = 0x07,
	E_NOT_FOUND = 0x0A,
	E_LENGTH = 0x0D,
	E_GROUP = 0x10,
	E_VALUE = 0x13,
};

static const struct ble_att_server *server;
static uint8_t config[BLE_ATT_CONFIGS_MAX]; /* in the table's order */
static bool indicating;

static uint16_t get16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

static void put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static const struct ble_att_attr *at(uint16_t h)
{
	return &server->table[h - 1u];
}

/* The client configurations below h. */
static uint8_t configs_below(uint16_t h)
{
	uint8_t n = 0u;

	for (uint16_t i = 1u; i < h; i++) {
		n += at(i)->type == CLIENT_CONFIG;
	}
	return n;
}

/* The state of the client configuration at h. */
static uint8_t *config_of(uint16_t h)
{
	return &config[configs_below(h)];
}

/* A characteristic's value; 0 if the table has none. */
static uint16_t handle_of(uint16_t uuid)
{
	for (uint16_t h = 1u; h <= server->count; h++) {
		if (at(h)->type == uuid) {
			return h;
		}
	}
	return 0u;
}

/* The last handle of the service at h. */
static uint16_t group_end(uint16_t h)
{
	while (h < server->count && at(h + 1u)->type != PRIMARY) {
		h++;
	}
	return h;
}

static bool readable(uint16_t h)
{
	uint16_t t = at(h)->type;

	return t == PRIMARY || t == CHARACTERISTIC || t == CLIENT_CONFIG ||
	       (at(h)->props & BLE_ATT_READ) != 0u;
}

/* The value at h; out has room for BLE_ATT_VALUE_MAX. */
static uint8_t value(uint16_t h, uint8_t *out)
{
	const struct ble_att_attr *a = at(h);

	switch (a->type) {
	case PRIMARY:
		put16(out, a->uuid);
		return 2u;
	case CHARACTERISTIC:
		out[0] = a->props;
		put16(&out[1], h + 1u);
		put16(&out[3], a->uuid);
		return 5u;
	case CLIENT_CONFIG:
		put16(out, *config_of(h));
		return 2u;
	default:
		return server->read(a->type, out);
	}
}

static uint8_t error(uint8_t op, uint16_t h, uint8_t why, uint8_t *out)
{
	out[0] = 0x01;
	out[1] = op;
	put16(&out[2], h);
	out[4] = why;
	return 5u;
}

static uint8_t find_information(uint16_t from, uint16_t to, uint8_t *out)
{
	uint8_t n = 2u;

	out[0] = 0x05;
	out[1] = 1u;
	for (uint16_t h = from; h <= to && n + 4u <= BLE_ATT_MTU; h++) {
		put16(&out[n], h);
		put16(&out[n + 2u], at(h)->type);
		n += 4u;
	}
	return n;
}

static uint8_t find_service(const uint8_t *in, uint8_t len, uint16_t from, uint16_t to,
			    uint8_t *out)
{
	uint8_t n = 1u;

	out[0] = 0x07;
	for (uint16_t h = from; len == 9u && h <= to && n + 4u <= BLE_ATT_MTU; h++) {
		if (get16(&in[5]) == PRIMARY && at(h)->type == PRIMARY &&
		    at(h)->uuid == get16(&in[7])) {
			put16(&out[n], h);
			put16(&out[n + 2u], group_end(h));
			n += 4u;
		}
	}
	return n > 1u ? n : error(in[0], from, E_NOT_FOUND, out);
}

/* Read By Type and Read By Group Type: a list of equally long entries. */
static uint8_t read_by_type(const uint8_t *in, uint8_t len, uint16_t from, uint16_t to,
			    uint8_t *out)
{
	bool group = in[0] == 0x10u;
	uint8_t head = group ? 4u : 2u;
	uint8_t n = 2u;

	if (group && (len != 7u || get16(&in[5]) != PRIMARY)) {
		return error(in[0], from, E_GROUP, out);
	}
	out[0] = in[0] + 1u;
	out[1] = 0u;
	/* Of the types with 16 bytes the table has none. */
	for (uint16_t h = from; len == 7u && h <= to; h++) {
		uint8_t v[BLE_ATT_VALUE_MAX];
		uint8_t l;

		if (at(h)->type != get16(&in[5])) {
			continue;
		}
		if (!readable(h)) {
			if (n == 2u) {
				return error(in[0], h, E_READ, out);
			}
			break;
		}
		l = value(h, v);
		if (l > BLE_ATT_MTU - 2u - head) {
			l = BLE_ATT_MTU - 2u - head;
		}
		if (n == 2u) {
			out[1] = head + l;
		} else if (out[1] != head + l || n + out[1] > BLE_ATT_MTU) {
			break;
		}
		put16(&out[n], h);
		if (group) {
			put16(&out[n + 2u], group_end(h));
		}
		memcpy(&out[n + head], v, l);
		n += head + l;
	}
	return n > 2u ? n : error(in[0], from, E_NOT_FOUND, out);
}

static uint8_t read(uint8_t op, uint16_t h, uint16_t offset, uint8_t *out)
{
	uint8_t v[BLE_ATT_VALUE_MAX];
	uint8_t l;

	if (!readable(h)) {
		return error(op, h, E_READ, out);
	}
	l = value(h, v);
	if (offset > l) {
		return error(op, h, E_OFFSET, out);
	}
	out[0] = op + 1u;
	memcpy(&out[1], &v[offset], l - offset);
	return (uint8_t)(1u + l - offset);
}

static uint8_t write(uint16_t h, const uint8_t *v, uint8_t len, uint8_t *out)
{
	const struct ble_att_attr *a = at(h);
	uint8_t why = 0u;

	if (a->type == CLIENT_CONFIG) {
		uint16_t want = len == 2u ? get16(v) : 0u;
		/* Bit 0 asks for notifications, bit 1 for indications. */
		uint16_t can = a->props >> 4;

		if (len != 2u) {
			why = E_LENGTH;
		} else if ((want & ~can) != 0u) {
			why = E_VALUE;
		} else {
			*config_of(h) = (uint8_t)want;
		}
	} else if (a->type == PRIMARY || a->type == CHARACTERISTIC ||
		   (a->props & BLE_ATT_WRITE) == 0u) {
		why = E_WRITE;
	} else {
		why = server->write(a->type, v, len);
	}
	if (why != 0u) {
		return error(0x12, h, why, out);
	}
	out[0] = 0x13;
	return 1u;
}

uint8_t ble_att_request(const uint8_t *in, uint8_t len, uint8_t *out)
{
	/* The shortest that each request may be; 0: not one we know. */
	static const uint8_t shortest[] = {
		[0x02] = 3u, [0x04] = 5u, [0x06] = 7u, [0x08] = 7u,
		[0x0A] = 3u, [0x0C] = 5u, [0x10] = 7u, [0x12] = 3u,
	};
	uint8_t op = in[0];
	uint16_t from, to;

	if (op == 0x1Eu) { /* confirmation */
		indicating = false;
		return 0u;
	}
	/* Commands (bit 6) and what only a server sends (odd): no answer. */
	if ((op & 0x41u) != 0u) {
		return 0u;
	}
	if (op >= sizeof(shortest) || shortest[op] == 0u) {
		return error(op, 0u, E_REQUEST, out);
	}
	if (len < shortest[op]) {
		return error(op, 0u, E_PDU, out);
	}
	if (op == 0x02u) {
		out[0] = 0x03;
		put16(&out[1], BLE_ATT_MTU);
		return 3u;
	}
	from = get16(&in[1]);
	if (op == 0x0Au || op == 0x0Cu || op == 0x12u) { /* one handle */
		if (from == 0u || from > server->count) {
			return error(op, from, E_HANDLE, out);
		}
		if (op == 0x12u) {
			return write(from, &in[3], len - 3u, out);
		}
		return read(op, from, op == 0x0Cu ? get16(&in[3]) : 0u, out);
	}
	to = get16(&in[3]);
	if (from == 0u || from > to) {
		return error(op, from, E_HANDLE, out);
	}
	if (from > server->count) {
		return error(op, from, E_NOT_FOUND, out);
	}
	if (to > server->count) {
		to = server->count;
	}
	if (op == 0x04u) {
		return find_information(from, to, out);
	}
	return op == 0x06u ? find_service(in, len, from, to, out)
			   : read_by_type(in, len, from, to, out);
}

uint8_t ble_att_outgoing(uint8_t *out)
{
	uint16_t uuid = 0u;
	uint8_t n = 0u;

	if (!indicating) {
		n = server->indication(&uuid, &out[3]);
		indicating = n != 0u;
		out[0] = 0x1D;
	}
	if (n == 0u) {
		n = server->notification(&uuid, &out[3]);
		out[0] = 0x1B;
	}
	if (n == 0u) {
		return 0u;
	}
	put16(&out[1], handle_of(uuid));
	return 3u + n;
}

bool ble_att_wants(uint16_t uuid, uint8_t how)
{
	uint16_t h = handle_of(uuid);

	return h != 0u && h < server->count && at(h + 1u)->type == CLIENT_CONFIG &&
	       (*config_of(h + 1u) & (how >> 4)) != 0u;
}

bool ble_att_indicating(void)
{
	return indicating;
}

void ble_att_closed(void)
{
	memset(config, 0, sizeof(config));
	indicating = false;
	server->closed();
}

bool ble_att_init(const struct ble_att_server *s)
{
	server = s;
	return configs_below(s->count + 1u) <= BLE_ATT_CONFIGS_MAX;
}
