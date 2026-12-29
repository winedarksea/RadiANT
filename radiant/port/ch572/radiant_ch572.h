/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ch572.h - the CH572 radio's settings that a bench image may change,
 * and what it saw (radiant_radio_ch572.c).
 */

#ifndef RADIANT_CH572_H_
#define RADIANT_CH572_H_

#include <stdbool.h>
#include <stdint.h>

/* The transmit modulation index, as WCH's library counts it: 0 is 0.5 (BLE's),
 * 1 0.375, 2 0.3125, 3 0.25. A build sets it with -DCH572_MOD_INDEX=0
 * (ch572.cmake). Every image of the port uses it, not only the light. */
#ifndef CH572_MOD_INDEX
#define CH572_MOD_INDEX 2
#endif
_Static_assert(CH572_MOD_INDEX >= 0 && CH572_MOD_INDEX <= 3, "CH572_MOD_INDEX: 0 to 3");

struct ch572_radio_knobs {
	uint32_t mod_index; /* transmit: 0 0.5, 1 0.375, 2 0.3125, 3 0.25 */
	uint32_t freq_khz;  /* 1: kHz to WCH's library, 0: the bare index */
	uint32_t det4;      /* PKT_DET_CFG4; 0 leaves it as it is */
	uint32_t det3;      /* PKT_DET_CFG3's low 10 bits; 0: WCH's for the address */
	uint32_t preamble;  /* transmit and receive: 1 one byte, 3 three bytes */
};
extern struct ch572_radio_knobs ch572_radio_knobs;

struct ch572_radio_seen {
	uint32_t tx_done, rx, rx_crcerr, timeout;
	uint32_t other;     /* a status with none of the four */
	uint32_t stale;     /* a receive too soon to be one: noise */
	uint32_t refused;   /* the library did not start */
	uint32_t unasked;   /* an event with nothing of ours on, */
	uint32_t unasked_sta; /* and the status bits of all of them */
	uint32_t rx_tail;   /* the four bytes after the last frame */
	uint32_t tx_us;     /* RFIP_StartTx() to its end, the last one */
	uint32_t start_us;  /* time inside the last RFIP_StartTx()/RFIP_SetRx() */
};
extern struct ch572_radio_seen ch572_radio_seen;

#if defined(CH572_PROFILE)
/* ch572_profile.c */
void ch572_profile_run(bool on);
void ch572_profile_print(void);
#endif

#if defined(CH572_RADIO_GUEST)
/* A second user of the radio, in RadiANT's gaps (rs_quiet_us()): ble_link.c. An
 * end of the guest's operation is offered to it first, true if it was that;
 * and RadiANT, about to use the radio, ends what the guest still has on. */
bool ch572_guest_event(uint32_t sta, uint32_t systick);
void ch572_guest_stop(void);
/* A console line that is BLE's (ble_link.c): 1. */
int ch572_ble_command(const char *line);
#endif

#endif /* RADIANT_CH572_H_ */
