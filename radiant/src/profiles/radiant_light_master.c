/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ANT+ Bike Lights light side: see radiant_light_master.h. Section numbers
 * are Bike Lights Rev 2.0 (D00001621); the measured behaviour of the Garmin
 * units it copies is in docs/device-profiles.md 3.21.
 */

#include <errno.h>
#include <string.h>

#include <radiant/radiant_light_master.h>

/* One broadcast/shared message at 4084 counts, in microseconds (x1e6/32768). */
#define MSG_US_NUM (4084ull * 1000000ull)
#define MSG_US_DEN 32768ull
#define MSG_CNT    RADIANT_LIGHT_MSG_COUNTS
/* A message, rounded to the microsecond (the hold committed at a tick). */
#define MSG_US     124634u

static uint64_t cnt_us(uint64_t cnt)
{
	return (cnt * 15625u) / 512u;
}

static uint32_t us_cnt(uint64_t us)
{
	return (uint32_t)((us * 512u + 7812u) / 15625u);
}

static void pat_rebase(struct radiant_light_master *m);
static uint64_t base_us(const struct radiant_light_master *m);

/* Move the phase by `c` counts (negative: back), whole messages into
 * phase_origin. The network count is tick - phase_origin. */
static void shift_phase(struct radiant_light_master *m, int32_t c)
{
	int32_t t = (int32_t)m->phase_cnt + c;
	int32_t msgs = t / (int32_t)MSG_CNT;
	int32_t r = t % (int32_t)MSG_CNT;

	if (r < 0) {
		r += (int32_t)MSG_CNT;
		msgs--;
	}
	m->phase_cnt = (uint16_t)r;
	m->phase_origin -= (uint32_t)msgs;
	pat_rebase(m);
}

static bool type_ok(uint8_t t)
{
	return t <= 7u && t != 1u && t != 6u;
}

static uint8_t first_custom(const struct radiant_light_master *m)
{
	if (m->cfg.brake_only_mode) {
		return RADIANT_LIGHT_MODE_BRAKE_ONLY - 1u;
	}
	return m->cfg.beacon_modes ? RADIANT_LIGHT_MODE_BEACON_STEADY - 1u : 63u;
}

/* A mode with no light of its own: off, or mode 61 (an override shows). */
static bool unlit(const struct radiant_light_master *m, uint8_t mode)
{
	return mode == 0u ||
	       (m->cfg.brake_only_mode && mode == RADIANT_LIGHT_MODE_BRAKE_ONLY);
}

static bool mode_supported(const struct radiant_light_master *m, uint8_t mode)
{
	if (mode == 0u) {
		return true;
	}
	if (mode <= RADIANT_PROFILE_LIGHT_MODE_STANDARD_LAST) {
		return (m->cfg.std_modes & RADIANT_PROFILE_LIGHT_MODE_BIT(mode)) != 0u;
	}
	if (m->cfg.beacon_modes &&
	    (mode == RADIANT_LIGHT_MODE_BEACON || mode == RADIANT_LIGHT_MODE_BEACON_STEADY)) {
		return true;
	}
	if (m->cfg.brake_only_mode && mode == RADIANT_LIGHT_MODE_BRAKE_ONLY) {
		return true;
	}
	return mode <= first_custom(m) &&
	       (uint8_t)(first_custom(m) - mode) < m->cfg.n_custom;
}

static uint8_t n_modes(const struct radiant_light_master *m)
{
	uint8_t n = 0u;

	for (uint8_t i = 1u; i <= RADIANT_PROFILE_LIGHT_MODE_STANDARD_LAST; i++) {
		if ((m->cfg.std_modes & RADIANT_PROFILE_LIGHT_MODE_BIT(i)) != 0u) {
			n++;
		}
	}
	return (uint8_t)(n + (m->cfg.beacon_modes ? 2u : 0u) +
			 (m->cfg.brake_only_mode ? 1u : 0u) + m->cfg.n_custom);
}

static uint8_t beacon_level(const struct radiant_light_master *m)
{
	if (m->cfg.beacon_level != 0u) {
		return m->cfg.beacon_level;
	}
	return m->cfg.light_type == RADIANT_PROFILE_LIGHT_TYPE_HEADLIGHT
		       ? RADIANT_PROFILE_LIGHT_LEVEL_MED
		       : RADIANT_PROFILE_LIGHT_LEVEL_HIGH;
}

static void defined2(struct radiant_profile_light_mode_desc *d, uint8_t seg_10ms)
{
	/* Off then on, written lit-last (7.8.6.1). */
	d->pattern = RADIANT_PROFILE_LIGHT_PATTERN_DEFINED;
	d->segment_10ms = seg_10ms;
	d->seg[0] = RADIANT_PROFILE_LIGHT_LEVEL_OFF;
	d->seg[1] = RADIANT_PROFILE_LIGHT_LEVEL_HIGH;
}

int radiant_light_master_mode_desc(const struct radiant_light_master *m, uint8_t mode,
				   struct radiant_profile_light_mode_desc *out)
{
	bool beacon;

	if (m == NULL || out == NULL || mode == 0u || !mode_supported(m, mode)) {
		return -ENOTSUP;
	}
	memset(out, 0, sizeof(*out));
	beacon = m->cfg.beacon_modes && (mode == RADIANT_LIGHT_MODE_BEACON ||
					 mode == RADIANT_LIGHT_MODE_BEACON_STEADY);
	if (unlit(m, mode)) {
		/* Mode 61: steady, every level off. A defined pattern may not
		 * be all off (7.8.6.1). */
		out->pattern = RADIANT_PROFILE_LIGHT_PATTERN_STEADY;
	} else if (mode > RADIANT_PROFILE_LIGHT_MODE_STANDARD_LAST && !beacon) {
		/* The maker's own: from first_custom() down. */
		*out = m->cfg.custom[first_custom(m) - mode];
	} else if (beacon) {
		/* RadiANT Beacon: 1 s period, 100 ms pulse; between pulses off
		 * (63) or low (62). Lit-last: the pulse is segment 9. */
		uint8_t base = mode == RADIANT_LIGHT_MODE_BEACON
				       ? RADIANT_PROFILE_LIGHT_LEVEL_OFF
				       : RADIANT_PROFILE_LIGHT_LEVEL_LOW;

		out->pattern = RADIANT_PROFILE_LIGHT_PATTERN_DEFINED;
		out->segment_10ms = 10u;
		for (uint8_t i = 0u; i < 9u; i++) {
			out->seg[i] = base;
		}
		out->seg[9] = beacon_level(m);
	} else if (mode <= RADIANT_PROFILE_LIGHT_MODE_STEADY_20) {
		/* Table 5-1: steady at 81-100 % down to 0-20 %. */
		static const uint8_t lv[5] = {
			RADIANT_PROFILE_LIGHT_LEVEL_HIGH, RADIANT_PROFILE_LIGHT_LEVEL_HIGH,
			RADIANT_PROFILE_LIGHT_LEVEL_MED, RADIANT_PROFILE_LIGHT_LEVEL_LOW,
			RADIANT_PROFILE_LIGHT_LEVEL_LOW,
		};

		out->pattern = RADIANT_PROFILE_LIGHT_PATTERN_STEADY;
		out->seg[0] = lv[mode - 1u];
	} else if (mode == RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH) {
		/* 0.5 s off, 0.5 s on: 60 flashes a minute. Table 5-1 fixes the
		 * levels; it says ~1000 ms a segment, but calls the times an
		 * indication. That is 30 a minute and dark for a whole second. The
		 * UK wants 60-240 equal flashes a minute from a flashing cycle lamp. */
		defined2(out, 50u);
	} else if (mode == RADIANT_PROFILE_LIGHT_MODE_FAST_FLASH) {
		defined2(out, 25u);  /* ~250 ms */
	} else if (mode == RADIANT_PROFILE_LIGHT_MODE_RANDOM_FLASH ||
		   mode == RADIANT_PROFILE_LIGHT_MODE_AUTO) {
		out->pattern = RADIANT_PROFILE_LIGHT_PATTERN_RANDOM;
	} else {
		/* Turn signals and hazard: ~500 ms; 10 and 12 cancel after 4 s. */
		defined2(out, 50u);
		if (mode == RADIANT_PROFILE_LIGHT_MODE_TURN_L_SELF ||
		    mode == RADIANT_PROFILE_LIGHT_MODE_TURN_R_SELF) {
			out->duration_s = 4u;
		}
	}
	out->mode = mode;
	out->light_index = m->index;
	return 0;
}

