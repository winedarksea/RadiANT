/* SPDX-License-Identifier: Apache-2.0 */
/*
 * act_relay.h - the brake-light relay (docs/radiant-future-components.md
 * section 3.8): the application signal of the bike's brakes onto its own
 * lights as the Bike Lights page 34 Brake Override. A relay, not a
 * decision: one signal mapped onto one light command, best effort.
 *
 * The four rules, and where each is kept:
 *   1. Own bike only: the caller sends to the lights of the dongle's own
 *      light network (the main lights it connected, light index 0 through
 *      each, src/light_ctrl.c), never to another rider's. Group sync across
 *      riders never carries a brake state.
 *   2. Any brake lights it: lit while any brake reports applied; releasing
 *      one brake does not cancel another's.
 *   3. Refresh while applied: *force* again every ACT_RELAY_REFRESH_MS (at
 *      least every 1 s), so a long application stays lit past a light's
 *      override cap.
 *   4. Release, or silence, clears it: when every brake is released, or has
 *      not been heard for 3 of its refresh intervals, *cancel* three times.
 *      If all three are lost the light's own cap (5 s on a RadiANT light)
 *      ends it. The refresh interval is the one the brake declares
 *      (declaration 16 byte 5: act_relay_refresh_of()), else
 *      ACT_RELAY_DEFAULT_REFRESH_MS, and never less than
 *      ACT_RELAY_MIN_REFRESH_MS: a brake that declares an interval its
 *      channel cannot carry is not cancelled while it still reports
 *      (review 10: the light holds until the brake is silent).
 * A page 1 with neither demand nor engagement available (owner ruling 9)
 * holds that brake's last state: it neither lights nor cancels, and it is
 * not a report, so after 3 of its refresh intervals with nothing else the
 * brake is silent and rule 4 cancels.
 * A light that misses a command (its controller busy) is sent it again:
 * a force at the next ACT_RELAY_CANCEL_GAP_MS, a cancel up to
 * ACT_RELAY_CANCELS more times (act_relay_missed()).
 * Page 1 is acted on as heard, unverified (3.8): a forged brake light only
 * annoys, and rule 4 and the cap bound it.
 *
 * Kernel-free: the caller reports each brake page 1 and asks
 * act_relay_tick() what to send now.
 */
#ifndef ACT_RELAY_H_
#define ACT_RELAY_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ACT_RELAY_BRAKES            4u
#define ACT_RELAY_REFRESH_MS        800    /* rule 3: under 1 s */
#define ACT_RELAY_CANCELS           3u     /* rule 4 */
#define ACT_RELAY_CANCEL_GAP_MS     250    /* between the three cancels */
#define ACT_RELAY_SILENT_INTERVALS  3      /* rule 4: silence */
/* A brake that has not declared its refresh interval (declaration 16):
 * its channel at 8 Hz with page 1 in most messages. */
#define ACT_RELAY_DEFAULT_REFRESH_MS 250u
/* The shortest refresh interval the silence rule uses: two messages of the
 * 8 Hz brake channel, the gap a brake's page 1 keeps while applied
 * (RADIANT_ACT_BRAKE_P1_EVERY). A shorter declaration is taken as this. */
#define ACT_RELAY_MIN_REFRESH_MS 250u

enum act_relay_action {
	ACT_RELAY_NONE = 0,
	ACT_RELAY_FORCE,
	ACT_RELAY_CANCEL,
};

struct act_relay_brake {
	bool used;
	bool applied;              /* the last state reported (held over n/a) */
	uint32_t id;               /* the caller's: a binding index */
	uint16_t refresh_ms;
	int64_t heard;             /* the last page 1 with a state */
};

struct act_relay {
	struct act_relay_brake b[ACT_RELAY_BRAKES];
	bool lit;                  /* forced, not yet cancelled */
	int64_t last_force;
	uint8_t cancels_left;
	uint8_t cancel_retries;    /* cancels sent again for a busy light */
	int64_t last_cancel;
	uint32_t forces;           /* sent, for the log */
	uint32_t cancels;
};

void act_relay_init(struct act_relay *r);
/* A brake's page 1: `applied` 1, 0, or -1 (neither signal available: its
 * last state holds). `refresh_ms` its declared refresh interval, 0
 * unknown. False when ACT_RELAY_BRAKES other brakes already have the
 * slots: this one is not relayed. */
bool act_relay_brake(struct act_relay *r, uint32_t id, int64_t now, int applied,
		     uint16_t refresh_ms);
/* The refresh interval a brake declares (declaration 16 byte 5, 10 ms) on
 * page 57, in ms; 0 when `page` is not that declaration or declares none. */
uint16_t act_relay_refresh_of(const uint8_t page[8]);
/* The action act_relay_tick() just gave reached no light (each one's
 * controller busy): it goes again. */
void act_relay_missed(struct act_relay *r, int64_t now, enum act_relay_action a);
/* The brake is no longer the bike's (unpaired, unbound). */
void act_relay_forget(struct act_relay *r, uint32_t id);
/* True while some brake counts as applied now (rules 2 and 4). */
bool act_relay_applied(const struct act_relay *r, int64_t now);
/* What to send now: call at least every ACT_RELAY_CANCEL_GAP_MS while
 * act_relay_busy(), and at each brake page heard. At most one action. */
enum act_relay_action act_relay_tick(struct act_relay *r, int64_t now);
bool act_relay_busy(const struct act_relay *r);

#ifdef __cplusplus
}
#endif

#endif /* ACT_RELAY_H_ */
