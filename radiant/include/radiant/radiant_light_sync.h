/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Bike Lights group sync: RadiANT lights on different riders, with no ANT+
 * network between them, flash on the same edges. Best effort, RadiANT lights
 * only. A pure state machine with no I/O and no clock of its own, beside
 * radiant_light_master (which applies what this module decides, under the
 * safety rules in radiant_light_master.h) and tested apart from it.
 *
 * Every standard and Beacon period divides 2 s, and a light in a network
 * already runs one phase whatever its mode (the network clock, page 0xF8).
 * So group sync agrees on one number: the position in a shared 2 s cycle,
 * in 1/32768 s ("counts"; the cycle is 65536 counts, 16 bits).
 *
 * On air the fields below go in the beacon every light sends on one shared
 * channel ID (radiant_light_beacon.h). "0xF9" in this file is the page that
 * carried them before, in the 0x23 broadcast rotation every 8th message; no
 * release sent it and no light does now, but its codec is still here. Its layout:
 * [0] 0xF9, [1] 'R' (0x52), [2] version 1, [3..4] pos: the sender's position
 * in the 2 s cycle at this frame's transmission (LE), [5..6] domain: the
 * founder's device number (LE, never 0), [7] bits 0-6 age: 0 under a minute,
 * else 1 + 8 * log2 of the domain's age in minutes, rounded down (eight
 * steps per doubling), at most RADIANT_LIGHT_SYNC_AGE_MAX (72, about 7.8 h,
 * more than any ride); bit 7 relay: the
 * sender is a secondary following its own main light, whose phase it
 * repeats (counted as a member only where no other member is heard).
 *
 * A light listens in a background scan of 1.1 s every 20 s (every 5 s for
 * the first minute) and places each 0xF9 by its radio RX timestamp. The
 * caller turns that into an offset: own position minus the sender's, signed,
 * in counts (wrapped to (-1 s, 1 s]).
 *
 * Election by domains, not leaders: a domain is a phase a founder started
 * and every member keeps alive. A light joins the OLDER domain (lower ID
 * breaks a tie), after hearing it in two scan windows in a row at a
 * consistent phase (within 5 ms), established (a minute old) over new,
 * else only a domain at least twice as old (8 codes higher) or, within a
 * factor of 2, one with a lower ID, so two of about one age never swap back
 * and forth (twice as old as the oldest domain it held in the last 10 min,
 * so no chain of switches comes round); it keeps the best few of a
 * window, so one that jumps never blocks a steady one. Inside a domain each
 * light moves by half the median offset to the members it heard, while that
 * is under 20 ms, and feeds a quarter of what is left into a rate (leaking
 * 1/8 toward 0), issued a count at a time between windows (take_drift);
 * above 20 ms only the light that is ahead (offset in (0, 1 s)) moves, by
 * the whole offset. The light master absorbs every move back by holding lit
 * segments; a light still holding sends no 0xF9 and acts on no window. A
 * light that hears no member of its domain for 5 min founds a new one (its
 * own number, age 0, same phase). A circuit breaker turns group sync off for
 * 30 min after 2 going-backwards events in 10 min: a flip-back to a domain
 * left within 10 min, a large in-domain correction, or more than 6 switches.
 *
 * Time is the caller's millisecond clock (it may wrap). Not thread safe.
 */

#ifndef RADIANT_LIGHT_SYNC_H_
#define RADIANT_LIGHT_SYNC_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Page 0xF9 (group phase, 0x23 broadcast rotation). */
#define RADIANT_LIGHT_PAGE_GROUP        0xF9u
/* Page 0xFA (group sync on/off, a controller's acknowledged command). */
#define RADIANT_LIGHT_PAGE_GROUP_CMD    0xFAu
#define RADIANT_LIGHT_GROUP_SIGNATURE   0x52u
#define RADIANT_LIGHT_GROUP_VERSION     0x01u
#define RADIANT_LIGHT_GROUP_RELAY       0x80u
#define RADIANT_LIGHT_GROUP_CMD_ON      0x01u
/* 0x23 messages between 0xF9 pages: ~1 s. */
#define RADIANT_LIGHT_GROUP_EVERY       8u

