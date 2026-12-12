/* SPDX-License-Identifier: Apache-2.0 */

/*
 * The activity-rate RGB indicator's one control: what it shows.
 *
 * By default it shows receive activity (a hue rotating at a speed set by the
 * ANT+ receive rate). An application with states worth more than activity
 * (apps/dongle_thread: not yet commissioned, pairing window open) overrides
 * that here and hands it back with ANT_RGB_LED_ACTIVITY.
 *
 * With CONFIG_ANT_DONGLE_RGB_LED off the call compiles to nothing, so callers
 * need no #if of their own.
 */

#ifndef ANT_RGB_LED_H_
#define ANT_RGB_LED_H_

enum ant_rgb_led_mode {
	ANT_RGB_LED_ACTIVITY = 0,  /* hue rotation at the receive-activity rate */
	ANT_RGB_LED_PULSE_BLUE,    /* slow blue pulse: waiting to be commissioned */
	ANT_RGB_LED_BLINK_WHITE,   /* white blink: pairing window open */
};

#if defined(CONFIG_ANT_DONGLE_RGB_LED)
void ant_rgb_led_set_mode(enum ant_rgb_led_mode mode);
#else
static inline void ant_rgb_led_set_mode(enum ant_rgb_led_mode mode)
{
	(void)mode;
}
#endif

#endif /* ANT_RGB_LED_H_ */
