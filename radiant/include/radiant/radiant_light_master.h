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
 * - Custom mode 61 ("Brake only"), optional (cfg.brake_only_mode): dark until
 *   a brake lights it, then dark again. Mode 0 is truly off: no brake and no
 *   other override lights it.
 * - Standard flash modes always run at fixed segment times: the spec's
 *   nominal ones, but 500 ms for slow flash (60 flashes a minute).
 * - A network clock: page 0xF8 on the shared channel at address 0 carries
 *   the main light's message count, and every RadiANT light of the network
 *   takes its pattern phase from it, whatever mode it runs. Lights in one
 *   mode flash together; lights in different modes flash on shared edges
 *   (every standard and Beacon period divides 2 s).
 * - Overrides: a level drawn over the pattern (radiant_light_master_output():
 *   the brighter of the two), never a mode. Page 34's Brake Override (7.18.7,
 *   cfg.sync_brake) drives one; the light's own brake sensor another
 *   (radiant_light_master_override()); a maker may add its own. An override
 *   never touches the phase, the mode or sync: the pattern runs on beneath
 *   it and shows in step when it ends. A light in mode 0 stays dark.
 * - A press on the light (radiant_light_master_set_local_mode()) changes this
 *   light only and holds until a controller asks for something else. A Garmin
 *   Edge sends a setting again every ~2 s, each time with a new sequence
 *   number, so a repeat is told by what it asks for, not by its number.
 *   Page 1 then carries a number of the light's own (RADIANT_LIGHT_LOCAL_SEQ),
 *   which is how the Edge notices the press.
 * - Group sync across riders (cfg.group_sync): the decisions of
 *   radiant_light_sync.h and the beacon channel (radiant_light_beacon.h),
 *   which the app joins to this master
 *   (radiant_light_master_group_*()). A rider turns it off
 *   with page 0xFA until the light is next switched on. Sync never makes the
 *   light darker for longer than its mode does: any move back is absorbed
 *   only by holding lit segments longer, at most 250 ms per flash.
 *
 * Not thread safe: every call for one master from one context.
 */

#ifndef RADIANT_LIGHT_MASTER_H_
#define RADIANT_LIGHT_MASTER_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_light_sync.h>
#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_light.h>