/* Units: counts of 1/32768 s. */
#define RADIANT_LIGHT_SYNC_CYCLE        65536u   /* 2 s */
#define RADIANT_LIGHT_SYNC_SMALL        655      /* 20 ms: a small correction */
#define RADIANT_LIGHT_SYNC_CONSISTENT   164      /* 5 ms: switch hysteresis */
#define RADIANT_LIGHT_SYNC_AGE_MAX      72u      /* about 7.8 h and over */
#define RADIANT_LIGHT_SYNC_AGE_OCTAVE   8u       /* codes per doubling of age */

#define RADIANT_LIGHT_SYNC_MEMBERS      16u      /* heard per window */
#define RADIANT_LIGHT_SYNC_WINDOW_MS    1100u
#define RADIANT_LIGHT_SYNC_PERIOD_MS    20000u
#define RADIANT_LIGHT_SYNC_BURST_PERIOD_MS 5000u
#define RADIANT_LIGHT_SYNC_BURST_MS     60000u
#define RADIANT_LIGHT_SYNC_LEASE_MS     300000u  /* 5 min */
#define RADIANT_LIGHT_SYNC_MEMORY_MS    600000u  /* 10 min */
#define RADIANT_LIGHT_SYNC_TRIP_MS      1800000u /* 30 min */
#define RADIANT_LIGHT_SYNC_MAX_SWITCHES 6u       /* in 10 min */
#define RADIANT_LIGHT_SYNC_LEFT         4u       /* domains remembered */
#define RADIANT_LIGHT_SYNC_CANDS        4u       /* candidates kept a window */
/* Rate (own clock against its domain's), in counts per 1000 s: 200 ppm. */
#define RADIANT_LIGHT_SYNC_RATE_MAX     6554

/* Page 0xF9's fields. */
struct radiant_light_group {
	uint16_t pos;    /* counts into the 2 s cycle at TX */
	uint16_t domain; /* founder's device number, 1-65535 */
	uint8_t  age;    /* 0..RADIANT_LIGHT_SYNC_AGE_MAX */
	bool     relay;
};

/* Page 0xFA's fields. Broadcast layout: [0] 0xFA, [1] light index (0 every
 * light), [2] 'R', [3] version 1, [4] seq (echoed on page 1, as Light
 * Settings), [5] bit 0 group sync on, bits 1-7 reserved 0, [6..7] 0xFF. On
 * the 0x24 shared channel bytes 0 and 1 swap, as for the light pages. */
struct radiant_light_group_cmd {
	uint8_t index;
	uint8_t seq;
	bool    on;
};

/* What the light is to the group (radiant_light_master_group_role()). */
enum radiant_light_sync_role {
	RADIANT_LIGHT_SYNC_OFF = 0, /* no scan, no 0xF9 */
	RADIANT_LIGHT_SYNC_LEAD,    /* listens and adjusts its own phase */
	RADIANT_LIGHT_SYNC_FOLLOW,  /* a secondary under a RadiANT main: listens
				     * for its main's domain, relays it, never
				     * adjusts */
};

struct radiant_light_sync_heard {
	uint16_t dev;
	uint16_t domain;
	uint8_t  age;
	bool     relay;
	int16_t  off;
};

/* A better domain heard in a window, and its median offset. */
struct radiant_light_sync_cand {
	uint16_t domain;
	int16_t  off;
};

struct radiant_light_sync_stats {
	uint32_t windows;
	uint32_t heard;
	uint32_t corrections;  /* small, issued */
	uint32_t large;        /* large in-domain, issued */
	uint32_t switches;
	uint32_t flip_backs;
	uint32_t trips;
	int16_t  last_median;  /* own domain, last window with members */
	uint8_t  last_members;
};

