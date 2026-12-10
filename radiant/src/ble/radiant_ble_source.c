/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ble_source.c - see radiant_ble_source.h.
 *
 * Every notification becomes the ANT+ page an equivalent ANT+ sensor would
 * have sent, and that page goes through the ANT+ adapter. Nothing here posts
 * a sample of its own, so there is no second copy of any field_id, scale or
 * accumulator rule to drift from the adapters.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/spinlock.h>

#include <radiant/radiant_binding.h>
#include <radiant/radiant_ble_decode.h>
#include <radiant/radiant_ble_source.h>
#include <radiant/radiant_bridge.h>
#include <radiant/radiant_bsc_adapter.h>
#include <radiant/radiant_hr_adapter.h>
#include <radiant/radiant_power_adapter.h>
#include <radiant/radiant_profile_bsc.h>

#ifdef CONFIG_RADIANT_BLE_SOURCE_MAX
#define SOURCE_MAX CONFIG_RADIANT_BLE_SOURCE_MAX
#else
#define SOURCE_MAX 4
#endif

#define ANT_DEVTYPE_HR    0x78u
#define ANT_DEVTYPE_POWER 0x0Bu
#define ANT_DEVTYPE_BSC   0x79u

/* Page 0x10 (Bicycle Power Rev 5.1 Table 8-1). */
#define POWER_PAGE_STD    0x10u
#define POWER_BYTE_NONE   0xFFu /* pedal balance / cadence "invalid" */
#define POWER_CADENCE_MAX 254u

/* The longest gap the beat synthesis bridges, as the power adapter's
 * RADIANT_POWER_MAX_GAP_US: past it nobody measured the beats. */
#define HR_SYNTH_MAX_GAP_US (5u * 1000000u)

struct hr_state {
	struct radiant_hr_adapter adapter;
	uint16_t event_1024; /* synthesised beat event time */
	uint8_t  beats;      /* synthesised beat count */
	bool     rr_seen;    /* the strap sends RR intervals */
	bool     have_t;
	uint64_t last_t_us;
	uint64_t phase_us;   /* time since the last synthesised beat */
	uint64_t beat_us;    /* synthesised beat times, summed */
};

struct power_state {
	struct radiant_power_adapter adapter;
	struct radiant_profile_bsc_calc crank;
	uint8_t  event_count;
	uint16_t acc_power;
};

struct radiant_ble_source {
	bool in_use;
	bool attached;
	enum radiant_ble_source_kind kind;
	bt_addr_le_t identity;
	uint32_t binding;
	uint32_t used_seq; /* larger = attached more recently */
	union {
		struct hr_state hr;
		struct power_state pw;
		struct radiant_bsc_adapter bsc;
	} u;
};

static struct radiant_ble_source slots[SOURCE_MAX];
static uint32_t seq;
static struct k_spinlock lock;
/* Serializes attach() against forget()/forget_identity(). attach() drops
 * the spinlock while it restores the row, and a forget in that gap would
 * free the slot under it: the restored row then leaks or lands on a peer
 * that took the slot since. Neither side can repair it alone, since the row
 * the restore returned may be the one the forget is unbinding. */
static K_MUTEX_DEFINE(table_mtx);

uint8_t radiant_ble_source_devtype(enum radiant_ble_source_kind kind)
{
	switch (kind) {
	case RADIANT_BLE_SOURCE_HR:
		return ANT_DEVTYPE_HR;
	case RADIANT_BLE_SOURCE_POWER:
		return ANT_DEVTYPE_POWER;
	case RADIANT_BLE_SOURCE_CSC:
		return ANT_DEVTYPE_BSC;
	default:
		return 0u;
	}
}

uint16_t radiant_ble_source_char_uuid16(enum radiant_ble_source_kind kind)
{
	switch (kind) {
	case RADIANT_BLE_SOURCE_HR:
		return RADIANT_BLE_UUID16_HEART_RATE_MEAS;
	case RADIANT_BLE_SOURCE_POWER:
		return RADIANT_BLE_UUID16_CYCLING_POWER_MEAS;
	case RADIANT_BLE_SOURCE_CSC:
		return RADIANT_BLE_UUID16_CSC_MEAS;
	default:
		return 0u;
	}
}

