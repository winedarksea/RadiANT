/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The test's fake chip: its constants for the shared radio engine. The values
 * differ from each other, so that one used for another shows.
 */

#ifndef RADIANT_RADIO_SIMPLE_CHIP_H_
#define RADIANT_RADIO_SIMPLE_CHIP_H_

#define RS_TX_LEAD_US(alen) (100u + 8u * (uint32_t)(alen))
#define RS_RX_LEAD_US(alen) (150u + 8u * (uint32_t)(alen))
#define RS_ISR_LEAD_US 40u
#define RS_LATE_LIMIT_US 20u
#define RS_WIN_MARGIN_US 30u
#define RS_HW_RX_MAX_US 500000u
#define RS_DONE_GUARD_US 2000u
#define RS_KEEPALIVE_US 1000000u
#define RS_FAST

#endif /* RADIANT_RADIO_SIMPLE_CHIP_H_ */
