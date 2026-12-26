/* SPDX-License-Identifier: Apache-2.0 */
/*
 * trainer_ble.c - trainer_ble.h of apps/smart_trainer over port/ble: the FTMS
 * Indoor Bike beside FE-C. The machine is the same as in that application's own
 * trainer_ble.c; here the services and the advertising are spelled out too.
 */

#include <stddef.h>
#include <string.h>

#include <radiant/radiant_ble_ftms.h>
#include <radiant/radiant_port.h>

#include "ble_ftms.h"
#include "ble_link.h"
#include "trainer_ble.h"
#include "trainer_ble_svc.h"
#include "trainer_cmd.h"
#include "trainer_node.h"

/* The device number goes behind the name, so that two trainers differ. */
#define NAME "RadiANT Trainer "
#define NAME_LEN (sizeof(NAME) - 1u)
#define NOTIFY_MS 1000u
/* What we ask of the client, in 1.25 ms: 30 to 50 ms, room for RadiANT. */
#define INTERVAL_MIN 24u
#define INTERVAL_MAX 40u
#define SUPERVISION 400u /* 4 s */
#define APPEARANCE 0x0480u /* cycling, generic */

static char name[NAME_LEN + 6u]; /* with the number, up to five digits */
static uint32_t notified_ms;

static const struct ble_att_attr table[] = {
	BLE_ATT_SERVICE(0x1800u), /* Generic Access */
	BLE_ATT_CHAR(0x2A00u, BLE_ATT_READ),
	BLE_ATT_CHAR(0x2A01u, BLE_ATT_READ),
	BLE_ATT_CHAR(0x2A04u, BLE_ATT_READ),
	BLE_ATT_SERVICE(0x1801u), /* Generic Attribute: this table never changes */
	BLE_ATT_SERVICE(0x180Au), /* Device Information */
	BLE_ATT_CHAR(0x2A29u, BLE_ATT_READ),
	BLE_ATT_CHAR(0x2A24u, BLE_ATT_READ),
	BLE_ATT_CHAR(0x2A25u, BLE_ATT_READ),
	BLE_ATT_CHAR(0x2A26u, BLE_ATT_READ),
	BLE_FTMS_ATTRIBUTES,
};

static uint8_t text(const char *s, uint8_t *out)
{
	uint8_t n = (uint8_t)strlen(s);

	memcpy(out, s, n);
	return n;
}

static uint8_t bytes16(const uint16_t *v, uint8_t count, uint8_t *out)
{
	for (uint8_t i = 0u; i < count; i++) {
		out[2u * i] = (uint8_t)v[i];
		out[2u * i + 1u] = (uint8_t)(v[i] >> 8);
	}
	return 2u * count;
}

static uint8_t read(uint16_t uuid, uint8_t *out)
{
	static const uint16_t appearance[] = {APPEARANCE};
	static const uint16_t preferred[] = {INTERVAL_MIN, INTERVAL_MAX, 0u, SUPERVISION};

	switch (uuid) {
	case 0x2A00u:
		return text(name, out);
	case 0x2A01u:
		return bytes16(appearance, 1u, out);
	case 0x2A04u:
		return bytes16(preferred, 4u, out);
	case 0x2A29u:
		return text("RadiANT development", out);
	case 0x2A24u:
		return text("Trainer", out);
	case 0x2A25u:
		return text(&name[NAME_LEN], out);
	case 0x2A26u:
		return text("1", out);
	default:
		return ble_ftms_read(uuid, out);
	}
}

static const struct ble_att_server server = {
	.table = table,
	.count = sizeof(table) / sizeof(table[0]),
	.read = read,
	.write = ble_ftms_write,
	.indication = ble_ftms_indication,
	.notification = ble_ftms_notification,
	.closed = ble_ftms_closed,
};

/* ── The machine ──────────────────────────────────────────────────────── */

static enum radiant_ble_ftms_run ftms_run(enum trainer_run run)
{
	switch (run) {
	case TRAINER_RUN_RUNNING:
		return RADIANT_BLE_FTMS_RUN_RUNNING;
	case TRAINER_RUN_PAUSED:
		return RADIANT_BLE_FTMS_RUN_PAUSED;
	case TRAINER_RUN_STOPPED:
		return RADIANT_BLE_FTMS_RUN_STOPPED;
	default:
		return RADIANT_BLE_FTMS_RUN_IDLE;
	}
}

static void session(struct radiant_ble_ftms_session *out, void *ctx)
{
	(void)ctx;
	out->run = ftms_run(trainer_node_equip()->run);
	out->epoch = trainer_node_epoch();
}

static uint32_t epoch(void *ctx)
{
	(void)ctx;
	return trainer_node_epoch();
}

static int encode(uint8_t *buf, size_t cap, void *ctx)
{
	(void)ctx;
	return trainer_equip_ibd_encode(trainer_node_equip(), buf, cap);
}

static void reset_done(void *ctx)
{
	(void)ctx;
	trainer_node_ftms_reset_done();
}

#ifdef BLE_SECURITY
/* 112 bytes of SRAM saved: in flash, with what trainer_cmd_ftms_caps() says
 * written out. trainer_ble_start() refuses if the two differ. */
#ifndef TRAINER_MIN_POWER_W /* as in trainer_main.c */
#define TRAINER_MIN_POWER_W 0u
#endif
#ifndef TRAINER_MAX_POWER_W
#define TRAINER_MAX_POWER_W 2000u
#endif
#define MACHINE static const struct radiant_ble_ftms_machine
#else
#define MACHINE static struct radiant_ble_ftms_machine
#endif

