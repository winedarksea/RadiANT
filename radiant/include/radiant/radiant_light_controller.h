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
 * - Group sync on/off (RadiANT page 0xFA, radiant_light_sync.h): whether a
 *   RadiANT light blinks in step with other riders' lights. Done when page 1
 *   echoes the sequence number, as Light Settings. A light without it
 *   ignores the page and never echoes: the command fails after its tries.
 * A transfer that fails is sent again at once with the same sequence number
 * (5.4.1); one that succeeds but is not echoed within cfg.confirm_ms is sent
 * again, up to cfg.tries sends in all, then the command fails.
 *
 * Keep-alive (5.2.4): while connected, page 18 (the main light's channel
 * ID) whenever nothing was sent for cfg.keepalive_ms, which must stay under
 * the spec's 30 s; the light drops a controller after 2 min (5.2.5).
 *
 * A network (L3, 5.2.3, as the Edge forms one): one controller per light
 * channel. On the main light's channel, radiant_light_ctrl_connect_main()
 * with the number of secondaries (again with a higher number to grow the
 * network, 5.2.6.1); then, on each secondary's own channel,
 * radiant_light_ctrl_connect_secondary() with its index (2, 3, ...) and the
 * main light's channel ID. Light Settings for one light then go to the main
 * light's controller with that light's index; the main light forwards them
 * and relays the light's page 1, whose echo confirms them (5.4.1). The
 * keep-alive goes to the main light only: a secondary's controller has done
 * its job once the light joined, and its channel may close.
 * radiant_light_net_plan() decides what to form (5.2.2).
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
	RADIANT_LIGHT_CTRL_GROUP_SYNC,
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

#define RADIANT_LIGHT_CTRL_ROLE_MAIN      1u
#define RADIANT_LIGHT_CTRL_ROLE_SECONDARY 2u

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
	bool     connected;      /* our Connect confirmed, page 1 still shows it */
	uint8_t  role;           /* RADIANT_LIGHT_CTRL_ROLE_*, once connected */
	uint8_t  own_index;      /* the index this light's own page 1 carries */
	uint8_t  target;         /* the light index the command must be echoed by */
	uint8_t  n_secondaries;  /* main: the count its last confirmed Connect set */
	uint8_t  max_secondaries; /* page 2: how many it can poll, 0 unknown */
	/* Page 1 under index 1 heard on this channel since its last index 0:
	 * the light is a main light, so index 2-63 there is relayed. Without
	 * it an unknown light's index 2-63 is its own (a secondary). */
	bool     seen_main;
	uint8_t  next_seq;
	/* The command in flight. */
	enum radiant_light_ctrl_cmd cmd;
	uint8_t  body[8];
	uint8_t  seq;            /* page 1 value that confirms it (Settings, group sync) */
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
/* The same with the number of secondaries the main light polls, 0-62 (0 is
 * sent as 0xFF, none). Done when page 1 shows index 1 and our controller
 * ID. On a connected main light, a higher number grows the network.
 * -EINVAL for fewer than its last confirmed Connect set (a network only
 * grows, 5.2.6.1) or more than page 2 says it can poll: the light would
 * refuse either without changing page 1, which already shows our ID. */
int radiant_light_ctrl_connect_main(struct radiant_light_ctrl *c, uint8_t state,
				    uint8_t n_secondaries);
/* On a secondary's own channel: index 2-63, and the main light's device
 * number and BROADCAST transmission type (the Connect carries the shared
 * one, as the Edge sends it). Done when this light's page 1 shows that
 * index and our controller ID. No keep-alive follows. */
int radiant_light_ctrl_connect_secondary(struct radiant_light_ctrl *c, uint8_t state,
					 uint8_t index, uint16_t main_device,
					 uint8_t main_trans_type);
/* The settings to send: light_index 0 (every light), this light's own
 * index, or, on a main light, a secondary's index 2-63, confirmed by its
 * relayed page 1. Index 1 is refused on a secondary. The controller fills
 * controller_id and the sequence number, which a refused command does not
 * use up. -EAGAIN until the light's page 1 has been heard: its echo is what
 * the new sequence number must differ from. */
int radiant_light_ctrl_settings(struct radiant_light_ctrl *c,
				const struct radiant_profile_light_settings *s);
int radiant_light_ctrl_disconnect(struct radiant_light_ctrl *c);
/* Group sync across riders on or off (page 0xFA), to this light: under its
 * own index once connected (1 on a main light: its whole network leaves or
 * rejoins as one, the main light's marker carries it to the secondaries),
 * else index 0, which any light takes. Sequence numbers, retries and the
 * page 1 echo as for Light Settings. -EINVAL for NULL, -EBUSY, -EAGAIN
 * before page 1. */
int radiant_light_ctrl_group_sync(struct radiant_light_ctrl *c, bool on);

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

/*
 * What to do with the lights a scan found (5.2.2, 5.2.3.1). Pure: the app
 * keeps the list from its scan (each light's broadcast light index, RSSI,
 * page 2's secondary count, and when its index last changed).
 */
#define RADIANT_LIGHT_RSSI_NONE      (-128)
#define RADIANT_LIGHT_NET_MAX        16u
#define RADIANT_LIGHT_NET_SETTLE_MS  5000u /* 5.2.2.2: "at least 5 seconds" */
#define RADIANT_LIGHT_NET_DEFAULT_SECONDARIES 4u /* 5.2.3.1 */

struct radiant_light_seen {
	uint16_t device_number;
	uint8_t  trans_type;
	uint8_t  light_index;     /* from its broadcasts; 0 unconnected */
	int8_t   rssi;            /* dBm, or RADIANT_LIGHT_RSSI_NONE */
	uint8_t  max_secondaries; /* page 2 byte 4, 0 unknown */
	uint32_t changed_ms;      /* when its light index last changed */
};

enum radiant_light_plan_kind {
	RADIANT_LIGHT_PLAN_NONE = 0, /* no lights */
	/* All unconnected: form. `main` and then `secondary[]` in index order
	 * 2, 3, ... (lights past the main's capacity are left out). */
	RADIANT_LIGHT_PLAN_FORM,
	/* A network exists and its main light (`main`) is in the list:
	 * connect to it (5.2.2.1). */
	RADIANT_LIGHT_PLAN_JOIN,
	/* A network exists but its main light is not in the list: ask a
	 * connected light (`main` is that light) for page 18 (5.2.2.1). */
	RADIANT_LIGHT_PLAN_ASK_MAIN,
	/* Some lights connected, some not, and one changed less than
	 * RADIANT_LIGHT_NET_SETTLE_MS ago: another controller may be forming
	 * one. Send nothing yet (5.2.2.2). */
	RADIANT_LIGHT_PLAN_WAIT,
};
/* Recreating a network is the user's call alone (5.2.2): the app sends a
 * Disconnect to the lights and plans again once they all show index 0. */

struct radiant_light_plan {
	enum radiant_light_plan_kind kind;
	uint8_t main;                       /* index into the seen list */
	uint8_t n_secondaries;
	uint8_t secondary[RADIANT_LIGHT_NET_MAX];
};

/* -EINVAL for NULL or more than RADIANT_LIGHT_NET_MAX lights. The main
 * light of a new network is the strongest (5.2.3.1; the first seen when no
 * RSSI is known) of those that can poll all the others, else the strongest
 * of all, with the secondaries it cannot poll left out. */
int radiant_light_net_plan(const struct radiant_light_seen *seen, uint8_t n,
			   uint32_t now_ms, struct radiant_light_plan *p);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_LIGHT_CONTROLLER_H_ */
