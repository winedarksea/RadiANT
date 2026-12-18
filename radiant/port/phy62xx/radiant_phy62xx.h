/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_phy62xx.h - what the PHY62xx backend offers beyond the radio HAL.
 */

#ifndef RADIANT_PHY62XX_H_
#define RADIANT_PHY62XX_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Start TIM3, the radio's 4 MHz timebase, if it is not running. The radio
 * calls it at init; a board calls it earlier when it wants
 * radiant_radio_now() (and so radiant_port_uptime_ms()) before that. */
void radiant_phy62xx_timebase_start(void);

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

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_PHY62XX_H_ */
