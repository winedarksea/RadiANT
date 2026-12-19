/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eq_ble_call.h - the kernel-free half of the component's BLE remote link
 * (CONFIG_EQUIPMENT_BLE_REMOTE, eq_ble_remote.c): which pairing call to
 * answer.
 *
 * Provenance: this project's own specification, docs/radiant-dual-radio.md
 * 5.5 ("Which remote joins": one per window; the component collects calls
 * for 1 s; two remotes fail it and it takes neither, never the stronger
 * signal) and docs/radiant-actuator.md 23.8 (the call: service data under
 * alias 0x0007, one byte, the role asked for). The role comes from the
 * window, never from the call (5.5), so the byte is read and not used.
 */
#ifndef EQ_BLE_CALL_H_
#define EQ_BLE_CALL_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EQ_CALL_COLLECT_MS 1000

/* An advertising report's data (length, type, value structures): true when
 * it carries the call (AD type 0x21, 128-bit service data, under the
 * RadiANT UUID with alias 0x0007). */
bool eq_call_parse(const uint8_t *ad, size_t len);

enum eq_call_verdict {
	EQ_CALL_WAIT = 0,    /* nothing heard, or still collecting */
	EQ_CALL_TAKE,        /* one remote called: connect to `addr` */
	EQ_CALL_TWO,         /* two or more: take neither */
};

struct eq_call {
	bool any;
	bool two;
	uint8_t addr[7];      /* type, then the 6 address bytes */
	int64_t t0;
};

void eq_call_reset(struct eq_call *c);
/* A call heard from `addr` (type byte then 6 bytes). */
void eq_call_heard(struct eq_call *c, int64_t now, const uint8_t addr[7]);
/* After the collection: the verdict (TAKE copies the address to `out`).
 * TAKE and TWO start the next collection. */
enum eq_call_verdict eq_call_decide(struct eq_call *c, int64_t now, uint8_t out[7]);

#ifdef __cplusplus
}
#endif

#endif /* EQ_BLE_CALL_H_ */
