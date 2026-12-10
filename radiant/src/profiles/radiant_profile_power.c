/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_power.c - ANT+ Bicycle Power, device type 0x0B.
 *
 * Provenance: docs/device-profiles.md, "Bicycle Power, device type 0x0B", this
 * project's own clean-room derivation, mirrored in tools/ant_pages.py
 * (encode_power_std, encode_power_torque, encode_power_torque_freq). See the
 * header. No sdk-ant source was consulted and nothing here derives from libant.a.
 *
 * No cryptography in this file; no call to radiant_sec.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_profile_common.h>
#include <radiant/radiant_profile_compat.h>
#include <radiant/radiant_profile_power.h>
#include <radiant/radiant_profile_sched.h>
#include <radiant/radiant_profile_telemetry.h>

/* ── The pages ──────────────────────────────────────────────────────────── */

int radiant_profile_power_encode_std(uint8_t event_count, uint8_t pedal_power,
			     uint8_t cadence, uint16_t acc_power,
			     uint16_t inst_power, uint8_t *out)
{
	if (out == NULL) {
		return -EINVAL;
	}

	out[0] = RADIANT_PROFILE_POWER_PAGE_STANDARD;
	out[1] = event_count;
	out[2] = pedal_power;
	out[3] = cadence;
	out[4] = (uint8_t)(acc_power & 0xFFu);
	out[5] = (uint8_t)((acc_power >> 8) & 0xFFu);
	out[6] = (uint8_t)(inst_power & 0xFFu);
	out[7] = (uint8_t)((inst_power >> 8) & 0xFFu);
	return 0;
}

int radiant_profile_power_encode_torque(uint8_t page,
				const struct radiant_profile_power_torque *t,
				uint8_t cadence, uint8_t *out)
{
	if (t == NULL || out == NULL) {
		return -EINVAL;
	}
	if (page != RADIANT_PROFILE_POWER_PAGE_WHEEL_TORQUE &&
	    page != RADIANT_PROFILE_POWER_PAGE_CRANK_TORQUE) {
		return -EINVAL;
	}

	out[0] = page;
	out[1] = t->event_count;
	out[2] = t->ticks;
	out[3] = cadence;
	out[4] = (uint8_t)(t->acc_period & 0xFFu);
	out[5] = (uint8_t)((t->acc_period >> 8) & 0xFFu);
	out[6] = (uint8_t)(t->acc_torque & 0xFFu);
	out[7] = (uint8_t)((t->acc_torque >> 8) & 0xFFu);
	return 0;
}

int radiant_profile_power_encode_torque_freq(uint8_t event_count,
				     uint16_t slope_tenth_nm_hz,
				     uint16_t time_stamp, uint16_t torque_ticks,
				     uint8_t *out)
{
	if (out == NULL) {
		return -EINVAL;
	}

	/* BIG-ENDIAN - the only page in this repository that is. */
	out[0] = RADIANT_PROFILE_POWER_PAGE_TORQUE_FREQ;
	out[1] = event_count;
	out[2] = (uint8_t)((slope_tenth_nm_hz >> 8) & 0xFFu);
	out[3] = (uint8_t)(slope_tenth_nm_hz & 0xFFu);
	out[4] = (uint8_t)((time_stamp >> 8) & 0xFFu);
	out[5] = (uint8_t)(time_stamp & 0xFFu);
	out[6] = (uint8_t)((torque_ticks >> 8) & 0xFFu);
	out[7] = (uint8_t)(torque_ticks & 0xFFu);
	return 0;
}

int radiant_profile_power_encode_cal_response(bool success, uint8_t auto_zero,
					      int16_t data, uint8_t *out)
{
	uint16_t raw = (uint16_t)data;

	if (out == NULL) {
		return -EINVAL;
	}

	/* Table 14-5: broadcast, never acknowledged. */
	out[0] = RADIANT_PROFILE_POWER_PAGE_CALIBRATION;
	out[1] = success ? RADIANT_PROFILE_POWER_CAL_SUCCESS : RADIANT_PROFILE_POWER_CAL_FAILED;
	out[2] = auto_zero;
	out[3] = 0xFFu; /* reserved */
	out[4] = 0xFFu;
	out[5] = 0xFFu;
	out[6] = (uint8_t)(raw & 0xFFu);        /* signed, little-endian */
	out[7] = (uint8_t)((raw >> 8) & 0xFFu);
	return 0;
}

