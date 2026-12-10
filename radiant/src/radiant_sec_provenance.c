/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_sec_provenance.c - the device-provenance core: certificate boot
 * check, statement builder, request reassembly, frame segmentation, the
 * transfer state machine, the session table, rate limits and the session
 * MAC inputs.
 *
 * Provenance: docs/radiant-provenance-spec.md section 12 (12.1.1-12.1.11 objects,
 * labels, statements, session keys, MAC inputs; 12.3.2-12.3.10 the ANT
 * carriage) and docs/decisions.md#adr-0026;
 * FIPS 186-5 and SEC 1 v2 (P-256, point compression), RFC 6979
 * (deterministic ECDSA, through the crypto seam), RFC 5869 (HKDF), NIST
 * SP 800-38B (AES-CMAC, through radiant_sec_cmac()). Clean-room: nothing
 * here derives from an ANT+ device profile document, sdk-ant or libant.a
 * (docs/decisions.md#adr-0002).
 *
 * Deliberately absent: any clock (every instant is an argument), any thread
 * or lock (the port serialises every call but radiant_sec_prov_job_run()),
 * any profile field (the manifest is 54 opaque bytes the glue fills; this
 * module writes only the two counters it owns and reads the vouch byte to
 * pick a label), any page of a profile (the two page numbers here are the
 * provenance carriage's own, 12.3.1).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <radiant/radiant_sec.h>
#include <radiant/radiant_sec_compat.h>
#include <radiant/radiant_sec_provenance.h>
#include <radiant/radiant_sec_provenance_crypto.h>
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_BLE)
#include <radiant/radiant_sec_prov_session.h>
#endif
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ)
#include <radiant/radiant_sec_prov_lobj.h>
#endif

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)

#define NSLOT       CONFIG_RADIANT_SEC_PROVENANCE_SESSIONS
/* Per-slot arrays hold the configured sessions (at least one entry, so a
 * build with no sessions still compiles; every index is checked < NSLOT). */
#define SLOT_ARRAY  ((NSLOT > 0) ? NSLOT : 1)
#define REASM_BYTES 80u
/* The 10 s ignore list (12.3.4) holds multi-frame requests only (ruling
 * R50), and must never evict an entry younger than 10 s: within any 10 s the
 * request-frame bucket passes at most burst + 10 x refill frames, and a
 * multi-frame request needs at least 4 of them (GET_STATEMENT), so this many
 * entries can all be live at once. 24 at the defaults (16 + 80, / 4). */
#define DONE_MAX    ((CONFIG_RADIANT_SEC_PROVENANCE_REQ_BURST + \
		      10u * CONFIG_RADIANT_SEC_PROVENANCE_REQ_REFILL + 3u) / 4u)
#define QUEUE_MAX   8u

/* struct qpage's mark bits. */
#define MARK_START 0x01u  /* a slot's start notice whose first copy is not out */
#define MARK_KA    0x02u  /* a keepalive echo (R131) */
#define MARK_TCH   0x04u  /* a T-change notice (R144) */

/* The statement counter's first value after a boot (12.1.5: "signed objects
 * since this boot, +1 each"). One define, so the frozen vectors can pin it. */
#define STMT_CTR_FIRST 1u

/* The RESEND cap (12.3.10). A test image may override it (the frozen
 * vectors' params, radiant_sec_prov_test_resend_max()). */
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_TEST_HOOKS)
static uint32_t test_resend_max = CONFIG_RADIANT_SEC_PROVENANCE_RESEND_MAX;
#define RESEND_MAX test_resend_max
#else
#define RESEND_MAX ((uint32_t)CONFIG_RADIANT_SEC_PROVENANCE_RESEND_MAX)
#endif

/* ── Labels (12.1.2) ───────────────────────────────────────────────────── */

static const char *const label_text[RADIANT_SEC_PROV_LABEL_COUNT] = {
	[RADIANT_SEC_PROV_LABEL_CERT]      = "RadiANT pv1 certificate",
	[RADIANT_SEC_PROV_LABEL_BATCH]     = "RadiANT pv1 batch certificate",
	[RADIANT_SEC_PROV_LABEL_STMT]      = "RadiANT pv1 statement",
	[RADIANT_SEC_PROV_LABEL_STMT_NEG]  = "RadiANT pv1 negative statement",
	[RADIANT_SEC_PROV_LABEL_CLOSE]     = "RadiANT pv1 close",
	[RADIANT_SEC_PROV_LABEL_CLOSE_NEG] = "RadiANT pv1 negative close",
	[RADIANT_SEC_PROV_LABEL_REVOKE]    = "RadiANT pv1 revocation list",
	[RADIANT_SEC_PROV_LABEL_KDF]       = "RadiANT pv1 session kdf",
	[RADIANT_SEC_PROV_LABEL_REKEY]     = "RadiANT pv1 rekey endorsement",
	[RADIANT_SEC_PROV_LABEL_ROLLOVER]  = "RadiANT pv1 root rollover",
};

void radiant_sec_prov_label(enum radiant_sec_prov_label which,
			    uint8_t out[RADIANT_SEC_PROV_LABEL_BYTES])
{
	size_t n;

	memset(out, 0, RADIANT_SEC_PROV_LABEL_BYTES);
	if ((unsigned)which >= (unsigned)RADIANT_SEC_PROV_LABEL_COUNT) {
		return;
	}
	n = strlen(label_text[which]);
	memcpy(out, label_text[which], n);
}

void radiant_sec_prov_label_suite(enum radiant_sec_prov_label which, uint8_t suite,
				  uint8_t out[RADIANT_SEC_PROV_LABEL_BYTES])
{
	radiant_sec_prov_label(which, out);
	if (suite != RADIANT_SEC_PROV_SUITE_DEFAULT && suite != RADIANT_SEC_PROV_SUITE_P256 &&
	    which != RADIANT_SEC_PROV_LABEL_KDF) {
		out[RADIANT_SEC_PROV_LABEL_SUITE_OFF] = suite;
	}
}

/* ── Suites (12.1.3, ADR 0030) ─────────────────────────────────────────── */

/* The suite this device signs with. A production build has suite 1 only;
 * every object length and offset below is taken from it. */
static const struct radiant_sec_prov_suite *dev_suite(void)
{
	return &radiant_sec_prov_suite_p256;
}

const struct radiant_sec_prov_suite *radiant_sec_prov_device_suite(void)
{
	return dev_suite();
}

/* A request's suite selector (GET_CERT payload byte 0, GET_STATEMENT
 * payload byte 0; 12.3.3): 0 asks for the device's own suite, any other
 * value names one. NULL for a suite this device does not hold, which the
 * request answers NOT_SUPPORTED detail 1 (what a device without selectors
 * answered for a non-zero reserved byte). */
static const struct radiant_sec_prov_suite *suite_for(uint8_t selector)
{
	const struct radiant_sec_prov_suite *su = dev_suite();

	if (selector == RADIANT_SEC_PROV_SUITE_DEFAULT || selector == su->id) {
		return su;
	}
	return NULL;
}

/* Every buffer below is sized for suite 1; a build whose device suite were
 * larger would need the large-object store (ADR 0030). */
_Static_assert(RADIANT_SEC_PROV_SIG_MAX == RADIANT_SEC_PROV_S1_SIG_BYTES &&
	       RADIANT_SEC_PROV_PUB_MAX == RADIANT_SEC_PROV_S1_PUB_BYTES,
	       "the page carriage's buffers hold suite 1 objects only");
_Static_assert(RADIANT_SEC_PROV_CERT_BYTES <= RADIANT_SEC_PROV_OBJ_MAX_BYTES &&
	       RADIANT_SEC_PROV_OBJ_PLAIN_BYTES <= RADIANT_SEC_PROV_OBJ_MAX_BYTES &&
	       RADIANT_SEC_PROV_OBJ_OPEN_BYTES <= RADIANT_SEC_PROV_OBJ_MAX_BYTES &&
	       RADIANT_SEC_PROV_OBJ_CLOSE_BYTES <= RADIANT_SEC_PROV_OBJ_MAX_BYTES,
	       "the page carriage holds objects of 190 B or less");

/* Op frame counts (12.3.3); 0 = not an op. */
static uint8_t op_frames(uint8_t op)
{
	switch (op) {
	case RADIANT_SEC_PROV_OP_GET_CERT:      return 1u;
	case RADIANT_SEC_PROV_OP_GET_STATEMENT: return 4u;
	case RADIANT_SEC_PROV_OP_RESEND:        return 1u;
	case RADIANT_SEC_PROV_OP_OPEN_SESSION:  return 16u;
	case RADIANT_SEC_PROV_OP_SESSION_CTL:   return 1u;
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ)
	/* Without large-object carriage op 6 is an unknown op (12.3.3). */
	case RADIANT_SEC_PROV_OP_GET_SEGMENTS:  return 1u;
#endif
	default:                                return 0u;
	}
}

/* ── State ─────────────────────────────────────────────────────────────── */

/* One object in transit: the single shared buffer (certificate, statement)
 * or a slot's close. */
struct xfer {
	bool     live;
	uint8_t  kind;
	uint8_t  subtype;
	uint8_t  toggle;
	uint8_t  nframes;
	uint8_t  open_slot;     /* 0xFF unless an opening statement */
	uint16_t len;           /* <= RADIANT_SEC_PROV_OBJ_MAX_BYTES on pages */
	uint32_t first_pass;    /* frames not yet sent once */
	uint32_t pending;       /* frames to emit: first pass and RESENDs */
	bool     emitted;
	uint32_t first_ms;      /* first frame emitted */
	uint32_t last_ms;       /* last frame emitted */
	uint32_t created_ms;
	uint32_t order;         /* FIFO among closes */
	uint32_t serial;        /* unique per started object */
	uint8_t  resends;
	bool     have_resend;
	uint8_t  last_resend[6];/* byte [2] and payload of the last RESEND */
};

/* The shared buffer holds a certificate or a plain statement; a slot's
 * buffers hold its close and its opening statement. Each is sized for its
 * own kind (12.3.5), not for the 190-byte frame limit. */
#define OBJ_SHARED_BYTES RADIANT_SEC_PROV_CERT_BYTES
_Static_assert(RADIANT_SEC_PROV_OBJ_PLAIN_BYTES <= OBJ_SHARED_BYTES,
	       "a plain statement fits the shared buffer");

struct slot {
	enum radiant_sec_prov_slot_state state;
	uint8_t t;
	bool    have_d2v;
	bool    have_v2d;
	struct radiant_sec_key d2v;
	struct radiant_sec_key v2d;
	uint8_t open_hash[RADIANT_SEC_PROV_HASH_BYTES];
	uint8_t close_retries;
	uint32_t open_ms;
};

struct qpage {
	bool     used;
	uint8_t  mark;    /* MARK_START, MARK_KA */
	uint8_t  cls;
	uint8_t  copies;
	uint32_t seq;
	uint8_t  page[RADIANT_SEC_PROV_PAGE_BYTES];
};


enum pick {
	PICK_NONE = 0,
	PICK_STATUS,
	PICK_CKPT,
	PICK_QUEUE,
	PICK_XFER,
	PICK_CLOSE,
	PICK_OPENING,
};

/* The waiting non-close job's inputs. */
struct job_req {
	enum radiant_sec_prov_job_kind kind;
	uint8_t slot;
	uint8_t req;
	uint8_t data[REASM_BYTES]; /* nonce, or verifier key || T || context */
};

static struct {
	enum radiant_sec_prov_state state;
	uint32_t generation;
	uint32_t boot_counter;
	uint32_t stmt_ctr;
	uint8_t  cert[RADIANT_SEC_PROV_CERT_BYTES];
	bool     have_cert;
	uint8_t  cert_hash[RADIANT_SEC_PROV_HASH_BYTES];

	bool     serving;
	struct radiant_sec_prov_serve_cfg cfg;

	/* Reassembly (12.3.4). */
	bool     ra_open;
	uint8_t  ra_key;
	uint8_t  ra_count;
	uint32_t ra_mask;
	uint32_t ra_ms;
	uint8_t  ra_buf[REASM_BYTES];
	/* The ignore list, as three arrays rather than an array of structs
	 * (no padding): request byte [2] (op | transfer id), when it was
	 * added, and an in-use bit. */
	uint8_t  done_key[DONE_MAX];
	uint32_t done_ms[DONE_MAX];
	uint8_t  done_used[(DONE_MAX + 7u) / 8u];

	/* Transfers (12.3.5, 12.3.6). */
	struct xfer obj;
	uint8_t  obj_buf[OBJ_SHARED_BYTES];
	/* The one-frame request that started the shared object (12.3.4: an
	 * exact repeat of it starts nothing). */
	bool     obj_have_start;
	uint8_t  obj_start_req[RADIANT_SEC_PROV_PAGE_BYTES];
	struct xfer close[SLOT_ARRAY];
	uint8_t  close_buf[SLOT_ARRAY][RADIANT_SEC_PROV_OBJ_CLOSE_BYTES];
	/* Each slot's opening statement, held for RESEND in its own buffer
	 * (12.3.6): another request never evicts it. */
	struct xfer opening[SLOT_ARRAY];
	uint8_t  opening_buf[SLOT_ARRAY][RADIANT_SEC_PROV_OBJ_OPEN_BYTES];
	uint8_t  next_toggle;
	uint32_t close_order;

	bool     st_pending;
	uint8_t  st_frame[RADIANT_SEC_PROV_PAGE_BYTES];

	struct qpage q[QUEUE_MAX];
	uint32_t q_seq;
	bool     ck_pending[SLOT_ARRAY];
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_BLE)
	bool     ck_full[SLOT_ARRAY];
	uint8_t  ck_ble[SLOT_ARRAY][RADIANT_SEC_PROV_BLE_CHECKPOINT_BYTES];
#endif
	/* A slot's checkpoints wait for the first emitted copy of its start
	 * notice (12.3.6, ruling R58): set when the slot goes OPEN, cleared
	 * when radiant_sec_prov_start_notice_post()'s page first goes out. */
	bool     ck_wait_start[SLOT_ARRAY];
	uint32_t ck_seq[SLOT_ARRAY];
	uint8_t  ck[SLOT_ARRAY][RADIANT_SEC_PROV_PAGE_BYTES];
	uint8_t  ck_run;

	enum pick peek_kind;
	uint32_t  peek_serial;  /* identity of the peeked item (see commit) */
	uint32_t  xfer_serial;  /* last serial given to an object */
	uint32_t  st_seq;       /* bumped by every new status frame */
	uint8_t   peek_index;
	uint8_t   peek_frame;
	bool      peek_close_resend; /* the peeked close frame is a RESEND frame */
	/* Slot whose close RESEND frame went last, plus one; 0 = none yet, so
	 * the first alternation starts at slot 0 (the model's
	 * last_close_repair = None). */
	uint8_t   close_rr;
	bool      peek_other_pending;
	/* The last share page sent was a keepalive echo: the next one goes to
	 * a waiting notice, close, status or opening frame (R131). */
	bool      after_echo;

	struct slot slots[SLOT_ARRAY];

	/* Jobs. */
	bool     job_waiting;
	/* The waiting job already failed once and is its own retry (ruling
	 * R83): a second failure leaves the request unanswered. */
	bool     job_retried;
	bool     job_running;
	struct job_req job;
	/* An accepted close's manifest and tail wait for the signature in the
	 * first 63 bytes of the slot's close buffer, where the signed object
	 * (manifest || close_tail || signature, 12.1.11) goes when it is done:
	 * the slot's close transfer is not live until then (CLOSING), and the
	 * R83 retry signs the same stored manifest again. */
	bool     close_waiting[SLOT_ARRAY];
	uint8_t  close_req[SLOT_ARRAY];
	bool     close_running;

	/* Rate limits (12.3.10). */
	uint32_t bucket_milli;
	uint32_t bucket_ms;
	bool     bucket_init;
	bool     have_sig;
	uint32_t sig_ms;
	bool     have_open;
	uint32_t open_ms;
	bool     have_status;
	uint32_t status_ms;
	bool     ka_init[SLOT_ARRAY];
	/* The last re-sent reply posted per slot (12.3.10). */
	bool     have_dup[SLOT_ARRAY];
	uint32_t dup_ms[SLOT_ARRAY];
	uint32_t ka_milli[SLOT_ARRAY];
	uint32_t ka_ms[SLOT_ARRAY];

	/* Something waits on a clock (timers_due()); the worker polls. */
	bool     timers;

	struct radiant_sec_prov_stats stats;
} s;

