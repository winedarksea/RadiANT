/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_search.c - wildcard search: the sweep, the seen cache, and scan mode.
 *
 * Provenance: clean-room. Written from radiant/include/radiant/radiant_search.h (which
 * carries the reasoning), docs/ant-radio-link.md, docs/evidence/spike-a-results.md and
 * docs/evidence/spike-b-results.md for the measured search configuration, the noise
 * floor of a three-byte matcher and the RXMATCH recovery of devnum_lo, and from
 * the free ANT Message Protocol and Usage Rev 5.1 (D00000652) for the wildcard
 * channel-ID convention and the 25 s default search timeout. Nothing here
 * derives from sdk-ant, from libant.a, from disassembly of any binary, or from
 * any ANT+ device profile document. See
 * docs/decisions.md#adr-0002.
 *
 * The header carries the design argument. This file is deliberately dull;
 * the three places where it is not are build_set() (the only place a filter
 * address is constructed, via radiant_frame_addr()), handle_ok() (devnum_lo
 * comes from filter_lo[filter_index] and nowhere else), and
 * radiant_search_on_rx() (CRC_FAIL is counted and dropped).
 *
 * NO REGISTER ARITHMETIC ANYWHERE: the BALEN < 4 packing rule is a backend's
 * problem, solved once in radiant_frame.h's radiant_addr_pack_leading() /
 * radiant_addr_pack_trailing(). This module speaks on-air byte order only.
 */

#include <string.h>

#include <radiant/radiant_search.h>

#include <radiant/radiant_event.h> /* radiant_event_crit_enter/exit() */
#include <radiant/radiant_frame.h>
#include <radiant/radiant_radio_hal.h>
#include <radiant/radiant_sched.h> /* RADIANT_SCHED_ARMED_STALE_US */

/* ---------------------------------------------------------------------------
 * Small helpers
 * ---------------------------------------------------------------------------
 */

static bool inst_ok(const struct radiant_search *s)
{
	return s != NULL && s->inited;
}

/* ANT's wildcard convention: zero is "any" [rev5.1]. Device type is compared
 * with the pairing bit masked off - a sensor in pairing mode sets that bit,
 * and a search that stopped matching the moment the user pressed pairing
 * would be a memorable bug. The raw byte still reaches the caller. */
static bool id_match(const struct radiant_search_id_filter *want,
		     const struct radiant_channel_id *id)
{
	if (want->device_number != 0u && want->device_number != id->device_number) {
		return false;
	}
	if (want->device_type != 0u &&
	    (uint8_t)(want->device_type & RADIANT_DEVICE_TYPE_MASK) !=
		    (uint8_t)(id->device_type & RADIANT_DEVICE_TYPE_MASK)) {
		return false;
	}
	if (want->trans_type != 0u && want->trans_type != id->trans_type) {
		return false;
	}
	return true;
}

static bool seen_live(const struct radiant_search *s, const struct radiant_search_seen *e,
		      radiant_time_t now)
{
	if (!e->valid) {
		return false;
	}
	/* Written as "now is not yet past the expiry" rather than
	 * "now - t_seen < lifetime" so a now BEFORE t_seen (a test can produce
	 * this, a real timebase cannot) keeps the entry instead of wrapping the
	 * subtraction into a huge positive number. */
	return now <= e->t_seen + (radiant_time_t)s->cfg.seen_lifetime_us;
}

/* May this channel acquire this device? NULL permit means yes, so a caller
 * that never set one sees exactly the behaviour from before it existed. Called
 * from the offer loop (radio interrupt) and from radiant_search_begin()
 * (thread); see struct radiant_search_cbs. */
static bool chan_permits(const struct radiant_search *s, uint8_t channel,
			 const struct radiant_channel_id *id)
{
	return s->cbs.permit == NULL || s->cbs.permit(channel, id, s->user);
}

static bool seen_find(const struct radiant_search *s,
		      const struct radiant_search_id_filter *want, radiant_time_t now,
		      bool filtered, uint8_t channel, uint8_t rf_plus1,
		      const uint8_t *addr, struct radiant_channel_id *out);
static void seen_note_full(struct radiant_search *s, const struct radiant_channel_id *id,
			   radiant_time_t now, uint8_t rf_index, const uint8_t *addr);

/* ---------------------------------------------------------------------------
 * Network addresses (CONFIG_RADIANT_SEARCH_MULTI_ADDR, ADR 0029). The sweep
 * is on one address at a time, cfg.net_addr; a channel belongs to the lane of
 * the address it searches. Without the option every channel is on the one
 * lane and all of this compiles away.
 * ---------------------------------------------------------------------------
 */
#if defined(CONFIG_RADIANT_SEARCH_MULTI_ADDR)
static bool addr_eq(const uint8_t *a, const uint8_t *b)
{
	return a[0] == b[0] && a[1] == b[1];
}

static const uint8_t *want_addr(const struct radiant_search *s,
				const struct radiant_search_id_filter *want)
{
	return want->has_addr ? want->net_addr : s->home_addr;
}

static bool chan_on_lane(const struct radiant_search *s,
			 const struct radiant_search_chan *ch)
{
	return addr_eq(want_addr(s, &ch->want), s->cfg.net_addr);
}
#define WANT_ADDR(s, want) want_addr((s), (want))
#define LANE_ADDR(s)       ((s)->cfg.net_addr)
#else
#define chan_on_lane(s, ch) (true)
#define WANT_ADDR(s, want)  ((const uint8_t *)NULL)
#define LANE_ADDR(s)        ((const uint8_t *)NULL)
#endif

/* ---------------------------------------------------------------------------
 * The sweep
 * ---------------------------------------------------------------------------
 */

/* Set k holds the n_filters consecutive devnum_lo values starting at
 * k * n_filters, consecutive rather than interleaved so "which set catches
 * device X" is a division - what the seen cache and a named-device search
 * need to jump the queue. The last set is short when n_filters doesn't
 * divide 256 (fine: a short window is legal, a duplicate filter is not). */

/*
 * The devnum_lo carried by filter j of set k. ORDINARILY consecutive, but a
 * backend may need two simultaneously-armed filters to differ by more than
 * one bit before its matcher can separate them (caps.min_filter_hamming_bits;
 * on a CC26x2 a one-bit gap receives nothing) - consecutive integers hand
 * such a part the worst pair every window.
 *
 * For the two-filter case: COMPLEMENT PAIRING, set k holds k and k ^ 0xFF -
 * eight bits apart, an involution so the 128 sets still partition all 256
 * values with no duplicate, and "which set catches X" stays arithmetic
 * (min(X, X ^ 0xFF)).
 *
 * Above two filters the constraint doesn't bind the same way (no involution
 * fixes a whole set at once) and no such backend exists, so this keeps the
 * consecutive layout and lets the backend's own arm_rx() reject what it
 * can't do, loudly rather than silently.
 */
static uint32_t set_filter_lo(const struct radiant_search *s, uint16_t set, uint8_t j)
{
	if (s->spread_pairs) {
		return (j == 0u) ? (uint32_t)set
				 : ((uint32_t)set ^ 0xFFu);
	}
	return (uint32_t)set * (uint32_t)s->n_filters + (uint32_t)j;
}

static void build_set(struct radiant_search *s, uint16_t set)
{
	uint8_t n = 0;

	for (uint8_t j = 0; j < s->n_filters; j++) {
		if (s->wildcard && j > 0u) {
			break;
		}
		struct radiant_channel_id id;
		uint8_t addr[RADIANT_FRAME_ADDR_MAX];
		uint32_t lo = set_filter_lo(s, set, j);
		int rc;

		if (lo >= RADIANT_SEARCH_LO_VALUES) {
			break;
		}

		memset(&id, 0, sizeof(id));
		id.device_number = (uint16_t)lo;

		rc = radiant_frame_addr(RADIANT_FRAME_CFG_SEARCH, s->cfg.net_addr, &id,
				    addr, sizeof(addr));
		if (rc != (int)RADIANT_FRAME_ADDR_LEN_SEARCH) {
			/* Unreachable: cfg is a compile-time constant and the
			 * buffer is max-sized. Skipping, not asserting, keeps a
			 * would-be silent duplicate filter out of the window. */
			continue;
		}

		memset(&s->filters[n], 0, sizeof(s->filters[n]));
		memcpy(s->filters[n].addr, addr, (size_t)rc);
		s->filters[n].addr_len = (uint8_t)rc;
		/* The last address byte is devnum_lo; a wildcard filter takes
		 * any value there (its 0x00 is ignored by the backend). */
		s->filters[n].wild_last = s->wildcard;
		s->filter_lo[n] = (uint8_t)lo;
		n++;
	}

	s->cur_set = set;
	s->cur_n_filters = n;
	s->set_valid = (n > 0u);
	s->set_dwell_us = 0u;
#if defined(CONFIG_RADIANT_SEARCH_COVERAGE)
	/* Also what a retune relies on: a move of frequency is always followed
	 * by select_next_set(), so phases heard on the old frequency cannot
	 * count as covered on the new one. */
	s->phase_mask = 0u;
#endif
}

/* Queue a set ahead of the round-robin cursor, for the frequency rf_plus1
 * (0 = any). Duplicates are dropped: two channels re-acquiring the same
 * sensor shouldn't make the sweep listen to that set twice while every other
 * set waits. False only when the queue is full and the set was not queued. */
