/* SPDX-License-Identifier: Apache-2.0 */
/* radiant_profile_lev.c - see radiant_profile_lev.h. */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_lev.h>
#include <radiant/radiant_profile_sched.h>

/* A 12-bit field: whole low byte, then the next byte's low nibble with the
 * high nibble reserved as 0xF. */
static void put12(uint8_t *b, uint16_t v)
{
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)(0xF0u | ((v >> 8) & 0x0Fu));
}

static uint16_t get12(const uint8_t *b)
{
	return (uint16_t)(b[0] | ((uint16_t)(b[1] & 0x0Fu) << 8));
}

/* ── Bit-field pack/unpack ──────────────────────────────────────────────── */

uint8_t radiant_profile_lev_pack_temperature(bool motor_alert, uint8_t motor_level,
				     bool battery_alert, uint8_t battery_level)
{
	return (uint8_t)((motor_alert ? 0x80u : 0u) |
			 ((motor_level & 0x07u) << 4) |
			 (battery_alert ? 0x08u : 0u) |
			 (battery_level & 0x07u));
}

void radiant_profile_lev_unpack_temperature(uint8_t raw, bool *motor_alert,
				    uint8_t *motor_level, bool *battery_alert,
				    uint8_t *battery_level)
{
	if (motor_alert != NULL) {
		*motor_alert = (raw & 0x80u) != 0u;
	}
	if (motor_level != NULL) {
		*motor_level = (uint8_t)((raw >> 4) & 0x07u);
	}
	if (battery_alert != NULL) {
		*battery_alert = (raw & 0x08u) != 0u;
	}
	if (battery_level != NULL) {
		*battery_level = (uint8_t)(raw & 0x07u);
	}
}

uint8_t radiant_profile_lev_pack_travel_mode(uint8_t assist, uint8_t regen)
{
	return (uint8_t)(((assist & 0x07u) << 3) | (regen & 0x07u));
}

void radiant_profile_lev_unpack_travel_mode(uint8_t raw, uint8_t *assist,
				    uint8_t *regen)
{
	if (assist != NULL) {
		*assist = (uint8_t)((raw >> 3) & 0x07u);
	}
	if (regen != NULL) {
		*regen = (uint8_t)(raw & 0x07u);
	}
}

uint8_t radiant_profile_lev_pack_gear(bool gears_exist, bool manual, uint8_t rear,
			      uint8_t front)
{
	return (uint8_t)((gears_exist ? 0x80u : 0u) | (manual ? 0x40u : 0u) |
			 ((rear & 0x0Fu) << 2) | (front & 0x03u));
}

void radiant_profile_lev_unpack_gear(uint8_t raw, bool *gears_exist, bool *manual,
			     uint8_t *rear, uint8_t *front)
{
	if (gears_exist != NULL) {
		*gears_exist = (raw & 0x80u) != 0u;
	}
	if (manual != NULL) {
		*manual = (raw & 0x40u) != 0u;
	}
	if (rear != NULL) {
		*rear = (uint8_t)((raw >> 2) & 0x0Fu);
	}
	if (front != NULL) {
		*front = (uint8_t)(raw & 0x03u);
	}
}

uint8_t radiant_profile_lev_pack_modes_supported(uint8_t assist, uint8_t regen)
{
	return radiant_profile_lev_pack_travel_mode(assist, regen);
}

void radiant_profile_lev_unpack_modes_supported(uint8_t raw, uint8_t *assist,
					uint8_t *regen)
{
	radiant_profile_lev_unpack_travel_mode(raw, assist, regen);
}

uint16_t radiant_profile_lev_pack_command(uint8_t rear, uint8_t front, uint16_t flags)
{
	return (uint16_t)(((uint16_t)(rear & 0x0Fu) << 6) |
			  ((uint16_t)(front & 0x03u) << 4) | (flags & 0x0Fu));
}

void radiant_profile_lev_unpack_command(uint16_t raw, uint8_t *rear, uint8_t *front,
				uint16_t *flags)
{
	if (rear != NULL) {
		*rear = (uint8_t)((raw >> 6) & 0x0Fu);
	}
	if (front != NULL) {
		*front = (uint8_t)((raw >> 4) & 0x03u);
	}
	if (flags != NULL) {
		*flags = (uint16_t)(raw & 0x0Fu);
	}
}

/* ── Travel-mode mapping, Table 6-1 ─────────────────────────────────────── */

/* Row n-1 holds the n recommended settings, which are also the upper bound of
 * each group - so one table serves both directions. */
static const uint8_t lev_modes[7][7] = {
	{ 7 },
	{ 3, 7 },
	{ 2, 4, 7 },
	{ 1, 3, 5, 7 },
	{ 1, 2, 3, 5, 7 },
	{ 1, 2, 3, 4, 5, 7 },
	{ 1, 2, 3, 4, 5, 6, 7 },
};

int radiant_profile_lev_mode_setting(uint8_t n_supported, uint8_t index, uint8_t *mode)
{
	if (mode == NULL || n_supported < 1u ||
	    n_supported > RADIANT_PROFILE_LEV_LEVEL_MAX || index >= n_supported) {
		return -EINVAL;
	}
	*mode = lev_modes[n_supported - 1u][index];
	return 0;
}

int radiant_profile_lev_mode_group(uint8_t n_supported, uint8_t mode, uint8_t *index)
{
	uint8_t i;

	if (index == NULL || n_supported < 1u ||
	    n_supported > RADIANT_PROFILE_LEV_LEVEL_MAX || mode < 1u ||
	    mode > RADIANT_PROFILE_LEV_LEVEL_MAX) {
		return -EINVAL;
	}
	for (i = 0u; i < n_supported; i++) {
		if (mode <= lev_modes[n_supported - 1u][i]) {
			*index = i;
			return 0;
		}
	}
	return -EINVAL;
}

/* ── Pages ──────────────────────────────────────────────────────────────── */

