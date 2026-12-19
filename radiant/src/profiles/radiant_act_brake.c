/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_brake.c - the brake kind (docs/radiant-future-components.md
 * section 3) on radiant_act_core. See radiant_act_brake.h.
 *
 * Provenance: this project's own specification; the reference model is
 * tools/ant_component.py class Brake, followed rule for rule (the parity
 * run tools/ec_kind_parity.py replays it against this file). No ANT+
 * document was read for it.
 *
 * Kernel-free: no kernel call, no allocation, no clock read.
 */
#include <errno.h>
#include <string.h>

#include <radiant/radiant_act_brake.h>

#define ST(x)  RADIANT_ACT_##x
#define R(x)   RADIANT_ACT_R_##x
#define B(x)   RADIANT_ACT_BRAKE_##x

/* Units of the brake's parameters (the model's U_MM, U_001MM, U_01C). */
#define U_MM    6u
#define U_001MM 8u
#define U_01C   11u

#define PD_S (RADIANT_ACT_PD_WRITABLE | RADIANT_ACT_PD_PERSISTS | \
	      RADIANT_ACT_PD_HAS_MIN | RADIANT_ACT_PD_HAS_MAX | \
	      RADIANT_ACT_PD_HAS_DEF | RADIANT_ACT_PD_STATIONARY)

/* The 0xFFFD of a 16-bit field the brake does not measure. */
#define NS16 0xFFFDu

static struct radiant_act_brake *st(struct radiant_act_core *c)
{
	return c->kind_state;
}

static uint8_t lo(uint32_t v)
{
	return (uint8_t)(v & 0xFFu);
}

static uint8_t hi(uint32_t v)
{
	return (uint8_t)((v >> 8) & 0xFFu);
}

static uint16_t le16(const uint8_t *b)
{
	return (uint16_t)(b[0] | (uint16_t)(b[1] << 8));
}

/* ── Codecs ─────────────────────────────────────────────────────────────── */

void radiant_act_brake_p1_encode(const struct radiant_act_brake_p1 *p,
				 uint8_t out[8])
{
	out[0] = RADIANT_ACT_PAGE_STATE;
	out[1] = (uint8_t)((p->seq & 0x0Fu) | ((p->demand & 3u) << 4) |
			   ((p->engagement & 3u) << 6));
	out[2] = lo(p->count);
	out[3] = hi(p->count);
	out[4] = p->change_age;
	out[5] = p->effort;
	out[6] = (uint8_t)((p->abs & 7u) | (p->fault ? 0x08u : 0u) |
			   (p->calibration_needed ? 0x10u : 0u));
	out[7] = 0xFF;
}

int radiant_act_brake_p1_decode(const uint8_t in[8],
				struct radiant_act_brake_p1 *p)
{
	if (in[0] != RADIANT_ACT_PAGE_STATE) {
		return -EINVAL;
	}
	p->seq = in[1] & 0x0Fu;
	p->demand = (in[1] >> 4) & 3u;
	p->engagement = (in[1] >> 6) & 3u;
	p->count = le16(&in[2]);
	p->change_age = in[4];
	p->effort = in[5];
	p->abs = in[6] & 7u;
	p->fault = (in[6] & 0x08u) != 0u;
	p->calibration_needed = (in[6] & 0x10u) != 0u;
	return 0;
}

void radiant_act_brake_p2_encode(const struct radiant_act_brake_p2 *p,
				 uint8_t out[8])
{
	out[0] = 2u;
	out[1] = (uint8_t)((p->seq & 0x0Fu) | (uint8_t)(p->category << 4));
	out[2] = p->abs_mode;
	out[3] = lo(p->episodes);
	out[4] = hi(p->episodes);
	out[5] = lo(p->cycles);
	out[6] = hi(p->cycles);
	out[7] = p->wheel_lift;
}

int radiant_act_brake_p2_decode(const uint8_t in[8],
				struct radiant_act_brake_p2 *p)
{
	if (in[0] != 2u) {
		return -EINVAL;
	}
	p->seq = in[1] & 0x0Fu;
	p->category = in[1] >> 4;
	p->abs_mode = in[2];
	p->episodes = le16(&in[3]);
	p->cycles = le16(&in[5]);
	p->wheel_lift = in[7];
	return 0;
}

void radiant_act_brake_summary_encode(const struct radiant_act_brake_summary *s,
				      uint8_t page, uint8_t out[8])
{
	memset(out, 0xFF, 8);
	out[0] = page;
	if (page == 3u) {
		out[1] = lo(s->number);
		out[2] = hi(s->number);
		out[3] = lo(s->start);
		out[4] = hi(s->start);
		out[5] = (uint8_t)((s->start >> 16) & 0xFFu);
		out[6] = lo(s->duration);
		out[7] = hi(s->duration);
	} else if (page == 4u) {
		out[1] = lo(s->number);
		out[2] = s->peak_effort;
		out[3] = s->episodes;
		out[4] = lo(s->entry_speed);
		out[5] = hi(s->entry_speed);
		out[6] = lo(s->exit_speed);
		out[7] = hi(s->exit_speed);
	} else if (page == 5u) {
		out[1] = lo(s->number);
		out[2] = lo(s->distance);
		out[3] = hi(s->distance);
		out[4] = lo(s->work);
		out[5] = hi(s->work);
	}
}

