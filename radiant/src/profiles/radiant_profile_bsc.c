/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_bsc.c - ANT+ Bike Speed and Cadence (0x79/0x7A/0x7B),
 * receive-side codec and calculator. See radiant_profile_bsc.h.
 *
 * Provenance: docs/device-profiles.md section 3.3; facts read from the ANT+
 * Embedded Reference Design antplus_bike_speed_and_cadence v1.3.0 under
 * docs/decisions.md#adr-0002. No code, identifier or comment copied. No
 * sdk-ant source consulted; nothing derives from libant.a.
 *
 * No Zephyr header, no radiant header beyond its own, no float and no 64-bit
 * divide: `arm-zephyr-eabi-nm` on this object must show no __aeabi_uldivmod,
 * __aeabi_f* or __aeabi_d*.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_profile_bsc.h>

/* ---------------------------------------------------------------------------
 * Bounds, proven at compile time. ROUND is the largest rounding term added
 * (d_time / 2 with d_time <= 0xFFFF).
 * ---------------------------------------------------------------------------
 */
#define BSC_ROUND_MAX         0x7FFFu
#define BSC_CAD_SCALE         (60u * 1024u * 100u) /* 0.01 rpm per rev per 1/1024 s */
#define BSC_SPD_SCALE         1024u

_Static_assert((uint64_t)RADIANT_PROFILE_BSC_CAD_DREVS_MAX * BSC_CAD_SCALE + BSC_ROUND_MAX
		       <= UINT32_MAX,
	       "cadence numerator must fit 32 bits");
_Static_assert((uint64_t)(RADIANT_PROFILE_BSC_CAD_DREVS_MAX + 1u) * BSC_CAD_SCALE
		       > UINT32_MAX - BSC_ROUND_MAX,
	       "cadence bound is the tightest that fits");
_Static_assert((uint64_t)RADIANT_PROFILE_BSC_SPD_DIST_MAX_MM * BSC_SPD_SCALE + BSC_ROUND_MAX
		       <= UINT32_MAX,
	       "speed numerator must fit 32 bits");
/* 0xFFFF revs * 0xFFFF mm fits u32, so the speed bound test itself cannot
 * overflow. */
_Static_assert((uint64_t)UINT16_MAX * UINT16_MAX <= UINT32_MAX,
	       "d_revs * circ_mm fits 32 bits");
/* The wrap guard must fire before the 64 s event-time wrap. */
_Static_assert(RADIANT_PROFILE_BSC_REBASE_MS < 65536u * 1000u / 1024u,
	       "re-baseline before the event time wraps");
_Static_assert(RADIANT_PROFILE_BSC_STALE_MS_MAX / 100u <= UINT8_MAX,
	       "stale limit fits stale_ds");
_Static_assert(sizeof(struct radiant_profile_bsc_calc) <= 12u,
	       "calculator state stays small");

/* calc->flags */
#define CALC_HAVE_BASE  0x01u /* prev_time/prev_revs/last_event_ms are valid */
#define CALC_HAVE_VALUE 0x02u /* value came from a real interval */

static inline uint16_t rd16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline void wr16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xFFu);
	p[1] = (uint8_t)(v >> 8);
}

/* ---------------------------------------------------------------------------
 * Event decoders
 * ---------------------------------------------------------------------------
 */
int radiant_profile_bsc_decode_combined(const uint8_t *body8,
					struct radiant_profile_bsc_event *cad,
					struct radiant_profile_bsc_event *spd)
{
	if (body8 == NULL || cad == NULL || spd == NULL) {
		return -EINVAL;
	}
	cad->time_1024 = rd16(&body8[0]);
	cad->revs = rd16(&body8[2]);
	spd->time_1024 = rd16(&body8[4]);
	spd->revs = rd16(&body8[6]);
	return 0;
}

int radiant_profile_bsc_decode_event(const uint8_t *body8,
				     struct radiant_profile_bsc_event *ev)
{
	if (body8 == NULL || ev == NULL) {
		return -EINVAL;
	}
	ev->time_1024 = rd16(&body8[4]);
	ev->revs = rd16(&body8[6]);
	return 0;
}

/* ---------------------------------------------------------------------------
 * Page validity
 * ---------------------------------------------------------------------------
 */
