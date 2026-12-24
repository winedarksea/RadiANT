/* SPDX-License-Identifier: Apache-2.0 */
/*
 * eq_kind.h - the contract between apps/equipment and one component kind.
 *
 * Provenance: this project's own specification (docs/radiant-actuator.md);
 * no ANT+ document was read for it.
 *
 * The app is one firmware for every kind of the Equipment Component Service.
 * A kind is added by adding files, never by editing the app:
 *
 *   src/Kconfig.kind_<x>  extends `choice EQUIPMENT_KIND` with
 *                         EQUIPMENT_KIND_<X> (the Kconfig sources every
 *                         src/Kconfig.kind_* it finds);
 *   src/kind_<x>.c        compiled always (CMake globs src/kind_*.c), its
 *                         body inside `#if defined(CONFIG_EQUIPMENT_KIND_<X>)`,
 *                         defines `const struct eq_kind eq_kind`;
 *   <x>_<device>.conf     the overlay that picks it, at the app root.
 *
 * The Kconfig choice lets exactly one kind be selected, and the linker
 * enforces it a second time: two kinds compiled in are a duplicate
 * definition of eq_kind, none an undefined reference.
 *
 * The kind's protocol behaviour is a struct radiant_act_kind_ops, normally
 * in the radiant module (radiant/src/profiles/radiant_act_<kind>.c, under
 * its own Kconfig); kind_<x>.c is the board half: it points at those ops,
 * adjusts the configuration, and drives the hardware.
 *
 * Kernel-free: this header is included by the native_sim tests too.
 */
#ifndef EQ_KIND_H_
#define EQ_KIND_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_act_core.h>

#ifdef __cplusplus
extern "C" {
#endif

struct radiant_ble_ecomp_kind;
struct radiant_ant_msg;

struct eq_kind {
	/* For the shell and the log: "stub", "fan", "dropper", ... */
	const char *name;
	/* RADIANT_ACT_KIND_*, or a manufacturer kind 240-252. */
	uint8_t kind;
	/* The channel's device type; 0 takes radiant_act_device_type(kind). */
	uint8_t device_type;
	const struct radiant_act_kind_ops *ops;
	/* The ops' kind_state (radiant_act_core.kind_state). */
	void *state;
	/* After radiant_act_config_defaults(cfg, kind) and before the app sets
	 * the device number and the radios: the kind's lock, motion opcodes,
	 * features, modes, observer period and so on. May be NULL. */
	void (*configure)(struct radiant_act_config *cfg);
	/* Once, after the core is up and its stored records are restored, and
	 * before the channel opens: hardware, the kind's own state. 0 or a
	 * negative errno (the app then stays off the air). May be NULL. */
	int (*init)(struct radiant_act_core *c);
	/* The kind's BLE half (its Data characteristic, its RACP streams),
	 * given to the GATT service (CONFIG_EQUIPMENT_BLE). May be NULL. */
	const struct radiant_ble_ecomp_kind *ble;
	/* The kind's own ANT channels (CONFIG_EQUIPMENT_ANT), for a kind that
	 * listens to a sensor directly (future-components 2.13). `ant_opened`:
	 * once, after the component's channel 0 is open (radiant_ant_init()
	 * done). `ant_message`: every event radiant delivers, first, on
	 * radiant's event thread (copy and return); true when it was the
	 * kind's (the app then ignores it). Either may be NULL. */
	void (*ant_opened)(void);
	bool (*ant_message)(const struct radiant_ant_msg *msg);
	/* The button held for 3 s (CONFIG_EQUIPMENT_BUTTON, eq_button.c), on the
	 * system work queue: `start` the kind's pairing action, or, as the hold
	 * goes on towards the reset, stop what that started. 0, -EALREADY
	 * when one was under way (it is not stopped); `false` stops only what the
	 * last `true` began. Or another negative errno
	 * (shown as *failed*). NULL: a window for a remote. */
	int (*button)(bool start);
	/* That action still runs, for the light. NULL: only the core's windows. */
	bool (*pairing)(void);
	/* A reset of the pairings (eq_reset.c), on the system work queue and
	 * without the core's lock: every slot is gone already. Drop the records of
	 * partners the kind keeps itself, in RAM and stored. 0, or the error of a
	 * store: the reset then goes on at the next start. NULL: none. */
	int (*forget)(void);
};

/* Defined by exactly one src/kind_<x>.c. */
extern const struct eq_kind eq_kind;

/* The battery source (CONFIG_EQUIPMENT_BATTERY): the level in percent,
 * 0-100; -ENOTSUP when there is no battery source (the app's weak default:
 * the core never hears a level); any other negative errno when the level
 * cannot be read now (the sensor failed). A lost reading keeps the
 * component working and reports a LOW battery, page 82 status *low* with
 * page 53's notice (battery, no signal) as the reason; the core's
 * low-battery rule does not fire on it (owner ruling 2026-12-19, eq_glue.h
 * eq_glue_battery). A kind_<x>.c or a board file that measures one defines
 * its own. The app calls it from its thread at start and every
 * CONFIG_EQUIPMENT_BATTERY_MS, outside the core's lock (it may sleep on an
 * ADC). */
int eq_battery_percent(void);

#ifdef __cplusplus
}
#endif

#endif /* EQ_KIND_H_ */
