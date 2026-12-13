/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ANT+ Bike Lights (Rev 2.0), the LIGHT side: what a bike light's own
 * firmware runs. A pure state machine with no I/O and no clock of its own,
 * in the shape of radiant_profile_radar's master: the app calls
 * radiant_light_master_next() once per message of the light's 0x23
 * broadcast channel (on EVENT_TX) and sends the page it returns, feeds every
 * acknowledged or broadcast page a controller sends it to
 * radiant_light_master_rx(), and polls radiant_light_master_action() for the
 * channel changes a network asks of it (open or close the 0x24 shared
 * channel). Time is counted in messages of the broadcast channel (4084
 * counts, ~8.02 Hz).
 *
 * Roles (5.2.3): an unconnected light broadcasts index 0. A Connect with
 * index 1 makes it the main light: with N secondaries it also opens a 0x24
 * shared master (radiant_light_master_next_shared() /
 * radiant_light_master_rx_shared(), ttype low nibble 6, 1-byte address =
 * light index), polls each secondary with page 70 and relays their page 1 on
 * its broadcast channel. A Connect with index 2-63 makes it a secondary: it
 * opens a 0x24 shared slave to the main light named in the Connect and
 * answers there under its index; the core (MP 5.6, radiant_ant.c) releases
 * to it only its own or address-0 frames and sends only when addressed.
 *
 * RadiANT conventions beyond the spec (docs/device-profiles.md 3.21):
 * - Beacon modes 63 ("Beacon": 100 ms pulse, 1 s period) and 62 ("Beacon +
 *   steady"), described exactly by page 5, optional (cfg.beacon_modes).
 * - Standard flash modes always run at the spec's nominal segment times.
 * - A network clock: page 0xF8 on the shared channel at address 0 carries
 *   the main light's message count, and every RadiANT light of the network
 *   takes its pattern phase from it, whatever mode it runs. Lights in one
 *   mode flash together; lights in different modes flash on shared edges
 *   (every standard and Beacon period divides 2 s).
 *
 * Not thread safe: every call for one master from one context.
 */

#ifndef RADIANT_LIGHT_MASTER_H_
#define RADIANT_LIGHT_MASTER_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_light.h>

#ifdef __cplusplus
extern "C" {
#endif

/* RadiANT custom modes (5.3: custom modes count down from 63, no gaps). */
#define RADIANT_LIGHT_MODE_BEACON        63u
#define RADIANT_LIGHT_MODE_BEACON_STEADY 62u

/* The phase marker: a manufacturer-range page on the 0x24 shared channel,
 * address 0. Shared layout: [0] address 0, [1] 0xF8, [2] 'R' (0x52),
 * [3] version 1, [4] bits 0-5 the main's mode (for sniffers: a secondary
 * does not check it), bit 6 reserved 0, bit 7 group sync off; [5..6] the
 * network count: the main's message count, modulo 65536, of the message
 * that carries the marker (LE); [7] the sub-message offset, in 1/256 of a
 * message, added to the count. Recognised by page, signature and version
 * together. */
#define RADIANT_LIGHT_PAGE_PHASE      0xF8u
#define RADIANT_LIGHT_PHASE_SIGNATURE 0x52u
#define RADIANT_LIGHT_PHASE_VERSION   0x01u
#define RADIANT_LIGHT_PHASE_MODE_MASK 0x3Fu
#define RADIANT_LIGHT_PHASE_SYNC_OFF  0x80u
/* Shared-channel messages between markers: ~1 s. */
#define RADIANT_LIGHT_PHASE_EVERY     8u

/* 2 min of broadcast messages at 4084 counts: 120 * 32768 / 4084. */
#define RADIANT_LIGHT_CONTROLLER_TIMEOUT_MSGS 963u
/* Page 1 is sent this many times after an event (7.3.2). */
#define RADIANT_LIGHT_EVENT_REPEATS 3u
/* Disconnects a main light sends its secondaries before closing (7.16.1:
 * four broadcasts on the shared channel; 5.5 says at least three). */
#define RADIANT_LIGHT_DISCONNECT_REPEATS 4u
/* Copies of a requested page when the request says 0 (5 like the radar)
 * and the floor the spec requires (7.22.3: at least 2). */
#define RADIANT_LIGHT_REQUEST_DEFAULT 2u
/* Secondaries a main light tracks. 7.17: up to 62; a RadiANT main keeps
 * this many and ignores a Connect asking for more than it can poll. */
#define RADIANT_LIGHT_MAX_SECONDARIES 8u
/* Maker custom modes beside the Beacon pair. */
#define RADIANT_LIGHT_MAX_CUSTOM 4u
/* Poll rounds without a page 1 before a secondary is no longer relayed. */
#define RADIANT_LIGHT_MISSED_ROUNDS 4u

enum radiant_light_role {
	RADIANT_LIGHT_UNCONNECTED = 0,
	RADIANT_LIGHT_MAIN,
	RADIANT_LIGHT_SECONDARY,
};

enum radiant_light_action {
	RADIANT_LIGHT_ACT_NONE = 0,
	/* Open the 0x24 shared master: device number = own, trans type =
	 * own's upper nibble | 6 (Table 7-37), 1-byte addresses. */
	RADIANT_LIGHT_ACT_OPEN_SHARED_MASTER,
	/* Open the 0x24 shared slave to device/trans in the action, then
	 * write radiant_light_master_next_shared() as its first broadcast
	 * (which sets the shared address). */
	RADIANT_LIGHT_ACT_OPEN_SHARED_SLAVE,
	RADIANT_LIGHT_ACT_CLOSE_SHARED,
};

struct radiant_light_action_args {
	uint16_t device_number;
	uint8_t  trans_type;
};

struct radiant_light_master_cfg {
	uint8_t  light_type;        /* RADIANT_PROFILE_LIGHT_TYPE_* */
	uint16_t std_modes;         /* RADIANT_PROFILE_LIGHT_MODE_BIT(1..14) */
	bool     beacon_modes;      /* offer modes 63/62 */
	/* Beacon pulse level: 0 = the default (HIGH; MED for a headlight, to
	 * limit dazzle), else RADIANT_PROFILE_LIGHT_LEVEL_*. */
	uint8_t  beacon_level;
	/* Maker custom modes, numbered down from 61 (beacon on) or 63. */
	struct radiant_profile_light_mode_desc custom[RADIANT_LIGHT_MAX_CUSTOM];
	uint8_t  n_custom;
	bool     radar_supported;
	bool     beam;              /* high/low beam capable */
	bool     intensity_capable;
	uint8_t  battery_capacity;  /* 200 mAh units, 0xFF unknown */
	uint8_t  battery;           /* RADIANT_PROFILE_LIGHT_BATTERY_* */
	uint8_t  initial_mode;      /* 0 = off */
	struct radiant_profile_common_id id; /* pages 80/81, 16/17 */
	uint16_t device_number;     /* own 0x23 channel ID */
	uint8_t  trans_type;
	uint16_t controller_timeout_msgs; /* 0 = RADIANT_LIGHT_CONTROLLER_TIMEOUT_MSGS */
	/* The light's output changed: mode, high beam, intensity %. */
	void (*apply)(void *ctx, uint8_t mode, bool high_beam, uint8_t intensity);
	void *ctx;
};

/* Page 0xF8's fields. */
struct radiant_light_phase {
	uint8_t  mode;      /* the main's mode, 0-63 */
	bool     sync_off;  /* group sync off (across riders) */
	uint16_t net_count; /* the main's count of the carrying message */
	uint8_t  sub;       /* 1/256 of a message past net_count */
};

struct radiant_light_secondary {
	uint8_t index;   /* 2-63, 0 = slot free or disconnected */
	bool    heard;   /* page 1 received since connect */
	uint8_t missed;  /* poll rounds since its last page 1 */
	uint8_t page1[8]; /* latest page 1, broadcast layout */
};

struct radiant_light_master {
	struct radiant_light_master_cfg cfg;
	enum radiant_light_role role;
	uint8_t  index;
	uint8_t  controller_id;
	uint8_t  seq;
	uint8_t  mode;
	uint8_t  prev_mode;       /* restored when a timed mode ends */
	uint8_t  prev_intensity;  /* and its intensity */
	bool     high_beam;
	uint8_t  intensity;
	uint8_t  battery;
	/* Broadcast channel. */
	uint32_t m;               /* messages sent */
	uint32_t ctrl_last;       /* m at the last controller message */
	uint8_t  slot;            /* position in the 1,2,80,81 rotation */
	uint8_t  event_left;      /* page 1 repeats owed */
	uint8_t  req_page;
	uint8_t  req_desc;
	uint8_t  req_left;
	uint8_t  relay_next;      /* secondary relayed next */
	/* Shared channel. */
	uint16_t main_device;     /* secondary: the main light's channel */
	uint8_t  main_trans;
	uint8_t  n_secondaries;
	struct radiant_light_secondary sec[RADIANT_LIGHT_MAX_SECONDARIES];
	uint32_t sm;              /* shared messages sent (main) */
	uint8_t  poll_i;          /* secondary polled now */
	uint8_t  poll_left;       /* copies of the current poll left */
	uint8_t  fwd[8];          /* command forwarded to secondaries */
	uint8_t  fwd_left;
	bool     fwd_acked;
	uint8_t  disc_left;       /* shared messages owed before closing: the
				   * disconnects, then the call that closes */
	uint8_t  sreq_page;       /* secondary: page the main asked for */
	uint8_t  sreq_desc;
	uint8_t  sreq_left;
	/* Pattern clock, in ticks of the reference channel. The pattern
	 * position is (uint16_t)(tick - phase_origin) messages plus phase_sub
	 * 256ths: the network count, the same on every light of a network. */
	uint32_t tick;
	uint32_t phase_origin;    /* tick at network count 0 */
	uint32_t mode_start;      /* tick the current mode began (timed modes) */
	uint8_t  phase_sub;       /* 1/256 of a message, from the marker */
	bool     marker_due;      /* main: a marker is owed: set every
				   * RADIANT_LIGHT_PHASE_EVERY shared
				   * messages, cleared when one is sent */
	/* Pending channel action. */
	enum radiant_light_action action;
	struct radiant_light_action_args action_args;
};

/* -EINVAL for a NULL argument, a reserved light type, more custom modes
 * than fit, a custom mode that does not encode, an initial mode the light
 * does not support, a battery level outside 1-7 (Table 7-6), a beacon level
 * above HIGH, or device number 0. */
int radiant_light_master_init(struct radiant_light_master *m,
			      const struct radiant_light_master_cfg *cfg);

/* Next page for the 0x23 broadcast channel, broadcast layout. Call once
 * per message. */
void radiant_light_master_next(struct radiant_light_master *m, uint8_t *body);

/* A page a controller sent on the broadcast channel (acknowledged or not):
 * Connect, Light Settings, Disconnect, page 70 (and any other page, which
 * still counts as a controller message). 0 when acted on, -ENOTSUP for a
 * command the light ignores by rule (7.17.1, 7.18.9), -EINVAL for a page
 * that does not decode. */
int radiant_light_master_rx(struct radiant_light_master *m, const uint8_t *body);

/* Next page for the 0x24 shared channel, SHARED layout. Main: call once per
 * shared-channel message (on its EVENT_TX: the page goes out a period
 * later) and send it as broadcast, or as acknowledged when *acked is set.
 * After a Disconnect the main sends RADIANT_LIGHT_DISCONNECT_REPEATS of
 * them and asks for the close (radiant_light_master_action()) on the call
 * after the last, once that one has gone out, returning -EAGAIN; asked
 * with it, the close would drop it from the radio's buffer. Secondary: the page to keep in the shared slave's
 * broadcast buffer (the core sends it only in a window addressed to this
 * light); call after each received shared frame. -EAGAIN when the light
 * has no shared channel. A command forwarded to secondaries waits in one
 * slot: a second one before the first went out replaces it. */
int radiant_light_master_next_shared(struct radiant_light_master *m, uint8_t *body,
				     bool *acked);

/* A frame received on the 0x24 shared channel, SHARED layout. Main: a
 * secondary's reply. Secondary: a frame from the main (the core has
 * already dropped those for other lights). */
int radiant_light_master_rx_shared(struct radiant_light_master *m, const uint8_t *body);

/* The shared slave lost the main light and its search timed out (5.2.5):
 * back to unconnected. */
void radiant_light_master_shared_lost(struct radiant_light_master *m);

/* Pending channel change, cleared by the read. One slot: read it after
 * every call that can change the role (rx, rx_shared, next, next_shared,
 * shared_lost), or a later change replaces an unread one. */
enum radiant_light_action radiant_light_master_action(struct radiant_light_master *m,
						      struct radiant_light_action_args *args);

/* Battery level for page 1 (an event: page 1 is repeated). A level outside
 * 1-7 is ignored. */
void radiant_light_master_set_battery(struct radiant_light_master *m, uint8_t level);

/*
 * The pattern clock. Call radiant_light_master_tick() once per message of
 * the reference channel: a main light after each 0x24 transmission (0x23
 * when it has no secondaries), a secondary on its own timer at the channel
 * period, re-locked to each frame it hears. Order on a main: on the
 * EVENT_TX, the tick for the message that went out BEFORE
 * radiant_light_master_next_shared() builds the next one; the marker it
 * builds carries the count of the message it goes out in (one more).
 * Order on a secondary: the received frame's message is counted FIRST (by
 * the timer that already fired for it, or by a tick now), THEN the frame
 * goes to radiant_light_master_rx_shared(), so a marker sets the count of
 * the message it came in. Every marker heard re-sets the phase, so one
 * heard marker corrects any miscount. A light on its own (unconnected, or
 * a main with no secondaries) starts its pattern at a mode change; a light
 * in a network keeps the network's phase across mode changes. radiant_light_master_level() gives the output level
 * (RADIANT_PROFILE_LIGHT_LEVEL_*) `us` after the last tick, and the segment
 * index through *segment when not NULL.
 */
void radiant_light_master_tick(struct radiant_light_master *m);
uint8_t radiant_light_master_level(const struct radiant_light_master *m, uint32_t us,
				   uint8_t *segment);

/* Page 5 for a mode this light supports, -ENOTSUP otherwise. */
int radiant_light_master_mode_desc(const struct radiant_light_master *m, uint8_t mode,
				   struct radiant_profile_light_mode_desc *out);

/* Phase marker codec, shared layout. Encode: -EINVAL for a mode above 63.
 * Decode: -EINVAL unless page, signature and version all match; byte 4 bit
 * 6 is ignored. */
int radiant_light_phase_encode(const struct radiant_light_phase *p, uint8_t *body);
int radiant_light_phase_decode(const uint8_t *body, struct radiant_light_phase *p);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_LIGHT_MASTER_H_ */