/* Reserved bits of the fields pages 1 and 3 share. */
static bool lev_state_ok(uint8_t travel_mode, uint8_t system)
{
	return (travel_mode & RADIANT_PROFILE_LEV_TRAVEL_MODE_RESERVED) == 0u &&
	       (system & RADIANT_PROFILE_LEV_SYSTEM_RESERVED) == 0u;
}

static bool lev_temperature_ok(uint8_t raw)
{
	return ((raw >> 4) & 0x07u) < RADIANT_PROFILE_LEV_TEMP_LEVEL_RESERVED &&
	       (raw & 0x07u) < RADIANT_PROFILE_LEV_TEMP_LEVEL_RESERVED;
}

int radiant_profile_lev_encode_page1(const struct radiant_profile_lev_page1 *p, uint8_t *out)
{
	if (p == NULL || out == NULL || p->speed > RADIANT_PROFILE_LEV_SPEED_MAX ||
	    !lev_state_ok(p->travel_mode, p->system) ||
	    !lev_temperature_ok(p->temperature)) {
		return -EINVAL;
	}

	out[0] = RADIANT_PROFILE_LEV_PAGE_SPEED_SYSTEM_1;
	out[1] = p->temperature;
	out[2] = p->travel_mode;
	out[3] = p->system;
	out[4] = p->gear;
	out[5] = p->error;
	put12(&out[6], p->speed);
	return 0;
}

int radiant_profile_lev_decode_page1(const uint8_t *body, struct radiant_profile_lev_page1 *p)
{
	if (body == NULL || p == NULL ||
	    body[0] != RADIANT_PROFILE_LEV_PAGE_SPEED_SYSTEM_1) {
		return -EINVAL;
	}

	p->temperature = body[1];
	p->travel_mode = body[2];
	p->system = body[3];
	p->gear = body[4];
	p->error = body[5];
	p->speed = get12(&body[6]);
	return 0;
}

int radiant_profile_lev_encode_page2(const struct radiant_profile_lev_page2 *p, uint8_t *out)
{
	if (p == NULL || out == NULL || p->speed > RADIANT_PROFILE_LEV_SPEED_MAX ||
	    p->range_km > RADIANT_PROFILE_LEV_RANGE_MAX ||
	    p->odometer > RADIANT_PROFILE_LEV_ODOMETER_MAX) {
		return -EINVAL;
	}

	out[0] = RADIANT_PROFILE_LEV_PAGE_SPEED_DISTANCE;
	out[1] = (uint8_t)(p->odometer & 0xFFu);
	out[2] = (uint8_t)((p->odometer >> 8) & 0xFFu);
	out[3] = (uint8_t)((p->odometer >> 16) & 0xFFu);
	put12(&out[4], p->range_km);
	put12(&out[6], p->speed);
	return 0;
}

int radiant_profile_lev_decode_page2(const uint8_t *body, struct radiant_profile_lev_page2 *p)
{
	if (body == NULL || p == NULL ||
	    body[0] != RADIANT_PROFILE_LEV_PAGE_SPEED_DISTANCE) {
		return -EINVAL;
	}

	p->odometer = (uint32_t)body[1] | ((uint32_t)body[2] << 8) |
		      ((uint32_t)body[3] << 16);
	p->range_km = get12(&body[4]);
	p->speed = get12(&body[6]);
	return 0;
}

int radiant_profile_lev_encode_page34(const struct radiant_profile_lev_page34 *p, uint8_t *out)
{
	if (p == NULL || out == NULL || p->speed > RADIANT_PROFILE_LEV_SPEED_MAX ||
	    p->fuel > RADIANT_PROFILE_LEV_FUEL_MAX ||
	    p->odometer > RADIANT_PROFILE_LEV_ODOMETER_MAX) {
		return -EINVAL;
	}

	out[0] = RADIANT_PROFILE_LEV_PAGE_SPEED_DISTANCE_2;
	out[1] = (uint8_t)(p->odometer & 0xFFu);
	out[2] = (uint8_t)((p->odometer >> 8) & 0xFFu);
	out[3] = (uint8_t)((p->odometer >> 16) & 0xFFu);
	put12(&out[4], p->fuel);
	put12(&out[6], p->speed);
	return 0;
}

int radiant_profile_lev_decode_page34(const uint8_t *body, struct radiant_profile_lev_page34 *p)
{
	if (body == NULL || p == NULL ||
	    body[0] != RADIANT_PROFILE_LEV_PAGE_SPEED_DISTANCE_2) {
		return -EINVAL;
	}

	p->odometer = (uint32_t)body[1] | ((uint32_t)body[2] << 8) |
		      ((uint32_t)body[3] << 16);
	p->fuel = get12(&body[4]);
	p->speed = get12(&body[6]);
	return 0;
}

int radiant_profile_lev_encode_page3(const struct radiant_profile_lev_page3 *p, uint8_t *out)
{
	if (p == NULL || out == NULL || p->speed > RADIANT_PROFILE_LEV_SPEED_MAX ||
	    !lev_state_ok(p->travel_mode, p->system) ||
	    p->soc_pct > RADIANT_PROFILE_LEV_PERCENT_MAX ||
	    (p->assist_pct > RADIANT_PROFILE_LEV_PERCENT_MAX &&
	     p->assist_pct != RADIANT_PROFILE_LEV_ASSIST_PCT_UNKNOWN)) {
		return -EINVAL;
	}

	out[0] = RADIANT_PROFILE_LEV_PAGE_SPEED_SYSTEM_2;
	out[1] = (uint8_t)((p->battery_empty ? RADIANT_PROFILE_LEV_SOC_EMPTY_WARNING
					     : 0u) | (p->soc_pct & 0x7Fu));
	out[2] = p->travel_mode;
	out[3] = p->system;
	out[4] = p->gear;
	out[5] = p->assist_pct;
	put12(&out[6], p->speed);
	return 0;
}