volatile uint32_t radiant_sec_prov_tx_hint;
volatile uint32_t radiant_sec_prov_timer_hint;
volatile uint32_t radiant_sec_prov_job_hint;
volatile uint32_t radiant_sec_prov_session_hint;

static bool timers_due(void);

/* ── Small helpers ─────────────────────────────────────────────────────── */

static bool done_in_use(uint16_t i)
{
	return (s.done_used[i / 8u] & (1u << (i % 8u))) != 0u;
}

static void done_mark(uint16_t i, bool used)
{
	if (used) {
		s.done_used[i / 8u] |= (uint8_t)(1u << (i % 8u));
	} else {
		s.done_used[i / 8u] &= (uint8_t)~(1u << (i % 8u));
	}
}

static bool after_or_at(uint32_t now, uint32_t then, uint32_t span)
{
	return (uint32_t)(now - then) >= span;
}

static void put_u32le(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static uint32_t get_u32le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

static bool all_zero(const uint8_t *p, size_t n)
{
	uint8_t acc = 0u;

	for (size_t i = 0u; i < n; i++) {
		acc |= p[i];
	}
	return acc == 0u;
}

static uint32_t frames_mask(uint8_t n)
{
	return (n >= 32u) ? 0xFFFFFFFFu : ((1u << n) - 1u);
}

/* Object bytes in frame i: four in frame 0 after the two-byte header, six
 * in every later frame (12.3.5). */
static uint8_t frames_for(uint16_t len)
{
	return (uint8_t)(1u + ((uint32_t)len - 4u + 5u) / 6u);
}

/* The object bytes behind a transfer, and their capacity. */
static uint8_t *xfer_buf(const struct xfer *x, size_t *cap)
{
	if (x == &s.obj) {
		*cap = sizeof(s.obj_buf);
		return s.obj_buf;
	}
	for (uint8_t i = 0u; i < SLOT_ARRAY; i++) {
		if (x == &s.close[i]) {
			*cap = sizeof(s.close_buf[i]);
			return s.close_buf[i];
		}
		if (x == &s.opening[i]) {
			*cap = sizeof(s.opening_buf[i]);
			return s.opening_buf[i];
		}
	}
	*cap = 0u;
	return NULL;
}

/* Drop a transfer and wipe its object bytes. */
static void xfer_wipe(struct xfer *x)
{
	size_t cap;
	uint8_t *b = xfer_buf(x, &cap);

	if (b != NULL) {
		radiant_sec_wipe(b, cap);
	}
	radiant_sec_wipe(x, sizeof(*x));
	if (x == &s.obj) {
		s.obj_have_start = false;
		radiant_sec_wipe(s.obj_start_req, sizeof(s.obj_start_req));
	}
}

void radiant_sec_prov_compress(const uint8_t xy[RADIANT_SEC_PROV_PUB_XY_BYTES],
			       uint8_t out[RADIANT_SEC_PROV_PUB_C_BYTES])
{
	out[0] = (uint8_t)(0x02u | (xy[63] & 1u));
	memcpy(out + 1, xy, 32u);
}

static void slot_wipe_keys(struct slot *sl, bool keep_v2d)
{
	if (sl->have_d2v) {
		radiant_sec_key_destroy(&sl->d2v);
		sl->have_d2v = false;
	}
	if (!keep_v2d && sl->have_v2d) {
		radiant_sec_key_destroy(&sl->v2d);
		sl->have_v2d = false;
	}
	radiant_sec_wipe(sl->open_hash, sizeof(sl->open_hash));
}

static void checkpoint_clear(uint8_t slot)
{
	s.ck_pending[slot] = false;
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_BLE)
	s.ck_full[slot] = false;
#endif
}

static void slot_free(uint8_t i)
{
	struct slot *sl = &s.slots[i];

	slot_wipe_keys(sl, false);
	memset(sl, 0, sizeof(*sl));
	sl->state = RADIANT_SEC_PROV_SLOT_FREE;
	/* An older opening statement for this slot may still be held for
	 * RESEND; it must never move a successor session in the slot to OPEN. */
	if (s.obj.open_slot == i) {
		s.obj.open_slot = 0xFFu;
	}
	checkpoint_clear(i);
	s.ck_wait_start[i] = false;
	s.close_waiting[i] = false;
	/* A close accepted but never signed left its manifest here. */
	radiant_sec_wipe(s.close_buf[i], sizeof(s.close_buf[i]));
	s.ka_init[i] = false;
	s.have_dup[i] = false;
	for (uint8_t q = 0u; q < QUEUE_MAX; q++) {
		if (s.q[q].used && ((s.q[q].page[1] >> 6) & 1u) == (i & 1u)) {
			memset(&s.q[q], 0, sizeof(s.q[q]));
		}
	}
	if (s.close[i].live) {
		xfer_wipe(&s.close[i]);
	}
	if (s.opening[i].live) {
		xfer_wipe(&s.opening[i]);
	}
}

/* ── Reset, boot, serve ────────────────────────────────────────────────── */

void radiant_sec_prov_reset(void)
{
	uint32_t gen = s.generation;

	for (uint8_t i = 0u; i < SLOT_ARRAY; i++) {
		slot_wipe_keys(&s.slots[i], false);
	}
	radiant_sec_wipe(&s, sizeof(s));
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ)
	radiant_sec_prov_lobj_drop();
#endif
	s.generation = gen + 1u;
	radiant_sec_prov_tx_hint = 0u;
	radiant_sec_prov_timer_hint = 0u;
	radiant_sec_prov_job_hint = 0u;
	radiant_sec_prov_session_hint = 0u;
}

int radiant_sec_prov_cert_check(const uint8_t cert[RADIANT_SEC_PROV_CERT_BYTES],
				const uint8_t dev_pub_c[RADIANT_SEC_PROV_PUB_C_BYTES])
{
	const uint8_t *pub;

	if (cert == NULL || dev_pub_c == NULL) {
		return RADIANT_SEC_EINVAL;
	}
	pub = cert + RADIANT_SEC_PROV_CERT_PUB_OFF;
	if (cert[0] != dev_suite()->id) {            /* suite (was "version") */
		return RADIANT_SEC_EINVAL;
	}
	if (cert[1] > 3u) {                          /* assurance level */
		return RADIANT_SEC_EINVAL;
	}
	if (cert[15] == 0u || (cert[15] & 0xF8u) != 0u) { /* permitted set */
		return RADIANT_SEC_EINVAL;
	}
	if (cert[22] < 1u || cert[22] > 4u) {        /* equipment type */
		return RADIANT_SEC_EINVAL;
	}
	if ((cert[22] == 4u && cert[15] != 0x04u) ||
	    (cert[22] != 4u && (cert[15] & 0x04u) != 0u)) {
		return RADIANT_SEC_EINVAL; /* scale class/profile is exclusive */
	}
	if (dev_suite()->id == RADIANT_SEC_PROV_SUITE_P256 &&
	    pub[0] != 0x02u && pub[0] != 0x03u) {
		return RADIANT_SEC_EINVAL;
	}
	if (memcmp(pub, dev_pub_c, dev_suite()->pub_bytes) != 0) {
		return RADIANT_SEC_EBADMAC;
	}
	return RADIANT_SEC_OK;
}

enum radiant_sec_prov_state radiant_sec_prov_boot(const uint8_t *cert,
						  const uint8_t *dev_pub_c,
						  uint32_t boot_counter)
{
	uint8_t pre[RADIANT_SEC_PROV_LABEL_BYTES + RADIANT_SEC_PROV_CERT_SIGNED];
	int rc;

	radiant_sec_prov_reset();
	s.boot_counter = boot_counter;
	s.stmt_ctr = STMT_CTR_FIRST - 1u;

	if (dev_pub_c == NULL) {
		s.state = (cert != NULL) ? RADIANT_SEC_PROV_DISABLED_NO_KEY
					 : RADIANT_SEC_PROV_DISABLED_STORAGE;
		return s.state;
	}
	if (cert == NULL) {
		s.state = RADIANT_SEC_PROV_UNPROVISIONED;
		return s.state;
	}
	rc = radiant_sec_prov_cert_check(cert, dev_pub_c);
	if (rc == RADIANT_SEC_EBADMAC) {
		s.state = RADIANT_SEC_PROV_DISABLED_MISMATCH;
		return s.state;
	}
	if (rc != RADIANT_SEC_OK) {
		s.state = RADIANT_SEC_PROV_DISABLED_BAD_CERT;
		return s.state;
	}

	/* cert_hash = SHA-256(label_cert || cert[0..55]) (12.1.1): over the
	 * signed bytes, never the signature. */
	radiant_sec_prov_label_suite(RADIANT_SEC_PROV_LABEL_CERT, dev_suite()->id, pre);
	memcpy(pre + RADIANT_SEC_PROV_LABEL_BYTES, cert, RADIANT_SEC_PROV_CERT_SIGNED);
	rc = radiant_sec_prov_crypto_sha256(pre, sizeof(pre), s.cert_hash);
	if (rc != RADIANT_SEC_OK) {
		s.state = RADIANT_SEC_PROV_DISABLED_CRYPTO;
		return s.state;
	}
	memcpy(s.cert, cert, RADIANT_SEC_PROV_CERT_BYTES);
	s.have_cert = true;
	s.state = RADIANT_SEC_PROV_ACTIVE;
	return s.state;
}

void radiant_sec_prov_disable(enum radiant_sec_prov_state why)
{
	uint32_t boot = s.boot_counter;

	radiant_sec_prov_reset();
	s.boot_counter = boot;
	s.state = radiant_sec_prov_state_is_disabled(why)
			  ? why : RADIANT_SEC_PROV_DISABLED_STORAGE;
}

enum radiant_sec_prov_state radiant_sec_prov_state(void)
{
	return s.state;
}

/* The certificate's permitted-profile bit for a device type (12.1.4);
 * 0 for a type v1 does not define. */
static uint8_t permitted_bit(uint8_t devtype)
{
	switch (devtype) {
	case 0x0Bu: return 0x01u;
	case 0x11u: return 0x02u;
	case 0x77u: return 0x04u;
	default:    return 0u;
	}
}

/* Cheap sanity checks on a manifest before anything is signed over it
 * (12.1.4, 12.1.5): its class is the certificate's equipment type, and a
 * sibling channel ID, when non-zero, names a device type the certificate
 * permits other than the serving one (pairing bit clear, as every
 * channel_id, 12.1.1). A verifier rejects a statement that fails either, so
 * signing it would spend a signature and a counter value for nothing. */
static bool manifest_sane(const uint8_t man[RADIANT_SEC_PROV_MANIFEST_BYTES])
{
	const uint8_t *sib = man + RADIANT_SEC_PROV_MAN_SIBLING;
	uint8_t bit;

	if (man[RADIANT_SEC_PROV_MAN_CLASS] != s.cert[22]) {
		return false;
	}
	if (all_zero(sib, RADIANT_SEC_PROV_CHANNEL_ID_BYTES)) {
		return true;
	}
	bit = permitted_bit(sib[2]);
	return bit != 0u && (s.cert[15] & bit) != 0u && sib[2] != s.cfg.channel_id[2];
}

int radiant_sec_prov_serve(const struct radiant_sec_prov_serve_cfg *cfg)
{
	uint8_t devtype;
	uint8_t bit;

	if (cfg == NULL || cfg->floor_t > 3u || cfg->budget16 == 0u) {
		return RADIANT_SEC_EINVAL;
	}
	if (s.state != RADIANT_SEC_PROV_ACTIVE) {
		return RADIANT_SEC_ESTATE;
	}
	devtype = cfg->channel_id[2] & 0x7Fu;
	bit = permitted_bit(devtype);
	if (bit == 0u || (s.cert[15] & bit) == 0u) {
		return RADIANT_SEC_EINVAL;
	}
	if ((devtype == 0x77u) != (s.cert[22] == 4u)) {
		return RADIANT_SEC_EINVAL;
	}
	s.cfg = *cfg;
	s.cfg.channel_id[2] = devtype;
	/* The weight-scale carriage has no session pages by definition; keep
	 * that invariant even when a caller forgets the transport flag. */
	s.cfg.no_sessions = cfg->no_sessions || devtype == 0x77u;
	s.serving = true;
	return RADIANT_SEC_OK;
}

void radiant_sec_prov_unserve(void)
{
	enum radiant_sec_prov_state st = s.state;
	uint32_t boot = s.boot_counter;
	uint32_t ctr = s.stmt_ctr;
	uint8_t cert[RADIANT_SEC_PROV_CERT_BYTES];
	uint8_t hash[RADIANT_SEC_PROV_HASH_BYTES];
	bool have = s.have_cert;
	struct radiant_sec_prov_stats stats = s.stats;
	bool hs = s.have_sig, ho = s.have_open;
	uint32_t ts = s.sig_ms, to = s.open_ms;
	uint8_t toggle = s.next_toggle;

	/* Nothing queued or held for one channel may go out (or be signed)
	 * under another's ID: everything but the identity and the counters is
	 * dropped, and a job in flight is refused at its finish. */
	memcpy(cert, s.cert, sizeof(cert));
	memcpy(hash, s.cert_hash, sizeof(hash));
	radiant_sec_prov_reset();
	s.state = st;
	s.boot_counter = boot;
	s.stmt_ctr = ctr;
	s.have_cert = have;
	memcpy(s.cert, cert, sizeof(cert));
	memcpy(s.cert_hash, hash, sizeof(hash));
	s.stats = stats;
	s.have_sig = hs;
	s.sig_ms = ts;
	s.have_open = ho;
	s.open_ms = to;
	/* One toggle sequence per boot (12.3.5): a verifier that held an
	 * object from before must never see the next object reuse its
	 * toggle. */
	s.next_toggle = toggle;
	radiant_sec_wipe(cert, sizeof(cert));
	/* The kept rate stamps are on a clock; the worker is not woken for
	 * them (they only need clearing before a 49.7-day wrap, which any
	 * later frame or poll does first). */
	s.timers = timers_due();
	radiant_sec_prov_timer_hint = s.timers ? 1u : 0u;
}

bool radiant_sec_prov_serving(void)
{
	return s.serving && s.state == RADIANT_SEC_PROV_ACTIVE;
}

void radiant_sec_prov_serve_params(uint8_t *floor_t, uint8_t *budget16)
{
	bool on = radiant_sec_prov_serving();

	if (floor_t != NULL) {
		*floor_t = on ? s.cfg.floor_t : 0u;
	}
	if (budget16 != NULL) {
		*budget16 = on ? s.cfg.budget16 : 0u;
	}
}

/* ── Rate limits (12.3.10) ─────────────────────────────────────────────── */

/* Take `n` request-frame tokens, all or none. */
static bool bucket_take_n(uint32_t now, uint32_t n)
{
	const uint32_t cap = (uint32_t)CONFIG_RADIANT_SEC_PROVENANCE_REQ_BURST * 1000u;

	if (!s.bucket_init) {
		s.bucket_init = true;
		s.bucket_milli = cap;
		s.bucket_ms = now;
	} else {
		uint32_t dt = now - s.bucket_ms;
		uint64_t add = (uint64_t)dt * CONFIG_RADIANT_SEC_PROVENANCE_REQ_REFILL;

		s.bucket_ms = now;
		if (add >= cap || s.bucket_milli + add >= cap) {
			s.bucket_milli = cap;
		} else {
			s.bucket_milli += (uint32_t)add;
		}
	}
	if (s.bucket_milli < n * 1000u) {
		s.stats.frames_dropped++;
		return false;
	}
	s.bucket_milli -= n * 1000u;
	return true;
}