static bool push_steer(struct radiant_search *s, uint16_t set, uint8_t rf_plus1,
		       const uint8_t *addr)
{
	if (set >= s->n_sets) {
		return true;
	}
	for (uint8_t i = 0; i < s->n_steer; i++) {
		if (s->steer[i] == set && s->steer_rf[i] == rf_plus1
#if defined(CONFIG_RADIANT_SEARCH_MULTI_ADDR)
		    && addr_eq(s->steer_addr[i], addr)
#endif
		) {
			return true;
		}
	}
	if (s->n_steer >= (uint8_t)RADIANT_SEARCH_STEER_ENTRIES) {
		return false;
	}
	s->steer[s->n_steer] = set;
	s->steer_rf[s->n_steer] = rf_plus1;
#if defined(CONFIG_RADIANT_SEARCH_MULTI_ADDR)
	memcpy(s->steer_addr[s->n_steer], addr, RADIANT_NET_ADDR_LEN);
#else
	(void)addr;
#endif
	s->n_steer++;
	return true;
}

/* Would a steer for rf_plus1 be heard on the frequency the sweep is on? */
static bool steer_rf_here(const struct radiant_search *s, uint8_t rf_plus1)
{
	return rf_plus1 == 0u || (uint8_t)(rf_plus1 - 1u) == s->cfg.rf_index;
}

/* Would steer entry i be heard where the sweep is: its frequency, and on a
 * multi-address build its address? */
static bool steer_here(const struct radiant_search *s, uint8_t i)
{
#if defined(CONFIG_RADIANT_SEARCH_MULTI_ADDR)
	if (!addr_eq(s->steer_addr[i], s->cfg.net_addr)) {
		return false;
	}
#endif
	return steer_rf_here(s, s->steer_rf[i]);
}

static void steer_drop(struct radiant_search *s, uint8_t i)
{
	/* n_steer is never above the array size (push_steer()); the second
	 * bound lets the compiler see it, also where the array has one entry. */
	for (; i + 1u < s->n_steer && i + 1u < RADIANT_SEARCH_STEER_ENTRIES; i++) {
		s->steer[i] = s->steer[i + 1u];
		s->steer_rf[i] = s->steer_rf[i + 1u];
#if defined(CONFIG_RADIANT_SEARCH_MULTI_ADDR)
		memcpy(s->steer_addr[i], s->steer_addr[i + 1u], RADIANT_NET_ADDR_LEN);
#endif
	}
	s->n_steer--;
}

/*
 * The revisit countdowns, ticked once per ROUND-ROBIN set only: a set picked
 * from the steer queue is itself a revisit (or a fresh steer), and counting it
 * would let one channel's revisits shorten another's gap. See
 * RADIANT_SEARCH_REVISIT_FIRST for the why.
 *
 * The round robin reaching the set naturally counts as a visit and restarts
 * the countdown without widening the gap. A due revisit is queued, not taken:
 * push_steer() dedups against other channels wanting the same set and is
 * bounded, and select_next_set() takes it on the next call. One that finds the
 * queue full stays due, with its gap unchanged, and is tried again after the
 * next round-robin set.
 *
 * cbs.permit is not asked here. steer_set was chosen by radiant_search_begin()
 * from a device permit had already accepted, and a set is not a device: it
 * holds n_filters devnum_lo values, so there is nothing to ask permit about.
 * If the answer changes after begin (the caller's list grew), a revisit costs
 * at most one dwell per sweep once backed off, and the offer loop still
 * withholds the device, so nothing is wrongly acquired.
 *
 * A channel declared on another frequency is skipped outright: a round-robin
 * set on this frequency is neither a visit to its set nor a missed one, so
 * its countdown does not move and its gap does not double while the sweep is
 * elsewhere.
 */
static void tick_revisits(struct radiant_search *s, uint16_t set)
{
	for (uint8_t c = 0; c < (uint8_t)RADIANT_SEARCH_MAX_CHANNELS; c++) {
		struct radiant_search_chan *ch = &s->chans[c];

		if (!ch->active || ch->mode != RADIANT_SEARCH_MODE_ACQUIRE ||
		    ch->steer_set == RADIANT_SEARCH_SETS_NONE) {
			continue;
		}
		if (!steer_rf_here(s, ch->rf_plus1) || !chan_on_lane(s, ch)) {
			continue;
		}
		if (ch->steer_set == set) {
			ch->revisit_left = ch->revisit_gap;
			continue;
		}
		if (ch->revisit_left > 0u) {
			ch->revisit_left--;
		}
		if (ch->revisit_left == 0u) {
			if (!push_steer(s, ch->steer_set, ch->rf_plus1,
					LANE_ADDR(s))) {
				continue;
			}
			if (ch->revisit_gap < s->n_sets) {
				ch->revisit_gap = (uint16_t)(ch->revisit_gap * 2u);
				if (ch->revisit_gap > s->n_sets) {
					ch->revisit_gap = s->n_sets;
				}
			}
			ch->revisit_left = ch->revisit_gap;
		}
	}
}

/*
 * The first steer this frequency can use, or none. Entries for another
 * frequency stay queued, in order, for when the sweep gets there; taking one
 * here would spend a dwell listening for a device on a frequency it is not
 * on. Every other entry for the same set that this visit also satisfies goes
 * with it, so an "any" steer and a same-frequency one cost one dwell, not two.
 */
static bool take_steer(struct radiant_search *s, uint16_t *set)
{
	uint8_t i;

	for (i = 0u; i < s->n_steer; i++) {
		if (steer_here(s, i)) {
			break;
		}
	}
	if (i == s->n_steer) {
		return false;
	}
	*set = s->steer[i];
	steer_drop(s, i);
	while (i < s->n_steer) {
		if (s->steer[i] == *set && steer_here(s, i)) {
			steer_drop(s, i);
		} else {
			i++;
		}
	}
	return true;
}

/*
 * The set to listen to at round-robin position pos when every channel heard
 * where the sweep is (its frequency and address) names its device, else
 * RADIANT_SEARCH_SETS_NONE. No other set can hold a wanted device, so the
 * channels take turns on theirs instead of a pass over all n_sets.
 *
 * Asked at every set boundary, so a wildcard that joins gets the full sweep
 * from the next dwell. Two channels on one set count as two turns. Meanwhile
 * the seen cache learns no other device, so such a wildcard may need up to a
 * full pass for a device it would otherwise have been steered to.
 */
static uint16_t named_set(const struct radiant_search *s, uint16_t pos)
{
	uint16_t sets[RADIANT_SEARCH_MAX_CHANNELS];
	uint16_t n = 0u;

	for (uint8_t c = 0; c < (uint8_t)RADIANT_SEARCH_MAX_CHANNELS; c++) {
		const struct radiant_search_chan *ch = &s->chans[c];

		if (!ch->active || !steer_rf_here(s, ch->rf_plus1) ||
		    !chan_on_lane(s, ch)) {
			continue;
		}
		if (ch->want.device_number == 0u) {
			return RADIANT_SEARCH_SETS_NONE;
		}
		sets[n++] = radiant_search_set_for_devnum(s, ch->want.device_number);
	}
	return (n == 0u) ? RADIANT_SEARCH_SETS_NONE : sets[pos % n];
}

static void select_next_set(struct radiant_search *s)
{
	uint16_t set;
	uint16_t named;
	bool steered = false;

	if (take_steer(s, &set)) {
		steered = true;
		RADIANT_COUNT(s->stats.cache_steers++);
	} else {
		set = s->next_set;
		named = named_set(s, set);
		/* The cursor runs its n_sets positions either way, so a pass
		 * is as long as before and each frequency and address keeps
		 * its share of the air. */
		s->next_set = (uint16_t)(s->next_set + 1u);
		if (s->next_set >= s->n_sets) {
			s->next_set = 0u;
			RADIANT_COUNT(s->stats.sweeps++);
			s->pass_done = true;
		}
		if (named != RADIANT_SEARCH_SETS_NONE) {
			/* Every dwell is a visit: nothing to revisit. */
			set = named;
		} else {
			tick_revisits(s, set);
		}
	}

	build_set(s, set);
	s->cur_from_cache = steered;
	RADIANT_COUNT(s->stats.sets_advanced++);
}

/* ---------------------------------------------------------------------------
 * Lifecycle
 * ---------------------------------------------------------------------------
 */

void radiant_search_cfg_default(struct radiant_search_cfg *cfg)
{
	if (cfg == NULL) {
		return;
	}
	memset(cfg, 0, sizeof(*cfg));
	cfg->net_addr[0] = RADIANT_NET_ADDR_ANT_PLUS_0;
	cfg->net_addr[1] = RADIANT_NET_ADDR_ANT_PLUS_1;
	cfg->rf_index = RADIANT_RF_INDEX_ANT_PLUS;
	cfg->dwell_us = RADIANT_SEARCH_DWELL_DEFAULT_US;
	cfg->seen_lifetime_us = RADIANT_SEARCH_SEEN_LIFETIME_US;
	cfg->min_rssi_dbm = 0;
	cfg->report_crc_fail = false;
}

