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

/* The call scan, in 0.625 ms. While nobody has called: 30 ms every 300 ms,
 * so a RadiANT master at 120 Hz keeps about 85 % of its slots (4 to 5 of each
 * 36 lost) for the RadiANT remotes and gear changers that pair in the same
 * window; a remote that advertises every 30-60 ms is heard within 2.5 s at
 * P99. 300 ms and not 250 or 500: an 8190-count listener (250 ms) is never
 * covered twice running. While a call is being collected (EQ_CALL_COLLECT_MS)
 * and answered: 30 ms every 60 ms, so a second remote that calls is heard
 * (5.5) and the connection is made at once. */
#define EQ_CALL_SCAN_WINDOW        48u
#define EQ_CALL_SCAN_INTERVAL      480u
#define EQ_CALL_SCAN_INTERVAL_FAST 96u
uint16_t eq_call_scan_interval(const struct eq_call *c);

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