static uint8_t default_intensity(const struct radiant_light_master *m, uint8_t mode)
{
	static const uint8_t steady[5] = { 100u, 80u, 60u, 40u, 20u };

	if (unlit(m, mode)) {
		return 0u;
	}
	if (mode <= RADIANT_PROFILE_LIGHT_MODE_STEADY_20) {
		return steady[mode - 1u];
	}
	return 100u;
}

static void event(struct radiant_light_master *m)
{
	m->event_left = RADIANT_LIGHT_EVENT_REPEATS;
}

static bool auto_shown(const struct radiant_light_master *m)
{
	return m->cfg.auto_intensity && m->auto_on && !unlit(m, m->mode);
}

static void output(struct radiant_light_master *m)
{
	if (m->cfg.apply != NULL) {
		m->cfg.apply(m->cfg.ctx, m->mode, m->high_beam,
			     auto_shown(m) ? RADIANT_PROFILE_LIGHT_INTENSITY_AUTO : m->intensity);
	}
}

/* A brake source is on, and the light is: page 1 says 0xFD. */
static bool brake_shown(const struct radiant_light_master *m)
{
	return m->mode != 0u && (m->ovr_left[RADIANT_LIGHT_OVR_BRAKE] != 0u ||
				 m->ovr_left[RADIANT_LIGHT_OVR_BRAKE_LOCAL] != 0u);
}

/* Messages in `ms`, rounded up: 4084/32768 s each. */
static uint16_t ms_msgs(uint16_t ms)
{
	uint32_t n = ((uint32_t)ms * 32768u + MSG_CNT * 1000u - 1u) / (MSG_CNT * 1000u);

	return (uint16_t)(n > 0xFFFEu ? 0xFFFEu : n);
}

static void set_override(struct radiant_light_master *m, uint8_t src, uint8_t level,
			 uint16_t ms)
{
	bool was = brake_shown(m);

	if (level == RADIANT_PROFILE_LIGHT_LEVEL_OFF || ms == 0u) {
		m->ovr_left[src] = 0u;
		m->ovr_level[src] = RADIANT_PROFILE_LIGHT_LEVEL_OFF;
	} else {
		m->ovr_left[src] = ms == RADIANT_LIGHT_OVR_UNTIL_CLEARED ? ms : ms_msgs(ms);
		m->ovr_level[src] = level;
	}
	if (brake_shown(m) != was) {
		event(m); /* page 1's intensity changed */
	}
}

/* The current mode's pattern, made from its descriptor. */
static void pat_fill(const struct radiant_light_master *m, struct radiant_light_pattern *p)
{
	struct radiant_profile_light_mode_desc d;
	uint8_t n;

	memset(p, 0, sizeof(*p));
	p->mode = m->mode;
	if (unlit(m, m->mode) || radiant_light_master_mode_desc(m, m->mode, &d) != 0) {
		p->steady = RADIANT_PROFILE_LIGHT_LEVEL_OFF;
	} else if (d.pattern == RADIANT_PROFILE_LIGHT_PATTERN_STEADY) {
		p->steady = d.seg[0] != 0u ? d.seg[0] : RADIANT_PROFILE_LIGHT_LEVEL_HIGH;
	} else if (d.pattern != RADIANT_PROFILE_LIGHT_PATTERN_DEFINED) {
		p->steady = RADIANT_PROFILE_LIGHT_LEVEL_HIGH; /* random: the app's */
	} else {
		n = radiant_profile_light_mode_segments(&d);
		if (n == 0u || d.segment_10ms == 0u) {
			p->steady = RADIANT_PROFILE_LIGHT_LEVEL_OFF;
		} else {
			p->n = n;
			p->seg_us = (uint32_t)d.segment_10ms * 10000u;
			p->period_us = p->seg_us * n;
			memcpy(p->seg, d.seg, sizeof(p->seg));
		}
	}
}

/* Make the LED sample's copy of the pattern (a mode change). */
static void pat_load(struct radiant_light_master *m)
{
	pat_fill(m, &m->pat);
	m->pat.valid = true;
	pat_rebase(m);
}

/* The position at the last tick, for the copy (a tick or a phase move). */
static void pat_rebase(struct radiant_light_master *m)
{
	struct radiant_light_pattern *p = &m->pat;

	p->since = (uint16_t)(m->tick - m->phase_origin);
	p->cnt = m->phase_cnt;
	if (p->n != 0u) {
		p->base_us = (uint32_t)(base_us(m) % p->period_us);
	}
}

static bool timed(const struct radiant_light_master *m, uint8_t mode)
{
	struct radiant_profile_light_mode_desc d;

	return mode != 0u && radiant_light_master_mode_desc(m, mode, &d) == 0 &&
	       d.duration_s != 0u;
}

static bool group_on(const struct radiant_light_master *m)
{
	return m->cfg.group_sync && !m->rider_sync_off;
}

static void set_mode(struct radiant_light_master *m, uint8_t mode)
{
	if (mode == m->mode) {
		return;
	}
	/* A timed mode returns to the last untimed one, not to another
	 * timed mode it replaced. */
	if (!timed(m, m->mode)) {
		m->prev_mode = m->mode;
		m->prev_intensity = m->intensity;
	}
	m->mode = mode;
	m->intensity = default_intensity(m, mode);
	m->mode_start = m->tick;
	if ((m->role == RADIANT_LIGHT_UNCONNECTED ||
	     (m->role == RADIANT_LIGHT_MAIN && m->n_secondaries == 0u)) && !group_on(m)) {
		/* A light on its own (a controller's main with no secondaries
		 * too) starts its pattern at the change. One in a network
		 * keeps the network's phase, so its lights stay in step
		 * whichever of them changes mode, and when; one in group sync
		 * keeps the group's. */
		m->phase_origin = m->tick;
		m->phase_cnt = 0u;
		m->hold_left = 0u;
		m->corr_set = false;
		m->drift = 0;
	}
	if (mode == 0u) {
		/* Truly off (not mode 61): a brake under way does not come back with
		 * the next lit mode. */
		m->ovr_left[RADIANT_LIGHT_OVR_BRAKE] = 0u;
		m->ovr_left[RADIANT_LIGHT_OVR_BRAKE_LOCAL] = 0u;
	}
	pat_load(m);
}

static void set_action(struct radiant_light_master *m, enum radiant_light_action a,
		       uint16_t dev, uint8_t tt)
{
	m->action = a;
	m->action_args.device_number = dev;
	m->action_args.trans_type = tt;
}

/* `mode` is asked: another mode than before comes at its own intensity. */
static void ask_mode(union radiant_light_ask *a, uint8_t mode)
{
	if (a->f.mode != mode) {
		a->f.mode = mode;
		a->f.intensity = 0xFFu;
	}
}

static void ask_clear(struct radiant_light_master *m)
{
	m->ask.all = 0u;
	ask_mode(&m->ask, 0xFFu);
}

static bool shared_open(const struct radiant_light_master *m)
{
	return (m->role == RADIANT_LIGHT_MAIN && m->n_secondaries > 0u) ||
	       m->role == RADIANT_LIGHT_SECONDARY || m->disc_left > 0u;
}

static void to_unconnected(struct radiant_light_master *m, bool tell_secondaries)
{
	bool had_shared = shared_open(m);

	if (m->role == RADIANT_LIGHT_MAIN && m->n_secondaries > 0u && tell_secondaries) {
		/* 7.16.1 / 5.5: the main tells every secondary first; the
		 * shared channel closes after the last disconnect went out
		 * (the call after it: radiant_light_master_next_shared()). */
		m->disc_left = RADIANT_LIGHT_DISCONNECT_REPEATS + 1u;
	} else if (had_shared) {
		set_action(m, RADIANT_LIGHT_ACT_CLOSE_SHARED, 0u, 0u);
	}
	m->role = RADIANT_LIGHT_UNCONNECTED;
	m->index = 0u;
	m->n_secondaries = 0u;
	m->fwd_left = 0u;
	m->sreq_left = 0u;
	m->poll_i = 0u;
	m->poll_left = 0u;
	m->relay_next = 0u;
	m->marker_due = false;
	m->locked = false;
	m->marker_heard = false;
	m->main_sync_off = false;
	memset(m->sec, 0, sizeof(m->sec));
	ask_clear(m);
	event(m);
}

