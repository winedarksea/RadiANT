/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_act_strength.c - the Strength kind (component kind 6) on the
 * Equipment Component core: see radiant_act_strength.h.
 *
 * Provenance: this project's own specification (docs/radiant-strength.md);
 * no ANT+ document was read for it. The reference model is
 * tools/ant_component.py, class Strength; this file follows it rule for
 * rule (each function names the model method it mirrors), and
 * tools/ec_kind_parity.py checks it byte for byte.
 *
 * Kernel-free: no clock read, no allocation. The caller holds the core's
 * lock and gives the time.
 */
#include <errno.h>
#include <string.h>

#include <radiant/radiant_act_strength.h>

#define ST(c)  ((struct radiant_strength *)(c)->kind_state)
#define NA16   RADIANT_STRENGTH_NA16
#define NS16   RADIANT_STRENGTH_NS16
#define UNK16  RADIANT_STRENGTH_UNKNOWN16

#define DETAIL_DROP_MSGS 32u

static const uint8_t detail_page_no[RADIANT_STRENGTH_D_COUNT] = { 3, 4, 5, 6, 7, 15 };
/* The BLE group bit of each detail page (6.2). */
static const uint8_t detail_group_bit[RADIANT_STRENGTH_D_COUNT] = { 7, 8, 9, 11, 12, 10 };

/* The feature bit each detail field needs (4.2), 0 none: Strength.DETAIL_FIELDS. */
static const uint8_t detail_field_bit[RADIANT_STRENGTH_D_COUNT][3] = {
	{ 16, 17, 21 },   /* peak velocity, ROM, MPV */
	{ 0, 0, 0 },      /* the page needs bit 29 */
	{ 19, 19, 18 },   /* mean power, peak power, peak force */
	{ 0, 0, 0 },      /* the load: its own rules */
	{ 21, 21, 20 },   /* time to peak, eccentric velocity, balance */
	{ 30, 30, 18 },   /* eccentric mean and peak power, mean force */
};

static bool fb(const struct radiant_act_core *c, unsigned bit)
{
	return ((c->cfg.features >> bit) & 1u) != 0u;
}

static uint16_t sat16(int64_t v, uint16_t top)
{
	return v < 0 ? 0u : (v > top ? top : (uint16_t)v);
}

static uint32_t sat24(int64_t v)
{
	return v < 0 ? 0u : (v > 0xFFFFFC ? 0xFFFFFCu : (uint32_t)v);
}

static void put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

/* ── Field codecs (4.2, 6.2) ────────────────────────────────────────────── */

/* One field: its first bit (byte * 8 + bit) and width in bits; `k` a
 * reserved run that is always 0 (no value of its own). */
struct sf {
	uint8_t at;
	uint8_t width;
	uint8_t k;
};

#define F(byte, bit, w) { (uint8_t)((byte) * 8 + (bit)), (w), 0 }
#define K(byte, bit, w) { (uint8_t)((byte) * 8 + (bit)), (w), 1 }

static const struct sf L1[] = {
	F(1, 0, 4), F(1, 4, 4), F(2, 0, 8), F(3, 0, 8), F(4, 0, 8), F(5, 0, 1),
	F(5, 1, 1), F(5, 2, 1), F(5, 3, 1), F(5, 4, 1), F(5, 5, 1), F(5, 6, 1),
	K(5, 7, 1), F(6, 0, 8),
};
static const struct sf L2[] = {
	F(1, 0, 16), F(3, 0, 16), F(5, 0, 1), F(5, 1, 1), F(5, 2, 1), F(5, 3, 1),
	F(5, 4, 2), F(5, 6, 1), F(5, 7, 1), F(6, 0, 16),
};
static const struct sf L_DETAIL[] = {
	F(1, 0, 8), F(2, 0, 16), F(4, 0, 16), F(6, 0, 16),
};
static const struct sf L7[] = {
	F(1, 0, 8), F(2, 0, 16), F(4, 0, 16), F(6, 0, 8),
};
static const struct sf L9[] = {
	F(1, 0, 16), F(3, 0, 16), F(5, 0, 8), F(6, 0, 8), F(7, 0, 8),
};
static const struct sf L10[] = {
	F(1, 0, 8), F(2, 0, 24), F(5, 0, 24),
};
static const struct sf L11[] = {
	F(1, 0, 8), F(2, 0, 16), F(4, 0, 7), K(4, 7, 1), F(5, 0, 8), F(6, 0, 8),
};
static const struct sf L13[] = {
	F(1, 0, 8), F(2, 0, 16), F(4, 0, 16), F(6, 0, 8),
};
static const struct sf L_DATA[] = {
	F(0, 0, 1), K(0, 1, 15), F(2, 0, 4), K(2, 4, 4), F(3, 0, 16),
	F(5, 0, 16), F(7, 0, 8), F(8, 0, 7), K(8, 7, 1), F(9, 0, 8),
};

#undef F
#undef K

static const struct sf *layout(uint8_t page, uint8_t *n)
{
#define L(x) (*n = (uint8_t)(sizeof(x) / sizeof((x)[0])), (x))
	switch (page) {
	case 0: return L(L_DATA);
	case 1: return L(L1);
	case 2: return L(L2);
	case 3: case 4: case 5: case 6: case 12: case 15: return L(L_DETAIL);
	case 7: return L(L7);
	case 9: return L(L9);
	case 10: return L(L10);
	case 11: return L(L11);
	case 13: return L(L13);
	default: *n = 0; return NULL;
	}
#undef L
}

static void put_bits(uint8_t *out, unsigned at, unsigned width, uint32_t v)
{
	for (unsigned i = 0; i < width; i++) {
		uint8_t m = (uint8_t)(1u << ((at + i) & 7u));

		if ((v >> i) & 1u) {
			out[(at + i) >> 3] |= m;
		} else {
			out[(at + i) >> 3] &= (uint8_t)~m;
		}
	}
}

static uint32_t get_bits(const uint8_t *in, unsigned at, unsigned width)
{
	uint32_t v = 0;

	for (unsigned i = 0; i < width; i++) {
		v |= (uint32_t)((in[(at + i) >> 3] >> ((at + i) & 7u)) & 1u) << i;
	}
	return v;
}

int radiant_act_strength_page_encode(uint8_t page, const uint32_t *v,
				     uint8_t *out)
{
	uint8_t n;
	const struct sf *l = layout(page, &n);
	int k = 0;

	if (l == NULL) {
		return -EINVAL;
	}
	memset(out, 0xFF, page == 0u ? RADIANT_STRENGTH_DATA_LEN : 8u);
	if (page != 0u) {
		out[0] = page;
	}
	for (uint8_t i = 0; i < n; i++) {
		put_bits(out, l[i].at, l[i].width, l[i].k ? 0u : v[k]);
		k += l[i].k ? 0 : 1;
	}
	return k;
}

int radiant_act_strength_page_decode(uint8_t page, const uint8_t *in,
				     uint32_t *v)
{
	uint8_t n;
	const struct sf *l = layout(page, &n);
	int k = 0;

	if (l == NULL) {
		return -EINVAL;
	}
	for (uint8_t i = 0; i < n; i++) {
		if (!l[i].k) {
			v[k++] = get_bits(in, l[i].at, l[i].width);
		}
	}
	return k;
}

/* The groups of the Attempt and Set records (6.2): item widths in bytes
 * by flag bit 6-13, 0 ends; a bit with none is not a group. */
static const uint8_t G_ATTEMPT[8][4] = {
	{ 1, 2 }, { 2, 2, 2 }, { 2, 2, 2 }, { 2, 2, 2 }, { 2, 2, 2 },
	{ 2, 2, 2 }, { 2, 2, 1 }, { 4 },
};
static const uint8_t G_SET[8][4] = {
	{ 2, 1, 1, 1 }, { 3, 3 }, { 2, 1, 1, 1 }, { 2, 2, 2 }, { 2, 2, 2 },
	{ 0 }, { 0 }, { 4 },
};

static uint8_t group_len(bool attempt, uint8_t bit)
{
	const uint8_t *w = (attempt ? G_ATTEMPT : G_SET)[bit - 6u];
	uint8_t n = 0;

	for (uint8_t i = 0; i < 4u && w[i] != 0u; i++) {
		n = (uint8_t)(n + w[i]);
	}
	return n;
}

int radiant_act_strength_note_encode(bool attempt,
				     const struct radiant_strength_note *nt,
				     uint8_t *out, size_t cap)
{
	size_t n = attempt ? 6u : 4u;

	if (cap < n || (nt->flags & 0xC000u) != 0u) {
		return -EINVAL;
	}
	put16(&out[0], nt->flags);
	put16(&out[2], nt->record_id);
	if (attempt) {
		put16(&out[4], nt->set_id);
	}
	for (uint8_t bit = 6; bit <= 13; bit++) {
		const uint8_t *w = (attempt ? G_ATTEMPT : G_SET)[bit - 6u];

		if (((nt->flags >> bit) & 1u) == 0u) {
			continue;
		}
		if (w[0] == 0u || n + group_len(attempt, bit) > cap) {
			return -EINVAL;
		}
		for (uint8_t i = 0; i < 4u && w[i] != 0u; i++) {
			radiant_act_put_le(&out[n], nt->g[bit - 6u][i], w[i]);
			n += w[i];
		}
	}
	return (int)n;
}

int radiant_act_strength_note_decode(bool attempt, const uint8_t *v,
				     size_t len, struct radiant_strength_note *nt)
{
	size_t n = attempt ? 6u : 4u;

	memset(nt, 0, sizeof(*nt));
	if (len < n) {
		return -EINVAL;
	}
	nt->flags = (uint16_t)(v[0] | v[1] << 8);
	nt->record_id = (uint16_t)(v[2] | v[3] << 8);
	if (attempt) {
		nt->set_id = (uint16_t)(v[4] | v[5] << 8);
	}
	for (uint8_t bit = 6; bit <= 13; bit++) {
		const uint8_t *w = (attempt ? G_ATTEMPT : G_SET)[bit - 6u];

		if (((nt->flags >> bit) & 1u) == 0u) {
			continue;
		}
		if (w[0] == 0u || n + group_len(attempt, bit) > len) {
			return -EINVAL;   /* a group this decoder does not know */
		}
		for (uint8_t i = 0; i < 4u && w[i] != 0u; i++) {
			nt->g[bit - 6u][i] = (uint32_t)radiant_act_get_le(&v[n], w[i]);
			n += w[i];
		}
	}
	return (int)n;
}

/* ── Velocity rules (3.6) ───────────────────────────────────────────────── */

uint8_t radiant_act_strength_velocity_loss(const struct radiant_act_core *c,
					   const struct radiant_strength_set *s)
{
	uint32_t ref;
	uint32_t loss;
	uint32_t v;

	if (!fb(c, 16)) {
		return RADIANT_STRENGTH_NS8;
	}
	if (s == NULL || s->eligible == 0u) {
		/* OWNER-PENDING page 1 byte 6: 0xFE with no set (0xFD w/o bit 16) */
		return RADIANT_STRENGTH_NA8;
	}
	ref = ((s->flags >> 5) & 1u) != 0u ? s->first_mcv : s->fastest_mcv;
	if (ref == 0u) {
		return RADIANT_STRENGTH_NA8;
	}
	loss = ref > s->last_mcv ? ref - s->last_mcv : 0u;
	v = (200u * loss + ref) / (2u * ref);
	return (uint8_t)(v > 100u ? 100u : v);
}