int radiant_search_init(struct radiant_search *s, const struct radiant_search_cfg *cfg,
		    const struct radiant_search_cbs *cbs, void *user)
{
	const struct radiant_radio_caps *caps;
	const struct radiant_pkt_format *fmt;
	uint8_t nf;

	if (s == NULL || cfg == NULL) {
		return RADIANT_SEARCH_EINVAL;
	}
	if (cfg->rf_index > RADIANT_RF_INDEX_MAX || cfg->dwell_us == 0u ||
	    cfg->seen_lifetime_us == 0u) {
		return RADIANT_SEARCH_EINVAL;
	}

	/*
	 * DISCOVERY IS RADIANT_FRAME_CFG_SEARCH AND NOTHING ELSE, PERMANENTLY
	 * (ADR 0007): a long-range node is found by its 1 M descriptor or the
	 * sync handoff, never by sweeping the coded PHY.
	 *
	 * Reason: this module covers all 256 devnum_lo values in n_sets windows
	 * and is CERTAIN to find any transmitting device within one sweep
	 * (seven tests in test_search.c defend this). A second PHY would not
	 * add windows to that sweep, it would MULTIPLY it - every set listened
	 * to twice, doubling sweep time - and a frequency axis would multiply
	 * it again. So extension axes are announced in a descriptor heard on
	 * 1 M instead, and ADR 0005's merged RX window survives both without
	 * either touching discovery.
	 */
	fmt = radiant_frame_format(RADIANT_FRAME_CFG_SEARCH);
	if (fmt == NULL) {
		return RADIANT_SEARCH_EINVAL;
	}

	caps = radiant_radio_caps_get();
	if (caps == NULL || caps->max_filters == 0u) {
		return RADIANT_SEARCH_EINVAL;
	}
	/* A backend that cannot carry the search body cannot search: twelve
	 * bytes [devnum_hi][dtype][ttype][ctrl][d0..d7] is the whole of it. */
	if (caps->max_body_len < fmt->body_len) {
		return RADIANT_SEARCH_ENOTSUP;
	}

	nf = caps->max_filters;
	if (nf > (uint8_t)RADIANT_SEARCH_MAX_FILTERS) {
		nf = (uint8_t)RADIANT_SEARCH_MAX_FILTERS;
	}
	/* ADR 0022: the backend matches "any devnum_lo" with one wild_last
	 * filter, so a single set covers all 256 values. "Certain within one
	 * sweep" still holds, and more strongly: the sweep is one dwell, and a
	 * dwell is at least one period of the slowest profile. */
	if (caps->filter_wildcard_dev) {
		nf = 1u;
	}

	memset(s, 0, sizeof(*s));
	s->cfg = *cfg;
	if (cbs != NULL) {
		s->cbs = *cbs;
	}
	s->user = user;
	s->fmt = fmt;
	s->n_filters = nf;
	/* Complement pairing only where the backend asks for separation AND the
	 * window holds exactly two filters, the only width the involution
	 * covers. See set_filter_lo(). */
	s->wildcard = caps->filter_wildcard_dev;
	s->spread_pairs = !s->wildcard &&
			  (caps->min_filter_hamming_bits > 1u) && (nf == 2u);
	/* Coverage arithmetic, and must never become a constant: 8 filters ->
	 * 32 sets on nRF, 2 filters -> 128 sets on EFR32/RAIL, same expression.
	 * A wildcard backend is one set whatever its filter count. */
	s->n_sets = s->wildcard
			    ? 1u
			    : (uint16_t)((RADIANT_SEARCH_LO_VALUES + nf - 1u) / nf);
	s->home_rf = cfg->rf_index;
#if defined(CONFIG_RADIANT_SEARCH_MULTI_ADDR)
	memcpy(s->home_addr, cfg->net_addr, RADIANT_NET_ADDR_LEN);
#endif
	s->inited = true;

	return RADIANT_SEARCH_OK;
}

uint8_t radiant_search_filters_per_window(const struct radiant_search *s)
{
	return inst_ok(s) ? s->n_filters : 0u;
}

uint16_t radiant_search_sets(const struct radiant_search *s)
{
	return inst_ok(s) ? s->n_sets : 0u;
}

uint64_t radiant_search_sweep_us(const struct radiant_search *s)
{
	if (!inst_ok(s)) {
		return 0u;
	}
	return (uint64_t)s->n_sets * (uint64_t)s->cfg.dwell_us;
}

/* Dwell still owed to the selected set, or 0 if finished - the single
 * definition both radiant_search_set_complete() and
 * radiant_search_dwell_remaining() answer from. They MUST agree: the caller
 * keeps the request armed while set_complete() is false and sizes the next
 * chunk from dwell_remaining(), so disagreeing would arm chunks too short to
 * hear anything forever. See RADIANT_SEARCH_DWELL_EPSILON_US. */
static uint32_t dwell_owed(const struct radiant_search *s)
{
	uint32_t owed;

	if (s->set_dwell_us >= s->cfg.dwell_us) {
		return 0u;
	}
	owed = s->cfg.dwell_us - s->set_dwell_us;

	/* A residue too small to be worth arming is not owed at all: the set
	 * has had its coverage and the next one is waiting. */
	return (owed < RADIANT_SEARCH_DWELL_EPSILON_US) ? 0u : owed;
}

bool radiant_search_set_complete(const struct radiant_search *s)
{
	if (!inst_ok(s)) {
		return true;
	}
	/* No set selected yet is "finished" for this purpose: nothing is worth
	 * keeping armed, and radiant_search_window() must run to choose one. */
	if (!s->set_valid) {
		return true;
	}
	return dwell_owed(s) == 0u;
}

uint32_t radiant_search_dwell_remaining(const struct radiant_search *s)
{
	if (!inst_ok(s) || !s->set_valid) {
		return 0u;
	}
	return dwell_owed(s);
}

uint16_t radiant_search_set_for_devnum(const struct radiant_search *s, uint16_t devnum)
{
	if (!inst_ok(s)) {
		return RADIANT_SEARCH_SETS_NONE;
	}
	if (s->wildcard) {
		return 0u;
	}
	if (s->spread_pairs) {
		uint8_t lo = (uint8_t)(devnum & 0xFFu);

		/* Complement pairing: set k holds k and k ^ 0xFF, so the set is
		 * whichever of the two is the lower. See set_filter_lo(). */
		return (uint16_t)((lo < 0x80u) ? lo : (uint8_t)(lo ^ 0xFFu));
	}
	return (uint16_t)((devnum & 0xFFu) / s->n_filters);
}

#if RADIANT_COUNTERS
const struct radiant_search_stats *radiant_search_get_stats(const struct radiant_search *s)
{
	return (s == NULL) ? NULL : &s->stats;
}
#endif

/* ---------------------------------------------------------------------------
 * Channels joining and leaving
 * ---------------------------------------------------------------------------
 */

static int begin_common(struct radiant_search *s, uint8_t channel,
			enum radiant_search_mode mode,
			const struct radiant_search_id_filter *want,
			radiant_time_t now, uint32_t timeout_us, uint8_t rf_plus1);

int radiant_search_begin(struct radiant_search *s, uint8_t channel,
		     enum radiant_search_mode mode,
		     const struct radiant_search_id_filter *want, radiant_time_t now,
		     uint32_t timeout_us)
{
	return begin_common(s, channel, mode, want, now, timeout_us, 0u);
}

int radiant_search_begin_rf(struct radiant_search *s, uint8_t channel,
			    enum radiant_search_mode mode,
			    const struct radiant_search_id_filter *want,
			    radiant_time_t now, uint32_t timeout_us,
			    uint8_t rf_index)
{
	if (rf_index > (uint8_t)RADIANT_RF_INDEX_MAX) {
		return RADIANT_SEARCH_EINVAL;
	}
	return begin_common(s, channel, mode, want, now, timeout_us,
			    (uint8_t)(rf_index + 1u));
}

static int begin_common(struct radiant_search *s, uint8_t channel,
			enum radiant_search_mode mode,
			const struct radiant_search_id_filter *want,
			radiant_time_t now, uint32_t timeout_us, uint8_t rf_plus1)
{
	struct radiant_search_chan *ch;
	struct radiant_search_chan  rec;
	uint16_t                    steer;
	unsigned int                key;

	if (!inst_ok(s) || want == NULL) {
		return RADIANT_SEARCH_EINVAL;
	}
	if (channel >= (uint8_t)RADIANT_SEARCH_MAX_CHANNELS) {
		return RADIANT_SEARCH_ENOSPC;
	}
	if (mode != RADIANT_SEARCH_MODE_ACQUIRE && mode != RADIANT_SEARCH_MODE_SCAN) {
		return RADIANT_SEARCH_EINVAL;
	}

	/* A NEW SESSION STARTS WITH NO PASS OWED. When nobody else is
	 * searching, any wrap flagged earlier belongs to a session that has
	 * ended, by whatever route it ended: radiant_search_end(), an
	 * acquisition in handle_ok(), or a timeout in radiant_search_tick().
	 * Left set, the first boundary of a mixed session would leave its
	 * first frequency at once instead of after a whole pass. Clearing it
	 * here, the one door every session comes in by, covers all three; the
	 * ENOENT clear in radiant_search_window() is not reachable through the
	 * API, which asks for no window while nobody searches. */
	{
		bool others = false;

		for (uint8_t c = 0; c < (uint8_t)RADIANT_SEARCH_MAX_CHANNELS; c++) {
			if (c != channel && s->chans[c].active) {
				others = true;
				break;
			}
		}
		if (!others) {
			s->pass_done = false;
		}
	}

	/*
	 * BUILT IN A LOCAL, PUBLISHED UNDER THE CRITICAL SECTION, active LAST
	 * (security review 2026-11-22, Low). handle_ok() reads the record from
	 * the radio interrupt, and a record that is active with its filter not
	 * yet written is a full-wildcard ACQUIRE: a frame landing in that window
	 * made a pinned channel acquire whatever device it was, or turned a
	 * scan channel into a tracker. Built in place, the record went live at
	 * its first store. Now the interrupt sees either the old record (none,
	 * or the one this call replaces) or the whole new one.
	 */
	memset(&rec, 0, sizeof(rec));
	rec.mode = mode;
	rec.rf_plus1 = rf_plus1;
	rec.want = *want;
	rec.deadline = (timeout_us == RADIANT_SEARCH_TIMEOUT_NONE)
			       ? RADIANT_TIME_NEVER
			       : now + (radiant_time_t)timeout_us;

	/* Jump the queue where we can - the whole reason re-acquisition is
	 * fast: either the channel named a device number (devnum_lo known
	 * outright) or the seen cache holds a matching device. Either way this
	 * only reorders the sweep; a wrong guess costs one dwell, which the
	 * round robin covers anyway.
	 *
	 * The cache hit must be one this channel is permitted to take. The
	 * most recent match is very often a device another channel already
	 * holds - it is in the cache precisely because it is being tracked -
	 * and steering to a device the offer loop will then withhold buys a
	 * dwell that cannot acquire, re-bought on every rebuild of the search.
	 * A named device number is steered to as asked: the caller named it. */
	rec.steer_set = RADIANT_SEARCH_SETS_NONE;
	if (want->device_number != 0u) {
		rec.steer_set = radiant_search_set_for_devnum(s, want->device_number);
	} else {
		struct radiant_channel_id hit;

		if (seen_find(s, want, now, true, channel, rf_plus1,
			      WANT_ADDR(s, want), &hit)) {
			rec.steer_set = radiant_search_set_for_devnum(s, hit.device_number);
		}
	}
	steer = rec.steer_set;

	/* And keep coming back, for ACQUIRE only: one steered dwell holds
	 * about one transmission, and a lossy link loses it about as often as
	 * not. SCAN never leaves the search, so it has nothing to come back
	 * for - and is what a host's wildcard background scan is. */
	if (mode != RADIANT_SEARCH_MODE_ACQUIRE) {
		rec.steer_set = RADIANT_SEARCH_SETS_NONE;
	}
	rec.revisit_gap = RADIANT_SEARCH_REVISIT_FIRST;
	rec.revisit_left = RADIANT_SEARCH_REVISIT_FIRST;

	ch = &s->chans[channel];
	key = radiant_event_crit_enter();
	rec.active = false;
	*ch = rec;
	ch->active = true;
	radiant_event_crit_exit(key);

	/* The steer queue is read only by radiant_search_window(), in thread
	 * context like this call, so it needs no critical section. */
	if (steer != RADIANT_SEARCH_SETS_NONE) {
		/* A full queue drops it: the sweep still reaches the set. */
		(void)push_steer(s, steer, rf_plus1, WANT_ADDR(s, want));
	}

	return RADIANT_SEARCH_OK;
}