int radiant_light_master_init(struct radiant_light_master *m,
			      const struct radiant_light_master_cfg *cfg)
{
	uint8_t body[8];

	if (m == NULL || cfg == NULL || !type_ok(cfg->light_type) ||
	    cfg->n_custom > RADIANT_LIGHT_MAX_CUSTOM ||
	    (cfg->std_modes & (uint16_t)~0x7FFEu) != 0u ||
	    cfg->battery < RADIANT_PROFILE_LIGHT_BATTERY_NEW ||
	    cfg->battery > RADIANT_PROFILE_LIGHT_BATTERY_INVALID ||
	    cfg->beacon_level > RADIANT_PROFILE_LIGHT_LEVEL_HIGH ||
	    cfg->device_number == 0u) {
		return -EINVAL;
	}
	memset(m, 0, sizeof(*m));
	m->cfg = *cfg;
	for (uint8_t i = 0u; i < cfg->n_custom; i++) {
		m->cfg.custom[i].mode = (uint8_t)(first_custom(m) - i);
		if (radiant_profile_light_encode_mode(&m->cfg.custom[i], body) != 0) {
			return -EINVAL;
		}
	}
	if (m->cfg.controller_timeout_msgs == 0u) {
		m->cfg.controller_timeout_msgs = RADIANT_LIGHT_CONTROLLER_TIMEOUT_MSGS;
	}
	if (!mode_supported(m, cfg->initial_mode)) {
		return -EINVAL;
	}
	m->seq = RADIANT_PROFILE_LIGHT_SEQ_UNINIT;
	m->battery = cfg->battery;
	m->mode = cfg->initial_mode;
	m->prev_mode = cfg->initial_mode;
	m->intensity = default_intensity(m, cfg->initial_mode);
	m->prev_intensity = m->intensity;
	m->hold_budget = RADIANT_LIGHT_HOLD_BUDGET;
	ask_clear(m);
	if (m->cfg.brake_timeout_ms == 0u) {
		m->cfg.brake_timeout_ms = RADIANT_LIGHT_BRAKE_TIMEOUT_MS;
	}
	pat_load(m);
	return 0;
}

static void page1(const struct radiant_light_master *m, uint8_t *body)
{
	struct radiant_profile_light_state s;

	memset(&s, 0, sizeof(s));
	s.light_index = m->index;
	s.radar_supported = m->cfg.radar_supported;
	s.light_type = m->cfg.light_type;
	s.battery = m->battery;
	s.seq = m->seq;
	s.beam_focus = RADIANT_PROFILE_LIGHT_FOCUS_NONE;
	s.high_beam = m->high_beam;
	s.mode = m->mode;
	/* 7.4.9: brake, then auto, override the percentage. */
	s.intensity = brake_shown(m)                ? RADIANT_PROFILE_LIGHT_INTENSITY_BRAKE
		      : auto_shown(m)               ? RADIANT_PROFILE_LIGHT_INTENSITY_AUTO
		      : m->cfg.intensity_capable    ? m->intensity
						    : RADIANT_PROFILE_LIGHT_INTENSITY_INVALID;
	(void)radiant_profile_light_encode_state(&s, body);
}

static void page2(const struct radiant_light_master *m, uint8_t *body)
{
	struct radiant_profile_light_caps c;

	memset(&c, 0, sizeof(c));
	c.light_index = m->index;
	c.beam = m->cfg.beam;
	c.n_modes = n_modes(m);
	c.battery_capacity = m->cfg.battery_capacity;
	c.n_secondaries = RADIANT_LIGHT_MAX_SECONDARIES;
	c.focus_incapable = true;
	c.intensity_capable = m->cfg.intensity_capable;
	c.auto_intensity = m->cfg.auto_intensity;
	c.sync_brake = m->cfg.sync_brake;
	c.std_modes = m->cfg.std_modes;
	c.light_types = (uint8_t)(1u << m->cfg.light_type);
	(void)radiant_profile_light_encode_caps(&c, body);
}

static void ident(const struct radiant_light_master *m, uint8_t page, uint8_t *body)
{
	struct radiant_profile_light_ident i;

	memset(&i, 0, sizeof(i));
	i.light_index = m->index;
	i.hw_revision = m->cfg.id.hw_revision;
	i.manufacturer_id = m->cfg.id.manufacturer_id;
	i.model_number = m->cfg.id.model_number;
	i.sw_supplemental = m->cfg.id.sw_revision_supplemental;
	i.sw_main = m->cfg.id.sw_revision_main;
	i.serial_number = m->cfg.id.serial_number;
	if (page == RADIANT_PROFILE_LIGHT_PAGE_MFR) {
		(void)radiant_profile_light_encode_mfr(&i, body);
	} else {
		(void)radiant_profile_light_encode_product(&i, body);
	}
}

/* A page by number, as a request names it. false when not served. */
static bool page_for(const struct radiant_light_master *m, uint8_t page, uint8_t desc,
		     uint8_t *body)
{
	struct radiant_profile_light_mode_desc d;

	switch (page) {
	case RADIANT_PROFILE_LIGHT_PAGE_STATE:
		page1(m, body);
		return true;
	case RADIANT_PROFILE_LIGHT_PAGE_CAPS:
		page2(m, body);
		return true;
	case RADIANT_PROFILE_LIGHT_PAGE_MODE:
		return radiant_light_master_mode_desc(m, desc, &d) == 0 &&
		       radiant_profile_light_encode_mode(&d, body) == 0;
	case RADIANT_PROFILE_LIGHT_PAGE_MFR:
	case RADIANT_PROFILE_LIGHT_PAGE_PRODUCT:
		ident(m, page, body);
		return true;
	case 80u:
		return radiant_profile_common_80(&m->cfg.id, body) == 0;
	case 81u:
		return radiant_profile_common_81(&m->cfg.id, body) == 0;
	default:
		return false;
	}
}

static uint8_t request_count(uint8_t response)
{
	uint8_t n = (uint8_t)(response & 0x7Fu);

	/* 0x80 (until acknowledged) and a count of 0: the default. Replies
	 * go out as broadcast whatever bit 7 asks (7.22.3.3). */
	return n == 0u ? RADIANT_LIGHT_REQUEST_DEFAULT : n;
}

/* The 0xF9 for a frame going out `tx_us` after the last tick. */
static bool group_page(const struct radiant_light_master *m, uint32_t tx_us, uint8_t *body)
{
	struct radiant_light_group g;

	g.pos = radiant_light_master_cycle_pos(m, tx_us);
	g.domain = m->group_domain;
	g.age = (uint8_t)(m->group_age & (uint8_t)~RADIANT_LIGHT_GROUP_RELAY);
	g.relay = (m->group_age & RADIANT_LIGHT_GROUP_RELAY) != 0u;
	return radiant_light_group_encode(&g, body) == 0;
}

void radiant_light_master_next(struct radiant_light_master *m, uint8_t *body)
{
	radiant_light_master_next_at(m, body, MSG_US);
}

void radiant_light_master_next_at(struct radiant_light_master *m, uint8_t *body,
				  uint32_t tx_us)
{
	if (m == NULL || body == NULL) {
		return;
	}
	m->m++;
	if (m->m % RADIANT_LIGHT_GROUP_EVERY == 0u) {
		m->group_due = true;
	}
	if (m->role == RADIANT_LIGHT_MAIN &&
	    m->m - m->ctrl_last > m->cfg.controller_timeout_msgs) {
		/* 5.2.5: no controller for 2 min. */
		to_unconnected(m, true);
	}
	if (m->event_left > 0u) {
		m->event_left--;
		page1(m, body);
		return;
	}
	if (m->req_left > 0u) {
		m->req_left--;
		if (page_for(m, m->req_page, m->req_desc, body)) {
			return;
		}
		m->req_left = 0u;
	}
	if (m->group_due) {
		/* Group sync: one rotation slot every 8th message, owed (not
		 * dropped) while page 1 events and requests go first. */
		m->group_due = false;
		if (radiant_light_master_group_role(m) != RADIANT_LIGHT_SYNC_OFF &&
		    m->group_domain != 0u && group_page(m, tx_us, body)) {
			return;
		}
	}
	/* 7.3.2: 1, 2, 80, 81; a main light with secondaries relays one
	 * secondary's page 1 after each round (7.3.3). */
	for (;;) {
		uint8_t s = m->slot++;

		if (m->slot > 4u) {
			m->slot = 0u;
		}
		switch (s) {
		case 0u:
			page1(m, body);
			return;
		case 1u:
			page2(m, body);
			return;
		case 2u:
			(void)radiant_profile_common_80(&m->cfg.id, body);
			return;
		case 3u:
			(void)radiant_profile_common_81(&m->cfg.id, body);
			return;
		default:
			if (m->role == RADIANT_LIGHT_MAIN) {
				for (uint8_t k = 0u; k < m->n_secondaries; k++) {
					struct radiant_light_secondary *sec =
						&m->sec[m->relay_next];

					m->relay_next = (uint8_t)((m->relay_next + 1u) %
								  m->n_secondaries);
					if (sec->heard) {
						memcpy(body, sec->page1, 8u);
						return;
					}
				}
			}
			break; /* nothing to relay: on to page 1 */
		}
	}
}