uint16_t radiant_act_strength_mean_mcv(const struct radiant_strength_set *s)
{
	if (s->eligible == 0u) {
		return NA16;
	}
	return (uint16_t)((2u * s->mcv_sum + s->eligible) / (2u * s->eligible));
}

/* The highest known total among the counted attempts (Strength._set_load). */
static uint16_t set_load(const struct radiant_act_core *c,
			 const struct radiant_strength_set *s)
{
	if (!fb(c, 24)) {
		return NS16;
	}
	return s->has_load ? s->load : UNK16;
}

/* Strength._set_extra_pages: 12 with bit 24 or 25 or an exercise, 13 with
 * bit 16. */
static uint8_t set_extra_pages(const struct radiant_act_core *c,
			       const struct radiant_strength_set *s,
			       uint8_t out[2])
{
	uint8_t n = 0;

	/* reading: "told the exercise" per set (the set has one) */
	if (fb(c, 24) || fb(c, 25) || s->has_exercise) {
		out[n++] = 12;
	}
	if (fb(c, 16)) {
		out[n++] = 13;
	}
	return n;
}

/* ── Pages (4.2) ────────────────────────────────────────────────────────── */

void radiant_act_strength_head_page(const struct radiant_strength_attempt *a,
				    bool stored, uint8_t out[8])
{
	uint32_t v[10] = {
		a->id, a->set_id, a->flags & 1u, (a->flags >> 1) & 1u,
		(a->flags >> 2) & 1u, (a->flags >> 3) & 1u, (a->flags >> 4) & 3u,
		stored ? 1u : 0u, (a->flags >> 7) & 1u, a->mcv,
	};

	(void)radiant_act_strength_page_encode(2, v, out);
}

void radiant_act_strength_detail_page(const struct radiant_strength_attempt *a,
				      uint8_t page, uint8_t out[8])
{
	uint8_t i;
	uint32_t v[4];

	for (i = 0; i < RADIANT_STRENGTH_D_COUNT && detail_page_no[i] != page; i++) {
	}
	if (i == RADIANT_STRENGTH_D_COUNT) {
		memset(out, 0xFF, 8);
		out[0] = page;
		return;
	}
	v[0] = a->id & 0xFFu;
	v[1] = a->d[i][0];
	v[2] = a->d[i][1];
	v[3] = a->d[i][2];
	(void)radiant_act_strength_page_encode(page, v, out);
}

void radiant_act_strength_set_page(const struct radiant_act_core *c,
				   const struct radiant_strength_set *s,
				   uint8_t page, uint8_t out[8])
{
	uint32_t v[5];
	uint32_t lo = s->id & 0xFFu;

	switch (page) {
	case 9:
		v[0] = s->id;
		v[1] = s->attempts != 0u ? s->first_attempt : 0u;
		v[2] = s->attempts;
		v[3] = s->reps;
		v[4] = s->end_reason;
		break;
	case 10:
		v[0] = lo;
		v[1] = sat24((c->now - s->start) / 100);
		v[2] = sat24(s->duration_ms);
		break;
	case 11:
		v[0] = lo;
		v[1] = s->rest_s;
		v[2] = s->flags;
		v[3] = radiant_act_strength_velocity_loss(c, s);
		v[4] = s->index;
		break;
	case 12:
		v[0] = lo;
		v[1] = s->has_exercise ? s->category : UNK16;
		v[2] = s->has_exercise ? s->subtype : UNK16;
		v[3] = set_load(c, s);
		break;
	case 13:
		v[0] = lo;
		v[1] = s->eligible != 0u ? s->fastest_mcv : NA16;
		v[2] = radiant_act_strength_mean_mcv(s);
		v[3] = s->eligible != 0u ? (s->fastest_id & 0xFFu) : 0xFFu;
		break;
	default:
		memset(out, 0xFF, 8);
		out[0] = page;
		return;
	}
	(void)radiant_act_strength_page_encode(page, v, out);
}

/* Strength.kind_page(1)'s fields, in page 1's order. */
static void page1_fields(struct radiant_act_core *c, uint32_t v[13])
{
	struct radiant_strength *s = ST(c);
	const struct radiant_strength_set *set = s->has_current ? &s->current
					       : (s->has_last_set ? &s->last_set : NULL);

	v[0] = c->seq & 0x0Fu;
	v[1] = s->phase & 0x0Fu;
	v[2] = s->has_last_attempt ? (s->last_attempt_id & 0xFFu) : 0xFFu;
	v[3] = set != NULL ? (set->id & 0xFFu) : 0xFFu;
	v[4] = set != NULL ? set->reps : 0u;
	v[5] = s->has_current ? 1u : 0u;
	v[6] = 0;                   /* load engaged: no resistance in v1 */
	v[7] = radiant_act_fault_bit(c) ? 1u : 0u;
	v[8] = s->calibrating ? 1u : 0u;
	v[9] = s->has_last_attempt && s->last_not_counted ? 1u : 0u;
	v[10] = s->has_last_attempt ? 1u : 0u;
	v[11] = s->next_set > 0u ? 1u : 0u;
	v[12] = radiant_act_strength_velocity_loss(c, set);
}

static void hook_page1(struct radiant_act_core *c, uint8_t out[8])
{
	uint32_t v[13];

	page1_fields(c, v);
	(void)radiant_act_strength_page_encode(1, v, out);
}

static bool hook_kind_page(struct radiant_act_core *c, uint8_t page, uint8_t out[8])
{
	(void)c;
	(void)page;
	(void)out;
	return false; /* the model answers page 1 only (Strength.kind_page) */
}

/* ── BLE values (6.2) ───────────────────────────────────────────────────── */

void radiant_act_strength_data(struct radiant_act_core *c,
			       uint8_t out[RADIANT_STRENGTH_DATA_LEN])
{
	struct radiant_strength *s = ST(c);
	const struct radiant_strength_set *set = s->has_current ? &s->current
					       : (s->has_last_set ? &s->last_set : NULL);
	uint32_t p[13];
	uint32_t v[7];

	page1_fields(c, p);
	v[0] = 0;
	v[1] = s->phase & 0x0Fu;
	v[2] = s->has_last_attempt ? s->last_attempt_id : UNK16;
	v[3] = set != NULL ? set->id : UNK16;
	v[4] = p[4];
	/* page 1 byte 5 bits 0-6 */
	v[5] = p[5] | p[6] << 1 | p[7] << 2 | p[8] << 3 | p[9] << 4 |
	       p[10] << 5 | p[11] << 6;
	v[6] = p[12];
	(void)radiant_act_strength_page_encode(0, v, out);
}

static void notify_data(struct radiant_act_core *c)
{
	struct radiant_strength *s = ST(c);
	uint8_t v[RADIANT_STRENGTH_DATA_LEN];

	if (!c->cfg.has_ble || s->notify == NULL) {
		return;
	}
	radiant_act_strength_data(c, v);
	s->notify(s->user, RADIANT_STRENGTH_CHR_DATA, v, sizeof(v));
}

/* One record's groups: flag bit and item values. */
struct group {
	uint8_t bit;
	uint32_t v[4];
};

static int pack_record(bool attempt, uint16_t record_id, uint16_t set_id,
		       const struct group *g, uint8_t ng, bool stored,
		       uint16_t mtu, radiant_strength_emit_fn emit, void *ctx)
{
	/* pack_strength_record: the first group and the Session group in
	 * notification 0, then whole groups greedily in flag-bit order */
	int room = (int)mtu - 3 - (attempt ? 6 : 4);
	uint8_t note_of[8];
	uint8_t notes = 1;
	int used = 0;

	for (uint8_t i = 0; i < ng; i++) {
		if (i == 0u || g[i].bit == 13u) {
			note_of[i] = 0;
			used += group_len(attempt, g[i].bit);
		}
	}
	for (uint8_t i = 1; i < ng; i++) {
		uint8_t len = group_len(attempt, g[i].bit);

		if (g[i].bit == 13u) {
			continue;
		}
		if (used + len > room) {
			notes++;
			used = 0;
		}
		note_of[i] = (uint8_t)(notes - 1u);
		used += len;
	}
	if (emit == NULL) {
		return notes;
	}
	for (uint8_t k = 0; k < notes; k++) {
		struct radiant_strength_note nt;
		uint8_t v[RADIANT_STRENGTH_NOTE_CAP];
		int n;

		memset(&nt, 0, sizeof(nt));
		nt.flags = (uint16_t)((k + 1u < notes ? 1u : 0u) |
				      (stored ? 2u : 0u) | ((k & 0x0Fu) << 2));
		nt.record_id = record_id;
		nt.set_id = set_id;
		for (uint8_t i = 0; i < ng; i++) {
			if (note_of[i] == k) {
				nt.flags |= (uint16_t)(1u << g[i].bit);
				memcpy(nt.g[g[i].bit - 6u], g[i].v, sizeof(g[i].v));
			}
		}
		n = radiant_act_strength_note_encode(attempt, &nt, v, sizeof(v));
		if (n > 0) {
			emit(ctx, attempt ? RADIANT_STRENGTH_CHR_ATTEMPT
					  : RADIANT_STRENGTH_CHR_SET, v, (size_t)n);
		}
	}
	return notes;
}

static bool earlier(const struct radiant_act_core *c, uint32_t session_id)
{
	return session_id != c->session_id;
}

int radiant_act_strength_attempt_record(const struct radiant_act_core *c,
					const struct radiant_strength_attempt *a,
					bool stored, uint16_t mtu,
					radiant_strength_emit_fn emit, void *ctx)
{
	const struct radiant_strength *s = ST(c);
	struct group g[8];
	uint8_t ng = 0;

	memset(g, 0, sizeof(g));
	g[ng].bit = 6;
	/* 6.2: the head group is page 2 byte 5, the stored bit with it */
	g[ng].v[0] = (uint8_t)(a->flags | (stored ? RADIANT_STRENGTH_AF_STORED : 0u));
	g[ng].v[1] = a->mcv;
	ng++;
	/* the detail groups the feature bits allow, in flag-bit order */
	for (uint8_t bit = 7; bit <= 12; bit++) {
		for (uint8_t i = 0; i < s->ndetail; i++) {
			uint8_t d;

			for (d = 0; d < RADIANT_STRENGTH_D_COUNT &&
				    detail_page_no[d] != s->detail_pages[i]; d++) {
			}
			if (d < RADIANT_STRENGTH_D_COUNT && detail_group_bit[d] == bit) {
				g[ng].bit = bit;
				g[ng].v[0] = a->d[d][0];
				g[ng].v[1] = a->d[d][1];
				g[ng].v[2] = a->d[d][2];
				ng++;
			}
		}
	}
	if (earlier(c, a->session_id)) {
		g[ng].bit = 13;
		g[ng].v[0] = a->session_id;
		ng++;
	}
	return pack_record(true, a->id, a->set_id, g, ng, stored, mtu, emit, ctx);
}

