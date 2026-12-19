/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_brake.h - the brake kind of the Equipment Component Service
 * (kind 3, device type 0x63): docs/radiant-future-components.md section 3,
 * on the common core (radiant_act_core.h).
 *
 * Provenance: this project's own specification. The reference model is
 * tools/ant_component.py class Brake; this file follows it rule for rule,
 * and tools/ec_kind_parity.py checks it against it.
 *
 * A brake reports and never actuates (3.1). It keeps three signals apart
 * (3.3): demand (the lever), engagement (pads on the rotor) and effort (how
 * hard, %). The application signal is engagement when the brake senses it
 * and it is available, otherwise demand (the 3.3 fallback); the application
 * count, the change age and the application summaries (pages 3-5) follow
 * it. An ABS unit adds episodes and modulation cycles (page 2).
 *
 * Reporting is best effort (3.7, owner ruling): a change of the application
 * signal goes out at the next message and on the two after it
 * (RADIANT_ACT_BRAKE_REPEAT_AFTER_EDGE), page 1 carries the change age, and
 * on BLE the Data characteristic is notified at once. No latency target.
 *
 * Page 1 byte 7 is the core's (X_AUTH, or 0xFF): the kind never writes it.
 *
 * Kernel-free: the sensors are calls (radiant_act_brake_lever() and the
 * rest) that the board makes under the core's lock, with the time.
 */
#ifndef RADIANT_ACT_BRAKE_H_
#define RADIANT_ACT_BRAKE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_act_core.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Page 1 byte 1: demand (bits 4-5) and engagement (bits 6-7). */
#define RADIANT_ACT_BRAKE_RELEASED      0u
#define RADIANT_ACT_BRAKE_APPLIED       1u
#define RADIANT_ACT_BRAKE_NOT_AVAILABLE 2u   /* sensor fault or calibrating */
#define RADIANT_ACT_BRAKE_NOT_SUPPORTED 3u

/* Declaration 16 (3.10): a source byte that is not supported. */
#define RADIANT_ACT_BRAKE_SRC_NONE 0xFDu
/* Demand sources. */
#define RADIANT_ACT_BRAKE_DEMAND_OTHER    0u
#define RADIANT_ACT_BRAKE_DEMAND_SWITCH   1u
#define RADIANT_ACT_BRAKE_DEMAND_POSITION 2u
/* Engagement sources. */
#define RADIANT_ACT_BRAKE_ENGAGE_OTHER    0u
#define RADIANT_ACT_BRAKE_ENGAGE_PRESSURE 1u
#define RADIANT_ACT_BRAKE_ENGAGE_FORCE    2u
#define RADIANT_ACT_BRAKE_ENGAGE_TORQUE   3u
/* Effort sources. */
#define RADIANT_ACT_BRAKE_EFFORT_OTHER    0u
#define RADIANT_ACT_BRAKE_EFFORT_TRAVEL   1u
#define RADIANT_ACT_BRAKE_EFFORT_PRESSURE 2u
#define RADIANT_ACT_BRAKE_EFFORT_FORCE    3u
#define RADIANT_ACT_BRAKE_EFFORT_TORQUE   4u

/* Page 1 byte 5. */
#define RADIANT_ACT_BRAKE_EFFORT_NS   0xFDu  /* not supported */
#define RADIANT_ACT_BRAKE_EFFORT_NA   0xFEu  /* not available */
#define RADIANT_ACT_BRAKE_EFFORT_UNK  0xFFu

/* Page 1 byte 6 bits 0-2: ABS state. */
#define RADIANT_ACT_BRAKE_ABS_NOT_FITTED  0u
#define RADIANT_ACT_BRAKE_ABS_READY       1u
#define RADIANT_ACT_BRAKE_ABS_INTERVENING 2u
#define RADIANT_ACT_BRAKE_ABS_FAULT       3u
#define RADIANT_ACT_BRAKE_ABS_OFF         4u
#define RADIANT_ACT_BRAKE_ABS_UNAVAILABLE 5u
#define RADIANT_ACT_BRAKE_ABS_UNKNOWN     7u

