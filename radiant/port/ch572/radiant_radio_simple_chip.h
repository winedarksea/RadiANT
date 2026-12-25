/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The CH572's constants for the shared radio engine
 * (baremetal/include/radiant/radiant_radio_simple.h). The two latencies are
 * bench values: README.md, "The radio".
 */

#ifndef RADIANT_RADIO_SIMPLE_CHIP_H_
#define RADIANT_RADIO_SIMPLE_CHIP_H_

/* RFIP_StartTx()'s own wait for the synthesiser: WCH asks for 80 us. */
#define CH572_TX_WAIT_US 80u
/* What passes besides that wait and the frame's own bits. The bench sees only
 * this and CH572_RX_END_US together, in where a reply lands: their sum is
 * measured, how it is split between them is a guess, and only the sum matters
 * to a reply. */
#ifndef CH572_TX_EXTRA_US
#define CH572_TX_EXTRA_US 47u
#endif
/* RFIP_SetRx() to a receiver that hears a preamble. */
#ifndef CH572_RX_SETTLE_US
#define CH572_RX_SETTLE_US 140u
#endif
/* The end of a frame on the air to our reading of the clock. */
#ifndef CH572_RX_END_US
#define CH572_RX_END_US 27u
#endif

#define CH572_AIR_US(alen) (8u + 8u * (uint32_t)(alen))
#define RS_TX_LEAD_US(alen) (CH572_TX_WAIT_US + CH572_TX_EXTRA_US + CH572_AIR_US(alen))
#define RS_RX_LEAD_US(alen) (CH572_RX_SETTLE_US + CH572_AIR_US(alen))
#define RS_ISR_LEAD_US 80u
#define RS_LATE_LIMIT_US 20u
#define RS_WIN_MARGIN_US 30u
#define RS_HW_RX_MAX_US 500000u
#define RS_DONE_GUARD_US 2000u
#define RS_KEEPALIVE_US 1000000u
#ifndef RS_FAST
#define RS_FAST __attribute__((section(".highcode.rs")))
#endif
#define RS_FAST_DATA __attribute__((section(".data.rs")))

#endif /* RADIANT_RADIO_SIMPLE_CHIP_H_ */