int radiant_act_strength_set_record(const struct radiant_act_core *c,
				    const struct radiant_strength_set *s,
				    bool stored, uint16_t mtu,
				    radiant_strength_emit_fn emit, void *ctx)
{
	struct group g[6];
	uint8_t ng = 0;
	uint8_t extra[2];
	uint8_t nx = set_extra_pages(c, s, extra);

	memset(g, 0, sizeof(g));
	g[ng].bit = 6;
	g[ng].v[0] = s->attempts != 0u ? s->first_attempt : 0u;
	g[ng].v[1] = s->attempts;
	g[ng].v[2] = s->reps;
	g[ng].v[3] = s->end_reason;
	ng++;
	g[ng].bit = 7;
	g[ng].v[0] = sat24((c->now - s->start) / 100);
	g[ng].v[1] = sat24(s->duration_ms);
	ng++;
	g[ng].bit = 8;
	g[ng].v[0] = s->rest_s;
	g[ng].v[1] = s->flags;
	g[ng].v[2] = radiant_act_strength_velocity_loss(c, s);
	g[ng].v[3] = s->index;
	ng++;
	for (uint8_t i = 0; i < nx; i++) {
		if (extra[i] == 12u) {
			g[ng].bit = 9;
			g[ng].v[0] = s->has_exercise ? s->category : UNK16;
			g[ng].v[1] = s->has_exercise ? s->subtype : UNK16;
			g[ng].v[2] = set_load(c, s);
		} else {
			g[ng].bit = 10;
			g[ng].v[0] = s->eligible != 0u ? s->fastest_mcv : NA16;
			g[ng].v[1] = radiant_act_strength_mean_mcv(s);
			g[ng].v[2] = s->eligible != 0u ? s->fastest_id : UNK16;
		}
		ng++;
	}
	if (earlier(c, s->session_id)) {
		g[ng].bit = 13;
		g[ng].v[0] = s->session_id;
		ng++;
	}
	return pack_record(false, s->id, 0, g, ng, stored, mtu, emit, ctx);
}

static void emit_notify(void *ctx, uint8_t which, const uint8_t *v, size_t len)
{
	struct radiant_strength *s = ctx;

	s->notify(s->user, which, v, len);
}

/* Strength._notify_record, live: to every subscriber at MTU 23. */
static void notify_attempt(struct radiant_act_core *c,
			   const struct radiant_strength_attempt *a)
{
	struct radiant_strength *s = ST(c);

	if (c->cfg.has_ble && s->notify != NULL) {
		(void)radiant_act_strength_attempt_record(c, a, false, 23, emit_notify, s);
	}
}

static void notify_set(struct radiant_act_core *c, const struct radiant_strength_set *set)
{
	struct radiant_strength *s = ST(c);

	if (c->cfg.has_ble && s->notify != NULL) {
		(void)radiant_act_strength_set_record(c, set, false, 23, emit_notify, s);
	}
}

int radiant_act_strength_live_encode(uint8_t flags, uint16_t sequence,
				     uint8_t set_lo, uint8_t attempt_lo,
				     uint16_t interval_01ms,
				     const int16_t *samples, size_t nsamples,
				     uint8_t n, uint8_t *out, size_t cap)
{
	uint8_t sides = (flags & 1u) != 0u ? 2u : 1u;
	uint8_t per = (uint8_t)(((flags >> 1) & 1u) + ((flags >> 2) & 1u) +
				((flags >> 3) & 1u));
	size_t len = 8u + (size_t)n * sides * per * 2u;

	if (n == 0u || len > cap || nsamples < (size_t)n * sides * per) {
		return -1;
	}
	out[0] = flags;
	put16(&out[1], sequence);
	out[3] = set_lo;
	out[4] = attempt_lo;
	out[5] = n;
	put16(&out[6], interval_01ms);
	for (size_t i = 0; i < (size_t)n * sides * per; i++) {
		put16(&out[8u + 2u * i], (uint16_t)samples[i]);
	}
	return (int)len;
}

/* ── The store (4.6) ────────────────────────────────────────────────────── */

static bool att_in_set(const struct radiant_strength_attempt *a,
		       const struct radiant_strength_set *s)
{
	return a->session_id == s->session_id && s->attempts != 0u &&
	       a->id >= s->first_attempt &&
	       (uint32_t)a->id < (uint32_t)s->first_attempt + s->attempts;
}

/* Stored attempt `i` goes; a history transfer keeps its place. */
static void drop_attempt(struct radiant_strength *s, uint16_t i)
{
	if (s->hist.ftype == RADIANT_STRENGTH_FILTER_ATTEMPT) {
		if (i < s->hist.end) {
			s->hist.end--;
			if (i < s->hist.next) {
				s->hist.next--;
			} else {
				s->hist.missed = true;
			}
		}
	} else if (s->hist.ftype == RADIANT_STRENGTH_FILTER_SET) {
		if (i < s->hist.att) {
			s->hist.att--;
		} else {
			for (uint16_t k = s->hist.next; k < s->hist.end; k++) {
				if (att_in_set(&s->att[i], &s->sets[k])) {
					s->hist.missed = true;
				}
			}
		}
	}
	memmove(&s->att[i], &s->att[i + 1u],
		(s->natt - 1u - i) * sizeof(s->att[0]));
	s->natt--;
}

/* The oldest stored set goes, with its attempts. */
static void drop_oldest_set(struct radiant_strength *s)
{
	struct radiant_strength_set old = s->sets[0];
	uint16_t i = 0;

	while (i < s->natt) {
		if (att_in_set(&s->att[i], &old)) {
			drop_attempt(s, i);
		} else {
			i++;
		}
	}
	if (s->hist.ftype == RADIANT_STRENGTH_FILTER_SET && s->hist.end > 0u) {
		s->hist.end--;
		if (s->hist.next > 0u) {
			s->hist.next--;
		} else {
			s->hist.missed = true;
		}
	}
	memmove(&s->sets[0], &s->sets[1], (s->nsets - 1u) * sizeof(s->sets[0]));
	s->nsets--;
}

/* Strength._trim_store: the oldest set goes with its attempts, then the
 * oldest attempts beyond the cap. */
static void trim_store(struct radiant_strength *s)
{
	uint16_t cap_sets = s->cfg.stored_sets < RADIANT_STRENGTH_STORED_SETS
				    ? s->cfg.stored_sets : RADIANT_STRENGTH_STORED_SETS;
	uint16_t cap_att = s->cfg.stored_attempts < RADIANT_STRENGTH_STORED_ATTEMPTS
				   ? s->cfg.stored_attempts
				   : RADIANT_STRENGTH_STORED_ATTEMPTS;

	while (s->nsets > cap_sets) {
		drop_oldest_set(s);
	}
	while (s->natt > cap_att) {
		drop_attempt(s, 0);
	}
}

static void store_attempt(struct radiant_strength *s,
			  const struct radiant_strength_attempt *a)
{
	if (s->natt == RADIANT_STRENGTH_STORED_ATTEMPTS) {
		drop_attempt(s, 0);
	}
	s->att[s->natt++] = *a;
	trim_store(s);
}

static void store_set(struct radiant_strength *s, const struct radiant_strength_set *set)
{
	if (s->nsets == RADIANT_STRENGTH_STORED_SETS) {
		/* past the compile-time room: the model's cap rule first */
		drop_oldest_set(s);
	}
	s->sets[s->nsets++] = *set;
	trim_store(s);
}

/* ── The schedule's queues ──────────────────────────────────────────────── */

static void queue_attempt(struct radiant_act_core *c,
			  const struct radiant_strength_attempt *a)
{
	struct radiant_strength *s = ST(c);

	if (s->nheads == RADIANT_STRENGTH_HEADS_Q) {
		memmove(&s->heads[0], &s->heads[1], (s->nheads - 1u) * sizeof(s->heads[0]));
		s->nheads--;
		s->dropped++;
	}
	radiant_act_strength_head_page(a, false, s->heads[s->nheads].page);
	s->heads[s->nheads].id = a->id;
	s->heads[s->nheads].copies = 2;
	s->nheads++;
	for (uint8_t i = 0; i < s->ndet; i++) {
		s->det[i].newer++;
	}
	if (s->ndet == RADIANT_STRENGTH_DETAILS_Q) {
		/* full: the oldest goes first (it has the most newer heads) */
		memmove(&s->det[0], &s->det[1], (s->ndet - 1u) * sizeof(s->det[0]));
		s->ndet--;
	}
	s->det[s->ndet].a = *a;
	s->det[s->ndet].next = 0;
	s->det[s->ndet].born = s->n;
	s->det[s->ndet].newer = 0;
	s->ndet++;
}

static void queue_set(struct radiant_act_core *c, const struct radiant_strength_set *set)
{
	struct radiant_strength *s = ST(c);
	uint8_t extra[2];
	uint8_t nx;

	if (s->nsetq == RADIANT_STRENGTH_SETS_Q) {
		memmove(&s->setq[0], &s->setq[1], (s->nsetq - 1u) * sizeof(s->setq[0]));
		s->nsetq--;
		s->dropped++;
	}
	s->setq[s->nsetq].s = *set;
	s->setq[s->nsetq].pages[0] = 9;
	s->setq[s->nsetq].pages[1] = 10;
	s->setq[s->nsetq].pages[2] = 11;
	s->setq[s->nsetq].npages = 3;
	s->setq[s->nsetq].next = 0;
	s->nsetq++;
	if (s->nsetx == RADIANT_STRENGTH_SETS_Q) {
		memmove(&s->setx[0], &s->setx[1], (s->nsetx - 1u) * sizeof(s->setx[0]));
		s->nsetx--;
		s->dropped++;
	}
	nx = set_extra_pages(c, set, extra);
	s->setx[s->nsetx].s = *set;
	memcpy(s->setx[s->nsetx].pages, extra, nx);
	s->setx[s->nsetx].pages[nx] = 9;
	s->setx[s->nsetx].pages[nx + 1u] = 10;
	s->setx[s->nsetx].pages[nx + 2u] = 11;
	s->setx[s->nsetx].npages = (uint8_t)(nx + 3u);
	s->setx[s->nsetx].next = 0;
	s->nsetx++;
}

/* ── Sets and attempts (3.5, 3.7, 3.8) ──────────────────────────────────── */

static void session_reset(struct radiant_strength *s)
{
	/* Strength._on_new_session: the IDs, page 1 and the schedule; the
	 * store is kept (every session) */
	s->next_attempt = 0;
	s->next_set = 0;
	s->set_count = 0;
	s->has_current = false;
	s->has_last_set = false;
	s->has_last_end = false;
	s->has_last_attempt = false;
	s->last_not_counted = false;
	s->phase = 0;
	s->has_exercise = false;
	s->has_load_told = false;
	s->next_flags = 0;
	s->calibrating = false;
	s->in_attempt = false;
	s->since1 = 0;
	s->discovery_due = false;
	s->nheads = 0;
	s->ndet = 0;
	s->nsetq = 0;
	s->nsetx = 0;
	s->live_pending = false;
	s->n = 0;
	/* 3.5: a receiver drops every unfinished join at a new session */
	memset(s->lb, 0, sizeof(s->lb));
	s->reply_att = -1;
	s->reply_set = -1;
}