/* Kind opcode, events, parameters, feature bits (3.12). */
#define RADIANT_ACT_BRAKE_OP_SET_ABS_MODE 0x10u
#define RADIANT_ACT_BRAKE_EV_SUMMARY         16u
#define RADIANT_ACT_BRAKE_EV_ABS_EPISODE     17u
#define RADIANT_ACT_BRAKE_EV_PAD_WEAR        18u
#define RADIANT_ACT_BRAKE_EV_OVER_TEMPERATURE 19u
#define RADIANT_ACT_BRAKE_P_THRESHOLD   16u
#define RADIANT_ACT_BRAKE_P_WHEEL       17u
#define RADIANT_ACT_BRAKE_P_REFRESH     18u
#define RADIANT_ACT_BRAKE_P_PAD_WEAR    19u
#define RADIANT_ACT_BRAKE_P_OVER_TEMP   20u
#define RADIANT_ACT_BRAKE_P_ABS_MODE    21u
#define RADIANT_ACT_BRAKE_FB_ABS        (1u << 16)
#define RADIANT_ACT_BRAKE_FB_SUMMARY    (1u << 17)
#define RADIANT_ACT_BRAKE_FB_DISTANCE   (1u << 18)
#define RADIANT_ACT_BRAKE_FB_RECORDS    (1u << 19)
/* ABS off by command (3.1): Set ABS Mode 0 is taken. Only with FB_ABS. */
#define RADIANT_ACT_BRAKE_FB_ABS_OFF    (1u << 20)

/* The messages after an edge that carry page 1 (3.7). */
#define RADIANT_ACT_BRAKE_REPEAT_AFTER_EDGE 3u
/* While applied, page 1 goes at least every this many messages, whatever
 * else is due (3.7, review 10): an event burst or a summary takes at most
 * the other one. */
#define RADIANT_ACT_BRAKE_P1_EVERY 2u
/* The report refresh interval (parameter 18, declaration 16 byte 5), 10 ms:
 * its default and least value, P1_EVERY messages of the 8 Hz channel
 * (2 x 125 ms), so the declared interval is one the brake meets. */
#define RADIANT_ACT_BRAKE_REFRESH_MIN_10MS 25u
/* Each summary goes out in two passes (pages 3-5 each pass). */
#define RADIANT_ACT_BRAKE_SUMMARY_PASSES 2u
/* Summaries waiting for their passes; a host build may raise it (the
 * model's list is unbounded; an overflow drops the oldest, counted). */
#ifndef RADIANT_ACT_BRAKE_SUMMARIES
#define RADIANT_ACT_BRAKE_SUMMARIES 4u
#endif

/* ── Codecs ─────────────────────────────────────────────────────────────── */

struct radiant_act_brake_p1 {
	uint8_t seq;
	uint8_t demand;
	uint8_t engagement;
	uint16_t count;
	uint8_t change_age;      /* 10 ms, saturating at 0xFC */
	uint8_t effort;
	uint8_t abs;
	bool fault;
	bool calibration_needed;
};

struct radiant_act_brake_p2 {
	uint8_t seq;
	uint8_t category;
	uint8_t abs_mode;
	uint16_t episodes;
	uint16_t cycles;
	uint8_t wheel_lift;
};

/* One application summary: pages 3, 4 and 5. */
struct radiant_act_brake_summary {
	uint16_t number;         /* the count value it started with */
	uint32_t start;          /* uint24, 10 ms of uptime */
	uint16_t duration;       /* 10 ms, saturating at 0xFFFC */
	uint8_t peak_effort;
	uint8_t episodes;
	uint16_t entry_speed;    /* 0.01 m/s, 0xFFFD not supported */
	uint16_t exit_speed;
	uint16_t distance;       /* 0.1 m */
	uint16_t work;           /* 10 J */
};

/* Declaration 16 and 17. */
struct radiant_act_brake_sources {
	uint8_t demand;
	uint8_t engagement;
	uint8_t effort;
	uint8_t refresh_10ms;
};

/* Page 1, page 2 (byte 7 of page 1 is left 0xFF: the core's). */
void radiant_act_brake_p1_encode(const struct radiant_act_brake_p1 *p,
				 uint8_t out[8]);
int radiant_act_brake_p1_decode(const uint8_t in[8],
				struct radiant_act_brake_p1 *p);
void radiant_act_brake_p2_encode(const struct radiant_act_brake_p2 *p,
				 uint8_t out[8]);
