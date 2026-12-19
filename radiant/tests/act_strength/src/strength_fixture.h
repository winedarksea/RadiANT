/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant/tests/act_strength's shared setup: a strength component from a
 * packed configuration (tools/ec_strength_parity.py config_blob()), and a rig
 * of one component with its BLE binding and bonded links.
 */
#ifndef STRENGTH_FIXTURE_H_
#define STRENGTH_FIXTURE_H_

#include <radiant/radiant_act_strength.h>
#include <radiant/radiant_ble_ecomp.h>

/* The core's configuration and the kind's state from a packed blob. */
void strength_fixture_config(const uint8_t *blob, struct radiant_act_config *cfg,
			     struct radiant_strength *s);

/* The common base of the reference devices: parameters, history, sets
 * without a controller, stored history (ec_reference.py _STRENGTH_BASE). */
#define STRENGTH_BASE (RADIANT_ACT_FB_PARAMETERS | RADIANT_ACT_FB_HISTORY | \
		       RADIANT_STRENGTH_FB_AUTO_SETS | RADIANT_STRENGTH_FB_HISTORY)

struct rig {
	struct radiant_act_core core;
	struct radiant_ble_ecomp e;
	struct radiant_strength st;
	struct radiant_ble_ecomp_kind kind;
	int64_t now;
	uint32_t rnd;
};

/* A component (8 sets, 64 attempts stored unless `sc` says otherwise) at
 * t = 1000 ms, its first session's messages drained. */
void rig_init(struct rig *r, uint32_t features,
	      const struct radiant_strength_config *sc);
/* Connect link `link` and bond it in an app window: the slot. */
int rig_bond(struct rig *r, uint8_t link);
/* Connect an unbonded, encrypted link. */
void rig_plain(struct rig *r, uint8_t link);
void rig_advance(struct rig *r, int64_t ms);
uint8_t rig_write(struct rig *r, uint8_t link, uint8_t chr,
		  const uint8_t *v, size_t n);
/* The next queued BLE message, false when none. */
bool rig_pop(struct rig *r, struct radiant_ble_ecomp_msg *m);
void rig_drain(struct rig *r);
/* Pop until a message of `chr` (true) or none left (false). */
bool rig_pop_chr(struct rig *r, uint8_t chr, struct radiant_ble_ecomp_msg *m);
/* A Control Point write and its response's result code (0x80 opcode
 * result ...), the response bytes in `resp` when not NULL. */
uint8_t rig_command(struct rig *r, uint8_t link, const uint8_t *body,
		    size_t n, uint8_t *resp, size_t *resp_len);
/* An attempt with this MCV (blank otherwise). */
int32_t rig_attempt(struct rig *r, uint16_t mcv, bool counted);

#endif /* STRENGTH_FIXTURE_H_ */
