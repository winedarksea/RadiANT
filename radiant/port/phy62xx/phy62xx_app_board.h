/* SPDX-License-Identifier: Apache-2.0 */
/*
 * phy62xx_app_board.h - what phy62xx_app_board.c needs from the image's radio:
 * phy62xx_app_radiant.c for RadiANT, ble_link.c for Bluetooth. One or the
 * other: no image here runs both.
 */

#ifndef PHY62XX_APP_BOARD_H_
#define PHY62XX_APP_BOARD_H_

/* Nothing on the air from now on, until a reset. */
void phy62xx_app_radio_off(void);
/* The radio's own console commands: 0 if the line is not one. */
int phy62xx_app_command(const char *line);

#endif /* PHY62XX_APP_BOARD_H_ */