int radiant_act_brake_p2_decode(const uint8_t in[8],
				struct radiant_act_brake_p2 *p);
/* Pages 3, 4, 5 of one summary (`page` 3-5). */
void radiant_act_brake_summary_encode(const struct radiant_act_brake_summary *s,
				      uint8_t page, uint8_t out[8]);
/* Decode page 3, 4 or 5 into `s` (page 4 and 5 fill the low byte of the
 * number only). -EINVAL for another page. */
int radiant_act_brake_summary_decode(const uint8_t in[8],
				     struct radiant_act_brake_summary *s);
void radiant_act_brake_decl16_encode(const struct radiant_act_brake_sources *s,
				     uint8_t out[8]);
int radiant_act_brake_decl16_decode(const uint8_t in[8],
				    struct radiant_act_brake_sources *s);
void radiant_act_brake_decl17_encode(uint8_t quantity, uint16_t full_scale,
				     uint8_t out[8]);
int radiant_act_brake_decl17_decode(const uint8_t in[8], uint8_t *quantity,
				    uint16_t *full_scale);

/* Brake Data (0x0130, 3.12): flags, page 1's fields, then the groups the
 * flags name: bit 0 ABS detail (7 bytes), bit 1 the application summary
 * (13 bytes), bit 2 distance and work (4). Bit 3 (measurement records) is
 * not encoded here (no page 6 in this implementation). */
#define RADIANT_ACT_BRAKE_DATA_ABS      0x0001u
#define RADIANT_ACT_BRAKE_DATA_SUMMARY  0x0002u
#define RADIANT_ACT_BRAKE_DATA_DISTANCE 0x0004u
#define RADIANT_ACT_BRAKE_DATA_RECORDS  0x0008u
#define RADIANT_ACT_BRAKE_DATA_MAX      32u

struct radiant_act_brake_data {
	uint16_t flags;
	uint8_t signals;         /* page 1 byte 1 bits 4-7 */
	uint16_t count;
	uint8_t change_age;
	uint8_t effort;
	uint8_t status;          /* page 1 byte 6 */
	struct radiant_act_brake_p2 abs;        /* bit 0 (seq unused) */
	struct radiant_act_brake_summary app;   /* bits 1 and 2 */
	/* decode only: the first flag bit this decoder does not know (the
	 * parse stops there, 12.2), or -1 */
	int unknown_flag;
};

/* The value's length, or -EINVAL (a short buffer, bit 3 set, or a bit past
 * 3). */
int radiant_act_brake_data_encode(const struct radiant_act_brake_data *d,
				  uint8_t *out, size_t cap);
/* 0, or -EINVAL for a value shorter than its fixed part or a known group.
 * A flag this decoder does not know (bit 3 onwards) stops the parse, and
 * what came before it is kept. */
int radiant_act_brake_data_decode(const uint8_t *v, size_t len,
				  struct radiant_act_brake_data *d);

/* ── The kind on the core ───────────────────────────────────────────────── */

struct radiant_act_brake_app {
	bool used;
	uint8_t passes;          /* passes left (summaries) */
	uint8_t next;            /* the next page index of this pass */
	uint16_t number;
	radiant_act_ms_t start;
	radiant_act_ms_t duration;
	uint8_t peak;
	uint8_t episodes;
};