int radiant_profile_lev_decode_page3(const uint8_t *body, struct radiant_profile_lev_page3 *p)
{
	if (body == NULL || p == NULL ||
	    body[0] != RADIANT_PROFILE_LEV_PAGE_SPEED_SYSTEM_2) {
		return -EINVAL;
	}

	p->soc_pct = (uint8_t)(body[1] & 0x7Fu);
	p->battery_empty = (body[1] & RADIANT_PROFILE_LEV_SOC_EMPTY_WARNING) != 0u;
	p->travel_mode = body[2];
	p->system = body[3];
	p->gear = body[4];
	p->assist_pct = body[5];
	p->speed = get12(&body[6]);
	return 0;
}

/* Byte [3] finishes two unrelated fields: bits 3..0 the charge-cycle count
 * whose low byte is [2], bits 7..4 the fuel consumption whose low byte is [4]. */
int radiant_profile_lev_encode_page4(const struct radiant_profile_lev_page4 *p, uint8_t *out)
{
	if (p == NULL || out == NULL ||
	    p->charge_cycles > RADIANT_PROFILE_LEV_CYCLES_MAX ||
	    p->fuel > RADIANT_PROFILE_LEV_FUEL_MAX) {
		return -EINVAL;
	}

	out[0] = RADIANT_PROFILE_LEV_PAGE_BATTERY;
	out[1] = RADIANT_PROFILE_COMMON_INVALID_U8;
	out[2] = (uint8_t)(p->charge_cycles & 0xFFu);
	out[3] = (uint8_t)((((p->fuel >> 8) & 0x0Fu) << 4) |
			   ((p->charge_cycles >> 8) & 0x0Fu));
	out[4] = (uint8_t)(p->fuel & 0xFFu);
	out[5] = p->voltage_quarter;
	out[6] = (uint8_t)(p->charge_distance & 0xFFu);
	out[7] = (uint8_t)((p->charge_distance >> 8) & 0xFFu);
	return 0;
}

int radiant_profile_lev_decode_page4(const uint8_t *body, struct radiant_profile_lev_page4 *p)
{
	if (body == NULL || p == NULL || body[0] != RADIANT_PROFILE_LEV_PAGE_BATTERY) {
		return -EINVAL;
	}

	p->charge_cycles = (uint16_t)(body[2] |
				      ((uint16_t)(body[3] & 0x0Fu) << 8));
	p->fuel = (uint16_t)(body[4] | ((uint16_t)(body[3] >> 4) << 8));
	p->voltage_quarter = body[5];
	p->charge_distance = (uint16_t)(body[6] | ((uint16_t)body[7] << 8));
	return 0;
}

int radiant_profile_lev_encode_page5(const struct radiant_profile_lev_page5 *p, uint8_t *out)
{
	if (p == NULL || out == NULL || p->wheel_mm > RADIANT_PROFILE_LEV_WHEEL_MAX ||
	    (p->modes_supported & RADIANT_PROFILE_LEV_TRAVEL_MODE_RESERVED) != 0u) {
		return -EINVAL;
	}

	out[0] = RADIANT_PROFILE_LEV_PAGE_CAPABILITIES;
	out[1] = RADIANT_PROFILE_COMMON_INVALID_U8;
	out[2] = p->modes_supported;
	put12(&out[3], p->wheel_mm);
	memset(&out[5], RADIANT_PROFILE_COMMON_INVALID_U8, 3);
	return 0;
}

int radiant_profile_lev_decode_page5(const uint8_t *body, struct radiant_profile_lev_page5 *p)
{
	if (body == NULL || p == NULL ||
	    body[0] != RADIANT_PROFILE_LEV_PAGE_CAPABILITIES) {
		return -EINVAL;
	}

	p->modes_supported = body[2];
	p->wheel_mm = get12(&body[3]);
	return 0;
}

int radiant_profile_lev_encode_ebike(const struct radiant_profile_lev_ebike *p, uint8_t *out)
{
	uint16_t w;

	if (p == NULL || out == NULL || p->charger > RADIANT_PROFILE_LEV_CHARGER_CHARGING ||
	    p->walk_assist > RADIANT_PROFILE_LEV_WALK_ACTIVE ||
	    (p->motor_w < RADIANT_PROFILE_LEV_MOTOR_W_MIN &&
	     p->motor_w != RADIANT_PROFILE_LEV_MOTOR_W_UNKNOWN)) {
		return -EINVAL;
	}

	w = (uint16_t)p->motor_w;
	out[0] = RADIANT_PROFILE_LEV_PAGE_EBIKE;
	out[1] = RADIANT_PROFILE_LEV_EBIKE_MARKER;
	out[2] = RADIANT_PROFILE_LEV_EBIKE_VERSION;
	out[3] = (uint8_t)(p->charger | (p->walk_assist << 2));
	out[4] = (uint8_t)(w & 0xFFu);
	out[5] = (uint8_t)(w >> 8);
	out[6] = (uint8_t)(p->motor_energy & 0xFFu);
	out[7] = (uint8_t)(p->motor_energy >> 8);
	return 0;
}

int radiant_profile_lev_decode_ebike(const uint8_t *body, struct radiant_profile_lev_ebike *p)
{
	if (body == NULL || p == NULL || body[0] != RADIANT_PROFILE_LEV_PAGE_EBIKE) {
		return -EINVAL;
	}
	if (body[1] != RADIANT_PROFILE_LEV_EBIKE_MARKER ||
	    body[2] != RADIANT_PROFILE_LEV_EBIKE_VERSION) {
		return -ENOTSUP;
	}

	p->charger = (uint8_t)(body[3] & 0x03u);
	p->walk_assist = (uint8_t)((body[3] >> 2) & 0x03u);
	if (p->walk_assist > RADIANT_PROFILE_LEV_WALK_ACTIVE) {
		p->walk_assist = RADIANT_PROFILE_LEV_WALK_UNKNOWN;
	}
	p->motor_w = (int16_t)(uint16_t)(body[4] | ((uint16_t)body[5] << 8));
	if (p->motor_w < RADIANT_PROFILE_LEV_MOTOR_W_MIN) {
		p->motor_w = RADIANT_PROFILE_LEV_MOTOR_W_UNKNOWN;
	}
	p->motor_energy = (uint16_t)(body[6] | ((uint16_t)body[7] << 8));
	return 0;
}