int radiant_profile_bsc_page(struct radiant_profile_bsc_pages *tr, uint8_t byte0)
{
	if (tr == NULL) {
		return -1;
	}
	if (tr->state == 0u) {
		tr->state = 1u;
	} else if (tr->state == 1u && byte0 != tr->last) {
		/* The frame that changes the byte is already a real page. */
		tr->state = 2u;
	}
	tr->last = byte0;
	return (tr->state == 2u) ? (int)(byte0 & RADIANT_PROFILE_BSC_PAGE_MASK) : -1;
}

/* ---------------------------------------------------------------------------
 * Page decoders
 * ---------------------------------------------------------------------------
 */
static bool page_is(const uint8_t *body8, uint8_t page)
{
	return (body8[0] & RADIANT_PROFILE_BSC_PAGE_MASK) == page;
}

int radiant_profile_bsc_decode_page1(const uint8_t *body8, uint32_t *oper_time_s)
{
	uint32_t units;

	if (body8 == NULL || oper_time_s == NULL) {
		return -EINVAL;
	}
	if (!page_is(body8, RADIANT_PROFILE_BSC_PAGE_OPER_TIME)) {
		return -EINVAL;
	}
	units = (uint32_t)body8[1] | ((uint32_t)body8[2] << 8) |
		((uint32_t)body8[3] << 16);
	*oper_time_s = units * RADIANT_PROFILE_BSC_OPER_TIME_UNIT_S;
	return 0;
}

int radiant_profile_bsc_decode_page2(const uint8_t *body8, uint8_t *mfr_id,
				     uint16_t *serial_hi)
{
	if (body8 == NULL || mfr_id == NULL || serial_hi == NULL) {
		return -EINVAL;
	}
	if (!page_is(body8, RADIANT_PROFILE_BSC_PAGE_MFR)) {
		return -EINVAL;
	}
	*mfr_id = body8[1];
	*serial_hi = rd16(&body8[2]);
	return 0;
}

int radiant_profile_bsc_decode_page3(const uint8_t *body8, uint8_t *hw_version,
				     uint8_t *sw_version, uint8_t *model)
{
	if (body8 == NULL || hw_version == NULL || sw_version == NULL || model == NULL) {
		return -EINVAL;
	}
	if (!page_is(body8, RADIANT_PROFILE_BSC_PAGE_PRODUCT)) {
		return -EINVAL;
	}
	*hw_version = body8[1];
	*sw_version = body8[2];
	*model = body8[3];
	return 0;
}

int radiant_profile_bsc_decode_page4(const uint8_t *body8, uint8_t *fractional_voltage,
				     uint8_t *coarse_voltage, uint8_t *status)
{
	if (body8 == NULL || fractional_voltage == NULL || coarse_voltage == NULL ||
	    status == NULL) {
		return -EINVAL;
	}
	if (!page_is(body8, RADIANT_PROFILE_BSC_PAGE_BATTERY)) {
		return -EINVAL;
	}
	*fractional_voltage = body8[2];
	*coarse_voltage = (uint8_t)(body8[3] & 0x0Fu);
	*status = (uint8_t)((body8[3] >> 4) & 0x07u);
	return 0;
}

/* ---------------------------------------------------------------------------
 * Encoders
 * ---------------------------------------------------------------------------
 */
/* Byte 0 and the event in bytes 4..7; bytes 1..3 are left to the caller. */
static void put_page_head(uint8_t *out8, uint8_t page, bool toggle,
			  const struct radiant_profile_bsc_event *ev)
{
	out8[0] = page | (toggle ? RADIANT_PROFILE_BSC_TOGGLE_MASK : 0u);
	wr16(&out8[4], ev->time_1024);
	wr16(&out8[6], ev->revs);
}

int radiant_profile_bsc_encode_combined(const struct radiant_profile_bsc_event *cad,
					const struct radiant_profile_bsc_event *spd,
					uint8_t *out8)
{
	if (cad == NULL || spd == NULL || out8 == NULL) {
		return -EINVAL;
	}
	wr16(&out8[0], cad->time_1024);
	wr16(&out8[2], cad->revs);
	wr16(&out8[4], spd->time_1024);
	wr16(&out8[6], spd->revs);
	return 0;
}