struct radiant_act_brake {
	/* what the brake is (fixed by radiant_act_brake_init) */
	bool abs_fitted;
	uint8_t demand_source;
	uint8_t engagement_source;
	uint8_t effort_source;
	uint16_t effort_full_scale;
	/* The maker's choice (3.1, actuator 12.2): Set ABS Mode 0 (Off) is
	 * taken, and feature bit 20 set, only when true; false (init's value)
	 * refuses it *rejected: not supported*. Only with abs_fitted. Set after
	 * radiant_act_brake_init and before radiant_act_brake_configure. */
	bool abs_off_by_command;
	/* the signals, page 1 byte 1's values */
	uint8_t demand;
	uint8_t engagement;
	uint8_t effort;
	uint8_t app_signal;
	uint16_t count;
	bool has_change;
	radiant_act_ms_t change_t;
	uint8_t edge_left;
	/* messages since page 1 went (saturating), for P1_EVERY; the message
	 * index pick() expects next, so one the core sent without asking the
	 * kind (a stale-session clear window, 14.1) still counts */
	uint8_t since_p1;
	bool has_next_n;
	uint32_t next_n;
	/* the application in progress, and the summaries still to send */
	struct radiant_act_brake_app application;
	struct radiant_act_brake_app summaries[RADIANT_ACT_BRAKE_SUMMARIES];
	uint8_t sum_head;
	uint8_t sum_n;
	uint32_t sum_dropped;
	/* ABS */
	uint8_t abs_state;
	uint16_t episodes;
	uint16_t cycles;
	uint8_t wheel_lift;
	bool in_episode;
	radiant_act_ms_t episode_t;
	bool calibration_needed;
	/* BLE: the Data value, notified to every subscriber (3.7: at once on a
	 * connection). NULL without BLE. Called with the core's lock held. */
	void (*notify)(void *user, const uint8_t *v, size_t len);
	void *notify_user;
	/* Calibrate (3.12): runs routine 1 (effort zero) or 2 (effort full
	 * scale) on the device's effort sensor and stores the result, 0 on
	 * success. NULL: the device cannot, and Calibrate is *rejected: not
	 * supported* (never a measured success for a routine not run). Called
	 * with the core's lock held. */
	int (*calibrate)(void *user, uint8_t routine);
	void *calibrate_user;
};

/* The kind's ops: kind_state is a struct radiant_act_brake. */
extern const struct radiant_act_kind_ops radiant_act_brake_ops;

/* A brake with these sources (RADIANT_ACT_BRAKE_SRC_NONE: not supported;
 * at least one of demand and engagement is supported, 3.10: -EINVAL
 * otherwise). `effort_full_scale` is declaration 17's value (0: the
 * default of the source's quantity). */
int radiant_act_brake_init(struct radiant_act_brake *b, bool abs_fitted,
			   uint8_t demand_source, uint8_t engagement_source,
			   uint8_t effort_source, uint16_t effort_full_scale);
/* The kind's part of the core's configuration (after
 * radiant_act_config_defaults(cfg, RADIANT_ACT_KIND_BRAKE)): features,
 * Calibrate and Reset Counters, Set ABS Mode with ABS, communication loss
 * not applicable, latency class *no command class*. */
void radiant_act_brake_configure(const struct radiant_act_brake *b,
				 struct radiant_act_config *cfg);
/* The sensors (3.3). `effort` < 0: no effort reading with this call. */
void radiant_act_brake_lever(struct radiant_act_core *c, radiant_act_ms_t now,
			     bool pressed, int effort);
void radiant_act_brake_engage(struct radiant_act_core *c, radiant_act_ms_t now,
			      bool engaged, int effort);
/* Lever and brake together: both sensors see the application. */
void radiant_act_brake_apply(struct radiant_act_core *c, radiant_act_ms_t now,
			     bool applied, int effort);
/* The engagement sensor faults (false) or recovers (true): engagement is
 * *not available* meanwhile, page 53 holds the fault (degraded, sensor,
 * disconnected), and the application signal falls back to demand. */
void radiant_act_brake_engagement_sensor(struct radiant_act_core *c,
					 radiant_act_ms_t now, bool ok,
					 bool effort_too);
/* ABS: one release-and-reapply cycle (the first starts an episode), the
 * end of control (the episode is logged), a wheel lift. */
void radiant_act_brake_abs_cycle(struct radiant_act_core *c,
				 radiant_act_ms_t now);
void radiant_act_brake_abs_end(struct radiant_act_core *c, radiant_act_ms_t now);
void radiant_act_brake_wheel_lift(struct radiant_act_core *c);
/* Page 1 byte 6 bit 4: the effort sensor needs calibration (cleared by a
 * successful Calibrate). */
void radiant_act_brake_calibration_needed(struct radiant_act_core *c,
					  bool needed);

/* 0 released, 1 applied, -1 neither demand nor engagement available. */
int radiant_act_brake_application_signal(const struct radiant_act_brake *b);
/* Page 1 as the kind builds it (byte 7 0xFF), and the Data value. */
void radiant_act_brake_page1_raw(struct radiant_act_core *c, uint8_t out[8]);
int radiant_act_brake_data(struct radiant_act_core *c, uint8_t *out,
			   size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_ACT_BRAKE_H_ */