/* FNV-1a, 64 bit: deterministic, no table, and the uuid is a label, not a
 * secret (radiant_binding.h). */
static uint64_t fnv1a(uint64_t h, const uint8_t *p, size_t n)
{
	for (size_t i = 0u; i < n; i++) {
		h ^= p[i];
		h *= 0x100000001B3ull;
	}
	return h;
}

void radiant_ble_source_identity(const bt_addr_le_t *identity, uint8_t devtype,
				 uint16_t *devnum, uint8_t *trans_type,
				 uint64_t *uuid)
{
	static const uint8_t tag[] = { 'B', 'L', 'E' };
	uint64_t h = 0xCBF29CE484222325ull;
	uint64_t id;

	if (identity == NULL) {
		return;
	}
	h = fnv1a(h, tag, sizeof(tag));
	h = fnv1a(h, &identity->type, 1u);
	h = fnv1a(h, identity->a.val, sizeof(identity->a.val));
	id = h;

	if (devnum != NULL) {
		uint16_t d = (uint16_t)(id ^ (id >> 16) ^ (id >> 32) ^ (id >> 48));

		*devnum = (d != 0u) ? d : 1u;
	}
	if (trans_type != NULL) {
		*trans_type = (uint8_t)(id >> 56);
	}
	if (uuid != NULL) {
		uint64_t u = fnv1a(id, &devtype, 1u);

		*uuid = (u != 0u) ? u : 1u;
	}
}

static void state_init(struct radiant_ble_source *s)
{
	memset(&s->u, 0, sizeof(s->u));
	switch (s->kind) {
	case RADIANT_BLE_SOURCE_HR:
		radiant_hr_adapter_init(&s->u.hr.adapter);
		break;
	case RADIANT_BLE_SOURCE_POWER:
		radiant_power_adapter_init(&s->u.pw.adapter);
		radiant_profile_bsc_calc_init(&s->u.pw.crank, 0u);
		break;
	case RADIANT_BLE_SOURCE_CSC:
		radiant_bsc_adapter_init(&s->u.bsc, 0u, 0u);
		break;
	default:
		break;
	}
}

static struct radiant_ble_source *pick_slot(const bt_addr_le_t *identity,
					    enum radiant_ble_source_kind kind)
{
	struct radiant_ble_source *oldest = NULL;
	size_t i;

	for (i = 0u; i < SOURCE_MAX; i++) {
		if (slots[i].in_use && slots[i].kind == kind &&
		    bt_addr_le_eq(&slots[i].identity, identity)) {
			return &slots[i];
		}
	}
	for (i = 0u; i < SOURCE_MAX; i++) {
		if (!slots[i].in_use) {
			return &slots[i];
		}
	}
	for (i = 0u; i < SOURCE_MAX; i++) {
		if (!slots[i].attached &&
		    (oldest == NULL || slots[i].used_seq < oldest->used_seq)) {
			oldest = &slots[i];
		}
	}
	return oldest;
}

static struct radiant_ble_source *attach_locked(const bt_addr_le_t *identity,
						     enum radiant_ble_source_kind kind)
{
	struct radiant_ble_source *s;
	uint8_t devtype = radiant_ble_source_devtype(kind);
	uint16_t devnum;
	uint8_t trans;
	uint64_t uuid;
	uint32_t binding;
	uint32_t evicted = RADIANT_BINDING_NONE;
	bool fresh;
	k_spinlock_key_t key;
	int rc;

	if (identity == NULL || devtype == 0u) {
		return NULL;
	}
	radiant_ble_source_identity(identity, devtype, &devnum, &trans, &uuid);