static bool bucket_take(uint32_t now)
{
	return bucket_take_n(now, 1u);
}

/* Seconds until an interval limit allows again (0 = allowed now). */
static uint32_t limit_wait_s(bool have, uint32_t then, uint32_t now, uint32_t interval_s)
{
	uint32_t span = interval_s * 1000u;
	uint32_t el;
	uint32_t left;

	if (!have || interval_s == 0u) {
		return 0u;
	}
	el = now - then;
	if (el >= span) {
		return 0u;
	}
	left = (span - el + 999u) / 1000u;
	return (left > 255u) ? 255u : left;
}

/* ── Status frames (12.3.5) ────────────────────────────────────────────── */

static void status(uint32_t now, uint8_t st, uint8_t req, uint8_t detail)
{
	/* One status buffer (ruling R56). The limit counts statuses posted to
	 * it (12.3.10 as amended, 8f713151): a request that would post within
	 * the interval of the last posted one gets none, and one exactly the
	 * interval after it is allowed (R60). A status posted after that
	 * replaces one still waiting in the buffer. */
	if (s.have_status &&
	    !after_or_at(now, s.status_ms,
			 (uint32_t)CONFIG_RADIANT_SEC_PROVENANCE_STATUS_INTERVAL_S * 1000u)) {
		/* Over the status limit: the request is ignored, unanswered. */
		s.stats.status_suppressed++;
		return;
	}
	s.have_status = true;
	s.status_ms = now;
	memset(s.st_frame, 0, sizeof(s.st_frame));
	s.st_frame[0] = RADIANT_SEC_PROV_PAGE_FRAME;
	s.st_frame[1] = (uint8_t)(RADIANT_SEC_PROV_KIND_STATUS << 6);
	s.st_frame[2] = st;
	s.st_frame[3] = req;
	s.st_frame[4] = detail;
	s.st_pending = true;
	s.st_seq++;
}

/* ── Transfers ─────────────────────────────────────────────────────────── */

static bool xfer_sending(const struct xfer *x)
{
	return x->live && x->first_pass != 0u;
}

/* SENDING (12.3.6): an object's first pass is running, or one is being
 * signed (a suspended object counts: it still has first-pass frames). New
 * requests get BUSY. */
static bool device_sending(void)
{
	if (xfer_sending(&s.obj) || s.job_waiting || s.job_running) {
		return true;
	}
	for (uint8_t i = 0u; i < SLOT_ARRAY; i++) {
		if (xfer_sending(&s.close[i]) || s.close_waiting[i] ||
		    xfer_sending(&s.opening[i])) {
			return true;
		}
	}
	return false;
}

static bool xfer_start(struct xfer *x, uint32_t now, uint8_t kind, uint8_t subtype,
		       const uint8_t *data, uint16_t len)
{
	size_t cap;
	uint8_t *b;

	xfer_wipe(x);
	b = xfer_buf(x, &cap);
	if (b == NULL || len < 4u || len > cap || len > RADIANT_SEC_PROV_OBJ_MAX_BYTES) {
		/* Never: every caller passes its own kind's fixed length. */
		s.stats.job_failures++;
		return false;
	}
	x->live = true;
	x->kind = kind;
	x->subtype = subtype;
	x->toggle = s.next_toggle;
	s.next_toggle ^= 1u;
	x->len = len;
	x->nframes = frames_for(len);
	x->first_pass = frames_mask(x->nframes);
	x->pending = x->first_pass;
	x->created_ms = now;
	x->open_slot = 0xFFu;
	x->serial = ++s.xfer_serial;
	if (x->serial == 0u) {
		x->serial = ++s.xfer_serial;
	}
	memcpy(b, data, len);
	s.stats.objects_started++;
	return true;
}

static void xfer_frame(const struct xfer *x, uint8_t idx, uint8_t out[8])
{
	size_t cap;
	const uint8_t *b = xfer_buf(x, &cap);
	size_t off;
	size_t n;

	memset(out, 0, 8u);
	out[0] = RADIANT_SEC_PROV_PAGE_FRAME;
	out[1] = (uint8_t)((x->kind << 6) | (x->toggle << 5) | (idx & 0x1Fu));
	if (idx == 0u) {
		out[2] = (uint8_t)x->len; /* <= 190: xfer_start() */
		out[3] = x->subtype;
		memcpy(out + 4, b, 4u);
		return;
	}
	off = 4u + 6u * ((size_t)idx - 1u);
	n = (off + 6u <= x->len) ? 6u : (size_t)x->len - off;
	memcpy(out + 2, b + off, n);
}

static int8_t lowest_bit(uint32_t m)
{
	for (uint8_t i = 0u; i < 32u; i++) {
		if ((m & (1u << i)) != 0u) {
			return (int8_t)i;
		}
	}
	return -1;
}

/* The next frame of an object: its first pass's unsent frames first, in
 * index order, then RESEND frames (12.3.5, ruling R45). A RESEND never
 * delays a first pass. */
static uint8_t next_frame(const struct xfer *x)
{
	return (uint8_t)lowest_bit((x->first_pass != 0u) ? x->first_pass : x->pending);
}

static void housekeeping(uint32_t now)
{
	const uint32_t hold = (uint32_t)CONFIG_RADIANT_SEC_PROVENANCE_HOLD_S * 1000u;

	if (s.ra_open && after_or_at(now, s.ra_ms, RADIANT_SEC_PROV_PARTIAL_MS)) {
		s.ra_open = false;
		radiant_sec_wipe(s.ra_buf, sizeof(s.ra_buf));
		s.stats.partial_timeouts++;
	}
	for (uint16_t i = 0u; i < DONE_MAX; i++) {
		if (done_in_use(i) &&
		    after_or_at(now, s.done_ms[i], RADIANT_SEC_PROV_DONE_IGNORE_MS)) {
			done_mark(i, false);
		}
	}
	/* HOLDING ends 30 s after the last emitted frame, hard cap 5 min from
	 * the first (12.3.6). */
	if (s.obj.live && s.obj.first_pass == 0u && s.obj.emitted &&
	    (after_or_at(now, s.obj.last_ms, hold) ||
	     after_or_at(now, s.obj.first_ms, RADIANT_SEC_PROV_HOLD_CAP_MS))) {
		xfer_wipe(&s.obj);
		s.stats.holds_expired++;
	}
	/* A slot's opening statement is held like the shared object (30 s
	 * after its last frame, 5 min cap); the session stays open. */
	for (uint8_t i = 0u; i < SLOT_ARRAY; i++) {
		struct xfer *o = &s.opening[i];

		if (o->live && o->first_pass == 0u && o->emitted &&
		    (after_or_at(now, o->last_ms, hold) ||
		     after_or_at(now, o->first_ms, RADIANT_SEC_PROV_HOLD_CAP_MS))) {
			xfer_wipe(o);
			s.stats.holds_expired++;
		}
	}
	/* Rate-limit stamps far in the past are cleared, so a 32-bit clock
	 * wrap (49.7 days without a look) cannot revive an old one. */
	if (s.have_sig && after_or_at(now, s.sig_ms,
				      (uint32_t)CONFIG_RADIANT_SEC_PROVENANCE_SIG_INTERVAL_S * 1000u)) {
		s.have_sig = false;
	}
	if (s.have_open && after_or_at(now, s.open_ms,
				       (uint32_t)CONFIG_RADIANT_SEC_PROVENANCE_OPEN_INTERVAL_S * 1000u)) {
		s.have_open = false;
	}
	if (s.have_status &&
	    after_or_at(now, s.status_ms,
			(uint32_t)CONFIG_RADIANT_SEC_PROVENANCE_STATUS_INTERVAL_S * 1000u)) {
		s.have_status = false;
	}
	/* A slot's close is held for 5 min; then the slot is free. */
	for (uint8_t i = 0u; i < SLOT_ARRAY; i++) {
		if (s.slots[i].state == RADIANT_SEC_PROV_SLOT_HELD &&
		    s.close[i].live && s.close[i].first_pass == 0u &&
		    after_or_at(now, s.close[i].created_ms, RADIANT_SEC_PROV_CLOSE_HOLD_MS)) {
			/* The instant the hold ended, not when this pass ran. */
			uint32_t expiry = s.close[i].created_ms + RADIANT_SEC_PROV_CLOSE_HOLD_MS;

			slot_free(i);
			/* The session layer drops its n_last for the slot. */
			radiant_sec_prov_port_close_expired(i, expiry);
		}
	}
	/* The session layer's clocked part: its latch work, the idle timeout,
	 * the lifetime and terminal notices (package 7a). */
	radiant_sec_prov_port_session_poll(now);
}

/* ── Session pages (12.3.7, 12.3.8) ────────────────────────────────────── */

static int queue_put(uint8_t cls, const uint8_t page[RADIANT_SEC_PROV_PAGE_BYTES],
		     uint8_t copies)
{
	int8_t free_i = -1;
	int8_t dup_i = -1;

	for (uint8_t i = 0u; i < QUEUE_MAX; i++) {
		if (!s.q[i].used) {
			if (free_i < 0) {
				free_i = (int8_t)i;
			}
		} else if (s.q[i].cls == RADIANT_SEC_PROV_CLASS_DUP_REPLY &&
			   (dup_i < 0 || (int32_t)(s.q[i].seq - s.q[(uint8_t)dup_i].seq) < 0)) {
			dup_i = (int8_t)i;
		}
	}
	if (free_i < 0 && cls != RADIANT_SEC_PROV_CLASS_DUP_REPLY && dup_i >= 0) {
		/* Full: a higher class takes a re-sent reply's place (12.3.8
		 * ranks those last; a duplicate's sender can repeat it). */
		memset(&s.q[(uint8_t)dup_i], 0, sizeof(s.q[0]));
		s.stats.dup_reply_evicted++;
		free_i = dup_i;
	}
	if (free_i < 0) {
		return RADIANT_SEC_EAGAIN;
	}
	s.q[(uint8_t)free_i].used = true;
	s.q[(uint8_t)free_i].cls = cls;
	s.q[(uint8_t)free_i].copies = copies;
	s.q[(uint8_t)free_i].seq = ++s.q_seq;
	memcpy(s.q[(uint8_t)free_i].page, page, RADIANT_SEC_PROV_PAGE_BYTES);
	radiant_sec_prov_tx_hint = 1u;
	return RADIANT_SEC_OK;
}

int radiant_sec_prov_page_post(enum radiant_sec_prov_page_class cls,
			       const uint8_t page[RADIANT_SEC_PROV_PAGE_BYTES],
			       uint8_t copies)
{
	/* Re-sent replies go through radiant_sec_prov_dup_reply_post(), which
	 * enforces their limit. */
	if (page == NULL || copies == 0u || page[0] != RADIANT_SEC_PROV_PAGE_SESSION ||
	    (unsigned)cls >= (unsigned)RADIANT_SEC_PROV_CLASS_DUP_REPLY) {
		return RADIANT_SEC_EINVAL;
	}
	return queue_put((uint8_t)cls, page, copies);
}

int radiant_sec_prov_state_notice_post(uint8_t slot,
				       const uint8_t page[RADIANT_SEC_PROV_PAGE_BYTES],
				       uint8_t copies)
{
	/* A notice (byte [1] bit 7) of type 0 (bits 5..4) naming this slot. */
	if (page == NULL || slot >= NSLOT || page[0] != RADIANT_SEC_PROV_PAGE_SESSION ||
	    (page[1] & 0x80u) == 0u || ((page[1] >> 4) & 0x03u) != 0u ||
	    ((page[1] >> 6) & 1u) != (slot & 1u)) {
		return RADIANT_SEC_EINVAL;
	}
	/* R76: one queued state notice per session. The older one's copies
	 * still queued are dropped; the new one gets all of its own. */
	for (uint8_t i = 0u; i < QUEUE_MAX; i++) {
		if (s.q[i].used && s.q[i].cls == RADIANT_SEC_PROV_CLASS_NOTICE &&
		    (s.q[i].page[1] & 0xF0u) == (page[1] & 0xF0u)) {
			memset(&s.q[i], 0, sizeof(s.q[i]));
		}
	}
	return radiant_sec_prov_page_post(RADIANT_SEC_PROV_CLASS_NOTICE, page, copies);
}

/* A notice of `type` naming `slot`, of which a slot holds one queued: the
 * slot's older one marked `mark`, if any of its copies is still queued, is
 * dropped first, and the new one gets all of its own (R131, R144). */
static int newest_post(uint8_t slot, const uint8_t page[RADIANT_SEC_PROV_PAGE_BYTES],
		       uint8_t copies, uint8_t type, uint8_t cls, uint8_t mark)
{
	int rc;

	/* A notice (byte [1] bit 7) of `type` (bits 5..4) naming this slot. */
	if (page == NULL || slot >= NSLOT || page[0] != RADIANT_SEC_PROV_PAGE_SESSION ||
	    (page[1] & 0x80u) == 0u || ((page[1] >> 4) & 0x03u) != type ||
	    ((page[1] >> 6) & 1u) != (slot & 1u)) {
		return RADIANT_SEC_EINVAL;
	}
	for (uint8_t i = 0u; i < QUEUE_MAX; i++) {
		if (s.q[i].used && (s.q[i].mark & mark) != 0u &&
		    ((s.q[i].page[1] >> 6) & 1u) == (slot & 1u)) {
			memset(&s.q[i], 0, sizeof(s.q[i]));
		}
	}
	rc = radiant_sec_prov_page_post((enum radiant_sec_prov_page_class)cls, page, copies);
	if (rc == RADIANT_SEC_OK) {
		for (uint8_t i = 0u; i < QUEUE_MAX; i++) {
			if (s.q[i].used && s.q[i].seq == s.q_seq) {
				s.q[i].mark = mark;
			}
		}
	}
	return rc;
}

int radiant_sec_prov_echo_post(uint8_t slot, const uint8_t page[RADIANT_SEC_PROV_PAGE_BYTES],
			       uint8_t copies)
{
	return newest_post(slot, page, copies, 2u, RADIANT_SEC_PROV_CLASS_ECHO_FINAL, MARK_KA);
}

int radiant_sec_prov_tchange_post(uint8_t slot, const uint8_t page[RADIANT_SEC_PROV_PAGE_BYTES],
				  uint8_t copies)
{
	return newest_post(slot, page, copies, 1u, RADIANT_SEC_PROV_CLASS_NOTICE, MARK_TCH);
}

int radiant_sec_prov_dup_reply_post(uint32_t now_ms, uint8_t slot,
				    const uint8_t pages[][RADIANT_SEC_PROV_PAGE_BYTES],
				    uint8_t npages, uint8_t copies)
{
	const uint32_t iv = (uint32_t)CONFIG_RADIANT_SEC_PROVENANCE_DUP_REPLY_S * 1000u;
	uint8_t room = 0u;

	if (pages == NULL || npages == 0u || npages > 2u || copies == 0u || slot >= NSLOT) {
		return RADIANT_SEC_EINVAL;
	}
	for (uint8_t k = 0u; k < npages; k++) {
		if (pages[k][0] != RADIANT_SEC_PROV_PAGE_SESSION ||
		    ((pages[k][1] >> 6) & 1u) != (slot & 1u)) {
			return RADIANT_SEC_EINVAL;
		}
	}
	/* One reply - a duplicate close's echo and final page, or one stored
	 * page - is one charge: at most one per DUP_REPLY_S per slot
	 * (12.3.10); one exactly the interval after the last is allowed (R60). */
	if (s.have_dup[slot] && !after_or_at(now_ms, s.dup_ms[slot], iv)) {
		s.stats.dup_reply_refused++;
		return RADIANT_SEC_PROV_ELIMIT;
	}
	/* Room for the whole reply: free entries plus the slot's own queued
	 * reply, which the new one replaces. Checked first, so a reply that
	 * does not fit changes nothing and charges nothing. */
	for (uint8_t i = 0u; i < QUEUE_MAX; i++) {
		if (!s.q[i].used ||
		    (s.q[i].cls == RADIANT_SEC_PROV_CLASS_DUP_REPLY &&
		     ((s.q[i].page[1] >> 6) & 1u) == (slot & 1u))) {
			room++;
		}
	}
	if (room < npages) {
		return RADIANT_SEC_EAGAIN;
	}
	/* One queued reply per slot: a newer one replaces all of the older. */
	for (uint8_t i = 0u; i < QUEUE_MAX; i++) {
		if (s.q[i].used && s.q[i].cls == RADIANT_SEC_PROV_CLASS_DUP_REPLY &&
		    ((s.q[i].page[1] >> 6) & 1u) == (slot & 1u)) {
			memset(&s.q[i], 0, sizeof(s.q[i]));
		}
	}
	for (uint8_t k = 0u; k < npages; k++) {
		(void)queue_put(RADIANT_SEC_PROV_CLASS_DUP_REPLY, pages[k], copies);
	}
	s.have_dup[slot] = true;
	s.dup_ms[slot] = now_ms;
	return RADIANT_SEC_OK;
}