int32_t radiant_profile_lev_motor_energy_delta_j(uint16_t now, uint16_t before)
{
	/* Signed, unlike every other accumulator here: regeneration counts down. */
	return (int32_t)(int16_t)(uint16_t)(now - before) * RADIANT_PROFILE_LEV_MOTOR_ENERGY_J;
}

int radiant_profile_lev_encode_display(const struct radiant_profile_lev_display *d,
			       uint8_t *out)
{
	if (d == NULL || out == NULL || d->wheel_mm > RADIANT_PROFILE_LEV_WHEEL_MAX ||
	    (d->travel_mode != RADIANT_PROFILE_LEV_TRAVEL_MODE_UNSET &&
	     (d->travel_mode & RADIANT_PROFILE_LEV_TRAVEL_MODE_RESERVED) != 0u) ||
	    (d->command & RADIANT_PROFILE_LEV_COMMAND_RESERVED) != 0u) {
		return -EINVAL;
	}

	out[0] = RADIANT_PROFILE_LEV_PAGE_DISPLAY;
	put12(&out[1], d->wheel_mm);
	out[3] = d->travel_mode;
	out[4] = (uint8_t)(d->command & 0xFFu);
	out[5] = (uint8_t)((d->command >> 8) & 0xFFu);
	out[6] = (uint8_t)(d->manufacturer_id & 0xFFu);
	out[7] = (uint8_t)((d->manufacturer_id >> 8) & 0xFFu);
	return 0;
}

int radiant_profile_lev_decode_display(const uint8_t *body,
			       struct radiant_profile_lev_display *d)
{
	if (body == NULL || d == NULL || body[0] != RADIANT_PROFILE_LEV_PAGE_DISPLAY) {
		return -EINVAL;
	}

	d->wheel_mm = get12(&body[1]);
	d->travel_mode = body[3];
	d->command = (uint16_t)(body[4] | ((uint16_t)body[5] << 8));
	d->manufacturer_id = (uint16_t)(body[6] | ((uint16_t)body[7] << 8));
	return 0;
}

int radiant_profile_lev_encode_request(const struct radiant_profile_lev_request *r,
			       uint8_t *out)
{
	if (r == NULL || out == NULL || r->transmit_response == 0u) {
		return -EINVAL;
	}

	out[0] = RADIANT_PROFILE_LEV_PAGE_REQUEST;
	memset(&out[1], RADIANT_PROFILE_COMMON_INVALID_U8, 4);
	out[5] = r->transmit_response;
	out[6] = r->page;
	out[7] = r->command_type;
	return 0;
}

int radiant_profile_lev_decode_request(const uint8_t *body,
			       struct radiant_profile_lev_request *r)
{
	if (body == NULL || r == NULL || body[0] != RADIANT_PROFILE_LEV_PAGE_REQUEST) {
		return -EINVAL;
	}

	r->transmit_response = body[5];
	r->page = body[6];
	r->command_type = body[7];
	return 0;
}

/* ── The master ─────────────────────────────────────────────────────────── */

static int lev_encode_page(struct radiant_profile_lev *lev, uint8_t page, uint8_t *body)
{
	switch (page) {
	case RADIANT_PROFILE_LEV_PAGE_SPEED_SYSTEM_1:
		return radiant_profile_lev_encode_page1(&lev->page1, body);
	case RADIANT_PROFILE_LEV_PAGE_SPEED_DISTANCE:
		return radiant_profile_lev_encode_page2(&lev->page2, body);
	case RADIANT_PROFILE_LEV_PAGE_SPEED_DISTANCE_2:
		return radiant_profile_lev_encode_page34(&lev->page34, body);
	case RADIANT_PROFILE_LEV_PAGE_SPEED_SYSTEM_2:
		return radiant_profile_lev_encode_page3(&lev->page3, body);
	case RADIANT_PROFILE_LEV_PAGE_BATTERY:
		return radiant_profile_lev_encode_page4(&lev->page4, body);
	case RADIANT_PROFILE_LEV_PAGE_CAPABILITIES:
		return radiant_profile_lev_encode_page5(&lev->page5, body);
	case RADIANT_PROFILE_LEV_PAGE_EBIKE:
		return radiant_profile_lev_encode_ebike(&lev->ebike, body);
	case RADIANT_PROFILE_COMMON_PAGE_80:
		return radiant_profile_common_80(&lev->cfg.id, body);
	case RADIANT_PROFILE_COMMON_PAGE_81:
		return radiant_profile_common_81(&lev->cfg.id, body);
	default:
		return -EINVAL;
	}
}

/*
 * since_common counts the messages sent since the last common page, so a
 * slot that sees COMMON_EVERY - 1 of them is the COMMON_EVERY-th channel
 * period: 19 others, then the common page (Figure 5-2). Comparing against
 * COMMON_EVERY itself waited for the fourth slot after that, every 24th.
 * The fourth-slot rule still applies, so a request that restarts the
 * rotation pushes it later - 22 periods in Figure 5-3, as the spec shows.
 */
static bool lev_common_due(const struct radiant_profile_lev *lev)
{
	return lev->request_left == 0u &&
	       lev->slot == RADIANT_PROFILE_LEV_ROTATION_SLOTS - 1u &&
	       lev->since_common + 1u >= RADIANT_PROFILE_LEV_COMMON_EVERY;
}

