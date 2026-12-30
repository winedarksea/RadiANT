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

/* A bonded remote was heard and answered, and never came to the link: it is there, and
 * advertises for a press that lives 1 s. For this long the scan for it is the fast one
 * above, in place of a window every 500 ms. A remote that is not there is never heard,
 * so it costs nothing at rest. */
#define EQ_RESCAN_MS               1000u
/* `ended`: when such a link was given up (ms), `any`: whether there was one. */
bool eq_rescan_fast(uint32_t now, uint32_t ended, bool any);
uint16_t eq_call_scan_interval(const struct eq_call *c);

void eq_call_reset(struct eq_call *c);
/* A call heard from `addr` (type byte then 6 bytes). */
void eq_call_heard(struct eq_call *c, int64_t now, const uint8_t addr[7]);
/* After the collection: the verdict (TAKE copies the address to `out`).
 * TAKE and TWO start the next collection. */
enum eq_call_verdict eq_call_decide(struct eq_call *c, int64_t now, uint8_t out[7]);

/* A remote that calls while both sides still have the old bond (5.5). Its call asks for
 * a new bond, so it ends the link that the old one encrypted, and the component must
 * give up its old bond first. The proof that the remote itself wants this: a link made
 * by its call was encrypted with the stored key, and the remote ended it at once. After
 * encryption nobody else can end a link with that reason: the message that does it is
 * authenticated. A link that is lost, or that this side ends, proves nothing. */
#define EQ_AGAIN_AT_ONCE_MS  1000   /* from encryption to the end; seen: 250 ms */
#define EQ_AGAIN_VALID_MS    10000  /* the proof; the next call is heard within 4 s */
#define EQ_AGAIN_LEFT_MS     5000   /* of the window, for the new pairing */
#define EQ_AGAIN_REASON      0x13u  /* remote user terminated connection */

struct eq_again {
	bool linked;          /* a link made by a call, with a bond stored */
	bool secured;
	bool proven;
	uint8_t link;
	uint8_t addr[7];
	int64_t t;            /* encrypted, then proven */
};

/* The window closed: a proof does not outlive it. */
void eq_again_reset(struct eq_again *a);
/* Connected by a call. `link`: its connection index. */
void eq_again_linked(struct eq_again *a, uint8_t link, const uint8_t addr[7], bool bonded);
void eq_again_secured(struct eq_again *a, int64_t now, uint8_t link);
void eq_again_ended(struct eq_again *a, int64_t now, uint8_t link, uint8_t reason);
/* A call from `addr` is about to be answered: true, once, when its old bond goes first.
 * `left_ms`: what is left of the window. */
bool eq_again_take(struct eq_again *a, int64_t now, int64_t left_ms, const uint8_t addr[7]);

#ifdef __cplusplus
}
#endif

#endif /* EQ_BLE_CALL_H_ */