int radiant_profile_power_decode_cal_request(const uint8_t *body, uint8_t *cal_id,
					     uint8_t *auto_zero)
{
	if (body == NULL || cal_id == NULL || auto_zero == NULL ||
	    body[0] != RADIANT_PROFILE_POWER_PAGE_CALIBRATION) {
		return -EINVAL;
	}
	*cal_id = body[1];
	/* Byte [2] means something only in an auto zero configuration
	 * request (Table 14-4); 0xFF otherwise. */
	*auto_zero = (body[1] == RADIANT_PROFILE_POWER_CAL_AUTO_ZERO_CFG)
			     ? body[2]
			     : RADIANT_PROFILE_POWER_AUTO_ZERO_NONE;
	return 0;
}

/*
 * radiant_profile_power_decode_std() USED TO BE HERE and now lives in
 * radiant_profile_power_decode.c. It is not a tidying: this file is the master and
 * calls into radiant_profile_sched.c and radiant_profile_compat.c (which reaches
 * radiant_sec), so a receiver that linked it to get one decoder would drag
 * the entire transmit-side chain into an image whose job is to listen. See
 * that file's header. If a torque-page decoder is ever added, it goes there
 * too - do not bring one back here.
 */

/* ── The master ─────────────────────────────────────────────────────────── */

static int power_data_page(uint8_t page, uint8_t counter, uint8_t *body,
			   void *user)
{
	struct radiant_profile_power *pw = (struct radiant_profile_power *)user;

	/* Unlike heart rate, this profile's pages ARE the round robin; each
	 * carries its own event count in byte [1], not the engine's counter. */
	(void)counter;

	if (pw == NULL) {
		return -EINVAL;
	}

	/* A calibration response copy replaces this slot's data page, in the
	 * slot radiant_profile_power_next() allowed (power_slot_begin()). */
	if (pw->cal_offer) {
		pw->cal_offer = false;
		pw->cal_sent = true;
		memcpy(body, pw->cal_body, sizeof(pw->cal_body));
		return 0;
	}

	switch (page) {
	case RADIANT_PROFILE_POWER_PAGE_STANDARD:
		return radiant_profile_power_encode_std(pw->event_count,
						pw->pedal_power, pw->cadence,
						pw->acc_power, pw->inst_power,
						body);
	case RADIANT_PROFILE_POWER_PAGE_WHEEL_TORQUE:
		return radiant_profile_power_encode_torque(page, &pw->wheel,
						   pw->cadence, body);
	case RADIANT_PROFILE_POWER_PAGE_CRANK_TORQUE:
		return radiant_profile_power_encode_torque(page, &pw->crank,
						   pw->cadence, body);
	case RADIANT_PROFILE_POWER_PAGE_TORQUE_FREQ:
		return radiant_profile_power_encode_torque_freq(
			pw->freq_event_count, pw->cfg.slope_tenth_nm_hz,
			pw->time_stamp, pw->torque_ticks, body);
	default:
		return -EINVAL;
	}
}

static int power_common_80(uint8_t *body, void *user)
{
	struct radiant_profile_power *pw = (struct radiant_profile_power *)user;

	return (pw == NULL) ? -EINVAL : radiant_profile_common_80(&pw->cfg.id, body);
}

static int power_common_81(uint8_t *body, void *user)
{
	struct radiant_profile_power *pw = (struct radiant_profile_power *)user;

	return (pw == NULL) ? -EINVAL : radiant_profile_common_81(&pw->cfg.id, body);
}

static int power_common_82(uint8_t *body, void *user)
{
	struct radiant_profile_power *pw = (struct radiant_profile_power *)user;

	return (pw == NULL) ? -EINVAL
			    : radiant_profile_common_82(&pw->cfg.battery, body);
}