static uint16_t start_set(struct radiant_act_core *c, uint8_t target)
{
	struct radiant_strength *s = ST(c);
	struct radiant_strength_set *cur = &s->current;
	uint16_t id;

	if (s->next_set > 0xFFFFu) {
		radiant_act_new_session(c, 2);
	}
	id = (uint16_t)s->next_set++;
	memset(cur, 0, sizeof(*cur));
	cur->id = id;
	cur->session_id = c->session_id;
	cur->start = c->now;
	cur->last_t = c->now;
	cur->target = target;
	cur->flags = (uint8_t)(s->next_flags | (s->cfg.vl_first ? 0x20u : 0u));
	cur->has_exercise = s->has_exercise;
	cur->category = s->ex_category;
	cur->subtype = s->ex_subtype;
	cur->index = (uint8_t)(s->set_count > 0xFCu ? 0xFCu : s->set_count);
	cur->rest_s = s->has_last_end ? sat16((c->now - s->last_end) / 1000, 0xFFFC) : UNK16;
	cur->end_reason = RADIANT_STRENGTH_END_UNKNOWN;
	s->has_current = true;
	if (s->set_count < 0xFFFFu) {
		s->set_count++;
	}
	s->next_flags = 0;
	s->phase = 1;
	radiant_act_state_page_changed(c);
	notify_data(c);
	return id;
}

/* 3.8: a set's recorded start is the first movement of its first attempt,
 * whoever opened it, and its rest (page 11) runs up to that movement. */
static void first_movement(struct radiant_act_core *c, radiant_act_ms_t t)
{
	struct radiant_strength *s = ST(c);
	struct radiant_strength_set *cur = &s->current;

	if (!s->has_current || cur->attempts != 0u) {
		return;
	}
	cur->start = t;
	cur->rest_s = s->has_last_end ? sat16((t - s->last_end) / 1000, 0xFFFC) : UNK16;
}

/* The attempt's wire form from what the hardware measured. */
static void build_attempt(struct radiant_act_core *c,
			  const struct radiant_strength_attempt_in *in,
			  uint16_t id, struct radiant_strength_attempt *a)
{
	struct radiant_strength *s = ST(c);
	bool told = s->has_load_told && id >= s->told_first;
	bool not_counted = in->failed || !in->counted;

	memset(a, 0, sizeof(*a));
	a->id = id;
	a->set_id = s->current.id;
	a->session_id = c->session_id;
	a->flags = (uint8_t)((in->partial ? RADIANT_STRENGTH_AF_PARTIAL : 0u) |
			     (in->assisted ? RADIANT_STRENGTH_AF_ASSISTED : 0u) |
			     (in->failed ? RADIANT_STRENGTH_AF_FAILED : 0u) |
			     (not_counted ? RADIANT_STRENGTH_AF_NOT_COUNTED : 0u) |
			     /* OWNER-PENDING one-sided side: 3 (unknown) */
			     ((in->side & 3u) << RADIANT_STRENGTH_AF_SIDE_SHIFT) |
			     (in->hold ? RADIANT_STRENGTH_AF_HOLD : 0u));
	if (in->hold) {
		/* OWNER-PENDING hold MCV: 0xFFFE even without feature bit 16 */
		a->mcv = NA16;
	} else if (!fb(c, 16)) {
		a->mcv = NS16;
	} else {
		a->mcv = in->mcv;
	}
	for (uint8_t d = 0; d < RADIANT_STRENGTH_D_COUNT; d++) {
		if (d == RADIANT_STRENGTH_D_LOAD) {
			continue;
		}
		for (uint8_t f = 0; f < 3; f++) {
			uint8_t bit = detail_field_bit[d][f];
			bool narrow = d == RADIANT_STRENGTH_D_EXTRA && f == 2u;

			if (bit != 0u && !fb(c, bit)) {
				a->d[d][f] = narrow ? RADIANT_STRENGTH_NS8 : NS16;
			} else {
				a->d[d][f] = in->d[d][f];
			}
		}
	}
	/* 4.2: a hold's ROM is 0 */
	if (in->hold && fb(c, 17)) {
		a->d[RADIANT_STRENGTH_D_MOTION][1] = 0;
	}
	/* 3.7: the total always; the left side's on a two-sided device */
	if (told) {
		a->d[RADIANT_STRENGTH_D_LOAD][0] = s->told_total;
		a->d[RADIANT_STRENGTH_D_LOAD][1] = s->cfg.two_sided ? s->told_left : NS16;
		a->d[RADIANT_STRENGTH_D_LOAD][2] = s->told_total;
	} else {
		uint16_t total = in->d[RADIANT_STRENGTH_D_LOAD][0];
		uint16_t ecc = in->d[RADIANT_STRENGTH_D_LOAD][2];

		a->d[RADIANT_STRENGTH_D_LOAD][0] = total;
		a->d[RADIANT_STRENGTH_D_LOAD][1] =
			s->cfg.two_sided ? in->d[RADIANT_STRENGTH_D_LOAD][1] : NS16;
		/* 3.7: an eccentric load not known is unknown, never inferred */
		a->d[RADIANT_STRENGTH_D_LOAD][2] = ecc;
	}
}

/* The set's running numbers (3.6, 3.7) after one attempt. */
static void count_attempt(struct radiant_strength_set *cur,
			  const struct radiant_strength_attempt *a)
{
	bool counted = (a->flags & RADIANT_STRENGTH_AF_NOT_COUNTED) == 0u;
	uint16_t load = a->d[RADIANT_STRENGTH_D_LOAD][0];

	if (cur->attempts == 0u) {
		cur->first_attempt = a->id;
	}
	cur->attempts++;
	if (!counted) {
		return;
	}
	cur->reps++;
	if (a->mcv < NS16) {
		if (cur->eligible == 0u) {
			cur->first_mcv = a->mcv;
			cur->fastest_mcv = a->mcv;
			cur->fastest_id = a->id;
		} else if (a->mcv > cur->fastest_mcv) {
			cur->fastest_mcv = a->mcv;  /* the earliest on a tie */
			cur->fastest_id = a->id;
		}
		cur->last_mcv = a->mcv;
		cur->mcv_sum += a->mcv;
		cur->eligible++;
	}
	if (!cur->load_seen) {
		cur->load_seen = true;
		cur->first_load = load;
	} else if (load != cur->first_load) {
		cur->load_varied = true;
	}
	if (load <= 0xFFFCu && (!cur->has_load || load > cur->load)) {
		cur->has_load = true;
		cur->load = load;
	}
}

/* An attempt into the current set: store, schedule, BLE. */
static void finalize(struct radiant_act_core *c, const struct radiant_strength_attempt *a)
{
	struct radiant_strength *s = ST(c);

	count_attempt(&s->current, a);
	s->current.last_t = c->now;
	s->has_last_attempt = true;
	s->last_attempt_id = a->id;
	s->last_not_counted = (a->flags & RADIANT_STRENGTH_AF_NOT_COUNTED) != 0u;
	store_attempt(s, a);
	queue_attempt(c, a);
}

/* Strength._finalize_partial: the attempt in progress at End Set. */
static void finalize_partial(struct radiant_act_core *c)
{
	struct radiant_strength *s = ST(c);
	struct radiant_strength_attempt_in in;
	struct radiant_strength_attempt a;
	uint16_t id = (uint16_t)s->next_attempt++;

	radiant_act_strength_attempt_init(&in);
	in.counted = false;
	in.partial = true;
	in.side = 3;
	in.mcv = NA16;
	build_attempt(c, &in, id, &a);
	finalize(c, &a);
	notify_attempt(c, &a);
}

static int32_t end_set(struct radiant_act_core *c, uint8_t reason)
{
	struct radiant_strength *s = ST(c);
	struct radiant_strength_set *cur = &s->current;
	uint8_t ev[4];
	bool roll = false;
	uint16_t id;

	if (!s->has_current) {
		return -1;
	}
	if (s->in_attempt && (reason == RADIANT_STRENGTH_END_COMMAND ||
			      reason == RADIANT_STRENGTH_END_LOCAL)) {
		/* 3.8: finalized partial, not counted, in the set being closed */
		if (s->next_attempt > 0xFFFFu) {
			/* OWNER-PENDING ID exhaustion at End Set: no attempt ID
			 * is left for the partial, so it is dropped, the set
			 * closes for a new session and the session rolls */
			reason = RADIANT_STRENGTH_END_SESSION;
			roll = true;
		} else {
			first_movement(c, s->attempt_start);
			finalize_partial(c);
		}
	}
	/* an attempt begun and never ended belongs to no later set */
	s->in_attempt = false;
	cur->end_reason = reason;
	/* 3.8: the set ends when its last attempt ends (an empty set at its
	 * start): the rest timeout only confirms it, the wait is rest */
	cur->duration_ms = cur->last_t - cur->start;
	if (cur->load_varied) {
		cur->flags |= 0x40u;    /* 3.4 bit 6: the load varied */
	}
	store_set(s, cur);
	s->has_current = false;
	s->last_set = *cur;
	s->has_last_set = true;
	s->last_end = cur->last_t;
	s->has_last_end = true;
	s->phase = 0;
	queue_set(c, &s->last_set);
	put16(ev, s->last_set.id);
	ev[2] = reason;
	ev[3] = s->last_set.reps;
	(void)radiant_act_log_event(c, RADIANT_STRENGTH_EV_SET_CLOSED, ev, 4);
	radiant_act_state_page_changed(c);
	notify_data(c);
	notify_set(c, &s->last_set);
	id = s->last_set.id;
	if (roll) {
		radiant_act_new_session(c, 2);
	}
	return id;
}

void radiant_act_strength_attempt_init(struct radiant_strength_attempt_in *in)
{
	memset(in, 0, sizeof(*in));
	in->mcv = NA16;
	in->counted = true;
	in->side = 3;
	for (uint8_t d = 0; d < RADIANT_STRENGTH_D_COUNT; d++) {
		for (uint8_t f = 0; f < 3; f++) {
			in->d[d][f] = NA16;
		}
	}
	in->d[RADIANT_STRENGTH_D_EXTRA][2] = RADIANT_STRENGTH_NA8;
	in->d[RADIANT_STRENGTH_D_LOAD][0] = UNK16;
	in->d[RADIANT_STRENGTH_D_LOAD][1] = UNK16;
	in->d[RADIANT_STRENGTH_D_LOAD][2] = UNK16;
}

int32_t radiant_act_strength_attempt(struct radiant_act_core *c,
				     radiant_act_ms_t now,
				     const struct radiant_strength_attempt_in *in)
{
	struct radiant_strength *s = ST(c);
	struct radiant_strength_attempt a;
	struct radiant_strength_set *cur = &s->current;
	uint16_t id;
	int64_t stop = 0;
	uint8_t vl;
	radiant_act_ms_t first = s->in_attempt ? s->attempt_start : now;

	c->now = now;
	/* the roll first, so no empty set is opened only to be closed */
	if (s->next_attempt > 0xFFFFu) {
		(void)end_set(c, RADIANT_STRENGTH_END_SESSION);
		radiant_act_new_session(c, 2);
	}
	if (!s->has_current) {
		(void)start_set(c, 0);
	}
	s->in_attempt = false;
	first_movement(c, first);
	id = (uint16_t)s->next_attempt++;
	build_attempt(c, in, id, &a);
	finalize(c, &a);
	radiant_act_state_page_changed(c);
	notify_data(c);
	notify_attempt(c, &a);
	(void)radiant_act_param(c, RADIANT_STRENGTH_P_VL_STOP, &stop);
	vl = radiant_act_strength_velocity_loss(c, cur);
	if (cur->target != 0u && cur->reps >= cur->target) {
		(void)end_set(c, RADIANT_STRENGTH_END_TARGET);
	} else if (stop != 0 && vl <= 100u && vl >= stop) {
		(void)end_set(c, RADIANT_STRENGTH_END_VL_STOP);
	} else if (cur->attempts >= RADIANT_STRENGTH_ATTEMPT_CAP) {
		(void)end_set(c, RADIANT_STRENGTH_END_CAP);
	}
	return id;
}