int radiant_sec_prov_start_notice_post(uint8_t slot,
				       const uint8_t page[RADIANT_SEC_PROV_PAGE_BYTES],
				       uint8_t copies)
{
	int rc;

	/* A notice (byte [1] bit 7) of type 1 (bits 5..4) naming this slot
	 * (bit 6), for an OPEN slot whose checkpoints are still held back. */
	if (page == NULL || slot >= NSLOT || (page[1] & 0x80u) == 0u ||
	    ((page[1] >> 4) & 0x03u) != 1u || ((page[1] >> 6) & 1u) != (slot & 1u)) {
		return RADIANT_SEC_EINVAL;
	}
	if (s.slots[slot].state != RADIANT_SEC_PROV_SLOT_OPEN || !s.ck_wait_start[slot]) {
		return RADIANT_SEC_ESTATE;
	}
	rc = radiant_sec_prov_page_post(RADIANT_SEC_PROV_CLASS_NOTICE, page, copies);
	if (rc == RADIANT_SEC_OK) {
		for (uint8_t i = 0u; i < QUEUE_MAX; i++) {
			if (s.q[i].used && s.q[i].seq == s.q_seq) {
				s.q[i].mark = MARK_START;
			}
		}
	}
	return rc;
}

int radiant_sec_prov_checkpoint_post(uint8_t slot,
				     const uint8_t page[RADIANT_SEC_PROV_PAGE_BYTES])
{
	if (page == NULL || slot >= NSLOT) {
		return RADIANT_SEC_EINVAL;
	}
	/* Only an OPEN slot has checkpoints: none during the opening
	 * statement's first pass (12.3.6), none after the session ends. */
	if (s.slots[slot].state != RADIANT_SEC_PROV_SLOT_OPEN) {
		return RADIANT_SEC_ESTATE;
	}
	memcpy(s.ck[slot], page, RADIANT_SEC_PROV_PAGE_BYTES);
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_BLE)
	s.ck_full[slot] = false;
#endif
	s.ck_pending[slot] = true;
	s.ck_seq[slot] = ++s.q_seq;
	radiant_sec_prov_tx_hint = 1u;
	return RADIANT_SEC_OK;
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_BLE)
int radiant_sec_prov_ble_checkpoint_post(
	uint8_t slot, const uint8_t page[RADIANT_SEC_PROV_PAGE_BYTES],
	const uint8_t full[RADIANT_SEC_PROV_BLE_CHECKPOINT_BYTES])
{
	if (full == NULL || full[0] != 1u || full[1] != slot) {
		return RADIANT_SEC_EINVAL;
	}
	int rc = radiant_sec_prov_checkpoint_post(slot, page);

	if (rc == RADIANT_SEC_OK) {
		memcpy(s.ck_ble[slot], full, sizeof(s.ck_ble[slot]));
		s.ck_full[slot] = true;
	}
	return rc;
}
#endif

/* The oldest queued page of `cls`, by the sequence of its last emission,
 * so repeated copies interleave with other pages of the class. */
static int8_t queue_pick(uint8_t cls)
{
	int8_t best = -1;

	for (uint8_t i = 0u; i < QUEUE_MAX; i++) {
		if (s.q[i].used && s.q[i].cls == cls &&
		    (best < 0 || (int32_t)(s.q[i].seq - s.q[(uint8_t)best].seq) < 0)) {
			best = (int8_t)i;
		}
	}
	return best;
}

/* Closes, the status frame, the opening statements and, with `shared`, the
 * shared object. */
static bool pick_transfer(bool shared)
{
	struct xfer *best = NULL;
	uint8_t best_i = 0u;

	/* Closes first. A close pre-empts an object being sent (which resumes
	 * from its next unsent frame, 12.3.6). Closes in their first pass go in
	 * the order they were accepted, and before any RESEND frame of the
	 * other slot's close; when only RESEND frames wait, the two held closes
	 * take turns, one frame each (ruling R46). */
	for (uint8_t i = 0u; i < SLOT_ARRAY; i++) {
		struct xfer *c = &s.close[i];

		if (c->live && c->first_pass != 0u &&
		    (best == NULL || (int32_t)(c->order - best->order) < 0)) {
			best = c;
			best_i = i;
		}
	}
	s.peek_close_resend = false;
	if (best == NULL) {
		for (uint8_t k = 1u; k <= SLOT_ARRAY; k++) {
			/* close_rr is the last slot + 1 (0 = none), so this
			 * starts at the slot after the last one, slot 0 first. */
			uint8_t i = (uint8_t)((s.close_rr + k - 1u) % SLOT_ARRAY);

			if (s.close[i].live && s.close[i].pending != 0u) {
				best = &s.close[i];
				best_i = i;
				s.peek_close_resend = true;
				break;
			}
		}
	}
	if (best != NULL) {
		s.peek_kind = PICK_CLOSE;
		s.peek_index = best_i;
		s.peek_frame = next_frame(best);
		return true;
	}
	/* Status frames after closes (a junk request every 2 s cannot take a
	 * close's slot), before the shared object. */
	if (s.st_pending) {
		s.peek_kind = PICK_STATUS;
		return true;
	}
	/* Then the slots' opening statements, oldest first. */
	best = NULL;
	for (uint8_t i = 0u; i < SLOT_ARRAY; i++) {
		struct xfer *o = &s.opening[i];

		if (o->live && o->pending != 0u &&
		    (best == NULL || (int32_t)(o->order - best->order) < 0)) {
			best = o;
			best_i = i;
		}
	}
	if (best != NULL) {
		s.peek_kind = PICK_OPENING;
		s.peek_index = best_i;
		s.peek_frame = next_frame(best);
		return true;
	}
	if (shared && s.obj.live && s.obj.pending != 0u) {
		s.peek_kind = PICK_XFER;
		s.peek_frame = next_frame(&s.obj);
		return true;
	}
	return false;
}

static bool pick_other(void)
{
	int8_t q = -1;

	if (s.after_echo) {
		/* R131: after a keepalive echo, a waiting notice, close, status
		 * or opening frame goes before the echoes and finals. */
		q = queue_pick(RADIANT_SEC_PROV_CLASS_NOTICE);
		if (q < 0 && pick_transfer(false)) {
			return true;
		}
	}
	if (q < 0) {
		q = queue_pick(RADIANT_SEC_PROV_CLASS_ECHO_FINAL);
	}
	if (q < 0) {
		q = queue_pick(RADIANT_SEC_PROV_CLASS_NOTICE);
	}
	if (q >= 0) {
		s.peek_kind = PICK_QUEUE;
		s.peek_index = (uint8_t)q;
		return true;
	}
	if (pick_transfer(true)) {
		return true;
	}
	q = queue_pick(RADIANT_SEC_PROV_CLASS_DUP_REPLY);
	if (q >= 0) {
		s.peek_kind = PICK_QUEUE;
		s.peek_index = (uint8_t)q;
		return true;
	}
	return false;
}

static int8_t ck_pick(void)
{
	int8_t best = -1;

	for (uint8_t i = 0u; i < SLOT_ARRAY; i++) {
		if (s.ck_pending[i] && !s.ck_wait_start[i] &&
		    (best < 0 || (int32_t)(s.ck_seq[i] - s.ck_seq[(uint8_t)best]) < 0)) {
			best = (int8_t)i;
		}
	}
	return best;
}

/* Is anything waiting on a clock (a partial request, the ignore list, a
 * held object, a held close, a rate stamp)? Housekeeping must then run
 * without a received frame or a slot claim, so the port's worker polls it
 * while this is true; on the edge that sets it, the worker is woken. */
static bool timers_due(void)
{
	bool due = s.ra_open || s.obj.live || s.have_sig || s.have_open || s.have_status;

	for (uint16_t i = 0u; !due && i < sizeof(s.done_used); i++) {
		due = s.done_used[i] != 0u;
	}
	/* Any slot in use: a session's idle timeout and lifetime, a held
	 * close's hold, a terminal notice still going out (package 7a's
	 * session poll). None with no verifier. */
	for (uint8_t i = 0u; !due && i < SLOT_ARRAY; i++) {
		due = s.opening[i].live || s.slots[i].state != RADIANT_SEC_PROV_SLOT_FREE;
	}
	return due;
}

static void timers_update(void)
{
	bool due = timers_due();

	if (due && !s.timers) {
		radiant_sec_prov_port_job_signal();
	}
	s.timers = due;
	radiant_sec_prov_timer_hint = due ? 1u : 0u;
}

static void update_hint(void)
{
	bool any = s.st_pending || (s.obj.live && s.obj.pending != 0u) ||
		   radiant_sec_prov_session_hint != 0u;

	for (uint8_t i = 0u; !any && i < SLOT_ARRAY; i++) {
		any = s.ck_pending[i] ||
		      (s.close[i].live && s.close[i].pending != 0u) ||
		      (s.opening[i].live && s.opening[i].pending != 0u);
	}
	for (uint8_t i = 0u; !any && i < QUEUE_MAX; i++) {
		any = s.q[i].used;
	}
	radiant_sec_prov_tx_hint = any ? 1u : 0u;
	if (!any && radiant_sec_prov_session_hint != 0u) {
		/* The latch side sets the session hint, then the tx hint, with
		 * no lock: one set between the read above and the store would
		 * be lost, so the session hint is read again after it. */
		radiant_sec_prov_tx_hint = 1u;
	}
	radiant_sec_prov_job_hint = radiant_sec_prov_job_ready() ? 1u : 0u;
	timers_update();
}

bool radiant_sec_prov_tx_peek(uint32_t now_ms, uint8_t out[RADIANT_SEC_PROV_PAGE_BYTES])
{
	int8_t ck;
	bool other;

	s.peek_kind = PICK_NONE;
	if (out == NULL) {
		return false;
	}
	housekeeping(now_ms);
	ck = ck_pick();
	other = pick_other();
	s.peek_other_pending = other;
	/* Checkpoints first, but while anything else is pending it gets at
	 * least one provenance slot in three (12.3.8). */
	if (ck >= 0 && (!other || s.ck_run < 2u)) {
		s.peek_kind = PICK_CKPT;
		s.peek_index = (uint8_t)ck;
	}
	switch (s.peek_kind) {
	case PICK_STATUS:
		memcpy(out, s.st_frame, RADIANT_SEC_PROV_PAGE_BYTES);
		break;
	case PICK_CKPT:
		memcpy(out, s.ck[s.peek_index], RADIANT_SEC_PROV_PAGE_BYTES);
		break;
	case PICK_QUEUE:
		memcpy(out, s.q[s.peek_index].page, RADIANT_SEC_PROV_PAGE_BYTES);
		break;
	case PICK_XFER:
		xfer_frame(&s.obj, s.peek_frame, out);
		break;
	case PICK_CLOSE:
		xfer_frame(&s.close[s.peek_index], s.peek_frame, out);
		break;
	case PICK_OPENING:
		xfer_frame(&s.opening[s.peek_index], s.peek_frame, out);
		break;
	default:
		update_hint();
		return false;
	}
	switch (s.peek_kind) {
	case PICK_STATUS: s.peek_serial = s.st_seq; break;
	case PICK_CKPT:   s.peek_serial = s.ck_seq[s.peek_index]; break;
	case PICK_QUEUE:  s.peek_serial = s.q[s.peek_index].seq; break;
	case PICK_XFER:   s.peek_serial = s.obj.serial; break;
	case PICK_OPENING: s.peek_serial = s.opening[s.peek_index].serial; break;
	default:          s.peek_serial = s.close[s.peek_index].serial; break;
	}
	return true;
}

static void xfer_emitted(struct xfer *x, uint8_t idx, uint32_t now)
{
	uint32_t bit = 1u << idx;

	x->pending &= ~bit;
	x->first_pass &= ~bit;
	if (!x->emitted) {
		x->emitted = true;
		x->first_ms = now;
	}
	x->last_ms = now;
}

static bool xfer_peek_valid(const struct xfer *x)
{
	return x->live && x->serial == s.peek_serial &&
	       (x->pending & (1u << s.peek_frame)) != 0u;
}

static bool peek_still_valid(void)
{
	switch (s.peek_kind) {
	case PICK_STATUS:
		return s.st_pending && s.st_seq == s.peek_serial;
	case PICK_CKPT:
		return s.ck_pending[s.peek_index] && s.ck_seq[s.peek_index] == s.peek_serial;
	case PICK_QUEUE:
		return s.q[s.peek_index].used && s.q[s.peek_index].seq == s.peek_serial;
	case PICK_XFER:
		return xfer_peek_valid(&s.obj);
	case PICK_CLOSE:
		return xfer_peek_valid(&s.close[s.peek_index]);
	case PICK_OPENING:
		return xfer_peek_valid(&s.opening[s.peek_index]);
	default:
		return true;
	}
}

void radiant_sec_prov_tx_commit(uint32_t now_ms)
{
	bool echo = false;

	if (!peek_still_valid()) {
		/* The peeked item was dropped or replaced between the claim and
		 * its transmission (an object pre-empted or re-published, a
		 * checkpoint superseded, a status frame replaced): account
		 * nothing. Only a change to THAT item voids the commit, so other
		 * traffic - a junk frame every slot - cannot stall a transfer. */
		s.peek_kind = PICK_NONE;
		return;
	}
	switch (s.peek_kind) {
	case PICK_STATUS:
		s.st_pending = false;
		s.stats.status_sent++;
		break;
	case PICK_CKPT:
		checkpoint_clear(s.peek_index);
		break;
	case PICK_QUEUE: {
		struct qpage *q = &s.q[s.peek_index];

		if ((q->mark & MARK_START) != 0u) {
			/* The start notice's first copy is out: the slot's
			 * checkpoints may follow (12.3.6). */
			q->mark = 0u;
			s.ck_wait_start[(q->page[1] >> 6) & 1u] = false;
		}
		echo = (q->mark & MARK_KA) != 0u;
		if (q->copies > 1u) {
			q->copies--;
			q->seq = ++s.q_seq;
		} else {
			memset(q, 0, sizeof(*q));
		}
		break;
	}
	case PICK_XFER:
		xfer_emitted(&s.obj, s.peek_frame, now_ms);
		break;
	case PICK_OPENING: {
		struct xfer *o = &s.opening[s.peek_index];

		xfer_emitted(o, s.peek_frame, now_ms);
		if (o->first_pass == 0u &&
		    s.slots[s.peek_index].state == RADIANT_SEC_PROV_SLOT_OPENING) {
			/* The opening statement's first pass is over: the session
			 * layer sends the start notice, then checkpoints (12.3.6). */
			s.slots[s.peek_index].state = RADIANT_SEC_PROV_SLOT_OPEN;
			s.ck_wait_start[s.peek_index] = true;
			radiant_sec_prov_port_slot_open(now_ms, s.peek_index);
		}
		break;
	}
	case PICK_CLOSE:
		xfer_emitted(&s.close[s.peek_index], s.peek_frame, now_ms);
		if (s.peek_close_resend) {
			s.close_rr = (uint8_t)(s.peek_index + 1u);
		}
		break;
	default:
		return;
	}
	if (s.peek_kind == PICK_CKPT) {
		/* A checkpoint leaves the R131 turn as it was. */
		s.ck_run = s.peek_other_pending ? (uint8_t)(s.ck_run + 1u) : 0u;
	} else {
		/* The R131 turn: a keepalive echo went, and one is still queued
		 * (copies left, or a newer one). */
		s.ck_run = 0u;
		s.after_echo = false;
		for (uint8_t i = 0u; echo && !s.after_echo && i < QUEUE_MAX; i++) {
			s.after_echo = s.q[i].used && (s.q[i].mark & MARK_KA) != 0u;
		}
	}
	s.peek_kind = PICK_NONE;
	s.stats.pages_out++;
	update_hint();
}

