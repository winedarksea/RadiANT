/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_link.h - the smallest BLE peripheral that holds one connection, written
 * from the Bluetooth Core specification over WCH's radio library. A spike's
 * code, not a stack: no encryption, no PHY or length change, one exchange an
 * event, one client.
 */

#ifndef BLE_LINK_H_
#define BLE_LINK_H_

#include <stdbool.h>
#include <stdint.h>

#include "CH57x_common.h"
#include "CH572rf.h"

struct ble_link_stats {
	uint32_t adv, req, conn;          /* advertisements, scan and connect requests */
	uint32_t events, heard, crcerr, missed; /* connection events and how each ended */
	uint32_t skipped, stolen;         /* not begun for, and ended by, RadiANT */
	uint32_t unasked;                 /* ends with nothing of ours on */
	uint32_t stale;                   /* a receive that cannot be the peer's */
	uint32_t late;                    /* listening began after its time */
	uint32_t dropped, terminated;     /* supervision timeout; the peer's goodbye */
	uint32_t updates, maps, refused;  /* parameters, channel map; starts refused */
	uint32_t att, notified;           /* requests answered, values sent */
	uint32_t think_max;               /* cycles, a packet to a ready answer */
	uint8_t last_ctrl, last_reason;
	int32_t off_min, off_max;         /* us, the peer's packet against our plan */
};
extern volatile struct ble_link_stats ble_stats;
extern volatile uint32_t ble_delay_us; /* a packet's interrupt to our start call */
extern bool ble_on;

/* The connection now, for the console: 0 when there is none. */
uint32_t ble_link_interval_us(void);
uint32_t ble_link_age_s(void);

void ble_link_init(void);
/* One line of status on the console. */
void ble_link_print(void);
/* From the main loop. free_us(): how long the radio is ours from now, asked
 * with interrupts off just before it is used. */
void ble_link_poll(uint32_t (*free_us)(void));
/* A radio operation of ours is running. */
bool ble_link_busy(void);
/* End it now: the radio is wanted. */
void ble_link_stop(void);
/* The radio library's callback, for our operations. t: SysTick at its start. */
void ble_link_radio(rfRole_States_t sta, uint32_t t);

/* BLE_TRACE: the last radio events, kept as they are once one looks wrong.
 * who: 'B' ours, 'R' RadiANT's or nobody's, 'L' a listen started. */
#ifdef BLE_TRACE
void ble_trace(char who, uint32_t sta, uint32_t t);
void ble_trace_print(void); /* and starts again */
#else
#define ble_trace(who, sta, t) ((void)0)
#endif

/* att.c. in and out are ATT PDUs, out has room for 23. Returns out's length. */
uint8_t att_request(const uint8_t *in, uint8_t len, uint8_t *out);
uint8_t att_notification(uint8_t *out);
void att_reset(void);

#endif /* BLE_LINK_H_ */
