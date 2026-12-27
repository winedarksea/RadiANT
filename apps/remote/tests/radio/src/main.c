/* SPDX-License-Identifier: Apache-2.0 */
/*
 * apps/remote/tests/radio - pairing with two gear changers of one type near
 * the remote, on the application's own channel handling (main.c,
 * with one place for a pairing or, -DRM_MULTI=1, two). The simulated radio finds the first master on the air that
 * the channel ID and the exclusion list let through, stays on it until the
 * channel is closed or the master is gone for 8 slots, and reports what the
 * radiant module reports. So a remote that does not close its channel, or
 * does not give the radio the exclusion, never hears the second one: the
 * bench fault of 2026-12-22 (4 of 5 pairings beside another gear changer).
 *
 * The last part puts a second lever (another rm_link) on the first gear changer, pressed
 * in the same slot as the application's: tests/link has the same for two rm_link alone.
 * Both levers acknowledge a tagged answer they hear, and two acknowledgements of equal
 * strength at once spoil each other. -DRM_QUIET=1: both are CONFIG_REMOTE_QUIET_LEVER.
 *
 * Provenance: this project's own specification (docs/radiant-actuator.md
 * 13.1, 28.1.2). No ANT+ document was read for it.
 */
#include <string.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <radiant/radiant_act_core.h>
#include <radiant/radiant_act_shifting.h>
#include <radiant/radiant_ant.h>
#include <radiant/radiant_profile_actuator.h>
#include <radiant/radiant_wire.h>

#include "app_restart.h"
#include "restart_record.h"
#include "rm_app.h"
#include "rm_buttons.h"
#include "rm_wait.h"

int remote_main(void);

/* `rm pair` names its type; a button uses the build's */
BUILD_ASSERT(CONFIG_REMOTE_DEVICE_TYPE == RADIANT_ACT_SHIFTING_DEVICE_TYPE);

#define NEAR     14351u         /* found first */
#define FAR      14206u
#define CHANS    (RM_PLACES + 1u)
#define LIST_MAX 4u
#define REFUSED  0x15u          /* any code that is not 0 */
#define MISSES   8u             /* then back to search */
#define GIVES_UP_MS 500         /* no beacon for a frame it holds (radiant_ant.c) */

struct comp {
	struct radiant_act_core core;
	struct radiant_act_shifting gc;
	struct radiant_act_shifting_config sc;
	struct radiant_act_config cfg;
	bool on_air;
	struct radiant_act_tx tx;
};

static struct comp comps[2];
static uint32_t rng = 0x13579BDFu;
static bool no48;               /* page 48 is missed until it is asked for */
static struct radiant_act_kind_ops ops;
static uint8_t runs[RADIANT_ACT_SLOTS]; /* steps of comps[0] for each slot's inputs */

/* What the gear changer hears when both levers reply to one beacon. */
enum both { NEITHER, OTHER, APP };

/* The other lever, on comps[0]. */
static struct {
	struct rm_link l;
	bool on;
	uint8_t out[24];
	uint8_t out_n;
	bool replies;           /* to the beacon under way */
	enum both both;
	uint32_t clashes;
	int64_t linger;
	uint32_t spoilt;        /* answers lost to two acknowledgements at once */
} other;

static struct {                 /* kept across an assign, as the radio's */
	bool (*fn)(void *ctx, uint8_t channel, const uint8_t payload[8]);
	void *ctx;
} filters[CHANS];
static bool answer_ok;          /* the tagged answer of comps[0] under way gets through */

static struct chan {
	bool assigned;
	bool open;
	bool closing;
	uint16_t devnum;
	uint8_t type;
	uint16_t period;
	uint32_t offset;        /* times the timing offset was turned on */
	uint16_t list[LIST_MAX];
	uint8_t list_n;         /* in use, an exclusion list */
	struct comp *on;        /* the master tracked */
	uint8_t misses;
	uint8_t out[24];
	uint8_t out_n;
	bool out_whole;
	int64_t out_t;
	uint32_t opens;
	uint32_t most_excluded;
} chans[CHANS];

static uint32_t rnd(void *user, uint8_t bits)
{
	(void)user;
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return bits >= 32 ? rng : (rng & ((1u << bits) - 1u));
}

/* ── The watchdog ───────────────────────────────────────────────────────── */

/* app_restart.c with the rule it feeds by, without the hardware. */
static struct {
	struct restart_watch w;
	bool started;
	uint32_t passes;        /* of the rm thread */
	int64_t fed;
	int64_t longest;        /* between two feeds */
} dog;

bool app_restart_begin(void)
{
	return false;
}

void app_restart_wait(void)
{
}

void app_restart_idle(void)
{
	zassert_unreachable();
}

void app_restart_alive(int64_t now, bool has_radio)
{
	if (!dog.started) {
		dog.started = true;
		dog.fed = now;
		restart_watch_init(&dog.w, now);
	}
	dog.passes++;
	if ((restart_watch_step(&dog.w, now, 0u, has_radio, false) & RESTART_DO_FEED) != 0u) {
		dog.longest = MAX(dog.longest, now - dog.fed);
		dog.fed = now;
	}
}

/* ── The radio the application calls ────────────────────────────────────── */

radiant_ant_err_t radiant_ant_init(void)
{
	return 0;
}

radiant_ant_err_t radiant_ant_network_address_set(uint8_t network, const uint8_t *key)
{
	(void)network;
	(void)key;
	return 0;
}

radiant_ant_err_t radiant_ant_channel_assign(uint8_t channel, uint8_t type, uint8_t network,
					     uint8_t ext_assign)
{
	struct chan *c = &chans[channel];
	uint32_t opens = c->opens;
	uint32_t most = c->most_excluded;

	(void)type;
	(void)network;
	(void)ext_assign;
	if (c->assigned) {
		return REFUSED;
	}
	memset(c, 0, sizeof(*c));
	c->assigned = true;
	c->opens = opens;
	c->most_excluded = most;
	return 0;
}

radiant_ant_err_t radiant_ant_channel_unassign(uint8_t channel)
{
	if (chans[channel].open) {
		return REFUSED;
	}
	chans[channel].assigned = false;
	return 0;
}

radiant_ant_err_t radiant_ant_channel_id_set(uint8_t channel, uint16_t device_number,
					     uint8_t device_type, uint8_t trans_type)
{
	(void)trans_type;
	chans[channel].devnum = device_number;
	chans[channel].type = device_type;
	return 0;
}

radiant_ant_err_t radiant_ant_channel_id_get(uint8_t channel, uint16_t *device_number,
					     uint8_t *device_type, uint8_t *trans_type)
{
	const struct chan *c = &chans[channel];

	*device_number = c->on != NULL ? c->on->cfg.devnum : c->devnum;
	*device_type = c->type;
	*trans_type = 5u;
	return 0;
}

radiant_ant_err_t radiant_ant_id_list_add(uint8_t channel, const uint8_t *device_id,
					  uint8_t index)
{
	if (index >= LIST_MAX) {
		return REFUSED;
	}
	chans[channel].list[index] = (uint16_t)(device_id[0] | (device_id[1] << 8));
	return 0;
}

radiant_ant_err_t radiant_ant_id_list_config(uint8_t channel, uint8_t size, uint8_t inc_exc)
{
	if (size > LIST_MAX || inc_exc != 1u) {
		return REFUSED;
	}
	chans[channel].list_n = size;
	return 0;
}