	/* The slot FIRST, so a refused attach touches the binding table not at
	 * all, and so that reusing a detached peer's slot frees its row before
	 * this peer's row is made: with the shared 8-row table full, the
	 * evicted row is the room the new one needs. A claimed slot is marked
	 * attached at once, so no other attach can pick it meanwhile. */
	key = k_spin_lock(&lock);
	s = pick_slot(identity, kind);
	if (s == NULL) {
		k_spin_unlock(&lock, key);
		return NULL;
	}
	fresh = !(s->in_use && s->kind == kind &&
		  bt_addr_le_eq(&s->identity, identity));
	if (fresh) {
		/* A free slot, or the oldest detached peer's. That peer loses
		 * its slot and with it its binding: nothing would ever release
		 * the row otherwise. Its uuid is derived, so it comes back the
		 * same if the peer is attached again. */
		if (s->in_use) {
			evicted = s->binding;
		}
		s->in_use = true;
		s->kind = kind;
		bt_addr_le_copy(&s->identity, identity);
		s->binding = RADIANT_BINDING_NONE;
		state_init(s);
	}
	s->attached = true;
	s->used_seq = ++seq;
	k_spin_unlock(&lock, key);

	/*
	 * The table has no lock of its own; every writer of it runs in thread
	 * context. NOT ATOMIC with the announcements: the unbind and the
	 * binding_changed() calls below are separate steps, and a sink may
	 * block in binding_changed(), so a bind on another thread (an ANT+
	 * bind) can take a freed index in between and a sink can see
	 * (index, row) arrive before (index, NULL). A sink must treat each
	 * announcement against radiant_binding_get() at the time it handles
	 * it, not as an ordered log (radiant/docs/integration.md).
	 */
	if (evicted != RADIANT_BINDING_NONE &&
	    radiant_binding_unbind(evicted) == 0) {
		radiant_bridge_binding_changed(evicted, NULL);
	}

	/* Restoring the same (key, uuid) again is a no-op returning the same
	 * row, which is the reconnect case. */
	rc = radiant_binding_restore_on(RADIANT_BINDING_TRANSPORT_BLE, devnum,
					devtype, trans, uuid, NULL,
					RADIANT_BLE_SOURCE_PERIOD, &binding);
	key = k_spin_lock(&lock);
	if (rc != 0) {
		/* No row (table full of ANT+ rows, or a uuid clash): give the
		 * slot back rather than stream into no source. */
		if (fresh) {
			memset(s, 0, sizeof(*s));
		} else {
			s->attached = false;
		}
		k_spin_unlock(&lock, key);
		return NULL;
	}
	s->binding = binding;
	k_spin_unlock(&lock, key);

	radiant_bridge_binding_changed(binding, radiant_binding_get(binding));
	return s;
}

static void forget_identity_locked(const bt_addr_le_t *identity)
{
	uint32_t gone[SOURCE_MAX];
	size_t n = 0u;
	k_spinlock_key_t key;

	if (identity == NULL) {
		return;
	}
	key = k_spin_lock(&lock);
	for (size_t i = 0u; i < SOURCE_MAX; i++) {
		if (slots[i].in_use && bt_addr_le_eq(&slots[i].identity, identity)) {
			gone[n++] = slots[i].binding;
			memset(&slots[i], 0, sizeof(slots[i]));
		}
	}
	k_spin_unlock(&lock, key);

	/* Unbind and announce are separate steps, as in attach(): another
	 * thread's bind can reuse the index in between. */
	for (size_t i = 0u; i < n; i++) {
		if (radiant_binding_unbind(gone[i]) == 0) {
			radiant_bridge_binding_changed(gone[i], NULL);
		}
	}
}

void radiant_ble_source_detach(struct radiant_ble_source *src)
{
	k_spinlock_key_t key;

	if (src == NULL) {
		return;
	}
	key = k_spin_lock(&lock);
	src->attached = false;
	k_spin_unlock(&lock, key);
}

static void forget_locked(struct radiant_ble_source *src)
{
	uint32_t binding;
	k_spinlock_key_t key;

	if (src == NULL) {
		return;
	}
	key = k_spin_lock(&lock);
	if (!src->in_use) {
		k_spin_unlock(&lock, key);
		return;
	}
	binding = src->binding;
	memset(src, 0, sizeof(*src));
	k_spin_unlock(&lock, key);

	if (radiant_binding_unbind(binding) == 0) {
		radiant_bridge_binding_changed(binding, NULL);
	}
}

struct radiant_ble_source *radiant_ble_source_attach(const bt_addr_le_t *identity,
						     enum radiant_ble_source_kind kind)
{
	struct radiant_ble_source *s;

	k_mutex_lock(&table_mtx, K_FOREVER);
	s = attach_locked(identity, kind);
	k_mutex_unlock(&table_mtx);
	return s;
}