void radiant_act_strength_begin_attempt(struct radiant_act_core *c,
					radiant_act_ms_t now)
{
	c->now = now;
	ST(c)->in_attempt = true;
	ST(c)->attempt_start = now;
}

uint16_t radiant_act_strength_start_set(struct radiant_act_core *c,
					radiant_act_ms_t now, uint8_t target)
{
	if (ST(c)->has_current) {
		return ST(c)->current.id;  /* 3.8: one set at a time */
	}
	c->now = now;
	return start_set(c, target);
}

int32_t radiant_act_strength_end_set(struct radiant_act_core *c,
				     radiant_act_ms_t now, uint8_t reason)
{
	c->now = now;
	return end_set(c, reason);
}

void radiant_act_strength_set_phase(struct radiant_act_core *c, uint8_t phase)
{
	struct radiant_strength *s = ST(c);

	if (phase != s->phase) {
		s->phase = (uint8_t)(phase & 0x0Fu);
		radiant_act_state_page_changed(c);
		notify_data(c);
	}
}

void radiant_act_strength_live(struct radiant_act_core *c, radiant_act_ms_t now,
			       uint8_t quantity, uint16_t value)
{
	struct radiant_strength *s = ST(c);

	memset(&s->live, 0, sizeof(s->live));
	s->live.quantity = quantity;
	s->live.value = value;
	s->live_t = now;
	s->live_pending = true;
}

/* ── Commands (4.7) ─────────────────────────────────────────────────────── */

#define PRESENT(p, i) ((((p)->f.present) >> (i)) & 1u)

static int32_t arg(const struct radiant_act_proc *p, uint8_t i, int32_t dflt)
{
	return PRESENT(p, i) ? p->f.p[i] : dflt;
}

/* Strength.validate_kind. */
static bool hook_validate(struct radiant_act_core *c, struct radiant_act_proc *p,
			  uint8_t *state, uint8_t *reason)
{
	struct radiant_strength *s = ST(c);
	bool bad = false;

	switch (p->opcode) {
	case RADIANT_STRENGTH_OP_START_SET:
		bad = arg(p, 0, 0) > 252;
		break;
	case RADIANT_STRENGTH_OP_SET_EXERCISE:
		for (uint8_t i = 0; i < 2; i++) {
			int32_t v = arg(p, i, 0);

			bad = bad || v == 0xFFFD || v == 0xFFFE;
		}
		break;
	case RADIANT_STRENGTH_OP_RECORD_LOAD: {
		int32_t total = arg(p, 0, 0);
		int32_t left = arg(p, 1, 0);
		int32_t first = arg(p, 2, 0);

		if (total == 0xFFFD || total == 0xFFFE) {
			bad = true;  /* 4.7: 0-0xFFFC, or 0xFFFF to forget */
		} else if (first < (int32_t)s->next_attempt) {
			bad = true;
		} else if (left != 0xFFFD && left != 0xFFFF &&
			   (total == 0xFFFF || left > total)) {
			bad = true;
		} else if (!s->cfg.two_sided && left != 0xFFFD) {
			bad = true;
		}
		break;
	}
	case RADIANT_STRENGTH_OP_SET_TYPE:
		bad = (arg(p, 0, 0) & 0xE0) != 0;
		break;
	default:
		break;
	}
	if (bad) {
		*state = RADIANT_ACT_REJECTED;
		*reason = RADIANT_ACT_R_INVALID_PARAMETER;
	}
	return bad;
}

static void done_with(struct radiant_act_core *c, struct radiant_act_proc *p,
		      uint16_t response)
{
	p->response[0] = (uint8_t)response;
	p->response[1] = (uint8_t)(response >> 8);
	p->response_len = 2;
	radiant_act_done(c, p, RADIANT_ACT_BASIS_MEASURED);
}

static bool hook_handle(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	struct radiant_strength *s = ST(c);

	switch (p->opcode) {
	case RADIANT_STRENGTH_OP_START_SET:   /* kop_10 */
		if (s->has_current) {
			radiant_act_set(c, p, RADIANT_ACT_BLOCKED,
					RADIANT_STRENGTH_R_SET_IN_PROGRESS, -1, -1);
			return true;
		}
		done_with(c, p, start_set(c, (uint8_t)arg(p, 0, 0)));
		return true;
	case RADIANT_STRENGTH_OP_END_SET:     /* kop_11 */
		if (!s->has_current) {
			radiant_act_done(c, p, RADIANT_ACT_BASIS_ALREADY);
			return true;
		}
		(void)end_set(c, RADIANT_STRENGTH_END_COMMAND);
		radiant_act_done(c, p, RADIANT_ACT_BASIS_MEASURED);
		return true;
	case RADIANT_STRENGTH_OP_SET_EXERCISE: { /* kop_12 */
		uint16_t cat = (uint16_t)arg(p, 0, 0xFFFF);
		uint16_t sub = (uint16_t)arg(p, 1, 0xFFFF);
		bool has = !(cat == 0xFFFFu && sub == 0xFFFFu);
		bool changed = has != s->has_exercise ||
			       (has && (cat != s->ex_category || sub != s->ex_subtype));

		if (changed) {
			s->set_count = 0;   /* page 11: the index starts again */
		}
		if (s->has_current && s->current.attempts == 0u) {
			s->current.has_exercise = has;
			s->current.category = has ? cat : 0u;
			s->current.subtype = has ? sub : 0u;
			if (changed) {
				s->current.index = 0;
				s->set_count = 1;
			}
		}
		s->has_exercise = has;
		s->ex_category = has ? cat : 0u;
		s->ex_subtype = has ? sub : 0u;
		radiant_act_done(c, p, RADIANT_ACT_BASIS_MEASURED);
		return true;
	}
	case RADIANT_STRENGTH_OP_RECORD_LOAD: { /* kop_13 */
		uint16_t total = (uint16_t)arg(p, 0, 0xFFFF);

		s->has_load_told = total != 0xFFFFu;
		s->told_total = total;
		s->told_left = (uint16_t)arg(p, 1, 0xFFFF);
		s->told_first = (uint16_t)arg(p, 2, 0);
		done_with(c, p, (uint16_t)arg(p, 2, 0));
		return true;
	}
	case RADIANT_STRENGTH_OP_SET_TYPE: {  /* kop_14 */
		uint8_t flags = (uint8_t)arg(p, 0, 0);

		if (s->has_current) {
			/* bit 5 is the device's V_ref rule, not the command's */
			s->current.flags = (uint8_t)((s->current.flags & 0x20u) | flags);
		} else {
			s->next_flags = flags;
		}
		radiant_act_done(c, p, RADIANT_ACT_BASIS_MEASURED);
		return true;
	}
	case RADIANT_STRENGTH_OP_TARE:        /* kop_15 */
		if (s->has_current) {
			radiant_act_set(c, p, RADIANT_ACT_BLOCKED,
					RADIANT_STRENGTH_R_SET_IN_PROGRESS, -1, -1);
			return true;
		}
		(void)radiant_act_log_event(c, RADIANT_STRENGTH_EV_TARE_DONE, NULL, 0);
		if (s->on_tare != NULL) {
			s->on_tare(c, s->user);
		}
		radiant_act_done(c, p, RADIANT_ACT_BASIS_MEASURED);
		return true;
	default:
		return false;
	}
}

/* ── History (4.6): a paired controller only ────────────────────────────── */

/* Strength._select over the attempts (filter 0x10) or the sets (0x11):
 * calls `fn` for each selected record's index, returns the count, or -1
 * for an operator it does not take. */
static int select_records(const struct radiant_act_core *c, uint8_t ftype,
			  uint8_t op, uint16_t operand, bool has_operand_2,
			  uint16_t operand_2, bool every_session,
			  void (*fn)(void *ctx, uint16_t i), void *ctx)
{
	const struct radiant_strength *s = ST(c);
	bool att = ftype == RADIANT_STRENGTH_FILTER_ATTEMPT;
	uint16_t n = att ? s->natt : s->nsets;
	int first = -1;
	int last = -1;
	int count = 0;

	if (op == RADIANT_ACT_RACP_OP_ALL && every_session) {
		for (uint16_t i = 0; i < n; i++) {
			if (fn != NULL) {
				fn(ctx, i);
			}
		}
		return n;
	}
	if (op != RADIANT_ACT_RACP_OP_ALL && op != RADIANT_ACT_RACP_OP_FIRST &&
	    op != RADIANT_ACT_RACP_OP_LAST && op != RADIANT_ACT_RACP_OP_GE &&
	    op != RADIANT_ACT_RACP_OP_LE && !(op == 4u && has_operand_2)) {
		return -1;
	}
	for (uint16_t i = 0; i < n; i++) {
		uint32_t sid = att ? s->att[i].session_id : s->sets[i].session_id;

		if (sid != c->session_id) {
			continue;
		}
		if (first < 0) {
			first = i;
		}
		last = i;
	}
	for (uint16_t i = 0; i < n; i++) {
		uint32_t sid = att ? s->att[i].session_id : s->sets[i].session_id;
		uint16_t key = att ? s->att[i].id : s->sets[i].id;
		bool take;

		if (sid != c->session_id) {
			continue;
		}
		switch (op) {
		case RADIANT_ACT_RACP_OP_ALL:
			take = true;
			break;
		case RADIANT_ACT_RACP_OP_FIRST:
			take = (int)i == first;
			break;
		case RADIANT_ACT_RACP_OP_LAST:
			take = (int)i == last;
			break;
		case RADIANT_ACT_RACP_OP_GE:
			take = key >= operand;
			break;
		case RADIANT_ACT_RACP_OP_LE:
			take = key <= operand;
			break;
		default: /* within range */
			take = key >= operand && key <= operand_2;
			break;
		}
		if (take) {
			count++;
			if (fn != NULL) {
				fn(ctx, i);
			}
		}
	}
	return count;
}

/* The pages of a history reply on RadiANT, through `page`. */
struct reply {
	struct radiant_act_core *c;
	uint8_t ftype;
	void (*page)(struct reply *r, const uint8_t pg[8]);
	struct radiant_act_proc *p;
	uint32_t n;
	bool stored_attempts;      /* count (sets): their stored attempts */
};

static void reply_attempt(struct reply *r, const struct radiant_strength_attempt *a)
{
	const struct radiant_strength *s = ST(r->c);
	uint8_t pg[8];

	radiant_act_strength_head_page(a, true, pg);
	r->page(r, pg);
	for (uint8_t i = 0; i < s->ndetail; i++) {
		radiant_act_strength_detail_page(a, s->detail_pages[i], pg);
		r->page(r, pg);
	}
}

static void reply_one(void *ctx, uint16_t i)
{
	struct reply *r = ctx;
	const struct radiant_strength *s = ST(r->c);
	uint8_t pg[8];
	uint8_t extra[2];
	uint8_t nx;

	if (r->ftype == RADIANT_STRENGTH_FILTER_ATTEMPT) {
		reply_attempt(r, &s->att[i]);
		return;
	}
	for (uint16_t k = 0; k < s->natt; k++) {
		if (att_in_set(&s->att[k], &s->sets[i])) {
			reply_attempt(r, &s->att[k]);
		}
	}
	for (uint8_t pgno = 9; pgno <= 11; pgno++) {
		radiant_act_strength_set_page(r->c, &s->sets[i], pgno, pg);
		r->page(r, pg);
	}
	nx = set_extra_pages(r->c, &s->sets[i], extra);
	for (uint8_t k = 0; k < nx; k++) {
		radiant_act_strength_set_page(r->c, &s->sets[i], extra[k], pg);
		r->page(r, pg);
	}
}

