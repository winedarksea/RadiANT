/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The HR-RD strap's running dynamics channel (CONFIG_HRM_RUNNING_DYNAMICS):
 * ANT+ Running Dynamics, device type 0x1E, as the second channel of an HR-RD
 * strap (D00001679 Rev 1.1, section 4.2 and Fig 4-5).
 *
 * The RD channel is closed until a display asks for it. The display sends
 * page 0x4A on the HEART-RATE channel naming a frequency (3, 39, 61 or 75);
 * this module opens an RD master there with the heart-rate channel's device
 * number, transmission type 1, period 8070, and reports the frequency in HR
 * page 4 byte [1]. The display then pings with page 0x10 on the RD channel:
 * 30 s for the first ping, 10 s between pings, or the channel closes again.
 * Page 0x4B closes it at once. The decisions are
 * <radiant/radiant_profile_rd_session.h>'s; this file owns the channel.
 *
 * CONTEXTS - the same two as heart rate (src/hrm_sensor.h):
 *   - radiant's event thread calls hrm_rd_rx() and hrm_rd_on_event(). It
 *     only copies what was heard into a small inbox and kicks the node
 *     tick, except for EVENT_TX on the RD channel, which encodes the next
 *     page under k_sched_lock() and sends it.
 *   - the system workqueue calls hrm_rd_tick(), the only writer of the RD
 *     profile, the session and the heart-rate profile's RD fields.
 * The heart-rate profile's page 70 hook (hrm_rd_hr_request_page()) runs on
 * the event thread inside main.c's k_sched_lock(), so it reads the session
 * whole.
 */

#ifndef HRM_RD_H_
#define HRM_RD_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_hr.h>
#include <radiant/radiant_profile_rd.h>

/* The RD master's channel number; the heart-rate master is channel 0. */
#define HRM_RD_CHANNEL 1u

/* Before the heart-rate channel opens. `devnum` and `trans_type` are the
 * heart-rate channel's: the RD channel carries the same channel id apart
 * from the device type (see hrm_rd.c, rd_open). `kick` runs the node tick
 * now (it is called from the event thread). 0 or -errno. */
int hrm_rd_init(const struct radiant_profile_common_id *id, uint16_t devnum,
		uint8_t trans_type, void (*kick)(void));

/* A data message heard on `channel` (the heart-rate or the RD channel),
 * body = the 8 payload bytes. Event thread. */
void hrm_rd_rx(uint8_t channel, const uint8_t *body);

/* A response/event code on the RD channel. Event thread. Returns true if it
 * was the RD channel's. */
bool hrm_rd_on_event(uint8_t channel, uint8_t code);

/*
 * The node tick (system workqueue). `hr_on_air` is false while the
 * heart-rate channel is closed (standby, BLE suppression): the session ends
 * and the RD channel closes with it. Serves heart-rate page 70 requests into
 * `hr` and keeps page 4 byte [1] current.
 */
void hrm_rd_tick(struct radiant_profile_hr *hr, uint32_t now_ms, bool hr_on_air);

/* The RD channel is closed (not open, not closing). Workqueue. main.c keeps
 * the node tick running until it is, so a refused close is retried even in
 * standby, when the heart-rate channel no longer needs the tick. */
bool hrm_rd_channel_closed(void);

/* struct radiant_profile_hr_cfg.request_page: page 0x4A on request. */
int hrm_rd_hr_request_page(uint8_t page, uint8_t *body, void *user);

#endif /* HRM_RD_H_ */