int radiant_profile_power_init(struct radiant_profile_power *pw,
		       const struct radiant_profile_power_cfg *cfg)
{
	struct radiant_profile_sched_cfg sched_cfg;
	uint8_t                  i;

	if (pw == NULL || cfg == NULL) {
		return -EINVAL;
	}
	if (cfg->n_pages == 0u || cfg->n_pages > RADIANT_PROFILE_POWER_MAX_PAGES) {
		return -EINVAL;
	}
	for (i = 0u; i < cfg->n_pages; i++) {
		switch (cfg->pages[i]) {
		case RADIANT_PROFILE_POWER_PAGE_STANDARD:
		case RADIANT_PROFILE_POWER_PAGE_WHEEL_TORQUE:
		case RADIANT_PROFILE_POWER_PAGE_CRANK_TORQUE:
		case RADIANT_PROFILE_POWER_PAGE_TORQUE_FREQ:
			break;
		default:
			/* An undefined page would go out as a silent slot for
			 * the life of the node. */
			return -EINVAL;
		}
	}

	memset(pw, 0, sizeof(*pw));
	pw->cfg = *cfg;

	/* 0xFF, not 0: zero cadence is a real reading (rider stopped). */
	pw->cadence = RADIANT_PROFILE_COMMON_INVALID_U8;
	pw->pedal_power = RADIANT_PROFILE_COMMON_INVALID_U8;

	memset(&sched_cfg, 0, sizeof(sched_cfg));
	sched_cfg.desc = NULL;
	sched_cfg.pages = pw->cfg.pages;
	sched_cfg.n_pages = pw->cfg.n_pages;
	sched_cfg.data_page = power_data_page;
	sched_cfg.common_80 = power_common_80;
	sched_cfg.common_81 = power_common_81;
	sched_cfg.common_82 = (cfg->common_82_every != 0u) ? power_common_82
							   : NULL;
	sched_cfg.common_82_every = cfg->common_82_every;
	sched_cfg.user = pw;

	/* No page 82 and no calibration response has been on the air. */
	pw->p82_age = UINT8_MAX;
	pw->cal_gap = UINT8_MAX;
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	/* No client page has been on the air, and no calibration exchange
	 * has started. */
	pw->ext_age = UINT8_MAX;
	pw->cal_since_start = UINT16_MAX;
#endif

	return radiant_profile_sched_init(&pw->sched, &sched_cfg);
}

int radiant_profile_power_set_compat(struct radiant_profile_power *pw,
			     struct radiant_profile_compat *compat)
{
	int rc;

	if (pw == NULL) {
		return -EINVAL;
	}
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	if (pw->in_next) {
		return -EBUSY;
	}
#endif

	if (compat == NULL) {
		/* Removes a compat layer, never a capped client: that one
		 * leaves through radiant_profile_power_set_ext(NULL). */
		if (pw->compat == NULL) {
			return 0;
		}
		pw->compat = NULL;
		return radiant_profile_sched_set_client(&pw->sched, NULL);
	}

	/* One client seam: a second client is refused, never swapped in. */
	if (pw->compat != NULL) {
		return -EBUSY;
	}
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	/* In v1 compat and provenance on one channel are mutually exclusive,
	 * and there is no runtime switch between them: once a capped client
	 * has been installed, compat is refused until the next init. */
	if (pw->have_ext || pw->ext_used) {
		return -EBUSY;
	}
#endif

	/* No toggle on this device type: byte [0] is a whole page number and
	 * bit 7 belongs to it, not a toggle. */
	compat->cfg.toggle = NULL;
	compat->cfg.user = NULL;
	rc = radiant_profile_compat_attach(compat, &pw->sched);
	if (rc == 0) {
		/* Only once attached: next() routes through the compat layer
		 * whenever this is set. */
		pw->compat = compat;
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
		pw->compat_used = true;
#endif
	}
	return rc;
}

/* ── Quiet slots: where neither a client page nor a calibration copy goes ── */

/*
 * Page 0x10 at least twice in any four slots (12.3.12 C2; the power-only rate
 * of Table 7-2). Pages 80 and 81 sit at m = 119 and 120, so a page that is
 * not 0x10 within two slots of the pair (m = 117, 118, 0, 1) would leave a
 * window of four with one page 0x10 or none.
 */
static bool power_near_pair(uint32_t m)
{
	return (m + RADIANT_PROFILE_POWER_PAIR_GUARD >= RADIANT_PROFILE_TLM_SLOT_PAGE_80 &&
		m < RADIANT_PROFILE_TLM_SLOT_PAGE_80) ||
	       m < RADIANT_PROFILE_POWER_PAIR_GUARD;
}