static void reply_count(struct reply *r, const uint8_t pg[8])
{
	(void)pg;
	r->n++;
}

static void reply_send(struct reply *r, const uint8_t pg[8])
{
	struct radiant_act_core *c = r->c;

	if (r->p->transport == RADIANT_ACT_TRANSPORT_RADIANT) {
		radiant_act_tag_page(c, r->p, pg);
	} else if (!r->p->internal && c->io.answer != NULL) {
		c->io.answer(c->io.user, r->p, pg, true);
	}
}

/* _answer_pages' ending (the core's answer_end). */
static void answer_end(struct radiant_act_core *c, struct radiant_act_proc *p)
{
	if (p->transport == RADIANT_ACT_TRANSPORT_RADIANT) {
		p->state = RADIANT_ACT_COMPLETED;
		p->reason = RADIANT_ACT_BASIS_MEASURED;
		p->reported = true;
		return;
	}
	if (p->internal) {
		return;
	}
	p->reported = true;
	p->state = RADIANT_ACT_COMPLETED;
	p->reason = 0;
	p->progress = 100;
	p->remaining = 0;
	if (c->io.report != NULL) {
		c->io.report(c->io.user, p, false);
	}
}

/* _end_of_transfer: event 0, not kept in the ring. */
static void end_of_transfer(struct radiant_act_core *c, uint8_t opcode,
			    uint8_t code, uint16_t count, uint8_t out[8])
{
	struct radiant_act_p34 ev;

	ev.event = c->event_number;
	ev.code = RADIANT_ACT_EV_RECORD_END;
	ev.data[0] = opcode;
	ev.data[1] = code;
	ev.data[2] = (uint8_t)count;
	ev.data[3] = (uint8_t)(count >> 8);
	c->event_number = (uint16_t)(c->event_number + 1u);
	radiant_act_p34_encode(&ev, out);
}

/* Strength.kind_records_request: page 70 records on RadiANT (or Query on
 * BLE), of the current session. */
static bool hook_records(struct radiant_act_core *c, struct radiant_act_proc *p,
			 const struct radiant_act_p70 *req)
{
	struct reply r = { c, req->filter_type, reply_count, p, 0, false };
	uint32_t room = RADIANT_ACT_TAGGED_Q;
	uint8_t end[8];
	int n;

	if ((req->filter_type != RADIANT_STRENGTH_FILTER_ATTEMPT &&
	     req->filter_type != RADIANT_STRENGTH_FILTER_SET) ||
	    (req->op != RADIANT_ACT_RACP_OP_ALL && req->op != RADIANT_ACT_RACP_OP_GE &&
	     req->op != RADIANT_ACT_RACP_OP_FIRST && req->op != RADIANT_ACT_RACP_OP_LAST)) {
		radiant_act_set(c, p, RADIANT_ACT_REJECTED, RADIANT_ACT_R_NOT_SUPPORTED,
				-1, -1);
		return true;
	}
	if (req->racp_opcode == RADIANT_ACT_RACP_REPORT_NUMBER) {
		n = select_records(c, req->filter_type, req->op, req->operand, false, 0,
				   false, NULL, NULL);
		end_of_transfer(c, RADIANT_ACT_RACP_REPORT_NUMBER, RADIANT_ACT_RACP_SUCCESS,
				(uint16_t)n, end);
		reply_send(&r, end);
		answer_end(c, p);
		return true;
	}
	/* the reply goes into the core's tagged queue whole: one that would
	 * not fit is answered *procedure not completed* with no records (the
	 * model's queue is unbounded). The BLE Query's goes into the binding's
	 * queue, as long: half of it, the rest is for live values. RACP is the
	 * way to a longer history there (6.2). */
	n = select_records(c, req->filter_type, req->op, req->operand, false, 0, false,
			   reply_one, &r);
	room = p->transport == RADIANT_ACT_TRANSPORT_RADIANT ? room - c->tagged_q.n
							     : room / 2u;
	if (r.n + 1u > room) {
		end_of_transfer(c, RADIANT_ACT_RACP_REPORT, 8u, 0, end);
		reply_send(&r, end);
		answer_end(c, p);
		return true;
	}
	r.page = reply_send;
	(void)select_records(c, req->filter_type, req->op, req->operand, false, 0, false,
			     reply_one, &r);
	end_of_transfer(c, RADIANT_ACT_RACP_REPORT,
			n > 0 ? RADIANT_ACT_RACP_SUCCESS : RADIANT_ACT_RACP_NO_RECORDS,
			(uint16_t)n, end);
	reply_send(&r, end);
	answer_end(c, p);
	return true;
}

/* BLE RACP (Strength.kind_racp). */
struct racp_ctx {
	const struct radiant_strength *s;
	uint8_t ftype;
	uint32_t count;            /* records, a set's attempts with it */
	uint16_t first;
	uint16_t end;
};

static void racp_pick(void *ctx, uint16_t i)
{
	struct racp_ctx *r = ctx;

	/* the records an operator takes are consecutive in the store: every
	 * session, or one session's, whose IDs only rise */
	if (r->count == 0u) {
		r->first = i;
	}
	r->end = (uint16_t)(i + 1u);
	r->count++;
	if (r->ftype == RADIANT_STRENGTH_FILTER_SET) {
		for (uint16_t k = 0; k < r->s->natt; k++) {
			if (att_in_set(&r->s->att[k], &r->s->sets[i])) {
				r->count++;
			}
		}
	}
}

uint8_t radiant_act_strength_racp(struct radiant_act_core *c, uint8_t opcode,
				  uint8_t op, uint8_t filter_type,
				  uint16_t operand, bool has_operand_2,
				  uint16_t operand_2, uint16_t *count)
{
	struct radiant_strength *s = ST(c);
	struct racp_ctx r = { s, filter_type, 0, 0, 0 };

	if (filter_type != RADIANT_STRENGTH_FILTER_ATTEMPT &&
	    filter_type != RADIANT_STRENGTH_FILTER_SET) {
		return 9u;  /* Operand Not Supported */
	}
	if (select_records(c, filter_type, op, operand, has_operand_2, operand_2, true,
			   racp_pick, &r) < 0) {
		return 4u;  /* Operator Not Supported */
	}
	if (opcode == RADIANT_ACT_RACP_REPORT_NUMBER) {
		*count = (uint16_t)(r.count > 0xFFFFu ? 0xFFFFu : r.count);
		return RADIANT_ACT_RACP_SUCCESS;
	}
	if (r.count == 0u) {
		return RADIANT_ACT_RACP_NO_RECORDS;
	}
	s->hist.ftype = filter_type;
	s->hist.missed = false;
	s->hist.next = r.first;
	s->hist.end = r.end;
	s->hist.att = 0;
	return RADIANT_ACT_RACP_SUCCESS;
}

uint8_t radiant_act_strength_racp_next(struct radiant_act_core *c, uint16_t mtu,
				       radiant_strength_emit_fn emit, void *ctx)
{
	struct radiant_strength *s = ST(c);

	if (s->hist.ftype == 0u || s->hist.next >= s->hist.end) {
		s->hist.ftype = 0;
		return s->hist.missed ? 8u /* Procedure Not Completed */
				      : RADIANT_ACT_RACP_SUCCESS;
	}
	if (s->hist.ftype == RADIANT_STRENGTH_FILTER_ATTEMPT) {
		(void)radiant_act_strength_attempt_record(c, &s->att[s->hist.next++],
							  true, mtu, emit, ctx);
		return 0;
	}
	/* a set's attempts, oldest first, then the set */
	for (uint16_t k = s->hist.att; k < s->natt; k++) {
		if (att_in_set(&s->att[k], &s->sets[s->hist.next])) {
			s->hist.att = (uint16_t)(k + 1u);
			(void)radiant_act_strength_attempt_record(c, &s->att[k], true,
								  mtu, emit, ctx);
			return 0;
		}
	}
	(void)radiant_act_strength_set_record(c, &s->sets[s->hist.next++], true, mtu,
					      emit, ctx);
	return 0;
}

/* ── The schedule (4.6) ─────────────────────────────────────────────────── */

static struct radiant_act_queued *q_front(struct radiant_act_queued *arr,
					  struct radiant_act_queue *q, uint16_t cap)
{
	return &arr[q->head % cap];
}

static void q_pop(struct radiant_act_queue *q, uint16_t cap)
{
	if (q->n != 0u) {
		q->head = (uint16_t)((q->head + 1u) % cap);
		q->n--;
	}
}

static bool other(struct radiant_strength *s)
{
	s->since1++;
	return true;
}

static bool sent1(struct radiant_act_core *c, struct radiant_act_pick *out)
{
	ST(c)->since1 = 0;
	radiant_act_page1(c, out->page);
	return true;
}

static bool send_head(struct radiant_strength *s, uint8_t i, struct radiant_act_pick *out)
{
	memcpy(out->page, s->heads[i].page, 8);
	s->heads[i].copies--;
	if (s->heads[i].copies == 0u) {
		memmove(&s->heads[i], &s->heads[i + 1u],
			(s->nheads - i - 1u) * sizeof(s->heads[0]));
		s->nheads--;
	}
	return other(s);
}

static bool send_set_page(struct radiant_act_core *c, void *qv, uint8_t *nq,
			  struct radiant_act_pick *out)
{
	struct radiant_strength *s = ST(c);
	/* setq and setx have one element type */
	__typeof__(s->setq[0]) *q = qv;
	uint8_t page = q[0].pages[q[0].next++];

	radiant_act_strength_set_page(c, &q[0].s, page, out->page);
	if (q[0].next >= q[0].npages) {
		memmove(&q[0], &q[1], (size_t)(*nq - 1u) * sizeof(q[0]));
		(*nq)--;
	}
	return other(s);
}

static bool head_waiting(const struct radiant_strength *s, uint16_t id)
{
	for (uint8_t i = 0; i < s->nheads; i++) {
		if (s->heads[i].id == id && s->heads[i].copies != 0u) {
			return true;
		}
	}
	return false;
}

/* The first page 33 in the tagged queue moves to its front, the pages
 * before it one place back: true when there is one. */
static bool tagged_33_first(struct radiant_act_core *c)
{
	struct radiant_act_queue *q = &c->tagged_q;
	uint16_t k;

	for (k = 0; k < q->n; k++) {
		if (c->tagged[(q->head + k) % RADIANT_ACT_TAGGED_Q].page[0] == 33u) {
			break;
		}
	}
	if (k == q->n) {
		return false;
	}
	{
		struct radiant_act_queued item =
			c->tagged[(q->head + k) % RADIANT_ACT_TAGGED_Q];

		for (; k > 0u; k--) {
			c->tagged[(q->head + k) % RADIANT_ACT_TAGGED_Q] =
				c->tagged[(q->head + k - 1u) % RADIANT_ACT_TAGGED_Q];
		}
		c->tagged[q->head % RADIANT_ACT_TAGGED_Q] = item;
	}
	return true;
}

/* ── 3.5: the low byte of an ID, never two records' within 64 messages ─── */

#define LB_ON  (1u << 31)
#define LB_SET (1u << 16)

