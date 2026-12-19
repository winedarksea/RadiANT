/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_suspension.h - the suspension element, Equipment Component
 * kind 2 (device type 0x74): a fork, a rear shock, a seatpost or stem
 * element with discrete settings, on the kind-agnostic core
 * (radiant_act_core.h).
 *
 * Provenance: this project's own specification, docs/radiant-actuator.md
 * section 25 and its common model (Parts 2 and 3); no ANT+ document was
 * read for it. The old ANT+ suspension document (D000001612) was not used:
 * Suspension V2 is not compatible with it. The reference model is
 * tools/ant_component.py class Suspension; this file follows it rule for
 * rule, and tools/ec_kind_parity.py suspension checks it against it.
 *
 * What the kind adds to the core:
 *   - settings, each a semantic id (0 open, 1 support, 2 firm, 3 lock,
 *     16-31 custom, 0xF0-0xFC manufacturer) and a firmness rank (25.1);
 *   - SET_POSITION(semantic id), STEP(n) by firmness rank (saturating, and
 *     *blocked: at limit* with no setting left that way), TOGGLE between
 *     *open* and the toggle setting (parameter 16), STOP, CANCEL; the input
 *     actions step, go to and toggle; the primary function toggles;
 *   - the change model: a change takes `change_ms` and completes with the
 *     basis *assumed* (no setting sensor);
 *   - the maker's automation (mode automatic): a change with its decision
 *     reason, refused while locked or during a rider override;
 *   - communication loss with *safe after T*: the fallback setting, or
 *     nothing when the fallback is *hold* (declaration 16 byte 4 bit 2);
 *   - the travel sensor (O, feature bit 16): page 2 and the Data travel
 *     group;
 *   - page 1 (25.2), Suspension Data (0x0120, 25.5), declarations 16, 17
 *     and 18 (one per setting), parameter 16.
 *
 * Kernel-free, no allocation: the native_sim tests compile it unchanged.
 */
#ifndef RADIANT_ACT_SUSPENSION_H_
#define RADIANT_ACT_SUSPENSION_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_act_core.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RADIANT_ACT_SUSP_DEVICE_TYPE   0x74u
#define RADIANT_ACT_SUSP_SETTINGS_MAX  16u

/* Feature bits (25.1). */
#define RADIANT_ACT_SUSP_FB_TRAVEL     (1u << 16)  /* page 2 */
#define RADIANT_ACT_SUSP_FB_RECORDS    (1u << 17)  /* page 3: not built */

/* Semantic ids (declaration 18 byte 4). */
#define RADIANT_ACT_SUSP_OPEN          0u
#define RADIANT_ACT_SUSP_SUPPORT       1u
#define RADIANT_ACT_SUSP_FIRM          2u
#define RADIANT_ACT_SUSP_LOCK          3u
#define RADIANT_ACT_SUSP_CUSTOM(n)     ((uint8_t)(15u + (n)))  /* n 1-16 */
#define RADIANT_ACT_SUSP_UNKNOWN       0xFFu

/* Element types (declaration 16 byte 2). */
#define RADIANT_ACT_SUSP_TYPE_OTHER    0u
#define RADIANT_ACT_SUSP_TYPE_FORK     1u
#define RADIANT_ACT_SUSP_TYPE_SHOCK    2u
#define RADIANT_ACT_SUSP_TYPE_SEATPOST 3u
#define RADIANT_ACT_SUSP_TYPE_STEM     4u

/* Power-loss behaviour (declaration 16 byte 4 bits 0-1). */
#define RADIANT_ACT_SUSP_PL_HOLDS      0u
#define RADIANT_ACT_SUSP_PL_OPENS      1u
#define RADIANT_ACT_SUSP_PL_FIRMS      2u
#define RADIANT_ACT_SUSP_PL_UNKNOWN    3u

/* Declarations (25.1) and the kind parameter (25.4). */
#define RADIANT_ACT_SUSP_DECL_ELEMENT  16u
#define RADIANT_ACT_SUSP_DECL_WAKE     17u
#define RADIANT_ACT_SUSP_DECL_SETTING  18u
#define RADIANT_ACT_SUSP_P_TOGGLE      16u