radiant_ant_err_t radiant_ant_channel_period_set(uint8_t channel, uint16_t period)
{
	chans[channel].period = period;
	return 0;
}

#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
radiant_ant_err_t radiant_ant_fast_offset_set(uint8_t channel, bool on)
{
	/* an assign clears it, as the radio's does */
	if (!chans[channel].assigned || !on) {
		return REFUSED;
	}
	chans[channel].offset++;
	return 0;
}
#endif

#if defined(CONFIG_REMOTE_QUIET_LEVER)
radiant_ant_err_t radiant_ant_answer_filter_set(uint8_t channel, radiant_ant_answer_filter_fn fn,
						void *ctx)
{
	if (channel >= CHANS || chans[channel].open) {
		return REFUSED;
	}
	filters[channel].fn = fn;
	filters[channel].ctx = ctx;
	return 0;
}
#endif

radiant_ant_err_t radiant_ant_channel_radio_freq_set(uint8_t channel, uint8_t freq)
{
	(void)channel;
	return freq == 57u ? 0 : REFUSED;
}

radiant_ant_err_t radiant_ant_channel_search_timeout_set(uint8_t channel, uint8_t timeout)
{
	(void)channel;
	(void)timeout;
	return 0;
}

radiant_ant_err_t radiant_ant_channel_open_with_offset(uint8_t channel, uint16_t offset)
{
	struct chan *c = &chans[channel];

	(void)offset;
	if (!c->assigned || c->open) {
		return REFUSED;
	}
	c->open = true;
	c->opens++;
	c->most_excluded = MAX(c->most_excluded, c->list_n);
	return 0;
}

radiant_ant_err_t radiant_ant_channel_close(uint8_t channel)
{
	if (!chans[channel].open || chans[channel].closing) {
		return REFUSED;
	}
	chans[channel].closing = true;
	return 0;
}

radiant_ant_err_t radiant_ant_acknowledge_message_tx(uint8_t channel, uint8_t size,
						     const uint8_t *data)
{
	struct chan *c = &chans[channel];

	/* Also while it searches: the frame then goes with the first beacon heard. */
	if (!c->open || c->closing || c->out_n != 0u || size != 8u) {
		return REFUSED;
	}
	memcpy(c->out, data, 8u);
	c->out_n = 8u;
	c->out_whole = true;
	c->out_t = k_uptime_get();
	return 0;
}

radiant_ant_err_t radiant_ant_burst_tx(uint8_t channel, uint16_t size, uint8_t *data,
				       uint8_t segment)
{
	struct chan *c = &chans[channel];
	bool start = (segment & RADIANT_ANT_BURST_SEGMENT_START) != 0u;

	if (!c->open || c->closing || c->on == NULL || start != (c->out_n == 0u) ||
	    c->out_n > 16u ||
	    size != 8u) {
		return REFUSED;
	}
	memcpy(&c->out[c->out_n], data, 8u);
	c->out_n += 8u;
	c->out_whole = (segment & RADIANT_ANT_BURST_SEGMENT_END) != 0u;
	return 0;
}

/* ── The air ────────────────────────────────────────────────────────────── */

static void event(uint8_t ch, uint8_t code)
{
	uint8_t d[3] = { ch, RADIANT_WIRE_MESG_EVENT_ID, code };
	struct radiant_ant_msg m = { .id = RADIANT_WIRE_MESG_RESPONSE_EVENT_ID, .len = 3u,
				     .data = d };

	radiant_ant_on_message(&m);
}

static void message(uint8_t ch, const struct radiant_act_tx *tx)
{
	for (uint8_t i = 0; i < tx->npackets; i++) {
		uint8_t d[9];
		struct radiant_ant_msg m = { .id = RADIANT_WIRE_MESG_BROADCAST_DATA_ID,
					     .len = 9u, .data = d };

		d[0] = ch;
		if (tx->npackets == 2u) {
			m.id = RADIANT_WIRE_MESG_BURST_DATA_ID;
			d[0] |= (uint8_t)(i << RADIANT_WIRE_BURST_HEADER_SEQ_SHIFT);
			d[0] |= i == 1u ? RADIANT_WIRE_BURST_HEADER_LAST : 0u;
		}
		memcpy(&d[1], tx->packets[i], 8u);
		radiant_ant_on_message(&m);
	}
}

static bool excluded(const struct chan *c, uint16_t devnum)
{
	for (uint8_t i = 0; i < c->list_n; i++) {
		if (c->list[i] == devnum) {
			return true;
		}
	}
	return false;
}

static bool chan_answers(uint8_t ch, const struct radiant_act_tx *tx)
{
	return filters[ch].fn == NULL ||
	       filters[ch].fn(filters[ch].ctx, ch, tx->packets[0]);
}

static bool other_listens(void)
{
	return other.on && comps[0].on_air &&
	       (rm_link_busy(&other.l) || k_uptime_get() < other.linger);
}

static bool other_answers(void)
{
	uint16_t slots = other.l.ctl_ready ? (uint16_t)BIT(other.l.ctl.slot) : 0u;

	return other_listens() && (!IS_ENABLED(CONFIG_REMOTE_QUIET_LEVER) ||
				   rm_link_answers(slots, comps[0].tx.packets[0]));
}

/* The acknowledgements of a tagged answer of comps[0]. */
static void answer_acks(void)
{
	uint32_t n = other_answers() ? 1u : 0u;

	for (uint8_t ch = 0; ch < CHANS; ch++) {
		const struct chan *c = &chans[ch];

		n += c->open && !c->closing && c->on == &comps[0] &&
				     chan_answers(ch, &comps[0].tx) ? 1u : 0u;
	}
	answer_ok = n == 1u || (n > 1u && other.both != NEITHER);
	if (!answer_ok) {
		other.spoilt += n > 1u ? 1u : 0u;
		(void)radiant_act_tagged_failed(&comps[0].core, &comps[0].tx);
	}
}

static void chan_slot(uint8_t ch)
{
	struct chan *c = &chans[ch];

	if (c->closing) {
		c->closing = false;
		c->open = false;
		c->on = NULL;
		event(ch, RADIANT_WIRE_EVENT_CHANNEL_CLOSED);
		return;
	}
	if (!c->open) {
		return;
	}
	if (c->out_n == 8u && c->out_whole && k_uptime_get() - c->out_t >= GIVES_UP_MS) {
		c->out_n = 0u;
		c->out_whole = false;
		event(ch, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED);
	}
	for (size_t i = 0; c->on == NULL && i < ARRAY_SIZE(comps); i++) {
		struct comp *m = &comps[i];

		if (m->on_air && m->tx.npackets != 0u && m->core.device_type == c->type &&
		    (c->devnum == 0u || c->devnum == m->cfg.devnum) &&
		    !excluded(c, m->cfg.devnum)) {
			c->on = m;
			c->misses = 0u;
		}
	}
	if (c->on == NULL) {
		return;
	}
	/* Out of range, or one of the slots a gear changer in standby leaves out. */
	if (!c->on->on_air || c->on->tx.npackets == 0u) {
		if (++c->misses >= MISSES) {
			/* the order of radiant_channel_event_out() */
			c->on = NULL;
			event(ch, RADIANT_WIRE_EVENT_RX_FAIL_GO_TO_SEARCH);
			if (c->out_n != 0u) {
				c->out_n = 0u;
				c->out_whole = false;
				event(ch, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED);
			}
		}
		return;
	}
	c->misses = 0u;
	if (!(no48 && c->on->tx.npackets == 1u &&
	      c->on->tx.packets[0][0] == RADIANT_ACT_PAGE_DISCOVERY) &&
	    (c->on->tx.npackets != 2u ||
	     ((c->on != &comps[0] || answer_ok) && chan_answers(ch, &c->on->tx)))) {
		message(ch, &c->on->tx);
	}
	/* a tagged answer is a burst: it has no reply slot */
	if (c->out_whole && c->on->tx.npackets == 1u) {
		uint8_t n = c->out_n;

		c->out_n = 0u;
		c->out_whole = false;
		if (c->on == &comps[0] && other.replies) {
			other.clashes++;
			if (other.both == NEITHER) {
				event(ch, RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED);
				return;
			}
			if (other.both == OTHER) {
				/* it takes the acknowledgement for its own; a burst breaks off */
				event(ch, n == 8u ? RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED
						  : RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED);
				return;
			}
		}
		if (n == 8u && c->out[0] == RADIANT_ACT_PAGE_REQUEST) {
			no48 = false;
		}
		(void)radiant_act_radiant_receive(&c->on->core, k_uptime_get(), c->out, n);
		event(ch, RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED);
	}
}