enum { LB_GO, LB_WAIT, LB_DROP };

/* Strength._lb_kind: the kind (0 none, LB_ON an attempt, LB_ON | LB_SET a
 * set) of a page that names one, its full ID (-1 only the low byte) and the
 * low byte. */
static uint32_t lb_kind(const uint8_t page[8], int32_t *id, uint8_t *low)
{
	uint8_t p = page[0];

	*low = page[1];
	*id = -1;
	if (p == 2u || p == 9u) {
		*id = (int32_t)(page[1] | (page[2] << 8));
		return p == 2u ? LB_ON : (LB_ON | LB_SET);
	}
	if ((p >= 3u && p <= 7u) || p == 15u) {
		return LB_ON;
	}
	if (p >= 10u && p <= 13u) {
		return LB_ON | LB_SET;
	}
	return 0;
}

/* Strength._lb_recent: how many records of `kind` with this low byte went
 * in the 63 messages before message n; `first` the newest one's ID. */
static int lb_recent(const struct radiant_strength *s, uint32_t n, uint32_t kind,
		     uint8_t low, int32_t *first)
{
	int count = 0;

	for (uint32_t k = 1; k < RADIANT_STRENGTH_LB_MSGS && k <= n; k++) {
		uint32_t m = n - k;
		uint32_t v = s->lb[m % RADIANT_STRENGTH_LB_MSGS].v;

		if (s->lb[m % RADIANT_STRENGTH_LB_MSGS].n != m || v == 0u ||
		    (v & (LB_ON | LB_SET)) != kind || (v & 0xFFu) != low) {
			continue;
		}
		if (count++ == 0) {
			*first = (int32_t)(v & 0xFFFFu);
		}
	}
	return count;
}

/* A record of `kind` other than `id` with its low byte went in the 63
 * messages before message n. */
static bool lb_other_recent(const struct radiant_strength *s, uint32_t n,
			    uint32_t kind, int32_t id)
{
	for (uint32_t k = 1; k < RADIANT_STRENGTH_LB_MSGS && k <= n; k++) {
		uint32_t m = n - k;
		uint32_t v = s->lb[m % RADIANT_STRENGTH_LB_MSGS].v;

		if (s->lb[m % RADIANT_STRENGTH_LB_MSGS].n == m && v != 0u &&
		    (v & (LB_ON | LB_SET)) == kind &&
		    (v & 0xFFu) == ((uint32_t)id & 0xFFu) &&
		    (int32_t)(v & 0xFFFFu) != id) {
			return true;
		}
	}
	return false;
}

/* Strength._lb_note: what message n named. */
static void lb_note(struct radiant_strength *s, uint32_t n, const uint8_t page[8],
		    bool tagged)
{
	int32_t id;
	uint8_t low;
	uint32_t kind = lb_kind(page, &id, &low);
	uint32_t i = n % RADIANT_STRENGTH_LB_MSGS;

	s->lb[i].n = n;
	s->lb[i].v = 0;
	if (kind == 0u) {
		return;
	}
	if (id < 0) {
		int32_t r = (kind & LB_SET) ? s->reply_set : s->reply_att;
		int32_t first = -1;

		if (tagged && r >= 0 && (r & 0xFF) == low) {
			id = r;
		} else if (lb_recent(s, n, kind, low, &first) > 0) {
			id = first;
		} else {
			id = low;
		}
	} else if (tagged) {
		if (kind & LB_SET) {
			s->reply_set = id;
		} else {
			s->reply_att = id;
		}
	}
	s->lb[i].v = kind | ((uint32_t)id & 0xFFFFu);
}

/* Strength._lb_live: a live record of `kind`, other than `id`, with its low
 * byte whose pages are still to go (or the attempt in progress). */
static bool lb_live(const struct radiant_act_core *c, uint32_t kind, int32_t id)
{
	const struct radiant_strength *s = ST(c);
	uint8_t low = (uint8_t)id;

#define LB_CLASH(x) ((int32_t)(x) != id && (uint8_t)(x) == low)
	if (!(kind & LB_SET)) {
		for (uint8_t i = 0; i < s->nheads; i++) {
			if (s->heads[i].copies != 0u && LB_CLASH(s->heads[i].id)) {
				return true;
			}
		}
		for (uint8_t i = 0; i < s->ndet; i++) {
			if (s->det[i].next < s->ndetail && s->det[i].newer < 2u &&
			    s->n - s->det[i].born <= DETAIL_DROP_MSGS &&
			    LB_CLASH(s->det[i].a.id)) {
				return true;
			}
		}
		/* about to be finalized */
		return s->in_attempt &&
		       c->now - s->attempt_start < RADIANT_STRENGTH_LB_FORESEE_MS &&
		       LB_CLASH(s->next_attempt);
	}
	for (uint8_t i = 0; i < s->nsetq; i++) {
		if (s->setq[i].next < s->setq[i].npages && LB_CLASH(s->setq[i].s.id)) {
			return true;
		}
	}
	for (uint8_t i = 0; i < s->nsetx; i++) {
		if (s->setx[i].next < s->setx[i].npages && LB_CLASH(s->setx[i].s.id)) {
			return true;
		}
	}
	/* the set in progress: its pages go at the close */
	return s->has_current && LB_CLASH(s->current.id);
#undef LB_CLASH
}

/* Strength._lb_hold: the tagged page at the front of a history reply
 * waits while its record shares a low byte with another sent in the last
 * 63 messages or about to go live (3.5: the rule only delays a history
 * reply); a detail page whose head another record's has since displaced
 * is dropped. */
static int lb_hold(const struct radiant_act_core *c, uint32_t n,
		   const uint8_t page[8])
{
	const struct radiant_strength *s = ST(c);
	int32_t id;
	uint8_t low;
	uint32_t kind = lb_kind(page, &id, &low);

	if (kind == 0u) {
		return LB_GO;
	}
	if (id < 0) {
		id = (kind & LB_SET) ? s->reply_set : s->reply_att;
		if (id < 0 || (id & 0xFF) != low) {
			return LB_DROP;
		}
		return lb_other_recent(s, n, kind, id) ? LB_DROP : LB_GO;
	}
	if (lb_other_recent(s, n, kind, id) || lb_live(c, kind, id)) {
		return LB_WAIT;
	}
	return LB_GO;
}

static bool pick_schedule(struct radiant_act_core *c, uint32_t n,
			  struct radiant_act_pick *out);

static bool hook_pick(struct radiant_act_core *c, uint32_t n, struct radiant_act_pick *out)
{
	bool r = pick_schedule(c, n, out);

	lb_note(ST(c), n, out->page, out->slot != 0xFFu);
	return r;
}

static bool pick_schedule(struct radiant_act_core *c, uint32_t n,
			  struct radiant_act_pick *out)
{
	struct radiant_strength *s = ST(c);
	int hold = LB_GO;

	out->slot = 0xFF;
	out->counter = 0;
	s->n = n;
	if (n % 64u == 63u) {
		/* 4.6: discovery is due, not lost: page 1 and a first head
		 * copy may go first, so one gap can reach 65 ("at least once
		 * per 64, up to one late"; triage 2026-12-19) */
		s->discovery_due = true;
	}
	/* 4.6 (owner ruling 2026-12-19): page 60 goes first on the even
	 * messages, so page 1 may be three messages in a row late only while a
	 * pairing window is open; outside one (root sets on the air) page 1
	 * keeps its bound of two and page 60 waits a message */
	if (c->s28.win == RADIANT_ACT_WIN_NONE && s->since1 >= 2u) {
		return sent1(c, out);
	}
	if (radiant_act_pick_s28(c, out->page)) {
		return other(s);
	}
	if (s->since1 >= 2u) {
		return sent1(c, out);
	}
	for (uint8_t i = 0; i < s->nheads; i++) {
		if (s->heads[i].copies == 2u) {
			return send_head(s, i, out);
		}
	}
	if (c->wake48) {
		c->wake48 = false;
		radiant_act_page48(c, out->page);
		return other(s);
	}
	/* 4.6: a command result (page 33) within 4 and the set pages 9-11
	 * within 16 even behind a long history reply: a page 33 anywhere in
	 * the tagged queue goes first, then the set pages, then the reply */
	if (c->tagged_q.n != 0u && tagged_33_first(c)) {
		/* the page 33 is now at the front */
	} else if (c->tagged_q.n != 0u && s->nsetq != 0u) {
		return send_set_page(c, s->setq, &s->nsetq, out);
	} else {
		/* 3.5: a history page waits (or a stale detail goes) when its
		 * low byte would name two records within 64 messages */
		while (c->tagged_q.n != 0u) {
			hold = lb_hold(c, n, q_front(c->tagged, &c->tagged_q,
						     RADIANT_ACT_TAGGED_Q)->page);
			if (hold != LB_DROP) {
				break;
			}
			q_pop(&c->tagged_q, RADIANT_ACT_TAGGED_Q);
			s->lb_dropped++;
		}
		if (hold == LB_WAIT) {
			s->lb_held++;
		}
	}
	if (c->tagged_q.n != 0u && hold == LB_GO) {
		struct radiant_act_queued *q =
			q_front(c->tagged, &c->tagged_q, RADIANT_ACT_TAGGED_Q);

		memcpy(out->page, q->page, 8);
		out->slot = q->slot;
		out->counter = q->counter;
		q_pop(&c->tagged_q, RADIANT_ACT_TAGGED_Q);
		s->since1++;
		return true;
	}
	if (c->status_q.n != 0u || c->event_q.n != 0u) {
		struct radiant_act_queued *arr = c->status_q.n != 0u ? c->status : c->events;
		struct radiant_act_queue *q = c->status_q.n != 0u ? &c->status_q : &c->event_q;
		struct radiant_act_queued *item = q_front(arr, q, RADIANT_ACT_REPEAT_Q);

		memcpy(out->page, item->page, 8);
		if (item->count <= 1u) {
			q_pop(q, RADIANT_ACT_REPEAT_Q);
		} else {
			item->count--;
		}
		return other(s);
	}
	if (s->discovery_due) {
		s->discovery_due = false;
		radiant_act_discovery_page(c, out->page);
		return other(s);
	}
	if (s->nsetq != 0u) {
		return send_set_page(c, s->setq, &s->nsetq, out);
	}
	if (c->public_q.n != 0u) {
		memcpy(out->page, q_front(c->public_, &c->public_q, RADIANT_ACT_PUBLIC_Q)->page,
		       8);
		q_pop(&c->public_q, RADIANT_ACT_PUBLIC_Q);
		return other(s);
	}
	/* the fill order */
	if (s->nheads != 0u) {
		return send_head(s, 0, out);
	}
	if (s->nsetx != 0u) {
		return send_set_page(c, s->setx, &s->nsetx, out);
	}
	{
		uint8_t k = 0;

		for (uint8_t i = 0; i < s->ndet; i++) {
			if (s->det[i].next < s->ndetail && s->det[i].newer < 2u &&
			    n - s->det[i].born <= DETAIL_DROP_MSGS) {
				if (k != i) {
					s->det[k] = s->det[i];
				}
				k++;
			}
		}
		s->ndet = k;
	}
	for (int i = (int)s->ndet - 1; i >= 0; i--) {
		if (head_waiting(s, s->det[i].a.id)) {
			continue;
		}
		radiant_act_strength_detail_page(&s->det[i].a,
						 s->detail_pages[s->det[i].next++],
						 out->page);
		return other(s);
	}
	if (s->live_pending) {
		struct radiant_act_record r = s->live;
		int64_t age = c->now - s->live_t;

		s->live_pending = false;
		r.age_ms = sat16(age, 0xFFFC);
		r.seq = (uint8_t)(c->seq & 0x0Fu);
		radiant_act_record_encode(8, &r, out->page);
		return other(s);
	}
	return sent1(c, out);
}

