/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_hal_shared.h - rules of the radio HAL that more than one backend
 * applies, written once.
 *
 * Provenance: clean-room. Moved out of radiant_radio_nrf.c and
 * radiant_radio_cc26xx.c, which had a copy each; the rules are
 * radiant_radio_hal.h's.
 *
 * Only what must be the same on every backend. Register access, timing
 * constants, calibration and the order of an interrupt's work stay in the
 * backend. Pure functions over plain data, so
 * radiant/tests/src/test_hal_shared.c checks them on any board.
 */

#ifndef RADIANT_HAL_SHARED_H_
#define RADIANT_HAL_SHARED_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <radiant/radiant_diag.h>
#include <radiant/radiant_radio_hal.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The next operation id, from the backend's counter (which starts at 1).
 * 0 means "no operation" (HAL), so the wrap skips it.
 */
static inline uint32_t radiant_hal_op_id_next(uint32_t *next)
{
	const uint32_t id = (*next)++;

	if (*next == 0u) {
		*next = 1u;
	}
	return id;
}

/*
 * The refusals that depend on the request alone, with the codes of
 * radiant_radio_hal.h ("Which code for which refusal"). A backend calls these
 * first, before its state, the arbiter or a register, and checks for itself what
 * only it knows: formats, addresses and arm floors. The two bare-metal ports
 * (radiant/port) have smaller checks of their own, to keep their size.
 */

/* No format at all, or a fixed-length one with no body. */
static inline bool radiant_hal_fmt_malformed(const struct radiant_pkt_format *fmt)
{
	return fmt == NULL ||
	       (fmt->len_mode == RADIANT_LEN_FIXED && fmt->body_len == 0u);
}

/* max_filters and max_window_us (0: unbounded) are the backend's capabilities. */
static inline int radiant_hal_check_rx(const struct radiant_rx_req *req,
				       uint8_t max_filters, uint32_t max_window_us)
{
	if (req == NULL || req->filters == NULL || req->n_filters == 0u ||
	    radiant_hal_fmt_malformed(req->fmt) || req->t_close < req->t_open ||
	    req->t_close == RADIANT_TIME_NEVER ||   /* covers t_open too */
	    req->rf_index > RADIANT_RF_INDEX_MAX) {
		return RADIANT_RADIO_EINVAL;
	}
	if (req->n_filters > max_filters ||
	    (max_window_us != 0u &&
	     req->t_close - req->t_open > (radiant_time_t)max_window_us)) {
		return RADIANT_RADIO_ENOTSUP;
	}
	return RADIANT_RADIO_OK_RC;
}

/*
 * A transmit carries its own address, never an inherited one, so its length
 * must be the format's. So must a fixed-length body's.
 */
static inline int radiant_hal_check_tx(const struct radiant_tx_req *req)
{
	if (req == NULL || req->body == NULL ||
	    radiant_hal_fmt_malformed(req->fmt) ||
	    req->rf_index > RADIANT_RF_INDEX_MAX ||
	    req->addr_len != req->fmt->addr_len ||
	    (req->fmt->len_mode == RADIANT_LEN_FIXED &&
	     req->body_len != req->fmt->body_len) ||
	    req->t_sync_at == RADIANT_TIME_NEVER) {
		return RADIANT_RADIO_EINVAL;
	}
	return RADIANT_RADIO_OK_RC;
}

/* A receive window at least this long gives way to the arbiter's other users. */
#define RADIANT_HAL_ELASTIC_US 10000u

/*
 * Does this window give way (a scan chunk), or is it a tracked window that must
 * have its air? By length alone (ADR 0013): tracked windows are under a
 * millisecond, scan chunks run tens of milliseconds. Where the scheduler books
 * air it marks a scan chunk RADIANT_RX_ELASTIC, so that one squeezed into a
 * short gap is not taken for a tracked window. t_close must not be before
 * t_open.
 */
static inline bool radiant_hal_rx_gives_way(const struct radiant_rx_req *req)
{
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
	if ((req->flags & RADIANT_RX_ELASTIC) != 0u) {
		return true;
	}
#endif
	return (req->t_close - req->t_open) >= RADIANT_HAL_ELASTIC_US;
}

/*
 * Is the power setting `cand` a better answer to a request for `want` dBm than
 * `best`? The nearest wins and a tie goes to the higher (struct
 * radiant_tx_power). Over a whole table, in any order, that also clamps a
 * request past either end to that end.
 */
static inline bool radiant_hal_dbm_nearer(int want, int cand, int best)
{
	const int dc = (cand > want) ? cand - want : want - cand;
	const int db = (best > want) ? best - want : want - best;

	return dc < db || (dc == db && cand > best);
}

/* ---- The 0xF7 counters both backends keep the same way (radiant_diag.h) ---- */

/* Page 9 fields 5-7. Starts with arm_slack_min_us = RADIANT_DIAG_NO_SAMPLE. */
struct radiant_hal_diag_arm {
	uint32_t pass_to_arm_max_us;
	uint32_t arm_slack_min_us;
	uint32_t early_etime;
};

/*
 * At a backend's early ETIME check: `now` is that check's clock read, `at` the
 * instant checked and `lead` what it must be ahead of `now` by. `stamp` is
 * radiant_diag_pass_now, or 0 for an arm no scheduler pass is making. A refused
 * arm counts in field 7 and never in field 6, so field 6 is never negative.
 */
static inline void radiant_hal_diag_arm(struct radiant_hal_diag_arm *d,
					radiant_time_t now, radiant_time_t at,
					uint32_t lead, uint32_t stamp)
{
	const radiant_time_t floor = now + (radiant_time_t)lead;

	if (stamp != 0u) {
		/* Low 32 bits of the radio clock: a pass-to-arm span is far
		 * below the 71-minute wrap, so the unsigned difference is it. */
		const uint32_t us = (uint32_t)now - stamp;

		if (us > d->pass_to_arm_max_us) {
			d->pass_to_arm_max_us = us;
		}
	}
	if (at < floor) {
		d->early_etime++;
	} else {
		const uint64_t slack = at - floor;
		const uint32_t s32 = (slack > RADIANT_DIAG_NO_SAMPLE - 1u)
					     ? RADIANT_DIAG_NO_SAMPLE - 1u : (uint32_t)slack;

		if (s32 < d->arm_slack_min_us) {
			d->arm_slack_min_us = s32;
		}
	}
}

/* Page 3 fields 2-4: one of them for every receive window that ends. */
struct radiant_hal_diag_term {
	uint32_t ok, empty, error;
};

/* `heard`: the window heard a frame, and then counts as OK however it ended. */
static inline void radiant_hal_diag_term(struct radiant_hal_diag_term *t, bool heard,
					 enum radiant_radio_status status)
{
	if (heard) {
		t->ok++;
	} else if (status == RADIANT_RADIO_STATUS_TIMEOUT) {
		t->empty++;
	} else {
		t->error++;
	}
}

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_HAL_SHARED_H_ */