static bool type_matches(const struct radiant_light_master *m, uint8_t cmd_type)
{
	return cmd_type == RADIANT_PROFILE_LIGHT_CMD_TYPE_ANY ||
	       cmd_type == m->cfg.light_type ||
	       (cmd_type == RADIANT_PROFILE_LIGHT_CMD_TYPE_ALL_SIGNALS &&
		(m->cfg.light_type == RADIANT_PROFILE_LIGHT_TYPE_SIGNAL_LEFT ||
		 m->cfg.light_type == RADIANT_PROFILE_LIGHT_TYPE_SIGNAL_RIGHT));
}

/* What is asked of this light once `s` came: fields it leaves alone keep what
 * was asked before. */
static void settings_ask(const struct radiant_light_master *m,
			 const struct radiant_profile_light_settings *s,
			 union radiant_light_ask *a)
{
	if (s->beam == RADIANT_PROFILE_LIGHT_BEAM_OFF) {
		ask_mode(a, 0u);
		return;
	}
	if (s->mode != 0u) {
		ask_mode(a, s->mode);
	}
	if (m->cfg.beam && s->beam != RADIANT_PROFILE_LIGHT_BEAM_KEEP) {
		a->f.beam = s->beam;
	}
	if (m->cfg.intensity_capable && s->adjust_intensity && s->adjustment <= 100u) {
		a->f.intensity = s->adjustment;
	}
	if (m->cfg.auto_intensity && (s->auto_setting == 1u || s->auto_setting == 2u)) {
		a->f.auto_setting = s->auto_setting;
	}
}

/* Apply a Light Settings page to this light (a repeat a local mode holds
 * against is cleared from `s`). -ENOTSUP for an unsupported mode (7.18.9: the
 * whole command is ignored). */
static int apply_settings(struct radiant_light_master *m,
			  struct radiant_profile_light_settings *s)
{
	/* A command for one sub-light is not this light's: it has none. */
	bool mine = type_matches(m, s->light_type) && (s->sub_index == 0u || s->all_sublights);
	uint32_t before = m->ask.all;

	if (mine) {
		/* Noted also when the light has no such mode: the mode asked
		 * before it is then new again when it comes back. */
		settings_ask(m, s, &m->ask);
	}
	if (s->mode != 0u && !mode_supported(m, s->mode)) {
		return -ENOTSUP;
	}
	if (mine) {
		if (m->local && m->ask.all == before) {
			/* A repeat: the rider's own choice holds. */
			s->beam = RADIANT_PROFILE_LIGHT_BEAM_KEEP;
			s->mode = 0u;
			s->adjust_intensity = false;
			s->auto_setting = 0u;
		}
		if (s->beam == RADIANT_PROFILE_LIGHT_BEAM_OFF) {
			m->local = false;
			set_mode(m, 0u);
		} else {
			if (s->mode != 0u) {
				m->local = false;
				set_mode(m, s->mode);
			}
			if (m->cfg.beam && s->beam != RADIANT_PROFILE_LIGHT_BEAM_KEEP) {
				m->high_beam = s->beam == RADIANT_PROFILE_LIGHT_BEAM_HIGH;
			}
		}
		if (m->cfg.intensity_capable && s->adjust_intensity &&
		    s->adjustment <= 100u && !unlit(m, m->mode)) {
			m->intensity = s->adjustment;
			/* A rider's chosen level ends auto (unless this same
			 * command turns auto on). */
			m->auto_on = false;
		}
		/* 7.18.6: 1 disable, 2 enable; 0 (and the reserved 3, which
		 * 7.18.6's text calls "invalid") leave it. */
		if (m->cfg.auto_intensity && s->auto_setting == 1u) {
			m->auto_on = false;
		} else if (m->cfg.auto_intensity && s->auto_setting == 2u) {
			m->auto_on = true;
		}
		/* 7.18.7: 1 force a brake event, 2 cancel it. A light that is
		 * off stays dark: a force then does nothing. */
		if (m->cfg.sync_brake && s->brake_setting == 1u && m->mode != 0u) {
			set_override(m, RADIANT_LIGHT_OVR_BRAKE, RADIANT_PROFILE_LIGHT_LEVEL_HIGH,
				     m->cfg.brake_timeout_ms);
		} else if (m->cfg.sync_brake && s->brake_setting == 2u) {
			set_override(m, RADIANT_LIGHT_OVR_BRAKE, RADIANT_PROFILE_LIGHT_LEVEL_OFF, 0u);
		}
		output(m);
	}
	m->seq = s->seq;
	event(m);
	return 0;
}

static void apply_connect_state(struct radiant_light_master *m, uint8_t state)
{
	uint8_t mode = 0xFFu;

	if (state == RADIANT_PROFILE_LIGHT_CONNECT_STATE_OFF) {
		mode = 0u;
	} else if (state == RADIANT_PROFILE_LIGHT_CONNECT_STATE_FLASHING) {
		mode = mode_supported(m, RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH)
			       ? RADIANT_PROFILE_LIGHT_MODE_SLOW_FLASH
		       : mode_supported(m, RADIANT_PROFILE_LIGHT_MODE_FAST_FLASH)
			       ? RADIANT_PROFILE_LIGHT_MODE_FAST_FLASH
			       : mode;
	} else if (state == RADIANT_PROFILE_LIGHT_CONNECT_STATE_STEADY) {
		for (uint8_t i = 1u; i <= RADIANT_PROFILE_LIGHT_MODE_STEADY_20; i++) {
			if (mode_supported(m, i)) {
				mode = i;
				break;
			}
		}
	}
	if (mode == 0xFFu || (m->local && mode == m->ask.f.mode)) {
		return; /* keep, or a repeat as in apply_settings() */
	}
	m->local = false;
	ask_mode(&m->ask, mode);
	if (mode != m->mode) {
		set_mode(m, mode);
		output(m);
	}
}

int radiant_light_master_set_local_mode(struct radiant_light_master *m, uint8_t mode)
{
	if (m == NULL) {
		return -EINVAL;
	}
	if (!mode_supported(m, mode)) {
		return -ENOTSUP;
	}
	set_mode(m, mode);
	/* Also when the mode was on already, at a controller's intensity. */
	m->intensity = default_intensity(m, mode);
	m->auto_on = false;
	m->local = true;
	/* Page 1's number as Garmin's lights set it (radiant_light_master.h). */
	do {
		m->local_seq = (uint8_t)((m->local_seq + 1u) & RADIANT_LIGHT_LOCAL_SEQ_MASK);
	} while ((RADIANT_LIGHT_LOCAL_SEQ | m->local_seq) == m->seq);
	m->seq = (uint8_t)(RADIANT_LIGHT_LOCAL_SEQ | m->local_seq);
	output(m);
	event(m);
	return 0;
}

void radiant_light_master_leave(struct radiant_light_master *m)
{
	if (m != NULL && m->role != RADIANT_LIGHT_UNCONNECTED) {
		to_unconnected(m, true);
	}
}

static struct radiant_light_secondary *find_sec(struct radiant_light_master *m,
						uint8_t index)
{
	for (uint8_t i = 0u; i < m->n_secondaries; i++) {
		/* Index 0 is a free slot, never a secondary's. */
		if (index != 0u && m->sec[i].index == index) {
			return &m->sec[i];
		}
	}
	return NULL;
}

static void forward(struct radiant_light_master *m, const uint8_t *body, bool acked)
{
	memcpy(m->fwd, body, 8u);
	(void)radiant_profile_light_to_shared(m->fwd);
	m->fwd_acked = acked;
	/* An acknowledged forward is the engine's to retry; a broadcast to
	 * every secondary goes twice, like a poll (7.3.3.2). */
	m->fwd_left = acked ? 1u : 2u;
}

/* A Light Settings the main has just forwarded, in m->fwd: one for every light is
 * kept for the secondaries that miss it, one for `sec` ends the repeats for it,
 * also a brake alone: the controller waits for that number on the light's page 1,
 * and a repeat would put the older one back. A brake alone for every light is
 * neither kept nor a reason to drop a kept mode. */
static void keep_settings(struct radiant_light_master *m,
			  const struct radiant_profile_light_settings *s,
			  struct radiant_light_secondary *sec)
{
	bool keep = s->mode != 0u || s->beam != RADIANT_PROFILE_LIGHT_BEAM_KEEP ||
		    s->adjust_intensity || s->auto_setting != 0u;