bool radiant_sec_prov_housekeeping(uint32_t now_ms)
{
	housekeeping(now_ms);
	update_hint();
	return s.timers;
}

/* ── Requests (12.3.2-12.3.4) ──────────────────────────────────────────── */

static bool done_recent(uint8_t key)
{
	for (uint16_t i = 0u; i < DONE_MAX; i++) {
		if (done_in_use(i) && s.done_key[i] == key) {
			return true;
		}
	}
	return false;
}

static void done_add(uint8_t key, uint32_t now)
{
	uint16_t victim = 0u;

	for (uint16_t i = 0u; i < DONE_MAX; i++) {
		if (!done_in_use(i)) {
			victim = i;
			break;
		}
		if ((int32_t)(s.done_ms[i] - s.done_ms[victim]) < 0) {
			victim = i;
		}
	}
	done_mark(victim, true);
	s.done_key[victim] = key;
	s.done_ms[victim] = now;
}

/* A new request was accepted (it completed reassembly and was not refused as
 * malformed, BUSY, RATE_LIMITED or SLOTS_FULL): the shared object in HOLDING
 * is dropped at once, before any signing or ECDH work the request starts
 * (12.3.6); a RESEND for it now gets NOT_SUPPORTED, detail 2. A refused
 * request never gets here and leaves the held object. Held closes and held
 * opening statements are in their own buffers and are not touched. */
static void preempt_holding(void)
{
	if (s.obj.live && s.obj.first_pass == 0u) {
		xfer_wipe(&s.obj);
	}
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ)
	/* The descriptor and its segments go together (12.3.16). The store can
	 * outlive its descriptor's hold (its own hold runs from the last
	 * burst), so it is dropped here even when the descriptor already
	 * expired; only a descriptor still in its first pass keeps it. */
	if (!(s.obj.live && s.obj.first_pass != 0u)) {
		radiant_sec_prov_lobj_drop();
	}
#endif
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ)
/* An object over 190 bytes (12.3.16): the segments go to the large-object
 * store, and the shared buffer carries its 12-byte descriptor under the
 * object's kind and toggle with subtype bit 7 set. */
/* Only a test image makes an object this large today (no suite 1 object
 * is), hence unused in an image without the test hooks. */
__attribute__((unused))
static bool start_large(uint32_t now, uint8_t kind, uint8_t subtype, const uint8_t *data,
			uint16_t len)
{
	struct radiant_sec_prov_lobj_chan ch;
	uint8_t desc[RADIANT_SEC_PROV_LOBJ_DESC_BYTES];

	ch.rf = (uint8_t)CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ_RF;
	ch.period = (uint16_t)CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ_PERIOD;
	memcpy(ch.channel_id, s.cfg.channel_id, sizeof(ch.channel_id));
	ch.channel_id[3] ^= (uint8_t)CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ_TXTYPE_XOR;
	if (radiant_sec_prov_lobj_start(now, kind, subtype, s.next_toggle, data, len, &ch,
					desc) != RADIANT_SEC_OK) {
		return false;
	}
	if (!xfer_start(&s.obj, now, kind, (uint8_t)(subtype | RADIANT_SEC_PROV_LOBJ_DESC_FLAG),
			desc, sizeof(desc))) {
		radiant_sec_prov_lobj_drop();
		return false;
	}
	return true;
}

static void on_get_segments(uint32_t now, const uint8_t f[8])
{
	/* [2] low nibble is the transfer id: part of the exact-repeat key, as
	 * RESEND's (12.3.3). */
	switch (radiant_sec_prov_lobj_request(now, (uint8_t)(f[2] & 0x0Fu), f + 3)) {
	case RADIANT_SEC_PROV_LOBJ_MALFORMED:
		status(now, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2], RADIANT_SEC_PROV_NS_MALFORMED);
		break;
	case RADIANT_SEC_PROV_LOBJ_NOT_HELD:
		status(now, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2], RADIANT_SEC_PROV_NS_NOT_HELD);
		break;
	case RADIANT_SEC_PROV_LOBJ_CAPPED:
		status(now, RADIANT_SEC_PROV_ST_RATE_LIMITED, f[2], 255u);
		break;
	default:
		/* Accepted, or an exact repeat: nothing on the serving channel. */
		break;
	}
}
#endif

static void queue_job(enum radiant_sec_prov_job_kind kind, uint8_t slot, uint8_t req,
		      const uint8_t *data, size_t len)
{
	s.job.kind = kind;
	s.job.slot = slot;
	s.job.req = req;
	memcpy(s.job.data, data, len);
	s.job_waiting = true;
	s.job_retried = false;
	radiant_sec_prov_job_hint = 1u;
	radiant_sec_prov_port_job_signal();
}

static void on_get_cert(uint32_t now, const uint8_t f[8])
{
	/* [3] the suite selector, [4..7] reserved (12.3.3). */
	if (suite_for(f[3]) == NULL || !all_zero(f + 4, 4u)) {
		status(now, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2], RADIANT_SEC_PROV_NS_MALFORMED);
		return;
	}
	/* An exact repeat of the request that started the object being sent or
	 * held starts nothing (12.3.4). */
	if (s.obj.live && s.obj_have_start && memcmp(s.obj_start_req, f, 8u) == 0) {
		return;
	}
	if (device_sending()) {
		status(now, RADIANT_SEC_PROV_ST_BUSY, f[2], 0u);
		return;
	}
	preempt_holding();
	if (xfer_start(&s.obj, now, RADIANT_SEC_PROV_KIND_CERT, 0x00u, s.cert,
		       RADIANT_SEC_PROV_CERT_BYTES)) {
		s.obj_have_start = true;
		memcpy(s.obj_start_req, f, 8u);
	}
}

static void on_resend(uint32_t now, const uint8_t f[8])
{
	uint8_t kind = f[3] >> 6;
	uint8_t toggle = (f[3] >> 5) & 1u;
	uint8_t slot = (f[3] >> 4) & 1u;
	uint32_t mask = get_u32le(f + 4);
	struct xfer *x = NULL;
	uint8_t key[6];

	/* Byte [0] bit 3 is H, "held opening statement" (ruling R43): only
	 * with kind 1, and then the slot bit is the slot whose held opening
	 * statement is named. Malformed (rulings R6, R43): bits 2..0 set, H
	 * with any kind but 1, the slot bit without H on anything but a close,
	 * kind 2 (a status frame is not an object), or an empty missing-frame
	 * mask (not counted against the cap). */
	bool held = ((f[3] >> 3) & 1u) != 0u;

	if ((f[3] & 0x07u) != 0u || kind == RADIANT_SEC_PROV_KIND_STATUS || mask == 0u ||
	    (held && kind != RADIANT_SEC_PROV_KIND_STATEMENT) ||
	    (!held && kind != RADIANT_SEC_PROV_KIND_CLOSE && slot != 0u)) {
		status(now, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2], RADIANT_SEC_PROV_NS_MALFORMED);
		return;
	}
	if (kind == RADIANT_SEC_PROV_KIND_CLOSE) {
		if (slot < NSLOT && s.close[slot].live && s.close[slot].toggle == toggle) {
			x = &s.close[slot];
		}
	} else if (held) {
		if (slot < NSLOT && s.opening[slot].live && s.opening[slot].toggle == toggle) {
			x = &s.opening[slot];
		}
	} else if (s.obj.live && s.obj.kind == kind && s.obj.toggle == toggle) {
		x = &s.obj;
	}
	if (x == NULL) {
		status(now, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2], RADIANT_SEC_PROV_NS_NOT_HELD);
		return;
	}
	key[0] = f[2];
	memcpy(key + 1, f + 3, 5u);
	/* An exact repeat (same transfer id and payload, after a lost ACK) is
	 * ignored and counts once toward the cap (12.3.3). */
	if (x->have_resend && memcmp(x->last_resend, key, sizeof(key)) == 0) {
		return;
	}
	/* Mask bits beyond the object's frame count are ignored, and a mask
	 * naming no frame of the object counts as empty: malformed, no other
	 * effect, not counted toward the cap (12.3.3). */
	if ((mask & frames_mask(x->nframes)) == 0u) {
		status(now, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, f[2], RADIANT_SEC_PROV_NS_MALFORMED);
		return;
	}
	/* A held close is exempt from the cap (ruling R15): a signed close must
	 * not be deniable by four unauthenticated frames. The request-frame
	 * bucket still limits those RESENDs. */
	if (x->kind != RADIANT_SEC_PROV_KIND_CLOSE &&
	    x->resends >= RESEND_MAX) {
		/* The detail is the seconds until a retry can succeed,
		 * saturating at 255 (12.3.5). The cap is per object and never
		 * refills, so no RESEND of this object can succeed again: 255. A
		 * new request for a new object is the way on. */
		status(now, RADIANT_SEC_PROV_ST_RATE_LIMITED, f[2], 255u);
		return;
	}
	x->resends++;
	x->have_resend = true;
	memcpy(x->last_resend, key, sizeof(key));
	/* During a first pass, named frames already sent queue behind the
	 * pass and named frames not yet sent are ignored: the pass sends them
	 * anyway (12.3.5, ruling R45). The frame pick takes the pass first. */
	x->pending |= mask & frames_mask(x->nframes) & ~x->first_pass;
}

static void on_session_ctl(uint32_t now, const uint8_t f[8])
{
	uint8_t slot = f[3] >> 7;
	uint8_t sub_op = (f[3] >> 5) & 0x03u;
	enum radiant_sec_prov_slot_state st =
		(slot < NSLOT) ? s.slots[slot].state : RADIANT_SEC_PROV_SLOT_FREE;

	/* Dropped before any MAC evaluation, with no reply and nothing charged
	 * (12.1.10): the spare sub-op, and a frame naming a slot with no open
	 * session (rule 6) - except while that slot's close is held, when only
	 * a close frame can be rule 6's exception (an exact duplicate of the
	 * close, or the release, rule 7), which the session layer recognises. */
	if (sub_op == 3u || (st != RADIANT_SEC_PROV_SLOT_OPEN &&
			     !(st == RADIANT_SEC_PROV_SLOT_HELD && sub_op == 1u))) {
		s.stats.ctl_dropped++;
		return;
	}
	/* The per-slot keepalive limit (ruling R59) counts keepalives and set
	 * T frames (R144) that passed those keyless checks and are not an
	 * exact duplicate of the last accepted frame - the session layer holds that frame and
	 * answers without a CMAC (12.1.10 rule 3) - before any CMAC is
	 * computed. The excess is dropped and counted, and never ends the
	 * session. Bucket per slot, burst = one second's worth. */
	if (st == RADIANT_SEC_PROV_SLOT_OPEN && (sub_op == 0u || sub_op == 2u) &&
	    !radiant_sec_prov_port_ctl_is_duplicate(slot, f)) {
		const uint32_t cap = (uint32_t)CONFIG_RADIANT_SEC_PROVENANCE_KEEPALIVE_PER_S * 1000u;
		uint64_t add;

		if (!s.ka_init[slot]) {
			s.ka_init[slot] = true;
			s.ka_milli[slot] = cap;
		} else {
			add = (uint64_t)(now - s.ka_ms[slot]) *
			      CONFIG_RADIANT_SEC_PROVENANCE_KEEPALIVE_PER_S;
			s.ka_milli[slot] = (add >= cap || s.ka_milli[slot] + add >= cap)
						   ? cap : s.ka_milli[slot] + (uint32_t)add;
		}
		s.ka_ms[slot] = now;
		if (s.ka_milli[slot] < 1000u) {
			s.stats.keepalive_limited++;
			return;
		}
		s.ka_milli[slot] -= 1000u;
	}
	/* The verification itself, the duplicate rule, the release, F_dev and
	 * every reply are the session layer's (provenance package 7a). */
	if (!radiant_sec_prov_port_session_ctl(now, slot, st, f)) {
		s.stats.ctl_dropped++;
	}
}

/* The checkpoint load of a T code, in sixteenths of a page per second:
 * one page every 2^(c+1) s. */
static uint8_t t_load16(uint8_t t)
{
	return (uint8_t)(8u >> t);
}

static void on_open_complete(uint32_t now, uint8_t req, const uint8_t *p)
{
	uint8_t tbyte = p[64];
	uint8_t want;
	uint8_t granted;
	uint32_t load = 0u;
	int8_t slot = -1;
	uint32_t wait;
	uint32_t sig_wait;

	/* Refusals in the order of ruling R51: malformed (reserved bits, the
	 * identity, a key off the curve), BUSY, SLOTS_FULL, RATE_LIMITED. The
	 * identity has no X || Y encoding (the all-zero string is what one
	 * would send) and is refused without a crypto call; the curve check is
	 * one point import under the lock, before any ECDH or signature work,
	 * and spends no window (12.3.10). */
	if ((tbyte & 0xFCu) != 0u || all_zero(p, RADIANT_SEC_PROV_PUB_XY_BYTES) ||
	    radiant_sec_prov_crypto_peer_check(p) != RADIANT_SEC_OK) {
		status(now, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, req, RADIANT_SEC_PROV_NS_MALFORMED);
		return;
	}
	if (device_sending()) {
		status(now, RADIANT_SEC_PROV_ST_BUSY, req, 0u);
		return;
	}
	for (uint8_t i = 0u; i < NSLOT; i++) {
		enum radiant_sec_prov_slot_state st = s.slots[i].state;

		if (st == RADIANT_SEC_PROV_SLOT_OPENING || st == RADIANT_SEC_PROV_SLOT_OPEN) {
			load += t_load16(s.slots[i].t);
		} else if (st == RADIANT_SEC_PROV_SLOT_FREE && slot < 0) {
			slot = (int8_t)i;
		}
	}
	want = tbyte & 0x03u;
	granted = (want > s.cfg.floor_t) ? want : s.cfg.floor_t;
	while (granted < 3u && load + t_load16(granted) > s.cfg.budget16) {
		granted++;
	}
	if (slot < 0 || load + t_load16(granted) > s.cfg.budget16) {
		status(now, RADIANT_SEC_PROV_ST_SLOTS_FULL, req, 0u);
		return;
	}
	/* Seconds until a retry can succeed (12.3.5): both windows must have
	 * passed, so the larger wait. */
	wait = limit_wait_s(s.have_open, s.open_ms, now,
			    CONFIG_RADIANT_SEC_PROVENANCE_OPEN_INTERVAL_S);
	sig_wait = limit_wait_s(s.have_sig, s.sig_ms, now,
				CONFIG_RADIANT_SEC_PROVENANCE_SIG_INTERVAL_S);
	if (sig_wait > wait) {
		wait = sig_wait;
	}
	if (wait != 0u) {
		status(now, RADIANT_SEC_PROV_ST_RATE_LIMITED, req, (uint8_t)wait);
		return;
	}
	/* No window is spent here (ruling R20): the open window when ECDH
	 * runs, the signature window when a signature is computed. */
	s.slots[(uint8_t)slot].state = RADIANT_SEC_PROV_SLOT_OPENING;
	s.slots[(uint8_t)slot].t = granted;
	s.slots[(uint8_t)slot].open_ms = now;
	/* Accepted: it pre-empts HOLDING now, before the manifest, ECDH or the
	 * signature (12.3.6), and the open window runs from now, not from
	 * after the signing wait (frozen set 1, open-held-per-slot). */
	preempt_holding();
	s.have_open = true;
	s.open_ms = now;
	queue_job(RADIANT_SEC_PROV_JOB_OPEN, (uint8_t)slot, req, p, REASM_BYTES);
}

