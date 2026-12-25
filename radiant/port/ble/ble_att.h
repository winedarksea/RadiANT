/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_att.h - a small attribute server (Bluetooth Core, Vol 3, Parts F and G)
 * for one client and packets of 23 bytes. The product's services are a table;
 * a handle is a place in it, from 1. Everything runs in the main loop.
 */

#ifndef BLE_ATT_H_
#define BLE_ATT_H_

#include <stdbool.h>
#include <stdint.h>

#define BLE_ATT_MTU 23u
#define BLE_ATT_VALUE_MAX 22u  /* of a value read */
#define BLE_ATT_NOTIFY_MAX 20u /* of a value sent */

#define BLE_ATT_READ 0x02u
#define BLE_ATT_WRITE 0x08u
#define BLE_ATT_NOTIFY 0x10u
#define BLE_ATT_INDICATE 0x20u

struct ble_att_attr {
	uint16_t type;
	uint16_t uuid; /* a declaration's: of the service, of the characteristic */
	uint8_t props; /* a characteristic's, in each of its attributes */
};

/* A table is made of these. BLE_ATT_CLIENT_CONFIG follows a characteristic
 * that notifies or indicates. */
#define BLE_ATT_SERVICE(u) {0x2800u, (u), 0u}
#define BLE_ATT_CHAR(u, p) {0x2803u, (u), (p)}, {(u), 0u, (p)}
#define BLE_ATT_CLIENT_CONFIG(p) {0x2902u, 0u, (p)}

#ifndef BLE_ATT_CONFIGS_MAX
#define BLE_ATT_CONFIGS_MAX 4u
#endif

/* The product's side. A value is known by its characteristic's UUID. */
struct ble_att_server {
	const struct ble_att_attr *table;
	uint8_t count;
	/* The value into out, which has room for BLE_ATT_VALUE_MAX. Its length. */
	uint8_t (*read)(uint16_t uuid, uint8_t *out);
	/* 0, or the ATT error to answer. */
	uint8_t (*write)(uint16_t uuid, const uint8_t *v, uint8_t len);
	/* What to send now, if anything: the value into out (room for
	 * BLE_ATT_NOTIFY_MAX) and its characteristic. The client must have asked
	 * for it (ble_att_wants()). Indications go before notifications, and only
	 * when the last one was confirmed. Called often: be quick. */
	uint8_t (*indication)(uint16_t *uuid, uint8_t *out);
	uint8_t (*notification)(uint16_t *uuid, uint8_t *out);
	void (*closed)(void);
};

/* False: more client configurations than BLE_ATT_CONFIGS_MAX. */
bool ble_att_init(const struct ble_att_server *s);
/* The client asked for this characteristic's values: BLE_ATT_NOTIFY or _INDICATE. */
bool ble_att_wants(uint16_t uuid, uint8_t how);
/* An indication waits for the client's confirmation. */
bool ble_att_indicating(void);

/* For ble_conn.c. in is a packet of 1 to 23 bytes, out has room for 23. They
 * return out's length, 0 for nothing. */
uint8_t ble_att_request(const uint8_t *in, uint8_t len, uint8_t *out);
uint8_t ble_att_outgoing(uint8_t *out);
void ble_att_closed(void);

#endif /* BLE_ATT_H_ */