	if (sec != NULL) {
		sec->repeats = 0u;
		sec->last = s->seq;
		return;
	}
	if (keep) {
		memcpy(m->again, m->fwd, 8u);
		m->again[5] &= (uint8_t)~0x0Cu; /* 7.18.7: brake setting, no change */
		m->again_sm = m->sm;
	}
	for (uint8_t i = 0u; i < m->n_secondaries; i++) {
		sec = &m->sec[i];
		if (keep) {
			sec->repeats = RADIANT_LIGHT_REPEAT_TRIES;
			sec->behind = false;
			if (sec->last != s->seq) {
				sec->before = sec->last;
			}
		}
		sec->last = s->seq;
	}
}

/* Page 1 `b` from `sec`, before it is stored: does the light still miss the
 * command kept for it? Only when it shows a number it can have from before that
 * command: the one it showed last, the last one sent to it before the command or
 * since (a brake), or its Connect's. Any other number is news from the light, such
 * as a press on it, and a repeat would undo it: the repeats end. */
static void check_repeat(const struct radiant_light_master *m,
			 struct radiant_light_secondary *sec, const uint8_t *b)
{
	uint8_t seq = b[4];

	if (sec->repeats == 0u) {
		return;
	}
	if (seq == m->again[3] || (seq != sec->page1[4] && seq != sec->before &&
				   seq != sec->last && seq != m->controller_id)) {
		sec->repeats = 0u;
	} else if (m->fwd_left == 0u) {
		sec->behind = true; /* and its first copies are out */
	}
}

static bool has_phase(const struct radiant_light_master *m);

/* A Connect for a secondary index that names a main light other than the
 * one this light's network runs on, from the controller that connected
 * this light: it moves the light into that network. A Garmin Edge does
 * this without the Disconnect 5.2.2.2 asks for first, when the main light
 * it remembers comes on after it made this light a main (bench,
 * 2026-12-17). Another controller (another rider's) keeps 7.17.1. */
static bool moves_network(const struct radiant_light_master *m,
			  const struct radiant_profile_light_connect *c)
{
	uint16_t dev = m->main_device;
	uint8_t  tt = m->main_trans;

	if (m->role == RADIANT_LIGHT_UNCONNECTED || c->controller_id != m->controller_id ||
	    c->main_device == 0u || c->main_trans == 0u) {
		return false;
	}
	if (m->role == RADIANT_LIGHT_MAIN) {
		dev = m->cfg.device_number;
		tt = (uint8_t)((m->cfg.trans_type & 0xF0u) | RADIANT_PROFILE_LIGHT_SHARED_TT_LSN);
	}
	return c->main_device != dev || c->main_trans != tt;
}

static bool any_secondary_heard(const struct radiant_light_master *m)
{
	for (uint8_t i = 0u; i < m->n_secondaries; i++) {
		if (m->sec[i].index != 0u && m->sec[i].heard) {
			return true;
		}
	}
	return false;
}

static int rx_connect(struct radiant_light_master *m, const uint8_t *body)
{
	struct radiant_profile_light_connect c;

	if (radiant_profile_light_decode_connect(body, &c) != 0) {
		return -EINVAL;
	}
	if (m->disc_left > 0u) {
		/* Still telling the old network's secondaries; the shared
		 * channel closes after that, so a new network waits. */
		return -ENOTSUP;
	}
	if (c.light_index == RADIANT_PROFILE_LIGHT_INDEX_NO_CHANGE) {
		/* 7.17.1: only an unconnected light takes it. */
		if (m->role != RADIANT_LIGHT_UNCONNECTED) {
			return -ENOTSUP;
		}
	} else if (c.light_index == RADIANT_PROFILE_LIGHT_INDEX_MAIN) {
		uint8_t n = c.n_secondaries == 0xFFu ? 0u : c.n_secondaries;

		if (m->role == RADIANT_LIGHT_SECONDARY ||
		    (m->role == RADIANT_LIGHT_MAIN && n < m->n_secondaries) ||
		    n > RADIANT_LIGHT_MAX_SECONDARIES) {
			/* A connected light never changes its index (7.17.1), a
			 * network only grows (5.2.6.1), and more secondaries than
			 * it can poll are refused whole. */
			return -ENOTSUP;
		}
		if (m->role == RADIANT_LIGHT_UNCONNECTED) {
			m->role = RADIANT_LIGHT_MAIN;
			m->index = RADIANT_PROFILE_LIGHT_INDEX_MAIN;
		}
		if (n > m->n_secondaries) {
			/* 5.2.3.2: indices from 2, in order; 5.2.6.1: a later
			 * Connect with a higher count adds the next ones. */
			if (m->n_secondaries == 0u) {
				m->poll_i = (uint8_t)(n - 1u); /* first poll: slot 0 */
				set_action(m, RADIANT_LIGHT_ACT_OPEN_SHARED_MASTER,
					   m->cfg.device_number,
					   (uint8_t)((m->cfg.trans_type & 0xF0u) |
						     RADIANT_PROFILE_LIGHT_SHARED_TT_LSN));
			}
			for (uint8_t i = m->n_secondaries; i < n; i++) {
				memset(&m->sec[i], 0, sizeof(m->sec[i]));
				m->sec[i].index = (uint8_t)(i + 2u);
				/* Nothing shown or sent yet: 7.4.7. */
				m->sec[i].page1[4] = c.controller_id;
				m->sec[i].before = c.controller_id;
				m->sec[i].last = c.controller_id;
			}
			m->n_secondaries = n;
		}
	} else if (c.light_index >= 2u && c.light_index <= RADIANT_PROFILE_LIGHT_INDEX_MAX) {
		if (moves_network(m, &c)) {
			bool tell = m->role == RADIANT_LIGHT_MAIN && any_secondary_heard(m);

			to_unconnected(m, tell);
			if (tell) {
				/* Its secondaries hear the Disconnects first
				 * (7.16.1); the controller's next Connect
				 * finds this light unconnected. */
				return -EAGAIN;
			}
			/* Unconnected now: joins below. The shared channel's
			 * close gives way to the new one's open (one action). */
		}
		if (m->role == RADIANT_LIGHT_MAIN) {
			/* 7.17.1: a Connect for a secondary reaching the main
			 * is forwarded to it. */
			struct radiant_light_secondary *sec = find_sec(m, c.light_index);

			if (sec == NULL) {
				return -ENOTSUP;
			}
			forward(m, body, true);
			if (c.state != RADIANT_PROFILE_LIGHT_CONNECT_STATE_KEEP) {
				sec->repeats = 0u; /* newer than what is kept */
			}
			m->seq = c.controller_id;
			event(m);
			return 0;
		}
		if (m->role == RADIANT_LIGHT_SECONDARY && c.light_index != m->index) {
			return -ENOTSUP;
		}
		if (m->role == RADIANT_LIGHT_UNCONNECTED) {
			/* 7.17.7: the main light's channel must be valid. */
			if (c.main_device == 0u || c.main_trans == 0u) {
				return -ENOTSUP;
			}
			m->role = RADIANT_LIGHT_SECONDARY;
			m->index = c.light_index;
			/* Group sync waits RADIANT_LIGHT_FOREIGN_MSGS for a
			 * marker before it takes the main for a foreign one. */
			m->marker_tick = m->tick;
			m->main_device = c.main_device;
			m->main_trans = c.main_trans;
			set_action(m, RADIANT_LIGHT_ACT_OPEN_SHARED_SLAVE, c.main_device,
				   c.main_trans);
		}
	} else {
		return -ENOTSUP;
	}
	if (c.controller_id != m->controller_id) {
		/* What the one before it asked is no repeat of this one's. */
		ask_clear(m);
	}
	m->controller_id = c.controller_id;
	m->seq = c.controller_id; /* 7.4.7 */
	apply_connect_state(m, c.state);
	event(m);
	return 0;
}

static int rx_settings(struct radiant_light_master *m, const uint8_t *body)
{
	struct radiant_profile_light_settings s;
	struct radiant_light_secondary *sec;

	if (radiant_profile_light_decode_settings(body, &s) != 0) {
		return -EINVAL;
	}
	/* A main light forwards a mode it lacks itself: a secondary may have
	 * it. Only a command for this light alone is refused for it
	 * (apply_settings()). */
	switch (m->role) {
	case RADIANT_LIGHT_MAIN:
		if (s.light_index == 0u) {
			forward(m, body, false);
			keep_settings(m, &s, NULL);
			if (apply_settings(m, &s) != 0) {
				m->seq = s.seq; /* forwarded; the main still confirms */
				event(m);
			}
			return 0;
		}
		if (s.light_index == RADIANT_PROFILE_LIGHT_INDEX_MAIN) {
			return apply_settings(m, &s);
		}
		sec = find_sec(m, s.light_index);
		if (sec == NULL) {
			return -ENOTSUP;
		}
		forward(m, body, true);
		keep_settings(m, &s, sec);
		m->seq = s.seq; /* 5.4.1: checked on index 1 and the destination */
		event(m);
		return 0;
	case RADIANT_LIGHT_SECONDARY:
	case RADIANT_LIGHT_UNCONNECTED:
	default:
		if (s.light_index != 0u && s.light_index != m->index) {
			return -ENOTSUP;
		}
		return apply_settings(m, &s);
	}
}