/*
 * The same around page 82 (12.3.12 C2 and C3). With no client the engine asks
 * page_82_due() on every slot that is not page 80's or 81's, so page 82 falls
 * on every common_82_every-th such slot. A client slot skips that question,
 * so the engine's count is advanced for it in power_ext_next(), and neither a
 * client page nor a calibration copy is put in the slot page 82 is due in nor
 * any slot within RADIANT_PROFILE_POWER_82_GUARD of one: page 82 keeps its
 * slot, and no window of four holds page 82 and another page that is not
 * 0x10 together.
 */
static bool power_near_82(const struct radiant_profile_power *pw, uint32_t m)
{
	uint16_t every = pw->sched.cfg.common_82_every;
	uint32_t left;
	uint32_t count = 0u;

	if (pw->sched.cfg.common_82 == NULL || every == 0u) {
		return false;
	}
	/* Behind: p82_age slots since the last page 82. */
	if (pw->p82_age <= RADIANT_PROFILE_POWER_82_GUARD) {
		return true;
	}
	/* Ahead: page 82 is due on the left-th slot from here (this one
	 * first) that is not page 80's or 81's. */
	left = (pw->sched.data_since_82 < every) ? (uint32_t)(every - pw->sched.data_since_82)
						 : 1u;
	for (uint32_t i = 0u; i <= RADIANT_PROFILE_POWER_82_GUARD; i++) {
		uint32_t mi = (m + i) % RADIANT_PROFILE_TLM_CYCLE;

		if (mi == RADIANT_PROFILE_TLM_SLOT_PAGE_80 ||
		    mi == RADIANT_PROFILE_TLM_SLOT_PAGE_81) {
			continue;
		}
		count++;
		if (count >= left) {
			return true;
		}
	}
	return false;
}

/* ── Page 0x01: the calibration response ──────────────────────────────────── */

int radiant_profile_power_cal_request(struct radiant_profile_power *pw)
{
	if (pw == NULL) {
		return -EINVAL;
	}
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	if (pw->in_next) {
		return -EBUSY;
	}
	/* C4: the exchange opens at the request's arrival. A repeat inside an
	 * open exchange, or any request within 10 s of the last exchange's
	 * start, opens none (radiant_profile_power_set_cal_pending()). */
	radiant_profile_power_set_cal_pending(pw, true);
#endif
	if (pw->cal_busy) {
		/* The display repeats a request until it is acknowledged: the
		 * same calibration, not a second one. */
		return -EALREADY;
	}
	pw->cal_busy = true;
	pw->cal_ready = false;
	pw->cal_left = 0u;
	return 0;
}

int radiant_profile_power_cal_respond(struct radiant_profile_power *pw, bool success,
				      uint8_t auto_zero, int16_t data)
{
	if (pw == NULL) {
		return -EINVAL;
	}
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	if (pw->in_next) {
		return -EBUSY;
	}
#endif
	if (!pw->cal_busy || pw->cal_ready) {
		return -EALREADY;
	}
	(void)radiant_profile_power_encode_cal_response(success, auto_zero, data,
							pw->cal_body);
	pw->cal_ready = true;
	pw->cal_left = RADIANT_PROFILE_POWER_CAL_REPEATS;
	/* cal_gap is NOT reset: the spacing holds across responses too. */
	return 0;
}

/*
 * Every slot, whichever path builds it: page 82's age, and whether a
 * calibration copy may replace this slot's data page - a result is in, the
 * last copy is at least RADIANT_PROFILE_POWER_CAL_SPACING slots back, and the
 * slot is not a quiet one. A provenance client is not offered that slot
 * (power_ext_next()), so the copy goes out in it; only a compat layer, which
 * excludes provenance, can claim it first, and the copy then waits.
 */
static void power_slot_begin(struct radiant_profile_power *pw)
{
	uint32_t m = radiant_profile_sched_m(&pw->sched);

	if (pw->p82_age != UINT8_MAX) {
		pw->p82_age++;
	}
	pw->cal_sent = false;
	pw->cal_offer = pw->cal_ready && pw->cal_left != 0u &&
			(uint32_t)pw->cal_gap + 1u >= RADIANT_PROFILE_POWER_CAL_SPACING &&
			!power_near_pair(m) && !power_near_82(pw, m);
}