int radiant_act_brake_summary_decode(const uint8_t in[8],
				     struct radiant_act_brake_summary *s)
{
	switch (in[0]) {
	case 3u:
		s->number = le16(&in[1]);
		s->start = (uint32_t)in[3] | (uint32_t)in[4] << 8 |
			   (uint32_t)in[5] << 16;
		s->duration = le16(&in[6]);
		return 0;
	case 4u:
		s->number = in[1];
		s->peak_effort = in[2];
		s->episodes = in[3];
		s->entry_speed = le16(&in[4]);
		s->exit_speed = le16(&in[6]);
		return 0;
	case 5u:
		s->number = in[1];
		s->distance = le16(&in[2]);
		s->work = le16(&in[4]);
		return 0;
	default:
		return -EINVAL;
	}
}

void radiant_act_brake_decl16_encode(const struct radiant_act_brake_sources *s,
				     uint8_t out[8])
{
	const uint8_t v[4] = { s->demand, s->engagement, s->effort,
			       s->refresh_10ms };

	radiant_act_p57_encode(16u, v, sizeof(v), out);
}

int radiant_act_brake_decl16_decode(const uint8_t in[8],
				    struct radiant_act_brake_sources *s)
{
	if (in[0] != RADIANT_ACT_PAGE_DECLARATION || in[1] != 16u) {
		return -EINVAL;
	}
	s->demand = in[2];
	s->engagement = in[3];
	s->effort = in[4];
	s->refresh_10ms = in[5];
	return 0;
}

void radiant_act_brake_decl17_encode(uint8_t quantity, uint16_t full_scale,
				     uint8_t out[8])
{
	const uint8_t v[3] = { quantity, lo(full_scale), hi(full_scale) };

	radiant_act_p57_encode(17u, v, sizeof(v), out);
}

int radiant_act_brake_decl17_decode(const uint8_t in[8], uint8_t *quantity,
				    uint16_t *full_scale)
{
	if (in[0] != RADIANT_ACT_PAGE_DECLARATION || in[1] != 17u) {
		return -EINVAL;
	}
	*quantity = in[2];
	*full_scale = le16(&in[3]);
	return 0;
}

#define DATA_FIXED   8u
#define DATA_ABS     7u
#define DATA_SUMMARY 13u
#define DATA_DIST    4u

int radiant_act_brake_data_encode(const struct radiant_act_brake_data *d,
				  uint8_t *out, size_t cap)
{
	size_t n = DATA_FIXED;
	uint16_t f = d->flags;

	if ((f & ~(uint16_t)(B(DATA_ABS) | B(DATA_SUMMARY) | B(DATA_DISTANCE))) != 0u) {
		return -EINVAL;
	}
	if ((f & B(DATA_ABS)) != 0u) {
		n += DATA_ABS;
	}
	if ((f & B(DATA_SUMMARY)) != 0u) {
		n += DATA_SUMMARY;
	}
	if ((f & B(DATA_DISTANCE)) != 0u) {
		n += DATA_DIST;
	}
	if (cap < n) {
		return -EINVAL;
	}
	out[0] = lo(f);
	out[1] = hi(f);
	out[2] = d->signals;
	out[3] = lo(d->count);
	out[4] = hi(d->count);
	out[5] = d->change_age;
	out[6] = d->effort;
	out[7] = d->status;
	n = DATA_FIXED;
	if ((f & B(DATA_ABS)) != 0u) {
		out[n++] = d->abs.category;
		out[n++] = d->abs.abs_mode;
		out[n++] = lo(d->abs.episodes);
		out[n++] = hi(d->abs.episodes);
		out[n++] = lo(d->abs.cycles);
		out[n++] = hi(d->abs.cycles);
		out[n++] = d->abs.wheel_lift;
	}
	if ((f & B(DATA_SUMMARY)) != 0u) {
		out[n++] = lo(d->app.number);
		out[n++] = hi(d->app.number);
		out[n++] = lo(d->app.start);
		out[n++] = hi(d->app.start);
		out[n++] = (uint8_t)((d->app.start >> 16) & 0xFFu);
		out[n++] = lo(d->app.duration);
		out[n++] = hi(d->app.duration);
		out[n++] = d->app.peak_effort;
		out[n++] = d->app.episodes;
		out[n++] = lo(d->app.entry_speed);
		out[n++] = hi(d->app.entry_speed);
		out[n++] = lo(d->app.exit_speed);
		out[n++] = hi(d->app.exit_speed);
	}
	if ((f & B(DATA_DISTANCE)) != 0u) {
		out[n++] = lo(d->app.distance);
		out[n++] = hi(d->app.distance);
		out[n++] = lo(d->app.work);
		out[n++] = hi(d->app.work);
	}
	return (int)n;
}

