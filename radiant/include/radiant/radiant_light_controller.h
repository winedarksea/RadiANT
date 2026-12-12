/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ANT+ Bike Lights (Rev 2.0), the CONTROLLER side for one light (L2): what a
 * head unit, a watch app or the dongle runs to command a light it is paired
 * to. A pure state machine with no I/O: the app opens a 0x23 slave to the
 * light, feeds every page it receives to radiant_light_ctrl_rx(), asks
 * radiant_light_ctrl_next() for a frame to send as acknowledged data, reports
 * that transfer's EVENT_TRANSFER_TX_COMPLETED / _FAILED to
 * radiant_light_ctrl_tx_result(), and hears the outcome of each command
 * through cfg.done. `now_ms` is any free-running millisecond clock; it may
 * wrap.
 *
 * Commands, one at a time (radiant_light_ctrl_busy()):
 * - Connect (page 33, 7.17): makes the light a main light (index 1). Done
 *   when its page 1 reports index 1 and our controller id (7.4.7).
 * - Light Settings (page 34, 7.18): mode, beam, intensity. Done when page 1
 *   echoes the command's sequence number (5.4.1). Works without a Connect
 *   too (5.6, the broadcast channel).
 * - Disconnect (page 32, 7.16): done when page 1 reports index 0.
 * A transfer that fails is sent again at once with the same sequence number
 * (5.4.1); one that succeeds but is not echoed within cfg.confirm_ms is sent
 * again, up to cfg.tries sends in all, then the command fails.
 *
 * Keep-alive (5.2.4): while connected, page 18 (the main light's channel
 * ID) whenever nothing was sent for cfg.keepalive_ms, which must stay under
 * the spec's 30 s; the light drops a controller after 2 min (5.2.5).
 *
 * Network forming with secondaries (5.2.3) is Phase 4b; this is L2.
 */

#ifndef RADIANT_LIGHT_CONTROLLER_H_
#define RADIANT_LIGHT_CONTROLLER_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_profile_light.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RADIANT_LIGHT_CTRL_KEEPALIVE_MS 20000u /* 5.2.4: at least every 30 s */
#define RADIANT_LIGHT_CTRL_KEEPALIVE_MAX_MS 29000u
#define RADIANT_LIGHT_CTRL_CONFIRM_MS   2000u
#define RADIANT_LIGHT_CTRL_TRIES        4u

enum radiant_light_ctrl_cmd {
	RADIANT_LIGHT_CTRL_NONE = 0,
	RADIANT_LIGHT_CTRL_CONNECT,
	RADIANT_LIGHT_CTRL_SETTINGS,
	RADIANT_LIGHT_CTRL_DISCONNECT,
};

enum radiant_light_ctrl_result {
	RADIANT_LIGHT_CTRL_OK = 0,
	RADIANT_LIGHT_CTRL_FAILED,    /* every try sent, never confirmed */
	RADIANT_LIGHT_CTRL_LOST,      /* the light went away (radiant_light_ctrl_lost) */
};

typedef void (*radiant_light_ctrl_done_fn)(void *ctx, enum radiant_light_ctrl_cmd cmd,
					   enum radiant_light_ctrl_result result);

struct radiant_light_ctrl_cfg {
	uint8_t  controller_id;  /* 7.17.3: LSB of the controller's serial */
	uint32_t keepalive_ms;   /* 0 = RADIANT_LIGHT_CTRL_KEEPALIVE_MS */
	uint32_t confirm_ms;     /* 0 = RADIANT_LIGHT_CTRL_CONFIRM_MS */
	uint8_t  tries;          /* 0 = RADIANT_LIGHT_CTRL_TRIES */
	radiant_light_ctrl_done_fn done; /* may be NULL */
	void    *ctx;
};

enum radiant_light_ctrl_tx {
	RADIANT_LIGHT_CTRL_TX_NONE = 0,
	RADIANT_LIGHT_CTRL_TX_CMD,
	RADIANT_LIGHT_CTRL_TX_KEEPALIVE,
};

struct radiant_light_ctrl {
	struct radiant_light_ctrl_cfg cfg;
	/* The light's channel ID: its device number and broadcast trans type. */
	uint16_t device_number;
	uint8_t  trans_type;
	/* Its last page 1 (index 0 or 1, its own). */
	bool     state_valid;
	struct radiant_profile_light_state state;
	bool     connected;      /* our Connect confirmed, page 1 still index 1 */
	uint8_t  next_seq;
	/* The command in flight. */
	enum radiant_light_ctrl_cmd cmd;
	uint8_t  body[8];
	uint8_t  seq;            /* page 1 value that confirms it (Settings) */
	uint8_t  sends;          /* sends so far */
	bool     send_now;       /* due: not sent yet, or its transfer failed */
	uint32_t t_sent;
	/* The transfer the app is sending, until its tx_result. */
	enum radiant_light_ctrl_tx tx;
	uint32_t t_tx;
	uint32_t last_tx;        /* last frame handed out, for the keep-alive */
};

/* -EINVAL for NULL, a keep-alive above RADIANT_LIGHT_CTRL_KEEPALIVE_MAX_MS
 * or not above the confirm time. */
int radiant_light_ctrl_init(struct radiant_light_ctrl *c,
			    const struct radiant_light_ctrl_cfg *cfg, uint32_t now_ms);

/* The light's channel ID (from the slave's channel ID once paired). Needed
 * by Connect (bytes 5-7) and the keep-alive. -EINVAL for device 0. */
int radiant_light_ctrl_set_light(struct radiant_light_ctrl *c, uint16_t device_number,
				 uint8_t trans_type);

/* -EBUSY while a command is in flight, -ENODEV before set_light (Connect),
 * -EAGAIN before the light's page 1 was heard (Connect: it carries the
 * light's own type back, 7.17.6), -EINVAL for a bad argument. `state` is the Connect's light state field
 * (RADIANT_PROFILE_LIGHT_CONNECT_STATE_*). */
int radiant_light_ctrl_connect(struct radiant_light_ctrl *c, uint8_t state);
/* The settings to send. light_index 0 or 1 to this light; the controller
 * fills controller_id and the sequence number. */
int radiant_light_ctrl_settings(struct radiant_light_ctrl *c,
				const struct radiant_profile_light_settings *s);
int radiant_light_ctrl_disconnect(struct radiant_light_ctrl *c);

bool radiant_light_ctrl_busy(const struct radiant_light_ctrl *c);

/* A page received from the light (broadcast or burst, normal layout). */
void radiant_light_ctrl_rx(struct radiant_light_ctrl *c, const uint8_t *body,
			   uint32_t now_ms);

/* 1 and the frame to send as ACKNOWLEDGED data, or 0: nothing now. Call it
 * at least once per channel period. Hands out one frame at a time: the next
 * one waits for that one's tx_result (or cfg.confirm_ms, if the event was
 * lost). */
int radiant_light_ctrl_next(struct radiant_light_ctrl *c, uint32_t now_ms, uint8_t *body);

/* The outcome of the last frame next() handed out. */
void radiant_light_ctrl_tx_result(struct radiant_light_ctrl *c, bool ok, uint32_t now_ms);

/* The light is gone (search timeout, channel closed): the command in
 * flight ends RADIANT_LIGHT_CTRL_LOST, and the controller is unconnected. */
void radiant_light_ctrl_lost(struct radiant_light_ctrl *c);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_LIGHT_CONTROLLER_H_ */
