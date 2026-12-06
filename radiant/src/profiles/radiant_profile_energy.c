/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_profile_energy.c - the one energy accumulator a power device keeps.
 *
 * Provenance: docs/radiant-provenance-spec.md 12.1.8 ("Energy", "E(X)"), this
 * project's own written specification. See the header. No sdk-ant source was
 * consulted and nothing here derives from libant.a.
 *
 * No cryptography in this file; no call to radiant_sec; no kernel header.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_profile_energy.h>

void radiant_profile_energy_init(struct radiant_profile_energy *e)
{
	if (e != NULL) {
		memset(e, 0, sizeof(*e));
	}
}

int radiant_profile_energy_start(struct radiant_profile_energy *e, uint64_t now)
{
	if (e == NULL) {
		return -EINVAL;
	}
	if (e->started) {
		return -EALREADY;
	}
	e->last_start = now;
	e->last_end = now;
	e->last_power_w = 0u;
	e->floor_end = now;
	e->started = true;
	return 0;
}

int radiant_profile_energy_update(struct radiant_profile_energy *e,
				  const struct radiant_profile_energy_update *u)
{
	uint64_t start;

	/* dt == 0 is a zero-length update: it credits nothing but is still an
	 * update (tools/ant_provenance_model.py's EnergyModel accepts it too). */
	if (e == NULL || u == NULL || (uint64_t)u->dt > u->end) {
		return -EINVAL;
	}
	start = u->end - u->dt;
	if (e->started && start < e->floor_end) {
		/* Overlaps the last update (a zero-length one included):
		 * crediting it would count the overlap twice, and the device
		 * model refuses it too. Nothing moves, legacy pair included. */
		return -ERANGE;
	}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
	/* 12.1.8 latch point 1: before this update's own processing of
	 * anything else. */
	if (e->before_update != NULL) {
		e->before_update(e, u, e->before_update_user);
	}
#endif

	if (u->dt == 0u) {
		/* A zero-length update credits nothing, so nothing that is
		 * derived from energy moves either: not the legacy pair (which
		 * would otherwise count an event with no energy behind it and
		 * drift from the signed stream) and not the remembered last
		 * interval E(X) apportions. It can still be a clock start. */
		if (!e->started) {
			e->last_start = u->end;
			e->last_end = u->end;
			e->last_power_w = 0u;
			e->started = true;
		}
		e->floor_end = u->end;
		e->updates++;
		return 0;
	}

	/* The one place energy advances. 16 x 32 bits fits 48. */
	e->acc += (uint64_t)u->power_w * (uint64_t)u->dt;
	e->last_start = start;
	e->last_end = u->end;
	e->last_power_w = u->power_w;
	e->floor_end = u->end;
	e->started = true;

	/* And the legacy pair, from the same update. */
	e->event_count++;                                     /* wraps, meant to */
	e->acc_power_w = (uint16_t)(e->acc_power_w + u->power_w); /* likewise */
	e->updates++;
	return 0;
}

int radiant_profile_energy_periodic(struct radiant_profile_energy *e, uint16_t power_w,
				    uint64_t now)
{
	struct radiant_profile_energy_update u;
	uint64_t                             dt;

	if (e == NULL) {
		return -EINVAL;
	}
	if (!e->started) {
		return -ENODATA;
	}
	if (now <= e->floor_end) {
		return -EINVAL;
	}
	dt = now - e->floor_end;
	if (dt > UINT32_MAX) {
		/* Over 36 hours since the last update: not a periodic update. */
		return -ERANGE;
	}
	u.end = now;
	u.dt = (uint32_t)dt;
	u.power_w = power_w;
	return radiant_profile_energy_update(e, &u);
}

uint32_t radiant_profile_energy_joules(const struct radiant_profile_energy *e)
{
	if (e == NULL) {
		return 0u;
	}
	return (uint32_t)(e->acc / RADIANT_PROFILE_ENERGY_HZ);
}

int radiant_profile_energy_at(const struct radiant_profile_energy *e,
			      const struct radiant_profile_energy_update *pending,
			      uint64_t x, uint64_t *acc_out)
{
	uint64_t acc;

	if (e == NULL || acc_out == NULL) {
		return -EINVAL;
	}
	if (pending != NULL && (uint64_t)pending->dt > pending->end) {
		return -EINVAL;
	}

	acc = e->acc;

	/* The last processed update: only its part at or before x. */
	if (x < e->last_end) {
		if (x < e->last_start) {
			/* Inside an earlier interval this accumulator no longer
			 * remembers. No value is written: anything here would be
			 * a ceiling, and a caller that used it would over-credit
			 * the interval before X. */
			return -ERANGE;
		}
		acc -= (uint64_t)e->last_power_w * (e->last_end - x);
	}

	/* The update in hand, not yet credited. */
	if (pending != NULL) {
		uint64_t start = pending->end - pending->dt;

		if (x > start) {
			uint64_t to = (x < pending->end) ? x : pending->end;

			acc += (uint64_t)pending->power_w * (to - start);
		}
	}

	*acc_out = acc;
	return 0;
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
void radiant_profile_energy_set_hook(struct radiant_profile_energy *e,
				     radiant_profile_energy_hook_t hook, void *user)
{
	if (e != NULL) {
		e->before_update = hook;
		e->before_update_user = (hook != NULL) ? user : NULL;
	}
}
#endif