#define RADIANT_ACT_SUSP_TRAVEL_UNKNOWN 0xFFFFu

/* Suspension Data (BLE, 25.5). */
#define RADIANT_ACT_SUSP_DATA_ALIAS    0x0120u
#define RADIANT_ACT_SUSP_DATA_F_TRAVEL 0x0001u
#define RADIANT_ACT_SUSP_DATA_F_RECORDS 0x0002u
#define RADIANT_ACT_SUSP_DATA_LEN      8u    /* without travel */
#define RADIANT_ACT_SUSP_DATA_MAX      13u   /* with travel */

struct radiant_act_susp_setting {
	uint8_t semantic;
	uint8_t rank;           /* firmness, 0 softest */
};

/* A suspension element as built. */
struct radiant_act_susp_config {
	uint8_t element_type;   /* RADIANT_ACT_SUSP_TYPE_* */
	uint8_t nsettings;      /* 1-16 */
	struct radiant_act_susp_setting settings[RADIANT_ACT_SUSP_SETTINGS_MAX];
	uint8_t power_loss;     /* RADIANT_ACT_SUSP_PL_* */
	bool fallback_hold;     /* communication loss holds the setting */
	uint8_t fallback_setting;
	uint16_t total_travel;  /* 0.1 mm, 0xFFFF unknown */
	uint16_t change_ms;     /* one change, any distance */
	bool travel;            /* a travel sensor: bit 16, page 2 */
	/* declaration 17, the gear changer's wake-and-hold layout */
	uint8_t wake_sources;
	uint8_t awake_10s;
	uint8_t keepalive_10ms;
	uint8_t max_waiting;
	uint8_t standby_5ms;
};

/* The kind's state (radiant_act_core.kind_state). */
struct radiant_act_susp {
	struct radiant_act_susp_config cfg;
	uint8_t setting;
	bool has_target;
	uint8_t target;
	radiant_act_ms_t t0;    /* when the change in progress started */
	uint16_t travel_in_use; /* 0.1 mm, RADIANT_ACT_SUSP_TRAVEL_UNKNOWN */
};

extern const struct radiant_act_kind_ops radiant_act_susp_ops;

/* The reference fork (tools/ec_reference.py suspension-fork): open,
 * support, firm and lock by rank, fallback open, power loss holds, travel
 * unknown, 150 ms a change, no travel sensor. */
void radiant_act_susp_config_fork(struct radiant_act_susp_config *sc);
/* The reference rear shock (suspension-shock): open, support, firm. */
void radiant_act_susp_config_shock(struct radiant_act_susp_config *sc);
/* The element's state before radiant_act_core_init(): the first setting
 * of the list. -EINVAL for a list the spec refuses (no setting, more than
 * 16, an id 0-3 twice). */
int radiant_act_susp_init(struct radiant_act_susp *s,
			  const struct radiant_act_susp_config *sc);
/* The kind's part of the core's configuration, after
 * radiant_act_config_defaults(cfg, RADIANT_ACT_KIND_SUSPENSION): modes
 * (manual, automatic, transport, service), the lock, SET_POSITION, STEP
 * and TOGGLE, features, latency B on RadiANT and C on BLE. */
void radiant_act_susp_configure(const struct radiant_act_susp_config *sc,
				struct radiant_act_config *cfg);

/* True when `semantic` is one of the element's settings. */
bool radiant_act_susp_has(const struct radiant_act_susp *s, uint8_t semantic);
/* The setting TOGGLE goes to from open (parameter 16, else firm, else the
 * firmest below lock). */
uint8_t radiant_act_susp_toggle_setting(struct radiant_act_core *c);

/* The maker's automation (mode automatic, no rider override, unlocked):
 * the setting changes now, with `reason` (page 1 byte 6) and event 2.
 * False when refused, unchanged or not a setting of the element. */
bool radiant_act_susp_automatic(struct radiant_act_core *c, radiant_act_ms_t now,
				uint8_t semantic, uint8_t reason);
/* The travel sensor: travel in use, 0.1 mm (RADIANT_ACT_SUSP_TRAVEL_UNKNOWN
 * none). A measurement: SEQ does not move. */
void radiant_act_susp_travel(struct radiant_act_core *c, uint16_t travel);