int radiant_act_brake_data_decode(const uint8_t *v, size_t len,
				  struct radiant_act_brake_data *d)
{
	size_t n = DATA_FIXED;

	memset(d, 0, sizeof(*d));
	d->unknown_flag = -1;
	if (len < DATA_FIXED) {
		return -EINVAL;
	}
	d->flags = le16(&v[0]);
	d->signals = v[2];
	d->count = le16(&v[3]);
	d->change_age = v[5];
	d->effort = v[6];
	d->status = v[7];
	for (int bit = 0; bit < 16; bit++) {
		if (((d->flags >> bit) & 1u) == 0u) {
			continue;
		}
		if (bit == 0) {
			if (len < n + DATA_ABS) {
				return -EINVAL;
			}
			d->abs.category = v[n];
			d->abs.abs_mode = v[n + 1u];
			d->abs.episodes = le16(&v[n + 2u]);
			d->abs.cycles = le16(&v[n + 4u]);
			d->abs.wheel_lift = v[n + 6u];
			n += DATA_ABS;
		} else if (bit == 1) {
			if (len < n + DATA_SUMMARY) {
				return -EINVAL;
			}
			d->app.number = le16(&v[n]);
			d->app.start = (uint32_t)v[n + 2u] |
				       (uint32_t)v[n + 3u] << 8 |
				       (uint32_t)v[n + 4u] << 16;
			d->app.duration = le16(&v[n + 5u]);
			d->app.peak_effort = v[n + 7u];
			d->app.episodes = v[n + 8u];
			d->app.entry_speed = le16(&v[n + 9u]);
			d->app.exit_speed = le16(&v[n + 11u]);
			n += DATA_SUMMARY;
		} else if (bit == 2) {
			if (len < n + DATA_DIST) {
				return -EINVAL;
			}
			d->app.distance = le16(&v[n]);
			d->app.work = le16(&v[n + 2u]);
			n += DATA_DIST;
		} else {
			/* bit 3 (records) and the reserved bits: the parse stops
			 * here and keeps what it has (12.2) */
			d->unknown_flag = bit;
			break;
		}
	}
	return 0;
}

/* ── Parameters (3.12) ──────────────────────────────────────────────────── */

static const char *const abs_names[] = { "Off", "Road", "Trail", "Wet", NULL };

static const struct radiant_act_param_def brake_params[] = {
	{ B(P_THRESHOLD), RADIANT_ACT_T_U8, RADIANT_ACT_U_PCT, PD_S,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 1, 0, 100, 0, 10,
	  "engagement threshold", NULL },
	{ B(P_WHEEL), RADIANT_ACT_T_U16, U_MM, PD_S, RADIANT_ACT_SETCLS_CONFIG,
	  0, 2, 500, 3500, 0, 2100, "wheel circumference", NULL },
	{ B(P_REFRESH), RADIANT_ACT_T_U8, RADIANT_ACT_U_10MS, PD_S,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 1, B(REFRESH_MIN_10MS), 100, 0,
	  B(REFRESH_MIN_10MS), "refresh interval", NULL },
	{ B(P_PAD_WEAR), RADIANT_ACT_T_U16, U_001MM, PD_S,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 2, 0, 0xFFFC, 0, 100, "pad wear warning",
	  NULL },
	{ B(P_OVER_TEMP), RADIANT_ACT_T_S16, U_01C, PD_S,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 2, 0, 3000, 0, 2000, "over-temperature",
	  NULL },
	/* read only: set with SET_ABS_MODE (0x10) */
	{ B(P_ABS_MODE), RADIANT_ACT_T_ENUM, RADIANT_ACT_U_NONE,
	  PD_S & ~RADIANT_ACT_PD_WRITABLE, RADIANT_ACT_SETCLS_CONFIG, 0, 1, 0, 3,
	  0, 1, "ABS mode", abs_names },
};

#define NPARAMS (sizeof(brake_params) / sizeof(brake_params[0]))

static int64_t param(const struct radiant_act_core *c, uint8_t pid, int64_t dflt)
{
	int64_t v;

	return radiant_act_param(c, pid, &v) ? v : dflt;
}

/* The core keeps kind parameter i at params[10 + i]. */
static void put_param(struct radiant_act_core *c, uint8_t pid, int64_t v)
{
	for (uint8_t i = 0; i < NPARAMS; i++) {
		if (brake_params[i].pid == pid) {
			c->params[10u + i] = v;
			c->params_set |= 1u << (10u + i);
			return;
		}
	}
}

/* Page 2 byte 1 bits 4-7: the category of each of the maker's modes (Off,
 * Road, Trail, Wet). Off is ABS state 4 on page 1, not a category: mode 0
 * reads "other". Not settled by the spec: see the model's ABS_CATEGORY. */
