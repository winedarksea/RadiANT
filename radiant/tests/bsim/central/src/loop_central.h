/* SPDX-License-Identifier: Apache-2.0 */
/*
 * loop_central.h - the central side of the radiant BabbleSim GATT loop
 * tests, kept behind one small interface: connect (scan, or the controller's
 * filter-accept-list auto-connect for a bonded peer), raise security,
 * discover a service, subscribe, write, read, and wait for a notification or
 * indication.
 *
 * It uses stock Zephyr host calls only (bt_le_scan_start, bt_conn_le_create,
 * bt_conn_le_create_auto, bt_gatt_discover, bt_gatt_subscribe with
 * BT_GATT_AUTO_DISCOVER_CCC, bt_gatt_write, bt_gatt_read). When
 * radiant_ble_central (BLE plan Phase 6) lands, this file is the one to
 * re-implement on top of it; central_tests.c only sees this header.
 *
 * One connection at a time; every call blocks until its procedure completes
 * or LOOP_CENTRAL_TIMEOUT passes (a timeout fails the test). Call from the
 * test's main thread only.
 */

#ifndef RADIANT_BSIM_LOOP_CENTRAL_H_
#define RADIANT_BSIM_LOOP_CENTRAL_H_

#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/bluetooth/addr.h>
#include <zephyr/bluetooth/conn.h>

#define LOOP_CENTRAL_TIMEOUT K_SECONDS(10)

/* The longest notification or indication kept. */
#define LOOP_VALUE_MAX 40u

/* Characteristics recorded per discovered service. */
#define LOOP_CHRC_MAX 12u

struct loop_chrc {
	uint16_t uuid16;
	uint16_t value_handle;
	uint8_t properties;
};

struct loop_svc {
	uint16_t uuid16;
	uint16_t start;
	uint16_t end;
	struct loop_chrc chrc[LOOP_CHRC_MAX];
	uint8_t n_chrc;
};

struct loop_value {
	uint16_t handle;
	uint16_t len;
	uint8_t data[LOOP_VALUE_MAX];
};

/* bt_enable(). */
void loop_central_init(void);

/* Scan for the first connectable advertiser and connect to it. Returns the
 * peer's address (for a later loop_central_connect_auto). */
bt_addr_le_t loop_central_connect(void);

/* Reconnect a bonded peer the stock way: add it to the filter accept list
 * and let the controller connect (bt_conn_le_create_auto); no scan loop. */
void loop_central_connect_auto(const bt_addr_le_t *peer);

/* The advertising data of the peer loop_central_connect() chose: its
 * length, copied into buf[cap]. */
size_t loop_central_adv(uint8_t *buf, size_t cap);

/* True while a link is up. */
bool loop_central_is_connected(void);

/* Wait for the peer to end the link (fails after 10 s). */
void loop_central_wait_disconnected(void);

/* Disconnect and wait for the disconnected callback. */
void loop_central_disconnect(void);

/* Raise security to `level` and wait for security_changed. Returns its
 * error (BT_SECURITY_ERR_SUCCESS when the link is now at `level`). */
enum bt_security_err loop_central_secure(bt_security_t level);

/* Wait (up to LOOP_CENTRAL_TIMEOUT) for the link to reach `level`, e.g.
 * when the peripheral asks for security itself. */
void loop_central_wait_security(bt_security_t level);

/* Discover the primary service `uuid16` and its characteristics. Fails the
 * test if it is absent. */
void loop_central_discover(uint16_t uuid16, struct loop_svc *svc);

/* The same for a 128-bit service UUID (which must outlive the call). Its
 * 128-bit characteristics are recorded by their alias, bits 0-15 of the
 * UUID's first 32-bit word (a vendor base such as RadiANT's), so
 * loop_central_chrc() finds them by alias. */
struct bt_uuid;
void loop_central_discover_uuid(const struct bt_uuid *uuid, uint16_t alias,
				struct loop_svc *svc);

/* The value handle of characteristic `uuid16` in `svc`; fails if absent. */
uint16_t loop_central_chrc(const struct loop_svc *svc, uint16_t uuid16);

/* Write `value` (BT_GATT_CCC_NOTIFY or BT_GATT_CCC_INDICATE) to the CCC of
 * the characteristic at `value_handle`, found by CCC auto-discovery inside
 * `svc`. Returns the ATT error of the CCC write (0 on success). Values
 * received afterwards are queued for loop_central_wait_value(). */
uint8_t loop_central_subscribe(const struct loop_svc *svc, uint16_t value_handle,
			       uint16_t value);

/* Write Request. Returns the ATT error (0 on success). */
uint8_t loop_central_write(uint16_t handle, const void *data, uint16_t len);

/* Read Request. Returns the length read; fails the test on an ATT error. */
size_t loop_central_read(uint16_t handle, uint8_t *buf, size_t cap);

/* The next queued notification/indication from `handle`; values from other
 * handles are dropped. Fails the test after `timeout`. */
void loop_central_wait_value(uint16_t handle, struct loop_value *out, k_timeout_t timeout);

/* The next queued value from any handle, or false after `timeout`. */
bool loop_central_try_value(struct loop_value *out, k_timeout_t timeout);

/* Drop every queued value. */
void loop_central_flush(void);

#endif /* RADIANT_BSIM_LOOP_CENTRAL_H_ */