static void other_slot(uint32_t clashes)
{
	const struct radiant_act_tx *tx = &comps[0].tx;
	bool clash = other.clashes != clashes;
	uint8_t n = other.out_n;

	if (other_listens() && tx->npackets != 0u &&
	    (tx->npackets != 2u || (answer_ok && other_answers()))) {
		uint8_t buf[16];

		memcpy(buf, tx->packets[0], 8u);
		memcpy(&buf[8], tx->packets[1], 8u);
		rm_link_hear(&other.l, k_uptime_get(), NEAR, buf, 8u * tx->npackets);
	}
	if (other.replies) {
		bool heard = !clash || other.both == OTHER;

		other.replies = false;
		if (heard) {
			(void)radiant_act_radiant_receive(&comps[0].core, k_uptime_get(),
							  other.out, n);
		}
		other.out_n = 0u;
		rm_link_sent(&other.l, k_uptime_get(),
			     heard || (other.both == APP && n == 8u));
	}
	rm_link_tick(&other.l, k_uptime_get());
}

static void slot(void)
{
	uint32_t clashes = other.clashes;

	for (size_t i = 0; i < ARRAY_SIZE(comps); i++) {
		radiant_act_advance(&comps[i].core, k_uptime_get());
		radiant_act_radiant_slot(&comps[i].core, k_uptime_get(), &comps[i].tx);
	}
	if (comps[0].on_air && comps[0].tx.npackets == 2u) {
		answer_acks();
	}
	other.replies = other.on && other.out_n != 0u && comps[0].on_air &&
			comps[0].tx.npackets == 1u;
	for (uint8_t ch = 0; ch < CHANS; ch++) {
		chan_slot(ch);
	}
	if (other.on) {
		other_slot(clashes);
	}
	k_sleep(K_USEC(8331));
}

static void run_ms(int64_t ms)
{
	for (int64_t end = k_uptime_get() + ms; k_uptime_get() < end;) {
		slot();
	}
}

/* The kind's own action, counted by the slot that asked for it. */
static bool counted(struct radiant_act_core *c, struct radiant_act_proc *p, uint8_t action,
		    int32_t value)
{
	if (c == &comps[0].core && p->slot < ARRAY_SIZE(runs) && !p->internal) {
		runs[p->slot]++;
	}
	return radiant_act_shifting_ops.action(c, p, action, value);
}

static void comp_start(struct comp *m, uint16_t devnum)
{
	static const struct radiant_act_io io = { .random = rnd };

	ops = radiant_act_shifting_ops;
	ops.action = counted;
	memset(m, 0, sizeof(*m));
	radiant_act_shifting_config_defaults(&m->sc);
	m->sc.gear_count = 12;
	m->sc.gear = 4;
	zassert_ok(radiant_act_shifting_init(&m->gc, &m->sc));
	radiant_act_config_defaults(&m->cfg, RADIANT_ACT_KIND_GEAR_CHANGER);
	radiant_act_shifting_configure(&m->sc, &m->cfg);
	m->cfg.devnum = devnum;
	m->cfg.has_radiant = true;
	zassert_ok(radiant_act_core_init(&m->core, &m->cfg, &ops, &m->gc, &io,
					 k_uptime_get()));
	radiant_act_shifting_start(&m->core);
	m->on_air = true;
}

/* It restarts: a new session, and the slots it had. */
static void comp_restart(struct comp *m)
{
	static struct radiant_act_slot was[RADIANT_ACT_SLOTS];
	uint32_t session = m->core.session_id;
	uint16_t devnum = m->cfg.devnum;

	memcpy(was, m->core.slots, sizeof(was));
	comp_start(m, devnum);
	zassert_not_equal(m->core.session_id, session);
	for (uint8_t i = 0; i < ARRAY_SIZE(was); i++) {
		struct radiant_act_slot *s = &m->core.slots[i];

		if (!was[i].used) {
			continue;
		}
		s->used = true;
		s->index = i;
		s->role = was[i].role;
		s->transport = was[i].transport;
		s->has_key = true;
		memcpy(s->k_slot, was[i].k_slot, sizeof(s->k_slot));
		s->key_id = was[i].key_id;
		memcpy(s->desc, was[i].desc, sizeof(s->desc));
		s->desc_have = was[i].desc_have;
		s->has_desc_rev = was[i].has_desc_rev;
		s->desc_rev = was[i].desc_rev;
		zassert_ok(radiant_act_k_sess(s->k_slot, m->core.session_id, devnum, &s->k_sess));
	}
}

static void window(struct comp *m, uint8_t which)
{
	zassert_ok(radiant_act_open_window(&m->core, k_uptime_get(), which, RADIANT_ACT_LOCAL));
}

/* ── The remote ─────────────────────────────────────────────────────────── */

static enum rm_state state(uint16_t *devnum)
{
	const struct rm_link *l = rm_lock();
	enum rm_state st = l->state;

	*devnum = l->p.devnum;
	rm_unlock();
	return st;
}

static enum rm_pair_end pair_end(void)
{
	enum rm_pair_end end = rm_multi_lock()->pair_end;

	rm_unlock();
	return end;
}

/* The time `rm pair 67` takes to be ready, or -1. */
static int64_t pair_ms(void)
{
	int64_t t0 = k_uptime_get();

	zassert_ok(rm_pair_start(RADIANT_ACT_SHIFTING_DEVICE_TYPE, false));
	while (k_uptime_get() - t0 < 45000 && pair_end() == RM_PAIR_RUNS) {
		slot();
	}
	if (pair_end() == RM_PAIR_JOINED) {
		return k_uptime_get() - t0;
	}
	return -1;
}

static void before(void *f)
{
	static bool started;

	(void)f;
	memset(&other, 0, sizeof(other));
	comp_start(&comps[0], NEAR);
	comp_start(&comps[1], FAR);
	if (!started) {
		started = true;
		(void)remote_main();
	} else {
		rm_forget();
		run_ms(4000);           /* past the linger: closed */
	}
	for (uint8_t ch = 0; ch < CHANS; ch++) {
		zassert_false(chans[ch].open, "channel %u open", ch);
		chans[ch].opens = 0u;
		chans[ch].most_excluded = 0u;
	}
}

ZTEST_SUITE(rm_radio, NULL, NULL, before, NULL, NULL);