static uint8_t abs_category(int64_t mode)
{
	static const uint8_t cat[4] = { 0u, 1u, 2u, 3u };

	return mode >= 0 && mode < 4 ? cat[mode] : 15u;
}

/* ── The signals (3.3) ──────────────────────────────────────────────────── */

int radiant_act_brake_application_signal(const struct radiant_act_brake *b)
{
	if (b->engagement <= B(APPLIED)) {
		return b->engagement;
	}
	if (b->demand <= B(APPLIED)) {
		return b->demand;
	}
	return -1;
}

static void notify(struct radiant_act_core *c, struct radiant_act_brake *b)
{
	uint8_t v[RADIANT_ACT_BRAKE_DATA_MAX];
	int n;

	if (b->notify == NULL || !c->cfg.has_ble) {
		return;
	}
	n = radiant_act_brake_data(c, v, sizeof(v));
	if (n > 0) {
		b->notify(b->notify_user, v, (size_t)n);
	}
}

static void push_summary(struct radiant_act_brake *b)
{
	struct radiant_act_brake_app *s;

	if (b->sum_n == RADIANT_ACT_BRAKE_SUMMARIES) {
		b->sum_head = (uint8_t)((b->sum_head + 1u) % RADIANT_ACT_BRAKE_SUMMARIES);
		b->sum_n--;
		b->sum_dropped++;
	}
	s = &b->summaries[(b->sum_head + b->sum_n) % RADIANT_ACT_BRAKE_SUMMARIES];
	*s = b->application;
	s->passes = RADIANT_ACT_BRAKE_SUMMARY_PASSES;
	s->next = 0u;
	b->sum_n++;
}

/* The model's _signals_changed: a new effort reading, then the application
 * signal; an edge starts or ends an application. */
static void signals_changed(struct radiant_act_core *c, int effort)
{
	struct radiant_act_brake *b = st(c);
	int sig;

	/* 3.6 byte 5: 0-100 %, 0xFE not available, 0xFF unknown; any other
	 * value is no reading */
	if (effort >= 0 && (effort <= 100 || effort == B(EFFORT_NA) ||
			    effort == 0xFF) &&
	    b->effort_source != B(SRC_NONE)) {
		b->effort = (uint8_t)effort;
	}
	sig = radiant_act_brake_application_signal(b);
	if (sig < 0) {
		sig = 0;   /* neither available: the relay treats it as silent */
	}
	if ((uint8_t)sig == b->app_signal) {
		radiant_act_state_page_changed(c);
		notify(c, b);
		return;
	}
	b->app_signal = (uint8_t)sig;
	b->has_change = true;
	b->change_t = c->now;
	b->edge_left = RADIANT_ACT_BRAKE_REPEAT_AFTER_EDGE;
	if (sig != 0) {
		b->application.used = true;
		b->application.number = b->count;
		b->application.start = c->now;
		b->application.duration = 0;
		b->application.peak = b->effort <= 100u ? b->effort : 0u;
		b->application.episodes = 0u;
		b->count = (uint16_t)(b->count + 1u);
	} else if (b->application.used) {
		struct radiant_act_brake_app *a = &b->application;
		uint8_t ev[4];

		a->duration = c->now - a->start;
		push_summary(b);
		ev[0] = lo(a->number);
		ev[1] = hi(a->number);
		ev[2] = a->peak;
		ev[3] = a->episodes;
		(void)radiant_act_log_event(c, B(EV_SUMMARY), ev, sizeof(ev));
		a->used = false;
	}
	radiant_act_state_page_changed(c);
	notify(c, b);
}

static bool available(uint8_t sig)
{
	return sig <= B(APPLIED);
}

static void peak(struct radiant_act_brake *b, int effort)
{
	if (b->application.used && effort >= 0 && effort <= 100 &&
	    (uint8_t)effort > b->application.peak) {
		b->application.peak = (uint8_t)effort;
	}
}

void radiant_act_brake_lever(struct radiant_act_core *c, radiant_act_ms_t now,
			     bool pressed, int effort)
{
	struct radiant_act_brake *b = st(c);

	c->now = now;
	if (available(b->demand)) {
		b->demand = pressed ? B(APPLIED) : B(RELEASED);
	}
	signals_changed(c, effort);
}

void radiant_act_brake_engage(struct radiant_act_core *c, radiant_act_ms_t now,
			      bool engaged, int effort)
{
	struct radiant_act_brake *b = st(c);

	c->now = now;
	if (available(b->engagement)) {
		b->engagement = engaged ? B(APPLIED) : B(RELEASED);
	}
	peak(b, effort);
	signals_changed(c, effort);
}