int radiant_search_end(struct radiant_search *s, uint8_t channel)
{
	unsigned int key;

	if (!inst_ok(s)) {
		return RADIANT_SEARCH_EINVAL;
	}
	if (channel >= (uint8_t)RADIANT_SEARCH_MAX_CHANNELS) {
		return RADIANT_SEARCH_EINVAL;
	}
	/* Under the critical section, as radiant_search_begin() publishes: a
	 * memset seen half done from the radio interrupt is a record still
	 * active with its filter partly zeroed, which is a wider search than
	 * the channel asked for. */
	key = radiant_event_crit_enter();
	if (!s->chans[channel].active) {
		radiant_event_crit_exit(key);
		return RADIANT_SEARCH_ENOENT;
	}
	memset(&s->chans[channel], 0, sizeof(s->chans[channel]));
	radiant_event_crit_exit(key);
	return RADIANT_SEARCH_OK;
}

int radiant_search_set_min_rssi(struct radiant_search *s, uint8_t channel,
				int8_t dbm)
{
	unsigned int key;

	if (!inst_ok(s)) {
		return RADIANT_SEARCH_EINVAL;
	}
	if (channel >= (uint8_t)RADIANT_SEARCH_MAX_CHANNELS) {
		return RADIANT_SEARCH_EINVAL;
	}
	/* One byte, but under the critical section like every other change
	 * to a live record, so the caller can pair it atomically with its own
	 * state (radiant_ant_prox_search_set()). */
	key = radiant_event_crit_enter();
	if (!s->chans[channel].active) {
		radiant_event_crit_exit(key);
		return RADIANT_SEARCH_ENOENT;
	}
	s->chans[channel].want.min_rssi_dbm = dbm;
	radiant_event_crit_exit(key);
	return RADIANT_SEARCH_OK;
}

uint8_t radiant_search_rf_get(const struct radiant_search *s)
{
	return inst_ok(s) ? s->cfg.rf_index : 0u;
}

/*
 * Decide the sweep's frequency for the window about to be selected. Called
 * only with no window in flight and only at a set boundary, so it can neither
 * disturb an armed window nor cut a set's dwell short.
 *
 *  - No channel declared a frequency: return to the configured one.
 *  - Nobody declared the current frequency: this pass would be heard by no
 *    one, so move now to the lowest declared one.
 *  - Several frequencies declared and a pass has just completed: move to the
 *    next declared one above the current (wrapping), so each gets a whole
 *    pass in turn. Never mid-pass: one frequency per pass keeps "certain
 *    within one sweep" true for each of them.
 * A move parks the cursor of the frequency it leaves and resumes the one it
 * goes to (rf_cursor_swap()), so a frequency visited in pieces still has
 * every set covered within n_sets windows on it.
 */
/* Is steer entry i for the address the sweep is on? */
static bool steer_on_lane(const struct radiant_search *s, uint8_t i)
{
#if defined(CONFIG_RADIANT_SEARCH_MULTI_ADDR)
	return addr_eq(s->steer_addr[i], s->cfg.net_addr);
#else
	(void)s;
	(void)i;
	return true;
#endif
}

static bool rf_declared(const struct radiant_search *s, uint8_t rf_plus1)
{
	for (uint8_t c = 0; c < (uint8_t)RADIANT_SEARCH_MAX_CHANNELS; c++) {
		if (s->chans[c].active && s->chans[c].rf_plus1 == rf_plus1 &&
		    chan_on_lane(s, &s->chans[c])) {
			return true;
		}
	}
	return false;
}

static void rf_cursor_drop(struct radiant_search *s, uint8_t i)
{
	for (; i + 1u < (uint8_t)RADIANT_SEARCH_RF_CURSORS; i++) {
		s->rf_cursor[i] = s->rf_cursor[i + 1u];
	}
	s->rf_cursor[RADIANT_SEARCH_RF_CURSORS - 1u].rf_plus1 = 0u;
	s->rf_cursor[RADIANT_SEARCH_RF_CURSORS - 1u].next_set = 0u;
}

/*
 * Park next_set for the frequency being left and take up the target's.
 *
 * Only ever called at a set boundary (from retune_at_boundary()), so the
 * parked cursor always names a set not yet visited in that frequency's pass.
 * A cursor at 0 is a pass just finished (or never started) and is not worth
 * a slot. When the table is full the entry dropped is one for a frequency no
 * active channel declares, else the oldest; that frequency then starts its
 * next pass from set 0, as every frequency did before cursors were kept.
 * pass_done is not touched: it is still set when a resumed cursor wraps.
 */
static void rf_cursor_swap(struct radiant_search *s, uint8_t from_rf, uint8_t to_rf)
{
	uint8_t from = (uint8_t)(from_rf + 1u);
	uint8_t to = (uint8_t)(to_rf + 1u);
	uint16_t resume = 0u;
	uint8_t i;

	for (i = 0u; i < (uint8_t)RADIANT_SEARCH_RF_CURSORS; i++) {
		if (s->rf_cursor[i].rf_plus1 == to) {
			resume = s->rf_cursor[i].next_set;
			rf_cursor_drop(s, i);
			break;
		}
	}

	if (s->next_set != 0u && s->next_set < s->n_sets) {
		uint8_t free_at = (uint8_t)RADIANT_SEARCH_RF_CURSORS;

		for (i = 0u; i < (uint8_t)RADIANT_SEARCH_RF_CURSORS; i++) {
			if (s->rf_cursor[i].rf_plus1 == 0u) {
				free_at = i;
				break;
			}
		}
		if (free_at == (uint8_t)RADIANT_SEARCH_RF_CURSORS) {
			uint8_t victim = 0u; /* the oldest */

			for (i = 0u; i < (uint8_t)RADIANT_SEARCH_RF_CURSORS; i++) {
				if (!rf_declared(s, s->rf_cursor[i].rf_plus1)) {
					victim = i;
					break;
				}
			}
			rf_cursor_drop(s, victim);
			free_at = (uint8_t)(RADIANT_SEARCH_RF_CURSORS - 1u);
		}
		s->rf_cursor[free_at].rf_plus1 = from;
		s->rf_cursor[free_at].next_set = s->next_set;
	}

	s->next_set = (resume < s->n_sets) ? resume : 0u;
}

static void retune_at_boundary(struct radiant_search *s)
{
	int n = 0;
	int lowest = -1;
	int above = -1;
	bool cur_wanted = false;
	int target;
	uint8_t i = 0u;

	/* A steer for a frequency nobody declares any more will never be
	 * taken (take_steer() skips it everywhere else), so it goes: the queue
	 * stays bounded by what is still wanted. */
	while (i < s->n_steer) {
		if (s->steer_rf[i] != 0u && steer_on_lane(s, i) &&
		    !rf_declared(s, s->steer_rf[i])) {
			steer_drop(s, i);
		} else {
			i++;
		}
	}

	for (uint8_t c = 0; c < (uint8_t)RADIANT_SEARCH_MAX_CHANNELS; c++) {
		const struct radiant_search_chan *ch = &s->chans[c];
		bool dup = false;
		int rf;

		if (!ch->active || ch->rf_plus1 == 0u || !chan_on_lane(s, ch)) {
			continue;
		}
		rf = (int)ch->rf_plus1 - 1;
		for (uint8_t j = 0; j < c; j++) {
			if (s->chans[j].active && s->chans[j].rf_plus1 == ch->rf_plus1 &&
			    chan_on_lane(s, &s->chans[j])) {
				dup = true;
				break;
			}
		}
		if (dup) {
			continue;
		}
		n++;
		if (rf == (int)s->cfg.rf_index) {
			cur_wanted = true;
		}
		if (lowest < 0 || rf < lowest) {
			lowest = rf;
		}
		if (rf > (int)s->cfg.rf_index && (above < 0 || rf < above)) {
			above = rf;
		}
	}

	if (n == 0) {
		/* Nothing declared a frequency, so no pass decision is owed
		 * (the tail clears a wrap flagged now, so it cannot leak into a
		 * later mixed session). Go home: a sweep left on the frequency
		 * of a keyed search that has ended would be heard by none of
		 * the keyless searchers still running. */
		target = (int)s->home_rf;
	} else if (!cur_wanted) {
		target = lowest;
	} else if (n > 1 && s->pass_done) {
		target = (above >= 0) ? above : lowest;
	} else {
		s->pass_done = false;
		return;
	}

	s->pass_done = false;
	if (target != (int)s->cfg.rf_index) {
		rf_cursor_swap(s, s->cfg.rf_index, (uint8_t)target);
		s->cfg.rf_index = (uint8_t)target;
	}
}