/* The nearest has no window: it is left after 2.5 s, the radio is told, and
 * the other one is paired in the same attempt. */
ZTEST(rm_radio, test_a_master_without_a_window_is_left)
{
	uint32_t was = rm_radio_counts()->excluded;
	int64_t ms;
	uint16_t dn;

	window(&comps[1], RADIANT_ACT_WINDOW_REMOTE);
	ms = pair_ms();
	(void)state(&dn);
	printk("  paired after %d ms, %u opens\n", (int)ms, chans[0].opens);
	zassert_true(ms >= 0, "not paired (on #%u)", dn);
	zassert_true(ms < 30000, "%d ms", (int)ms);
	zassert_equal(dn, FAR);
	zassert_equal(chans[0].most_excluded, 1u, "the radio's own list");
	zassert_equal(rm_radio_counts()->excluded - was, 1u);
	zassert_equal(chans[0].period, RADIANT_ACT_PERIOD_AWAKE, "273 counts while open");
	zassert_equal(chans[0].offset, IS_ENABLED(CONFIG_RADIANT_FAST_SLOT_OFFSET),
		      "the timing offset, at this open");
	zassert_equal(radiant_act_used_slots(&comps[0].core), 0);
	zassert_equal(radiant_act_used_slots(&comps[1].core), 1);
}

/* A component that is not on the standby grid: every kind of it, at its own
 * period, without the timing offset. */
ZTEST(rm_radio, test_other_kinds_have_no_timing_offset)
{
	static const struct {
		uint8_t type;
		uint16_t period;
	} kinds[] = {
		{ 0x63, 4096 }, { 0x64, 4096 }, { 0x65, 4096 }, { 0x66, 4096 }, { 0x62, 8192 },
		{ 0x73, RADIANT_ACT_PERIOD_AWAKE }, { 0x74, RADIANT_ACT_PERIOD_AWAKE },
	};

	for (size_t i = 0; i < ARRAY_SIZE(kinds); i++) {
		bool grid = kinds[i].period == RADIANT_ACT_PERIOD_AWAKE;

		zassert_ok(rm_pair_start(kinds[i].type, false));
		run_ms(200);
		zassert_true(chans[0].open, "type 0x%02x", kinds[i].type);
		zassert_equal(chans[0].period, kinds[i].period, "type 0x%02x", kinds[i].type);
		zassert_equal(chans[0].offset,
			      grid && IS_ENABLED(CONFIG_RADIANT_FAST_SLOT_OFFSET),
			      "type 0x%02x", kinds[i].type);
		rm_forget();
		run_ms(4000);
	}
}

/* The nearest has the window of an app: its first frame 0 says so, and it is
 * left there and then. */
ZTEST(rm_radio, test_a_master_with_another_window_is_left)
{
	int64_t ms;
	uint16_t dn;

	window(&comps[0], RADIANT_ACT_WINDOW_APP);
	window(&comps[1], RADIANT_ACT_WINDOW_REMOTE);
	ms = pair_ms();
	(void)state(&dn);
	printk("  paired after %d ms, %u opens\n", (int)ms, chans[0].opens);
	zassert_true(ms >= 0 && ms < 30000, "%d ms (on #%u)", (int)ms, dn);
	zassert_equal(dn, FAR);
	zassert_equal(chans[0].most_excluded, 1u);
	zassert_equal(radiant_act_used_slots(&comps[0].core), 0);
}

/* The candidate fades for a second and the radio finds the other one: its
 * messages are not the candidate's, and the pairing is made with the one
 * that has the window. */
ZTEST(rm_radio, test_a_lost_candidate_is_found_again)
{
	int64_t t0 = k_uptime_get();
	uint16_t dn = 0;

	window(&comps[0], RADIANT_ACT_WINDOW_REMOTE);
	zassert_ok(rm_pair_start(RADIANT_ACT_SHIFTING_DEVICE_TYPE, false));
	while (state(&dn) == RM_PAIRING && dn == 0u) {
		slot();
	}
	zassert_equal(dn, NEAR);
	run_ms(300);
	comps[0].on_air = false;
	run_ms(1000);
	(void)state(&dn);
	zassert_equal(dn, NEAR, "still the one it looks for");
	zassert_true(chans[0].on == NULL, "it does not stay on the other one");
	comps[0].on_air = true;
	while (state(&dn) != RM_READY && k_uptime_get() - t0 < 30000) {
		slot();
	}
	zassert_equal(state(&dn), RM_READY);
	zassert_equal(dn, NEAR);
	zassert_equal(radiant_act_used_slots(&comps[1].core), 0);
}

static void tap(void)
{
	rm_post_input(0u, true);
	run_ms(80);
	rm_post_input(0u, false);
}

/* The gear changer restarts with a new session while the remote's channel is
 * closed (bench, 2026-12-23: no press ever ran again). The first press opens
 * the channel, is lost, and brings the new session before the channel
 * closes; the next one shifts, once. */
ZTEST(rm_radio, test_a_press_after_the_component_restarts)
{
	uint32_t session;
	uint8_t gear;
	uint16_t dn;

	window(&comps[0], RADIANT_ACT_WINDOW_REMOTE);
	zassert_true(pair_ms() >= 0);
	(void)state(&dn);
	zassert_equal(dn, NEAR);
	run_ms(5000);
	zassert_false(chans[0].open, "closed after the linger");
	comp_restart(&comps[0]);
	gear = comps[0].gc.gear;
	run_ms(2000);

	no48 = true;
	tap();
	run_ms(2000);
	session = rm_lock()->ctl.session_id;
	rm_unlock();
	no48 = false;
	zassert_equal(session, comps[0].core.session_id, "the new session, from one press");
	zassert_equal(comps[0].gc.gear, gear, "the lost press never shifts");
	tap();
	run_ms(6000);
	zassert_equal(comps[0].gc.gear, gear + 1u, "gear %u", comps[0].gc.gear);
	zassert_false(chans[0].open, "closed again");
}

/* The radio reports the tag packet of an overheard burst as acknowledged data when it
 * missed the packet before it, and a group member's page 48 on its primary's channel the
 * same way (shifting 3.6). Neither is the component's page 48: the session stays, and the
 * next press shifts. */