void radiant_act_brake_apply(struct radiant_act_core *c, radiant_act_ms_t now,
			     bool applied, int effort)
{
	struct radiant_act_brake *b = st(c);

	c->now = now;
	if (available(b->demand)) {
		b->demand = applied ? B(APPLIED) : B(RELEASED);
	}
	if (available(b->engagement)) {
		b->engagement = applied ? B(APPLIED) : B(RELEASED);
	}
	signals_changed(c, effort);
	peak(b, effort);
}

void radiant_act_brake_engagement_sensor(struct radiant_act_core *c,
					 radiant_act_ms_t now, bool ok,
					 bool effort_too)
{
	struct radiant_act_brake *b = st(c);
	/* degraded, sensor, disconnected (2.14) */
	const struct radiant_act_fault rec = { 1u, 4u, 3u, 0xFFu };

	c->now = now;
	if (b->engagement_source == B(SRC_NONE)) {
		return;
	}
	if (!ok) {
		b->engagement = B(NOT_AVAILABLE);
		if (effort_too && b->effort_source != B(SRC_NONE)) {
			b->effort = B(EFFORT_NA);
		}
		radiant_act_raise_fault(c, &rec, false);
	} else {
		/* As the model: engagement resumes at the lever's state. */
		b->engagement = available(b->demand) ? b->demand : B(RELEASED);
		/* unknown until the sensor's next reading (3.6 byte 5) */
		if (effort_too && b->effort_source != B(SRC_NONE) &&
		    b->effort == B(EFFORT_NA)) {
			b->effort = 0xFFu;
		}
		(void)radiant_act_clear_fault(c, &rec);
	}
	signals_changed(c, -1);
}

/* OWNER-PENDING: abs-engagement-through-cycles */
/* Under ABS, engagement stays applied through each modulation cycle: a
 * cycle is not a new application, so a cycle touches neither the signals
 * nor the application count (the model's choice, 3.3 "demand stays on
 * while engagement and effort vary"). */
void radiant_act_brake_abs_cycle(struct radiant_act_core *c,
				 radiant_act_ms_t now)
{
	struct radiant_act_brake *b = st(c);

	c->now = now;
	if (!b->abs_fitted) {
		return;
	}
	if (!b->in_episode) {
		b->in_episode = true;
		b->episode_t = now;
		b->abs_state = B(ABS_INTERVENING);
		b->episodes = (uint16_t)(b->episodes + 1u);
		if (b->application.used && b->application.episodes < 0xFFu) {
			b->application.episodes++;
		}
	}
	b->cycles = (uint16_t)(b->cycles + 1u);
	/* page 2's counts: a new snapshot (actuator 12.5) */
	radiant_act_state_page_changed(c);
}

void radiant_act_brake_abs_end(struct radiant_act_core *c, radiant_act_ms_t now)
{
	struct radiant_act_brake *b = st(c);
	radiant_act_ms_t d;
	uint8_t ev[4];

	c->now = now;
	if (!b->in_episode) {
		return;
	}
	b->in_episode = false;
	b->abs_state = B(ABS_READY);
	/* event 17: the episode count, the duration in 10 ms; the saturation
	 * at 0xFFFC is page 3's (the spec gives none for the event) */
	d = (now - b->episode_t) / 10;
	if (d > 0xFFFC) {
		d = 0xFFFC;
	}
	ev[0] = lo(b->episodes);
	ev[1] = hi(b->episodes);
	ev[2] = lo((uint32_t)d);
	ev[3] = hi((uint32_t)d);
	(void)radiant_act_log_event(c, B(EV_ABS_EPISODE), ev, sizeof(ev));
	radiant_act_state_page_changed(c);
}

void radiant_act_brake_wheel_lift(struct radiant_act_core *c)
{
	struct radiant_act_brake *b = st(c);

	if (b->abs_fitted) {
		b->wheel_lift = (uint8_t)(b->wheel_lift + 1u);
		radiant_act_state_page_changed(c); /* page 2 byte 7 (12.5) */
	}
}

void radiant_act_brake_calibration_needed(struct radiant_act_core *c,
					  bool needed)
{
	struct radiant_act_brake *b = st(c);

	if (b->calibration_needed != needed) {
		b->calibration_needed = needed;
		radiant_act_state_page_changed(c);
		notify(c, b);
	}
}

/* ── Pages ──────────────────────────────────────────────────────────────── */

void radiant_act_brake_page1_raw(struct radiant_act_core *c, uint8_t out[8])
{
	struct radiant_act_brake *b = st(c);
	struct radiant_act_brake_p1 p = {
		.seq = c->seq,
		.demand = b->demand,
		.engagement = b->engagement,
		.count = b->count,
		.change_age = 0xFCu,
		.effort = b->effort,
		.abs = b->abs_state,
		.fault = radiant_act_fault_bit(c),
		.calibration_needed = b->calibration_needed,
	};

	if (b->has_change) {
		radiant_act_ms_t age = (c->now - b->change_t) / 10;

		p.change_age = age < 0xFC ? (uint8_t)age : 0xFCu;
	}
	radiant_act_brake_p1_encode(&p, out);
}