/*
 * Page 34 may stand in for page 2, but page 2 must still go out at least
 * once every PAGE_2_EVERY messages. since_page_2 counts the messages sent
 * since the last page 2, and slot 1 comes round every ROTATION_SLOTS, so
 * this slot is the last one that keeps the gap within the limit when the
 * NEXT slot-1 chance would overshoot it. Without the look-ahead the gap
 * was 124 messages, 31 s. A request reply restarting the rotation can
 * still delay slot 1 by a few periods; that is the display's own doing.
 */
static bool lev_page_2_due(const struct radiant_profile_lev *lev)
{
	return !lev->cfg.use_page_34 ||
	       lev->since_page_2 + 1u + RADIANT_PROFILE_LEV_ROTATION_SLOTS >
		       RADIANT_PROFILE_LEV_PAGE_2_EVERY;
}

/* The common pair rides the client seam because radiant_profile_sched.c's 119/120-of-
 * 121 placement is not this profile's every-20th-channel-period cadence. */
static bool lev_claim(uint32_t m, uint8_t *body, void *user)
{
	struct radiant_profile_lev *lev = (struct radiant_profile_lev *)user;

	(void)m;

	if (lev == NULL || !lev_common_due(lev)) {
		return false;
	}
	return lev_encode_page(lev, lev->common_81_next ? RADIANT_PROFILE_COMMON_PAGE_81
							: RADIANT_PROFILE_COMMON_PAGE_80,
			       body) == 0;
}

static int lev_data_page(uint8_t page, uint8_t counter, uint8_t *body,
			 void *user)
{
	struct radiant_profile_lev *lev = (struct radiant_profile_lev *)user;

	(void)page;
	(void)counter;

	if (lev == NULL) {
		return -EINVAL;
	}

	if (lev->request_left != 0u) {
		return lev_encode_page(lev, lev->request_page, body);
	}

	switch (lev->slot) {
	case 0:
		return lev_encode_page(lev, RADIANT_PROFILE_LEV_PAGE_SPEED_SYSTEM_1,
				       body);
	case 1:
		return lev_encode_page(lev,
				       lev_page_2_due(lev)
					       ? RADIANT_PROFILE_LEV_PAGE_SPEED_DISTANCE
					       : RADIANT_PROFILE_LEV_PAGE_SPEED_DISTANCE_2,
				       body);
	case 2:
		return lev_encode_page(lev, RADIANT_PROFILE_LEV_PAGE_SPEED_SYSTEM_2,
				       body);
	default:
		if (lev->cfg.send_ebike && lev->ebike_next) {
			return lev_encode_page(lev, RADIANT_PROFILE_LEV_PAGE_EBIKE, body);
		}
		if (lev->cfg.send_page_4 && !lev->page_5_next) {
			return lev_encode_page(lev, RADIANT_PROFILE_LEV_PAGE_BATTERY,
					       body);
		}
		return lev_encode_page(lev, RADIANT_PROFILE_LEV_PAGE_CAPABILITIES,
				       body);
	}
}

int radiant_profile_lev_init(struct radiant_profile_lev *lev, const struct radiant_profile_lev_cfg *cfg)
{
	struct radiant_profile_sched_cfg    sched_cfg;
	struct radiant_profile_sched_client client;
	int                         rc;

	if (lev == NULL || cfg == NULL) {
		return -EINVAL;
	}

	memset(lev, 0, sizeof(*lev));
	lev->cfg = *cfg;
	lev->rotation[0] = RADIANT_PROFILE_LEV_PAGE_SPEED_SYSTEM_1;
	lev->page1.error = RADIANT_PROFILE_LEV_ERROR_NONE;
	lev->page3.assist_pct = RADIANT_PROFILE_LEV_ASSIST_PCT_UNKNOWN;
	lev->ebike.motor_w = RADIANT_PROFILE_LEV_MOTOR_W_UNKNOWN;
	/* Page 2 is overdue from the start, so a display that only knows page
	 * 2 gets the range in the first rotation, not after 30 s. */
	lev->since_page_2 = RADIANT_PROFILE_LEV_PAGE_2_EVERY;

	memset(&sched_cfg, 0, sizeof(sched_cfg));
	sched_cfg.desc = NULL;
	sched_cfg.pages = lev->rotation;
	sched_cfg.n_pages = (uint8_t)sizeof(lev->rotation);
	sched_cfg.data_page = lev_data_page;
	/* NULL: the pair rides the client seam, and LEV has no use for page 82
	 * (page 4 carries a richer battery picture). */
	sched_cfg.common_80 = NULL;
	sched_cfg.common_81 = NULL;
	sched_cfg.common_82 = NULL;
	sched_cfg.user = lev;

	rc = radiant_profile_sched_init(&lev->sched, &sched_cfg);
	if (rc != 0) {
		return rc;
	}

	client.claim = lev_claim;
	client.user = lev;
	return radiant_profile_sched_set_client(&lev->sched, &client);
}

void radiant_profile_lev_set_page1(struct radiant_profile_lev *lev,
			   const struct radiant_profile_lev_page1 *p)
{
	if (lev != NULL && p != NULL) {
		lev->page1 = *p;
	}
}

void radiant_profile_lev_set_page2(struct radiant_profile_lev *lev,
			   const struct radiant_profile_lev_page2 *p)
{
	if (lev != NULL && p != NULL) {
		lev->page2 = *p;
	}
}

void radiant_profile_lev_set_page34(struct radiant_profile_lev *lev,
			    const struct radiant_profile_lev_page34 *p)
{
	if (lev != NULL && p != NULL) {
		lev->page34 = *p;
	}
}

void radiant_profile_lev_set_page3(struct radiant_profile_lev *lev,
			   const struct radiant_profile_lev_page3 *p)
{
	if (lev != NULL && p != NULL) {
		lev->page3 = *p;
	}
}

void radiant_profile_lev_set_page4(struct radiant_profile_lev *lev,
			   const struct radiant_profile_lev_page4 *p)
{
	if (lev != NULL && p != NULL) {
		lev->page4 = *p;
	}
}