ZTEST(rm_radio, test_acknowledged_data_is_no_page)
{
	uint8_t d[9] = { 0u, RADIANT_ACT_PAGE_DISCOVERY, 0x5A, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
	struct radiant_ant_msg m = { .id = RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID, .len = 9u,
				     .data = d };
	uint32_t session;
	uint8_t gear;

	window(&comps[0], RADIANT_ACT_WINDOW_REMOTE);
	zassert_true(pair_ms() >= 0);
	gear = comps[0].gc.gear;
	tap();
	run_ms(1000);
	zassert_equal(comps[0].gc.gear, gear + 1u);
	zassert_true(chans[0].open && chans[0].on == &comps[0]);
	radiant_ant_on_message(&m);
	k_sleep(K_MSEC(1));
	session = rm_lock()->p.session_id;
	rm_unlock();
	zassert_equal(session, comps[0].core.session_id, "0x%08x", session);
	tap();
	run_ms(1000);
	zassert_equal(comps[0].gc.gear, gear + 2u);
}

/* `rm forget` with the channel closed: it opens, the slot goes, it closes. */
ZTEST(rm_radio, test_forget_frees_the_slot)
{
	uint16_t dn;

	window(&comps[0], RADIANT_ACT_WINDOW_REMOTE);
	zassert_true(pair_ms() >= 0);
	run_ms(5000);
	zassert_false(chans[0].open);
	zassert_equal(radiant_act_used_slots(&comps[0].core), 1);
	rm_forget();
	run_ms(1000);
	zassert_equal(state(&dn), RM_UNPAIRED);
	zassert_equal(rm_forget_wait(0u), RM_LEFT_FREED);
	zassert_equal(radiant_act_used_slots(&comps[0].core), 0);
	run_ms(3000);
	zassert_false(chans[0].open, "closed again");
}

/* The component is away: forgotten all the same, in 3 s, and it is told that
 * the slot may still be there. */
ZTEST(rm_radio, test_forget_out_of_range)
{
	uint16_t dn;

	window(&comps[0], RADIANT_ACT_WINDOW_REMOTE);
	zassert_true(pair_ms() >= 0);
	run_ms(5000);
	comps[0].on_air = false;
	rm_forget();
	run_ms(2500);
	zassert_equal(state(&dn), RM_LEAVING);
	run_ms(700);
	zassert_equal(state(&dn), RM_UNPAIRED);
	zassert_equal(rm_forget_wait(0u), RM_LEFT_UNHEARD);
	run_ms(500);
	zassert_false(chans[0].open);
	comps[0].on_air = true;
	zassert_equal(radiant_act_used_slots(&comps[0].core), 1);
}

/* 20 pairings with one gear changer: `rm pair` over the old one, also while the one
 * before still leaves. Its table never fills, and a pod uses one place. */
ZTEST(rm_radio, test_pairing_again_and_again)
{
	for (int i = 0; i < 20; i++) {
		int64_t ms;
		uint16_t dn;

		window(&comps[0], RADIANT_ACT_WINDOW_REMOTE);
		ms = pair_ms();
		(void)state(&dn);
		zassert_true(ms >= 0, "pairing %d", i);
		zassert_equal(dn, NEAR);
		zassert_true(radiant_act_used_slots(&comps[0].core) <= 2u, "pairing %d", i);
		if (i % 2 != 0) {
			run_ms(5000);
			zassert_equal(radiant_act_used_slots(&comps[0].core), 1, "pairing %d", i);
		}
	}
	zassert_equal(rm_multi_free(rm_multi_lock()), RM_PLACES == 1u ? -ENOSPC : 1);
	rm_unlock();
}

/* The new component pairs and only then the old one loses its slot; with nobody to
 * pair with, the old one stays (owner ruling 119, 2026-12-23). */
ZTEST(rm_radio, test_the_old_pairing_stays_until_the_new_one)
{
	uint8_t gear;
	uint16_t dn;

	window(&comps[0], RADIANT_ACT_WINDOW_REMOTE);
	zassert_true(pair_ms() >= 0);
	run_ms(5000);
	zassert_equal(pair_ms(), -1, "no window anywhere");
	run_ms(4000);
	(void)state(&dn);
	zassert_equal(dn, NEAR);
	gear = comps[0].gc.gear;
	tap();
	run_ms(1000);
	zassert_equal(comps[0].gc.gear, gear + 1u);
#if !defined(CONFIG_REMOTE_MULTI)
	radiant_act_close_window(&comps[0].core, k_uptime_get());
	window(&comps[1], RADIANT_ACT_WINDOW_REMOTE);
	zassert_true(pair_ms() >= 0);
	(void)state(&dn);
	zassert_equal(dn, FAR);
	zassert_equal(radiant_act_used_slots(&comps[0].core), 1, "not yet");
	run_ms(5000);
	zassert_equal(radiant_act_used_slots(&comps[0].core), 0);
	gear = comps[1].gc.gear;
	tap();
	run_ms(1000);
	zassert_equal(comps[1].gc.gear, gear + 1u);
#endif
}

#if !defined(CONFIG_REMOTE_MULTI)
/* The replaced pairing leaves: once its component has freed the slot, the lever knows it
 * and its radio is off within a second (bench 2026-12-23: the log line about it was read
 * a minute later). */
ZTEST(rm_radio, test_the_radio_is_off_after_a_replaced_pairing_left)
{
	int64_t t0;
	bool on = true;

	window(&comps[0], RADIANT_ACT_WINDOW_REMOTE);
	zassert_true(pair_ms() >= 0);
	run_ms(5000);
	window(&comps[1], RADIANT_ACT_WINDOW_REMOTE);
	zassert_true(pair_ms() >= 0);
	t0 = k_uptime_get();
	while (radiant_act_used_slots(&comps[0].core) != 0u) {
		zassert_true(k_uptime_get() - t0 < 3500);
		slot();
	}
	t0 = k_uptime_get();
	while (on) {
		slot();
		on = rm_multi_leaving(rm_multi_lock());
		rm_unlock();
		for (uint8_t ch = 0; ch < CHANS; ch++) {
			on = on || chans[ch].open;
		}
		zassert_true(k_uptime_get() - t0 < 1000, "still on");
	}
}
#endif

/* The queue to the rm thread is full as a button is let go: its *released* still
 * goes, and the hold does not run through the gears. */
ZTEST(rm_radio, test_a_released_the_queue_drops)
{
	uint32_t full = rm_radio_counts()->queue_full;
	uint8_t gear;

	window(&comps[0], RADIANT_ACT_WINDOW_REMOTE);
	zassert_true(pair_ms() >= 0);
	run_ms(1000);
	gear = comps[0].gc.gear;
	rm_post_input(0u, true);        /* no other thread runs until slot() */
	while (rm_radio_counts()->queue_full == full) {
		rm_post_input(3u, false);
	}
	rm_post_input(0u, false);
	run_ms(3000);
	zassert_equal(comps[0].gc.gear, gear + 1u, "gear %u", comps[0].gc.gear);
	run_ms(4000);
	for (uint8_t ch = 0; ch < CHANS; ch++) {
		zassert_false(chans[ch].open, "channel %u", ch);
	}
}

/* ── The buttons and the light (rm_buttons.c; tests/btn has their timing) ── */

static const struct gpio_dt_spec sw[2] = {
	GPIO_DT_SPEC_GET(DT_ALIAS(sw0), gpios), GPIO_DT_SPEC_GET(DT_ALIAS(sw1), gpios),
};
static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);

static void keys(bool on)
{
	for (uint8_t i = 0; i < MIN(CONFIG_REMOTE_BUTTONS, 2); i++) {
		zassert_ok(gpio_emul_input_set(sw[i].port, sw[i].pin, on ? 1 : 0));
	}
}

/* How often the light comes on in `ms`, and whether it was ever off. */
static int blinks(int64_t ms, bool *was_off)
{
	bool was = true;
	int n = 0;

	*was_off = false;
	for (int64_t end = k_uptime_get() + ms; k_uptime_get() < end;) {
		bool on = gpio_emul_output_get(led.port, led.pin) > 0;

		*was_off = *was_off || !on;
		n += on && !was ? 1 : 0;
		was = on;
		slot();
	}
	return n;
}