static void page1(struct radiant_act_core *c, uint8_t out[8])
{
	uint8_t p[8];

	radiant_act_brake_page1_raw(c, p);
	memcpy(&out[1], &p[1], 6);   /* byte 7 is the core's */
}

static bool kind_page(struct radiant_act_core *c, uint8_t page, uint8_t out[8])
{
	struct radiant_act_brake *b = st(c);

	if (page == 2u && b->abs_fitted) {
		int64_t mode = param(c, B(P_ABS_MODE), 1);
		struct radiant_act_brake_p2 p = {
			.seq = c->seq,
			.category = abs_category(mode),
			.abs_mode = (uint8_t)mode,
			.episodes = b->episodes,
			.cycles = b->cycles,
			.wheel_lift = b->wheel_lift,
		};

		radiant_act_brake_p2_encode(&p, out);
		return true;
	}
	return false;
}

static uint8_t rotation(struct radiant_act_core *c, uint32_t n)
{
	return st(c)->abs_fitted && n % 8u == 4u ? 2u : 1u;
}

static void summary_page(const struct radiant_act_brake_app *a, uint8_t page,
			 uint8_t out[8])
{
	radiant_act_ms_t d = a->duration / 10;
	struct radiant_act_brake_summary s = {
		.number = a->number,
		.start = (uint32_t)((a->start / 10) & 0xFFFFFF),
		.duration = d > 0xFFFC ? 0xFFFCu : (uint16_t)d,
		.peak_effort = a->peak,
		.episodes = a->episodes,
		/* no speed source (C, 3.6) and no distance or work */
		.entry_speed = NS16,
		.exit_speed = NS16,
		.distance = NS16,
		.work = NS16,
	};

	radiant_act_brake_summary_encode(&s, page, out);
}

static bool pick_page(struct radiant_act_core *c, uint32_t n,
		      struct radiant_act_pick *out);

/* The brake's schedule (3.7): while applied, page 1 at least every
 * P1_EVERY messages (review 10: the declared refresh interval is met
 * whatever else is due); page 1 on the messages after an edge; a summary
 * page on every fourth message; then the core's. Brake._pick. */
static bool pick(struct radiant_act_core *c, uint32_t n,
		 struct radiant_act_pick *out)
{
	struct radiant_act_brake *b = st(c);

	/* messages the core sent without this pick (a stale-session clear
	 * window) count as not page 1 */
	if (b->has_next_n && n > b->next_n) {
		uint32_t skipped = n - b->next_n + b->since_p1;

		b->since_p1 = (uint8_t)(skipped > 0xFFu ? 0xFFu : skipped);
	}
	b->has_next_n = true;
	b->next_n = n + 1u;
	if (b->app_signal != 0u && b->since_p1 + 1u >= B(P1_EVERY)) {
		radiant_act_pick_due(c, n); /* the core's due pages go later */
		radiant_act_page1(c, out->page);
		out->slot = 0xFFu;
		out->counter = 0u;
	} else if (!pick_page(c, n, out)) {
		radiant_act_pick_default(c, n, out);
	}
	if (out->slot == 0xFFu && out->page[0] == RADIANT_ACT_PAGE_STATE) {
		b->since_p1 = 0u;
	} else if (b->since_p1 < 0xFFu) {
		b->since_p1++;
	}
	return true;
}

static bool pick_page(struct radiant_act_core *c, uint32_t n,
		      struct radiant_act_pick *out)
{
	struct radiant_act_brake *b = st(c);
	uint32_t f = c->cfg.features;

	if (b->edge_left != 0u && !(c->wake48 || c->tagged_q.n != 0u)) {
		b->edge_left--;
		radiant_act_page1(c, out->page);
		out->slot = 0xFFu;
		out->counter = 0u;
		return true;
	}
	if (b->sum_n != 0u && n % 4u == 2u &&
	    (f & (B(FB_SUMMARY) | B(FB_DISTANCE))) != 0u) {
		uint8_t pages[3];
		uint8_t np = 0;
		struct radiant_act_brake_app *a = &b->summaries[b->sum_head];

		if ((f & B(FB_SUMMARY)) != 0u) {
			pages[np++] = 3u;
			pages[np++] = 4u;
		}
		if ((f & B(FB_DISTANCE)) != 0u) {
			pages[np++] = 5u;
		}
		summary_page(a, pages[a->next], out->page);
		a->next++;
		if (a->next >= np) {
			a->passes--;
			a->next = 0u;
			if (a->passes == 0u) {
				b->sum_head = (uint8_t)((b->sum_head + 1u) %
						       RADIANT_ACT_BRAKE_SUMMARIES);
				b->sum_n--;
			}
		}
		out->slot = 0xFFu;
		out->counter = 0u;
		return true;
	}
	return false;
}