static void on_statement_complete(uint32_t now, uint8_t req, const uint8_t *p)
{
	uint32_t wait;

	/* [0] the suite selector, [1..3] reserved (12.3.3). */
	if (suite_for(p[0]) == NULL || !all_zero(p + 1, 3u)) {
		status(now, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, req, RADIANT_SEC_PROV_NS_MALFORMED);
		return;
	}
	if (device_sending()) {
		status(now, RADIANT_SEC_PROV_ST_BUSY, req, 0u);
		return;
	}
	wait = limit_wait_s(s.have_sig, s.sig_ms, now,
			    CONFIG_RADIANT_SEC_PROVENANCE_SIG_INTERVAL_S);
	if (wait != 0u) {
		status(now, RADIANT_SEC_PROV_ST_RATE_LIMITED, req, (uint8_t)wait);
		return;
	}
	preempt_holding();
	if (s.cfg.statement_accepted != NULL) {
		s.cfg.statement_accepted(now, s.cfg.statement_user);
	}
	queue_job(RADIANT_SEC_PROV_JOB_STATEMENT, 0u, req, p + 4,
		  RADIANT_SEC_PROV_NONCE_BYTES);
}

static void on_multi(uint32_t now, const uint8_t f[8], uint8_t idx, uint8_t count)
{
	uint8_t key = f[2];

	/* After a request completes, frames with the same (op, transfer id)
	 * are ignored for 10 s: a late repeat of the final frame creates
	 * nothing (12.3.4). */
	if (done_recent(key)) {
		return;
	}
	if (s.ra_open && s.ra_key != key) {
		/* One buffer. A different requester waits (12.3.4). */
		status(now, RADIANT_SEC_PROV_ST_BUSY, key, 0u);
		return;
	}
	if (!s.ra_open) {
		if (idx != 0u) {
			return; /* only index 0 opens the buffer */
		}
		s.ra_open = true;
		s.ra_key = key;
		s.ra_count = count;
		s.ra_mask = 0u;
		memset(s.ra_buf, 0, sizeof(s.ra_buf));
		/* The 10 s partial timer runs from the first frame; a duplicate
		 * does not restart it (ruling R19). */
		s.ra_ms = now;
	}
	if ((s.ra_mask & (1u << idx)) == 0u) {
		/* Idempotent: a duplicate frame (a lost ACK) changes nothing;
		 * the first copy of each index stands. */
		memcpy(s.ra_buf + 5u * idx, f + 3, 5u);
		s.ra_mask |= 1u << idx;
	}
	if (s.ra_mask != frames_mask(s.ra_count)) {
		return;
	}
	s.ra_open = false;
	done_add(key, now);
	if ((key >> 4) == RADIANT_SEC_PROV_OP_GET_STATEMENT) {
		on_statement_complete(now, key, s.ra_buf);
	} else {
		on_open_complete(now, key, s.ra_buf);
	}
	radiant_sec_wipe(s.ra_buf, sizeof(s.ra_buf));
}

/* One request frame. `charge` false: the caller already charged the
 * request-frame bucket for the whole logical request (Bluetooth carriage). */
static enum radiant_sec_prov_rx rx_frame(uint32_t now_ms,
					 const uint8_t frame[RADIANT_SEC_PROV_PAGE_BYTES],
					 bool charge)
{
	uint8_t idx;
	uint8_t count;
	uint8_t op;
	uint8_t want;

	if (frame == NULL || frame[0] != RADIANT_SEC_PROV_PAGE_FRAME ||
	    !radiant_sec_prov_serving()) {
		return RADIANT_SEC_PROV_RX_NOT_MINE;
	}
	s.stats.frames_in++;
	housekeeping(now_ms);

	idx = frame[1] >> 4;
	count = (uint8_t)((frame[1] & 0x0Fu) + 1u);
	op = frame[2] >> 4;

	/* SESSION_CTL is exempt from the request-frame limit, so a close is
	 * never refused (12.3.10). */
	if (charge && op != RADIANT_SEC_PROV_OP_SESSION_CTL && !bucket_take(now_ms)) {
		update_hint();
		return RADIANT_SEC_PROV_RX_TAKEN;
	}

	want = op_frames(op);
	if (want == 0u) {
		/* Unknown op: NOT_SUPPORTED, detail 0, and nothing else
		 * (12.1.13). */
		status(now_ms, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, frame[2],
		       RADIANT_SEC_PROV_NS_UNKNOWN_OP);
	} else if (s.cfg.no_sessions &&
		   (op == RADIANT_SEC_PROV_OP_OPEN_SESSION ||
		    op == RADIANT_SEC_PROV_OP_SESSION_CTL)) {
		/* Scales have no session or keepalive carriage. Refuse before
		 * parsing, authentication or changing any session state. */
		status(now_ms, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, frame[2], 0u);
	} else if (count != want || idx >= count) {
		status(now_ms, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, frame[2],
		       RADIANT_SEC_PROV_NS_MALFORMED);
	} else {
		switch (op) {
		case RADIANT_SEC_PROV_OP_GET_CERT:
			on_get_cert(now_ms, frame);
			break;
		case RADIANT_SEC_PROV_OP_RESEND:
			on_resend(now_ms, frame);
			break;
		case RADIANT_SEC_PROV_OP_SESSION_CTL:
			on_session_ctl(now_ms, frame);
			break;
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ)
		case RADIANT_SEC_PROV_OP_GET_SEGMENTS:
			on_get_segments(now_ms, frame);
			break;
#endif
		default:
			on_multi(now_ms, frame, idx, count);
			break;
		}
	}
	update_hint();
	return RADIANT_SEC_PROV_RX_TAKEN;
}

enum radiant_sec_prov_rx radiant_sec_prov_rx(uint32_t now_ms,
					     const uint8_t frame[RADIANT_SEC_PROV_PAGE_BYTES])
{
	return rx_frame(now_ms, frame, true);
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_BLE)
int radiant_sec_prov_ble_request(uint32_t now_ms, uint8_t op, uint8_t transfer_id,
				 const uint8_t *payload, size_t len)
{
	uint8_t count = op_frames(op);
	size_t expected;

	if (count == 0u || payload == NULL || transfer_id > 0x0fu) {
		return RADIANT_SEC_EINVAL;
	}
	switch (op) {
	case RADIANT_SEC_PROV_OP_GET_CERT:
	case RADIANT_SEC_PROV_OP_SESSION_CTL: expected = 5u; break;
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ)
	case RADIANT_SEC_PROV_OP_GET_SEGMENTS: expected = 5u; break;
#endif
	case RADIANT_SEC_PROV_OP_GET_STATEMENT: expected = 20u; break;
	case RADIANT_SEC_PROV_OP_OPEN_SESSION: expected = 80u; break;
	default: return RADIANT_SEC_EINVAL;
	}
	if (len != expected) {
		return RADIANT_SEC_EINVAL;
	}
	if (!radiant_sec_prov_serving()) {
		return RADIANT_SEC_ESTATE;
	}
	/* The bucket is charged per logical request, not per synthesised ANT
	 * frame: the frames below arrive in one instant, and a 16-frame OPEN
	 * charged frame by frame overruns the burst and is dropped silently
	 * mid-reassembly. A multi-frame request still costs 4 tokens (no fewer
	 * than GET_STATEMENT on ANT), which keeps DONE_MAX's bound on completed
	 * multi-frame requests per 10 s. SESSION_CTL stays exempt (12.3.10). */
	if (op != RADIANT_SEC_PROV_OP_SESSION_CTL) {
		uint32_t cost = (count > 1u) ? 4u : 1u;

		if (cost > (uint32_t)CONFIG_RADIANT_SEC_PROVENANCE_REQ_BURST) {
			cost = (uint32_t)CONFIG_RADIANT_SEC_PROVENANCE_REQ_BURST;
		}
		if (!bucket_take_n(now_ms, cost)) {
			update_hint();
			return RADIANT_SEC_EAGAIN;
		}
	}
	for (uint8_t i = 0u; i < count; i++) {
		uint8_t frame[RADIANT_SEC_PROV_PAGE_BYTES] = {0};
		size_t off = (size_t)i * 5u;
		size_t n = (len - off < 5u) ? len - off : 5u;

		frame[0] = RADIANT_SEC_PROV_PAGE_FRAME;
		frame[1] = (uint8_t)((i << 4) | (count - 1u));
		frame[2] = (uint8_t)((op << 4) | transfer_id);
		memcpy(frame + 3, payload + off, n);
		(void)rx_frame(now_ms, frame, false);
	}
	return RADIANT_SEC_OK;
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ)
static bool ble_lobj_peeked;

/* With nothing due on the page carriage, the next large-object segment as
 * one BLE transfer of kind 5 (12.3.16). */
static bool ble_lobj_peek(uint32_t now_ms, struct radiant_sec_prov_ble_object *out)
{
	static uint8_t burst[RADIANT_SEC_PROV_LOBJ_BURST_MAX];
	size_t n = radiant_sec_prov_lobj_peek(now_ms, burst, sizeof(burst));
	uint16_t seg_len;

	if (n == 0u) {
		return false;
	}
	seg_len = (uint16_t)(burst[4] | (burst[5] << 8));
	memset(out, 0, sizeof(*out));
	out->kind = RADIANT_SEC_PROV_BLE_KIND_SEGMENT;
	out->subtype = 0u;
	out->transfer_id = (uint8_t)((burst[0] >> 5) & 1u);
	out->bytes[0] = (uint8_t)(burst[0] >> 6);  /* object kind */
	out->bytes[1] = burst[1];                  /* segment index */
	out->bytes[2] = burst[2];                  /* object length */
	out->bytes[3] = burst[3];
	memcpy(out->bytes + 4, burst + RADIANT_SEC_PROV_LOBJ_HDR_BYTES, seg_len);
	out->len = (uint16_t)(4u + seg_len);
	ble_lobj_peeked = true;
	return true;
}
#endif

bool radiant_sec_prov_ble_object_peek(uint32_t now_ms,
				      struct radiant_sec_prov_ble_object *out)
{
	uint8_t page[RADIANT_SEC_PROV_PAGE_BYTES];
	size_t cap;
	const uint8_t *src = NULL;
	struct xfer *x = NULL;

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ)
	ble_lobj_peeked = false;
	if (out != NULL && !radiant_sec_prov_tx_peek(now_ms, page)) {
		return ble_lobj_peek(now_ms, out);
	}
#endif
	if (out == NULL || !radiant_sec_prov_tx_peek(now_ms, page)) {
		return false;
	}
	memset(out, 0, sizeof(*out));
	if (s.peek_kind == PICK_CKPT) {
		uint8_t slot = s.peek_index;

		if (!s.ck_full[slot]) {
			radiant_sec_prov_tx_commit(now_ms);
			return false;
		}
		out->kind = 3u;
		out->subtype = 1u;
		out->transfer_id = slot;
		out->len = sizeof(s.ck_ble[slot]);
		memcpy(out->bytes, s.ck_ble[slot], out->len);
		return true;
	}
	switch (s.peek_kind) {
	case PICK_XFER: x = &s.obj; break;
	case PICK_OPENING: x = &s.opening[s.peek_index]; break;
	case PICK_CLOSE: x = &s.close[s.peek_index]; break;
	default:
		/* Session pages and status use a typed payload; these stay in the
		 * 8-byte form unless a dedicated full-semantic session item exists. */
		out->kind = (page[0] == RADIANT_SEC_PROV_PAGE_SESSION) ? 3u :
			    RADIANT_SEC_PROV_KIND_STATUS;
		out->subtype = (page[0] == RADIANT_SEC_PROV_PAGE_SESSION) ?
			       (uint8_t)((page[1] >> 4) & 3u) : 0u;
		out->transfer_id = (uint8_t)(page[1] & 0x0fu);
		if (page[0] == RADIANT_SEC_PROV_PAGE_SESSION) {
			out->bytes[0] = out->subtype;
			memcpy(out->bytes + 1, page + 1, 7u);
			out->len = 8u;
			/* Repeat copies cover ANT broadcast loss; the Bluetooth
			 * link layer retransmits, so one copy goes out and the
			 * commit frees the entry (start/echo marks as usual). */
			if (s.peek_kind == PICK_QUEUE) {
				s.q[s.peek_index].copies = 1u;
			}
		} else {
			/* Do not put ANT page markers on the Bluetooth link. */
			memcpy(out->bytes, page + 1, 7u);
			out->len = 7u;
		}
		return true;
	}
	src = xfer_buf(x, &cap);
	if (src == NULL || x->len > cap || x->len > sizeof(out->bytes)) {
		s.peek_kind = PICK_NONE;
		return false;
	}
	/* BLE reserves kind 3 for live session pages; the transport maps §12's
	 * ANT close kind 3 to its own carriage kind 4. */
	out->kind = (x->kind == RADIANT_SEC_PROV_KIND_CLOSE) ? 4u : x->kind;
	out->subtype = x->subtype;
	out->transfer_id = x->toggle;
	out->len = x->len;
	memcpy(out->bytes, src, x->len);
	/* A Bluetooth notification carries the canonical object in one logical
	 * transfer. It takes the place of this xfer's ANT first pass. */
	x->pending = 1u << s.peek_frame;
	x->first_pass = 0u;
	return true;
}

void radiant_sec_prov_ble_object_commit(uint32_t now_ms)
{
#if defined(CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ)
	if (ble_lobj_peeked) {
		ble_lobj_peeked = false;
		radiant_sec_prov_lobj_commit(now_ms);
		return;
	}
#endif
	radiant_sec_prov_tx_commit(now_ms);
}
#endif

/* ── Jobs ──────────────────────────────────────────────────────────────── */

bool radiant_sec_prov_job_ready(void)
{
	if (s.job_waiting && !s.job_running) {
		return true;
	}
	for (uint8_t i = 0u; !s.close_running && i < SLOT_ARRAY; i++) {
		if (s.close_waiting[i]) {
			return true;
		}
	}
	return false;
}

/* Offsets inside the TBS layouts (12.1.6). */
#define TBS_HEAD        (2u * RADIANT_SEC_PROV_LABEL_BYTES + 4u + 2u)  /* 70 */
#define TBS_PLAIN_MAN   (TBS_HEAD + RADIANT_SEC_PROV_NONCE_BYTES)       /* 86 */
#define TBS_OPEN_MAN    (TBS_HEAD + 64u + RADIANT_SEC_PROV_CONTEXT_BYTES) /* 149 */
#define TBS_OPEN_EPH    (TBS_OPEN_MAN + RADIANT_SEC_PROV_MANIFEST_BYTES)  /* 203 */
#define TBS_OPEN_SB     (TBS_OPEN_EPH + RADIANT_SEC_PROV_PUB_C_BYTES)     /* 236 */
#define TBS_CLOSE_MAN   (TBS_HEAD + RADIANT_SEC_PROV_HASH_BYTES)          /* 102 */
#define TBS_CLOSE_TAIL  (TBS_CLOSE_MAN + RADIANT_SEC_PROV_MANIFEST_BYTES) /* 156 */

/* Offsets inside the objects (12.1.6, 12.1.11): the manifest first, the
 * signature last, whatever the suite's signature length. */