static void power_slot_end(struct radiant_profile_power *pw, enum radiant_profile_slot_kind kind)
{
	pw->cal_offer = false;
	if (kind == RADIANT_PROFILE_SLOT_COMMON_82) {
		pw->p82_age = 0u;
	}
	if (pw->cal_sent && kind == RADIANT_PROFILE_SLOT_DATA) {
		/* The copy REPLACES this slot's data page, as a client slot
		 * does: the rotation does not move. COUPLED TO
		 * radiant_profile_sched.c's take_rotation(), which advanced
		 * page_cursor before it asked for the page; stepping it back
		 * means the page the copy displaced goes out in the next data
		 * slot. Without it a copy in a torque rotation (0x12, 0x12,
		 * 0x12, 0x10) could swallow page 0x10 twice and break Table
		 * 7-3's one in nine. */
		if (pw->sched.n_pages != 0u) {
			pw->sched.page_cursor =
				(uint8_t)((pw->sched.page_cursor + pw->sched.n_pages - 1u) %
					  pw->sched.n_pages);
		}
		/* Counted when handed out, not when the radio confirms it: a
		 * refused copy is not resent. That fails safe - the display
		 * repeats its request, and C4's exchange still ends on time. */
		pw->cal_gap = 0u;
		pw->cal_left--;
		if (pw->cal_left == 0u) {
			pw->cal_busy = false;
			pw->cal_ready = false;
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
			/* C4: the last copy is out; the exchange holds three
			 * more slots, within its 2 s. */
			radiant_profile_power_set_cal_pending(pw, false);
#endif
		}
	} else if (pw->cal_gap != UINT8_MAX) {
		pw->cal_gap++;
	}
	pw->cal_sent = false;
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)

/* ── The capped client seam (docs/radiant-provenance-spec.md 12.3.12) ── */

/*
 * The client the engine sees on this channel when a capped client is
 * installed. The rules live here, so the real client is never asked about a
 * slot it may not have, and nothing it returns can buy a second one.
 */
static bool power_ext_claim(uint32_t m, uint8_t *body, void *user)
{
	struct radiant_profile_power *pw = (struct radiant_profile_power *)user;

	if (pw == NULL || !pw->have_ext || !pw->ext_offer) {
		return false;
	}
	/* One question per slot, whatever the engine does. */
	pw->ext_offer = false;

	if (!pw->ext.claim(m, body, pw->ext.user)) {
		return false;
	}
	if (body[0] < RADIANT_PROFILE_POWER_EXT_PAGE_FIRST) {
		/* Not a manufacturer-specific page. The rotation rebuilds
		 * the whole body, so none of these bytes go out. */
		pw->ext_rejected = true;
		return false;
	}
	pw->ext_claimed = true;
	return true;
}

int radiant_profile_power_set_ext(struct radiant_profile_power *pw,
				  const struct radiant_profile_power_ext *ext)
{
	struct radiant_profile_sched_client client;
	int                                 rc;

	if (pw == NULL) {
		return -EINVAL;
	}
	if (pw->in_next) {
		return -EBUSY;
	}

	/* Whatever happens next, a claim still awaiting its result belongs
	 * to the client that made it, not to a later one. The cap state
	 * (ext_age, ext_on_air, slot_ext, p82_age) stays: the page may be on
	 * the air. */
	if (ext == NULL) {
		if (!pw->have_ext) {
			return 0;
		}
		pw->slot_notify = false;
		pw->have_ext = false;
		memset(&pw->ext, 0, sizeof(pw->ext));
		return radiant_profile_sched_set_client(&pw->sched, NULL);
	}

	if (ext->claim == NULL || ext->sent == NULL) {
		return -EINVAL;
	}
	/* One client seam; and no runtime switch from compat: the cap state
	 * is not kept while compat drives the engine, so a channel that has
	 * run compat since init never takes a capped client. */
	if (pw->have_ext || pw->compat != NULL || pw->compat_used) {
		return -EBUSY;
	}
	if (pw->cfg.n_pages != 1u ||
	    pw->cfg.pages[0] != RADIANT_PROFILE_POWER_PAGE_STANDARD) {
		/* docs/radiant-provenance-spec.md 12.3.12: the derivation covers a
		 * power-only rotation, and none exists for a torque one. */
		return -ENOTSUP;
	}

	client.claim = power_ext_claim;
	client.user = pw;
	rc = radiant_profile_sched_set_client(&pw->sched, &client);
	if (rc != 0) {
		return rc;
	}
	pw->slot_notify = false;
	pw->ext = *ext;
	pw->have_ext = true;
	pw->ext_used = true;
	return 0;
}