#if defined(CONFIG_RADIANT_SEARCH_MULTI_ADDR)
/*
 * The distinct addresses active channels search on, at most
 * RADIANT_SEARCH_LANES of them: the primary first if anyone wants it, then in
 * channel order. A channel on an address past the cap hears nothing until one
 * frees up.
 */
static uint8_t lanes_wanted(const struct radiant_search *s,
			    uint8_t list[RADIANT_SEARCH_LANES][RADIANT_NET_ADDR_LEN])
{
	uint8_t n = 0u;

	for (uint8_t pass = 0u; pass < 2u; pass++) {
		for (uint8_t c = 0; c < (uint8_t)RADIANT_SEARCH_MAX_CHANNELS; c++) {
			const struct radiant_search_chan *ch = &s->chans[c];
			const uint8_t *a;
			bool dup = false;

			if (!ch->active) {
				continue;
			}
			a = want_addr(s, &ch->want);
			/* Pass 0 takes only the primary, so it is always first. */
			if ((pass == 0u) != addr_eq(a, s->home_addr)) {
				continue;
			}
			for (uint8_t k = 0u; k < n; k++) {
				if (addr_eq(list[k], a)) {
					dup = true;
					break;
				}
			}
			if (dup) {
				continue;
			}
			if (n == (uint8_t)RADIANT_SEARCH_LANES) {
				return n;
			}
			memcpy(list[n], a, RADIANT_NET_ADDR_LEN);
			n++;
		}
	}
	return n;
}

static bool addr_in(const uint8_t list[][RADIANT_NET_ADDR_LEN], uint8_t n,
		    const uint8_t *a)
{
	for (uint8_t k = 0u; k < n; k++) {
		if (addr_eq(list[k], a)) {
			return true;
		}
	}
	return false;
}

/*
 * Move the sweep to address `to` at a set boundary: park everything that is
 * per address (round-robin cursor, frequency and its parked cursors, the pass
 * flag) under the address being left, and take up `to`'s, or a fresh pass on
 * the home frequency if it has none. A parked address resumes its pass where
 * it left off, so every set of each address is still visited within n_sets of
 * that address's own sets, also when its searches stop and start again. When
 * the table is full the entry dropped is one nobody wants, else the first.
 */
static void lane_switch(struct radiant_search *s, const uint8_t *to,
			const uint8_t list[][RADIANT_NET_ADDR_LEN], uint8_t n)
{
	struct radiant_search_lane *park = NULL;
	uint8_t i;

	/* Where to park the address being left: its own old entry, a free one,
	 * or one nobody wants. Never `to`'s, which is about to be taken up. Every
	 * wanted address but the current fits in RADIANT_SEARCH_LANES - 1
	 * entries, so the search fails only when the address being left is
	 * itself unwanted, and then it is simply not parked. */
	for (i = 0u; i < (uint8_t)RADIANT_SEARCH_LANES; i++) {
		if (s->lanes[i].used && addr_eq(s->lanes[i].addr, s->cfg.net_addr)) {
			park = &s->lanes[i];
			break;
		}
	}
	for (i = 0u; park == NULL && i < (uint8_t)RADIANT_SEARCH_LANES; i++) {
		if (!s->lanes[i].used) {
			park = &s->lanes[i];
		}
	}
	for (i = 0u; park == NULL && i < (uint8_t)RADIANT_SEARCH_LANES; i++) {
		if (!addr_in(list, n, s->lanes[i].addr)) {
			park = &s->lanes[i];
		}
	}
	if (park != NULL) {
		park->used = true;
		memcpy(park->addr, s->cfg.net_addr, RADIANT_NET_ADDR_LEN);
		park->rf_index = s->cfg.rf_index;
		park->pass_done = s->pass_done;
		park->next_set = s->next_set;
		memcpy(park->rf_cursor, s->rf_cursor, sizeof(park->rf_cursor));
	}

	memcpy(s->cfg.net_addr, to, RADIANT_NET_ADDR_LEN);
	s->cfg.rf_index = s->home_rf;
	s->pass_done = false;
	s->next_set = 0u;
	memset(s->rf_cursor, 0, sizeof(s->rf_cursor));
	for (i = 0u; i < (uint8_t)RADIANT_SEARCH_LANES; i++) {
		struct radiant_search_lane *l = &s->lanes[i];

		if (l->used && l != park && addr_eq(l->addr, to)) {
			s->cfg.rf_index = l->rf_index;
			s->pass_done = l->pass_done;
			s->next_set = (l->next_set < s->n_sets) ? l->next_set : 0u;
			memcpy(s->rf_cursor, l->rf_cursor, sizeof(s->rf_cursor));
			memset(l, 0, sizeof(*l));
			break;
		}
	}
	RADIANT_COUNT(s->stats.lane_switches++);
}

/*
 * The address for the set about to be selected. Called only at a set boundary
 * with no window in flight, before retune_at_boundary() (which then decides
 * the frequency among that address's channels alone).
 *
 * One wanted address: the sweep goes there and stays, exactly as a
 * single-address sweep. Several: round robin, one set each, in list order
 * after the current one. Steers for an address nobody wants any more go.
 */
static void lane_rotate(struct radiant_search *s)
{
	uint8_t list[RADIANT_SEARCH_LANES][RADIANT_NET_ADDR_LEN];
	uint8_t n = lanes_wanted(s, list);
	uint8_t next = 0u;
	uint8_t i = 0u;

	if (n == 0u) {
		return;
	}
	while (i < s->n_steer) {
		if (!addr_in(list, n, s->steer_addr[i])) {
			steer_drop(s, i);
		} else {
			i++;
		}
	}
	/* The address after the current one; the current one itself if no set
	 * has run there yet (a fresh instance starts on the primary). */
	for (uint8_t k = 0u; k < n; k++) {
		if (addr_eq(list[k], s->cfg.net_addr)) {
			next = s->set_valid ? (uint8_t)((k + 1u) % n) : k;
			break;
		}
	}
	if (!addr_eq(list[next], s->cfg.net_addr)) {
		lane_switch(s, list[next], list, n);
	}
}
#endif /* CONFIG_RADIANT_SEARCH_MULTI_ADDR */

bool radiant_search_is_searching(const struct radiant_search *s, uint8_t channel)
{
	if (!inst_ok(s) || channel >= (uint8_t)RADIANT_SEARCH_MAX_CHANNELS) {
		return false;
	}
	return s->chans[channel].active;
}

uint8_t radiant_search_n_searching(const struct radiant_search *s)
{
	uint8_t n = 0;

	if (!inst_ok(s)) {
		return 0u;
	}
	for (uint8_t c = 0; c < (uint8_t)RADIANT_SEARCH_MAX_CHANNELS; c++) {
		if (s->chans[c].active) {
			n++;
		}
	}
	return n;
}

enum radiant_search_mode radiant_search_chan_mode(const struct radiant_search *s,
						 uint8_t channel)
{
	if (!inst_ok(s) || channel >= (uint8_t)RADIANT_SEARCH_MAX_CHANNELS ||
	    !s->chans[channel].active) {
		return RADIANT_SEARCH_MODE_ACQUIRE;
	}
	return s->chans[channel].mode;
}

/* ---------------------------------------------------------------------------
 * The pump
 * ---------------------------------------------------------------------------
 */

int radiant_search_window(struct radiant_search *s, radiant_time_t t_earliest,
		      struct radiant_search_window *out)
{
	uint32_t remaining;

	if (!inst_ok(s) || out == NULL) {
		return RADIANT_SEARCH_EINVAL;
	}
	if (s->op != 0u) {
		return RADIANT_SEARCH_ESTATE;
	}
	if (radiant_search_n_searching(s) == 0u) {
		/* Same: a pass that ended with nobody searching is not a pass a
		 * later session should rotate on. */
		s->pass_done = false;
		return RADIANT_SEARCH_ENOENT;
	}

	/* Advance only when the dwell is fully credited. A window the
	 * scheduler cut short to service a tracked channel leaves the same set
	 * selected for the remainder, so "certain within one sweep" survives
	 * fragmentation instead of degrading into "likely". */
	if (!s->set_valid || dwell_owed(s) == 0u) {
#if defined(CONFIG_RADIANT_SEARCH_COVERAGE)
		/* The set just finished: did its credit touch every phase? */
		if (s->set_valid && s->phase_mask != UINT32_MAX) {
			RADIANT_COUNT(s->stats.sets_advanced_uncovered++);
		}
#endif
#if defined(CONFIG_RADIANT_SEARCH_MULTI_ADDR)
		lane_rotate(s);
#endif
		retune_at_boundary(s);
		select_next_set(s);
	}
	if (!s->set_valid) {
		return RADIANT_SEARCH_EINVAL;
	}

	remaining = s->cfg.dwell_us - s->set_dwell_us;

	memset(out, 0, sizeof(*out));
	out->fmt = s->fmt;
	out->rf_index = s->cfg.rf_index;
	out->filters = s->filters;
	out->n_filters = s->cur_n_filters;
	out->t_open = t_earliest;
	out->t_close = t_earliest + (radiant_time_t)remaining;
	/* RADIANT_RX_STOP_ON_FIRST is never set: more than one master may
	 * transmit inside one search window, and stopping at the first would
	 * cost every other searching channel the rest of the dwell. */
	out->flags = s->cfg.report_crc_fail ? RADIANT_RX_REPORT_CRC_FAIL : 0u;
	out->set_index = s->cur_set;
	out->from_cache = s->cur_from_cache;

