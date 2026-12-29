/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_phy62xx.h - what the PHY62xx backend offers beyond the radio HAL.
 */

#ifndef RADIANT_PHY62XX_H_
#define RADIANT_PHY62XX_H_

#include <stdint.h>

#include <radiant/radiant_radio_hal.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Start TIM3, the radio's 4 MHz timebase, if it is not running. The radio
 * calls it at init; a board calls it earlier when it wants
 * radiant_radio_now() (and so radiant_port_uptime_ms()) before that. */
void radiant_phy62xx_timebase_start(void);
/* That clock, extended to 64 bits (phy62xx_clock.c). */
#define PHY62XX_TICKS_PER_US 4u
uint64_t phy62xx_ticks(void);

/* What the backend counted since start. */
struct radiant_phy62xx_stats {
	uint32_t tx_ok;
	uint32_t tx_failed;
	uint32_t rx_ok;
	uint32_t rx_crc_fail;
	uint32_t rx_other;     /* sync matched, fifth address byte did not */
	uint32_t rx_empty;     /* done with nothing in the FIFO */
	uint32_t window_drops; /* a frame outside its window */
	uint32_t late;         /* an alarm that came after its trigger time */
	uint32_t aborts;
	uint32_t engine_lost;  /* the engine never reported its end */
	uint32_t spurious;     /* a done interrupt with nothing running */
	uint32_t radio_irqs;   /* the radio's interrupts taken */
	uint32_t alarm_irqs;   /* the alarm timer's interrupts taken */
	uint32_t arm_busy;     /* an arm refused: another operation running */
	uint32_t arm_late;     /* an arm refused: its trigger already unreachable */
};

const struct radiant_phy62xx_stats *radiant_phy62xx_stats_get(void);

/* For work that must not delay the radio: the time until its next operation's
 * alarm. 0 while one runs, UINT32_MAX with nothing armed. */
uint32_t radiant_phy62xx_quiet_us(void);

#if defined(RADIANT_PHY62XX_BENCH)
/*
 * Bench images only (rx_bench/): the image defines RADIANT_PHY62XX_BENCH and
 * these four. Called from the radio interrupt or with interrupts held off, so
 * they must be short. No product image defines the symbol, and then nothing
 * here is compiled.
 */

/* A receive is armed, the engine idle and set up for it: receive registers may
 * be changed here. dev_type is the fifth address byte (addr_len 5 only). */
void radiant_phy62xx_bench_rx_arm(uint8_t addr_len, uint8_t dev_type,
				  radiant_time_t t_open, radiant_time_t t_close);
/* A frame came out of the FIFO, good or bad: `raw` is the `n` bytes after the
 * sync word in on-air bit order, foot0/foot1 the engine's packet foot. */
void radiant_phy62xx_bench_rx_frame(const uint8_t *raw, uint8_t n, radiant_time_t t_sync,
				    uint32_t foot0, uint32_t foot1);
/* The armed receive is over, its failed frames already given to the stack. */
void radiant_phy62xx_bench_rx_end(enum radiant_radio_status status);
/* The PA code for the frame about to be sent; `code` is what was asked for. */
uint8_t radiant_phy62xx_bench_tx(const uint8_t *body, uint8_t len, uint8_t code);
#endif

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_PHY62XX_H_ */
