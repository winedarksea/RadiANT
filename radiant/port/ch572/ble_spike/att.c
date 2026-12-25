/* SPDX-License-Identifier: Apache-2.0 */
/*
 * att.c - the spike's attribute server: a device name and a Fitness Machine
 * with its feature and indoor bike data, encoded by RadiANT's own FTMS code.
 */

#include <string.h>

#include <radiant/radiant_ble_ftms.h>
#include <radiant/radiant_ble_ftms_data.h>

#include "ble_link.h"
#include "ch572_board.h"

#define H_BIKE 8u
#define H_CCCD 9u
#define H_LAST 9u

static const uint8_t name[] = {'C', 'H', '5', '7', '2', 'S', 'P'};
static uint8_t cccd;
static uint32_t notified_ms;

/* type, and the value for a declaration */
static const struct {
	uint16_t type;
	uint8_t len;
	uint8_t v[5];
} table[H_LAST] = {
	{0x2800, 2, {0x00, 0x18}},
	{0x2803, 5, {0x02, 3, 0, 0x00, 0x2A}},
	{0x2A00, 0, {0}},
	{0x2800, 2, {0x26, 0x18}},
	{0x2803, 5, {0x02, 6, 0, 0xCC, 0x2A}},
	{0x2ACC, 0, {0}},
	{0x2803, 5, {0x10, 8, 0, 0xD2, 0x2A}},
	{0x2AD2, 0, {0}},
	{0x2902, 0, {0}},
};

static uint16_t get16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

static void put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static uint8_t bike(uint8_t *out, uint8_t cap)
{
	struct radiant_ble_ftms_indoor_bike_data d = {
		.flags = RADIANT_BLE_FTMS_IBD_INST_CADENCE | RADIANT_BLE_FTMS_IBD_INST_POWER,
		.speed = 3000u,
		.cadence = 180u,
		.power_w = (int16_t)(200u + ch572_uptime_ms() / 1000u % 50u),
	};
	int n = radiant_ble_ftms_indoor_bike_data_encode(&d, out, cap);

	return n < 0 ? 0u : (uint8_t)n;
}

/* The value of handle h; out has room for 22. */
static uint8_t value(uint16_t h, uint8_t *out)
{
	static const struct radiant_ble_ftms_caps caps = {
		/* Cadence and power measurement (FTMS, 4.3.1.1). */
		.features = (1u << 1) | (1u << 14),
	};

	switch (h) {
	case 3u:
		memcpy(out, name, sizeof(name));
		return sizeof(name);
	case 6u:
		return (uint8_t)radiant_ble_ftms_feature_encode(&caps, out);
	case H_CCCD:
		put16(out, cccd);
		return 2u;
	default:
		memcpy(out, table[h - 1u].v, table[h - 1u].len);
		return table[h - 1u].len;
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

uint8_t att_request(const uint8_t *in, uint8_t len, uint8_t *out)
{
	uint16_t from = len >= 3u ? get16(&in[1]) : 0u;
	uint16_t to = len >= 5u ? get16(&in[3]) : 0u;
	uint8_t n = 2u;

	switch (in[0]) {
	case 0x02: /* MTU */
		out[0] = 0x03;
		put16(&out[1], 23u);
		return 3u;
	case 0x04: /* Find Information */
		for (uint16_t h = from; h >= 1u && h <= to && h <= H_LAST && n + 4u <= 23u; h++) {
			put16(&out[n], h);
			put16(&out[n + 2u], table[h - 1u].type);
			n += 4u;
		}
		out[0] = 0x05;
		out[1] = 1u;
		break;
	case 0x08: /* Read By Type */
	case 0x10: /* Read By Group Type */
		if (len != 7u) {
			return error(in[0], from, 0x0A, out);
		}
		out[0] = in[0] + 1u;
		out[1] = 0u;
		for (uint16_t h = from; h >= 1u && h <= to && h <= H_LAST; h++) {
			uint8_t v[22];
			uint8_t l, at = in[0] == 0x10u ? 4u : 2u;

			if (table[h - 1u].type != get16(&in[5]) || h == H_BIKE) {
				continue;
			}
			l = value(h, v);
			if (out[1] != 0u && out[1] != at + l) {
				break;
			}
			if ((uint8_t)(n + at + l) > 23u) {
				break;
			}
			out[1] = at + l;
			put16(&out[n], h);
			if (at == 4u) {
				put16(&out[n + 2u], h == 1u ? 3u : H_LAST);
			}
			memcpy(&out[n + at], v, l);
			n += at + l;
		}
		break;
	case 0x06: /* Find By Type Value */
		n = 1u;
		out[0] = 0x07;
		for (uint16_t h = from; len == 9u && h >= 1u && h <= to && h <= H_LAST; h++) {
			if (table[h - 1u].type == 0x2800u && get16(&in[5]) == 0x2800u &&
			    memcmp(table[h - 1u].v, &in[7], 2u) == 0) {
				put16(&out[n], h);
				put16(&out[n + 2u], h == 1u ? 3u : H_LAST);
				n += 4u;
			}
		}
		return n > 1u ? n : error(in[0], from, 0x0A, out);
	case 0x0A: /* Read */
		if (from < 1u || from > H_LAST) {
			return error(in[0], from, 0x01, out);
		}
		if (from == H_BIKE) {
			return error(in[0], from, 0x02, out);
		}
		out[0] = 0x0B;
		return 1u + value(from, &out[1]);
	case 0x0C: /* Read Blob: nothing here is that long */
		return error(in[0], from, 0x0B, out);
	case 0x12: /* Write */
		if (from != H_CCCD || len < 4u) {
			return error(in[0], from, 0x03, out);
		}
		cccd = in[3] & 1u;
		out[0] = 0x13;
		return 1u;
	default:
		/* Commands (bit 6) and confirmations are not answered. */
		return (in[0] & 0x40u) != 0u || in[0] == 0x1Eu ? 0u
							      : error(in[0], 0u, 0x06, out);
	}
	return n > 2u ? n : error(in[0], from, 0x0A, out);
}

uint8_t att_notification(uint8_t *out)
{
	uint32_t ms = ch572_uptime_ms();

	if (cccd == 0u || ms - notified_ms < 1000u) {
		return 0u;
	}
	notified_ms = ms;
	out[0] = 0x1B;
	put16(&out[1], H_BIKE);
	return 3u + bike(&out[3], 20u);
}

void att_reset(void)
{
	cccd = 0u;
}