static int rx_disconnect(struct radiant_light_master *m, const uint8_t *body, bool shared)
{
	uint8_t index;
	uint8_t cid;
	struct radiant_light_secondary *sec;

	if (radiant_profile_light_decode_disconnect(body, &index, &cid) != 0) {
		return -EINVAL;
	}
	if (m->role == RADIANT_LIGHT_UNCONNECTED) {
		return -ENOTSUP;
	}
	if (m->role == RADIANT_LIGHT_SECONDARY) {
		if (index != 0u && index != m->index) {
			return -ENOTSUP;
		}
		to_unconnected(m, false);
		m->seq = cid;
		return 0;
	}
	/* Main. */
	if (shared) {
		return -ENOTSUP;
	}
	if (index == 0u || index == RADIANT_PROFILE_LIGHT_INDEX_MAIN) {
		to_unconnected(m, true);
		m->seq = cid;
		return 0;
	}
	sec = find_sec(m, index);
	if (sec == NULL) {
		return -ENOTSUP;
	}
	forward(m, body, true);
	/* 5.2.6.2: no longer polled or relayed; its slot stays, so the
	 * indices of the others do not move. */
	sec->index = 0u;
	sec->heard = false;
	m->seq = cid;
	event(m);
	return 0;
}

static int rx_request(struct radiant_light_master *m, const uint8_t *body, bool shared)
{
	uint8_t index;
	uint8_t page;
	uint8_t desc;
	uint8_t response;
	uint8_t probe[8];

	if (radiant_profile_light_decode_request(body, &index, &page, &desc, &response) != 0) {
		return -EINVAL;
	}
	if ((index != 0xFFu && index != m->index) || !page_for(m, page, desc, probe)) {
		return -ENOTSUP;
	}
	if (shared) {
		m->sreq_page = page;
		m->sreq_desc = desc;
		m->sreq_left = request_count(response);
	} else {
		m->req_page = page;
		m->req_desc = desc;
		m->req_left = request_count(response);
	}
	return 0;
}

static int rx_group_cmd(struct radiant_light_master *m, const uint8_t *body)
{
	struct radiant_light_group_cmd c;

	if (radiant_light_group_cmd_decode(body, &c) != 0) {
		return -EINVAL;
	}
	/* Built without group sync: ignored as any unknown page, so page 1
	 * does not echo seq and the controller reports "failed". A main takes
	 * it for its network (the marker carries it); a secondary under a
	 * foreign main for itself; nobody for another light. */
	if (!m->cfg.group_sync || (c.index != 0u && c.index != m->index)) {
		return -ENOTSUP;
	}
	m->rider_sync_off = !c.on;
	m->seq = c.seq;
	event(m);
	return 0;
}

int radiant_light_master_rx(struct radiant_light_master *m, const uint8_t *body)
{
	if (m == NULL || body == NULL) {
		return -EINVAL;
	}
	/* 5.2.5: any controller message keeps a main light connected. */
	m->ctrl_last = m->m;
	switch (body[0]) {
	case RADIANT_PROFILE_LIGHT_PAGE_CONNECT:
		return rx_connect(m, body);
	case RADIANT_PROFILE_LIGHT_PAGE_SETTINGS:
		return rx_settings(m, body);
	case RADIANT_PROFILE_LIGHT_PAGE_DISCONNECT:
		return rx_disconnect(m, body, false);
	case RADIANT_PROFILE_LIGHT_PAGE_REQUEST:
		return rx_request(m, body, false);
	case RADIANT_PROFILE_LIGHT_PAGE_MAIN_ID:
		return 0; /* 5.2.4 keep-alive */
	case RADIANT_LIGHT_PAGE_GROUP_CMD:
		return rx_group_cmd(m, body);
	default:
		/* Page 35 (decimation) is optional and not offered. */
		return -ENOTSUP;
	}
}

int radiant_light_phase_encode(const struct radiant_light_phase *p, uint8_t *body)
{
	if (p == NULL || body == NULL || p->mode > RADIANT_PROFILE_LIGHT_MODE_CUSTOM_LAST) {
		return -EINVAL;
	}
	body[0] = 0u; /* shared address: every secondary */
	body[1] = RADIANT_LIGHT_PAGE_PHASE;
	body[2] = RADIANT_LIGHT_PHASE_SIGNATURE;
	body[3] = RADIANT_LIGHT_PHASE_VERSION;
	body[4] = (uint8_t)(p->mode | (p->sync_off ? RADIANT_LIGHT_PHASE_SYNC_OFF : 0u));
	body[5] = (uint8_t)(p->net_count & 0xFFu);
	body[6] = (uint8_t)(p->net_count >> 8);
	body[7] = p->sub;
	return 0;
}

int radiant_light_phase_decode(const uint8_t *body, struct radiant_light_phase *p)
{
	if (body == NULL || p == NULL || body[1] != RADIANT_LIGHT_PAGE_PHASE ||
	    body[2] != RADIANT_LIGHT_PHASE_SIGNATURE ||
	    body[3] != RADIANT_LIGHT_PHASE_VERSION) {
		return -EINVAL;
	}
	p->mode = (uint8_t)(body[4] & RADIANT_LIGHT_PHASE_MODE_MASK);
	p->sync_off = (body[4] & RADIANT_LIGHT_PHASE_SYNC_OFF) != 0u;
	p->net_count = (uint16_t)(body[5] | ((uint16_t)body[6] << 8));
	p->sub = body[7];
	return 0;
}

/* A main light's marker, for the message the frame goes out in: the one
 * after the tick that came before this call (ANT's buffered model). */
static int marker(struct radiant_light_master *m, uint8_t *body)
{
	struct radiant_light_phase p;
	uint32_t sub = ((uint32_t)m->phase_cnt * 256u + MSG_CNT / 2u) / MSG_CNT;

	p.mode = m->mode;
	/* The network leaves group sync as one unit (0xFA to the main). */
	p.sync_off = m->rider_sync_off;
	p.net_count = (uint16_t)(m->tick + 1u - m->phase_origin);
	if (sub == 256u) {
		sub = 0u;
		p.net_count++;
	}
	p.sub = (uint8_t)sub;
	m->marker_due = false;
	return radiant_light_phase_encode(&p, body);
}

int radiant_light_master_next_shared(struct radiant_light_master *m, uint8_t *body,
				     bool *acked)
{
	if (m == NULL || body == NULL || acked == NULL) {
		return -EINVAL;
	}
	*acked = false;
	if (m->role == RADIANT_LIGHT_SECONDARY) {
		if (m->sreq_left > 0u) {
			m->sreq_left--;
			if (page_for(m, m->sreq_page, m->sreq_desc, body)) {
				(void)radiant_profile_light_to_shared(body);
				return 0;
			}
			m->sreq_left = 0u;
		}
		page1(m, body);
		(void)radiant_profile_light_to_shared(body);
		return 0;
	}
	if (m->disc_left > 0u) {
		if (--m->disc_left == 0u) {
			/* This call is the last Disconnect's EVENT_TX: it has
			 * gone out. Closing with it still in the buffer would
			 * have dropped it (7.16.1 wants all four). */
			set_action(m, RADIANT_LIGHT_ACT_CLOSE_SHARED, 0u, 0u);
			return -EAGAIN;
		}
		(void)radiant_profile_light_encode_disconnect(0u, m->controller_id, body);
		(void)radiant_profile_light_to_shared(body);
		return 0;
	}
	if (m->role != RADIANT_LIGHT_MAIN || m->n_secondaries == 0u) {
		return -EAGAIN;
	}
	m->sm++;
	if (m->sm % RADIANT_LIGHT_PHASE_EVERY == 0u) {
		m->marker_due = true;
	}
	if (m->fwd_left > 0u) {
		/* The marker waits a message: delayed, never dropped. */
		m->fwd_left--;
		memcpy(body, m->fwd, 8u);
		*acked = m->fwd_acked;
		return 0;
	}
	if (m->marker_due) {
		return marker(m, body);
	}
	/* 7.3.3.2: page 70 to each secondary in turn, twice each. One that
	 * has not answered for RADIANT_LIGHT_MISSED_ROUNDS rounds is no
	 * longer relayed (it is still polled, so it can come back). */
	if (m->sec[m->poll_i].index == 0u) {
		/* Disconnected mid-round: index 0 would address every light. */
		m->poll_left = 0u;
	}
	if (m->poll_left == 0u) {
		struct radiant_light_secondary *sec;
		uint8_t k;

		for (k = 0u; k < m->n_secondaries; k++) {
			m->poll_i = (uint8_t)((m->poll_i + 1u) % m->n_secondaries);
			if (m->sec[m->poll_i].index != 0u) {
				break;
			}
		}
		if (k == m->n_secondaries) {
			/* Every secondary disconnected: the marker alone. */
			return marker(m, body);
		}
		sec = &m->sec[m->poll_i];
		if (sec->missed < 0xFFu) {
			sec->missed++;
		}
		if (sec->missed > RADIANT_LIGHT_MISSED_ROUNDS) {
			sec->heard = false;
		}
		m->poll_left = 2u;
		if (sec->repeats > 0u && sec->behind &&
		    m->sm - m->again_sm <= RADIANT_LIGHT_REPEAT_MSGS) {
			/* It answered without the last command: once more, then
			 * its polls, which show whether it came. */
			sec->repeats--;
			sec->behind = false;
			memcpy(body, m->again, 8u);
			body[0] = sec->index;
			return 0;
		}
	}
	m->poll_left--;
	(void)radiant_profile_light_encode_request(m->sec[m->poll_i].index,
						   RADIANT_PROFILE_LIGHT_PAGE_STATE, 0xFFu,
						   0x01u, body);
	(void)radiant_profile_light_to_shared(body);
	return 0;
}