/* ── Hooks ──────────────────────────────────────────────────────────────── */

static void hook_tick(struct radiant_act_core *c)
{
	struct radiant_strength *s = ST(c);
	int64_t rest = 0;

	if (s->hw_tick != NULL) {
		s->hw_tick(c, s->user);
	}
	(void)radiant_act_param(c, RADIANT_STRENGTH_P_REST_TIMEOUT, &rest);
	if (s->has_current && rest != 0 && c->now - s->current.last_t >= 1000 * rest) {
		(void)end_set(c, RADIANT_STRENGTH_END_REST_TIMEOUT);
	}
}

static void hook_new_session(struct radiant_act_core *c)
{
	session_reset(ST(c));
}

/* Strength.kind_declarations: 16-19 and 22 as configured, 20 (with bit
 * 16) and 21 from the device's state, 23 always; in id order. */
static bool hook_declaration(struct radiant_act_core *c, uint8_t i, uint8_t out[8])
{
	const struct radiant_strength *s = ST(c);
	const struct radiant_strength_config *k = &s->cfg;
	uint8_t v[6];
	uint8_t want = (uint8_t)(k->decls | (1u << 7));

	if (!fb(c, 16)) {
		want &= (uint8_t)~(1u << 4);
	}
	for (uint8_t id = 16; id <= 23; id++) {
		int64_t a = 0;
		int64_t b = 0;

		if (((want >> (id - 16u)) & 1u) == 0u) {
			continue;
		}
		if (i != 0u) {
			i--;
			continue;
		}
		memset(v, 0xFF, sizeof(v));
		switch (id) {
		case 16:
			memcpy(v, k->d16, 4);
			break;
		case 17:
			put16(&v[0], k->d17[0]);
			put16(&v[2], k->d17[1]);
			break;
		case 18:
			put16(&v[0], k->d18[0]);
			put16(&v[2], k->d18[1]);
			break;
		case 19:
			v[0] = k->d19;
			break;
		case 20:
			v[0] = k->vl_first ? 1u : 0u;
			break;
		case 21:
			(void)radiant_act_param(c, RADIANT_STRENGTH_P_START_THRESH, &a);
			(void)radiant_act_param(c, RADIANT_STRENGTH_P_PAUSE, &b);
			put16(&v[0], (uint16_t)a);
			put16(&v[2], (uint16_t)b);
			if (k->never_partial) {
				v[4] = RADIANT_STRENGTH_NS8;
			} else {
				(void)radiant_act_param(c, RADIANT_STRENGTH_P_PARTIAL_ROM, &a);
				v[4] = (uint8_t)a;
			}
			break;
		case 22:
			memcpy(v, k->d22, 3);
			break;
		default: /* 23 */
			v[0] = k->max_rate;
			put16(&v[2], k->stored_sets);    /* byte 3 reserved */
			put16(&v[4], k->stored_attempts);
			break;
		}
		radiant_act_p57_encode(id, v, sizeof(v), out);
		return true;
	}
	return false;
}

/* ── The ops ────────────────────────────────────────────────────────────── */

static const struct radiant_act_param_def params[] = {
	{ 16, RADIANT_ACT_T_U16, RADIANT_ACT_U_S,
	  RADIANT_ACT_PD_WRITABLE | RADIANT_ACT_PD_PERSISTS | RADIANT_ACT_PD_HAS_MIN |
		  RADIANT_ACT_PD_HAS_MAX | RADIANT_ACT_PD_HAS_DEF,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 2, 0, 3600, 0, 30, "rest timeout", NULL },
	{ 17, RADIANT_ACT_T_U8, RADIANT_ACT_U_PCT,
	  RADIANT_ACT_PD_WRITABLE | RADIANT_ACT_PD_PERSISTS | RADIANT_ACT_PD_HAS_MIN |
		  RADIANT_ACT_PD_HAS_MAX | RADIANT_ACT_PD_HAS_DEF,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 1, 0, 100, 0, 80, "partial ROM", NULL },
	{ 18, RADIANT_ACT_T_U8, RADIANT_ACT_U_PCT,
	  RADIANT_ACT_PD_WRITABLE | RADIANT_ACT_PD_PERSISTS | RADIANT_ACT_PD_HAS_MIN |
		  RADIANT_ACT_PD_HAS_MAX | RADIANT_ACT_PD_HAS_DEF,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 1, 0, 100, 0, 0, "VL stop", NULL },
	{ 19, RADIANT_ACT_T_U16, RADIANT_ACT_U_NONE,
	  RADIANT_ACT_PD_WRITABLE | RADIANT_ACT_PD_PERSISTS | RADIANT_ACT_PD_HAS_MIN |
		  RADIANT_ACT_PD_HAS_MAX | RADIANT_ACT_PD_HAS_DEF,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 2, 0, 0xFFFC, 0, 100, "start threshold", NULL },
	{ 20, RADIANT_ACT_T_U16, RADIANT_ACT_U_MS,
	  RADIANT_ACT_PD_WRITABLE | RADIANT_ACT_PD_PERSISTS | RADIANT_ACT_PD_HAS_MIN |
		  RADIANT_ACT_PD_HAS_MAX | RADIANT_ACT_PD_HAS_DEF,
	  RADIANT_ACT_SETCLS_CONFIG, 0, 2, 0, 0xFFFC, 0, 200, "pause criterion", NULL },
};

static const struct radiant_act_layout lay_u8 = { 1, { { 1, 0 } } };
static const struct radiant_act_layout lay_none = { 0, { { 0, 0 } } };
static const struct radiant_act_layout lay_2x16 = { 2, { { 2, 0 }, { 2, 0 } } };
static const struct radiant_act_layout lay_3x16 = { 3, { { 2, 0 }, { 2, 0 }, { 2, 0 } } };

/* No motion_survives (owner ruling 2026-12-19, motion in flight): a strength
 * machine commands no motion (its commands are Configuration), so the lock, a
 * fault or a low battery has nothing in flight to finish or stop. */
const struct radiant_act_kind_ops radiant_act_strength_ops = {
	.kind_op_class = {
		RADIANT_ACT_CLS_CONFIG, RADIANT_ACT_CLS_CONFIG, RADIANT_ACT_CLS_CONFIG,
		RADIANT_ACT_CLS_CONFIG, RADIANT_ACT_CLS_CONFIG, RADIANT_ACT_CLS_CONFIG,
	},
	.kind_layouts = {
		&lay_u8, &lay_none, &lay_2x16, &lay_3x16, &lay_u8, &lay_none,
	},
	.params = params,
	.nparams = (uint8_t)(sizeof(params) / sizeof(params[0])),
	.validate = hook_validate,
	.handle = hook_handle,
	.tick = hook_tick,
	.on_new_session = hook_new_session,
	.records_request = hook_records,
	.page1 = hook_page1,
	.kind_page = hook_kind_page,
	.pick = hook_pick,
	.declaration = hook_declaration,
};

void radiant_act_strength_configure(struct radiant_act_config *cfg,
				    struct radiant_strength *s,
				    const struct radiant_strength_config *sc,
				    uint32_t features)
{
	cfg->kind = RADIANT_ACT_KIND_STRENGTH;
	cfg->features = features;
	cfg->activity_gated = false;
	cfg->latency_radiant = RADIANT_ACT_LATENCY_D;
	cfg->latency_ble = RADIANT_ACT_LATENCY_D;
	cfg->kind_ops = RADIANT_STRENGTH_KIND_OPS_ALL;
	cfg->observer_period = 4096;
	memset(s, 0, sizeof(*s));
	s->cfg = *sc;
	s->ndetail = 0;
	{
		/* Strength.detail_pages: 3 velocity or ROM, 4 timing, 5 force or
		 * power, 6 load, 7 balance or extra velocity, 15 eccentric power
		 * or mean force */
		const uint32_t need[RADIANT_STRENGTH_D_COUNT] = {
			RADIANT_STRENGTH_FB_VELOCITY | RADIANT_STRENGTH_FB_ROM,
			RADIANT_STRENGTH_FB_TIMING,
			RADIANT_STRENGTH_FB_FORCE | RADIANT_STRENGTH_FB_POWER,
			RADIANT_STRENGTH_FB_LOAD,
			RADIANT_STRENGTH_FB_TWO_SIDES | RADIANT_STRENGTH_FB_EXTRA_VEL,
			RADIANT_STRENGTH_FB_ECC_POWER | RADIANT_STRENGTH_FB_FORCE,
		};

		for (uint8_t d = 0; d < RADIANT_STRENGTH_D_COUNT; d++) {
			if ((cfg->features & need[d]) != 0u) {
				s->detail_pages[s->ndetail++] = detail_page_no[d];
			}
		}
	}
	session_reset(s);
}

/* ── The BLE binding ────────────────────────────────────────────────────── */

#if defined(CONFIG_RADIANT_BLE_ECOMP)
#include <radiant/radiant_ble_ecomp.h>

int radiant_act_strength_ble_data(void *user, uint8_t which, uint8_t *out,
				  size_t cap)
{
	struct radiant_act_core *c = user;

	if (which != RADIANT_STRENGTH_CHR_DATA || cap < RADIANT_STRENGTH_DATA_LEN) {
		return 0;   /* Attempt, Set and Live Data: notifications only */
	}
	radiant_act_strength_data(c, out);
	return RADIANT_STRENGTH_DATA_LEN;
}

void radiant_act_strength_ble_notify(void *user, uint8_t which,
				     const uint8_t *v, size_t len)
{
	(void)radiant_ble_ecomp_notify_data(user, which, v, len);
}

struct ble_racp {
	struct radiant_ble_ecomp *e;
	uint8_t link;
};

static void ble_stored(void *ctx, uint8_t which, const uint8_t *v, size_t len)
{
	struct ble_racp *b = ctx;

	(void)radiant_ble_ecomp_stored(b->e, b->link, which, v, len);
}

uint8_t radiant_act_strength_ble_racp(void *user, struct radiant_ble_ecomp *e,
				      uint8_t link,
				      const struct radiant_ble_ecomp_racp *req)
{
	uint16_t count = 0;
	uint8_t code = radiant_act_strength_racp(user, req->opcode, req->op,
						 req->filter_type,
						 req->has_operand ? req->operand : 0u,
						 req->has_operand_2, req->operand_2,
						 &count);

	if (code != RADIANT_ACT_RACP_SUCCESS) {
		return code;
	}
	if (req->opcode == RADIANT_ACT_RACP_REPORT_NUMBER) {
		radiant_ble_ecomp_racp_number(e, link, count);
	} else {
		radiant_ble_ecomp_racp_stream(e, link);
	}
	return 0;
}

uint8_t radiant_act_strength_ble_racp_next(void *user,
					   struct radiant_ble_ecomp *e,
					   uint8_t link)
{
	struct ble_racp b = { e, link };

	return radiant_act_strength_racp_next(user, 23, ble_stored, &b);
}
#endif /* CONFIG_RADIANT_BLE_ECOMP */
