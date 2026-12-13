/* SPDX-License-Identifier: Apache-2.0 */
/*
 * light_ctrl_cmd.h - the text of a bike light command and of its result
 * (CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL), pure so that
 * tests/light_ctrl_cmd covers it on native_sim. The queue, the radio and
 * MQTT are in light_ctrl.c and mqtt_sink.c.
 *
 * Command topic:  radiant/<bridge id>/<binding uuid>/light/set
 * Payloads:       "connect", "mode <1-63>[ all]", "off[ all]", "disconnect",
 *                 "join <main light's binding uuid, 16 lower-case hex>",
 *                 "sync off", "sync on" (group sync across riders, page 0xFA)
 * Result topic:   radiant/<bridge id>/<binding uuid>/light/result
 * Result payload: "<command> <ok|failed|lost|busy|no_light|no_network|refused>"
 */

#ifndef LIGHT_CTRL_CMD_H_
#define LIGHT_CTRL_CMD_H_

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum light_ctrl_op {
	LIGHT_CTRL_OP_NONE = 0,
	LIGHT_CTRL_OP_CONNECT,
	LIGHT_CTRL_OP_MODE,
	LIGHT_CTRL_OP_OFF,
	LIGHT_CTRL_OP_DISCONNECT,
	LIGHT_CTRL_OP_JOIN,
	LIGHT_CTRL_OP_SYNC,
};

struct light_ctrl_req {
	uint32_t source;      /* binding index */
	uint8_t  op;          /* enum light_ctrl_op */
	uint8_t  mode;        /* LIGHT_CTRL_OP_MODE: 1-63 */
	bool     all;         /* mode/off: every light of this main's network */
	bool     sync_on;     /* LIGHT_CTRL_OP_SYNC: on, else off */
	uint64_t main_uuid;   /* LIGHT_CTRL_OP_JOIN: the main light's binding */
	uint32_t main_source; /* ...its binding index, filled by the caller */
	uint64_t uuid;        /* the binding's uuid when queued; 0: not checked */
};

static inline const char *light_ctrl_op_name(uint8_t op)
{
	switch (op) {
	case LIGHT_CTRL_OP_CONNECT:    return "connect";
	case LIGHT_CTRL_OP_MODE:       return "mode";
	case LIGHT_CTRL_OP_OFF:        return "off";
	case LIGHT_CTRL_OP_DISCONNECT: return "disconnect";
	case LIGHT_CTRL_OP_JOIN:       return "join";
	case LIGHT_CTRL_OP_SYNC:       return "sync";
	default:                       return "?";
	}
}

static inline bool light_ctrl_word(const char *p, size_t len, const char *w)
{
	size_t n = strlen(w);

	return len == n && memcmp(p, w, n) == 0;
}

/* 16 lower-case hex digits (the sink writes lower case). 0, or -EINVAL. */
static inline int light_ctrl_hex16(const char *p, uint64_t *out)
{
	uint64_t v = 0u;

	for (size_t i = 0u; i < 16u; i++) {
		char c = p[i];
		uint8_t d;

		if (c >= '0' && c <= '9') {
			d = (uint8_t)(c - '0');
		} else if (c >= 'a' && c <= 'f') {
			d = (uint8_t)(c - 'a' + 10);
		} else {
			return -EINVAL;
		}
		v = (v << 4) | d;
	}
	*out = v;
	return 0;
}

/* A command payload (not NUL-terminated; trailing spaces, CR and LF
 * ignored). 0, or -EINVAL. `source` is left to the caller. */
static inline int light_ctrl_parse(const char *p, size_t len, struct light_ctrl_req *r)
{
	if (p == NULL || r == NULL) {
		return -EINVAL;
	}
	while (len > 0u && (p[len - 1u] == ' ' || p[len - 1u] == '\r' ||
			    p[len - 1u] == '\n')) {
		len--;
	}
	r->mode = 0u;
	r->all = false;
	r->sync_on = false;
	r->uuid = 0u;
	r->main_uuid = 0u;
	if (len > 4u && memcmp(&p[len - 4u], " all", 4u) == 0 &&
	    (light_ctrl_word(p, len - 4u, "off") ||
	     (len - 4u > 5u && memcmp(p, "mode ", 5u) == 0))) {
		r->all = true;
		len -= 4u;
	}
	if (len == 5u + 16u && memcmp(p, "join ", 5u) == 0) {
		if (light_ctrl_hex16(&p[5], &r->main_uuid) != 0) {
			return -EINVAL;
		}
		r->op = LIGHT_CTRL_OP_JOIN;
		return 0;
	}
	if (light_ctrl_word(p, len, "connect")) {
		r->op = LIGHT_CTRL_OP_CONNECT;
		return 0;
	}
	if (light_ctrl_word(p, len, "off")) {
		r->op = LIGHT_CTRL_OP_OFF;
		return 0;
	}
	if (light_ctrl_word(p, len, "disconnect")) {
		r->op = LIGHT_CTRL_OP_DISCONNECT;
		return 0;
	}
	if (light_ctrl_word(p, len, "sync off") || light_ctrl_word(p, len, "sync on")) {
		r->op = LIGHT_CTRL_OP_SYNC;
		r->sync_on = len == 7u;
		return 0;
	}
	if (len >= 6u && len <= 7u && memcmp(p, "mode ", 5u) == 0) {
		unsigned int v = 0u;

		for (size_t i = 5u; i < len; i++) {
			if (p[i] < '0' || p[i] > '9') {
				return -EINVAL;
			}
			v = v * 10u + (unsigned int)(p[i] - '0');
		}
		if (v < 1u || v > 63u) {
			return -EINVAL;
		}
		r->op = LIGHT_CTRL_OP_MODE;
		r->mode = (uint8_t)v;
		return 0;
	}
	return -EINVAL;
}

/* The binding uuid in a command topic "radiant/<bridge>/<16 hex>/light/set"
 * for this bridge. 0, or -EINVAL for any other topic. */
static inline int light_ctrl_topic_uuid(const char *t, size_t len, const char *bridge,
					uint64_t *uuid)
{
	static const char head[] = "radiant/";
	static const char tail[] = "/light/set";
	size_t hl = sizeof(head) - 1u;
	size_t bl;
	size_t tl = sizeof(tail) - 1u;

	if (t == NULL || bridge == NULL || uuid == NULL) {
		return -EINVAL;
	}
	bl = strlen(bridge);
	if (len != hl + bl + 1u + 16u + tl || memcmp(t, head, hl) != 0 ||
	    memcmp(t + hl, bridge, bl) != 0 || t[hl + bl] != '/' ||
	    memcmp(t + hl + bl + 1u + 16u, tail, tl) != 0) {
		return -EINVAL;
	}
	return light_ctrl_hex16(&t[hl + bl + 1u], uuid);
}

#endif /* LIGHT_CTRL_CMD_H_ */