/* The first pairing by the lever's own buttons, and a second one over it. */
ZTEST(rm_radio, test_buttons_pair)
{
	const int64_t over = CONFIG_REMOTE_BUTTONS == 1 ? 15000 : 3000;
	bool off;
	uint16_t dn;
	int n;

	comps[0].on_air = false;        /* one without a window is not asked twice */
	comps[1].on_air = false;
	keys(true);
	run_ms(2900);
	zassert_not_equal(pair_end(), RM_PAIR_RUNS);
	run_ms(300);
	zassert_equal(pair_end(), RM_PAIR_RUNS);
	keys(false);
	n = blinks(3000, &off);
	zassert_within(n, 3, 1, "ready: a slow blink");
	window(&comps[0], RADIANT_ACT_WINDOW_REMOTE);
	comps[0].on_air = true;
	while (pair_end() == RM_PAIR_RUNS) {
		slot();
	}
	zassert_equal(pair_end(), RM_PAIR_JOINED);
	run_ms(200);
	(void)blinks(3000, &off);
	zassert_false(off, "joined: on");
	run_ms(8000);
	n = blinks(1000, &off);
	zassert_equal(n, 0);
	(void)state(&dn);
	zassert_equal(dn, NEAR);

	/* over it, and nobody there: the old one stays */
	radiant_act_close_window(&comps[0].core, k_uptime_get());
	keys(true);
	run_ms(over - 200);
	zassert_not_equal(pair_end(), RM_PAIR_RUNS);
	run_ms(500);
	zassert_equal(pair_end(), RM_PAIR_RUNS);
	keys(false);
	while (pair_end() == RM_PAIR_RUNS) {
		slot();
	}
	zassert_equal(pair_end(), RM_PAIR_FAILED);
	n = blinks(2000, &off);
	zassert_true(n >= 6, "failed: a fast blink");
	(void)state(&dn);
	zassert_equal(dn, NEAR);
	zassert_equal(radiant_act_used_slots(&comps[0].core), 1);
	run_ms(3000);
}

#if CONFIG_REMOTE_BUTTONS > 1
/* 12 s: the light warns and the pairing the hold began has ended. Let go: nothing is
 * forgotten. 20 s: forgotten, and the component frees the slot. */
ZTEST(rm_radio, test_buttons_forget)
{
	bool off;
	uint16_t dn;
	int n;

	window(&comps[0], RADIANT_ACT_WINDOW_REMOTE);
	zassert_true(pair_ms() >= 0);
	radiant_act_close_window(&comps[0].core, k_uptime_get());
	run_ms(12000);
	keys(true);
	run_ms(11800);
	zassert_equal(pair_end(), RM_PAIR_RUNS);
	run_ms(400);
	zassert_equal(pair_end(), RM_PAIR_NONE);
	n = blinks(2000, &off);
	zassert_within(n, 4, 1, "warning");
	keys(false);
	run_ms(5000);
	zassert_equal(state(&dn), RM_READY);
	zassert_equal(radiant_act_used_slots(&comps[0].core), 1);
	n = blinks(1000, &off);
	zassert_equal(n, 0);

	keys(true);
	run_ms(19800);
	zassert_equal(state(&dn), RM_READY);
	run_ms(3000);
	zassert_equal(state(&dn), RM_UNPAIRED);
	zassert_equal(radiant_act_used_slots(&comps[0].core), 0);
	keys(false);
	run_ms(3000);
}
#endif

/* ── Two levers on one gear changer ─────────────────────────────────────── */

static int other_send(const uint8_t *data, uint8_t n)
{
	if (other.out_n != 0u) {
		return -EBUSY;
	}
	memcpy(other.out, data, n);
	other.out_n = n;
	return 0;
}

static int other_frame(void *user, const uint8_t frame[8])
{
	(void)user;
	return other_send(frame, 8u);
}

static int other_burst(void *user, const uint8_t burst[24])
{
	(void)user;
	return other_send(burst, 24u);
}

static void pair_other(void)
{
	static const struct rm_control control = {
		.function = RADIANT_ACT_SHIFTING_FN_HARDER,
	};
	const struct rm_io io = { .send_frame = other_frame, .send_burst = other_burst };
	uint8_t scalar[32];

	for (uint8_t i = 0; i < sizeof(scalar); i++) {
		scalar[i] = (uint8_t)rnd(NULL, 8);
	}
	window(&comps[0], RADIANT_ACT_WINDOW_REMOTE);
	rm_link_init(&other.l, &io, &control, 1u, 1u, 0xC0FFEE01u, NULL);
	zassert_ok(rm_link_pair(&other.l, k_uptime_get(), RADIANT_ACT_WINDOW_REMOTE, 0u, scalar,
				RADIANT_ACT_SHIFTING_DEVICE_TYPE, RADIANT_ACT_PERIOD_STANDBY));
	zassert_true(rm_link_candidate(&other.l, k_uptime_get(), NEAR));
	other.on = true;
	for (int i = 0; i < 4000 && other.l.state != RM_READY; i++) {
		slot();
	}
	zassert_equal(other.l.state, RM_READY, "state %d", other.l.state);
}

static struct rm_counts app_counts(uint8_t *slot_n)
{
	const struct rm_link *l = rm_lock();
	struct rm_counts n = l->n;

	*slot_n = l->p.slot;
	rm_unlock();
	return n;
}

/* Both paired, the application's lever in slot `mine`, and its channel closed. */
static void two_levers(uint8_t mine)
{
	uint8_t at;

	before(NULL);
	comps[1].on_air = false;
	if (mine != 0u) {
		pair_other();
	}
	window(&comps[0], RADIANT_ACT_WINDOW_REMOTE);
	zassert_true(pair_ms() >= 0);
	if (mine == 0u) {
		run_ms(5000);           /* its channel closes: no acknowledgement from it */
		pair_other();
	}
	(void)app_counts(&at);
	zassert_equal(at, mine);
	zassert_equal(other.l.p.slot, 1u - mine);
	radiant_act_close_window(&comps[0].core, k_uptime_get());
	run_ms(12000);                  /* "joined" on the light too */
	zassert_false(chans[0].open);
}

static void both_inputs(bool pressed)
{
	rm_post_input(0u, pressed);
	k_sleep(K_USEC(200));           /* the rm thread: both before the next beacon */
	other.linger = k_uptime_get() + CONFIG_REMOTE_LINGER_MS;
	(void)rm_link_input(&other.l, k_uptime_get(), 0u, pressed);
}

/* Both pressed in one slot and let go in one slot, and `ms` more. How often the light
 * came on. */
static int press_two(int64_t ms)
{
	bool off;
	int n;

	memset(runs, 0, sizeof(runs));
	comps[0].gc.gear = 4;
	both_inputs(true);
	n = blinks(80, &off);
	both_inputs(false);
	return n + blinks(ms, &off);
}

static void sleep_now(void)
{
	comps[0].core.awake_until = k_uptime_get();
	run_ms(1000);
}

/* Equal strength: the gear changer hears neither frame and acknowledges nothing. The
 * two go again on different beacons, and both presses shift, awake and out of standby.
 * Quiet levers then hear their answers. The others spoil each other's, and the light says
 * that a press failed which did shift. */