#define OBJ_PLAIN_SIG   RADIANT_SEC_PROV_MANIFEST_BYTES                       /* 54 */
#define OBJ_OPEN_EPH    RADIANT_SEC_PROV_MANIFEST_BYTES                       /* 54 */
#define OBJ_OPEN_SB     (OBJ_OPEN_EPH + RADIANT_SEC_PROV_PUB_C_BYTES)         /* 87 */
#define OBJ_OPEN_SIG    (OBJ_OPEN_SB + 1u)                                    /* 88 */
#define OBJ_CLOSE_TAIL  RADIANT_SEC_PROV_MANIFEST_BYTES                       /* 54 */
#define OBJ_CLOSE_SIG   (OBJ_CLOSE_TAIL + RADIANT_SEC_PROV_CLOSE_TAIL_BYTES)  /* 63 */

static void tbs_head(uint8_t *t, enum radiant_sec_prov_label label, uint8_t subtype,
		     uint8_t op)
{
	radiant_sec_prov_label_suite(label, dev_suite()->id, t);
	memcpy(t + 32u, s.cert_hash, 32u);
	memcpy(t + 64u, s.cfg.channel_id, 4u);
	t[68] = subtype;
	t[69] = op;
}

int radiant_sec_prov_job_begin(uint32_t now_ms, struct radiant_sec_prov_job *job)
{
	uint8_t man[RADIANT_SEC_PROV_MANIFEST_BYTES];
	enum radiant_sec_prov_job_kind kind = RADIANT_SEC_PROV_JOB_NONE;
	uint8_t slot = 0u;
	int rc;

	(void)now_ms;
	if (job == NULL) {
		return RADIANT_SEC_EINVAL;
	}
	/* A close goes first: it is never BUSY (12.3.6). */
	if (!s.close_running) {
		for (uint8_t i = 0u; i < SLOT_ARRAY; i++) {
			if (s.close_waiting[i]) {
				kind = RADIANT_SEC_PROV_JOB_CLOSE;
				slot = i;
				break;
			}
		}
	}
	if (kind == RADIANT_SEC_PROV_JOB_NONE && s.job_waiting && !s.job_running) {
		kind = s.job.kind;
		slot = s.job.slot;
	}
	if (kind == RADIANT_SEC_PROV_JOB_NONE) {
		return RADIANT_SEC_ENOKEY;
	}

	if (kind == RADIANT_SEC_PROV_JOB_CLOSE) {
		/* Latched at acceptance; a close never waits (12.1.8). */
		memcpy(man, s.close_buf[slot], sizeof(man));
	} else {
		/* Latch every crossed boundary and take the manifest (12.1.8
		 * point 3); the glue may ask to wait for the covering update. */
		rc = radiant_sec_prov_port_manifest(man);
		if (rc == RADIANT_SEC_EAGAIN) {
			radiant_sec_wipe(man, sizeof(man));
			return RADIANT_SEC_EAGAIN;
		}
		if (rc != RADIANT_SEC_OK) {
			/* No manifest to sign (no glue attached): the request is
			 * dropped, as a failed signature would be. */
			radiant_sec_wipe(man, sizeof(man));
			if (kind == RADIANT_SEC_PROV_JOB_OPEN &&
			    s.slots[slot].state == RADIANT_SEC_PROV_SLOT_OPENING) {
				slot_free(slot);
			}
			s.job_waiting = false;
			s.job_retried = false;
			s.stats.job_failures++;
			update_hint();
			return rc;
		}
		if (!manifest_sane(man)) {
			/* Refused before any signature: the request goes
			 * unanswered, as a failed signature would. */
			radiant_sec_wipe(man, sizeof(man));
			if (kind == RADIANT_SEC_PROV_JOB_OPEN &&
			    s.slots[slot].state == RADIANT_SEC_PROV_SLOT_OPENING) {
				slot_free(slot);
			}
			s.job_waiting = false;
			s.job_retried = false;
			s.stats.manifest_refused++;
			update_hint();
			return RADIANT_SEC_EINVAL;
		}
	}
	/* The open window was spent at acceptance (on_open_complete). The
	 * signature window is spent only when a signature is computed, at the
	 * finish (12.3.10). A close is outside both. */
	/* The counters this module owns. Assigned here, in signing order, one
	 * per signed object and never reused (12.1.5): within a session the
	 * open's is lowest and the close's highest. */
	s.stmt_ctr++;
	put_u32le(man + RADIANT_SEC_PROV_MAN_BOOT_CTR, s.boot_counter);
	put_u32le(man + RADIANT_SEC_PROV_MAN_STMT_CTR, s.stmt_ctr);

	memset(job, 0, sizeof(*job));
	job->kind = kind;
	job->slot = slot;
	job->generation = s.generation;
	switch (kind) {
	case RADIANT_SEC_PROV_JOB_STATEMENT:
		tbs_head(job->tbs, man[RADIANT_SEC_PROV_MAN_VOUCH] == 0u
				   ? RADIANT_SEC_PROV_LABEL_STMT : RADIANT_SEC_PROV_LABEL_STMT_NEG,
			 RADIANT_SEC_PROV_SUBTYPE_PLAIN, RADIANT_SEC_PROV_OP_GET_STATEMENT);
		memcpy(job->tbs + TBS_HEAD, s.job.data, RADIANT_SEC_PROV_NONCE_BYTES);
		memcpy(job->tbs + TBS_PLAIN_MAN, man, sizeof(man));
		job->tbs_len = RADIANT_SEC_PROV_TBS_PLAIN_BYTES;
		job->req = s.job.req;
		s.job_running = true;
		break;
	case RADIANT_SEC_PROV_JOB_OPEN:
		tbs_head(job->tbs, man[RADIANT_SEC_PROV_MAN_VOUCH] == 0u
				   ? RADIANT_SEC_PROV_LABEL_STMT : RADIANT_SEC_PROV_LABEL_STMT_NEG,
			 RADIANT_SEC_PROV_SUBTYPE_OPEN, RADIANT_SEC_PROV_OP_OPEN_SESSION);
		memcpy(job->tbs + TBS_HEAD, s.job.data, RADIANT_SEC_PROV_PUB_XY_BYTES);
		memcpy(job->tbs + TBS_HEAD + 64u, s.job.data + 65u,
		       RADIANT_SEC_PROV_CONTEXT_BYTES);
		memcpy(job->tbs + TBS_OPEN_MAN, man, sizeof(man));
		job->tbs[TBS_OPEN_SB] = (uint8_t)((slot & 1u) | (s.slots[slot].t << 1));
		job->tbs_len = RADIANT_SEC_PROV_TBS_OPEN_BYTES;
		job->req = s.job.req;
		s.job_running = true;
		break;
	case RADIANT_SEC_PROV_JOB_CLOSE: {
		const uint8_t *tail = s.close_buf[slot] + RADIANT_SEC_PROV_MANIFEST_BYTES;
		bool neg = man[RADIANT_SEC_PROV_MAN_VOUCH] != 0u || tail[8] != 0u;

		tbs_head(job->tbs, neg ? RADIANT_SEC_PROV_LABEL_CLOSE_NEG
				       : RADIANT_SEC_PROV_LABEL_CLOSE,
			 RADIANT_SEC_PROV_SUBTYPE_CLOSE, RADIANT_SEC_PROV_OP_SESSION_CTL);
		memcpy(job->tbs + TBS_HEAD, s.slots[slot].open_hash, RADIANT_SEC_PROV_HASH_BYTES);
		memcpy(job->tbs + TBS_CLOSE_MAN, man, sizeof(man));
		memcpy(job->tbs + TBS_CLOSE_TAIL, tail, RADIANT_SEC_PROV_CLOSE_TAIL_BYTES);
		job->tbs_len = RADIANT_SEC_PROV_TBS_CLOSE_BYTES;
		job->req = s.close_req[slot];
		s.close_running = true;
		break;
	}
	default:
		break;
	}
	radiant_sec_wipe(man, sizeof(man));
	return RADIANT_SEC_OK;
}

void radiant_sec_prov_job_abandon(void)
{
	if (s.job_waiting && !s.job_running) {
		if (s.job.kind == RADIANT_SEC_PROV_JOB_OPEN &&
		    s.slots[s.job.slot].state == RADIANT_SEC_PROV_SLOT_OPENING) {
			slot_free(s.job.slot);
		}
		s.job_waiting = false;
		s.job_retried = false;
		s.stats.job_failures++;
		update_hint();
	}
}

void radiant_sec_prov_job_run(struct radiant_sec_prov_job *job)
{
	uint8_t label[RADIANT_SEC_PROV_LABEL_BYTES];
	uint8_t z[RADIANT_SEC_PROV_HASH_BYTES];
	int rc = RADIANT_SEC_OK;

	if (job == NULL) {
		return;
	}
	if (job->kind == RADIANT_SEC_PROV_JOB_OPEN) {
		/* The verifier's key is validated before anything is generated
		 * (12.1.6): off the curve or the identity is refused. */
		rc = radiant_sec_prov_crypto_peer_check(job->tbs + TBS_HEAD);
		if (rc == RADIANT_SEC_OK) {
			rc = radiant_sec_prov_crypto_eph_ecdh(job->tbs + TBS_HEAD, job->eph_pub_c, z);
		}
		if (rc == RADIANT_SEC_OK) {
			memcpy(job->tbs + TBS_OPEN_EPH, job->eph_pub_c,
			       RADIANT_SEC_PROV_PUB_C_BYTES);
			rc = radiant_sec_prov_crypto_sha256(job->tbs, job->tbs_len,
							    job->open_hash);
		}
		if (rc == RADIANT_SEC_OK) {
			/* 12.1.7: PRK = HKDF-Extract(label_kdf, Z),
			 * OKM = HKDF-Expand(PRK, open_hash, 32). */
			radiant_sec_prov_label(RADIANT_SEC_PROV_LABEL_KDF, label);
			rc = radiant_sec_prov_crypto_hkdf(label, sizeof(label), z, sizeof(z),
							  job->open_hash,
							  sizeof(job->open_hash),
							  job->okm, sizeof(job->okm));
		}
		radiant_sec_wipe(z, sizeof(z));
	}
	if (rc == RADIANT_SEC_OK) {
		rc = dev_suite()->sign(job->tbs, job->tbs_len, job->sig);
	}
	job->rc = rc;
}

/* A signature was computed for a statement or an opening statement: the
 * signature window starts now (12.3.10). */
static void sig_spent(uint32_t now)
{
	s.have_sig = true;
	s.sig_ms = now;
}

static void finish_open(uint32_t now, struct radiant_sec_prov_job *job)
{
	struct slot *sl = &s.slots[job->slot];
	uint8_t obj[RADIANT_SEC_PROV_OBJ_OPEN_BYTES];
	int rc;

	if (job->rc == RADIANT_SEC_OK) {
		sig_spent(now);
	}
	if (sl->state != RADIANT_SEC_PROV_SLOT_OPENING) {
		return;
	}
	if (job->rc != RADIANT_SEC_OK) {
		slot_free(job->slot);
		if (job->rc == RADIANT_SEC_EINVAL) {
			/* The worker's own curve check disagreed with the one taken
			 * before the manifest (a backend fault): refuse as malformed. */
			status(now, RADIANT_SEC_PROV_ST_NOT_SUPPORTED, job->req,
			       RADIANT_SEC_PROV_NS_MALFORMED);
		} else {
			s.stats.job_failures++;
		}
		return;
	}
	rc = radiant_sec_key_import(&sl->d2v, job->okm, 128u);
	sl->have_d2v = (rc == RADIANT_SEC_OK);
	if (rc == RADIANT_SEC_OK) {
		rc = radiant_sec_key_import(&sl->v2d, job->okm + 16, 128u);
		sl->have_v2d = (rc == RADIANT_SEC_OK);
	}
	if (rc != RADIANT_SEC_OK) {
		slot_free(job->slot);
		s.stats.job_failures++;
		return;
	}
	memcpy(sl->open_hash, job->open_hash, sizeof(sl->open_hash));
	/* manifest || device_eph_pub || session_byte || signature (12.1.6). */
	memcpy(obj, job->tbs + TBS_OPEN_MAN, RADIANT_SEC_PROV_MANIFEST_BYTES);
	memcpy(obj + OBJ_OPEN_EPH, job->eph_pub_c, RADIANT_SEC_PROV_PUB_C_BYTES);
	obj[OBJ_OPEN_SB] = job->tbs[TBS_OPEN_SB];
	memcpy(obj + OBJ_OPEN_SIG, job->sig, dev_suite()->sig_bytes);
	if (!xfer_start(&s.opening[job->slot], now, RADIANT_SEC_PROV_KIND_STATEMENT,
			RADIANT_SEC_PROV_SUBTYPE_OPEN, obj,
			RADIANT_SEC_PROV_OBJ_OPEN_LEN(dev_suite()->sig_bytes))) {
		slot_free(job->slot);
		radiant_sec_wipe(obj, sizeof(obj));
		return;
	}
	s.opening[job->slot].open_slot = job->slot;
	s.opening[job->slot].order = ++s.close_order;
	s.stats.signatures++;
	/* The session exists from its opening statement's signature (12.1.10):
	 * the session layer starts its timers, its R72 fold and its state
	 * notices here, in this lock hold (radiant_profile_prov_statement_hist()'s
	 * contract: before anything can take another manifest). */
	radiant_sec_prov_port_session_signed(now, job->slot, obj, sl->t);
	radiant_sec_wipe(obj, sizeof(obj));
}

static void finish_close(uint32_t now, struct radiant_sec_prov_job *job)
{
	struct slot *sl = &s.slots[job->slot];
	struct xfer *c = &s.close[job->slot];
	uint8_t obj[RADIANT_SEC_PROV_OBJ_CLOSE_BYTES];

	s.close_running = false;
	if (sl->state != RADIANT_SEC_PROV_SLOT_CLOSING) {
		s.close_waiting[job->slot] = false;
		return;
	}
	if (job->rc != RADIANT_SEC_OK) {
		s.stats.job_failures++;
		/* Ruling R83: the failed signature consumed its counter value;
		 * the close is signed again once, at once, with the next value
		 * (close_waiting stays set). If that fails too the slot is ended
		 * without one. */
		if (++sl->close_retries < 2u) {
			radiant_sec_prov_port_job_signal();
			return;
		}
		s.close_waiting[job->slot] = false;
		slot_free(job->slot);
		return;
	}
	s.close_waiting[job->slot] = false;
	/* manifest || close_tail || signature (12.1.11). */
	memcpy(obj, job->tbs + TBS_CLOSE_MAN, RADIANT_SEC_PROV_MANIFEST_BYTES);
	memcpy(obj + OBJ_CLOSE_TAIL, job->tbs + TBS_CLOSE_TAIL,
	       RADIANT_SEC_PROV_CLOSE_TAIL_BYTES);
	memcpy(obj + OBJ_CLOSE_SIG, job->sig, dev_suite()->sig_bytes);
	if (!xfer_start(c, now, RADIANT_SEC_PROV_KIND_CLOSE, RADIANT_SEC_PROV_SUBTYPE_CLOSE,
			obj, RADIANT_SEC_PROV_OBJ_CLOSE_LEN(dev_suite()->sig_bytes))) {
		slot_free(job->slot);
		radiant_sec_wipe(obj, sizeof(obj));
		return;
	}
	c->order = ++s.close_order;
	sl->state = RADIANT_SEC_PROV_SLOT_HELD;
	radiant_sec_wipe(sl->open_hash, sizeof(sl->open_hash));
	s.stats.signatures++;
	radiant_sec_wipe(obj, sizeof(obj));
}