void radiant_profile_lev_set_page5(struct radiant_profile_lev *lev,
			   const struct radiant_profile_lev_page5 *p)
{
	if (lev != NULL && p != NULL) {
		lev->page5 = *p;
	}
}

int radiant_profile_lev_set_ebike(struct radiant_profile_lev *lev,
			  const struct radiant_profile_lev_ebike *p)
{
	uint8_t body[8];
	int     rc;

	if (lev == NULL) {
		return -EINVAL;
	}
	rc = radiant_profile_lev_encode_ebike(p, body);
	if (rc == 0) {
		lev->ebike = *p;
	}
	return rc;
}

int radiant_profile_lev_request(struct radiant_profile_lev *lev, uint8_t page, uint8_t count)
{
	if (lev == NULL) {
		return -EINVAL;
	}

	switch (page) {
	case RADIANT_PROFILE_LEV_PAGE_SPEED_SYSTEM_1:
	case RADIANT_PROFILE_LEV_PAGE_SPEED_DISTANCE:
	case RADIANT_PROFILE_LEV_PAGE_SPEED_DISTANCE_2:
	case RADIANT_PROFILE_LEV_PAGE_SPEED_SYSTEM_2:
	case RADIANT_PROFILE_LEV_PAGE_BATTERY:
	case RADIANT_PROFILE_LEV_PAGE_CAPABILITIES:
	case RADIANT_PROFILE_COMMON_PAGE_80:
	case RADIANT_PROFILE_COMMON_PAGE_81:
		break;
	case RADIANT_PROFILE_LEV_PAGE_EBIKE:
		if (lev->cfg.send_ebike) {
			break;
		}
		return -ENOTSUP;
	default:
		return -ENOTSUP;
	}

	lev->request_page = page;
	lev->request_left = (count == 0u) ? 1u
			  : (count > RADIANT_PROFILE_LEV_REQUEST_COUNT_MAX)
				    ? RADIANT_PROFILE_LEV_REQUEST_COUNT_MAX
				    : count;
	return 0;
}

int radiant_profile_lev_apply_request(struct radiant_profile_lev *lev, const uint8_t *body)
{
	struct radiant_profile_lev_request req;
	int                        rc;

	if (lev == NULL) {
		return -EINVAL;
	}

	rc = radiant_profile_lev_decode_request(body, &req);
	if (rc != 0) {
		return rc;
	}
	if (req.command_type != RADIANT_PROFILE_LEV_REQUEST_CMD_PAGE ||
	    req.transmit_response == 0u) {
		return -EINVAL;
	}

	return radiant_profile_lev_request(lev, req.page,
				   (uint8_t)(req.transmit_response & 0x7Fu));
}

enum radiant_profile_slot_kind radiant_profile_lev_next(struct radiant_profile_lev *lev, uint8_t *body)
{
	enum radiant_profile_slot_kind kind;

	if (lev == NULL || body == NULL) {
		return RADIANT_PROFILE_SLOT_IDLE;
	}

	kind = radiant_profile_sched_next(&lev->sched, body);
	if (kind == RADIANT_PROFILE_SLOT_IDLE) {
		return kind;
	}

	if (kind == RADIANT_PROFILE_SLOT_CLIENT) {
		kind = (body[0] == RADIANT_PROFILE_COMMON_PAGE_80)
			       ? RADIANT_PROFILE_SLOT_COMMON_80
			       : RADIANT_PROFILE_SLOT_COMMON_81;
		lev->common_81_next = !lev->common_81_next;
		lev->since_common = 0u;
	} else {
		lev->since_common++;
	}

	if (body[0] == RADIANT_PROFILE_LEV_PAGE_SPEED_DISTANCE) {
		lev->since_page_2 = 0u;
	} else if (lev->since_page_2 < RADIANT_PROFILE_LEV_PAGE_2_EVERY) {
		lev->since_page_2++;
	}

	lev->messages++;

	/* A requested page pre-empts the slot it landed in and the rotation
	 * restarts at page 1 once the reply is done. */
	if (lev->request_left != 0u) {
		lev->request_left--;
		if (lev->request_left == 0u) {
			lev->slot = 0u;
		}
		return kind;
	}

	if (lev->slot == RADIANT_PROFILE_LEV_ROTATION_SLOTS - 1u &&
	    kind != RADIANT_PROFILE_SLOT_COMMON_80 && kind != RADIANT_PROFILE_SLOT_COMMON_81) {
		/* Pages 4 and 5 take turns in the slots page 0xFB leaves them. */
		if (body[0] != RADIANT_PROFILE_LEV_PAGE_EBIKE) {
			lev->page_5_next = !lev->page_5_next;
		}
		lev->ebike_next = !lev->ebike_next;
	}
	lev->slot = (uint8_t)((lev->slot + 1u) % RADIANT_PROFILE_LEV_ROTATION_SLOTS);
	return kind;
}

/* ── The LEV's receive side ─────────────────────────────────────────────── */

int radiant_profile_lev_apply_display(struct radiant_profile_lev *lev, const uint8_t *body,
				      struct radiant_profile_lev_display *display)
{
	struct radiant_profile_lev_display d;
	int                                rc;

	if (lev == NULL) {
		return -EINVAL;
	}

	rc = radiant_profile_lev_decode_display(body, &d);
	if (rc != 0) {
		return rc;
	}

	/* Section 5.8.2: page 5's circumference "may be predetermined on the
	 * LEV, or set by the display using data page 16". */
	if (d.wheel_mm != RADIANT_PROFILE_LEV_WHEEL_NOT_SET &&
	    d.wheel_mm != RADIANT_PROFILE_LEV_WHEEL_UNKNOWN) {
		lev->page5.wheel_mm = d.wheel_mm;
	}

	if (display != NULL) {
		*display = d;
	}
	return 0;
}