	RADIANT_COUNT(s->stats.windows++);
	return RADIANT_SEARCH_OK;
}

void radiant_search_armed(struct radiant_search *s, uint32_t op, radiant_time_t t_open,
		      radiant_time_t t_close)
{
	if (!inst_ok(s)) {
		return;
	}
	s->op = op;
	s->t_open = t_open;
	s->t_close = t_close;
}

void radiant_search_arm_failed(struct radiant_search *s)
{
	if (!inst_ok(s)) {
		return;
	}
	s->op = 0u;
}

bool radiant_search_owns_op(const struct radiant_search *s, uint32_t op)
{
	return inst_ok(s) && op != 0u && s->op == op;
}

/*
 * A CRC-valid frame. The two facts this function exists to get right are both
 * about where a byte came from.
 */
static void handle_ok(struct radiant_search *s, const struct radiant_rx_event *evt,
		      uint8_t filter_index)
{
	struct radiant_frame_wire w;
	struct radiant_frame f;
	struct radiant_channel_id lo_id;
	struct radiant_search_result r;
	int rc;
	bool acquire_claimed = false;
#if defined(CONFIG_RADIANT_SEARCH_PHASE_DIAG)
	int diag_claim = -1;
	uint8_t diag_nact = 0u;
	uint8_t diag_nmatch = 0u;
#endif

	/* FACT ONE: filter_index indexes the filter array WE supplied, so
	 * devnum_lo comes from looking up our own table, never parsed from the
	 * body - the low byte was consumed by the hardware matcher. Spike B
	 * confirmed this by putting the real device in slot 5 and decoys in
	 * the other seven; RXMATCH read 5 on all 750 CRC-valid frames. */
	if (filter_index >= s->cur_n_filters) {
		RADIANT_COUNT(s->stats.bad_filter_index++);
		return;
	}
	if (s->cfg.min_rssi_dbm != 0 && evt->has_rssi &&
	    evt->rssi_dbm < s->cfg.min_rssi_dbm) {
		RADIANT_COUNT(s->stats.rssi_rejected++);
		return;
	}
	if (evt->body == NULL || evt->body_len > (uint8_t)RADIANT_FRAME_BODY_MAX) {
		RADIANT_COUNT(s->stats.decode_failed++);
		return;
	}

	/* ...except under a wildcard filter (ADR 0022), where the hardware
	 * matched only the bytes before devnum_lo and the backend reports the
	 * byte it received in its place. The CRC covered it, so on an OK frame
	 * it is as trustworthy as the table lookup. */
	memset(&lo_id, 0, sizeof(lo_id));
	lo_id.device_number = s->filters[filter_index].wild_last
				      ? evt->wild_value
				      : s->filter_lo[filter_index];

	memset(&w, 0, sizeof(w));
	rc = radiant_frame_addr(RADIANT_FRAME_CFG_SEARCH, s->cfg.net_addr, &lo_id, w.addr,
			    sizeof(w.addr));
	if (rc != (int)RADIANT_FRAME_ADDR_LEN_SEARCH) {
		RADIANT_COUNT(s->stats.decode_failed++);
		return;
	}
	w.addr_len = (uint8_t)rc;
	memcpy(w.body, evt->body, evt->body_len);
	w.body_len = evt->body_len;
	w.crc = 0u;

	/* FACT TWO: RADIANT_FRAME_TRUSTED_CRC is not a shortcut. STATUS_OK
	 * means the CRC was verified (hardware or software, same semantics)
	 * and the received CRC bytes never reach the core, so w.crc has
	 * nothing to check against. */
	rc = radiant_frame_decode(RADIANT_FRAME_CFG_SEARCH, &w, RADIANT_FRAME_TRUSTED_CRC, &f);
	if (rc != RADIANT_FRAME_OK) {
		RADIANT_COUNT(s->stats.decode_failed++);
		return;
	}

	RADIANT_COUNT(s->stats.frames_ok++);
	seen_note_full(s, &f.id, evt->t_sync, s->cfg.rf_index, LANE_ADDR(s));
#if defined(CONFIG_RADIANT_SEARCH_PHASE_DIAG)
	for (uint8_t c = 0; c < (uint8_t)RADIANT_SEARCH_MAX_CHANNELS; c++) {
		if (s->chans[c].active) {
			diag_nact++;
			if (id_match(&s->chans[c].want, &f.id)) {
				diag_nmatch++;
			}
		}
	}
#endif

	memset(&r, 0, sizeof(r));
	r.id = f.id;
	r.frame = f;
	r.t_sync = evt->t_sync;
	r.t_sync_exact = evt->t_sync_exact;
	r.has_rssi = evt->has_rssi;
	r.rssi_dbm = evt->rssi_dbm;
	r.set_index = s->cur_set;
	r.filter_index = filter_index;
	r.from_cache = s->cur_from_cache;

	/*
	 * One sweep serves every searching channel: the channel ID is offered
	 * in software to all of them, which is why eight simultaneous searches
	 * take one sweep, not eight.
	 *
	 * Offering to every match is right for SCAN but wrong for ACQUIRE:
	 * several wildcard ACQUIRE channels would otherwise all claim the same
	 * device off one frame. So one frame claims at most one ACQUIRE
	 * channel (first match in channel order) and every matching SCAN
	 * channel, as before.
	 *
	 * permit is asked BEFORE the claim is taken and before the channel's
	 * record is cleared. A device a channel turns down then costs nothing:
	 * the next wildcard ACQUIRE channel that would accept it still gets
	 * this frame, and the refusing channel stays in the search with its
	 * place intact. Refusing later, in acquired(), would do neither.
	 */
	for (uint8_t c = 0; c < (uint8_t)RADIANT_SEARCH_MAX_CHANNELS; c++) {
		struct radiant_search_chan *ch = &s->chans[c];

		if (!ch->active || !id_match(&ch->want, &f.id)) {
			continue;
		}
		/* Heard on a network address this channel is not on: a frame on
		 * address X never satisfies a channel on Y. */
		if (!chan_on_lane(s, ch)) {
			continue;
		}
		/* Heard on a frequency this channel is not on. */
		if (ch->rf_plus1 != 0u &&
		    (uint8_t)(ch->rf_plus1 - 1u) != s->cfg.rf_index) {
			continue;
		}
		/* An ACQUIRE claim anchors the channel's slot clock on this
		 * frame, so only a slot opener may make it. A slave reply or an
		 * ACK sits 2.19 ms into the master's period and an in-slot burst
		 * packet a burst step past it; claiming on one puts the channel
		 * off the grid, and posts that frame to the host as its first
		 * broadcast. The slot bit alone is not enough: 0x2A/0x4A/0x6A
		 * carry it with no master's message kind
		 * (radiant_ctrl_is_master_opener()). Skipped before the claim
		 * and the permit call, so a non-opener spends neither. SCAN
		 * reports every frame. Known gap: a retried burst packet 0 still
		 * carries the opener bit (radiant_ctrl_is_slot_opener()). */
		if (ch->mode == RADIANT_SEARCH_MODE_ACQUIRE &&
		    !radiant_ctrl_is_master_opener(f.ctrl_byte)) {
			RADIANT_COUNT(s->stats.non_opener_skipped++);
			continue;
		}
		if (ch->mode == RADIANT_SEARCH_MODE_ACQUIRE && acquire_claimed) {
			continue;
		}
		/* Proximity search: too weak, or no RSSI to judge by (fail
		 * closed), and this channel is not offered the frame. Before the
		 * claim, so the next ACQUIRE channel may still take it. */
		if (ch->mode == RADIANT_SEARCH_MODE_ACQUIRE && ch->want.min_rssi_dbm != 0 &&
		    (!evt->has_rssi || evt->rssi_dbm < ch->want.min_rssi_dbm)) {
			RADIANT_COUNT(s->stats.prox_rejected++);
			continue;
		}
		if (!chan_permits(s, c, &f.id)) {
			RADIANT_COUNT(s->stats.permit_rejected++);
			continue;
		}
#if defined(CONFIG_RADIANT_SEARCH_PAST_UNANSWERED)
		if (ch->mode == RADIANT_SEARCH_MODE_ACQUIRE && s->cbs.takes != NULL &&
		    !s->cbs.takes(c, &r, s->user)) {
			continue;
		}
#endif
		if (ch->mode == RADIANT_SEARCH_MODE_ACQUIRE) {
			acquire_claimed = true;
		}
		if (s->cbs.acquired != NULL) {
			s->cbs.acquired(c, &r, s->user);
		}
		if (ch->mode == RADIANT_SEARCH_MODE_ACQUIRE) {
			memset(ch, 0, sizeof(*ch));
			RADIANT_COUNT(s->stats.acquired++);
			if (r.from_cache) {
				RADIANT_COUNT(s->stats.cache_acquires++);
			}
		} else {
			RADIANT_COUNT(s->stats.scan_reports++);
		}
#if defined(CONFIG_RADIANT_SEARCH_PHASE_DIAG)
		diag_claim = (int)c;
#endif
	}
	RADIANT_SEARCH_PHASE_DIAG_FRAME(&f.id, evt->t_sync, diag_claim, diag_nact,
					diag_nmatch, (uint8_t)s->cur_set);
}

/* Does this event belong to the window we have in flight?
 * RADIANT_SEARCH_OP_EXTERNAL means the scheduler merged our request with
 * others' and already routed the event to us, so there's no op id to
 * compare. Everything else is the plain HAL case. */
static bool op_matches(const struct radiant_search *s, uint32_t op)
{
	if (s->op == 0u) {
		return false;
	}
	if (s->op == RADIANT_SEARCH_OP_EXTERNAL) {
		return true;
	}
	return op == s->op;
}