int radiant_light_master_rx_shared(struct radiant_light_master *m, const uint8_t *body)
{
	uint8_t b[8];
	struct radiant_light_phase p;

	if (m == NULL || body == NULL) {
		return -EINVAL;
	}
	if (m->role == RADIANT_LIGHT_MAIN) {
		struct radiant_light_secondary *sec;

		memcpy(b, body, 8u);
		radiant_profile_light_from_shared(b);
		sec = find_sec(m, b[1]);
		if (b[0] != RADIANT_PROFILE_LIGHT_PAGE_STATE || sec == NULL) {
			return -ENOTSUP;
		}
		check_repeat(m, sec, b);
		memcpy(sec->page1, b, 8u);
		sec->heard = true;
		sec->missed = 0u;
		return 0;
	}
	if (m->role != RADIANT_LIGHT_SECONDARY) {
		return -ENOTSUP;
	}
	if (radiant_light_phase_decode(body, &p) == 0) {
		/* The network clock, whatever mode either light runs. This
		 * message is already counted (radiant_light_master_tick()'s
		 * order), so the count is now's; the latest marker wins. */
		uint16_t cnt = (uint16_t)(((uint32_t)p.sub * MSG_CNT + 128u) / 256u);
		int32_t ahead = (int32_t)(int16_t)(uint16_t)(m->tick - m->phase_origin - p.net_count) *
					(int32_t)MSG_CNT +
				((int32_t)m->phase_cnt - (int32_t)cnt);

		if (m->locked && ahead > RADIANT_LIGHT_MARKER_JITTER &&
		    ahead < (int32_t)(RADIANT_LIGHT_SYNC_CYCLE / 2u) && has_phase(m)) {
			/* Ahead (its main held, or a tick too many): hold lit
			 * segments rather than jump back over a dark one. Within
			 * a marker's jitter, set: a dark segment grows by under
			 * 1 ms. */
			m->hold_left = (uint32_t)ahead;
		} else {
			m->phase_origin = m->tick - p.net_count;
			m->phase_cnt = cnt;
			m->hold_left = 0u;
			pat_rebase(m);
		}
		m->corr_set = false; /* the marker's phase wins */
		m->drift = 0;
		m->locked = true;
		m->marker_heard = true;
		m->marker_tick = m->tick;
		m->main_sync_off = p.sync_off;
		return 0;
	}
	memcpy(b, body, 8u);
	radiant_profile_light_from_shared(b);
	switch (b[0]) {
	case RADIANT_PROFILE_LIGHT_PAGE_SETTINGS:
		return rx_settings(m, b);
	case RADIANT_PROFILE_LIGHT_PAGE_DISCONNECT:
		return rx_disconnect(m, b, true);
	case RADIANT_PROFILE_LIGHT_PAGE_REQUEST:
		return rx_request(m, b, true);
	default:
		return -ENOTSUP;
	}
}

void radiant_light_master_shared_lost(struct radiant_light_master *m)
{
	if (m != NULL && m->role == RADIANT_LIGHT_SECONDARY) {
		to_unconnected(m, false);
	}
}

enum radiant_light_action radiant_light_master_action(struct radiant_light_master *m,
						      struct radiant_light_action_args *args)
{
	enum radiant_light_action a;

	if (m == NULL) {
		return RADIANT_LIGHT_ACT_NONE;
	}
	a = m->action;
	if (args != NULL) {
		*args = m->action_args;
	}
	m->action = RADIANT_LIGHT_ACT_NONE;
	return a;
}

void radiant_light_master_set_battery(struct radiant_light_master *m, uint8_t level)
{
	if (m != NULL && level >= RADIANT_PROFILE_LIGHT_BATTERY_NEW &&
	    level <= RADIANT_PROFILE_LIGHT_BATTERY_INVALID && level != m->battery) {
		m->battery = level;
		event(m);
	}
}

static uint64_t ticks_us(uint32_t ticks)
{
	return ((uint64_t)ticks * MSG_US_NUM) / MSG_US_DEN;
}

/* The current mode's pattern: the copy, or (a mode set some other way, as
 * a test does) one made in `tmp`. n == 0 for off, steady, random. */
static const struct radiant_light_pattern *pattern(const struct radiant_light_master *m,
						   struct radiant_light_pattern *tmp)
{
	if (m->pat.valid && m->pat.mode == m->mode) {
		return &m->pat;
	}
	pat_fill(m, tmp);
	return tmp;
}

static bool has_phase(const struct radiant_light_master *m)
{
	struct radiant_light_pattern t;

	return pattern(m, &t)->n != 0u;
}

/* Position at the last tick, in us from network count 0 (mod 8168 s). */
static uint64_t base_us(const struct radiant_light_master *m)
{
	return ticks_us((uint16_t)(m->tick - m->phase_origin)) + cnt_us(m->phase_cnt);
}

/* Microseconds of the first `us` after the last tick that a hold keeps the
 * pattern still: only while the PATTERN is lit, and no more than the hold
 * owed and this cycle's budget allow. An off segment is never lengthened. */
static uint64_t held_us(const struct radiant_light_master *m,
			const struct radiant_light_pattern *pat, uint64_t us)
{
	uint64_t allow = cnt_us(m->hold_left < m->hold_budget ? m->hold_left : m->hold_budget);
	uint64_t period = pat->period_us;
	uint64_t seg_us = pat->seg_us;
	uint64_t p = base_us(m);
	uint64_t held = 0u;

	/* Two periods reach a lit segment if the pattern has one. */
	for (uint32_t k = 0u; k < 2u * pat->n + 2u && us > 0u && held < allow; k++) {
		uint64_t q = p % period;

		if (pat->seg[q / seg_us] != RADIANT_PROFILE_LIGHT_LEVEL_OFF) {
			uint64_t h = us < allow - held ? us : allow - held;

			held += h;
			us -= h;
		} else {
			uint64_t adv = seg_us - q % seg_us;

			adv = us < adv ? us : adv;
			p += adv;
			us -= adv;
		}
	}
	return held;
}