struct radiant_light_sync {
	uint16_t self;
	bool     active;          /* role was not OFF at the last step */
	bool     in_window;
	bool     tripped;
	bool     busy;            /* the master was holding at the last step */
	bool     win_busy;        /* ... at any step of the open window */
	bool     follow_known;    /* follower: heard its main's 0xF9 */
	uint8_t  role;            /* enum radiant_light_sync_role, last step */
	uint16_t domain;
	uint32_t born_ms;         /* now - the domain's age */
	uint32_t now_ms;
	uint32_t start_ms;        /* sync became active: the boot burst */
	uint32_t window_start_ms;
	uint32_t next_window_ms;
	uint32_t last_member_ms;
	uint32_t trip_until_ms;
	uint32_t window_no;
	struct radiant_light_sync_heard heard[RADIANT_LIGHT_SYNC_MEMBERS];
	uint8_t  n_heard;
	/* Switch hysteresis: the best domains (better than its own) heard in
	 * the last window, best first. One that jumps (a spoofer) or appears
	 * once never blocks a steady one behind it. */
	struct radiant_light_sync_cand cand[RADIANT_LIGHT_SYNC_CANDS];
	/* Frequency: the drift each window sees, a quarter at a time, applied
	 * between windows a count at a time. Two +-50 ppm crystals would
	 * otherwise part by 2 ms per 20 s window. */
	int32_t  rate;            /* counts per 1000 s, +-RADIANT_LIGHT_SYNC_RATE_MAX */
	int32_t  rate_acc;        /* not yet issued, counts x 1e6 */
	int32_t  drift;           /* issued, not yet taken */
	uint32_t rate_ms;         /* last rate update */
	bool     rate_ref;        /* rate_ms is valid */
	uint32_t step_ms;         /* last step */
	uint8_t  n_cand;
	uint32_t cand_window;
	/* Domains left, for flip-backs. */
	uint16_t left[RADIANT_LIGHT_SYNC_LEFT];
	uint32_t left_ms[RADIANT_LIGHT_SYNC_LEFT];
	uint32_t left_born_ms[RADIANT_LIGHT_SYNC_LEFT]; /* its birth, as held */
	/* Breaker. */
	uint32_t ev_ms[2];
	uint8_t  n_ev;            /* valid entries in ev_ms, newest last */
	uint32_t sw_ms[RADIANT_LIGHT_SYNC_MAX_SWITCHES + 1u];
	uint8_t  n_sw;
	/* Output. */
	int32_t  pending;         /* counts; negative = move back */
	bool     pending_set;
	struct radiant_light_sync_stats stats;
};

/* Codecs, broadcast layout. Decode refuses (-EINVAL) a wrong page,
 * signature or version, domain 0, an age above the maximum, or (0xFA)
 * reserved flag bits set. Encode refuses the same. */
int radiant_light_group_encode(const struct radiant_light_group *g, uint8_t *body);
int radiant_light_group_decode(const uint8_t *body, struct radiant_light_group *g);
int radiant_light_group_cmd_encode(const struct radiant_light_group_cmd *c, uint8_t *body);
int radiant_light_group_cmd_decode(const uint8_t *body, struct radiant_light_group_cmd *c);

/* The age code for an age in ms. */
uint8_t radiant_light_sync_age_code(uint32_t age_ms);

/** The shortest age, in ms, that @p code stands for (0 for code 0). */
uint32_t radiant_light_sync_age_floor_ms(uint8_t code);

/* Switched on (or woken): a fresh start, founder of its own domain. */
void radiant_light_sync_init(struct radiant_light_sync *s, uint16_t self, uint32_t now_ms);

/* Call often (every message is plenty): runs the window schedule, the lease
 * and the breaker, and evaluates a window as it closes. `main_dev` is the
 * main light's device number (FOLLOW). `busy`: the light master is still
 * absorbing a large correction (radiant_light_master_group_busy()): its
 * position is not yet the one it chose, so it neither acts on a window nor
 * sends a 0xF9 (others would take it for a member out of step).
 * True while a scan window should be open. */
bool radiant_light_sync_step(struct radiant_light_sync *s, uint32_t now_ms,
			     enum radiant_light_sync_role role, uint16_t main_dev, bool busy);

/* A 0xF9 heard in the open window from device `dev`, `off` = own position
 * minus the sender's at the frame's RX instant, in counts. Ignored outside a
 * window, from itself, and past RADIANT_LIGHT_SYNC_MEMBERS senders. */
void radiant_light_sync_heard(struct radiant_light_sync *s, uint16_t dev,
			      const struct radiant_light_group *g, int16_t off);

/* The correction decided at the last window, in counts (negative: move the
 * phase back, by holding), consumed by the read. False when none. */
bool radiant_light_sync_take(struct radiant_light_sync *s, int32_t *counts);

/* The drift correction issued since the last read, in counts (a count or
 * two at a time): added to the phase, never replacing a correction (pass it
 * to radiant_light_master_group_drift()). False when none. */
bool radiant_light_sync_take_drift(struct radiant_light_sync *s, int32_t *counts);

/* What this light's 0xF9 carries now (pos aside). False: send none (off,
 * tripped, busy, or a follower that has not heard its main yet). */
bool radiant_light_sync_advert(const struct radiant_light_sync *s, uint16_t *domain,
			       uint8_t *age_byte);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_LIGHT_SYNC_H_ */