#if defined(CONFIG_RADIANT_SEARCH_COVERAGE)
/* Which phase bin an instant falls in, of RADIANT_SEARCH_COVERAGE_BINS. */
static uint32_t coverage_bin(radiant_time_t t)
{
	uint32_t ph = (uint32_t)(t % RADIANT_SEARCH_COVERAGE_PERIOD_US);

	return (uint32_t)(((uint64_t)ph * RADIANT_SEARCH_COVERAGE_BINS) /
			  RADIANT_SEARCH_COVERAGE_PERIOD_US);
}

/*
 * Mark the phases that credited listening [t_open, end) touched.
 *
 * A bin is marked if listening touched any of it, not only when it was all
 * listened through: a merely fragmented dwell has short gaps from the
 * ordinary arming lead, and a bin straddling one must not read as a hole. So
 * a gap shorter than a bin is invisible here; a deaf band of two bins or more
 * always leaves a bin unmarked, which is what the ADR 0018 bands are.
 *
 * A chunk reclaimed by the scheduler's A9-3 never gets here: it heard
 * nothing and radiant_search_on_done() credits it nothing. See
 * chunk_was_reclaimed().
 */
static void coverage_note(struct radiant_search *s, radiant_time_t end)
{
	if ((end - s->t_open) >= RADIANT_SEARCH_COVERAGE_PERIOD_US) {
		s->phase_mask = UINT32_MAX;
		return;
	}
	/* At most 34 steps, and only on a coverage build. */
	for (radiant_time_t t = s->t_open; t < end;
	     t += RADIANT_SEARCH_COVERAGE_PERIOD_US / RADIANT_SEARCH_COVERAGE_BINS) {
		s->phase_mask |= 1u << coverage_bin(t);
	}
	s->phase_mask |= 1u << coverage_bin(end - 1u);
}
#endif /* CONFIG_RADIANT_SEARCH_COVERAGE */

static void on_event(struct radiant_search *s, const struct radiant_rx_event *evt,
		     uint8_t filter_index)
{
	switch (evt->status) {
	case RADIANT_RADIO_STATUS_OK:
		handle_ok(s, evt, filter_index);
		break;

	case RADIANT_RADIO_STATUS_CRC_FAIL:
		/* THE MOST IMPORTANT THREE LINES IN THIS MODULE: a three-byte
		 * address matcher fires on noise several times a second
		 * (Spike B measured 19-27 per 15 s window, transmitter off,
		 * real signal ~70 dB above them). Counted and dropped - it's
		 * evidence about the noise floor and nothing else; ranking on
		 * match count instead would acquire a device number out of
		 * thermal noise within seconds. */
		RADIANT_COUNT(s->stats.crc_fail++);
		break;

	case RADIANT_RADIO_STATUS_TIMEOUT:
		/* The window closed on schedule: credit the dwell. */
		radiant_search_on_done(s, true, true, evt->t_sync);
		break;

	case RADIANT_RADIO_STATUS_ABORTED:
	case RADIANT_RADIO_STATUS_FAILED:
	case RADIANT_RADIO_STATUS_DENIED:
	default:
		/* Credit nothing, deliberately. DENIED needs no arm of its own:
		 * a window the arbiter refused didn't listen for a
		 * microsecond, so zero is exact, not conservative
		 * (radiant_api.c's scheduler path reaches the same conclusion
		 * via ran=false, credited=false). This is the direct-HAL
		 * search - nothing competes for the radio here, so the
		 * starvation that makes partial credit necessary can't arise
		 * without a scheduler taking the radio away. */
		radiant_search_on_done(s, false, false, 0u);
		break;
	}
}

void radiant_search_on_rx(struct radiant_search *s, const struct radiant_rx_event *evt)
{
	if (!inst_ok(s) || evt == NULL) {
		return;
	}
	if (!op_matches(s, evt->op)) {
		/* The race the op id exists for: a frame already in the pipeline
		 * when the scheduler aborted the window arrives after we moved
		 * on. Counted, never acted on. */
		RADIANT_COUNT(s->stats.late_events++);
		return;
	}
	on_event(s, evt, evt->filter_index);
}

void radiant_search_on_rx_indexed(struct radiant_search *s, const struct radiant_rx_event *evt,
			      uint8_t filter_index)
{
	if (!inst_ok(s) || evt == NULL) {
		return;
	}
	if (!op_matches(s, evt->op)) {
		RADIANT_COUNT(s->stats.late_events++);
		return;
	}
	on_event(s, evt, filter_index);
}

/*
 * A chunk the scheduler's A9-3 reclaimed: the backend lost the operation, so
 * it heard nothing, yet it is reported as opened and cut short, which the
 * credit path below would clamp to t_close and credit as a whole listen.
 * Recognised by being reported more than the reclaim distance past its own
 * end, which no displaced chunk ever is: a displaced chunk is torn down
 * before its close, and the terminal it would have had in place of that
 * abort arrives within milliseconds of the close.
 *
 * Crediting it nothing cannot hold a set: A9-3 fires only after a backend has
 * held a lost operation for more than RADIANT_SCHED_ARMED_STALE_US, so a set
 * is never fed reclaims alone at a rate that matters, and every real listen
 * in between is still credited.
 */
static bool chunk_was_reclaimed(const struct radiant_search *s, bool ran_to_close,
				bool opened, radiant_time_t ended_at)
{
	return !ran_to_close && opened &&
	       ended_at > s->t_close + RADIANT_SCHED_ARMED_STALE_US;
}

void radiant_search_on_done(struct radiant_search *s, bool ran_to_close,
			bool opened, radiant_time_t ended_at)
{
	radiant_time_t end;

	if (!inst_ok(s) || s->op == 0u) {
		return;
	}

	/* Heard nothing: no dwell, no coverage, and not real listening, so the
	 * denial run is not reset either. */
	if (chunk_was_reclaimed(s, ran_to_close, opened, ended_at)) {
		RADIANT_COUNT(s->stats.reclaimed_chunks++);
		s->op = 0u;
		return;
	}

	/* Credit the time actually spent listening on this set. A window that
	 * never opened credits nothing (crediting it would skip a set); a
	 * window cut short credits what it really listened to, clamped into
	 * the window it was given so a caller reporting the wrong instant
	 * can't over-credit and skip coverage. Crediting the cut-short case
	 * keeps the sweep moving while a tracked channel owns most of the
	 * radio; see the contract in the header. */
	if (s->t_close > s->t_open) {
		if (ran_to_close) {
			end = s->t_close;
		} else if (opened) {
			end = (ended_at > s->t_close) ? s->t_close : ended_at;
		} else {
			end = s->t_open;
		}

		if (end > s->t_open) {
			uint64_t listened = (uint64_t)(end - s->t_open);
			uint64_t total = (uint64_t)s->set_dwell_us + listened;

			s->set_dwell_us = (total > (uint64_t)UINT32_MAX)
						  ? UINT32_MAX
						  : (uint32_t)total;
#if defined(CONFIG_RADIANT_SEARCH_COVERAGE)
			coverage_note(s, end);
#endif
#if defined(CONFIG_RADIANT_SEARCH_DENIAL_ESCAPE)
			/* THE ONLY PLACE REAL LISTENING IS CREDITED, so the
			 * only place the denial run can honestly be reset. A
			 * sweep that is merely slow - denied often but still
			 * getting air in between - therefore never escapes,
			 * which is the point: the escape is for the set that
			 * gets nothing, not for the set that gets less. */
			s->denied_run = 0u;
#endif
		}
	}

	s->op = 0u;
}

void radiant_search_tick(struct radiant_search *s, radiant_time_t now)
{
	if (!inst_ok(s)) {
		return;
	}

	for (uint8_t i = 0; i < (uint8_t)RADIANT_SEARCH_SEEN_ENTRIES; i++) {
		if (s->seen[i].valid && !seen_live(s, &s->seen[i], now)) {
			memset(&s->seen[i], 0, sizeof(s->seen[i]));
		}
	}

	for (uint8_t c = 0; c < (uint8_t)RADIANT_SEARCH_MAX_CHANNELS; c++) {
		struct radiant_search_chan *ch = &s->chans[c];

		if (!ch->active || ch->deadline == RADIANT_TIME_NEVER) {
			continue;
		}
		if (now < ch->deadline) {
			continue;
		}
		memset(ch, 0, sizeof(*ch));
		RADIANT_COUNT(s->stats.timeouts++);
		if (s->cbs.timeout != NULL) {
			s->cbs.timeout(c, s->user);
		}
	}
}

#if defined(CONFIG_RADIANT_SEARCH_DENIAL_ESCAPE)
/*
 * THE BOUNDED-DENIAL ESCAPE. Called once per refused window, from
 * radiant_search_note_denied() and nowhere else.
 *
 * WHY IT CANNOT SPIN, in full, because "bounded" is the entire claim:
 *
 *  1. Nothing here arms, re-arms or requests anything. It is a pure state
 *     update on a report of something that has already happened. The rate of
 *     denials is set by the arbiter and the arming authority, not by this
 *     function, so it cannot feed itself.
 *  2. denied_run only reaches RUN once per RUN calls (it is zeroed on every
 *     escape), so at most one quantum is credited per RUN denials.
 *  3. Every escape adds a STRICTLY POSITIVE quantum to set_dwell_us - the
 *     floor of 1 below is what makes that true for every legal dwell_us, not
 *     just the sane ones - and nothing but build_set() ever lowers
 *     set_dwell_us. So the sequence of set_dwell_us values across escapes on
 *     one set is strictly increasing.
 *  4. dwell_owed() returns 0 once set_dwell_us > cfg.dwell_us - EPSILON, and
 *     by (3) that threshold is reached in at most
 *     ceil(cfg.dwell_us / quantum) escapes: 8 at the shift of 3, hence 8*RUN
 *     = 64 denials at the default run length. (For cfg.dwell_us below
 *     EPSILON, dwell_owed() is already 0 at zero credit and no escape is ever
 *     needed - see dwell_owed().)
 *  5. At that point radiant_search_set_complete() is true, so the arming
 *     authority drops the slot and the pump calls radiant_search_window(),
 *     which calls select_next_set() -> build_set(), which zeroes
 *     set_dwell_us. A DIFFERENT set is now selected, and the argument starts
 *     over on it. There is no state in which the same set can be escaped
 *     from twice without the sweep having moved.
 *
 * Note (5) is why this credits a quantum instead of advancing the cursor: the
 * advance is done by the code that already knows about the steer queue and
 * the seen cache. Doing it here would work and would silently cost fast
 * re-acquisition exactly when the arbiter is busy, which is when it matters.
 */