void radiant_light_master_tick(struct radiant_light_master *m)
{
	struct radiant_profile_light_mode_desc d;
	struct radiant_light_pattern t;
	const struct radiant_light_pattern *pat;

	if (m == NULL) {
		return;
	}
	if (m->hold_left > 0u) {
		/* Commit what the last message held (its level() already
		 * showed it), so the marker and 0xF9 carry the light's phase. */
		uint32_t c = m->hold_left;

		pat = pattern(m, &t);
		if (pat->n != 0u) {
			uint64_t h = held_us(m, pat, MSG_US);

			/* Rounded down, and 2 us short of the floors in base_us(): a
			 * hold that ends the message frozen at a flash's first
			 * instant must leave the position inside the flash, not a
			 * count before it in the dark segment (a 1 ms blip). */
			c = (uint32_t)(((h > 2u ? h - 2u : 0u) * 512u) / 15625u);
			c = c < m->hold_left ? c : m->hold_left;
			c = c < m->hold_budget ? c : m->hold_budget;
			if (c > 0u && m->hold_budget == RADIANT_LIGHT_HOLD_BUDGET) {
				/* First use of a full budget: its cycle starts. */
				m->refill_tick = m->tick;
			}
			m->hold_budget -= c;
			m->held_cycle += c;
		}
		/* A mode with no phase takes the rest at once. */
		shift_phase(m, -(int32_t)c);
		m->hold_left -= c;
		if (m->hold_left < 2u) {
			m->hold_left = 0u; /* the rounding's last 60 us: dropped */
		}
	}
	if (m->corr_set) {
		/* A group correction, from this message's first instant. */
		m->corr_set = false;
		m->hold_left = 0u;
		if (m->corr < 0 && has_phase(m)) {
			/* Back: held while lit, so no dark segment grows. */
			m->hold_left = (uint32_t)-m->corr;
		} else {
			shift_phase(m, m->corr);
		}
	}
	if (m->drift != 0) {
		int32_t c = m->drift;

		m->drift = 0;
		if (c < 0 && has_phase(m)) {
			m->hold_left += (uint32_t)-c;
		} else if (c > 0 && m->hold_left > 0u) {
			uint32_t off = (uint32_t)c < m->hold_left ? (uint32_t)c : m->hold_left;

			m->hold_left -= off;
			shift_phase(m, c - (int32_t)off);
		} else {
			shift_phase(m, c);
		}
	}
	m->tick++;
	pat_rebase(m);
	{
		/* The hold budget comes back at a tick in an off segment, once
		 * RADIANT_LIGHT_HOLD_CYCLE_MSGS have passed since it was first
		 * spent: a flash runs at
		 * most RADIANT_LIGHT_HOLD_BUDGET longer, as the budget never
		 * comes back while one is lit. A pattern that is never dark
		 * has no flash to stretch: every cycle. One whose dark
		 * segments all fall between ticks: every 4 cycles (8 s). */
		bool dark = false;
		bool has_dark = false;
		uint32_t since = m->tick - m->refill_tick;

		pat = pattern(m, &t);
		if (pat->n != 0u) {
			for (uint8_t i = 0u; i < pat->n; i++) {
				has_dark = has_dark || pat->seg[i] == RADIANT_PROFILE_LIGHT_LEVEL_OFF;
			}
			dark = radiant_light_master_level(m, 0u, NULL) ==
			       RADIANT_PROFILE_LIGHT_LEVEL_OFF;
		}
		if (since >= 4u * RADIANT_LIGHT_HOLD_CYCLE_MSGS ||
		    (since >= RADIANT_LIGHT_HOLD_CYCLE_MSGS && (dark || !has_dark))) {
			if (m->held_cycle > m->held_max) {
				m->held_max = m->held_cycle;
			}
			m->held_cycle = 0u;
			m->hold_budget = RADIANT_LIGHT_HOLD_BUDGET;
			m->refill_tick = m->tick;
		}
	}
	/* A timed mode (Table 5-1: self-cancelling turn signals, 4 s) ends
	 * by returning to the mode before it. */
	if (m->mode != 0u && radiant_light_master_mode_desc(m, m->mode, &d) == 0 &&
	    d.duration_s != 0u &&
	    ticks_us(m->tick - m->mode_start) >= (uint64_t)d.duration_s * 1000000u) {
		uint8_t intensity = m->prev_intensity;

		set_mode(m, m->prev_mode);
		m->intensity = intensity;
		output(m);
		event(m);
	}
	{
		/* Overrides run out at a tick. */
		bool was = brake_shown(m);

		for (uint8_t i = 0u; i < RADIANT_LIGHT_OVERRIDES; i++) {
			if (m->ovr_left[i] != 0u && m->ovr_left[i] != RADIANT_LIGHT_OVR_UNTIL_CLEARED) {
				m->ovr_left[i]--;
			}
		}
		if (brake_shown(m) != was) {
			event(m);
		}
	}
}

uint8_t radiant_light_master_level(const struct radiant_light_master *m, uint32_t us,
				   uint8_t *segment)
{
	struct radiant_light_pattern t;
	const struct radiant_light_pattern *p;
	uint32_t q;
	uint8_t  s;

	if (segment != NULL) {
		*segment = 0u;
	}
	if (m == NULL) {
		return RADIANT_PROFILE_LIGHT_LEVEL_OFF;
	}
	p = pattern(m, &t);
	if (p->n == 0u) {
		return p->steady;
	}
	if (p == &m->pat && m->hold_left == 0u &&
	    p->since == (uint16_t)(m->tick - m->phase_origin) && p->cnt == m->phase_cnt) {
		/* The LED's sample (2 kHz): 32-bit, from the copy. */
		q = p->base_us + us % p->period_us;
		if (q >= p->period_us) {
			q -= p->period_us;
		}
	} else {
		/* The network count: 16 bits wrap at 8168 s, a whole number of
		 * every period that divides 2 s, so the pattern runs on across
		 * the wrap. A hold keeps a lit segment on for longer. */
		q = (uint32_t)((base_us(m) + us - (m->hold_left > 0u ? held_us(m, p, us) : 0u)) %
			       p->period_us);
	}
	s = (uint8_t)(q / p->seg_us);
	if (segment != NULL) {
		*segment = s;
	}
	return p->seg[s];
}

uint16_t radiant_light_master_cycle_pos(const struct radiant_light_master *m, uint32_t us)
{
	struct radiant_light_pattern t;
	uint64_t run = us;

	if (m == NULL) {
		return 0u;
	}
	if (m->hold_left > 0u) {
		const struct radiant_light_pattern *pat = pattern(m, &t);

		if (pat->n != 0u) {
			run -= held_us(m, pat, us);
		}
	}
	/* 65536 messages of 4084 counts are a whole number of 2 s cycles. */
	return (uint16_t)((uint32_t)(uint16_t)(m->tick - m->phase_origin) * MSG_CNT +
			  m->phase_cnt + us_cnt(run));
}

enum radiant_light_sync_role radiant_light_master_group_role(const struct radiant_light_master *m)
{
	if (m == NULL || !group_on(m) || m->mode == 0u) {
		return RADIANT_LIGHT_SYNC_OFF;
	}
	if (m->role == RADIANT_LIGHT_SECONDARY &&
	    m->tick - m->marker_tick < RADIANT_LIGHT_FOREIGN_MSGS) {
		/* Following its RadiANT main; or just connected, waiting to
		 * learn whether the main sends markers. */
		return !m->marker_heard || m->main_sync_off ? RADIANT_LIGHT_SYNC_OFF
							     : RADIANT_LIGHT_SYNC_FOLLOW;
	}
	return RADIANT_LIGHT_SYNC_LEAD;
}

void radiant_light_master_group_set(struct radiant_light_master *m, uint16_t domain,
				    uint8_t age_byte)
{
	if (m != NULL) {
		m->group_domain = domain;
		m->group_age = age_byte;
	}
}

void radiant_light_master_group_correct(struct radiant_light_master *m, int32_t counts)
{
	if (m == NULL) {
		return;
	}
	m->corr = counts;
	m->corr_set = true;
}

void radiant_light_master_group_drift(struct radiant_light_master *m, int32_t counts)
{
	if (m != NULL) {
		m->drift += counts;
	}
}

bool radiant_light_master_group_busy(const struct radiant_light_master *m)
{
	/* A small hold finishes within a flash; the 0xF9 goes on meanwhile. */
	return m != NULL &&
	       (m->hold_left > (uint32_t)RADIANT_LIGHT_SYNC_SMALL ||
		(m->corr_set && m->corr < -RADIANT_LIGHT_SYNC_SMALL && has_phase(m)));
}

uint8_t radiant_light_master_overrides(const struct radiant_light_master *m)
{
	uint8_t mask = 0u;

	if (m == NULL || m->mode == 0u) {
		return 0u; /* off stays dark */
	}
	for (uint8_t i = 0u; i < RADIANT_LIGHT_OVERRIDES; i++) {
		if (m->ovr_left[i] != 0u) {
			mask |= (uint8_t)(1u << i);
		}
	}
	return mask;
}

uint8_t radiant_light_master_output(const struct radiant_light_master *m, uint32_t us)
{
	uint8_t level = radiant_light_master_level(m, us, NULL);

	if (m == NULL || m->mode == 0u) {
		return level;
	}
	for (uint8_t i = 0u; i < RADIANT_LIGHT_OVERRIDES; i++) {
		if (m->ovr_left[i] != 0u && m->ovr_level[i] > level) {
			level = m->ovr_level[i];
		}
	}
	return level;
}

int radiant_light_master_override(struct radiant_light_master *m, uint8_t src, uint8_t level,
				  uint16_t ms)
{
	if (m == NULL || src >= RADIANT_LIGHT_OVERRIDES ||
	    level > RADIANT_PROFILE_LIGHT_LEVEL_HIGH) {
		return -EINVAL;
	}
	set_override(m, src, level, ms);
	return 0;
}