int radiant_profile_lev_rx(struct radiant_profile_lev *lev, const uint8_t *body,
			   struct radiant_profile_lev_display *display)
{
	int rc;

	if (lev == NULL || body == NULL) {
		return -EINVAL;
	}

	switch (body[0]) {
	case RADIANT_PROFILE_LEV_PAGE_DISPLAY:
		rc = radiant_profile_lev_apply_display(lev, body, display);
		return (rc == 0) ? (int)RADIANT_PROFILE_LEV_RX_DISPLAY : rc;
	case RADIANT_PROFILE_LEV_PAGE_REQUEST:
		rc = radiant_profile_lev_apply_request(lev, body);
		if (rc == -EINVAL) {
			/* A well-formed page 70 this LEV does not serve - an
			 * ANT-FS session, say - is not malformed: section
			 * 5.11.2 lets the LEV ignore it. */
			struct radiant_profile_lev_request req;

			if (radiant_profile_lev_decode_request(body, &req) == 0 &&
			    req.transmit_response != 0u) {
				return -ENOTSUP;
			}
		}
		return (rc == 0) ? (int)RADIANT_PROFILE_LEV_RX_REQUEST : rc;
	case RADIANT_PROFILE_COMMON_PAGE_80:
	case RADIANT_PROFILE_COMMON_PAGE_81:
		return (int)RADIANT_PROFILE_LEV_RX_COMMON;
	default:
		return -ENOTSUP;
	}
}

/* ── The display: the view ──────────────────────────────────────────────── */

void radiant_profile_lev_view_init(struct radiant_profile_lev_view *v)
{
	if (v == NULL) {
		return;
	}
	memset(v, 0, sizeof(*v));
	v->page1.error = RADIANT_PROFILE_LEV_ERROR_NONE;
	v->page3.assist_pct = RADIANT_PROFILE_LEV_ASSIST_PCT_UNKNOWN;
	v->ebike.motor_w = RADIANT_PROFILE_LEV_MOTOR_W_UNKNOWN;
	v->id.sw_revision_supplemental = RADIANT_PROFILE_COMMON_INVALID_U8;
	v->id.serial_number = RADIANT_PROFILE_COMMON_INVALID_U32;
}

static void view_state(struct radiant_profile_lev_view *v, uint8_t travel_mode,
		       uint8_t system, uint8_t gear)
{
	v->travel_mode = travel_mode;
	v->system = system;
	v->gear = gear;
}

int radiant_profile_lev_view_rx(struct radiant_profile_lev_view *v, const uint8_t *body)
{
	int rc;

	if (v == NULL || body == NULL) {
		return -EINVAL;
	}

	switch (body[0]) {
	case RADIANT_PROFILE_LEV_PAGE_SPEED_SYSTEM_1:
		(void)radiant_profile_lev_decode_page1(body, &v->page1);
		v->seen |= RADIANT_PROFILE_LEV_SEEN_PAGE1;
		v->speed = v->page1.speed;
		view_state(v, v->page1.travel_mode, v->page1.system, v->page1.gear);
		return 0;
	case RADIANT_PROFILE_LEV_PAGE_SPEED_DISTANCE:
		(void)radiant_profile_lev_decode_page2(body, &v->page2);
		v->seen |= RADIANT_PROFILE_LEV_SEEN_PAGE2;
		v->speed = v->page2.speed;
		return 0;
	case RADIANT_PROFILE_LEV_PAGE_SPEED_DISTANCE_2:
		(void)radiant_profile_lev_decode_page34(body, &v->page34);
		v->seen |= RADIANT_PROFILE_LEV_SEEN_PAGE34;
		v->speed = v->page34.speed;
		return 0;
	case RADIANT_PROFILE_LEV_PAGE_SPEED_SYSTEM_2:
		(void)radiant_profile_lev_decode_page3(body, &v->page3);
		v->seen |= RADIANT_PROFILE_LEV_SEEN_PAGE3;
		v->speed = v->page3.speed;
		view_state(v, v->page3.travel_mode, v->page3.system, v->page3.gear);
		return 0;
	case RADIANT_PROFILE_LEV_PAGE_BATTERY:
		(void)radiant_profile_lev_decode_page4(body, &v->page4);
		v->seen |= RADIANT_PROFILE_LEV_SEEN_PAGE4;
		return 0;
	case RADIANT_PROFILE_LEV_PAGE_CAPABILITIES:
		(void)radiant_profile_lev_decode_page5(body, &v->page5);
		v->seen |= RADIANT_PROFILE_LEV_SEEN_PAGE5;
		return 0;
	case RADIANT_PROFILE_LEV_PAGE_EBIKE:
		rc = radiant_profile_lev_decode_ebike(body, &v->ebike);
		if (rc == 0) {
			v->seen |= RADIANT_PROFILE_LEV_SEEN_EBIKE;
		}
		return rc;
	case RADIANT_PROFILE_COMMON_PAGE_80:
		v->id.hw_revision = body[3];
		v->id.manufacturer_id = (uint16_t)(body[4] | ((uint16_t)body[5] << 8));
		v->id.model_number = (uint16_t)(body[6] | ((uint16_t)body[7] << 8));
		v->seen |= RADIANT_PROFILE_LEV_SEEN_80;
		return 0;
	case RADIANT_PROFILE_COMMON_PAGE_81:
		v->id.sw_revision_supplemental = body[2];
		v->id.sw_revision_main = body[3];
		v->id.serial_number = (uint32_t)body[4] | ((uint32_t)body[5] << 8) |
				      ((uint32_t)body[6] << 16) | ((uint32_t)body[7] << 24);
		v->seen |= RADIANT_PROFILE_LEV_SEEN_81;
		return 0;
	default:
		return -ENOTSUP;
	}
}

/* ── The display: its transmit side ─────────────────────────────────────── */