int radiant_profile_bsc_encode_page0(bool toggle,
				     const struct radiant_profile_bsc_event *ev,
				     uint8_t *out8)
{
	if (ev == NULL || out8 == NULL) {
		return -EINVAL;
	}
	put_page_head(out8, RADIANT_PROFILE_BSC_PAGE_DEFAULT, toggle, ev);
	out8[1] = 0xFFu;
	out8[2] = 0xFFu;
	out8[3] = 0xFFu;
	return 0;
}

int radiant_profile_bsc_encode_page1(bool toggle, uint32_t oper_time_s,
				     const struct radiant_profile_bsc_event *ev,
				     uint8_t *out8)
{
	uint32_t units;

	if (ev == NULL || out8 == NULL) {
		return -EINVAL;
	}
	units = oper_time_s / RADIANT_PROFILE_BSC_OPER_TIME_UNIT_S;
	if (units > RADIANT_PROFILE_BSC_OPER_TIME_MAX) {
		return -EINVAL;
	}
	put_page_head(out8, RADIANT_PROFILE_BSC_PAGE_OPER_TIME, toggle, ev);
	out8[1] = (uint8_t)(units & 0xFFu);
	out8[2] = (uint8_t)((units >> 8) & 0xFFu);
	out8[3] = (uint8_t)((units >> 16) & 0xFFu);
	return 0;
}

int radiant_profile_bsc_encode_page2(bool toggle, uint8_t mfr_id, uint16_t serial_hi,
				     const struct radiant_profile_bsc_event *ev,
				     uint8_t *out8)
{
	if (ev == NULL || out8 == NULL) {
		return -EINVAL;
	}
	put_page_head(out8, RADIANT_PROFILE_BSC_PAGE_MFR, toggle, ev);
	out8[1] = mfr_id;
	wr16(&out8[2], serial_hi);
	return 0;
}

int radiant_profile_bsc_encode_page3(bool toggle, uint8_t hw_version,
				     uint8_t sw_version, uint8_t model,
				     const struct radiant_profile_bsc_event *ev,
				     uint8_t *out8)
{
	if (ev == NULL || out8 == NULL) {
		return -EINVAL;
	}
	put_page_head(out8, RADIANT_PROFILE_BSC_PAGE_PRODUCT, toggle, ev);
	out8[1] = hw_version;
	out8[2] = sw_version;
	out8[3] = model;
	return 0;
}

int radiant_profile_bsc_encode_page4(bool toggle, uint8_t fractional_voltage,
				     uint8_t coarse_voltage, uint8_t status,
				     const struct radiant_profile_bsc_event *ev,
				     uint8_t *out8)
{
	if (ev == NULL || out8 == NULL) {
		return -EINVAL;
	}
	put_page_head(out8, RADIANT_PROFILE_BSC_PAGE_BATTERY, toggle, ev);
	out8[1] = 0xFFu;
	out8[2] = fractional_voltage;
	out8[3] = (uint8_t)((coarse_voltage & 0x0Fu) | ((status & 0x07u) << 4));
	return 0;
}

/* ---------------------------------------------------------------------------
 * Calculator
 * ---------------------------------------------------------------------------
 */
void radiant_profile_bsc_calc_init(struct radiant_profile_bsc_calc *calc,
				   uint32_t stale_ms)
{
	if (calc == NULL) {
		return;
	}
	if (stale_ms == 0u) {
		stale_ms = RADIANT_PROFILE_BSC_STALE_MS_DEFAULT;
	}
	if (stale_ms > RADIANT_PROFILE_BSC_STALE_MS_MAX) {
		stale_ms = RADIANT_PROFILE_BSC_STALE_MS_MAX;
	}
	calc->last_event_ms = 0u;
	calc->prev_time = 0u;
	calc->prev_revs = 0u;
	calc->value = 0u;
	calc->flags = 0u;
	/* Round to nearest 1/10 s, never to 0: a zero limit would call every
	 * frame between two revolutions a stop. */
	calc->stale_ds = (uint8_t)((stale_ms + 50u) / 100u);
	if (calc->stale_ds == 0u) {
		calc->stale_ds = 1u;
	}
}

