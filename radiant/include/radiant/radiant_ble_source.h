/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_source.h - a BLE fitness sensor onto the sample bus, looking
 * exactly like its ANT+ equivalent (CONFIG_RADIANT_BLE_SOURCE).
 *
 * The entry point a central calls: ours (radiant_ble_central.h, an optional
 * reference) or the product's own. It needs no Bluetooth host: the caller
 * hands it the peer's identity address and each notification's bytes, so it
 * works with any central and runs on native_sim.
 *
 *   attach(identity, kind)          once per connected peer and kind
 *   on_notify(src, uuid16, data)    every measurement notification
 *   detach(src)                     on disconnect (state is kept)
 *
 * SAME SAMPLES AS ANT. Each notification is decoded (radiant_ble_decode.h)
 * and turned into the ANT+ page an equivalent ANT+ sensor would have sent,
 * and that page goes through the ANT+ profile adapter itself. So a BLE heart
 * rate posts the field_id, field_type, exp, flags and value series that
 * radiant_hr_adapter.c posts for an ANT+ strap, and every sink (rules,
 * liveness, MQTT, Matter, zbus) treats the two alike. The mapping:
 *
 *   kind   characteristic         ANT+ devtype and adapter
 *   HR     0x2A37 HR Measurement  0x78, radiant_hr_adapter (bytes 4..7)
 *   POWER  0x2A63 CP Measurement  0x0B, radiant_power_adapter (page 0x10)
 *   CSC    0x2A5B CSC Measurement 0x79, radiant_bsc_adapter (0x79 combined,
 *                                 or page 0 of 0x7B/0x7A for one half)
 *
 * What the BLE record has that the ANT+ page cannot carry is dropped (CPS
 * wheel data, torque, extremes, energy; HRS energy expended), and what the
 * page needs that the record lacks is built the way the sensor would have:
 *
 *   HR     beat count and beat event time: each RR interval is one beat and
 *          advances the event time by its own length (1/1024 s on both
 *          sides). A strap that has never sent an RR interval gets beats
 *          synthesised from the heart rate over the time between
 *          notifications, so its beat count advances as an ANT+ strap's
 *          does (the rules' "worn" test reads that count). Heart rate above
 *          255 is sent as 255, the ANT+ byte's ceiling.
 *   POWER  the update event count advances once per notification, the
 *          accumulated power by the instantaneous power, and negative power
 *          is sent as 0. Crank revolution data, when present, goes through
 *          radiant_profile_bsc_calc_update() (this peer's own calculator)
 *          into the page's cadence byte; without it the byte is 0xFF
 *          (invalid), as on an ANT+ meter with no cadence.
 *   CSC    the u32 wheel revolution count is sent as its low 16 bits, as an
 *          ANT+ sensor's u16 counter; both event times are 1/1024 s.
 *
 * The RSC Measurement (an ANT+ SDM's counterpart) is not mapped: no SDM
 * adapter exists to match yet, and inventing its field ids here would bind a
 * future ANT adapter to them. on_notify() refuses it with -ENOTSUP.
 *
 * PER-PEER STATE. Each source holds its own adapter (accumulators, first-call
 * baseline, the BSC calculators) and its synthesised counters. detach() keeps
 * them: the next attach() of the same identity and kind gets the same source
 * back, so accumulators stay monotone across a reconnect, as rx_tap keeps an
 * ANT adapter across a dropout. A detached source is only reused for another
 * peer when every slot is taken; that peer's binding is then released (and
 * announced as an unbind), since nothing else would ever release it.
 *
 * BINDING. attach() binds the peer in the binding table as a BLE row
 * (RADIANT_BINDING_TRANSPORT_BLE, RAM only): devtype the ANT+ equivalent;
 * devnum and trans_type hashed from the identity address, for display;
 * period 32768 (1 s notifications) so liveness works; and a uuid derived
 * from the identity address and the devtype, put back through
 * radiant_binding_restore_on(), so MQTT and Matter identity survive a reboot
 * with no store. Nothing is written to flash.
 *
 * THREADING. attach(), detach() and forget() announce binding changes to the
 * sinks (radiant_bridge_binding_changed()), so they run in thread context.
 * on_notify() posts through radiant_bridge_post() and may run anywhere a
 * notification callback runs. One spinlock covers the slot table.
 */

#ifndef RADIANT_BLE_SOURCE_H_
#define RADIANT_BLE_SOURCE_H_

#include <stddef.h>
#include <stdint.h>

#include <zephyr/bluetooth/addr.h>

#ifdef __cplusplus
extern "C" {
#endif

enum radiant_ble_source_kind {
	RADIANT_BLE_SOURCE_HR = 0,    /* 0x2A37 -> ANT+ 0x78 */
	RADIANT_BLE_SOURCE_POWER = 1, /* 0x2A63 -> ANT+ 0x0B */
	RADIANT_BLE_SOURCE_CSC = 2,   /* 0x2A5B -> ANT+ 0x79 */
	RADIANT_BLE_SOURCE_KIND_COUNT
};

/* A BLE row's channel period, 32768 Hz counts: 1 s notifications. */
#define RADIANT_BLE_SOURCE_PERIOD 32768u

struct radiant_ble_source;

/*
 * The source for (identity, kind): the one this peer already has, else a
 * free slot, else the oldest detached one. Binds it and announces the
 * binding. NULL when `identity` is NULL, `kind` is unknown, every slot is
 * attached, or the binding table refuses (full, or the derived uuid clashes).
 *
 * attach(), forget() and forget_identity() take a mutex: thread context
 * only, and safe to call concurrently. A binding_changed() sink must not call
 * them back.
 */
struct radiant_ble_source *radiant_ble_source_attach(const bt_addr_le_t *identity,
						     enum radiant_ble_source_kind kind);

/*
 * One notification. `char_uuid16` must be the kind's measurement
 * characteristic. `t_us` is when it arrived, on a monotone microsecond
 * clock (k_uptime, say): the power adapter integrates energy over it.
 *
 * Returns the number of samples posted (0 is normal on a first message), or
 * -EINVAL (NULL source or data, a detached source, a characteristic that is
 * not this kind's), -ENOTSUP (a characteristic with no ANT+ mapping), or the
 * decoder's error for a malformed record.
 */
int radiant_ble_source_on_notify(struct radiant_ble_source *src,
				 uint16_t char_uuid16, const uint8_t *data,
				 size_t len, uint64_t t_us);

/* The peer disconnected. The binding and the per-peer state are kept until
 * the slot is reused for another peer. Drop the handle after this call (see
 * radiant_ble_source_forget_identity()). */
void radiant_ble_source_detach(struct radiant_ble_source *src);

/* The peer is gone for good (its bond was deleted): unbind, announce the
 * unbind (NULL binding) and free the slot. */
void radiant_ble_source_forget(struct radiant_ble_source *src);

/*
 * The same for every source of one identity address, found by address rather
 * than by handle. A handle is a slot, and a DETACHED slot can be handed to
 * another peer (attach() reuses the oldest detached one when the pool is
 * full), so a caller that kept a handle across a disconnect would forget
 * the new owner. Keep handles only while the peer is attached; afterwards
 * use this. Does nothing for an identity with no slot.
 */
void radiant_ble_source_forget_identity(const bt_addr_le_t *identity);

/* The binding table index (struct radiant_sample::source), or
 * RADIANT_BINDING_NONE for NULL. */
uint32_t radiant_ble_source_binding(const struct radiant_ble_source *src);

/* The ANT+ device type a kind binds as; 0 for an unknown kind. */
uint8_t radiant_ble_source_devtype(enum radiant_ble_source_kind kind);

/* The measurement characteristic a kind decodes; 0 for an unknown kind. */
uint16_t radiant_ble_source_char_uuid16(enum radiant_ble_source_kind kind);

/*
 * The BLE row's key and uuid for an identity address. Pure and stable: the
 * same address gives the same values on every boot. devnum is never 0 (ANT's
 * wildcard) and uuid never 0. Different kinds of one peer share devnum and
 * trans_type (one device, several profiles, as an ANT+ multi-profile sensor
 * shares its device number) and get different uuids.
 */
void radiant_ble_source_identity(const bt_addr_le_t *identity, uint8_t devtype,
				 uint16_t *devnum, uint8_t *trans_type,
				 uint64_t *uuid);

/* Test/reset hook: frees every slot without unbinding. Not for production. */
void radiant_ble_source_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_BLE_SOURCE_H_ */