static uint8_t effort_quantity(uint8_t source)
{
	/* 2.5: lever position, line pressure, force, torque */
	return source >= 1u && source <= 4u ? (uint8_t)(7u + source) : 0u;
}

static bool declaration(struct radiant_act_core *c, uint8_t i, uint8_t out[8])
{
	struct radiant_act_brake *b = st(c);

	if (i == 0u) {
		struct radiant_act_brake_sources s = {
			.demand = b->demand_source,
			.engagement = b->engagement_source,
			.effort = b->effort_source,
			.refresh_10ms = (uint8_t)param(c, B(P_REFRESH),
						      B(REFRESH_MIN_10MS)),
		};

		radiant_act_brake_decl16_encode(&s, out);
		return true;
	}
	if (i == 1u && effort_quantity(b->effort_source) != 0u) {
		radiant_act_brake_decl17_encode(effort_quantity(b->effort_source),
						b->effort_full_scale, out);
		return true;
	}
	return false;
}

/* ── Commands (3.9, 3.12) ───────────────────────────────────────────────── */

static int32_t fp(const struct radiant_act_fields *f, uint8_t i, int32_t dflt)
{
	return ((f->present >> i) & 1u) != 0u ? f->p[i] : dflt;
}

static bool validate(struct radiant_act_core *c, struct radiant_act_proc *p,
		     uint8_t *state, uint8_t *reason)
{
	const struct radiant_act_fields *f = &p->f;
	int32_t v;

	switch (p->opcode) {
	case B(OP_SET_ABS_MODE):
		if (fp(f, 0, 0) > 3) {
			*state = ST(REJECTED);
			*reason = R(OUT_OF_RANGE);
			return true;
		}
		/* Off is the maker's choice (3.1): without feature bit 20 it is
		 * not offered, the one refusal for that (actuator 12.2). */
		if (fp(f, 0, 0) == 0 && !st(c)->abs_off_by_command) {
			*state = ST(REJECTED);
			*reason = R(NOT_SUPPORTED);
			return true;
		}
		break;
	case RADIANT_ACT_OP_CALIBRATE:
		/* routine 1 effort zero, 2 effort full scale (3.12) */
		v = fp(f, 0, 0);
		if (v != 1 && v != 2) {
			*state = ST(REJECTED);
			*reason = R(NOT_SUPPORTED);
			return true;
		}
		break;
	case RADIANT_ACT_OP_RESET_COUNTERS:
		/* group 1: the service counters */
		v = fp(f, 0, 0xFF);
		if (v != 1 && v != 0xFF) {
			*state = ST(REJECTED);
			*reason = R(NOT_SUPPORTED);
			return true;
		}
		break;
	default:
		break;
	}
	return false;
}

/* Brake.op_calibrate: routines 1 and 2 run on the device's own effort
 * sensor (the calibrate hook), which stores the result. Without an effort
 * source or the hook the routine is *rejected: not supported*; a routine
 * that fails ends *failed: sensor*. The common event and the configuration
 * revision follow a success only. */
static void calibrate(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	struct radiant_act_brake *b = st(c);
	uint8_t routine = (uint8_t)fp(&p->f, 0, 0);
	uint8_t ev[2] = { routine, 0u };

	if (b->effort_source == B(SRC_NONE) || b->calibrate == NULL) {
		radiant_act_set(c, p, ST(REJECTED), R(NOT_SUPPORTED), -1, -1);
		return;
	}
	if (b->calibrate(b->calibrate_user, routine) != 0) {
		radiant_act_set(c, p, ST(FAILED), R(SENSOR), -1, -1);
		return;
	}
	c->config_rev++;
	(void)radiant_act_log_event(c, RADIANT_ACT_EV_CALIBRATION, ev, sizeof(ev));
	if (b->calibration_needed) {
		b->calibration_needed = false;
		radiant_act_state_page_changed(c);
		notify(c, b);
	}
	radiant_act_done(c, p, ST(BASIS_MEASURED));
}

/* Set ABS Mode: a Mode command, refused while riding (3.12). */
static bool handle(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	struct radiant_act_brake *b = st(c);
	int32_t mode;

	if (p->opcode == RADIANT_ACT_OP_CALIBRATE) {
		calibrate(c, p);
		return true;
	}
	if (p->opcode != B(OP_SET_ABS_MODE) || !b->abs_fitted) {
		return false;
	}
	if (radiant_act_activity(c) != ST(STATIONARY)) {
		radiant_act_set(c, p, ST(BLOCKED), R(NOT_STATIONARY), -1, -1);
		return true;
	}
	mode = fp(&p->f, 0, 0);
	if (param(c, B(P_ABS_MODE), -1) == mode) {
		radiant_act_done(c, p, ST(BASIS_ALREADY));
		return true;
	}
	put_param(c, B(P_ABS_MODE), mode);
	b->abs_state = mode == 0 ? B(ABS_OFF) : B(ABS_READY);
	c->config_rev++;
	/* Page 1 byte 6 changed: a new snapshot (actuator 12.5). */
	radiant_act_state_page_changed(c);
	notify(c, b);
	if (c->io.nvm_write != NULL) {
		(void)c->io.nvm_write(c->io.user, RADIANT_ACT_NVM_PARAMS, 0);
	}
	radiant_act_done(c, p, ST(BASIS_MEASURED));
	return true;
}