#ifdef __cplusplus
extern "C" {
#endif

/* RadiANT custom modes (5.3: custom modes count down from 63, no gaps). */
#define RADIANT_LIGHT_MODE_BEACON        63u
#define RADIANT_LIGHT_MODE_BEACON_STEADY 62u
#define RADIANT_LIGHT_MODE_BRAKE_ONLY    61u

/* Page 1's sequence number after a press on the light: 0x60-0x7F, one more for
 * each press, until the next command puts its own number there. The profile
 * has the field hold the last command's number (7.4.7) and no way to tell of a
 * press. Garmin's RTL510, RTL515 and RearVue 820 all count this way
 * (varia-c7-modes, 2026-11-25), and an Edge in its Auto light mode goes to
 * Individual on it; with the old number kept, its next Auto change overrode
 * the press (bench 2026-12-25). */
#define RADIANT_LIGHT_LOCAL_SEQ      0x60u
#define RADIANT_LIGHT_LOCAL_SEQ_MASK 0x1Fu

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
/* One message in counts of 1/32768 s (RADIANT_PROFILE_LIGHT_PERIOD). */
#define RADIANT_LIGHT_MSG_COUNTS      4084u
/* A secondary that has heard no marker for this many messages (10 s) has a
 * foreign main: it takes part in group sync on its own. */
#define RADIANT_LIGHT_FOREIGN_MSGS    80u
/* And one whose RadiANT main has fallen silent this long (40 s): its main is
 * gone. A shorter wait lets heavy loss part a network, and the main's next
 * marker then cuts a flash. */
#define RADIANT_LIGHT_SILENT_MSGS     320u
/* Holds: at most this many counts (250 ms) per flash, given back once the
 * pattern has been dark and at least this many messages (~2 s) passed. */
#define RADIANT_LIGHT_HOLD_BUDGET     8192u
#define RADIANT_LIGHT_HOLD_CYCLE_MSGS 16u
/* A secondary further ahead of its marker than this (1 ms) holds. */
#define RADIANT_LIGHT_MARKER_JITTER 33

/* Override sources (radiant_light_master_override()). The page 34 brake is
 * the master's own; the local brake is the light's sensor (an IMU); from
 * RADIANT_LIGHT_OVR_MAKER up, a maker's (a find-my-light flash, an alarm). */
#define RADIANT_LIGHT_OVR_BRAKE       0u
#define RADIANT_LIGHT_OVR_BRAKE_LOCAL 1u
#define RADIANT_LIGHT_OVR_MAKER       2u
#ifndef RADIANT_LIGHT_OVERRIDES
#define RADIANT_LIGHT_OVERRIDES       4u
#endif
#if RADIANT_LIGHT_OVERRIDES > 8
#error "RADIANT_LIGHT_OVERRIDES: radiant_light_master_overrides() is an 8-bit mask"
#endif
#if RADIANT_LIGHT_OVERRIDES < RADIANT_LIGHT_OVR_MAKER
#error "RADIANT_LIGHT_OVERRIDES: the two brake slots are always indexed"
#endif
/* An override's time: until radiant_light_master_override() clears it. */
#define RADIANT_LIGHT_OVR_UNTIL_CLEARED 0xFFFFu
/* 7.18.7 gives a forced brake event no length: it lasts until a cancel, or
 * this long after the last force (a lost cancel cannot leave it on). */
#define RADIANT_LIGHT_BRAKE_TIMEOUT_MS 5000u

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
/* A Light Settings for every light goes out twice, unacknowledged. A secondary
 * whose page 1 then does not show it gets it again, at most this many times,
 * and only within so many shared messages (20 s) of the command: a light that
 * joins later is not given an old one. */
#define RADIANT_LIGHT_REPEAT_TRIES 4u
#define RADIANT_LIGHT_REPEAT_MSGS  160u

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
	/* Offer mode 61: no pattern, overrides (a brake) still show. Without
	 * beacon_modes it is still 61, so 62 and 63 are a gap in the numbers
	 * (5.3 counts custom modes down from 63 with none): a controller that
	 * only counts down does not find it. */
	bool     brake_only_mode;
	/* Maker custom modes, numbered down from 63, or from 61 with
	 * beacon_modes, or from 60 with brake_only_mode. */
	struct radiant_profile_light_mode_desc custom[RADIANT_LIGHT_MAX_CUSTOM];
	uint8_t  n_custom;
	bool     radar_supported;
	bool     beam;              /* high/low beam capable */
	bool     intensity_capable;
	/* Page 2 Synchronous Brake Light: page 34's Brake Override lights the
	 * light (RADIANT_LIGHT_OVR_BRAKE, level HIGH). */
	bool     sync_brake;
	/* Page 2 Auto Intensity: page 34 turns it on and off; apply() then
	 * gets intensity RADIANT_PROFILE_LIGHT_INTENSITY_AUTO and the maker's
	 * own rule sets the brightness (7.4.9). */
	bool     auto_intensity;
	uint16_t brake_timeout_ms;  /* 0 = RADIANT_LIGHT_BRAKE_TIMEOUT_MS */
	uint8_t  battery_capacity;  /* 200 mAh units, 0xFF unknown */
	uint8_t  battery;           /* RADIANT_PROFILE_LIGHT_BATTERY_* */
	uint8_t  initial_mode;      /* 0 = off */
	bool     group_sync;        /* takes part in group sync across riders
				     * (0xFA, the beacon); a maker's build switch */
	struct radiant_profile_common_id id; /* pages 80/81, 16/17 */
	uint16_t device_number;     /* own 0x23 channel ID */
	uint8_t  trans_type;
	uint16_t controller_timeout_msgs; /* 0 = RADIANT_LIGHT_CONTROLLER_TIMEOUT_MSGS */
	/* The light's output changed: mode, high beam, intensity % (or
	 * RADIANT_PROFILE_LIGHT_INTENSITY_AUTO while auto intensity is on). */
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

/* What radiant_light_master_level() needs of the current mode, kept from
 * the last mode change and phase move so the LED's sample (2 kHz) does no
 * 64-bit division. Checked against the mode and position it was made for:
 * a stale one only costs the slow path, never a wrong level. */
struct radiant_light_pattern {
	bool     valid;
	uint8_t  mode;     /* made for this mode */
	uint8_t  n;        /* segments; 0: not a defined pattern */
	uint8_t  steady;   /* n == 0: the level, whatever the time */
	uint16_t since;    /* made at this (uint16_t)(tick - phase_origin) */
	uint16_t cnt;      /* and this phase_cnt */
	uint32_t seg_us;
	uint32_t period_us;
	uint32_t base_us;  /* position at the last tick, mod the period */
	uint8_t  seg[RADIANT_PROFILE_LIGHT_SEGMENTS];
};

/* What controllers last asked of this light, followed or not. A light without
 * a beam, a settable intensity or auto intensity never notes those. */
union radiant_light_ask {
	struct {
		uint8_t mode;         /* 0 off, 0xFF nothing asked */
		uint8_t intensity;    /* %, 0xFF the mode's own */
		uint8_t beam;         /* RADIANT_PROFILE_LIGHT_BEAM_* */
		uint8_t auto_setting; /* page 34: 1 off, 2 on, 0 not asked */
	} f;
	uint32_t all;             /* to compare */
};

struct radiant_light_secondary {
	uint8_t index;   /* 2-63, 0 = slot free or disconnected */
	bool    heard;   /* page 1 received since connect */
	uint8_t missed;  /* poll rounds since its last page 1 */
	uint8_t repeats; /* of `again` this light may still get; 0: none owed */
	bool    behind;  /* a page 1 since the last copy showed an older number */
	uint8_t before;  /* sequence number last sent to it before `again` */
	uint8_t last;    /* and last sent to it, a brake alone included */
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
	bool     auto_on;         /* auto intensity (cfg.auto_intensity) */
	bool     local;           /* a local mode holds */
	uint8_t  local_seq;       /* presses, 0..31: RADIANT_LIGHT_LOCAL_SEQ */
	union radiant_light_ask ask;
	/* Overrides: messages left (0 off, RADIANT_LIGHT_OVR_UNTIL_CLEARED
	 * held) and level, per source. */
	uint16_t ovr_left[RADIANT_LIGHT_OVERRIDES];
	uint8_t  ovr_level[RADIANT_LIGHT_OVERRIDES];
	struct radiant_light_pattern pat;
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
	uint8_t  again[8];        /* the last Light Settings for every light,
				   * for the secondaries that missed it */
	uint32_t again_sm;        /* sm when it came */
	uint8_t  disc_left;       /* shared messages owed before closing: the
				   * disconnects, then the call that closes */
	uint8_t  sreq_page;       /* secondary: page the main asked for */
	uint8_t  sreq_desc;
	uint8_t  sreq_left;
	/* Pattern clock, in ticks of the reference channel. The pattern
	 * position is (uint16_t)(tick - phase_origin) messages plus phase_cnt
	 * counts: the network count, the same on every light of a network. */
	uint32_t tick;
	uint32_t phase_origin;    /* tick at network count 0 */
	uint32_t mode_start;      /* tick the current mode began (timed modes) */
	uint16_t phase_cnt;       /* counts past the message, 0..4083 */
	bool     marker_due;      /* main: a marker is owed: set every
				   * RADIANT_LIGHT_PHASE_EVERY shared
				   * messages, cleared when one is sent */
	bool     locked;          /* secondary: has a marker's phase */
	bool     marker_heard;    /* secondary: a marker since connecting */
	bool     main_sync_off;   /* secondary: its main's marker says off */
	uint32_t marker_tick;     /* secondary: tick of the last marker */
	/* Holds (moving the phase back without a dark gap): counts still to
	 * absorb, and what this ~2 s cycle may still absorb. */
	uint32_t hold_left;
	uint32_t hold_budget;
	uint32_t held_cycle;      /* absorbed since the budget came back */
	uint32_t held_max;        /* the most absorbed on one budget */
	uint32_t refill_tick;     /* tick the budget was first spent */
	int32_t  corr;            /* a group correction, applied at the tick */
	bool     corr_set;
	int32_t  drift;           /* group drift, added at the tick */
	/* Group sync. */
	bool     rider_sync_off;  /* page 0xFA said off (until switched off) */
	bool     left;            /* radiant_light_master_leave(): no group sync */
	uint16_t group_domain;    /* what the beacon carries; 0: none */
	uint8_t  group_age;       /* age byte, relay bit included */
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

/* The rider picked `mode` on this light: applied at the mode's own intensity,
 * auto intensity off, and page 1 reports it with a number of its own
 * (RADIANT_LIGHT_LOCAL_SEQ). No other light is told, also not
 * by a main light, and in a network the network's phase is kept. The mode then
 * holds until a controller asks for something else: a command (or a Connect's
 * state) that asks for what was last asked changes neither mode, beam,
 * intensity nor auto intensity, though it is confirmed as ever and its brake
 * setting is obeyed. A command that changes only the intensity or the beam
 * and keeps the mode is followed, and the hold goes on. What was last asked is
 * forgotten when the light leaves its network and when a controller with
 * another ID connects it, so a new controller's first command counts as new.
 * -ENOTSUP for a mode the light does not support.
 *
 * Limit: a rider who picks on the controller the very mode it asked for last,
 * before the press, looks like a repeat, and the press holds. Another mode
 * first, and then that one works. Off is such a mode too: if off was asked last
 * and a press lit the light, a second off is held, and a lit mode must be
 * picked before off works (docs/device-profiles.md 3.21). */
int radiant_light_master_set_local_mode(struct radiant_light_master *m, uint8_t mode);

/* This light leaves its network by itself, as before it switches off: a main
 * light tells its secondaries first (RADIANT_LIGHT_DISCONNECT_REPEATS
 * messages of the shared channel, so that they need not search for it), a
 * secondary just goes. Done once RADIANT_LIGHT_ACT_CLOSE_SHARED was served.
 * Every light, one on its own too, leaves group sync at once and for good. */
void radiant_light_master_leave(struct radiant_light_master *m);

/* Next page for the 0x23 broadcast channel, broadcast layout. Call once
 * per message. */
void radiant_light_master_next(struct radiant_light_master *m, uint8_t *body);

/* A page a controller sent on the broadcast channel (acknowledged or not):
 * Connect, Light Settings, Disconnect, page 70 (and any other page, which
 * still counts as a controller message). 0 when acted on, -ENOTSUP for a
 * command the light ignores by rule (7.17.1, 7.18.9), -EINVAL for a page
 * that does not decode, -EAGAIN for a Connect from its own controller into
 * another network while it still tells its secondaries to disconnect (the
 * light is unconnected after that: the controller's next Connect joins). */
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
 * slot: a second one before the first went out replaces it.
 *
 * A Light Settings for every light is also repeated to each secondary whose
 * page 1 still shows a sequence number from before it (5.4.1),
 * RADIANT_LIGHT_REPEAT_TRIES at most, one copy before that light's polls:
 * markers and new commands go first. From before it are: the number the light
 * showed last, the last one this main sent it before the command or since, and
 * the Connect's. Any other number ends the repeats, so a press on the light holds
 * once the main has heard it. A light that shows a still older number, with two
 * commands lost since, gets no repeat. The next command for that light ends them
 * too. Not repeated: a brake setting, which would come too late to be true, and
 * a command for one light, which goes acknowledged and whose controller sees
 * that light's page 1 and retries (5.4.1). */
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
 * heard marker corrects any miscount; a secondary found more than 1 ms
 * (and under 1 s) ahead holds lit segments until it is back in step,
 * rather than jumping back (radiant_light_master_group_correct()'s rule).
 * A light on its own (unconnected, or a main with no secondaries) starts
 * its pattern at a mode change, unless it takes part in group sync; a light
 * in a network keeps the network's phase across mode changes. Holds move
 * the phase only at a tick, so the marker and the beacon carry what the light
 * shows. radiant_light_master_level() gives the output level
 * (RADIANT_PROFILE_LIGHT_LEVEL_*) `us` after the last tick, and the segment
 * index through *segment when not NULL.
 */
void radiant_light_master_tick(struct radiant_light_master *m);
/* The pattern runs on by `us` that no message counts, and the next tick is
 * measured from there: when the reference channel changes, its next message comes
 * at any part of a period after the last tick. The output does not change. */
void radiant_light_master_run_on(struct radiant_light_master *m, uint32_t us);
uint8_t radiant_light_master_level(const struct radiant_light_master *m, uint32_t us,
				   uint8_t *segment);

/*
 * Overrides. radiant_light_master_output() is what the LED shows: the
 * brighter of the pattern (radiant_light_master_level()) and every active
 * override, and the pattern alone in mode 0 (off stays dark). Sync and holds
 * read the pattern, never this. radiant_light_master_override() sets source
 * `src` (RADIANT_LIGHT_OVR_*, below RADIANT_LIGHT_OVERRIDES) to `level`
 * (RADIANT_PROFILE_LIGHT_LEVEL_*) for `ms` (rounded up to whole messages;
 * RADIANT_LIGHT_OVR_UNTIL_CLEARED: until cleared), or clears it with level
 * OFF or ms 0; -EINVAL for a bad source or level. Overrides end at the tick
 * their time runs out. Either brake source makes page 1 report intensity
 * RADIANT_PROFILE_LIGHT_INTENSITY_BRAKE (7.4.9) while the light is on.
 * radiant_light_master_overrides() gives the active sources as a bit mask
 * (bit = source), 0 in mode 0: a maker's driver may pick a brake brightness
 * from it, the level alone saying only HIGH.
 */
uint8_t radiant_light_master_output(const struct radiant_light_master *m, uint32_t us);
int radiant_light_master_override(struct radiant_light_master *m, uint8_t src, uint8_t level,
				  uint16_t ms);
uint8_t radiant_light_master_overrides(const struct radiant_light_master *m);

/*
 * Group sync glue (radiant_light_sync.h). The role: OFF without
 * cfg.group_sync, after a rider's 0xFA off, in mode 0, or as a secondary
 * whose RadiANT main says off, or in its first RADIANT_LIGHT_FOREIGN_MSGS
 * messages as a secondary with no marker yet; FOLLOW for a secondary that
 * heard its main's marker in the last RADIANT_LIGHT_SILENT_MSGS messages;
 * LEAD otherwise (a secondary that has never heard one has a foreign main, one
 * that no longer does has lost its main).
 */
enum radiant_light_sync_role radiant_light_master_group_role(const struct radiant_light_master *m);
/* What the beacon carries (radiant_light_sync_advert()); domain 0: none. */
void radiant_light_master_group_set(struct radiant_light_master *m, uint16_t domain,
				    uint8_t age_byte);
/* Move the phase by `counts` (negative: back), from the next tick: a hold
 * started mid-message would count the part already shown. Replaces one not
 * yet applied. A move back is held out of
 * lit segments, at most RADIANT_LIGHT_HOLD_BUDGET per flash, so no dark
 * segment ever grows; a move forward (only ever small from
 * radiant_light_sync: it shortens a segment by up to 20 ms) and any move in
 * a mode with no phase (steady, random, off) are applied at once. Replaces
 * a hold in progress. */
void radiant_light_master_group_correct(struct radiant_light_master *m, int32_t counts);
/* Add `counts` of drift (radiant_light_sync_take_drift()) from the next tick:
 * back onto a hold, forward off one first. */
void radiant_light_master_group_drift(struct radiant_light_master *m, int32_t counts);
/* A hold of more than RADIANT_LIGHT_SYNC_SMALL is still being absorbed: the
 * light's position is not yet the one it chose. */
bool radiant_light_master_group_busy(const struct radiant_light_master *m);
/* The position in the 2 s cycle, in counts, `us` after the last tick. */
uint16_t radiant_light_master_cycle_pos(const struct radiant_light_master *m, uint32_t us);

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