int radiant_profile_lev_disp_init(struct radiant_profile_lev_disp *d,
				  const struct radiant_profile_lev_disp_cfg *cfg)
{
	if (d == NULL || cfg == NULL) {
		return -EINVAL;
	}
	memset(d, 0, sizeof(*d));
	d->cfg = *cfg;
	return 0;
}

int radiant_profile_lev_disp_send_display(struct radiant_profile_lev_disp *d,
					  const struct radiant_profile_lev_display *p)
{
	struct radiant_profile_lev_display page;
	uint8_t                            body[8];
	int                                rc;

	if (d == NULL || p == NULL) {
		return -EINVAL;
	}

	page = *p;
	page.manufacturer_id = d->cfg.id.manufacturer_id;
	rc = radiant_profile_lev_encode_display(&page, body);
	if (rc != 0) {
		return rc;
	}
	memcpy(d->display_body, body, sizeof(body));
	d->display_pending = true;
	return 0;
}

int radiant_profile_lev_disp_request(struct radiant_profile_lev_disp *d, uint8_t page,
				     uint8_t count)
{
	const struct radiant_profile_lev_request req = {
		.transmit_response = count, /* bit 7 clear: broadcast replies */
		.page = page,
		.command_type = RADIANT_PROFILE_LEV_REQUEST_CMD_PAGE,
	};

	if (d == NULL || count == 0u || count > RADIANT_PROFILE_LEV_REQUEST_COUNT_MAX) {
		return -EINVAL;
	}
	(void)radiant_profile_lev_encode_request(&req, d->request_body);
	d->request_pending = true;
	return 0;
}

/* A fresh acked page: it gets the full retry allowance. */
static enum radiant_profile_lev_disp_tx disp_send_acked(struct radiant_profile_lev_disp *d,
							const uint8_t *src, uint8_t *body)
{
	memcpy(d->in_flight_body, src, sizeof(d->in_flight_body));
	memcpy(body, src, sizeof(d->in_flight_body));
	d->in_flight = true;
	d->resend = false;
	d->retries_left = RADIANT_PROFILE_LEV_DISP_RETRIES;
	return RADIANT_PROFILE_LEV_DISP_TX_ACKED;
}

static enum radiant_profile_lev_disp_tx disp_send_common(struct radiant_profile_lev_disp *d,
							 uint8_t *body)
{
	if (d->common_81_next) {
		(void)radiant_profile_common_81(&d->cfg.id, body);
	} else {
		(void)radiant_profile_common_80(&d->cfg.id, body);
	}
	d->common_81_next = !d->common_81_next;
	d->since_common = 0u;
	return RADIANT_PROFILE_LEV_DISP_TX_BROADCAST;
}

/* The acked page to send now, if any: a re-send of the one that failed, a
 * newer page 16 that supersedes a failed one, or the next queued page. */
static enum radiant_profile_lev_disp_tx disp_take_acked(struct radiant_profile_lev_disp *d,
							uint8_t *body)
{
	if (d->in_flight) {
		if (!d->resend) {
			return RADIANT_PROFILE_LEV_DISP_TX_NONE; /* awaiting tx_done */
		}
		if (d->in_flight_body[0] == RADIANT_PROFILE_LEV_PAGE_DISPLAY &&
		    d->display_pending) {
			/* The user has acted again: the old command is stale. */
			d->display_pending = false;
			return disp_send_acked(d, d->display_body, body);
		}
		d->resend = false;
		memcpy(body, d->in_flight_body, sizeof(d->in_flight_body));
		return RADIANT_PROFILE_LEV_DISP_TX_ACKED;
	}
	if (d->display_pending) {
		d->display_pending = false;
		return disp_send_acked(d, d->display_body, body);
	}
	if (d->request_pending) {
		d->request_pending = false;
		return disp_send_acked(d, d->request_body, body);
	}
	return RADIANT_PROFILE_LEV_DISP_TX_NONE;
}

enum radiant_profile_lev_disp_tx radiant_profile_lev_disp_on_rx(struct radiant_profile_lev_disp *d,
								 uint8_t *body)
{
	enum radiant_profile_lev_disp_tx tx;

	if (d == NULL || body == NULL) {
		return RADIANT_PROFILE_LEV_DISP_TX_NONE;
	}

	/* Section 5.3: "the LEV display shall send its first common page
	 * immediately after detecting the LEV" - ahead of any queued page. */
	if (!d->detected) {
		d->detected = true;
		return disp_send_common(d, body);
	}

	/* since_common counts the messages received since our last common
	 * page, this one included, so the page goes out on the 20th. */
	if (d->since_common < UINT16_MAX) {
		d->since_common++;
	}

	/* One held back last time by an acked page waits no longer, or a
	 * stream of commands could starve the common pages for good. */
	if (d->since_common > RADIANT_PROFILE_LEV_DISP_COMMON_EVERY) {
		return disp_send_common(d, body);
	}

	tx = disp_take_acked(d, body);
	if (tx != RADIANT_PROFILE_LEV_DISP_TX_NONE) {
		return tx;
	}

	if (d->since_common >= RADIANT_PROFILE_LEV_DISP_COMMON_EVERY) {
		return disp_send_common(d, body);
	}
	return RADIANT_PROFILE_LEV_DISP_TX_NONE;
}

int radiant_profile_lev_disp_tx_done(struct radiant_profile_lev_disp *d, bool acked)
{
	if (d == NULL) {
		return -EINVAL;
	}
	if (!d->in_flight || d->resend) {
		return 0; /* nothing on the air */
	}
	if (acked) {
		d->in_flight = false;
		return 0;
	}
	if (d->retries_left == 0u) {
		d->in_flight = false;
		return -ETIMEDOUT;
	}
	d->retries_left--;
	d->resend = true;
	return 0;
}

void radiant_profile_lev_disp_lost(struct radiant_profile_lev_disp *d)
{
	if (d != NULL) {
		d->detected = false;
	}
}
