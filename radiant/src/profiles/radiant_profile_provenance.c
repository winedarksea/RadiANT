/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_provenance.c - the measurement side of device provenance:
 * settings record, state epoch, latch, manifest. See the header.
 *
 * Provenance: docs/radiant-provenance-spec.md 12.1.4, 12.1.5, 12.1.8 and 12.1.11,
 * this project's own written specification; tools/ant_provenance_model.py
 * (MeasurementState, Device) is the reference model it matches. No sdk-ant
 * source was consulted and nothing here derives from libant.a.
 *
 * No cryptography in this file, no call to radiant_sec, no kernel header.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_profile_energy.h>
#include <radiant/radiant_profile_provenance.h>

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)

/* ── The clock (12.1.8) ─────────────────────────────────────────────────── */

static inline uint64_t tick_of(const struct radiant_profile_prov *p, uint64_t at)
{
	return at >> p->tick_shift;
}

static inline uint64_t boundary(const struct radiant_profile_prov *p, uint64_t n)
{
	return n << p->tick_shift;
}

static void put_u16le(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void put_u32le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

/* ── Validation (12.1.4, 12.1.5): what a verifier rejects as malformed ─── */

static bool source_permitted(uint8_t cls, uint8_t source)
{
	switch (cls) {
	case RADIANT_PROFILE_PROV_CLASS_TRAINER:
		return source == 1u || source == 2u || source == 8u;
	case RADIANT_PROFILE_PROV_CLASS_POWER_METER:
		return source >= 3u && source <= 7u;
	case RADIANT_PROFILE_PROV_CLASS_TREADMILL:
		return source == 9u || source == 10u;
	case RADIANT_PROFILE_PROV_CLASS_SCALE:
		return source == RADIANT_PROFILE_PROV_SOURCE_SCALE_SIMULATED;
	default:
		return false;
	}
}

static bool state_valid(uint8_t cls, const struct radiant_profile_prov_fields *f,
			int8_t dev_norm, int8_t epoch_ref, uint8_t vouch_floor)
{
	uint8_t st = f->field_status;

	if (cls < RADIANT_PROFILE_PROV_CLASS_TRAINER || cls > RADIANT_PROFILE_PROV_CLASS_SCALE) {
		return false;
	}
	if ((f->vouch & (uint8_t)~RADIANT_PROFILE_PROV_VOUCH_DEFINED) != 0u) {
		return false; /* bits 5..7 are reserved; a v1 device never sets them */
	}
	if ((f->vouch & vouch_floor) != vouch_floor) {
		return false; /* R107: the floor is never cleared */
	}
	if (f->source > 15u || !source_permitted(cls, f->source) || f->upstream > 2u) {
		return false;
	}
	if ((f->source == RADIANT_PROFILE_PROV_SOURCE_RELAYED) !=
	    (f->upstream == 1u || f->upstream == 2u)) {
		return false; /* a relayed source carries 1 or 2; any other, 0 */
	}
	if (f->reported_kind > 2u || f->crank_length == RADIANT_PROFILE_PROV_CRANK_AUTO) {
		return false;
	}
	for (uint8_t i = 0u; i < 3u; i++) {
		if (((st >> (2u * i)) & 3u) == 3u) {
			return false;
		}
	}
	if ((st >> 6) != 0u) {
		return false; /* field 3 is reserved */
	}
	if (f->auto_zero_supported > 1u || f->auto_zero_on > 1u || f->cal_over_air > 1u ||
	    f->cal_method > RADIANT_PROFILE_PROV_CAL_AUTOMATIC) {
		return false;
	}
	/* A sentinel and status 2 go together (R9). */
	if ((f->left_gain == RADIANT_PROFILE_PROV_GAIN_UNAVAILABLE) !=
	    ((st & 3u) == RADIANT_PROFILE_PROV_STATUS_UNAVAILABLE)) {
		return false;
	}
	if ((f->right_gain == RADIANT_PROFILE_PROV_GAIN_UNAVAILABLE) !=
	    (((st >> 2) & 3u) == RADIANT_PROFILE_PROV_STATUS_UNAVAILABLE)) {
		return false;
	}
	if ((f->crank_length == RADIANT_PROFILE_PROV_CRANK_UNAVAILABLE) !=
	    (((st >> 4) & 3u) == RADIANT_PROFILE_PROV_STATUS_UNAVAILABLE)) {
		return false;
	}
	if (cls == RADIANT_PROFILE_PROV_CLASS_TREADMILL &&
	    (f->right_gain != RADIANT_PROFILE_PROV_GAIN_UNAVAILABLE ||
	     f->crank_length != RADIANT_PROFILE_PROV_CRANK_UNAVAILABLE ||
	     dev_norm != RADIANT_PROFILE_PROV_DEV_NORM_NONE || f->dev_norm_threshold != 0u ||
	     epoch_ref != RADIANT_PROFILE_PROV_DEV_NORM_NONE)) {
		return false; /* the time-and-distance column's fixed values */
	}
	return true;
}

/* ── The settings record (12.1.5) ───────────────────────────────────────── */

void radiant_profile_prov_encode_settings(const struct radiant_profile_prov_fields *f,
					  uint16_t cal_age, int8_t dev_norm,
					  int8_t epoch_ref, uint16_t epoch,
					  uint32_t first_affected,
					  uint8_t out[RADIANT_PROFILE_PROV_SETTINGS_BYTES])
{
	out[RADIANT_PROFILE_PROV_SET_KIND] = f->reported_kind;
	put_u16le(out + RADIANT_PROFILE_PROV_SET_LGAIN, f->left_gain);
	put_u16le(out + RADIANT_PROFILE_PROV_SET_RGAIN, f->right_gain);
	out[RADIANT_PROFILE_PROV_SET_CRANK] = f->crank_length;
	out[RADIANT_PROFILE_PROV_SET_STATUS] = f->field_status;
	out[RADIANT_PROFILE_PROV_SET_CAL_STATE] =
		(uint8_t)(f->auto_zero_supported | (f->auto_zero_on << 1) |
			  (f->cal_method << 2) | (f->cal_over_air << 5));
	put_u16le(out + RADIANT_PROFILE_PROV_SET_CAL_AGE, cal_age);
	out[RADIANT_PROFILE_PROV_SET_DEV_NORM] = (uint8_t)dev_norm;
	out[RADIANT_PROFILE_PROV_SET_THRESHOLD] = f->dev_norm_threshold;
	out[RADIANT_PROFILE_PROV_SET_EPOCH_REF] = (uint8_t)epoch_ref;
	put_u16le(out + RADIANT_PROFILE_PROV_SET_EPOCH, epoch);
	put_u32le(out + RADIANT_PROFILE_PROV_SET_FIRST_TICK, first_affected);
}

/* Calibration age as of tick `n` (12.1.5): ticks since a calibration in
 * this boot, saturating; or the boot-time value (boots since, or none). */
static uint16_t cal_age(const struct radiant_profile_prov *p, uint64_t n)
{
	if (!p->cal_this_boot) {
		return p->cal_age_boot;
	}
	if (n <= p->cal_tick) {
		return 0u;
	}
	if (n - p->cal_tick >= RADIANT_PROFILE_PROV_CAL_AGE_MAX) {
		return RADIANT_PROFILE_PROV_CAL_AGE_MAX;
	}
	return (uint16_t)(n - p->cal_tick);
}

static void record_at(const struct radiant_profile_prov *p, uint64_t n,
		      uint8_t out[RADIANT_PROFILE_PROV_SETTINGS_BYTES])
{
	radiant_profile_prov_encode_settings(&p->f, cal_age(p, n), p->dev_norm, p->epoch_ref,
					     p->epoch, p->first_affected, out);
}

void radiant_profile_prov_settings_now(const struct radiant_profile_prov *p, uint64_t now,
				       uint8_t out[RADIANT_PROFILE_PROV_SETTINGS_BYTES])
{
	if (p != NULL && out != NULL) {
		record_at(p, tick_of(p, now), out);
	}
}

/* ── R72 folds (12.1.11) ────────────────────────────────────────────────── */

static void hist_init(struct radiant_profile_prov_hist *h)
{
	h->vouch = 0u;
	h->dn_low = RADIANT_PROFILE_PROV_DEV_NORM_NONE;
	h->dn_high = RADIANT_PROFILE_PROV_DEV_NORM_NONE;
	h->dn_unavailable = false;
}

static void hist_fold(struct radiant_profile_prov_hist *h, uint8_t vouch, int8_t dn)
{
	h->vouch |= vouch;
	if (dn == RADIANT_PROFILE_PROV_DEV_NORM_NONE) {
		h->dn_unavailable = true;
		return;
	}
	/* -128 is never an available value, so it can mark "none yet". */
	if (h->dn_low == RADIANT_PROFILE_PROV_DEV_NORM_NONE || dn < h->dn_low) {
		h->dn_low = dn;
	}
	if (h->dn_high == RADIANT_PROFILE_PROV_DEV_NORM_NONE || dn > h->dn_high) {
		h->dn_high = dn;
	}
}

static void hist_merge(struct radiant_profile_prov_hist *h,
		       const struct radiant_profile_prov_hist *o)
{
	h->vouch |= o->vouch;
	h->dn_unavailable = h->dn_unavailable || o->dn_unavailable;
	if (o->dn_low != RADIANT_PROFILE_PROV_DEV_NORM_NONE) {
		hist_fold(h, 0u, o->dn_low);
		hist_fold(h, 0u, o->dn_high);
	}
}

/* A state change at `at`: into the bin of its tick interval. */
static void bins_fold(struct radiant_profile_prov *p, uint64_t at)
{
	uint64_t k = tick_of(p, at);
	uint8_t  old;
	uint8_t  young;

	for (uint8_t i = 0u; i < RADIANT_PROFILE_PROV_HIST_BINS; i++) {
		if (p->bins[i].used && p->bins[i].kmax == k) {
			hist_fold(&p->bins[i].h, p->f.vouch, p->dev_norm);
			return;
		}
	}
	for (uint8_t i = 0u; i < RADIANT_PROFILE_PROV_HIST_BINS; i++) {
		if (!p->bins[i].used) {
			p->bins[i].used = true;
			p->bins[i].kmax = k;
			hist_init(&p->bins[i].h);
			hist_fold(&p->bins[i].h, p->f.vouch, p->dev_norm);
			return;
		}
	}
	/* Both bins hold earlier unlatched intervals (two or more boundaries
	 * crossed and not latched, with changes in each). Merge the older into
	 * the younger, which keeps it until the younger's interval is latched:
	 * no change since the last latched boundary is lost, but the merged
	 * bin can also hold values from before it, so the fold is then wider
	 * than 12.1.11's exact range (G3; see RADIANT_PROFILE_PROV_HIST_BINS). */
	old = (p->bins[0].kmax <= p->bins[1].kmax) ? 0u : 1u;
	young = (uint8_t)(1u - old);
	hist_merge(&p->bins[young].h, &p->bins[old].h);
	p->bins[old].kmax = k;
	hist_init(&p->bins[old].h);
	hist_fold(&p->bins[old].h, p->f.vouch, p->dev_norm);
}

static void bins_fold_all(const struct radiant_profile_prov *p,
			  struct radiant_profile_prov_hist *h)
{
	for (uint8_t i = 0u; i < RADIANT_PROFILE_PROV_HIST_BINS; i++) {
		if (p->bins[i].used) {
			hist_merge(h, &p->bins[i].h);
		}
	}
}

/* ── The latch (12.1.8) ─────────────────────────────────────────────────── */

static int energy_raw(const struct radiant_profile_energy *e,
		      const struct radiant_profile_energy_update *u, uint64_t x, uint64_t *raw)
{
	int rc = radiant_profile_energy_at(e, u, x, raw);

	if (rc == -ERANGE && e->acc == 0u) {
		/* Nothing credited yet: every earlier instant reads 0, plus the
		 * part of the update in hand at or before x. */
		struct radiant_profile_energy z;

		memset(&z, 0, sizeof(z));
		rc = radiant_profile_energy_at(&z, u, x, raw);
	}
	return rc;
}

int radiant_profile_prov_energy_at(const struct radiant_profile_prov *p,
				   const struct radiant_profile_energy *e,
				   const struct radiant_profile_energy_update *pending,
				   uint64_t x, uint32_t *joules)
{
	uint64_t raw;
	int      rc;

	if (p == NULL || joules == NULL) {
		return -EINVAL;
	}
	rc = energy_raw((e != NULL) ? e : &p->mirror, pending, x, &raw);
	if (rc == 0) {
		*joules = (uint32_t)(raw / RADIANT_PROFILE_ENERGY_HZ);
	}
	return rc;
}

static void latch(struct radiant_profile_prov *p, uint64_t n, uint64_t at, uint8_t rule,
		  uint64_t raw)
{
	struct radiant_profile_prov_latched *lt = &p->last;

	lt->at = at;
	lt->tick = (uint32_t)n;
	lt->energy = (uint32_t)(raw / RADIANT_PROFILE_ENERGY_HZ);
	lt->rule = rule;
	lt->vouch = p->f.vouch;
	lt->source_byte = (uint8_t)(p->f.source | (p->f.upstream << 4));
	record_at(p, n, lt->settings);
	p->next_n = n + 1u;
	/* R72: changes before B(n) are no longer "since the last latched
	 * boundary"; those at or after it stay, up to and past this instant. */
	for (uint8_t i = 0u; i < RADIANT_PROFILE_PROV_HIST_BINS; i++) {
		if (p->bins[i].used && p->bins[i].kmax < n) {
			p->bins[i].used = false;
		}
	}
	if (p->hooks.latched != NULL) {
		p->hooks.latched(lt, p->hooks.user);
	}
}

/* RADIANT_PROFILE_PROV_LATCH_WALK: a walk to `last` starts no earlier than
 * the last WALK boundaries; the ones before are skipped (see the header). */
static void walk_from(struct radiant_profile_prov *p, uint64_t last)
{
	if (last >= p->next_n + RADIANT_PROFILE_PROV_LATCH_WALK) {
		p->next_n = last - (RADIANT_PROFILE_PROV_LATCH_WALK - 1u);
	}
}

/* Points 2, 3 and 4 and the close: boundaries [next_n, last] with the
 * energy the updates processed so far credit. */
static int latch_to(struct radiant_profile_prov *p, uint64_t last, uint64_t at, uint8_t rule)
{
	uint64_t raw;

	walk_from(p, last);
	for (uint64_t n = p->next_n; n <= last; n++) {
		if (energy_raw(&p->mirror, NULL, boundary(p, n), &raw) != 0) {
			p->fault = true;
			return -EIO;
		}
		latch(p, n, at, rule, raw);
	}
	return 0;
}

static int latch_crossed(struct radiant_profile_prov *p, uint64_t now, uint8_t rule)
{
	if (p->fault) {
		return -EIO;
	}
	return latch_to(p, tick_of(p, now), now, rule);
}

/* At most one bump per tick boundary (12.1.8): every change between B(k)
 * and B(k + 1) is one bump with first affected tick k + 1. The reference
 * dev_norm is the value at the last change a bump absorbs (R54). */
static void bump(struct radiant_profile_prov *p, uint64_t now)
{
	uint64_t k = tick_of(p, now);

	if (!p->bumped || p->bump_interval != k) {
		p->epoch++;
		p->first_affected = (uint32_t)(k + 1u);
		p->bump_interval = k;
		p->bumped = true;
	}
	p->epoch_ref = p->dev_norm;
}

/* 12.1.4: vouch bit 2 follows dev_norm against the manufacturer's limit,
 * and is left as it was while dev_norm is unavailable (R55). */
static void vouch_bit2(struct radiant_profile_prov *p)
{
	int d = p->dev_norm;

	if (d == RADIANT_PROFILE_PROV_DEV_NORM_NONE) {
		return;
	}
	if (d > RADIANT_PROFILE_PROV_DEV_NORM_LIMIT || d < -RADIANT_PROFILE_PROV_DEV_NORM_LIMIT) {
		p->f.vouch |= RADIANT_PROFILE_PROV_VOUCH_DEV_NORM;
	} else {
		p->f.vouch &= (uint8_t)~RADIANT_PROFILE_PROV_VOUCH_DEV_NORM;
	}
}

/* Ruling R109: the state in effect at a boundary is folded into the
 * history before a change overwrites it, so a value set before B(n) and
 * still in force at B(n) is in the fold of "since B(n)" too. */
static void fold_prior(struct radiant_profile_prov *p, uint64_t now)
{
	bins_fold(p, now);
}

static void changed(struct radiant_profile_prov *p, uint64_t now)
{
	bins_fold(p, now);
	if (p->stmt_valid) {
		hist_fold(&p->stmt, p->f.vouch, p->dev_norm);
	}
	if (p->hooks.state_changed != NULL) {
		p->hooks.state_changed(now, p->f.vouch, p->dev_norm, p->hooks.user);
	}
}

/* ── The manifest (12.1.5) ──────────────────────────────────────────────── */

static void manifest_put(const struct radiant_profile_prov *p, uint8_t vouch, uint8_t src,
			 uint32_t tick, uint32_t acc,
			 const uint8_t settings[RADIANT_PROFILE_PROV_SETTINGS_BYTES],
			 uint8_t out[RADIANT_PROFILE_PROV_MANIFEST_BYTES])
{
	memset(out, 0, RADIANT_PROFILE_PROV_MANIFEST_BYTES);
	out[RADIANT_PROFILE_PROV_MAN_CLASS] = p->cls;
	out[RADIANT_PROFILE_PROV_MAN_VOUCH] = vouch;
	out[RADIANT_PROFILE_PROV_MAN_SOURCE] = src;
	/* Offsets 3..10, the boot and statement counters, are the core's. */
	memcpy(out + RADIANT_PROFILE_PROV_MAN_FIRMWARE, p->firmware, sizeof(p->firmware));
	put_u32le(out + RADIANT_PROFILE_PROV_MAN_TICK, tick);
	put_u32le(out + RADIANT_PROFILE_PROV_MAN_ACC, acc);
	memcpy(out + RADIANT_PROFILE_PROV_MAN_SIBLING, p->sibling, sizeof(p->sibling));
	memcpy(out + RADIANT_PROFILE_PROV_MAN_SETTINGS, settings,
	       RADIANT_PROFILE_PROV_SETTINGS_BYTES);
	/* Offsets 50..53, the class tail, are reserved in every v1 class. */
}

/* ── Public ─────────────────────────────────────────────────────────────── */

int radiant_profile_prov_init(struct radiant_profile_prov *p,
			      const struct radiant_profile_prov_cfg *cfg,
			      const struct radiant_profile_energy *e)
{
	if (p == NULL || cfg == NULL || e == NULL) {
		return -EINVAL;
	}
	uint8_t tick_shift = cfg->one_second_ticks ? 15u : 16u;

	if ((cfg->vouch_floor & (uint8_t)~RADIANT_PROFILE_PROV_VOUCH_DEFINED) != 0u ||
	    !state_valid(cfg->cls, &cfg->fields, cfg->dev_norm, cfg->dev_norm,
			 cfg->vouch_floor) ||
	    cfg->update_period == 0u || cfg->update_period > (1u << tick_shift) ||
	    (cfg->cal_age_boot != RADIANT_PROFILE_PROV_CAL_AGE_NONE &&
	     ((cfg->cal_age_boot & RADIANT_PROFILE_PROV_CAL_AGE_BOOTS) == 0u ||
	      (cfg->cal_age_boot & 0x7FFFu) > RADIANT_PROFILE_PROV_CAL_AGE_MAX))) {
		return -EINVAL;
	}
	memset(p, 0, sizeof(*p));
	p->cls = cfg->cls;
	p->tick_shift = tick_shift;
	p->update_period = cfg->update_period;
	memcpy(p->firmware, cfg->firmware, sizeof(p->firmware));
	memcpy(p->sibling, cfg->sibling, sizeof(p->sibling));
	p->vouch_floor = cfg->vouch_floor;
	p->source_fixed = cfg->source_fixed;
	p->f = cfg->fields;
	p->dev_norm = cfg->dev_norm;
	/* The epoch starts at 0 with first affected tick 0 and the boot-time
	 * dev_norm as its reference. */
	p->epoch_ref = cfg->dev_norm;
	p->cal_age_boot = cfg->cal_age_boot;
	vouch_bit2(p);
	p->mirror = *e;
	p->mirror.before_update = NULL;
	p->mirror.before_update_user = NULL;
	for (uint8_t i = 0u; i < RADIANT_PROFILE_PROV_HIST_BINS; i++) {
		hist_init(&p->bins[i].h);
	}
	hist_init(&p->stmt);
	/* B(0) is the boot instant: latched at boot with energy 0, and no
	 * hook call (the model's boot latch raises nothing). */
	p->last.at = 0u;
	p->last.tick = 0u;
	p->last.energy = 0u;
	p->last.rule = RADIANT_PROFILE_PROV_RULE_BOOT;
	p->last.vouch = p->f.vouch;
	p->last.source_byte = (uint8_t)(p->f.source | (p->f.upstream << 4));
	record_at(p, 0u, p->last.settings);
	p->next_n = 1u;
	return 0;
}

void radiant_profile_prov_set_hooks(struct radiant_profile_prov *p,
				    const struct radiant_profile_prov_hooks *hooks)
{
	if (p == NULL) {
		return;
	}
	if (hooks == NULL) {
		memset(&p->hooks, 0, sizeof(p->hooks));
	} else {
		p->hooks = *hooks;
	}
}

int radiant_profile_prov_update(struct radiant_profile_prov *p,
				const struct radiant_profile_energy *e,
				const struct radiant_profile_energy_update *u,
				uint64_t now)
{
	uint64_t raw;

	if (p == NULL || e == NULL || u == NULL) {
		return -EINVAL;
	}
	if (p->fault) {
		return -EIO;
	}
	/* Point 1: every unlatched boundary at or before the end of the
	 * update's covered interval, before the update's own processing of
	 * anything else, the straddling update apportioned (exact E(B(n))) -
	 * the last RADIANT_PROFILE_PROV_LATCH_WALK of them after a long gap. */
	walk_from(p, tick_of(p, u->end));
	for (uint64_t n = p->next_n; boundary(p, n) <= u->end; n++) {
		if (energy_raw(e, u, boundary(p, n), &raw) != 0) {
			/* E(B(n)) refused: never latch (or sign, or MAC) a
			 * value that is not the accumulator at B(n). */
			p->fault = true;
			return -EIO;
		}
		latch(p, n, now, RADIANT_PROFILE_PROV_RULE_UPDATE, raw);
	}
	/* The accumulator as it will stand after this update, for the latches
	 * that come without one. The hook runs only for an update the
	 * accumulator accepts, so crediting it here cannot be refused. */
	p->mirror = *e;
	p->mirror.before_update = NULL;
	p->mirror.before_update_user = NULL;
	(void)radiant_profile_energy_update(&p->mirror, u);
	return 0;
}

void radiant_profile_prov_set_sessions_open(struct radiant_profile_prov *p, bool open)
{
	if (p != NULL) {
		p->sessions_open = open;
	}
}

void radiant_profile_prov_transmit(struct radiant_profile_prov *p, uint64_t now)
{
	uint64_t raw;

	if (p == NULL || !p->sessions_open || p->fault) {
		return;
	}
	/* Point 2: every crossed boundary whose B(n) + U has passed with no
	 * processed update covering it (one that had would have latched it),
	 * the last RADIANT_PROFILE_PROV_LATCH_WALK of them after a long gap. */
	if (now >= p->update_period) {
		walk_from(p, tick_of(p, now - p->update_period));
	}
	for (uint64_t n = p->next_n; n <= tick_of(p, now); n++) {
		if (now < boundary(p, n) + p->update_period) {
			break;
		}
		if (energy_raw(&p->mirror, NULL, boundary(p, n), &raw) != 0) {
			p->fault = true;
			return;
		}
		latch(p, n, now, RADIANT_PROFILE_PROV_RULE_TRANSMIT, raw);
	}
}

int radiant_profile_prov_manifest(struct radiant_profile_prov *p, uint64_t now,
				  uint8_t out[RADIANT_PROFILE_PROV_MANIFEST_BYTES],
				  uint64_t *wait_until)
{
	const struct radiant_profile_prov_latched *lt;
	uint64_t last;
	uint64_t wait;

	if (p == NULL || out == NULL) {
		return -EINVAL;
	}
	if (p->fault) {
		return -EIO;
	}
	last = tick_of(p, now);
	if (p->next_n <= last) {
		/* Point 3: every crossed boundary but the last now ... */
		if (latch_to(p, last - 1u, now, RADIANT_PROFILE_PROV_RULE_SIGN) != 0) {
			return -EIO;
		}
		/* ... and the last once its covering update has latched it, or
		 * min(U, 1 s) after it with the energy so far: never as late as
		 * the next boundary. */
		wait = (p->update_period < RADIANT_PROFILE_PROV_SIGN_WAIT_MAX)
			       ? p->update_period : RADIANT_PROFILE_PROV_SIGN_WAIT_MAX;
		if (now < boundary(p, last) + wait) {
			if (wait_until != NULL) {
			*wait_until = boundary(p, last) + wait;
			}
			return -EAGAIN;
		}
		if (latch_to(p, last, now, RADIANT_PROFILE_PROV_RULE_SIGN) != 0) {
			return -EIO;
		}
	}
	/* Every value as of the last tick latched before signing (12.1.6). */
	lt = &p->last;
	manifest_put(p, lt->vouch, lt->source_byte, lt->tick, lt->energy, lt->settings, out);
	/* R72: an opening statement's "since open" runs from this tick. */
	hist_init(&p->stmt);
	hist_fold(&p->stmt, lt->vouch, (int8_t)lt->settings[RADIANT_PROFILE_PROV_SET_DEV_NORM]);
	bins_fold_all(p, &p->stmt);
	p->stmt_valid = true;
	return 0;
}

static bool fields_equal(const struct radiant_profile_prov_fields *a,
			 const struct radiant_profile_prov_fields *b)
{
	return a->reported_kind == b->reported_kind && a->left_gain == b->left_gain &&
	       a->right_gain == b->right_gain && a->crank_length == b->crank_length &&
	       a->field_status == b->field_status &&
	       a->auto_zero_supported == b->auto_zero_supported &&
	       a->auto_zero_on == b->auto_zero_on && a->cal_method == b->cal_method &&
	       a->cal_over_air == b->cal_over_air &&
	       a->dev_norm_threshold == b->dev_norm_threshold && a->vouch == b->vouch &&
	       a->source == b->source && a->upstream == b->upstream;
}

int radiant_profile_prov_change(struct radiant_profile_prov *p, uint64_t now,
				const struct radiant_profile_prov_fields *val,
				uint32_t mask)
{
	struct radiant_profile_prov_fields f;

	if (p == NULL || val == NULL) {
		return -EINVAL;
	}
	f = p->f;
	if (mask & RADIANT_PROFILE_PROV_F_KIND)      { f.reported_kind = val->reported_kind; }
	if (mask & RADIANT_PROFILE_PROV_F_LGAIN)     { f.left_gain = val->left_gain; }
	if (mask & RADIANT_PROFILE_PROV_F_RGAIN)     { f.right_gain = val->right_gain; }
	if (mask & RADIANT_PROFILE_PROV_F_CRANK)     { f.crank_length = val->crank_length; }
	if (mask & RADIANT_PROFILE_PROV_F_STATUS)    { f.field_status = val->field_status; }
	if (mask & RADIANT_PROFILE_PROV_F_AZ_SUP)    { f.auto_zero_supported = val->auto_zero_supported; }
	if (mask & RADIANT_PROFILE_PROV_F_AZ_ON)     { f.auto_zero_on = val->auto_zero_on; }
	if (mask & RADIANT_PROFILE_PROV_F_CAL_METH)  { f.cal_method = val->cal_method; }
	if (mask & RADIANT_PROFILE_PROV_F_CAL_AIR)   { f.cal_over_air = val->cal_over_air; }
	if (mask & RADIANT_PROFILE_PROV_F_THRESHOLD) { f.dev_norm_threshold = val->dev_norm_threshold; }
	if (mask & RADIANT_PROFILE_PROV_F_VOUCH)     { f.vouch = val->vouch; }
	if (mask & RADIANT_PROFILE_PROV_F_SOURCE)    { f.source = val->source; }
	if (mask & RADIANT_PROFILE_PROV_F_UPSTREAM)  { f.upstream = val->upstream; }
	if (fields_equal(&f, &p->f)) {
		return 0; /* nothing changes: nothing to latch or bump */
	}
	if (p->source_fixed && (f.source != p->f.source || f.upstream != p->f.upstream)) {
		return -EPERM; /* R107: no change moves a fixed source */
	}
	if (!state_valid(p->cls, &f, p->dev_norm, p->epoch_ref, p->vouch_floor)) {
		return -EINVAL;
	}
	/* Point 4: latch first, then apply at once (never delayed), then
	 * bump (epoch rule 1). */
	if (latch_crossed(p, now, RADIANT_PROFILE_PROV_RULE_SETTINGS) != 0) {
		return -EIO;
	}
	fold_prior(p, now);
	p->f = f;
	vouch_bit2(p);
	bump(p, now);
	changed(p, now);
	return 1;
}

int radiant_profile_prov_calibrate(struct radiant_profile_prov *p, uint64_t now,
				   uint8_t method, bool over_air)
{
	/* A triggered calibration has a method: 0 is "none or unknown". */
	if (p == NULL || method == RADIANT_PROFILE_PROV_CAL_NONE ||
	    method > RADIANT_PROFILE_PROV_CAL_AUTOMATIC) {
		return -EINVAL;
	}
	if (p->cal_this_boot && now >= p->cal_at &&
	    now - p->cal_at < RADIANT_PROFILE_PROV_CAL_REPEAT) {
		/* R77: answered with the stored result; nothing performed. */
		return -EALREADY;
	}
	if (latch_crossed(p, now, RADIANT_PROFILE_PROV_RULE_SETTINGS) != 0) {
		return -EIO;
	}
	fold_prior(p, now);
	p->f.cal_method = method;
	p->f.cal_over_air = over_air ? 1u : 0u;
	p->cal_this_boot = true;
	p->cal_tick = tick_of(p, now);
	p->cal_at = now;
	bump(p, now); /* epoch rule 2 */
	changed(p, now);
	return 0;
}

static bool dev_norm_bumps(const struct radiant_profile_prov *p, int8_t v)
{
	int  ref = p->epoch_ref;
	int  move;
	bool old_none = (p->dev_norm == RADIANT_PROFILE_PROV_DEV_NORM_NONE);
	bool new_none = (v == RADIANT_PROFILE_PROV_DEV_NORM_NONE);
	uint8_t bit2;

	if (old_none != new_none) {
		return true;  /* rule 4 */
	}
	if (new_none) {
		return false; /* a sentinel never enters the arithmetic */
	}
	bit2 = (v > RADIANT_PROFILE_PROV_DEV_NORM_LIMIT || v < -RADIANT_PROFILE_PROV_DEV_NORM_LIMIT)
		       ? RADIANT_PROFILE_PROV_VOUCH_DEV_NORM : 0u;
	if (bit2 != (p->f.vouch & RADIANT_PROFILE_PROV_VOUCH_DEV_NORM)) {
		return true;  /* rule 1, through vouch bit 2 */
	}
	if (ref == RADIANT_PROFILE_PROV_DEV_NORM_NONE) {
		return false;
	}
	/* Rule 5: from the reference, in 16 bits (-64 to +64 is 128). */
	move = (int)v - ref;
	if (move < 0) {
		move = -move;
	}
	return move > (int)p->f.dev_norm_threshold;
}

int radiant_profile_prov_dev_norm(struct radiant_profile_prov *p, uint64_t now, int8_t value)
{
	if (p == NULL) {
		return -EINVAL;
	}
	if (p->cls == RADIANT_PROFILE_PROV_CLASS_TREADMILL &&
	    value != RADIANT_PROFILE_PROV_DEV_NORM_NONE) {
		return -EINVAL;
	}
	if (dev_norm_bumps(p, value)) {
		if (latch_crossed(p, now, RADIANT_PROFILE_PROV_RULE_SETTINGS) != 0) {
			return -EIO;
		}
		fold_prior(p, now);
		p->dev_norm = value;
		vouch_bit2(p);
		bump(p, now);
	} else {
		/* Drift inside the threshold latches nothing (R54); the value
		 * it replaces is folded first (R109). */
		fold_prior(p, now);
		p->dev_norm = value;
	}
	changed(p, now);
	return 0;
}

void radiant_profile_prov_settings_event(struct radiant_profile_prov *p, uint64_t now)
{
	if (p == NULL || latch_crossed(p, now, RADIANT_PROFILE_PROV_RULE_SETTINGS) != 0) {
		return;
	}
	bump(p, now);
	changed(p, now);
}

int radiant_profile_prov_close(struct radiant_profile_prov *p, uint64_t now,
			       uint8_t man[RADIANT_PROFILE_PROV_MANIFEST_BYTES],
			       uint32_t *device_time, uint32_t *acc)
{
	uint8_t  rec[RADIANT_PROFILE_PROV_SETTINGS_BYTES];
	uint64_t raw;
	uint64_t n;

	if (p == NULL || man == NULL || device_time == NULL || acc == NULL) {
		return -EINVAL;
	}
	n = tick_of(p, now);
	/* Every crossed boundary, with no wait, then E(now) from the updates
	 * processed so far: a later update falls after the close. */
	if (latch_crossed(p, now, RADIANT_PROFILE_PROV_RULE_CLOSE) != 0) {
		return -EIO;
	}
	if (energy_raw(&p->mirror, NULL, now, &raw) != 0) {
		p->fault = true;
		return -EIO;
	}
	record_at(p, n, rec);
	*acc = (uint32_t)(raw / RADIANT_PROFILE_ENERGY_HZ);
	*device_time = (uint32_t)(now >> 9);
	manifest_put(p, p->f.vouch, (uint8_t)(p->f.source | (p->f.upstream << 4)), (uint32_t)n,
		     *acc, rec, man);
	return 0;
}

bool radiant_profile_prov_statement_hist(const struct radiant_profile_prov *p,
					 struct radiant_profile_prov_hist *out)
{
	if (out == NULL) {
		return false;
	}
	if (p == NULL || !p->stmt_valid) {
		memset(out, 0, sizeof(*out));
		return false;
	}
	*out = p->stmt;
	hist_fold(out, p->f.vouch, p->dev_norm);
	return true;
}

void radiant_profile_prov_latch_hist(const struct radiant_profile_prov *p,
				     struct radiant_profile_prov_hist *out)
{
	if (out == NULL) {
		return;
	}
	hist_init(out);
	if (p == NULL) {
		return;
	}
	bins_fold_all(p, out);
	hist_fold(out, p->f.vouch, p->dev_norm);
}

const struct radiant_profile_prov_latched *
radiant_profile_prov_last(const struct radiant_profile_prov *p)
{
	return (p != NULL) ? &p->last : NULL;
}

#endif /* CONFIG_RADIANT_SEC_PROVENANCE */