ZTEST(rm_radio, test_two_levers_of_equal_strength)
{
	for (uint8_t k = 0; k < 4u; k++) {
		uint8_t mine = k & 1u;
		bool standby = k > 1u;
		struct rm_counts was;
		struct rm_counts n;
		uint8_t at;

		two_levers(mine);
		other.both = NEITHER;
		if (!standby) {
			tap();          /* awake, and the channel open */
			run_ms(500);
		}
		was = app_counts(&at);
		for (int i = 0; i < 5; i++) {
			uint32_t clashes = other.clashes;

			if (standby) {
				run_ms(4000);
				sleep_now();
			}
			int sign = press_two(1500);

			zassert_true(!IS_ENABLED(CONFIG_REMOTE_QUIET_LEVER) || sign == 0,
				     "no sign on the light");
			zassert_true(other.clashes > clashes, "they met");
			zassert_equal(runs[mine], 1u, "slot %u, standby %d, pair %d: %u", mine,
				      standby, i, runs[mine]);
			zassert_equal(runs[1u - mine], 1u, "the other: %u", runs[1u - mine]);
		}
		n = app_counts(&at);
		if (IS_ENABLED(CONFIG_REMOTE_QUIET_LEVER)) {
			zassert_equal(n.confirmed - was.confirmed, 5u);
			zassert_equal(n.unconfirmed + n.given_up, was.unconfirmed + was.given_up);
			zassert_equal(other.spoilt, 0u);
		} else {
			zassert_equal(n.confirmed + n.unconfirmed - was.confirmed -
				      was.unconfirmed, 5u);
			zassert_true(other.spoilt != 0u);
		}
	}
}

/* Capture: the gear changer hears the other lever's press and *released*, and both levers
 * take its acknowledgements for their own. The rider sees that this lever's press was not
 * confirmed; it is not sent again, and the next one shifts. */
ZTEST(rm_radio, test_a_press_lost_to_the_other_lever_is_shown)
{
	for (uint8_t k = 0; k < 4u; k++) {
		uint8_t mine = k & 1u;
		struct rm_counts was;
		struct rm_counts n;
		uint8_t at;
		bool off;

		two_levers(mine);
		if (k > 1u) {
			sleep_now();
		} else {
			tap();
			run_ms(500);
		}
		other.both = OTHER;
		was = app_counts(&at);
		zassert_true(press_two(2000) >= 5, "a fast blink");
		n = app_counts(&at);
		zassert_equal(runs[mine], 0u);
		zassert_equal(runs[1u - mine], 1u);
		zassert_equal(n.unconfirmed - was.unconfirmed, 1u);
		zassert_equal(n.confirmed, was.confirmed);
		zassert_equal(n.given_up, was.given_up);
		run_ms(3000);
		zassert_equal(runs[mine], 0u, "not sent again");
		tap();
		zassert_equal(blinks(1500, &off), 0);
		zassert_equal(runs[mine], 1u, "%u", runs[mine]);
		zassert_equal(app_counts(&at).confirmed - was.confirmed, 1u);
		run_ms(4000);
		zassert_false(chans[0].open, "closed again");
	}
}

/* The gear changer restarts while both frames wait for their beacons. Neither runs in the
 * new session, the light says so, and both levers work again. */
ZTEST(rm_radio, test_two_levers_and_a_restart)
{
	for (uint8_t mine = 0; mine < 2u; mine++) {
		struct rm_counts was;
		struct rm_counts n;
		uint32_t clashes;
		uint8_t at;
		bool off;

		two_levers(mine);
		tap();
		run_ms(500);
		was = app_counts(&at);
		other.both = NEITHER;
		clashes = other.clashes;
		memset(runs, 0, sizeof(runs));
		both_inputs(true);
		while (other.clashes == clashes) {
			slot();
		}
		comp_restart(&comps[0]);
		run_ms(60);
		both_inputs(false);
		zassert_true(blinks(3000, &off) >= 5, "a fast blink");
		n = app_counts(&at);
		zassert_equal(runs[0] + runs[1], 0, "of the old session");
		zassert_equal(n.unconfirmed + n.given_up - was.unconfirmed - was.given_up, 1u);
		run_ms(3000);
		other.both = NEITHER;
		tap();
		run_ms(500);
		at = (uint8_t)press_two(1500);
		zassert_true(!IS_ENABLED(CONFIG_REMOTE_QUIET_LEVER) || at == 0u);
		zassert_equal(runs[0], 1u, "%u", runs[0]);
		zassert_equal(runs[1], 1u, "%u", runs[1]);
	}
}

/* One lever, and the gear changer out of range: the press is given up after its second,
 * and shown. It does not run when the gear changer is back. */
ZTEST(rm_radio, test_a_press_out_of_range_is_shown)
{
	struct rm_counts was;
	uint8_t at;
	bool off;

	comps[1].on_air = false;
	window(&comps[0], RADIANT_ACT_WINDOW_REMOTE);
	zassert_true(pair_ms() >= 0);
	radiant_act_close_window(&comps[0].core, k_uptime_get());
	run_ms(12000);
	was = app_counts(&at);
	memset(runs, 0, sizeof(runs));
	comps[0].on_air = false;
	tap();
	zassert_true(blinks(3000, &off) >= 5, "a fast blink");
	zassert_equal(app_counts(&at).given_up - was.given_up, 1u);
	comps[0].on_air = true;
	run_ms(4000);
	zassert_equal(runs[at], 0u);
	tap();
	zassert_equal(blinks(1500, &off), 0);
	zassert_equal(runs[at], 1u);
}

/* A long press entry, a button held for 700 ms, and nothing heard of it from 100 ms on: the
 * gear changer ends the press with nothing run and answers its *released* with *expired*.
 * The *pressed* had been answered, and the light says all the same that it failed. */
ZTEST(rm_radio, test_an_expired_long_press_is_shown)
{
	uint8_t at;
	bool off;

	comps[1].on_air = false;
	window(&comps[0], RADIANT_ACT_WINDOW_REMOTE);
	zassert_true(pair_ms() >= 0);
	radiant_act_close_window(&comps[0].core, k_uptime_get());
	run_ms(12000);
	(void)app_counts(&at);
	memcpy(comps[0].core.input_map[0],
	       ((const uint8_t[5]){ (uint8_t)(at | RADIANT_ACT_PAT_LONG << 6), 0u, 0xFF,
				    RADIANT_ACT_A_STEP, 0xFF }), 5);
	comps[0].core.map_used = 1u;
	memset(runs, 0, sizeof(runs));
	rm_post_input(0u, true);
	run_ms(100);
	comps[0].on_air = false;
	run_ms(600);
	rm_post_input(0u, false);
	comps[0].on_air = true;
	zassert_true(blinks(3000, &off) >= 5, "a fast blink");
	zassert_equal(runs[at], 0u);
	zassert_equal(app_counts(&at).not_run, 1u);
	run_ms(1000);
	tap();
	zassert_equal(blinks(1500, &off), 0);
	zassert_equal(runs[at], 1u);
}

/* In standby the gear changer sends one slot in 30, and the radio gives a frame back
 * unsent when it has missed 8. One lever, its channel still open: a press at any moment
 * between two beacons shifts, once, and at the next beacon, whatever the lever's slot. */
ZTEST(rm_radio, test_a_press_between_two_standby_beacons)
{
	for (uint8_t mine = 0; mine < 2u; mine++) {
		uint32_t lost = 0u;
		uint32_t twice = 0u;
		uint32_t late = 0u;

		two_levers(mine);
		other.on = false;
		for (int i = 0; i < 30; i++) {
			tap();
			run_ms(300);
			sleep_now();
			for (int k = 0; k < i; k++) {
				slot();
			}
			zassert_true(chans[0].open);
			memset(runs, 0, sizeof(runs));
			comps[0].gc.gear = 4;
			tap();
			run_ms(200);            /* 280 ms, and a beacon every 250 */
			late += runs[mine] == 0u ? 1u : 0u;
			run_ms(1300);
			lost += runs[mine] == 0u ? 1u : 0u;
			twice += runs[mine] > 1u ? 1u : 0u;
		}
		zassert_equal(lost, 0u, "slot %u: %u of 30 presses lost", mine, lost);
		zassert_equal(twice, 0u, "slot %u: %u of 30 presses ran twice", mine, twice);
		zassert_equal(late, 0u, "slot %u: %u of 30 presses late", mine, late);
	}
}

