/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The fixture of radiant/tests/ble_ecomp: the test kind (../act's
 * test_kind.c) on radiant_act_core, wrapped by radiant_ble_ecomp_core.c,
 * and helpers that play the Bluetooth host: links, bonds, writes, and the
 * queue drained into an array.
 */
#ifndef ECOMP_FIXTURE_H_
#define ECOMP_FIXTURE_H_

#include <radiant/radiant_ble_ecomp.h>

#include "test_kind.h"

#define FX_MSGS 256

struct fx {
	struct radiant_act_core core;
	struct radiant_ble_ecomp e;
	struct test_kind kind;
	struct radiant_act_config cfg;
	int64_t now;
	uint32_t rng;
	int wakes;
	/* drained */
	struct radiant_ble_ecomp_msg out[FX_MSGS];
	int n;
	/* bonds the glue asked to delete */
	uint8_t unpaired[8][6];
	int nunpaired;
	/* nvm writes seen by the application's hook */
	int nvm_slot_writes;
};

extern struct fx fx;

/* A component of the test kind; `tweak` may change the configuration. */
void fx_init(void (*tweak)(struct radiant_act_config *cfg));
void fx_advance(int64_t ms);
/* Drain the queue (and the RACP transfer) into fx.out / fx.n; the bonds
 * to delete into fx.unpaired. Returns the count drained. */
int fx_drain(void);
/* Drop everything drained or still queued. */
void fx_clear(void);

/* A link from `addr` (last byte `id`), encrypted at `level` with LESC keys
 * when level >= 2, subscribed to everything. */
void fx_link(uint8_t link, uint8_t id, bool bonded, uint8_t level);
/* Open a window, connect, bond: the slot index (or a negative reason). */
int fx_pair(uint8_t link, uint8_t id, uint8_t window);
void fx_addr(uint8_t id, uint8_t out[6]);

uint8_t fx_write(uint8_t link, uint8_t chr, const uint8_t *v, size_t n);
/* The first drained message to `link` on `chr` from index `from`, or -1. */
int fx_find(uint8_t link, uint8_t chr, int from);
/* Request Control for the slot on `link`: the CP result. */
uint8_t fx_request_control(uint8_t link);

#endif /* ECOMP_FIXTURE_H_ */