void radiant_sec_prov_job_finish(uint32_t now_ms, struct radiant_sec_prov_job *job)
{
	if (job == NULL) {
		return;
	}
	if (job->generation != s.generation) {
		/* Begun before a reset: the state it belongs to is gone. */
		radiant_sec_wipe(job, sizeof(*job));
		return;
	}
	housekeeping(now_ms);
	switch (job->kind) {
	case RADIANT_SEC_PROV_JOB_STATEMENT: {
		uint8_t obj[RADIANT_SEC_PROV_OBJ_PLAIN_BYTES];

		s.job_running = false;
		if (job->rc != RADIANT_SEC_OK) {
			s.stats.job_failures++;
			if (!s.job_retried) {
				/* Ruling R83: the failed signature consumed its
				 * counter value; the same request is signed again
				 * once, at once, with the next value. */
				s.job_retried = true;
				radiant_sec_prov_port_job_signal();
				break;
			}
			s.job_waiting = false;
			s.job_retried = false;
			break;
		}
		s.job_waiting = false;
		s.job_retried = false;
		sig_spent(now_ms);
		/* manifest || signature (12.1.6). */
		memcpy(obj, job->tbs + TBS_PLAIN_MAN, RADIANT_SEC_PROV_MANIFEST_BYTES);
		memcpy(obj + OBJ_PLAIN_SIG, job->sig, dev_suite()->sig_bytes);
		(void)xfer_start(&s.obj, now_ms, RADIANT_SEC_PROV_KIND_STATEMENT,
				 RADIANT_SEC_PROV_SUBTYPE_PLAIN, obj,
				 RADIANT_SEC_PROV_OBJ_PLAIN_LEN(dev_suite()->sig_bytes));
		s.stats.signatures++;
		radiant_sec_wipe(obj, sizeof(obj));
		break;
	}
	case RADIANT_SEC_PROV_JOB_OPEN:
		s.job_running = false;
		if (job->rc != RADIANT_SEC_OK && job->rc != RADIANT_SEC_EINVAL &&
		    !s.job_retried &&
		    s.slots[job->slot].state == RADIANT_SEC_PROV_SLOT_OPENING) {
			/* Ruling R83, as a statement: once more, at once, with the
			 * next counter value; the slot stays OPENING. (EINVAL is
			 * the worker's curve check, a malformed key, not a failed
			 * signature.) */
			s.stats.job_failures++;
			s.job_retried = true;
			radiant_sec_prov_port_job_signal();
			break;
		}
		s.job_waiting = false;
		s.job_retried = false;
		finish_open(now_ms, job);
		break;
	case RADIANT_SEC_PROV_JOB_CLOSE:
		finish_close(now_ms, job);
		break;
	default:
		break;
	}
	radiant_sec_wipe(job, sizeof(*job));
	update_hint();
	if (radiant_sec_prov_job_ready()) {
		radiant_sec_prov_port_job_signal();
	}
}

/* ── The session table ─────────────────────────────────────────────────── */

enum radiant_sec_prov_slot_state radiant_sec_prov_slot_state(uint8_t slot)
{
	return (slot < NSLOT) ? s.slots[slot].state : RADIANT_SEC_PROV_SLOT_FREE;
}

uint8_t radiant_sec_prov_slot_t(uint8_t slot)
{
	if (slot >= NSLOT || (s.slots[slot].state != RADIANT_SEC_PROV_SLOT_OPEN &&
			      s.slots[slot].state != RADIANT_SEC_PROV_SLOT_OPENING)) {
		return 0xFFu;
	}
	return s.slots[slot].t;
}

const struct radiant_sec_key *radiant_sec_prov_slot_k_d2v(uint8_t slot)
{
	if (slot >= NSLOT || (s.slots[slot].state != RADIANT_SEC_PROV_SLOT_OPEN &&
			      s.slots[slot].state != RADIANT_SEC_PROV_SLOT_OPENING) ||
	    !s.slots[slot].have_d2v) {
		return NULL;
	}
	return &s.slots[slot].d2v;
}

const struct radiant_sec_key *radiant_sec_prov_slot_k_v2d(uint8_t slot)
{
	enum radiant_sec_prov_slot_state st;

	if (slot >= NSLOT || !s.slots[slot].have_v2d) {
		return NULL;
	}
	st = s.slots[slot].state;
	return (st == RADIANT_SEC_PROV_SLOT_OPEN || st == RADIANT_SEC_PROV_SLOT_HELD ||
		st == RADIANT_SEC_PROV_SLOT_CLOSING) ? &s.slots[slot].v2d : NULL;
}

int radiant_sec_prov_close_accept(uint32_t now_ms, uint8_t slot,
				  const uint8_t manifest[RADIANT_SEC_PROV_MANIFEST_BYTES],
				  const uint8_t close_tail[RADIANT_SEC_PROV_CLOSE_TAIL_BYTES])
{
	struct slot *sl;

	(void)now_ms;
	if (slot >= NSLOT || close_tail == NULL || manifest == NULL) {
		return RADIANT_SEC_EINVAL;
	}
	sl = &s.slots[slot];
	if (sl->state != RADIANT_SEC_PROV_SLOT_OPEN) {
		return RADIANT_SEC_ESTATE;
	}
	if (!manifest_sane(manifest)) {
		/* The same checks as a statement's, at acceptance, so the session
		 * layer learns it now; nothing changes. A manifest failing them is
		 * a device bug, and it fails closed: no close means verification
		 * denied, never given. The session layer (package 7a) must then end
		 * the slot with a terminal notice (12.1.9), never leave it open. */
		s.stats.manifest_refused++;
		return RADIANT_SEC_EINVAL;
	}
	/* The slot's close transfer is not live (the slot was OPEN), so its
	 * buffer is free until the signed close lands there. */
	memcpy(s.close_buf[slot], manifest, RADIANT_SEC_PROV_MANIFEST_BYTES);
	memcpy(s.close_buf[slot] + RADIANT_SEC_PROV_MANIFEST_BYTES, close_tail,
	       RADIANT_SEC_PROV_CLOSE_TAIL_BYTES);
	s.close_req[slot] = (uint8_t)((RADIANT_SEC_PROV_OP_SESSION_CTL << 4));
	checkpoint_clear(slot);
	/* The session ends here: its held opening statement is released with
	 * it (12.3.6). */
	if (s.opening[slot].live) {
		xfer_wipe(&s.opening[slot]);
	}
	sl->state = RADIANT_SEC_PROV_SLOT_CLOSING;
	sl->close_retries = 0u;
	/* Only K_v2d (and n_last, the session layer's) outlives the session
	 * while its close is held (12.1.7). */
	if (sl->have_d2v) {
		radiant_sec_key_destroy(&sl->d2v);
		sl->have_d2v = false;
	}
	s.close_waiting[slot] = true;
	update_hint();
	radiant_sec_prov_port_job_signal();
	return RADIANT_SEC_OK;
}

int radiant_sec_prov_slot_set_t(uint8_t slot, uint8_t t_code)
{
	if (slot >= NSLOT || t_code > 3u ||
	    s.slots[slot].state != RADIANT_SEC_PROV_SLOT_OPEN) {
		return RADIANT_SEC_EINVAL;
	}
	s.slots[slot].t = t_code;
	return RADIANT_SEC_OK;
}

int radiant_sec_prov_slot_drop_v2d(uint8_t slot)
{
	if (slot >= NSLOT || s.slots[slot].state != RADIANT_SEC_PROV_SLOT_HELD) {
		return RADIANT_SEC_ESTATE;
	}
	if (s.slots[slot].have_v2d) {
		radiant_sec_key_destroy(&s.slots[slot].v2d);
		s.slots[slot].have_v2d = false;
	}
	return RADIANT_SEC_OK;
}

void radiant_sec_prov_page_purge(uint8_t slot)
{
	if (slot >= NSLOT) {
		return;
	}
	/* Session pages carry their slot in byte [1] bit 6 (12.3.7). */
	for (uint8_t i = 0u; i < QUEUE_MAX; i++) {
		if (s.q[i].used && ((s.q[i].page[1] >> 6) & 1u) == (slot & 1u)) {
			memset(&s.q[i], 0, sizeof(s.q[i]));
		}
	}
	if (slot < SLOT_ARRAY) {
		checkpoint_clear(slot);
	}
	update_hint();
}

uint32_t radiant_sec_prov_page_queued(uint8_t slot)
{
	uint32_t n = 0u;

	if (slot >= NSLOT) {
		return 0u;
	}

	for (uint8_t i = 0u; i < QUEUE_MAX; i++) {
		if (s.q[i].used && ((s.q[i].page[1] >> 6) & 1u) == (slot & 1u)) {
			n += s.q[i].copies;
		}
	}
	return n;
}

int radiant_sec_prov_slot_release(uint8_t slot)
{
	if (slot >= NSLOT || s.slots[slot].state != RADIANT_SEC_PROV_SLOT_HELD) {
		return RADIANT_SEC_ESTATE;
	}
	slot_free(slot);
	update_hint();
	return RADIANT_SEC_OK;
}

int radiant_sec_prov_slot_end(uint8_t slot)
{
	struct slot *sl;

	if (slot >= NSLOT) {
		return RADIANT_SEC_EINVAL;
	}
	sl = &s.slots[slot];
	/* OPENING too: a session exists from its signature, and the idle
	 * timeout or the lifetime can end it during its first pass. */
	if (sl->state != RADIANT_SEC_PROV_SLOT_OPEN &&
	    !(sl->state == RADIANT_SEC_PROV_SLOT_OPENING && sl->have_d2v)) {
		return RADIANT_SEC_ESTATE;
	}
	slot_wipe_keys(sl, false);
	checkpoint_clear(slot);
	if (s.opening[slot].live) {
		xfer_wipe(&s.opening[slot]);
	}
	sl->state = RADIANT_SEC_PROV_SLOT_TERMINAL;
	update_hint();
	return RADIANT_SEC_OK;
}

void radiant_sec_prov_slot_terminal_sent(uint8_t slot)
{
	if (slot < NSLOT && s.slots[slot].state == RADIANT_SEC_PROV_SLOT_TERMINAL) {
		slot_free(slot);
		update_hint();
	}
}

/* ── Session MAC inputs (12.1.9) ───────────────────────────────────────── */

static int mac(const struct radiant_sec_key *k, uint8_t *in, size_t len,
	       uint8_t tag[RADIANT_SEC_BLOCK_BYTES])
{
	int rc;

	if (k == NULL || tag == NULL) {
		return RADIANT_SEC_EINVAL;
	}
	rc = radiant_sec_cmac(k, in, len, tag);
	radiant_sec_wipe(in, len);
	return rc;
}

static size_t mac_head(uint8_t *in, uint8_t dir, uint8_t type, uint8_t slot)
{
	in[0] = RADIANT_SEC_DOM_PROVENANCE_MAC;
	in[1] = dir;
	in[2] = type;
	in[3] = slot;
	return 4u;
}

int radiant_sec_prov_mac_checkpoint(const struct radiant_sec_key *k, uint8_t slot,
				    uint32_t tick, uint8_t t_code, uint32_t acc,
				    uint16_t epoch, uint8_t tag[RADIANT_SEC_BLOCK_BYTES])
{
	uint8_t in[15];
	size_t n = mac_head(in, RADIANT_SEC_COMPAT_SUBTYPE_PROV_D2V, 0x00u, slot);

	put_u32le(in + n, tick);
	n += 4u;
	in[n++] = t_code;
	put_u32le(in + n, acc);
	n += 4u;
	in[n++] = (uint8_t)epoch;
	in[n++] = (uint8_t)(epoch >> 8);
	return mac(k, in, n, tag);
}

int radiant_sec_prov_mac_state(const struct radiant_sec_key *k, uint8_t slot,
			       uint32_t eff_tick, uint16_t epoch,
			       uint8_t tag[RADIANT_SEC_BLOCK_BYTES])
{
	uint8_t in[10];
	size_t n = mac_head(in, RADIANT_SEC_COMPAT_SUBTYPE_PROV_D2V, 0x01u, slot);

	put_u32le(in + n, eff_tick);
	n += 4u;
	in[n++] = (uint8_t)epoch;
	in[n++] = (uint8_t)(epoch >> 8);
	return mac(k, in, n, tag);
}

int radiant_sec_prov_mac_t_change(const struct radiant_sec_key *k, uint8_t slot,
				  uint32_t eff_tick, uint8_t granted_t,
				  uint8_t refused, uint8_t end_reason,
				  uint32_t counter, uint8_t tag[RADIANT_SEC_BLOCK_BYTES])
{
	uint8_t in[15];
	size_t n = mac_head(in, RADIANT_SEC_COMPAT_SUBTYPE_PROV_D2V, 0x02u, slot);

	put_u32le(in + n, eff_tick);
	n += 4u;
	in[n++] = granted_t;
	in[n++] = refused;
	in[n++] = end_reason;
	put_u32le(in + n, counter);
	n += 4u;
	return mac(k, in, n, tag);
}

int radiant_sec_prov_mac_echo(const struct radiant_sec_key *k, uint8_t slot,
			      uint32_t counter, uint32_t device_time,
			      uint8_t tag[RADIANT_SEC_BLOCK_BYTES])
{
	uint8_t in[12];
	size_t n = mac_head(in, RADIANT_SEC_COMPAT_SUBTYPE_PROV_D2V, 0x03u, slot);

	put_u32le(in + n, counter);
	n += 4u;
	put_u32le(in + n, device_time);
	n += 4u;
	return mac(k, in, n, tag);
}

int radiant_sec_prov_mac_final(const struct radiant_sec_key *k, uint8_t slot,
			       uint32_t counter, uint32_t device_time,
			       uint32_t acc, uint16_t epoch,
			       uint8_t tag[RADIANT_SEC_BLOCK_BYTES])
{
	uint8_t in[18];
	size_t n = mac_head(in, RADIANT_SEC_COMPAT_SUBTYPE_PROV_D2V, 0x04u, slot);

	put_u32le(in + n, counter);
	n += 4u;
	put_u32le(in + n, device_time);
	n += 4u;
	put_u32le(in + n, acc);
	n += 4u;
	in[n++] = (uint8_t)epoch;
	in[n++] = (uint8_t)(epoch >> 8);
	return mac(k, in, n, tag);
}

int radiant_sec_prov_mac_control(const struct radiant_sec_key *k, uint8_t sub_op,
				 uint8_t slot, uint8_t t_code, uint32_t counter,
				 uint8_t tag[RADIANT_SEC_BLOCK_BYTES])
{
	uint8_t in[9];
	size_t n = 0u;

	/* control = dom || 0x06 || sub_op || slot || T_code || counter. */
	in[n++] = RADIANT_SEC_DOM_PROVENANCE_MAC;
	in[n++] = RADIANT_SEC_COMPAT_SUBTYPE_PROV_V2D;
	in[n++] = sub_op;
	in[n++] = slot;
	in[n++] = t_code;
	put_u32le(in + n, counter);
	n += 4u;
	return mac(k, in, n, tag);
}

/* ── Introspection ─────────────────────────────────────────────────────── */

void radiant_sec_prov_get_stats(struct radiant_sec_prov_stats *out)
{
	if (out != NULL) {
		*out = s.stats;
	}
}

bool radiant_sec_prov_cert(uint8_t out[RADIANT_SEC_PROV_CERT_BYTES])
{
	if (!s.have_cert || out == NULL) {
		return false;
	}
	memcpy(out, s.cert, RADIANT_SEC_PROV_CERT_BYTES);
	return true;
}

uint32_t radiant_sec_prov_boot_counter(void)
{
	return s.boot_counter;
}

uint32_t radiant_sec_prov_statement_counter(void)
{
	return s.stmt_ctr;
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_TEST_HOOKS)
void radiant_sec_prov_test_resend_max(uint32_t max)
{
	test_resend_max = max;
}

void radiant_sec_prov_test_statement_counter(uint32_t ctr)
{
	s.stmt_ctr = ctr;
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ)
int radiant_sec_prov_test_large_object(uint32_t now_ms, uint8_t kind, uint8_t subtype,
				       const uint8_t *data, uint16_t len)
{
	housekeeping(now_ms);
	if (!radiant_sec_prov_serving()) {
		return RADIANT_SEC_ESTATE;
	}
	if (device_sending()) {
		return RADIANT_SEC_EAGAIN;
	}
	preempt_holding();
	if (!start_large(now_ms, kind, subtype, data, len)) {
		return RADIANT_SEC_EINVAL;
	}
	update_hint();
	return RADIANT_SEC_OK;
}
#endif
#endif

#endif /* CONFIG_RADIANT_SEC_PROVENANCE */