/* ── A lever that sleeps (rm_wait.h) ────────────────────────────────────── */

static uint8_t open_chans(void)
{
	uint8_t n = 0u;

	for (uint8_t ch = 0; ch < CHANS; ch++) {
		n += chans[ch].open ? 1u : 0u;
	}
	return n;
}

/* A minute in which nobody touches it. */
static void a_minute(const char *what)
{
	uint32_t was = dog.passes;

	dog.longest = 0;
	run_ms(60000);
	printk("  %s: %u wakes in 60 s, the watchdog fed every %d ms at most\n", what,
	       dog.passes - was, (int)dog.longest);
	zassert_equal(open_chans(), 0u, "%s", what);
	zassert_true(dog.passes - was <= 60000u / RM_SLEEP_MS + 1u, "%s: %u wakes", what,
		     dog.passes - was);
	zassert_true(dog.longest > 0 && dog.longest <= 2 * RM_SLEEP_MS + RESTART_ROUND_MS,
		     "%s: %d ms", what, (int)dog.longest);
}

static void paired_and_asleep(void)
{
	comps[1].on_air = false;
	window(&comps[0], RADIANT_ACT_WINDOW_REMOTE);
	zassert_true(pair_ms() >= 0);
	radiant_act_close_window(&comps[0].core, k_uptime_get());
	run_ms(12000);                  /* the linger, and the light */
}

ZTEST(rm_radio, test_an_idle_lever_sleeps)
{
	run_ms(12000);
	a_minute("not paired");
	paired_and_asleep();
	a_minute("paired");
	tap();
	run_ms(12000);
	a_minute("after a press");
	comps[0].on_air = false;
	tap();
	run_ms(10000);
	a_minute("after a press out of range");
}

/* A press after a long sleep opens the channel as fast as one after a short one: at once,
 * and from the button after its debounce. At any time since the last wake. */
ZTEST(rm_radio, test_a_press_out_of_a_long_sleep)
{
	paired_and_asleep();
	for (int i = 0; i < 12; i++) {
		int64_t t0;
		uint8_t at;

		run_ms(12000 + 450 * i);
		(void)app_counts(&at);
		run_ms(4 * RM_TICK_MS);
		memset(runs, 0, sizeof(runs));
		comps[0].gc.gear = 4;
		zassert_equal(open_chans(), 0u);
		t0 = k_uptime_ticks();
		if (i % 2 == 0) {
			rm_post_input(0u, true);
		} else {
			zassert_ok(gpio_emul_input_set(sw[0].port, sw[0].pin, 1));
		}
		while (open_chans() == 0u && k_uptime_ticks() - t0 < k_ms_to_ticks_ceil64(1000)) {
			k_sleep(K_USEC(100));
		}
		t0 = k_ticks_to_us_floor64(k_uptime_ticks() - t0);
		zassert_true(t0 <= (i % 2 == 0 ? 300 : 16000), "press %d: %d us", i, (int)t0);
		run_ms(80);
		if (i % 2 == 0) {
			rm_post_input(0u, false);
		} else {
			zassert_ok(gpio_emul_input_set(sw[0].port, sw[0].pin, 0));
		}
		run_ms(500);
		zassert_equal(runs[at], 1u, "press %d ran %u times", i, runs[at]);
	}
}

/* Something holds a button down in a bag: the radio goes off after REMOTE_HOLD_MAX_S and
 * the lever sleeps, with the button still down. Let go and pressed again, it shifts. */
ZTEST(rm_radio, test_a_button_held_in_a_bag)
{
	uint8_t at;

	paired_and_asleep();
	(void)app_counts(&at);
	zassert_ok(gpio_emul_input_set(sw[0].port, sw[0].pin, 1));
	run_ms(1000);
	zassert_equal(open_chans(), 1u);
	run_ms(CONFIG_REMOTE_HOLD_MAX_S * 1000);
	a_minute("a button held down");
	memset(runs, 0, sizeof(runs));
	zassert_ok(gpio_emul_input_set(sw[0].port, sw[0].pin, 0));
	run_ms(1000);
	zassert_equal(open_chans(), 0u, "nothing goes");
	comps[0].gc.gear = 4;
	zassert_ok(gpio_emul_input_set(sw[0].port, sw[0].pin, 1));
	run_ms(80);
	zassert_ok(gpio_emul_input_set(sw[0].port, sw[0].pin, 0));
	run_ms(500);
	zassert_equal(runs[at], 1u, "%u", runs[at]);
}

/* What the shell and the buttons ask for out of a sleep happens now, not at the next wake
 * of the watchdog. Nothing here takes the lock to look: that would wake the thread. */
ZTEST(rm_radio, test_what_wakes_a_sleeping_lever)
{
	uint32_t pairings;

	paired_and_asleep();
	run_ms(7000);
	pairings = rm_radio_counts()->pairings;
	rm_button_do(RM_BTN_PAIR);
	k_sleep(K_MSEC(1));
	zassert_equal(rm_radio_counts()->pairings, pairings + 1u, "a hold");
	zassert_equal(open_chans(), 1u);
	rm_pair_stop();
	run_ms(19000);

	zassert_equal(open_chans(), 0u);
	zassert_ok(rm_pair_start(RADIANT_ACT_SHIFTING_DEVICE_TYPE, false));
	k_sleep(K_MSEC(1));
	zassert_equal(open_chans(), 1u, "rm pair");
	rm_pair_stop();
	run_ms(19000);

	zassert_equal(open_chans(), 0u);
	rm_forget();
	k_sleep(K_MSEC(1));
	zassert_equal(open_chans(), 1u, "rm forget");
	run_ms(5000);
	zassert_equal(radiant_act_used_slots(&comps[0].core), 0);
}

/* The gear changer restarts, the lever hears its new session, and it is gone: the radio
 * was on until the lever was reset. Now it is off after RM_REJOIN_MS, and the lever
 * sleeps. The pairing stays, and the next presses shift. */
ZTEST(rm_radio, test_a_component_that_goes_in_the_rejoin)
{
	int64_t t0;
	uint8_t at;
	bool rejoins = false;

	paired_and_asleep();
	(void)app_counts(&at);
	comp_restart(&comps[0]);
	tap();
	t0 = k_uptime_get();
	while (!rejoins && k_uptime_get() - t0 < 3000) {
		slot();
		rejoins = rm_lock()->rejoin;
		rm_unlock();
	}
	zassert_true(rejoins);
	comps[0].on_air = false;
	t0 = k_uptime_get();
	while (open_chans() != 0u) {
		slot();
		zassert_true(k_uptime_get() - t0 < RM_REJOIN_MS + 1000, "still on");
	}
	printk("  the radio is off %d ms after the gear changer went\n",
	       (int)(k_uptime_get() - t0));
	run_ms(12000);
	a_minute("without its gear changer");
	comps[0].on_air = true;
	memset(runs, 0, sizeof(runs));
	tap();
	run_ms(1000);
	tap();
	run_ms(6000);
	zassert_equal(runs[at], 2u, "%u", runs[at]);
	zassert_false(rm_lock()->rejoin);
	rm_unlock();
	zassert_equal(open_chans(), 0u);
}