void radiant_ble_source_forget_identity(const bt_addr_le_t *identity)
{
	k_mutex_lock(&table_mtx, K_FOREVER);
	forget_identity_locked(identity);
	k_mutex_unlock(&table_mtx);
}

void radiant_ble_source_forget(struct radiant_ble_source *src)
{
	k_mutex_lock(&table_mtx, K_FOREVER);
	forget_locked(src);
	k_mutex_unlock(&table_mtx);
}

uint32_t radiant_ble_source_binding(const struct radiant_ble_source *src)
{
	return (src != NULL && src->in_use) ? src->binding : RADIANT_BINDING_NONE;
}

void radiant_ble_source_reset(void)
{
	k_spinlock_key_t key = k_spin_lock(&lock);

	memset(slots, 0, sizeof(slots));
	seq = 0u;
	k_spin_unlock(&lock, key);
}

/* ── HR ─────────────────────────────────────────────────────────────────── */

/* Beats from the heart rate, for a strap that sends no RR intervals: one
 * beat every 60/bpm s of the time since the last notification. */
static void hr_synth(struct hr_state *h, uint16_t bpm, uint64_t t_us)
{
	uint64_t dt;
	uint64_t beat;

	if (!h->have_t) {
		h->have_t = true;
		h->last_t_us = t_us;
		return;
	}
	dt = (t_us > h->last_t_us) ? (t_us - h->last_t_us) : 0u;
	h->last_t_us = t_us;
	if (bpm == 0u || dt > HR_SYNTH_MAX_GAP_US) {
		/* No beats measured: restart the phase, as the ANT+ strap's
		 * count would stand still. */
		h->phase_us = 0u;
		return;
	}
	beat = 60000000u / bpm;
	h->phase_us += dt;
	while (h->phase_us >= beat) {
		h->phase_us -= beat;
		h->beats++;
		h->beat_us += beat;
	}
	/* The event time is the summed beat times in 1/1024 s, converted from
	 * the exact sum so the rounding never accumulates. */
	h->event_1024 = (uint16_t)((h->beat_us * 1024u) / 1000000u);
}

static int on_hr(struct radiant_ble_source *s, const uint8_t *data, size_t len,
		 uint64_t t_us)
{
	struct hr_state *h = &s->u.hr;
	struct radiant_ble_dec_hrs m;
	uint8_t body[8];
	int rc;

	rc = radiant_ble_decode_hrs(data, len, &m);
	if (rc < 0) {
		return rc;
	}

	if (m.has_rr) {
		h->rr_seen = true;
		for (size_t i = 0u; i < m.rr_count; i++) {
			h->event_1024 += radiant_ble_dec_hrs_rr(&m, i);
			h->beats++;
		}
	} else if (!h->rr_seen) {
		hr_synth(h, m.bpm, t_us);
	}
	/* Once a strap has sent RR intervals, a notification without any
	 * means no beat since the last one: the counters stand still, as an
	 * ANT+ strap's do between beats. */

	memset(body, 0xFF, sizeof(body));
	body[0] = 0x00u; /* page 0; the adapter reads bytes 4..7 only */
	body[4] = (uint8_t)h->event_1024;
	body[5] = (uint8_t)(h->event_1024 >> 8);
	body[6] = h->beats;
	body[7] = (m.bpm > 255u) ? 255u : (uint8_t)m.bpm;
	return (int)radiant_hr_adapter_decode(&h->adapter, s->binding, body, t_us);
}

/* ── Power ──────────────────────────────────────────────────────────────── */

static uint8_t power_cadence(struct power_state *p,
			     const struct radiant_ble_dec_cps *m, uint64_t t_us)
{
	struct radiant_profile_bsc_event ev;
	struct radiant_profile_bsc_result r;
	uint32_t rpm;
	int rc;

	if (!m->has_crank) {
		return POWER_BYTE_NONE;
	}
	ev.time_1024 = m->crank_event_1024ths;
	ev.revs = m->crank_revs;
	/* t_us >> 10: radiant_bsc_adapter.c's "about ms" host clock. */
	rc = radiant_profile_bsc_calc_update(&p->crank, &ev,
					     (uint32_t)(t_us >> 10),
					     RADIANT_PROFILE_BSC_KIND_CADENCE,
					     0u, &r);
	if (rc < 0 || rc == RADIANT_PROFILE_BSC_BASELINE) {
		return POWER_BYTE_NONE;
	}
	rpm = ((uint32_t)r.value + 50u) / 100u;
	return (rpm > POWER_CADENCE_MAX) ? POWER_CADENCE_MAX : (uint8_t)rpm;
}