MACHINE machine = {
#ifdef BLE_SECURITY
	.caps = {
		.features = RADIANT_BLE_FTMS_FMF_CADENCE | RADIANT_BLE_FTMS_FMF_TOTAL_DISTANCE |
			    RADIANT_BLE_FTMS_FMF_RESISTANCE_LEVEL | RADIANT_BLE_FTMS_FMF_POWER |
			    RADIANT_BLE_FTMS_FMF_ELAPSED_TIME,
		.targets = RADIANT_BLE_FTMS_TSF_POWER | RADIANT_BLE_FTMS_TSF_RESISTANCE |
			   RADIANT_BLE_FTMS_TSF_BIKE_SIM | RADIANT_BLE_FTMS_TSF_WHEEL_CIRC,
		.resistance = {.max = TRAINER_RESISTANCE_LEVEL_MAX_DECI, .step = 1u, .valid = true},
		.power = {.min = TRAINER_MIN_POWER_W, .max = TRAINER_MAX_POWER_W, .step = 1u,
			  .valid = true},
		.passive = true,
	},
#endif
	.machine_type = RADIANT_BLE_FTMS_TYPE_INDOOR_BIKE,
	.ops = {
		.set_target = trainer_cmd_ftms_set_target,
		.workout = trainer_cmd_ftms_workout,
		.reset = trainer_cmd_ftms_reset,
	},
	.encode_data = encode,
	.session = session,
	.epoch = epoch,
	.reset_done = reset_done,
};

void trainer_ble_session_changed(enum trainer_run prev, enum trainer_run next)
{
	radiant_ble_ftms_session_changed(ftms_run(prev), ftms_run(next));
}

void trainer_ble_notify_status(const uint8_t *msg, size_t len)
{
	radiant_ble_ftms_notify_status(msg, len);
}

void trainer_ble_tick(void)
{
	uint32_t now = radiant_port_uptime_ms();

	if (now - notified_ms >= NOTIFY_MS) {
		notified_ms = now;
		radiant_ble_ftms_notify_data();
	}
	ble_ftms_poll(now);
	ble_link_poll();
}

#ifdef BLE_SECURITY
static bool same_range(const struct radiant_ble_ftms_range *a,
		       const struct radiant_ble_ftms_range *b)
{
	return a->min == b->min && a->max == b->max && a->step == b->step && a->valid == b->valid;
}

static bool same_caps(const struct radiant_ble_ftms_caps *a, const struct radiant_ble_ftms_caps *b)
{
	return a->features == b->features && a->targets == b->targets && a->passive == b->passive &&
	       same_range(&a->speed, &b->speed) && same_range(&a->incline, &b->incline) &&
	       same_range(&a->resistance, &b->resistance) && same_range(&a->power, &b->power);
}

/* The advertisement is made anew each time (ble_link.h). */
static const uint8_t svc[RADIANT_BLE_FTMS_SVC_DATA_LEN] = TRAINER_FTMS_SVC_DATA_INIT;

uint8_t ble_link_adv(uint8_t *out)
{
	static const uint8_t head[] = {2, 0x01, 0x06, 3, 0x03, 0x26, 0x18, 1 + sizeof(svc), 0x16};

	_Static_assert(sizeof(head) + sizeof(svc) <= BLE_LINK_AD_MAX, "too long");
	memcpy(out, head, sizeof(head));
	memcpy(&out[sizeof(head)], svc, sizeof(svc));
	return sizeof(head) + sizeof(svc);
}

uint8_t ble_link_scan(uint8_t *out)
{
	_Static_assert(2u + sizeof(name) - 1u <= BLE_LINK_AD_MAX, "too long");
	out[0] = 1u + text(name, &out[2]);
	out[1] = 0x09; /* complete local name */
	return 1u + out[0];
}
#endif

int trainer_ble_start(uint16_t devnum, uint32_t serial, const struct radiant_ble_ftms_caps *caps)
{
	/* A random static address (the top two bits), one for each number. */
	const uint8_t addr[6] = {(uint8_t)devnum, (uint8_t)(devnum >> 8), 0x52, 0x44, 0x41, 0xD2};
#ifndef BLE_SECURITY
	static const uint8_t svc[RADIANT_BLE_FTMS_SVC_DATA_LEN] = TRAINER_FTMS_SVC_DATA_INIT;
	uint8_t adv[3 + 4 + 2 + sizeof(svc)] = {2, 0x01, 0x06, 3, 0x03, 0x26, 0x18,
						1 + sizeof(svc), 0x16};
	uint8_t scan[2 + sizeof(name)];
#endif
	char *p = name;
	int rc;

	(void)serial; /* the device number is */
	memcpy(p, NAME, NAME_LEN);
	p += NAME_LEN;
	for (uint16_t d = 10000u; d != 0u; d /= 10u) {
		if (devnum >= d || d == 1u) {
			*p++ = (char)('0' + devnum / d % 10u);
		}
	}
	*p = '\0';
#ifdef BLE_SECURITY
	if (!same_caps(caps, &machine.caps)) {
		return -1;
	}
#else
	memcpy(&adv[9], svc, sizeof(svc));
	scan[0] = 1u + text(name, &scan[2]);
	scan[1] = 0x09; /* complete local name */

	machine.caps = *caps;
#endif
	rc = radiant_ble_ftms_register(&machine);
	if (rc != 0) {
		return rc;
	}
	if (!ble_att_init(&server)) {
		return -1;
	}
#ifdef BLE_SECURITY
	ble_link_init(addr);
#else
	ble_link_init(addr, adv, sizeof(adv), scan, 1u + scan[0]);
#endif
	return 0;
}