/* ── Codecs ─────────────────────────────────────────────────────────────── */

struct radiant_act_susp_page1 {
	uint8_t seq;
	uint8_t mode;
	uint8_t setting;
	uint8_t requested;
	uint8_t basis;
	bool changing;
	bool fault;
	bool override;
	bool at_fallback;
	bool request_present;
	bool locked;
	uint8_t last_state;
	uint8_t last_slot;
	uint8_t decision_reason;
};

/* Page 1 bytes 0-6; byte 7 0xFF (the core's X_AUTH slot). */
void radiant_act_susp_page1_encode(const struct radiant_act_susp_page1 *p,
				   uint8_t out[8]);
int radiant_act_susp_page1_decode(const uint8_t in[8],
				  struct radiant_act_susp_page1 *p);
/* Page 1's fields now (with the core's override, fault and last state). */
void radiant_act_susp_page1_now(struct radiant_act_core *c,
				struct radiant_act_susp_page1 *p);

struct radiant_act_susp_travel {
	uint8_t pct;            /* % of total, 0xFF unknown */
	uint16_t travel;        /* 0.1 mm */
	uint16_t total;         /* 0.1 mm, 0xFFFF unknown */
};

struct radiant_act_susp_page2 {
	uint8_t seq;
	struct radiant_act_susp_travel t;
};

void radiant_act_susp_page2_encode(const struct radiant_act_susp_page2 *p,
				   uint8_t out[8]);
int radiant_act_susp_page2_decode(const uint8_t in[8],
				  struct radiant_act_susp_page2 *p);

struct radiant_act_susp_data {
	uint16_t flags;
	uint8_t mode;
	uint8_t setting;
	uint8_t requested;
	uint8_t status;          /* page 1 byte 4 */
	uint8_t last_procedure;  /* page 1 byte 5 */
	uint8_t decision_reason;
	struct radiant_act_susp_travel t;  /* flags bit 0 */
	/* flags bit 1, measurement records: not built (bit 17 off) */
};

/* The Suspension Data value: its length, or -EINVAL when `cap` is short or
 * a flag this encoder does not carry is set. */
int radiant_act_susp_data_encode(const struct radiant_act_susp_data *d,
				 uint8_t *out, size_t cap);
/* Decodes the fields it knows; a value short of a group it flags is
 * -EINVAL. Other flag bits (records, bit 1, and the reserved 2-15) are
 * ignored: the read ends after the travel group. */
int radiant_act_susp_data_decode(const uint8_t *in, size_t len,
				 struct radiant_act_susp_data *d);
/* The value now (the Data hook of radiant_ble_ecomp_kind). */
int radiant_act_susp_data(struct radiant_act_core *c, uint8_t *out, size_t cap);

/* Declarations 16 and 18 (page 57); 17 is radiant_act_p57_encode's. */
void radiant_act_susp_decl16_encode(uint8_t type, uint8_t nsettings,
				    uint8_t power_loss, bool fallback_hold,
				    uint8_t fallback_setting,
				    uint16_t total_travel, uint8_t out[8]);
int radiant_act_susp_decl16_decode(const uint8_t in[8], uint8_t *type,
				   uint8_t *nsettings, uint8_t *power_loss,
				   bool *fallback_hold, uint8_t *fallback_setting,
				   uint16_t *total_travel);
void radiant_act_susp_decl18_encode(uint8_t index, uint8_t count,
				    uint8_t semantic, uint8_t rank,
				    uint8_t out[8]);
int radiant_act_susp_decl18_decode(const uint8_t in[8], uint8_t *index,
				   uint8_t *count, uint8_t *semantic,
				   uint8_t *rank);

/* Control Point bodies a controller sends a suspension element (25.3).
 * `reason` 0xFF: none. The length written. */
size_t radiant_act_susp_set_position_body(uint8_t semantic, uint8_t reason,
					  uint8_t out[3]);
size_t radiant_act_susp_step_body(uint8_t request_sequence, int8_t steps,
				  uint8_t reason, uint8_t out[4]);
size_t radiant_act_susp_toggle_body(uint8_t request_sequence, uint8_t reason,
				    uint8_t out[3]);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_ACT_SUSPENSION_H_ */