static void denial_escape(struct radiant_search *s)
{
	uint32_t quantum;
	uint64_t total;

	/* No set selected: radiant_search_window() has not run, there is
	 * nothing to credit, and the run is not advanced either - a denial
	 * with no set selected cost the sweep no coverage. */
	if (!s->set_valid) {
		return;
	}

	if (s->denied_run < UINT8_MAX) {
		s->denied_run++;
	}
	if (s->denied_run < RADIANT_SEARCH_DENIAL_ESCAPE_RUN) {
		return;
	}

	quantum = s->cfg.dwell_us >> RADIANT_SEARCH_DENIAL_ESCAPE_SHIFT;
	if (quantum == 0u) {
		/* Only reachable for a dwell under eight microseconds, which
		 * dwell_owed() already calls finished. Kept anyway: point (3)
		 * of the argument above is "strictly positive", and a
		 * zero-quantum escape would be an infinite loop that no test
		 * with a realistic dwell could ever reach. */
		quantum = 1u;
	}

	total = (uint64_t)s->set_dwell_us + (uint64_t)quantum;
	s->set_dwell_us = (total > (uint64_t)UINT32_MAX) ? UINT32_MAX
							 : (uint32_t)total;
	s->denied_run = 0u;
	RADIANT_COUNT(s->stats.denial_escapes++);
}
#endif /* CONFIG_RADIANT_SEARCH_DENIAL_ESCAPE */

void radiant_search_note_denied(struct radiant_search *s, uint32_t window_us)
{
	if (!inst_ok(s) || window_us == 0u) {
		return;
	}

#if defined(CONFIG_RADIANT_SEARCH_DENIAL_ESCAPE)
	denial_escape(s);
#endif

	for (uint8_t c = 0u; c < (uint8_t)RADIANT_SEARCH_MAX_CHANNELS; c++) {
		struct radiant_search_chan *ch = &s->chans[c];

		if (!ch->active || ch->deadline == RADIANT_TIME_NEVER) {
			continue;
		}
		/* Saturate rather than wrap: an overflowed deadline would
		 * expire the channel on the very next tick, the opposite of
		 * what the extension is for. */
		if ((radiant_time_t)(ch->deadline + window_us) < ch->deadline) {
			ch->deadline = RADIANT_TIME_NEVER - 1u;
		} else {
			ch->deadline += (radiant_time_t)window_us;
		}
	}
}

/* ---------------------------------------------------------------------------
 * The seen cache: sixteen entries, sixty seconds. Re-acquiring a sensor that
 * dropped behind a rider's body in ~250 ms instead of ~4 s is a difference a
 * rider notices.
 * ---------------------------------------------------------------------------
 */

static bool same_device(const struct radiant_channel_id *a, const struct radiant_channel_id *b)
{
	return a->device_number == b->device_number &&
	       (uint8_t)(a->device_type & RADIANT_DEVICE_TYPE_MASK) ==
		       (uint8_t)(b->device_type & RADIANT_DEVICE_TYPE_MASK) &&
	       a->trans_type == b->trans_type;
}

void radiant_search_seen_note(struct radiant_search *s, const struct radiant_channel_id *id,
			  radiant_time_t now)
{
	if (!inst_ok(s)) {
		return;
	}
	radiant_search_seen_note_rf(s, id, now, s->cfg.rf_index);
}

void radiant_search_seen_note_rf(struct radiant_search *s,
				 const struct radiant_channel_id *id,
				 radiant_time_t now, uint8_t rf_index)
{
	if (!inst_ok(s) || id == NULL) {
		return;
	}
#if defined(CONFIG_RADIANT_SEARCH_MULTI_ADDR)
	seen_note_full(s, id, now, rf_index, s->home_addr);
#else
	seen_note_full(s, id, now, rf_index, NULL);
#endif
}

#if defined(CONFIG_RADIANT_SEARCH_MULTI_ADDR)
void radiant_search_seen_note_addr(struct radiant_search *s,
				   const struct radiant_channel_id *id,
				   radiant_time_t now, uint8_t rf_index,
				   const uint8_t addr[RADIANT_NET_ADDR_LEN])
{
	if (!inst_ok(s) || id == NULL || addr == NULL) {
		return;
	}
	seen_note_full(s, id, now, rf_index, addr);
}
#endif

static void seen_note_full(struct radiant_search *s, const struct radiant_channel_id *id,
			   radiant_time_t now, uint8_t rf_index, const uint8_t *addr)
{
#if !defined(CONFIG_RADIANT_SEARCH_MULTI_ADDR)
	(void)addr;
#endif

	/* Refresh in place if already known, so a sensor transmitting four
	 * times a second doesn't evict the fifteen others in four seconds. One
	 * entry per device: a transmitter is on one frequency and one address
	 * at a time, so the latest sighting moves it (frequency and address
	 * both). Two devices sharing an ID on two addresses therefore share one
	 * entry and only the last one heard is steered to; a lost steer, never
	 * a wrong claim (the address filter and permit still apply).
	 * test_a_tracked_slaves_device_is_cached_on_its_own_frequency holds the
	 * move. */
	for (uint8_t i = 0; i < (uint8_t)RADIANT_SEARCH_SEEN_ENTRIES; i++) {
		if (s->seen[i].valid && same_device(&s->seen[i].id, id)) {
			s->seen[i].id = *id;
			s->seen[i].t_seen = now;
			s->seen[i].rf = rf_index;
#if defined(CONFIG_RADIANT_SEARCH_MULTI_ADDR)
			memcpy(s->seen[i].addr, addr, RADIANT_NET_ADDR_LEN);
#endif
			return;
		}
	}

	/* Otherwise the ring. Oldest-by-insertion, not oldest-by-use: the
	 * refresh above already keeps a live sensor alive, and a true LRU
	 * would cost a scan for no measurable benefit. */
	s->seen[s->seen_next].valid = true;
	s->seen[s->seen_next].id = *id;
	s->seen[s->seen_next].t_seen = now;
	s->seen[s->seen_next].rf = rf_index;
#if defined(CONFIG_RADIANT_SEARCH_MULTI_ADDR)
	memcpy(s->seen[s->seen_next].addr, addr, RADIANT_NET_ADDR_LEN);
#endif
	s->seen_next = (uint8_t)((s->seen_next + 1u) % (uint8_t)RADIANT_SEARCH_SEEN_ENTRIES);
}

/*
 * The most recently seen unexpired device matching want and, when filtered, one
 * that cbs.permit accepts for channel. Unfiltered is radiant_search_seen_lookup()
 * exactly; filtered is what radiant_search_begin() steers by.
 *
 * permit is asked only of an entry that would otherwise become the new best, so
 * it costs at most one call per ring entry and usually far fewer. Bounded by
 * the ring size either way, which is what the no-proportional-work rule asks of
 * this side of the callback.
 *
 * rf_plus1 is the asking channel's frequency, passed rather than read from its
 * record: radiant_search_begin() asks before the record is published.
 */
static bool seen_find(const struct radiant_search *s,
		      const struct radiant_search_id_filter *want, radiant_time_t now,
		      bool filtered, uint8_t channel, uint8_t rf_plus1,
		      const uint8_t *addr, struct radiant_channel_id *out)
{
	const struct radiant_search_seen *best = NULL;

	for (uint8_t i = 0; i < (uint8_t)RADIANT_SEARCH_SEEN_ENTRIES; i++) {
		const struct radiant_search_seen *e = &s->seen[i];

		if (!seen_live(s, e, now) || !id_match(want, &e->id)) {
			continue;
		}
		if (best != NULL && e->t_seen <= best->t_seen) {
			continue;
		}
		/* A device heard on another frequency is not this channel's. */
		if (filtered && rf_plus1 != 0u &&
		    (uint8_t)(rf_plus1 - 1u) != e->rf) {
			continue;
		}
#if defined(CONFIG_RADIANT_SEARCH_MULTI_ADDR)
		/* ...nor one heard on another network address. */
		if (filtered && addr != NULL && !addr_eq(addr, e->addr)) {
			continue;
		}
#else
		(void)addr;
#endif
		if (filtered && !chan_permits(s, channel, &e->id)) {
			continue;
		}
		best = e;
	}

	if (best == NULL) {
		return false;
	}
	if (out != NULL) {
		*out = best->id;
	}
	return true;
}

bool radiant_search_seen_lookup(const struct radiant_search *s,
			    const struct radiant_search_id_filter *want,
			    radiant_time_t now, struct radiant_channel_id *out)
{
	if (!inst_ok(s) || want == NULL) {
		return false;
	}
	return seen_find(s, want, now, false, 0u, 0u, NULL, out);
}

uint8_t radiant_search_seen_count(const struct radiant_search *s, radiant_time_t now)
{
	uint8_t n = 0;

	if (!inst_ok(s)) {
		return 0u;
	}
	for (uint8_t i = 0; i < (uint8_t)RADIANT_SEARCH_SEEN_ENTRIES; i++) {
		if (seen_live(s, &s->seen[i], now)) {
			n++;
		}
	}
	return n;
}