static void reset_counters(struct radiant_act_core *c, uint8_t group)
{
	struct radiant_act_brake *b = st(c);

	(void)group;
	b->episodes = 0u;
	b->cycles = 0u;
	b->wheel_lift = 0u;
	radiant_act_state_page_changed(c); /* page 2's counts (12.5) */
}

static const struct radiant_act_layout abs_layout = {
	2, { { 1u, 0u },
	     { 1u, RADIANT_ACT_PF_OPTIONAL | RADIANT_ACT_PF_REASON } }
};

/* No motion_survives (owner ruling 2026-12-19, motion in flight): the brake
 * commands no motion (its one command, ABS mode, is a Mode command), so the
 * lock, a fault or a low battery has nothing in flight to finish or stop. */
const struct radiant_act_kind_ops radiant_act_brake_ops = {
	.kind_op_class = { [0] = RADIANT_ACT_CLS_MODE },
	.kind_layouts = { [0] = &abs_layout },
	.params = brake_params,
	.nparams = NPARAMS,
	.validate = validate,
	.handle = handle,
	.reset_counters = reset_counters,
	.page1 = page1,
	.kind_page = kind_page,
	.rotation = rotation,
	.pick = pick,
	.declaration = declaration,
};

/* ── Set-up ─────────────────────────────────────────────────────────────── */

int radiant_act_brake_init(struct radiant_act_brake *b, bool abs_fitted,
			   uint8_t demand_source, uint8_t engagement_source,
			   uint8_t effort_source, uint16_t effort_full_scale)
{
	static const uint16_t full_scale[4] = { 10000u, 8000u, 1000u, 1000u };

	if (demand_source == B(SRC_NONE) && engagement_source == B(SRC_NONE)) {
		return -EINVAL;
	}
	memset(b, 0, sizeof(*b));
	b->abs_fitted = abs_fitted;
	b->demand_source = demand_source;
	b->engagement_source = engagement_source;
	b->effort_source = effort_source;
	b->effort_full_scale = effort_full_scale;
	if (effort_full_scale == 0u && effort_quantity(effort_source) != 0u) {
		b->effort_full_scale = full_scale[effort_source - 1u];
	}
	b->demand = demand_source == B(SRC_NONE) ? B(NOT_SUPPORTED) : B(RELEASED);
	b->engagement = engagement_source == B(SRC_NONE) ? B(NOT_SUPPORTED)
							  : B(RELEASED);
	/* unknown until the sensor's first reading (3.6 byte 5) */
	b->effort = effort_source == B(SRC_NONE) ? B(EFFORT_NS) : 0xFFu;
	b->abs_state = abs_fitted ? B(ABS_READY) : B(ABS_NOT_FITTED);
	return 0;
}

void radiant_act_brake_configure(const struct radiant_act_brake *b,
				 struct radiant_act_config *cfg)
{
	cfg->features = RADIANT_ACT_FB_PARAMETERS | RADIANT_ACT_FB_HISTORY |
			B(FB_SUMMARY) | B(FB_DISTANCE) |
			(b->abs_fitted ? B(FB_ABS) : 0u) |
			(b->abs_fitted && b->abs_off_by_command ? B(FB_ABS_OFF) :
								  0u);
	cfg->extra_ops_00 |= (uint16_t)((1u << RADIANT_ACT_OP_CALIBRATE) |
					(1u << RADIANT_ACT_OP_RESET_COUNTERS));
	if (b->abs_fitted) {
		cfg->kind_ops |= 1u << (B(OP_SET_ABS_MODE) - 0x10u);
	}
	/* 3.9: nothing moves, so communication loss is not applicable; no
	 * Motion class (3.12: latency class *no command class*) */
	cfg->comm_loss_na = true;
	cfg->latency_radiant = RADIANT_ACT_LATENCY_NO_COMMAND;
	cfg->latency_ble = RADIANT_ACT_LATENCY_NO_COMMAND;
}

int radiant_act_brake_data(struct radiant_act_core *c, uint8_t *out,
			   size_t cap)
{
	struct radiant_act_brake *b = st(c);
	uint8_t p1[8];
	struct radiant_act_brake_data d;

	radiant_act_brake_page1_raw(c, p1);
	memset(&d, 0, sizeof(d));
	d.flags = 0u;   /* as the model: page 1's fields only */
	d.signals = p1[1] >> 4;
	d.count = b->count;
	d.change_age = p1[4];
	d.effort = b->effort;
	d.status = p1[6];
	return radiant_act_brake_data_encode(&d, out, cap);
}