/*
 * The slot handed out last is over: the radio took its body or not. A body
 * not taken leaves the radio's buffer as it was, so the slot carried the
 * previous page again - a client page, if that is what the buffer held, and
 * 12.3.12 counts that repeat against C1.
 */
static void power_ext_settle(struct radiant_profile_power *pw, bool transmitted)
{
	bool notify = pw->slot_ext && pw->slot_notify && pw->have_ext;

	pw->slot_open = false;
	if (transmitted) {
		pw->ext_on_air = pw->slot_ext;
	}
	if (pw->ext_on_air) {
		pw->ext_age = 0u;
	} else if (pw->ext_age != UINT8_MAX) {
		pw->ext_age++;
	}
	pw->slot_ext = false;
	pw->slot_notify = false;

	if (notify) {
		pw->ext.sent(transmitted, pw->ext.user);
	}
}

void radiant_profile_power_set_cal_pending(struct radiant_profile_power *pw, bool pending)
{
	if (pw == NULL || pw->in_next) {
		return;
	}
	if (pending) {
		if (pw->cal_active) {
			/* A repeat of the request: still the same exchange. */
			return;
		}
		if (pw->cal_since_start < RADIANT_PROFILE_POWER_EXT_CAL_REOPEN_SLOTS) {
			/* Within 10 s of the last exchange's start: opens
			 * none, so a stream of requests denies provenance at
			 * most 2 s in 10. */
			return;
		}
		pw->cal_active = true;
		pw->cal_pending = true;
		pw->cal_slots = 0u;
		pw->cal_hold = 0u;
		pw->cal_since_start = 0u;
		return;
	}
	if (pw->cal_active) {
		/* A response page went out: three more slots, each one
		 * restarting the count, within the 2 s bound. */
		pw->cal_pending = false;
		pw->cal_hold = RADIANT_PROFILE_POWER_EXT_CAL_HOLD;
	}
}

/*
 * C4, once per slot: whether this slot is inside the calibration exchange,
 * and the exchange's end - three slots after the last response page or
 * RADIANT_PROFILE_POWER_EXT_CAL_MAX_SLOTS after the request, the earlier.
 */
static bool power_ext_cal_slot(struct radiant_profile_power *pw)
{
	bool held = pw->cal_active;

	if (pw->cal_since_start != UINT16_MAX) {
		pw->cal_since_start++;
	}
	if (!pw->cal_active) {
		return false;
	}
	pw->cal_slots++;
	if (!pw->cal_pending && pw->cal_hold != 0u) {
		pw->cal_hold--;
	}
	if ((!pw->cal_pending && pw->cal_hold == 0u) ||
	    pw->cal_slots >= RADIANT_PROFILE_POWER_EXT_CAL_MAX_SLOTS) {
		pw->cal_active = false;
		pw->cal_pending = false;
		pw->cal_hold = 0u;
	}
	return held;
}

void radiant_profile_power_tx_result(struct radiant_profile_power *pw, bool transmitted)
{
	if (pw == NULL || pw->in_next || !pw->slot_open) {
		return;
	}
	/* Guarded like next(): a sent() that calls back in is refused. */
	pw->in_next = true;
	power_ext_settle(pw, transmitted);
	pw->in_next = false;
}

/*
 * One slot, with the rules. Every client callback runs with in_next set, so
 * a client that calls back into this module from claim() or sent() is
 * refused rather than handed a second slot or a half-updated state.
 */
