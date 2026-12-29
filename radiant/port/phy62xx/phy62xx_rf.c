/* SPDX-License-Identifier: Apache-2.0 */
/*
 * phy62xx_rf.c - the analogue half of the radio, the same for RadiANT's frames
 * and for Bluetooth's: calibration, frequency and power, through the vendor's
 * rf_phy_driver.c (from PHY62XX_SDK_DIR) and the registers its source names.
 */

#include <stdint.h>

#include "phy62xx_rf.h"

#include "bus_dev.h"
#include "clock.h"
#include "ll_hw_drv.h"
#include "rf_phy_driver.h"

/* rf_phy_driver.c's TP calibration, which its header does not declare. */
void rf_tpCal_cfg_avg(uint8_t rfChn, uint8_t cnt);
extern volatile uint32_t g_rfPhyRxDcIQ;

#define RF_ANT 57u

/* Transmit calibration codes: RF 57 averaged, and the two points the vendor
 * interpolates between for any other frequency. */
static uint8_t tp57, tp2, tp66;

void phy62xx_rf_start(void)
{
	/* The BLE 1 Mbit/s mode, as the vendor's test mode sets it up. */
	rf_phy_set_txPower(0x0Du);
	g_rfPhyTxPower = 0x0Du;
	g_rfPhyPktFmt = PKT_FMT_BLE1M;
	g_rfPhyFreqOffSet = 0;
	g_rfPhyClkSel = RF_PHY_CLK_SEL_16M_XTAL;
	g_rxAdcClkSel = RX_ADC_CLK_SEL_32M_DBL;
	XTAL16M_CAP_SETTING(0x09);
	XTAL16M_CURRENT_SETTING(0x01);
	/* Out of the transmit test mode, as the SDK's
	 * lib/ble_controller/rf_phy_driver.c does (lines 1643 to 1647). */
	*(volatile uint32_t *)0x40030040 = 0x00030000u;
	*(volatile uint32_t *)0x400300a0 = 0xEu;
	*(volatile uint32_t *)0x400300a4 = 0x100u;
	*(volatile uint32_t *)0x400300a0 = 0u;
	*(volatile uint32_t *)0x4003008c = 0x00104040u;
	rf_phy_ana_cfg();
	/* Two points for interpolation, then RF 57 averaged, which leaves
	 * g_rfPhyTpCal0 at RF 57's code for rf_phy_ini() (the bench set-up). */
	rf_tpCal_gen_cap_arrary();
	tp2 = g_rfPhyTpCal0;
	tp66 = g_rfPhyTpCal1;
	rf_tpCal_cfg_avg(RF_ANT, 4u);
	tp57 = g_rfPhyTpCal0;
	rf_rxDcoc_cfg(2, 1, &g_rfPhyRxDcIQ);
	rf_phy_ini();
	ll_hw_set_timing(PKT_FMT_BLE1M);
}

void phy62xx_rf_tune(uint8_t rf)
{
	/* The calibration code for this frequency, then the frequency: RF 57's own
	 * (averaged) code, else interpolated between the two points measured at the
	 * start, as the vendor's BLE channel change does. Only RF 57 has been
	 * checked on the air. RF 2..80 stay inside the module's grant; nothing here
	 * enforces that (link review). */
	uint8_t tp = (rf == RF_ANT) ? tp57
				    : (uint8_t)RF_PHY_TPCAL_CALC(
					      tp2, tp66, (uint32_t)(rf < 2u ? 0u : rf - 2u) >> 1);

	subWriteReg(0x40030094, 7, 0, tp);
	*(volatile uint32_t *)0x400300b4 = rf;
}