/* Take `ev` as the new reference with no value. */
static int rebase(struct radiant_profile_bsc_calc *calc,
		  const struct radiant_profile_bsc_event *ev, uint32_t t_ms)
{
	calc->prev_time = ev->time_1024;
	calc->prev_revs = ev->revs;
	calc->last_event_ms = t_ms;
	calc->value = 0u;
	calc->flags = CALC_HAVE_BASE;
	return RADIANT_PROFILE_BSC_BASELINE;
}

int radiant_profile_bsc_calc_update(struct radiant_profile_bsc_calc *calc,
				    const struct radiant_profile_bsc_event *ev,
				    uint32_t t_ms, enum radiant_profile_bsc_kind kind,
				    uint16_t circ_mm,
				    struct radiant_profile_bsc_result *out)
{
	uint16_t d_time;
	uint16_t d_revs;
	uint32_t since;
	uint32_t num;
	uint32_t q;

	if (calc == NULL || ev == NULL || out == NULL) {
		return -EINVAL;
	}
	if (kind != RADIANT_PROFILE_BSC_KIND_CADENCE &&
	    kind != RADIANT_PROFILE_BSC_KIND_SPEED) {
		return -EINVAL;
	}
	if (kind == RADIANT_PROFILE_BSC_KIND_SPEED && circ_mm == 0u) {
		return -EINVAL;
	}

	out->value = 0u;
	out->d_revs = 0u;
	out->d_time_1024 = 0u;

	if ((calc->flags & CALC_HAVE_BASE) == 0u) {
		return rebase(calc, ev, t_ms);
	}

	/* Differences at wire width: wrap-safe by construction. */
	d_time = (uint16_t)(ev->time_1024 - calc->prev_time);
	d_revs = (uint16_t)(ev->revs - calc->prev_revs);
	since = t_ms - calc->last_event_ms;

	if (d_time == 0u) {
		/* No new event, whatever the revolution count says: a count
		 * that moved without its event time is not an interval, and
		 * leaving the reference alone means one bad frame costs
		 * nothing - the next real event still differences against the
		 * last good one. */
		if (since >= (uint32_t)calc->stale_ds * 100u) {
			/* Stopped. Keep the baseline: the next revolution's
			 * d_time is still exact if it comes inside the wrap
			 * guard. */
			calc->value = 0u;
			calc->flags &= (uint8_t)~CALC_HAVE_VALUE;
			return RADIANT_PROFILE_BSC_STALE;
		}
		if ((calc->flags & CALC_HAVE_VALUE) == 0u) {
			return RADIANT_PROFILE_BSC_BASELINE;
		}
		out->value = calc->value;
		return RADIANT_PROFILE_BSC_HELD;
	}

	/* A new event. Longer than the wrap guard since the last one and d_time
	 * may have aliased: start again from here. */
	if (since > RADIANT_PROFILE_BSC_REBASE_MS) {
		return rebase(calc, ev, t_ms);
	}

	if (kind == RADIANT_PROFILE_BSC_KIND_CADENCE) {
		if (d_revs > RADIANT_PROFILE_BSC_CAD_DREVS_MAX) {
			return rebase(calc, ev, t_ms);
		}
		num = (uint32_t)d_revs * BSC_CAD_SCALE;
	} else {
		uint32_t dist_mm = (uint32_t)d_revs * circ_mm;

		if (dist_mm > RADIANT_PROFILE_BSC_SPD_DIST_MAX_MM) {
			return rebase(calc, ev, t_ms);
		}
		num = dist_mm * BSC_SPD_SCALE;
	}

	/* The one divide. Rounded to nearest. */
	q = (num + (uint32_t)(d_time >> 1)) / d_time;
	if (q > UINT16_MAX) {
		return rebase(calc, ev, t_ms);
	}

	calc->prev_time = ev->time_1024;
	calc->prev_revs = ev->revs;
	calc->last_event_ms = t_ms;
	calc->value = (uint16_t)q;
	calc->flags = CALC_HAVE_BASE | CALC_HAVE_VALUE;

	out->value = (uint16_t)q;
	out->d_revs = d_revs;
	out->d_time_1024 = d_time;
	return RADIANT_PROFILE_BSC_NEW;
}