static enum radiant_profile_slot_kind power_ext_next(struct radiant_profile_power *pw,
						     uint8_t *body)
{
	enum radiant_profile_slot_kind kind;
	uint32_t                       m = radiant_profile_sched_m(&pw->sched);
	bool                           cal_held;

	pw->in_next = true;

	/* The caller said nothing about the last slot: count it as sent. */
	if (pw->slot_open) {
		power_ext_settle(pw, true);
	}

	cal_held = power_ext_cal_slot(pw);

	/* C1: ext_age settled slots since the last client page on the air,
	 * so this slot is ext_age + 1 after it. C2: not beside the 80/81
	 * pair, nor near a page 82. C4: not in a calibration exchange - and,
	 * outside one too, never the slot a calibration copy is due in
	 * (power_slot_begin() decided it), so every copy keeps its
	 * provenance-off slot whether or not its request opened an exchange:
	 * zero slots of delay (12.3.12 proof 5). */
	pw->ext_offer = pw->have_ext && !cal_held && !pw->cal_offer && !power_near_pair(m) &&
			!power_near_82(pw, m) &&
			(uint32_t)pw->ext_age + 1u >= RADIANT_PROFILE_POWER_EXT_SPACING;
	pw->ext_claimed = false;
	pw->ext_rejected = false;

	kind = radiant_profile_sched_next(&pw->sched, body);

	pw->ext_offer = false;
	pw->slot_ext = pw->ext_claimed && kind == RADIANT_PROFILE_SLOT_CLIENT;
	if (pw->slot_ext && pw->sched.cfg.common_82 != NULL &&
	    pw->sched.cfg.common_82_every != 0u) {
		/* C3. COUPLED TO radiant_profile_sched.c's page_82_due(): the
		 * engine skipped that count for the client's slot, so it is
		 * advanced here as the provenance-off engine would have. Never
		 * on the due slot itself, which the client is not offered. */
		pw->sched.data_since_82++;
	}
	pw->slot_notify = pw->slot_ext;
	pw->slot_open = true;
	pw->ext_claimed = false;

	if (pw->ext_rejected) {
		pw->ext_rejected = false;
		if (pw->have_ext) {
			pw->ext.sent(false, pw->ext.user);
		}
	}
	if (kind == RADIANT_PROFILE_SLOT_IDLE) {
		/* Nothing for the caller to write, so the radio repeats its
		 * last page: settled now, as a slot whose write was refused. */
		power_ext_settle(pw, false);
	}

	pw->in_next = false;
	return kind;
}

#endif /* CONFIG_RADIANT_SEC_PROVENANCE */

void radiant_profile_power_event(struct radiant_profile_power *pw,
				 const struct radiant_profile_energy *e, uint8_t cadence)
{
	if (pw == NULL || e == NULL) {
		return;
	}
	/* Copied, never accumulated here: the device's one accumulator owns
	 * the event count and the running sum (radiant_profile_energy.h). */
	pw->event_count = e->event_count;
	pw->acc_power = e->acc_power_w;
	pw->inst_power = e->last_power_w;
	pw->cadence = cadence;
}

void radiant_profile_power_torque_event(struct radiant_profile_power *pw, bool crank,
				uint16_t period_2048, uint16_t torque_32nm)
{
	struct radiant_profile_power_torque *t;

	if (pw == NULL) {
		return;
	}
	t = crank ? &pw->crank : &pw->wheel;
	t->event_count++;
	t->ticks++;
	t->acc_period += period_2048;
	t->acc_torque += torque_32nm;
}

void radiant_profile_power_freq_event(struct radiant_profile_power *pw, uint16_t d_time_2000,
			      uint16_t d_ticks)
{
	if (pw == NULL) {
		return;
	}
	pw->freq_event_count++;
	pw->time_stamp += d_time_2000;
	pw->torque_ticks += d_ticks;
}

void radiant_profile_power_set_pedal_balance(struct radiant_profile_power *pw, uint8_t percent)
{
	if (pw != NULL) {
		pw->pedal_power = percent;
	}
}

enum radiant_profile_slot_kind radiant_profile_power_next(struct radiant_profile_power *pw,
					  uint64_t now_us, uint8_t *body)
{
	enum radiant_profile_slot_kind kind;

	if (pw == NULL || body == NULL) {
		return RADIANT_PROFILE_SLOT_IDLE;
	}
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	if (pw->in_next) {
		/* Called from inside a client's claim() or sent(). */
		return RADIANT_PROFILE_SLOT_IDLE;
	}
#endif
	power_slot_begin(pw);
	if (pw->compat != NULL) {
		kind = radiant_profile_compat_next(pw->compat, &pw->sched, now_us, body);
	} else {
#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
		/* With or without a capped client: the rules count every slot,
		 * so a client installed later, or reinstalled, starts from the
		 * truth. With none installed the engine is asked exactly as
		 * before and the bytes are the same. */
		kind = power_ext_next(pw, body);
#else
		kind = radiant_profile_sched_next(&pw->sched, body);
#endif
	}
	power_slot_end(pw, kind);
	return kind;
}

void radiant_profile_power_set_battery(struct radiant_profile_power *pw,
				  const struct radiant_profile_common_battery *b)
{
	if (pw == NULL || b == NULL) {
		return;
	}
	pw->cfg.battery = *b;
}
