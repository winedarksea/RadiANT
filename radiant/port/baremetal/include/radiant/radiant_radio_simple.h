/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_radio_simple.h - a radio backend for simple chips, shared.
 *
 * radiant_radio_simple.c implements radiant_radio_hal.h for a radio that can
 * do little: one operation at a time, one address per receive, a fixed frame
 * length, "send now" and "listen now". It owns everything that is the same on
 * all of them: request checks, the software CRC, windows, late arms, aborts,
 * and the rule that each operation ends with exactly one terminal event. A
 * chip supplies the functions below and the constants in its own
 * "radiant_radio_simple_chip.h", which must be on the include path:
 *
 *   RS_TX_LEAD_US(alen)    rs_chip_tx_go() to the end of an `alen`-byte
 *                          address on the air
 *   RS_RX_LEAD_US(alen)    rs_chip_rx_go() to the end of the earliest address
 *                          it can still hear whole
 *   RS_ISR_LEAD_US         the alarm fires this long before a trigger; the
 *                          handler spins the rest
 *   RS_LATE_LIMIT_US       a transmit later than this is not sent
 *   RS_WIN_MARGIN_US       listening past a window's last acceptable frame
 *   RS_HW_RX_MAX_US        one hardware receive; longer windows go on in
 *                          another one
 *   RS_DONE_GUARD_US       the chip never said it ended: give up after this
 *   RS_KEEPALIVE_US        an idle alarm, so that the clock is read often
 *                          enough to see every wrap
 *   RS_FAST                an attribute for the code with a deadline (empty,
 *                          or a RAM section)
 *   RS_FAST_DATA           the same for its table; may be left out
 *
 * rs_chip_init() and rs_chip_enable() are called from the main loop,
 * radiant_radio_now() from anywhere, and all others with interrupts masked or
 * from the radio's own interrupts. The rs_on_*() calls and rs_alarm_isr() come
 * from interrupts of one priority, so they never nest.
 */

#ifndef RADIANT_RADIO_SIMPLE_H_
#define RADIANT_RADIO_SIMPLE_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_radio_hal.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Body and CRC, the longest frame. */
#define RS_FRAME_MAX 40u

/* ── What the chip supplies ───────────────────────────────────────────── */

extern const struct radiant_radio_caps rs_chip_caps;

/* The chip also supplies radiant_radio_now() itself: 64 bits of microseconds,
 * never backwards, from any context. It is called very often. */

/* rs_alarm_isr() once, at `t` or as soon as possible after it. Replaces the
 * alarm before it. May come early if `t` is out of the timer's reach. */
void rs_chip_alarm_at(radiant_time_t t);
/* No alarm, and none pending. */
void rs_chip_alarm_stop(void);

/* Once, before anything else: the clock runs from here on. */
void rs_chip_init(void);
int rs_chip_enable(void);
void rs_chip_disable(void);

/* Everything about the next transmit but its instant. `data` is what follows
 * the address, CRC included, first byte first; copy it. False: cannot. */
bool rs_chip_tx_load(uint8_t rf_index, const struct radiant_tx_power *power, const uint8_t *addr,
		     uint8_t addr_len, const uint8_t *data, uint8_t len);
void rs_chip_tx_go(void);
/* The same for receiving, `len` bytes after the address. */
bool rs_chip_rx_load(uint8_t rf_index, const uint8_t *addr, uint8_t addr_len, uint8_t len);
/* Listen now, for a frame whose address ends within `span_us`. */
void rs_chip_rx_go(uint32_t span_us);
/* End what rs_chip_*_go() started: on return it has ended, no rs_on_*() comes
 * for it, and another may start. Wait here if the chip needs it. */
void rs_chip_stop(void);

/* ── What the chip calls, from its interrupts ─────────────────────────── */

void rs_alarm_isr(void);
void rs_on_tx_done(void);
/* A frame for the loaded address: `len` bytes as loaded, its address ended at
 * `t_sync`. The hardware receive is over. */
void rs_on_rx_frame(const uint8_t *data, radiant_time_t t_sync, bool has_rssi, int8_t rssi_dbm);
/* The hardware receive ended with no frame. */
void rs_on_rx_none(void);

/* ── Counters, for a port's console ───────────────────────────────────── */

struct rs_stats {
	uint32_t tx_ok, tx_failed;
	uint32_t rx_ok, rx_crc_fail, window_drops;
	uint32_t late;       /* the alarm came too late */
	uint32_t arm_late, arm_busy;
	uint32_t engine_lost; /* the chip never said it ended */
	uint32_t spurious, aborts;
	uint32_t late_max_us; /* the worst trigger, against its plan */
	uint32_t replies;     /* transmits armed right after a frame, and the */
	int32_t reply_left_min_us; /* least time one had left before its alarm */
	int32_t reply_left_sum_us; /* and all of them, for the mean */
	uint32_t windows;     /* receives started for a new window */
	uint32_t window_us;   /* the last window with a good frame: its length, */
	uint32_t at_min_us, at_max_us, at_sum_us; /* and where in it frames came */
};
const struct rs_stats *rs_stats_get(void);

/* For work that stops the CPU, such as a flash erase: the time until the radio
 * needs it again. 0 while something is on the air, UINT32_MAX with nothing
 * armed. */
uint32_t rs_quiet_us(void);

/* ANT's CRC-16 (CCITT-FALSE), start with 0xFFFF. */
uint16_t rs_crc16(uint16_t crc, const uint8_t *p, uint32_t n);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_RADIO_SIMPLE_H_ */
