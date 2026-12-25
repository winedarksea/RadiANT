/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ch572_profile.c - where the time goes between a frame heard and the reply
 * armed. Only in an image built with CH572_PROFILE: a timer samples the
 * program counter into 128-byte buckets of flash (`P` on the console prints
 * them; profile.py names the functions). In such an image a lock masks by
 * priority, so that locked code is sampled too (ch572_port.c).
 */

#if defined(CH572_PROFILE)

#include <stdint.h>

#include "CH57x_common.h"

#include "ch572_board.h"
#include "radiant_ch572.h"

#define BUCKET 128u
#define BUCKETS 480u
static uint8_t hist[BUCKETS];
static uint32_t in_ram, samples;
static uint8_t left; /* no reply takes longer than 1.5 ms */

void TMR_IRQHandler(void) __attribute__((interrupt, section(".highcode.ch572")));
void TMR_IRQHandler(void)
{
	uint32_t pc;

	__asm volatile("csrr %0, mepc" : "=r"(pc));
	R8_TMR_INT_FLAG = RB_TMR_IF_CYC_END;
	if (left == 0u) {
		return;
	}
	left--;
	samples++;
	pc = (pc - CH572_APP_BASE) / BUCKET;
	if (pc >= BUCKETS) {
		in_ram++;
	} else if (hist[pc] != 255u) {
		hist[pc]++;
	}
}

__attribute__((section(".highcode.ch572"))) void ch572_profile_run(bool on)
{
	if (on) {
		left = 150u;
		R32_TMR_CNT_END = 1009u;
		R8_TMR_INTER_EN = RB_TMR_IE_CYC_END;
		R8_TMR_CTRL_MOD = RB_TMR_ALL_CLEAR;
		R8_TMR_CTRL_MOD = RB_TMR_COUNT_EN;
		PFIC_EnableIRQ(TMR_IRQn);
	} else {
		R8_TMR_CTRL_MOD = 0u;
		PFIC_DisableIRQ(TMR_IRQn);
	}
}

void ch572_profile_print(void)
{
	uint32_t i;

	ch572_printf("profile: samples %u in ram %u\r\n", (unsigned int)samples,
		     (unsigned int)in_ram);
	for (i = 0u; i < BUCKETS; i++) {
		if (hist[i] != 0u) {
			ch572_printf("h %x %u\r\n", (unsigned int)(CH572_APP_BASE + i * BUCKET), hist[i]);
			ch572_wait_us(300u);
			ch572_board_poll();
		}
	}
	ch572_puts("h end\r\n");
}

#endif /* CH572_PROFILE */