static int on_power(struct radiant_ble_source *s, const uint8_t *data,
		    size_t len, uint64_t t_us)
{
	struct power_state *p = &s->u.pw;
	struct radiant_ble_dec_cps m;
	uint8_t body[8];
	uint16_t watts;
	int rc;

	rc = radiant_ble_decode_cps(data, len, &m);
	if (rc < 0) {
		return rc;
	}

	watts = (m.power_w < 0) ? 0u : (uint16_t)m.power_w;
	p->event_count++;
	p->acc_power += watts;

	body[0] = POWER_PAGE_STD;
	body[1] = p->event_count;
	body[2] = POWER_BYTE_NONE;
	body[3] = power_cadence(p, &m, t_us);
	body[4] = (uint8_t)p->acc_power;
	body[5] = (uint8_t)(p->acc_power >> 8);
	body[6] = (uint8_t)watts;
	body[7] = (uint8_t)(watts >> 8);
	return (int)radiant_power_adapter_decode(&p->adapter, s->binding, body,
						 t_us);
}

/* ── Speed and cadence ──────────────────────────────────────────────────── */

static int on_csc(struct radiant_ble_source *s, const uint8_t *data, size_t len,
		  uint64_t t_us)
{
	struct radiant_ble_dec_csc m;
	struct radiant_profile_bsc_event cad;
	struct radiant_profile_bsc_event spd;
	uint8_t body[8];
	int rc;

	rc = radiant_ble_decode_csc(data, len, &m);
	if (rc < 0) {
		return rc;
	}

	cad.time_1024 = m.crank_event_1024ths;
	cad.revs = m.crank_revs;
	spd.time_1024 = m.wheel_event_1024ths;
	spd.revs = (uint16_t)m.wheel_revs;

	if (m.has_wheel && m.has_crank) {
		(void)radiant_profile_bsc_encode_combined(&cad, &spd, body);
		return (int)radiant_bsc_adapter_decode_combined(&s->u.bsc,
								s->binding,
								body, t_us);
	}
	if (m.has_wheel) {
		(void)radiant_profile_bsc_encode_page0(false, &spd, body);
		return (int)radiant_bsc_adapter_decode_speed(&s->u.bsc,
							     s->binding, body,
							     t_us);
	}
	if (m.has_crank) {
		(void)radiant_profile_bsc_encode_page0(false, &cad, body);
		return (int)radiant_bsc_adapter_decode_cadence(&s->u.bsc,
							       s->binding,
							       body, t_us);
	}
	return 0;
}

int radiant_ble_source_on_notify(struct radiant_ble_source *src,
				 uint16_t char_uuid16, const uint8_t *data,
				 size_t len, uint64_t t_us)
{
	k_spinlock_key_t key;
	int rc;

	if (src == NULL || data == NULL) {
		return -EINVAL;
	}

	key = k_spin_lock(&lock);
	if (!src->in_use || !src->attached) {
		rc = -EINVAL;
	} else if (char_uuid16 == RADIANT_BLE_UUID16_RSC_MEAS) {
		rc = -ENOTSUP;
	} else if (char_uuid16 != radiant_ble_source_char_uuid16(src->kind)) {
		rc = -EINVAL;
	} else {
		switch (src->kind) {
		case RADIANT_BLE_SOURCE_HR:
			rc = on_hr(src, data, len, t_us);
			break;
		case RADIANT_BLE_SOURCE_POWER:
			rc = on_power(src, data, len, t_us);
			break;
		case RADIANT_BLE_SOURCE_CSC:
			rc = on_csc(src, data, len, t_us);
			break;
		default:
			rc = -EINVAL;
			break;
		}
	}
	k_spin_unlock(&lock, key);
	return rc;
}
