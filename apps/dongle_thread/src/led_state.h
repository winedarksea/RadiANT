/* SPDX-License-Identifier: Apache-2.0 */

/*
 * What the RGB indicator shows in this application. See led_state.c.
 */

#ifndef LED_STATE_H_
#define LED_STATE_H_

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(CONFIG_ANT_DONGLE_RGB_LED)
/* Called from the CHIP event loop on CHIPoBLE advertising start/stop. */
void led_state_matter_advertising(bool on);
#else
static inline void led_state_matter_advertising(bool on)
{
	(void)on;
}
#endif

#ifdef __cplusplus
}
#endif

#endif /* LED_STATE_H_ */
