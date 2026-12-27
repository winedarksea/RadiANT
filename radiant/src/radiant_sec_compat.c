/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_sec_compat - the two attestation tags of docs/radiant-security-compat.md
 * section 11.4, as bytes in and bytes out.
 *
 * Clean-room, derived from docs/decisions.md#adr-0008
 * and docs/radiant-security-compat.md section 11.4 only; nothing here derives from
 * any ANT+ device profile document, sdk-ant, or libant.a. See
 * docs/decisions.md#adr-0002.
 *
 * The three tag functions are pure (arguments in, tag out); everything below
 * them holds per-channel state (due pages, window contents, seen counters,
 * receiver epoch).
 *
 * Deliberately absent: any page number (the emit hook returns a SUBTYPE and
 * fills bytes [1..7]; the layer above composes byte [0]), any field name
 * (messages here are eight opaque bytes), any clock (every instant is an
 * argument), any scheduler (this only answers whether an already-told-about
 * slot owes an attestation page).
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/sys/atomic.h>
#include <zephyr/toolchain.h>

#include <radiant/radiant_sec_compat.h>

#if defined(CONFIG_RADIANT_SEC_COMPAT)

/* N in {4, 8, 16, 32}: inside range with a single bit set. N is the airtime
 * cost, verification latency, and amplification factor at once. */
static bool window_is_legal(uint8_t n)
{
	return n >= RADIANT_SEC_COMPAT_N_MIN &&
	       n <= RADIANT_SEC_COMPAT_N_MAX &&
	       (n & (uint8_t)(n - 1u)) == 0u;
}

void radiant_sec_compat_nonce_block(uint8_t out[RADIANT_SEC_BLOCK_BYTES],
				    uint32_t epoch, uint16_t devnum,
				    uint32_t counter, uint8_t sub)
{
	if (out == NULL || sub == 0u || sub > 0x0Fu) {
		return;
	}

	/* Built by the shared helper and extended, not laid out again here -
	 * two copies of a byte layout eventually drift. */
	radiant_sec_nonce_block(out, epoch, devnum, (uint16_t)counter,
				RADIANT_SEC_DOM_COMPAT_MAC);
	out[9] = sub;
	/* The high half: zero for every 16-bit counter, Tier II's window index
	 * past 65535 otherwise, so that index never repeats inside an epoch. */
	out[10] = (uint8_t)(counter >> 16);
	out[11] = (uint8_t)(counter >> 24);
}

/* One CMAC over a nonce block and the covered bytes, truncated to `taglen`: the
 * shape of every tag in this file (Tier I covers nothing past the nonce, Tier II
 * its window, the announcement and the command their message). One copy of the
 * pipeline rather than one per tag. */
static int tagged(const struct radiant_sec_key *k, uint32_t epoch,
		  uint16_t devnum, uint32_t counter, uint8_t sub,
		  const uint8_t *msg, size_t len, uint8_t *out, uint8_t taglen)
{
	struct radiant_sec_cmac_ctx ctx;
	uint8_t block[RADIANT_SEC_BLOCK_BYTES];
	uint8_t tag[RADIANT_SEC_BLOCK_BYTES];
	int     rc;

	radiant_sec_compat_nonce_block(block, epoch, devnum, counter, sub);

	rc = radiant_sec_cmac_init(&ctx, k);
	if (rc == RADIANT_SEC_OK) {
		rc = radiant_sec_cmac_update(&ctx, block, sizeof(block));
	}
	if (rc == RADIANT_SEC_OK) {
		rc = radiant_sec_cmac_update(&ctx, msg, len);
	}
	if (rc == RADIANT_SEC_OK) {
		rc = radiant_sec_cmac_final(&ctx, tag);
	}
	if (rc == RADIANT_SEC_OK) {
		memcpy(out, tag, taglen);
	}

	radiant_sec_wipe(&ctx, sizeof(ctx));
	radiant_sec_wipe(tag, sizeof(tag));
	radiant_sec_wipe(block, sizeof(block));
	return rc;
}

int radiant_sec_compat_tier1_tag(const struct radiant_sec_key *k_auth,
				 uint32_t epoch, uint16_t devnum,
				 uint16_t att_counter,
				 uint8_t out[RADIANT_SEC_COMPAT_TIER_I_TAG_BYTES])
{
	if (k_auth == NULL || out == NULL) {
		return RADIANT_SEC_EINVAL;
	}

	/* The message IS the nonce and there is nothing after it. That single
	 * fact is the tier: with no payload covered, a delivered tag verifies
	 * whatever else was lost. The eleven bytes not sent are as secret as
	 * the key that made them, and tagged() wipes them. */
	return tagged(k_auth, epoch, devnum, att_counter,
		      RADIANT_SEC_COMPAT_SUBTYPE_TIER_I, NULL, 0u, out,
		      RADIANT_SEC_COMPAT_TIER_I_TAG_BYTES);
}

/* The MAC over `count` covered messages. A window is n-1 of them, or up to
 * COMPAT_WIN_EXTRA more when it closes late (see the stream section). The
 * covered bytes are streamed through the CMAC, never copied, which is why
 * there is no buffer for them here. */
static int tier2_mac(const struct radiant_sec_key *k_auth, uint32_t epoch,
		     uint16_t devnum, uint32_t window_index,
		     const uint8_t *msgs, uint8_t count,
		     uint8_t out[RADIANT_SEC_COMPAT_TIER_II_TAG_BYTES])
{
	return tagged(k_auth, epoch, devnum, window_index,
		      RADIANT_SEC_COMPAT_SUBTYPE_TIER_II, msgs,
		      (size_t)count * RADIANT_SEC_COMPAT_MSG_BYTES, out,
		      RADIANT_SEC_COMPAT_TIER_II_TAG_BYTES);
}

int radiant_sec_compat_tier2_tag(const struct radiant_sec_key *k_auth,
				 uint32_t epoch, uint16_t devnum,
				 uint32_t window_index, const uint8_t *msgs,
				 uint8_t n,
				 uint8_t out[RADIANT_SEC_COMPAT_TIER_II_TAG_BYTES])
{
	if (k_auth == NULL || msgs == NULL || out == NULL ||
	    !window_is_legal(n)) {
		return RADIANT_SEC_EINVAL;
	}
	return tier2_mac(k_auth, epoch, devnum, window_index, msgs,
			 (uint8_t)(n - 1u), out);
}

/*
 * ═══════════════════════════════════════════════════════════════════════════
 * The stream
 * ═══════════════════════════════════════════════════════════════════════════
 */

#define COMPAT_MAX_CH   CONFIG_RADIANT_SEC_COMPAT_MAX_CHANNELS
#define COMPAT_MSG      RADIANT_SEC_COMPAT_MSG_BYTES
/* A Tier II window is N-1 covered messages and then its tag. The tag goes out
 * in the first slot the seam offers once N-1 have gone, and the seam never
 * offers two slots of every 121 (messages 119 and 120, the common pages), so a
 * tag due on one of them is OWED past them: those messages join the window and
 * the tag follows. COMPAT_WIN_EXTRA is the most that can be, on both sides. */
#define COMPAT_WIN_EXTRA 2u
#define COMPAT_WIN_MAX  ((RADIANT_SEC_COMPAT_N_MAX - 1 + COMPAT_WIN_EXTRA) * COMPAT_MSG)
#define COMPAT_US_PER_S 1000000u

struct compat_ctx {
	bool     used;
	uint8_t  ch;

	uint8_t  switches;
	uint8_t  n;        /* the Tier II window */
	uint16_t t_s;      /* Tier I's interval, in seconds */

	uint16_t period_counts;
	uint16_t devnum;       /* on air, in the nonce */
	uint16_t base_devnum;  /* provisioning time, in the KDF */

	bool     epoch_set;
	/* The sender claimed compat on this channel: an attestation page
	 * verified, or radiant_sec_compat_rx_claim() matched a beacon's hint.
	 * Until then a failed attestation page is foreign, not a forgery
	 * (radiant_sec_compat.h). Outside the RX block on purpose: it says what
	 * the sender is, so an epoch change keeps it and only set_key() and
	 * release clear it. */
	bool     claimed;
	/* base_epoch is what was set/adopted; `wraps` is rollovers since;
	 * epoch = base_epoch + wraps. Kept apart so a wrap is reproducible
	 * from time alone rather than requiring witnessed history. */
	uint32_t base_epoch;
	uint32_t wraps;
	uint32_t epoch;
	/* The epoch ceiling, inverted so zero means none (radiant_sec.c's
	 * ceil_inv, same reasons and rules). */
	atomic_t ceil_inv;
	/* Where base_epoch began, in the caller's clock. Signed: a receiver
	 * learns it from the air (rx_tier1), and a sensor up for days before
	 * the receiver booted began before the receiver's clock's zero. */
	int64_t  anchor_us;

	struct radiant_sec_key k_root;
	struct radiant_sec_key k_auth;
	struct radiant_sec_key k_id;

	/* ── TX ── */
	uint32_t tx_msgs;               /* transmitted messages since the anchor */
	uint8_t  tx_win[COMPAT_WIN_MAX];
	uint8_t  tx_fill;               /* messages in the open window */
	bool     tx_closing;            /* the body just handed out is a Tier II
					 * tag, so the message it becomes closes
					 * the window instead of joining it */
	uint32_t tx_t1_last;
	bool     tx_t1_any;

	/* ── RX ── rx_forget() clears rx_win up to stats as one block, so
	 * anything a receiver learns under a key or epoch belongs in here. */
	uint8_t  rx_win[COMPAT_WIN_MAX];
	uint8_t  rx_absorbed;
	bool     rx_overflow;           /* more messages than the window covers,
					 * which is a lost tag page or an
					 * injected message and is unverifiable
					 * either way */
	uint32_t rx_t1_last;
	bool     rx_t1_any;
	bool     rx_t1_ok;              /* at least one Tier I page VERIFIED */
	uint64_t rx_t1_us;              /* ...and when, for the staleness rule */
	uint32_t rx_t2_last;            /* Tier II's floor: the last VERIFIED
					 * window index, in full */
	bool     rx_t2_any;
	bool     rx_t2_ok;              /* the last Tier II window VERIFIED */
	uint64_t rx_t2_us;              /* ...and when, for the staleness rule */

	enum radiant_sec_verdict        last_verdict;
	struct radiant_sec_compat_stats stats;
};

/* No channel -> context map: skipping it keeps this file free of
 * radiant_channel.h and the HAL header behind it. */
static struct compat_ctx compat[COMPAT_MAX_CH];

static struct compat_ctx *ctx_of(uint8_t ch)
{
	uint8_t i;

	for (i = 0u; i < COMPAT_MAX_CH; i++) {
		if (compat[i].used && compat[i].ch == ch) {
			return &compat[i];
		}
	}
	return NULL;
}

static bool ctx_armed(const struct compat_ctx *c)
{
	return c != NULL && c->used && c->epoch_set &&
	       (c->switches & (uint8_t)(RADIANT_SEC_COMPAT_SW_TIER_I |
				       RADIANT_SEC_COMPAT_SW_TIER_II)) != 0u;
}

/* Everything a receiver has learned under the held key and epoch: the open
 * Tier II window, both tiers' floors and freshness, and the last verdict - the
 * RX block of compat_ctx, last_verdict included, and nothing past it. Zero is
 * every field's "nothing learned", CLEAR included.
 *
 * The range is pinned at both ends, so a field added later lands visibly in or
 * out of it: rx_win directly follows the last TX field (a byte array has no
 * padding before it), last_verdict ends within stats' alignment padding, and
 * stats is the last member, so nothing can sit after the cleared block
 * unnoticed. */
#define COMPAT_RX_FROM offsetof(struct compat_ctx, rx_win)
#define COMPAT_RX_TO   offsetof(struct compat_ctx, stats)

BUILD_ASSERT(RADIANT_SEC_VERDICT_CLEAR == 0);
BUILD_ASSERT(COMPAT_RX_FROM == offsetof(struct compat_ctx, tx_t1_any) +
			       sizeof(bool));
BUILD_ASSERT(offsetof(struct compat_ctx, last_verdict) +
	     sizeof(enum radiant_sec_verdict) <= COMPAT_RX_TO &&
	     COMPAT_RX_TO - offsetof(struct compat_ctx, last_verdict) -
	     sizeof(enum radiant_sec_verdict) <
	     __alignof__(struct radiant_sec_compat_stats));
BUILD_ASSERT(COMPAT_RX_TO + sizeof(struct radiant_sec_compat_stats) <=
	     sizeof(struct compat_ctx) &&
	     sizeof(struct compat_ctx) - COMPAT_RX_TO -
	     sizeof(struct radiant_sec_compat_stats) <
	     __alignof__(struct compat_ctx));

static void rx_forget(struct compat_ctx *c)
{
	/* Through the struct's bytes, not past the end of rx_win[]. */
	memset((uint8_t *)c + COMPAT_RX_FROM, 0, COMPAT_RX_TO - COMPAT_RX_FROM);
}

static void stat_bump(uint32_t *counter)
{
	if (*counter != UINT32_MAX) {
		(*counter)++;
	}
}

/* Unsigned subtraction, then signed: modular rather than undefined, and exact
 * for any two instants less than 2^63 us apart. */
static uint64_t elapsed_us(const struct compat_ctx *c, uint64_t now_us)
{
	int64_t d = (int64_t)(now_us - (uint64_t)c->anchor_us);

	return (d > 0) ? (uint64_t)d : 0u;
}

static uint64_t interval_us_of(const struct compat_ctx *c)
{
	return (uint64_t)c->t_s * COMPAT_US_PER_S;
}

static uint64_t period_us_of(const struct compat_ctx *c)
{
	return ((uint64_t)c->period_counts * COMPAT_US_PER_S) / 32768u;
}

/* Tier I's counter: intervals of T seconds since the epoch anchor, derived
 * from time on both sides rather than carried per-packet. */
static uint32_t interval_index(const struct compat_ctx *c, uint64_t now_us)
{
	uint64_t t_us = interval_us_of(c);

	if (t_us == 0u) {
		return 0u;
	}
	return (uint32_t)(elapsed_us(c, now_us) / t_us);
}

/* The transmitted-message index time says we should be at - D4's rule, applied
 * to a channel whose messages carry no counter of their own. */
static uint32_t msg_index(const struct compat_ctx *c, uint64_t now_us)
{
	uint64_t period_us;

	if (c->period_counts == 0u) {
		return 0u;
	}
	period_us = period_us_of(c);
	if (period_us == 0u) {
		return 0u;
	}
	return (uint32_t)(elapsed_us(c, now_us) / period_us);
}

/*
 * Full counter from the low bits on the air plus the index time expects:
 * pick the rollover nearest to what time says. `span` is 0x10000 for Tier I
 * (two-byte page) and 0x100 for Tier II (one-byte page). A receiver joining
 * mid-stream is normal and has no arrival history to count from.
 */
static uint32_t resolve_low(uint32_t expected, uint32_t low, uint32_t span)
{
	uint32_t base = expected & ~(span - 1u);
	uint32_t best = base + low;
	uint32_t best_err = (best > expected) ? (best - expected)
					     : (expected - best);
	uint32_t cand;
	uint32_t err;

	if (base >= span) {
		cand = base - span + low;
		err = (cand > expected) ? (cand - expected) : (expected - cand);
		if (err < best_err) {
			best = cand;
			best_err = err;
		}
	}
	cand = base + span + low;
	err = (cand > expected) ? (cand - expected) : (expected - cand);
	if (err < best_err) {
		best = cand;
	}
	return best;
}

static int derive_auth(struct compat_ctx *c)
{
	radiant_sec_key_destroy(&c->k_auth);
	return radiant_sec_kdf(&c->k_root, RADIANT_SEC_LABEL_AUTH, c->epoch,
			       c->base_devnum, &c->k_auth);
}

/*
 * D14, on the compat surface: a counter wrap advances the epoch by one on
 * both sides and re-derives the keys.
 *
 * Only Tier I's counter drives the epoch: it is purely a function of elapsed
 * time, so it stays reproducible even with no Tier II page ever heard. The
 * Tier II window index is 32 bits in the nonce instead, so it neither drives
 * the epoch nor repeats inside one.
 */
/* May the epoch move to base_epoch + wraps? EINVAL past the headroom; EAGAIN
 * past the authority's ceiling (radiant-security.md 3.5: refused, not spent,
 * and the authority is told which epoch is wanted). Overflow is excluded by
 * the first test. Every epoch move in this file asks this first. */
static int wraps_allowed(struct compat_ctx *c, uint32_t wraps)
{
	if ((uint64_t)c->base_epoch + wraps >
	    (uint64_t)0xFFFFFFFFu - RADIANT_SEC_EPOCH_HEADROOM) {
		return RADIANT_SEC_EINVAL;
	}
	if (c->base_epoch + wraps > ~(uint32_t)c->ceil_inv) {
		radiant_sec_compat_epoch_wanted(c->ch, c->base_epoch + wraps);
		return RADIANT_SEC_EAGAIN;
	}
	return RADIANT_SEC_OK;
}

/* ...and the move itself, wherever it is made; K_auth is the caller's. */
static void wraps_commit(struct compat_ctx *c, uint32_t wraps)
{
	c->wraps = wraps;
	c->epoch = c->base_epoch + wraps;
	stat_bump(&c->stats.epoch_advances);
	if (c->ceil_inv != 0u) {
		radiant_sec_compat_epoch_advanced(c->ch, c->epoch);
	}
}

static int apply_wraps(struct compat_ctx *c, uint32_t wraps)
{
	int rc;

	if (wraps == c->wraps) {
		return RADIANT_SEC_OK;
	}
	rc = wraps_allowed(c, wraps);
	if (rc != RADIANT_SEC_OK) {
		return rc;
	}
	wraps_commit(c, wraps);
	return derive_auth(c);
}

/* ── Weak delivery hooks ────────────────────────────────────────────────── */

__weak void radiant_sec_compat_epoch_advanced(uint8_t ch, uint32_t epoch)
{
	(void)ch;
	(void)epoch;
}

__weak void radiant_sec_compat_epoch_wanted(uint8_t ch, uint32_t epoch)
{
	(void)ch;
	(void)epoch;
}

__weak void radiant_sec_compat_verdict(uint8_t ch, uint8_t sub, uint16_t counter,
				       enum radiant_sec_verdict verdict)
{
	(void)ch;
	(void)sub;
	(void)counter;
	(void)verdict;
}

/* ── Configuration ──────────────────────────────────────────────────────── */

#if defined(CONFIG_ZTEST)
/* Test-only seam, in ztest images only: a failure returned here stands in for
 * the K_id derivation failing in set_key (an opaque backend out of key slots),
 * which the portable backend cannot do on demand. */
int radiant_sec_compat_test_kid_fault(void);

__weak int radiant_sec_compat_test_kid_fault(void)
{
	return RADIANT_SEC_OK;
}
#endif

int radiant_sec_compat_set_key(uint8_t ch, const uint8_t *root, size_t bits,
			       uint16_t base_devnum)
{
	struct compat_ctx *c;
	uint8_t            i;
	int                rc;
	bool               fresh = false;

	if (root == NULL) {
		return RADIANT_SEC_EINVAL;
	}

	c = ctx_of(ch);
	if (c == NULL) {
		fresh = true;
		for (i = 0u; i < COMPAT_MAX_CH; i++) {
			if (!compat[i].used) {
				memset(&compat[i], 0, sizeof(compat[i]));
				compat[i].used = true;
				compat[i].ch = ch;
				compat[i].n = RADIANT_SEC_COMPAT_N_DEFAULT;
				compat[i].t_s = RADIANT_SEC_COMPAT_T_DEFAULT_S;
				compat[i].switches =
					RADIANT_SEC_COMPAT_SW_TIER_I;
				c = &compat[i];
				break;
			}
		}
		if (c == NULL) {
			return RADIANT_SEC_ENOTSUP;
		}
	} else {
		bool same = false;

		/* The same root and base device number again is a no-op, as in
		 * radiant_sec_set_key(): the epoch, the gate and the ceiling
		 * stay, so a re-send is no way to set an older epoch. */
		rc = radiant_sec_key_same(&c->k_root, root, bits, &same);
		if (rc != RADIANT_SEC_OK) {
			return rc;
		}
		if (same && base_devnum == c->base_devnum) {
			return RADIANT_SEC_OK;
		}
		/* The old root goes before the new one is imported over it,
		 * as in radiant_sec_set_key(): destroying the handle also
		 * wipes the cached AES schedule, which radiant_sec_key_same()
		 * just left holding the old root's (review 2026-11-14). */
		radiant_sec_key_destroy(&c->k_root);
	}

	rc = radiant_sec_key_import(&c->k_root, root, bits);
	if (rc != RADIANT_SEC_OK) {
		if (fresh) {
			/* Undo the allocation rather than leave a keyless,
			 * used slot (review 2026-10-31, D1-6(b)/D2-7). */
			memset(c, 0, sizeof(*c));
		} else {
			/* The old root is gone and the new one did not take
			 * (it imported a moment ago in radiant_sec_key_same()):
			 * no root at all, so no context. */
			radiant_sec_compat_channel_release(ch);
		}
		return rc;
	}
	/* The on-air number restarts at the provisioning one with every root
	 * installed, as in radiant_sec_set_key(); the same-root no-op above
	 * returns first, so a trial number survives an idempotent re-send.
	 * Until review 2026-11-14 a non-zero on-air number outlived the root. */
	c->base_devnum = base_devnum;
	c->devnum = base_devnum;

	/* A new root is a fresh start, and a fresh start under an epoch the
	 * previous key already used is the state D3 forbids. The old root's
	 * authority (its ceiling) goes with it. Done BEFORE the derivation
	 * below, so nothing of the old root is live under the new one even
	 * for a moment. */
	c->epoch_set = false;
	c->ceil_inv = 0;
	radiant_sec_key_destroy(&c->k_auth);
	/* ...and what the old identity proved goes with it: until review
	 * 2026-11-17 item 5 a pinned stream kept reading VERIFIED off the old
	 * root's last page between here and the next set_epoch. The TX state
	 * needs no clearing here: nothing transmits or receives until
	 * set_epoch, which clears it. */
	rx_forget(c);
	c->claimed = false;

	/* K_id is epoch-less - the "id" label uses epoch 0 - so it is derived
	 * once here and survives every wrap, every recovery and every adopted
	 * epoch. That is what makes the hint search one CMAC per candidate
	 * rather than one derivation plus one CMAC. */
	radiant_sec_key_destroy(&c->k_id);
#if defined(CONFIG_ZTEST)
	rc = radiant_sec_compat_test_kid_fault();
	if (rc == RADIANT_SEC_OK)
#endif
	{
		rc = radiant_sec_kdf(&c->k_root, RADIANT_SEC_LABEL_ID, 0u,
				     base_devnum, &c->k_id);
	}
	if (rc != RADIANT_SEC_OK) {
		/* A root with no K_id is half a context: the old root is
		 * already gone, so leave none, as radiant_sec_set_key() does
		 * when its import fails (review 2026-11-14, item 4). */
		radiant_sec_compat_channel_release(ch);
		return rc;
	}
	return RADIANT_SEC_OK;
}

int radiant_sec_compat_configure(uint8_t ch, uint8_t switches, uint8_t n,
				 uint16_t t_s)
{
	struct compat_ctx *c = ctx_of(ch);

	if (c == NULL) {
		return RADIANT_SEC_ENOKEY;
	}
	if ((switches & ~(uint8_t)(RADIANT_SEC_COMPAT_SW_TIER_I |
				   RADIANT_SEC_COMPAT_SW_TIER_II |
				   RADIANT_SEC_COMPAT_SW_PIN)) != 0u) {
		return RADIANT_SEC_EINVAL;
	}
	/* N in {4, 8, 16, 32}, enumerated rather than ranged: N is the airtime
	 * cost, the verification latency and the amplification factor at once,
	 * so an unenumerated N is three surprises. */
	if ((switches & RADIANT_SEC_COMPAT_SW_TIER_II) != 0u &&
	    !window_is_legal(n)) {
		return RADIANT_SEC_EINVAL;
	}
	if (t_s < RADIANT_SEC_COMPAT_T_MIN_S || t_s > RADIANT_SEC_COMPAT_T_MAX_S) {
		return RADIANT_SEC_EINVAL;
	}

	c->switches = switches;
	if ((switches & RADIANT_SEC_COMPAT_SW_TIER_II) != 0u) {
		if (n != c->n) {
			c->rx_t2_any = false;   /* window indices change scale */
		}
		c->n = n;
	}
	if (t_s != c->t_s) {
		/* A new T changes what both the Tier I counter and the learned
		 * phase mean, so the lock goes with it and the next page
		 * re-locks instead of being judged against the old one. The
		 * re-lock clears Tier II's floor (rx_tier1). */
		c->rx_t1_any = false;
		c->rx_t1_ok = false;
	}
	c->t_s = t_s;

	/* Any window in flight was counted against a different N, so it is
	 * dropped on both sides. tx_msgs is NOT: it counts messages since the
	 * anchor, the same quantity a receiver reads off its clock
	 * (msg_index), so it moves only with the epoch. Zeroed here, every
	 * later tag carried a window index behind the receiver's - refused by
	 * the replay floor, or resolved to the wrong window - until the next
	 * epoch. The next tag after a reconfigure lands N messages on, so its
	 * index is still above the floor. */
	c->tx_closing = false;
	c->tx_fill = 0u;
	c->rx_absorbed = 0u;
	c->rx_overflow = false;
	c->rx_t2_ok = false;
	return RADIANT_SEC_OK;
}

int radiant_sec_compat_set_epoch(uint8_t ch, uint32_t epoch, uint64_t now_us,
				 uint64_t us_into_epoch, uint16_t period_counts)
{
	struct compat_ctx *c = ctx_of(ch);

	if (c == NULL) {
		return RADIANT_SEC_ENOKEY;
	}
	if (period_counts == 0u) {
		return RADIANT_SEC_EINVAL;
	}
	if (c->ceil_inv != 0) {
		return RADIANT_SEC_ESTATE;   /* an authority follows it */
	}
	if (c->epoch_set && epoch <= c->epoch) {
		return RADIANT_SEC_EINVAL;
	}
	/* Leave room for a wrap to advance into. */
	if (epoch > 0xFFFFFFFFu - RADIANT_SEC_EPOCH_HEADROOM) {
		return RADIANT_SEC_EINVAL;
	}
	/* The anchor is signed, so the difference must be representable. */
	if (us_into_epoch > (uint64_t)INT64_MAX) {
		return RADIANT_SEC_EINVAL;
	}

	c->base_epoch = epoch;
	c->wraps = 0u;
	c->epoch = epoch;
	/* Not clamped at 0: an epoch that began before this clock's zero is
	 * an ordinary state for a receiver (see rx_tier1). A sender passes
	 * us_into_epoch = 0, so its anchor is exactly now_us, as before. */
	c->anchor_us = (int64_t)(now_us - us_into_epoch);
	c->period_counts = period_counts;
	c->epoch_set = true;

	c->tx_msgs = 0u;
	c->tx_closing = false;
	c->tx_fill = 0u;
	c->tx_t1_any = false;
	rx_forget(c);

	return derive_auth(c);
}

int radiant_sec_compat_set_epoch_ceiling(uint8_t ch, uint32_t max_epoch)
{
	struct compat_ctx *c = ctx_of(ch);

	if (c == NULL) {
		return RADIANT_SEC_ENOKEY;
	}
	c->ceil_inv = (atomic_val_t)(uint32_t)~max_epoch;
	return RADIANT_SEC_OK;
}

int radiant_sec_compat_raise_epoch_ceiling(uint8_t ch, uint32_t max_epoch)
{
	struct compat_ctx *c = ctx_of(ch);
	atomic_val_t       old;

	if (c == NULL) {
		return RADIANT_SEC_ENOKEY;
	}
	do {
		old = atomic_get(&c->ceil_inv);
		if (old == 0 || (uint32_t)~max_epoch >= (uint32_t)old) {
			return RADIANT_SEC_OK;
		}
	} while (!atomic_cas(&c->ceil_inv, old,
			     (atomic_val_t)(uint32_t)~max_epoch));
	return RADIANT_SEC_OK;
}

bool radiant_sec_compat_live_twin(uint8_t ch)
{
	const struct compat_ctx *c = ctx_of(ch);
	uint8_t                  i;

	for (i = 0u; c != NULL && i < COMPAT_MAX_CH; i++) {
		const struct compat_ctx *o = &compat[i];

		if (o != c && o->used && (o->epoch_set || o->ceil_inv != 0) &&
		    o->base_devnum == c->base_devnum &&
		    radiant_sec_keys_match(&o->k_root, &c->k_root)) {
			return true;
		}
	}
	return false;
}

int radiant_sec_compat_set_devnum(uint8_t ch, uint16_t devnum)
{
	struct compat_ctx *c = ctx_of(ch);

	if (c == NULL) {
		return RADIANT_SEC_ENOKEY;
	}
	c->devnum = devnum;
	return RADIANT_SEC_OK;
}

void radiant_sec_compat_channel_release(uint8_t ch)
{
	struct compat_ctx *c = ctx_of(ch);

	if (c == NULL) {
		return;
	}
	radiant_sec_key_destroy(&c->k_root);
	radiant_sec_key_destroy(&c->k_auth);
	radiant_sec_key_destroy(&c->k_id);
	memset(c, 0, sizeof(*c));
}

void radiant_sec_compat_reset(void)
{
	uint8_t i;

	for (i = 0u; i < COMPAT_MAX_CH; i++) {
		radiant_sec_key_destroy(&compat[i].k_root);
		radiant_sec_key_destroy(&compat[i].k_auth);
		radiant_sec_key_destroy(&compat[i].k_id);
	}
	memset(compat, 0, sizeof(compat));
}

void radiant_sec_compat_get_stats(uint8_t ch,
				  struct radiant_sec_compat_stats *out)
{
	const struct compat_ctx *c = ctx_of(ch);

	if (out == NULL) {
		return;
	}
	if (c == NULL) {
		memset(out, 0, sizeof(*out));
		return;
	}
	*out = c->stats;
}

#if defined(CONFIG_RADIANT_SEC_PAIRING_X25519)
int radiant_sec_compat_wrap_root(uint8_t ch,
				 const struct radiant_sec_key *k_wrap,
				 const struct radiant_sec_key *k_mac,
				 uint8_t *out)
{
	const struct compat_ctx *c = ctx_of(ch);

	/* Enrolment delivers this root; it never replaces it. */
	if (c == NULL || c->k_root.bits == 0u) {
		return RADIANT_SEC_ENOKEY;
	}
	if (c->k_root.bits != 128u) {
		return RADIANT_SEC_ENOTSUP;
	}
	memcpy(out, c->k_root.b, RADIANT_SEC_BLOCK_BYTES);
	return radiant_sec_pair_seal(k_wrap, k_mac, out);
}

void radiant_sec_compat_stat_enrolment(uint8_t ch)
{
	struct compat_ctx *c = ctx_of(ch);

	if (c != NULL) {
		stat_bump(&c->stats.enrolments);
	}
}
#endif

enum radiant_sec_verdict radiant_sec_compat_last_verdict(uint8_t ch)
{
	const struct compat_ctx *c = ctx_of(ch);

	return (c == NULL) ? RADIANT_SEC_VERDICT_CLEAR : c->last_verdict;
}

enum radiant_sec_verdict radiant_sec_compat_stream_verdict(uint8_t ch,
							   uint64_t now_us)
{
	const struct compat_ctx *c = ctx_of(ch);
	uint64_t                 horizon;

	/* CLEAR keeps meaning "no key here", and it also means "this receiver
	 * never asked for attestation". Neither is a security claim. */
	if (c == NULL || !c->used || c->k_root.bits == 0u) {
		return RADIANT_SEC_VERDICT_CLEAR;
	}
	if ((c->switches & (uint8_t)(RADIANT_SEC_COMPAT_SW_TIER_I |
				     RADIANT_SEC_COMPAT_SW_TIER_II)) == 0u ||
	    (c->switches & RADIANT_SEC_COMPAT_SW_PIN) == 0u) {
		return RADIANT_SEC_VERDICT_CLEAR;
	}

	/* Pinned: UNVERIFIED unless something recent says otherwise. This is
	 * downgrade protection - stripping attestation off the air is noticed
	 * here instead of quietly falling back to clear. */
	if ((c->switches & RADIANT_SEC_COMPAT_SW_TIER_I) == 0u) {
		/* Tier II only: its own last window, and only while the next
		 * one could still be on its way - else stripping the tag pages
		 * leaves the stream VERIFIED forever. Not last_verdict, which a
		 * Tier I page also sets (review 2026-10-31, D2-2). */
		uint64_t period_us = period_us_of(c);

		if (!c->rx_t2_ok) {
			return RADIANT_SEC_VERDICT_UNVERIFIED;
		}
		horizon = (uint64_t)RADIANT_SEC_COMPAT_STALE_INTERVALS *
			  (uint64_t)c->n * period_us;
		return (now_us >= c->rx_t2_us + horizon)
			       ? RADIANT_SEC_VERDICT_UNVERIFIED
			       : RADIANT_SEC_VERDICT_VERIFIED;
	}
	if (!c->rx_t1_ok) {
		return RADIANT_SEC_VERDICT_UNVERIFIED;
	}
	horizon = (uint64_t)RADIANT_SEC_COMPAT_STALE_INTERVALS *
		  interval_us_of(c);
	if (now_us >= c->rx_t1_us + horizon) {
		return RADIANT_SEC_VERDICT_UNVERIFIED;
	}
	return RADIANT_SEC_VERDICT_VERIFIED;
}

/* ── Transmit ───────────────────────────────────────────────────────────── */

int radiant_sec_compat_tx_attest(uint8_t ch, uint64_t now_us, uint8_t *body,
				 uint8_t len)
{
	struct compat_ctx *c = ctx_of(ch);
	uint8_t            tag[RADIANT_SEC_COMPAT_TIER_II_TAG_BYTES];
	uint32_t           idx;
	int                rc;

	if (!ctx_armed(c)) {
		return 0;
	}
	if (body == NULL || len < RADIANT_SEC_COMPAT_BODY_BYTES) {
		return RADIANT_SEC_EINVAL;
	}

	idx = interval_index(c, now_us);
	rc = apply_wraps(c, idx >> 16);
	if (rc != RADIANT_SEC_OK) {
		return rc;
	}

	/* Tier II goes first when both fall due: its window closes at the Nth
	 * message with no slack, while Tier I's time-derived counter tolerates
	 * a slot of slip. */
	if ((c->switches & RADIANT_SEC_COMPAT_SW_TIER_II) != 0u &&
	    c->tx_fill >= (uint8_t)(c->n - 1u)) {
		uint32_t window = c->tx_msgs / c->n;

		rc = tier2_mac(&c->k_auth, c->epoch, c->devnum, window,
			       c->tx_win, c->tx_fill, tag);
		if (rc != RADIANT_SEC_OK) {
			return rc;
		}
		body[0] = (uint8_t)(window & 0xFFu);
		memcpy(&body[1], tag, RADIANT_SEC_COMPAT_TIER_II_TAG_BYTES);
		c->tx_closing = true;
		return RADIANT_SEC_COMPAT_SUBTYPE_TIER_II;
	}

	if ((c->switches & RADIANT_SEC_COMPAT_SW_TIER_I) != 0u) {
		if (!c->tx_t1_any || idx != c->tx_t1_last) {
			rc = radiant_sec_compat_tier1_tag(&c->k_auth, c->epoch,
							  c->devnum,
							  (uint16_t)(idx & 0xFFFFu),
							  tag);
			if (rc != RADIANT_SEC_OK) {
				return rc;
			}
			body[0] = (uint8_t)(idx & 0xFFu);
			body[1] = (uint8_t)((idx >> 8) & 0xFFu);
			memcpy(&body[2], tag,
			       RADIANT_SEC_COMPAT_TIER_I_TAG_BYTES);
			c->tx_t1_last = idx;
			c->tx_t1_any = true;
			return RADIANT_SEC_COMPAT_SUBTYPE_TIER_I;
		}
	}

	return 0;
}

int radiant_sec_compat_tx_sent(uint8_t ch, const uint8_t *pay, uint8_t len)
{
	struct compat_ctx *c = ctx_of(ch);

	if (!ctx_armed(c)) {
		return RADIANT_SEC_OK;
	}
	if (pay == NULL || len < COMPAT_MSG) {
		return RADIANT_SEC_EINVAL;
	}

	if ((c->switches & RADIANT_SEC_COMPAT_SW_TIER_II) != 0u) {
		if (c->tx_closing) {
			/* This message IS the tag. It closes the window rather
			 * than joining it, and the next window starts empty at
			 * the message after it. */
			c->tx_closing = false;
			c->tx_fill = 0u;
		} else if (c->tx_fill < (uint8_t)(c->n - 1u + COMPAT_WIN_EXTRA)) {
			/* Joins the window, including one sent in a slot that
			 * was owed a tag: the tag stays owed and goes in the
			 * next slot the seam offers, so a tag due on 119/120
			 * is late rather than lost. */
			memcpy(&c->tx_win[c->tx_fill * COMPAT_MSG], pay,
			       COMPAT_MSG);
			c->tx_fill++;
		}
		/* else: more late than the seam can make it. The window is no
		 * longer what a receiver counted, so its tag will not verify,
		 * which is the truth about what went on the air. */
	}
	c->tx_msgs++;
	return RADIANT_SEC_OK;
}

/* ── Receive ────────────────────────────────────────────────────────────── */

static void rx_absorb(struct compat_ctx *c, const uint8_t *pay)
{
	if ((c->switches & RADIANT_SEC_COMPAT_SW_TIER_II) == 0u) {
		return;
	}
	if (c->rx_absorbed < (uint8_t)(c->n - 1u + COMPAT_WIN_EXTRA)) {
		memcpy(&c->rx_win[c->rx_absorbed * COMPAT_MSG], pay, COMPAT_MSG);
		c->rx_absorbed++;
	} else {
		/* More messages than this window covers: tag page lost or
		 * something injected. Window is unjudgeable either way. */
		c->rx_overflow = true;
	}
}

/*
 * Tier I's phase lock.
 *
 * A compat receiver is never told where the sensor's epoch began: a hostless
 * strap anchors on its own boot, and adopt_epoch() changes the epoch but
 * not the receiver's guess at the phase. So the anchor is learned from the
 * air, and it is the EARLIEST phase any verified page has proven. A genuine
 * page arrives at obs = t_sync - counter x T = A + d, where d is the sender's
 * slot slip (0..~4 periods: Tier II pre-empts a slot, and radiant_profile_compat.c's
 * seam never offers messages 119/120). A replayed page arrives at
 * A + d + delay. So obs >= A always, and only a VERIFIED page moves the
 * anchor, as in the spread MAC's rx_close_window():
 *
 *   earlier, in full - a keyless attacker cannot make a counter the sensor has
 *     not reached yet, so this cannot be forged, and it heals a receiver whose
 *     first contact was a recording;
 *   later, by at most SLEW per page and only past JITTER - that is drift.
 *
 * JITTER = 4 periods, the sender's slot slip; test_profile_compat.c measures
 * the real seam against it. SLEW = T / 4096 (~244 ppm per interval), more than
 * twice the 100 ppm relative crystal drift at every T from 1 to 3600 s; it is
 * also the most an attacker who jams each page and replays it late can drag
 * the anchor per interval, the same class of limit as the spread MAC's
 * period / 16. SLACK = 2 x JITTER + SLEW (~2 s at 4 Hz): an anchor lagging by
 * up to JITTER plus one interval's drift, and a page slipped by JITTER.
 *
 * What the first page after first contact cannot prove is freshness: it covers
 * no payload and no receiver nonce, and the receiver shares no clock with the
 * sensor (docs/radiant-security.md 7.6).
 *
 * Free with the lock, and with no code of their own: Tier II's window
 * resolution (msg_index), announce_verify() and cmd_tag() all read the same
 * anchor, so once Tier I has locked they are right too.
 */
#define COMPAT_JITTER_PERIODS 4u
#define COMPAT_SLEW_SHIFT     12u

/* A failed attestation page from a sender that never claimed compat: another
 * vendor's page on the same number, so counted apart and reported as nothing -
 * no verdict hook, last_verdict untouched (radiant_sec_compat.h). */
static int rx_foreign(struct compat_ctx *c)
{
	stat_bump(&c->stats.foreign);
	return RADIANT_SEC_EFOREIGN;
}

/* The tail both tiers' verdicts share: record it, tell the port, answer. */
static int rx_verdict(struct compat_ctx *c, uint8_t sub, uint16_t index,
		      enum radiant_sec_verdict verdict)
{
	c->last_verdict = verdict;
	radiant_sec_compat_verdict(c->ch, sub, index, verdict);
	return (verdict == RADIANT_SEC_VERDICT_VERIFIED) ? RADIANT_SEC_OK
							 : RADIANT_SEC_EBADMAC;
}

static int rx_tier1(struct compat_ctx *c, const uint8_t *pay, uint64_t t_sync)
{
	struct radiant_sec_key        tmp;
	const struct radiant_sec_key *k;
	uint8_t                       tag[RADIANT_SEC_COMPAT_TIER_I_TAG_BYTES];
	enum radiant_sec_verdict      verdict;
	uint64_t                      t_us = interval_us_of(c);
	int64_t                       jitter;
	int64_t                       slew;
	int64_t                       obs;
	int64_t                       err;
	uint32_t                      cand[2];
	uint32_t                      full;
	uint32_t                      wraps;
	uint8_t                       i;
	int                           rc = RADIANT_SEC_OK;
	bool                          ok = false;

	jitter = (int64_t)(COMPAT_JITTER_PERIODS * period_us_of(c));
	slew = (int64_t)(t_us >> COMPAT_SLEW_SHIFT);

	/*
	 * The counters to try: cand[0] first, cand[1] only if it differs and
	 * cand[0] failed. Locked, both are the counter resolved from the lock.
	 *
	 * First contact tries the on-air bits as the counter within the held
	 * base epoch: a wrap advances the epoch, so the counter is below 65536
	 * by definition, whatever the receiver's anchor is, and its wraps of 0
	 * undo any false wrap an announce, command or Tier II call applied from
	 * the unlocked anchor. That is wrong for a receiver set_epoch'd to the
	 * sensor's BOOT epoch, phase and all, after the sensor's counter has
	 * wrapped (65536 x T in), so a page that fails is tried once more with
	 * the counter resolved from the held anchor. Floor and slack do not
	 * apply: there is no lock yet.
	 */
	cand[1] = resolve_low(interval_index(c, t_sync),
			      (uint32_t)pay[1] | ((uint32_t)pay[2] << 8),
			      0x10000u);
	cand[0] = cand[1] & 0xFFFFu;
	if (c->rx_t1_any) {
		cand[0] = cand[1];

		/* Replay is closed by the counter and the phase: the tag covers
		 * no payload, so a recorded page stays validly-tagged forever. A
		 * spent counter is the floor; a page later than the lock allows
		 * is the slack. Both are checked before the MAC, so a replay
		 * isn't counted as a forgery and can't refresh the freshness
		 * anchor. Modular, then signed, as in elapsed_us(). */
		if (cand[0] <= c->rx_t1_last) {
			stat_bump(&c->stats.tier1_replays);
			return RADIANT_SEC_EREPLAY;
		}
		err = (int64_t)(t_sync - (uint64_t)cand[0] * t_us) -
		      c->anchor_us;
		if (err > 2 * jitter + slew) {
			stat_bump(&c->stats.tier1_replays);
			return RADIANT_SEC_EREPLAY;
		}
	}

	/*
	 * A counter whose wraps differ from the held ones is checked under a key
	 * derived into a local and moved into K_auth only if its tag matches, so
	 * a page that fails every try leaves wraps, epoch and K_auth as they
	 * were and is counted once below. The second try costs one CMAC and at
	 * most one KDF, on first contact only. An epoch that is not allowed fails
	 * the try there; a locked receiver returns the refusal to its caller.
	 */
	memset(&tmp, 0, sizeof(tmp));
	full = cand[0];
	wraps = c->wraps;
	for (i = 0u; i < 2u && !ok; i++) {
		if (i == 1u && cand[1] == cand[0]) {
			break;
		}
		full = cand[i];
		wraps = full >> 16;
		k = &c->k_auth;
		if (wraps != c->wraps) {
			rc = wraps_allowed(c, wraps);
			if (rc != RADIANT_SEC_OK) {
				if (!c->rx_t1_any) {
					rc = RADIANT_SEC_OK;
				}
				break;
			}
			radiant_sec_key_destroy(&tmp);
			rc = radiant_sec_kdf(&c->k_root, RADIANT_SEC_LABEL_AUTH,
					     c->base_epoch + wraps,
					     c->base_devnum, &tmp);
			if (rc != RADIANT_SEC_OK) {
				break;
			}
			k = &tmp;
		}
		rc = radiant_sec_compat_tier1_tag(k, c->base_epoch + wraps,
						  c->devnum,
						  (uint16_t)(full & 0xFFFFu), tag);
		if (rc != RADIANT_SEC_OK) {
			break;
		}
		ok = radiant_sec_ct_equal(tag, &pay[3], sizeof(tag));
	}
	radiant_sec_wipe(tag, sizeof(tag));
	if (ok && wraps != c->wraps) {
		/* Moved, not re-derived: the handle is plain bytes and an import
		 * serial, and the serial goes with it. Zeroed rather than
		 * destroyed so the AES schedule just built for it survives. */
		radiant_sec_key_destroy(&c->k_auth);
		c->k_auth = tmp;
		memset(&tmp, 0, sizeof(tmp));
		wraps_commit(c, wraps);
	}
	radiant_sec_key_destroy(&tmp);
	if (rc != RADIANT_SEC_OK) {
		return rc;
	}

	obs = (int64_t)(t_sync - (uint64_t)full * t_us);
	err = obs - c->anchor_us;
	if (ok) {
		verdict = RADIANT_SEC_VERDICT_VERIFIED;
		stat_bump(&c->stats.tier1_verified);
		/* On first contact a held anchor already within JITTER before
		 * the page is kept, so a receiver whose host does know the phase
		 * gains no slot-slip offset; any other is replaced. Once locked,
		 * earlier is taken in full and later is slewed. */
		if (err < 0 || (!c->rx_t1_any && err > jitter)) {
			c->anchor_us = obs;
		} else if (err > jitter) {
			c->anchor_us += (err - jitter < slew) ? (err - jitter)
							       : slew;
		}
		/* A first-contact lock may move the anchor later: the one
		 * backward jump of msg_index, so Tier II's floor goes. */
		if (!c->rx_t1_any) {
			c->rx_t2_any = false;
		}
		c->rx_t1_last = full;
		c->rx_t1_any = true;
		c->rx_t1_ok = true;
		c->rx_t1_us = t_sync;
		c->claimed = true;
	} else if (!c->claimed) {
		return rx_foreign(c);
	} else {
		verdict = RADIANT_SEC_VERDICT_UNVERIFIED;
		stat_bump(&c->stats.tier1_unverified);
	}

	return rx_verdict(c, RADIANT_SEC_COMPAT_SUBTYPE_TIER_I,
			  (uint16_t)(full & 0xFFFFu), verdict);
}

static int rx_tier2(struct compat_ctx *c, const uint8_t *pay, uint64_t t_sync)
{
	uint8_t                  tag[RADIANT_SEC_COMPAT_TIER_II_TAG_BYTES];
	enum radiant_sec_verdict verdict = RADIANT_SEC_VERDICT_UNVERIFIED;
	uint32_t                 window;
	int                      rc;

	if ((c->switches & RADIANT_SEC_COMPAT_SW_TIER_II) == 0u) {
		return RADIANT_SEC_ENOTSUP;
	}

	window = resolve_low(msg_index(c, t_sync) / c->n, pay[1], 0x100u);

	rc = apply_wraps(c, interval_index(c, t_sync) >> 16);
	if (rc != RADIANT_SEC_OK) {
		return rc;
	}

	/* The floor, as Tier I's: a window at or below the last verified one is
	 * a replay, refused before the CMAC and counted apart from a forgery.
	 * It still closes the window, so the next one starts clean. */
	if (c->rx_t2_any && window <= c->rx_t2_last) {
		stat_bump(&c->stats.tier2_replays);
		c->rx_absorbed = 0u;
		c->rx_overflow = false;
		return RADIANT_SEC_EREPLAY;
	}

	/* Judged on what arrived; a hole is not a forgery. A window CMAC is
	 * not self-synchronising under loss the way the spread tag is - the
	 * reason this tier is off by default. */
	if (!c->rx_overflow && c->rx_absorbed >= (uint8_t)(c->n - 1u)) {
		rc = tier2_mac(&c->k_auth, c->epoch, c->devnum, window,
			       c->rx_win, c->rx_absorbed, tag);
		if (rc == RADIANT_SEC_OK &&
		    radiant_sec_ct_equal(tag, &pay[2], sizeof(tag))) {
			verdict = RADIANT_SEC_VERDICT_VERIFIED;
		}
		radiant_sec_wipe(tag, sizeof(tag));
	}

	/* The next window starts clean whatever this one's verdict was, which
	 * is what bounds the damage of one lost packet to one window. */
	c->rx_absorbed = 0u;
	c->rx_overflow = false;

	if (verdict == RADIANT_SEC_VERDICT_VERIFIED) {
		stat_bump(&c->stats.tier2_verified);
		c->rx_t2_last = window;
		c->rx_t2_any = true;
		c->claimed = true;
	} else if (!c->claimed) {
		return rx_foreign(c);
	} else {
		stat_bump(&c->stats.tier2_unverified);
	}

	c->rx_t2_ok = (verdict == RADIANT_SEC_VERDICT_VERIFIED);
	if (c->rx_t2_ok) {
		c->rx_t2_us = t_sync;
	}
	return rx_verdict(c, RADIANT_SEC_COMPAT_SUBTYPE_TIER_II,
			  (uint16_t)(window & 0xFFFFu), verdict);
}

int radiant_sec_compat_rx(uint8_t ch, uint8_t sub, const uint8_t *pay,
			  uint8_t len, uint64_t t_sync)
{
	struct compat_ctx *c = ctx_of(ch);

	if (c == NULL || !c->used) {
		return RADIANT_SEC_ENOKEY;
	}
	if (!c->epoch_set) {
		return RADIANT_SEC_EINVAL;
	}
	if (pay == NULL || len < COMPAT_MSG) {
		return RADIANT_SEC_EINVAL;
	}
	/* A context that has transmitted does not receive (review 2026-11-13
	 * item 4): rx_tier1() may move the epoch, backwards too on first
	 * contact, and a reflected Tier I page would otherwise move the epoch
	 * this channel attests under. The radiant_sec.c master refusal's
	 * compat twin. */
	if (c->tx_t1_any || c->tx_msgs != 0u || c->ceil_inv != 0) {
		return RADIANT_SEC_EINVAL;
	}

	/* Everything but the tag page is covered (Tier I page, beacon, common
	 * pages): the window is N consecutive transmitted messages, not N
	 * data messages, so a receiver just counts rather than classifying. */
	if (sub != RADIANT_SEC_COMPAT_SUBTYPE_TIER_II) {
		rx_absorb(c, pay);
	}

	if (sub == 0u) {
		return RADIANT_SEC_OK;
	}
	if (sub == RADIANT_SEC_COMPAT_SUBTYPE_TIER_I) {
		return rx_tier1(c, pay, t_sync);
	}
	if (sub == RADIANT_SEC_COMPAT_SUBTYPE_TIER_II) {
		return rx_tier2(c, pay, t_sync);
	}
	return RADIANT_SEC_EINVAL;
}

static int hint_of(const struct radiant_sec_key *k_id, uint32_t epoch,
		   uint8_t out[RADIANT_SEC_COMPAT_HINT_BYTES]);

int radiant_sec_compat_rx_claim(uint8_t ch,
				const uint8_t hint[RADIANT_SEC_COMPAT_HINT_BYTES])
{
	struct compat_ctx *c = ctx_of(ch);
	uint8_t            want[RADIANT_SEC_COMPAT_HINT_BYTES];
	int                rc;

	if (c == NULL || !c->used) {
		return RADIANT_SEC_ENOKEY;
	}
	if (!c->epoch_set || hint == NULL) {
		return RADIANT_SEC_EINVAL;
	}
	/* The base epoch, as the sender's beacon carries it: a sender's hint
	 * does not move with its counter wraps (radiant_profile_compat_init()). */
	rc = hint_of(&c->k_id, c->base_epoch, want);
	if (rc != RADIANT_SEC_OK) {
		return rc;
	}
	if (!radiant_sec_ct_equal(want, hint, sizeof(want))) {
		return RADIANT_SEC_EBADMAC;
	}
	c->claimed = true;
	return RADIANT_SEC_OK;
}

/* ── Epoch recovery ─────────────────────────────────────────────────────── */

static int hint_of(const struct radiant_sec_key *k_id, uint32_t epoch,
		   uint8_t out[RADIANT_SEC_COMPAT_HINT_BYTES])
{
	uint8_t msg[4];
	uint8_t tag[RADIANT_SEC_BLOCK_BYTES];
	int     rc;

	msg[0] = (uint8_t)(epoch & 0xFFu);
	msg[1] = (uint8_t)((epoch >> 8) & 0xFFu);
	msg[2] = (uint8_t)((epoch >> 16) & 0xFFu);
	msg[3] = (uint8_t)((epoch >> 24) & 0xFFu);

	rc = radiant_sec_cmac(k_id, msg, sizeof(msg), tag);
	if (rc == RADIANT_SEC_OK) {
		memcpy(out, tag, RADIANT_SEC_COMPAT_HINT_BYTES);
	}
	radiant_sec_wipe(tag, sizeof(tag));
	return rc;
}

int radiant_sec_compat_hint(uint8_t ch, uint32_t epoch,
			    uint8_t out[RADIANT_SEC_COMPAT_HINT_BYTES])
{
	const struct compat_ctx *c = ctx_of(ch);

	if (c == NULL || !c->used) {
		return RADIANT_SEC_ENOKEY;
	}
	if (out == NULL) {
		return RADIANT_SEC_EINVAL;
	}
	return hint_of(&c->k_id, epoch, out);
}

/* ── The derived locator ─────────────────────────────────────────────────
 * trunc16( CMAC(K_id, "priv" || epoch[4 LE]) ), 0x0000 dropped, then the
 * same with a 1-byte suffix 0x00, 0x01, ... Read little-endian, matching
 * the beacon's locator field, so the on-air bytes equal the tag's first
 * two bytes without reversing anything.
 */
#define COMPAT_LOCATOR_MSG_MAX 9u   /* "priv" + epoch[4] + one suffix byte */
#define COMPAT_LOCATOR_WALK    257u /* the unsuffixed derivation plus all 256 */

static int locator_derive(const struct radiant_sec_key *k_id, uint32_t epoch,
			  uint16_t derivation, uint16_t *out)
{
	static const char label[] = RADIANT_SEC_COMPAT_LOCATOR_LABEL;
	uint8_t msg[COMPAT_LOCATOR_MSG_MAX];
	uint8_t tag[RADIANT_SEC_BLOCK_BYTES];
	uint8_t len;
	int     rc;

	/* sizeof - 1: the terminator is not on the air. Unlike a KDF block,
	 * where the terminator IS the separator. */
	memcpy(msg, label, sizeof(label) - 1u);
	len = (uint8_t)(sizeof(label) - 1u);

	msg[len++] = (uint8_t)(epoch & 0xFFu);
	msg[len++] = (uint8_t)((epoch >> 8) & 0xFFu);
	msg[len++] = (uint8_t)((epoch >> 16) & 0xFFu);
	msg[len++] = (uint8_t)((epoch >> 24) & 0xFFu);

	if (derivation > 0u) {
		msg[len++] = (uint8_t)((derivation - 1u) & 0xFFu);
	}

	rc = radiant_sec_cmac(k_id, msg, len, tag);
	if (rc == RADIANT_SEC_OK) {
		*out = (uint16_t)((uint16_t)tag[0] | ((uint16_t)tag[1] << 8));
	}
	radiant_sec_wipe(tag, sizeof(tag));
	return rc;
}

int radiant_sec_compat_locator(uint8_t ch, uint32_t epoch, uint8_t attempt,
			       uint16_t *out)
{
	const struct compat_ctx *c = ctx_of(ch);
	uint16_t                 derivation;
	uint16_t                 devnum = 0u;
	uint8_t                  found = 0u;
	int                      rc;

	if (c == NULL || !c->used) {
		return RADIANT_SEC_ENOKEY;
	}
	if (out == NULL) {
		return RADIANT_SEC_EINVAL;
	}

	for (derivation = 0u; derivation < COMPAT_LOCATOR_WALK; derivation++) {
		rc = locator_derive(&c->k_id, epoch, derivation, &devnum);
		if (rc != RADIANT_SEC_OK) {
			return rc;
		}
		/* The ANT wildcard, which a master cannot own. Dropped rather
		 * than mapped onto a neighbouring number, because "add one" is
		 * a second rule that a searcher has to implement identically
		 * and the suffix walk is already here. */
		if (devnum == RADIANT_SEC_COMPAT_LOCATOR_WILDCARD) {
			continue;
		}
		if (found == attempt) {
			*out = devnum;
			return RADIANT_SEC_OK;
		}
		found++;
	}

	/* 256 consecutive zeros under one key. Bounded rather than believed. */
	return RADIANT_SEC_EINVAL;
}

/* ── The announcement's tag, and the command's ──────────────────────────────
 *
 * Both are one CMAC over a nonce block and the covered bytes, and both derive
 * the counter from time on both sides rather than carrying one. The header says
 * why that is exact rather than tolerant, and what the exactness costs.
 */

/* Armed enough to authenticate: a key and an epoch, weaker than ctx_armed()
 * because it doesn't require either attestation tier on. `physical` +
 * `silent` is the one policy combo permitted with both tiers off, and it
 * still has a key. */
static bool ctx_keyed(const struct compat_ctx *c)
{
	return c != NULL && c->used && c->epoch_set && c->k_root.bits != 0u;
}

/* Compare a freshly computed tag with the one received, and wipe the former. */
static int tag_matches(uint8_t *want, const uint8_t *got, size_t n)
{
	bool ok = radiant_sec_ct_equal(want, got, n);

	radiant_sec_wipe(want, n);
	return ok ? RADIANT_SEC_OK : RADIANT_SEC_EBADMAC;
}

static int announce_tag(struct compat_ctx *c, uint64_t when_us,
			const uint8_t *msg, uint8_t len, uint8_t *out)
{
	uint32_t idx = interval_index(c, when_us);
	int      rc;

	rc = apply_wraps(c, idx >> 16);
	if (rc != RADIANT_SEC_OK) {
		return rc;
	}
	return tagged(&c->k_auth, c->epoch, c->devnum,
		      (uint16_t)(idx & 0xFFFFu),
		      RADIANT_SEC_COMPAT_SUBTYPE_ANNOUNCE, msg, len, out,
		      RADIANT_SEC_COMPAT_ANNOUNCE_TAG_BYTES);
}

int radiant_sec_compat_announce_tag(uint8_t ch, uint64_t now_us,
				    const uint8_t *msg, uint8_t len,
				    uint8_t out[RADIANT_SEC_COMPAT_ANNOUNCE_TAG_BYTES])
{
	struct compat_ctx *c = ctx_of(ch);

	if (!ctx_keyed(c)) {
		return RADIANT_SEC_ENOKEY;
	}
	if (msg == NULL || out == NULL || len != RADIANT_SEC_COMPAT_MSG_BYTES) {
		return RADIANT_SEC_EINVAL;
	}
	return announce_tag(c, now_us, msg, len, out);
}

int radiant_sec_compat_announce_verify(uint8_t ch, uint64_t t_sync,
				       const uint8_t *msg, uint8_t len,
				       const uint8_t *tag)
{
	struct compat_ctx *c = ctx_of(ch);
	uint8_t            want[RADIANT_SEC_COMPAT_ANNOUNCE_TAG_BYTES];
	int                rc;

	if (!ctx_keyed(c)) {
		return RADIANT_SEC_ENOKEY;
	}
	if (msg == NULL || tag == NULL || len != RADIANT_SEC_COMPAT_MSG_BYTES) {
		return RADIANT_SEC_EINVAL;
	}

	rc = announce_tag(c, t_sync, msg, len, want);
	if (rc != RADIANT_SEC_OK) {
		return rc;
	}
	/* No verdict hook and no counter here. An announcement is not an
	 * attestation: it says where the stream is going, not that the stream
	 * is authentic, and folding it into the stream verdict would let a
	 * refused announcement read as a stream that stopped verifying. */
	return tag_matches(want, tag, sizeof(want));
}

static int cmd_tag(struct compat_ctx *c, uint64_t when_us, const uint8_t *msg,
		   uint8_t len, uint8_t *out)
{
	struct radiant_sec_key k_cmd;
	uint32_t               idx = interval_index(c, when_us);
	int                    rc;

	rc = apply_wraps(c, idx >> 16);
	if (rc != RADIANT_SEC_OK) {
		return rc;
	}

	/* Derived per call and destroyed rather than cached: a command is
	 * rare, and a key slot is the scarce resource on a node with no key
	 * store. */
	memset(&k_cmd, 0, sizeof(k_cmd));
	rc = radiant_sec_kdf(&c->k_root, RADIANT_SEC_LABEL_CMD, c->epoch,
			     c->base_devnum, &k_cmd);
	if (rc != RADIANT_SEC_OK) {
		return rc;
	}
	rc = tagged(&k_cmd, c->epoch, c->devnum, (uint16_t)(idx & 0xFFFFu),
		    RADIANT_SEC_COMPAT_SUBTYPE_COMMAND, msg, len, out,
		    RADIANT_SEC_COMPAT_CMD_TAG_BYTES);
	radiant_sec_key_destroy(&k_cmd);
	return rc;
}

int radiant_sec_compat_cmd_tag(uint8_t ch, uint64_t now_us, const uint8_t *msg,
			       uint8_t len,
			       uint8_t out[RADIANT_SEC_COMPAT_CMD_TAG_BYTES])
{
	struct compat_ctx *c = ctx_of(ch);

	if (!ctx_keyed(c)) {
		return RADIANT_SEC_ENOKEY;
	}
	if (msg == NULL || out == NULL || len != RADIANT_SEC_COMPAT_CMD_BYTES) {
		return RADIANT_SEC_EINVAL;
	}
	return cmd_tag(c, now_us, msg, len, out);
}

int radiant_sec_compat_cmd_verify(uint8_t ch, uint64_t t_sync,
				  const uint8_t *msg, uint8_t len,
				  const uint8_t *tag)
{
	struct compat_ctx *c = ctx_of(ch);
	uint8_t            want[RADIANT_SEC_COMPAT_CMD_TAG_BYTES];
	int                rc;

	if (!ctx_keyed(c)) {
		return RADIANT_SEC_ENOKEY;
	}
	if (msg == NULL || tag == NULL || len != RADIANT_SEC_COMPAT_CMD_BYTES) {
		return RADIANT_SEC_EINVAL;
	}
	rc = cmd_tag(c, t_sync, msg, len, want);
	if (rc != RADIANT_SEC_OK) {
		return rc;
	}
	return tag_matches(want, tag, sizeof(want));
}

/* What a candidate epoch is tested against; kept as one internal struct so
 * the three searches share one bounded loop instead of three near-copies. */
struct epoch_probe {
	const uint8_t *hint;    /* the beacon's, or NULL for a tag probe */
	const uint8_t *tag;
	const uint8_t *msgs;    /* Tier II's covered messages, or NULL */
	uint16_t       devnum;
	uint16_t       counter;
	uint8_t        n;
	uint8_t        taglen;
	uint8_t        flags;   /* RADIANT_SEC_COMPAT_ADOPT_* */
};

static bool probe_at(struct compat_ctx *c, const struct epoch_probe *p,
		     uint32_t epoch)
{
	uint8_t                got[RADIANT_SEC_COMPAT_TIER_II_TAG_BYTES];
	struct radiant_sec_key k;
	bool                   ok;
	int                    rc;

	if (p->hint != NULL) {
		if (hint_of(&c->k_id, epoch, got) != RADIANT_SEC_OK) {
			return false;
		}
		return radiant_sec_ct_equal(got, p->hint,
					    RADIANT_SEC_COMPAT_HINT_BYTES);
	}

	/* K_auth is epoch-bound, so a tag probe costs a derivation as well as
	 * a tag - which is why the hint path exists and is the cheap one. */
	memset(&k, 0, sizeof(k));
	if (radiant_sec_kdf(&c->k_root, RADIANT_SEC_LABEL_AUTH, epoch,
			    c->base_devnum, &k) != RADIANT_SEC_OK) {
		return false;
	}
	if (p->msgs != NULL) {
		rc = radiant_sec_compat_tier2_tag(&k, epoch, p->devnum,
						  p->counter, p->msgs, p->n,
						  got);
	} else {
		rc = radiant_sec_compat_tier1_tag(&k, epoch, p->devnum,
						  p->counter, got);
	}
	ok = (rc == RADIANT_SEC_OK) && radiant_sec_ct_equal(got, p->tag, p->taglen);
	radiant_sec_key_destroy(&k);
	return ok;
}

/*
 * Three bounded phases: forward (the ordinary case - sensor hasn't
 * rebooted), backward (small, for a candidate that never confirmed), then
 * an absolute scan from 0 (the re-provisioned/reset-strap case). `ops`
 * counts across all three and every phase has a ceiling, so a failure costs
 * bounded time rather than a receiver that never comes back.
 *
 * Without REPROVISION only the forward phase runs, and from the held epoch
 * when that is above last_seen: last_seen is the caller's, and the held
 * epoch is the one floor this module has. Anything lower would let a
 * recorded old beacon or old pages lead the receiver back to their epoch.
 */
static int epoch_search(struct compat_ctx *c, const struct epoch_probe *p,
			uint32_t last_seen, uint32_t *found, uint32_t *ops,
			uint8_t *path)
{
	bool     reprov = (p->flags & RADIANT_SEC_COMPAT_ADOPT_REPROVISION) != 0u;
	uint32_t n_ops = 0u;
	uint32_t hit = 0u;
	uint32_t i;
	uint32_t e;

	*path = RADIANT_SEC_COMPAT_PATH_NONE;
	if (!reprov && c->epoch_set && c->epoch > last_seen) {
		last_seen = c->epoch;
	}

	for (i = 0u; i <= RADIANT_SEC_COMPAT_EPOCH_FORWARD; i++) {
		if (last_seen > 0xFFFFFFFFu - i) {
			break;
		}
		e = last_seen + i;
		n_ops++;
		if (probe_at(c, p, e)) {
			*path = RADIANT_SEC_COMPAT_PATH_FORWARD;
			hit = e;
			goto done;
		}
	}
	if (!reprov) {
		goto miss;
	}
	for (i = 1u; i <= RADIANT_SEC_COMPAT_EPOCH_BACKWARD && i <= last_seen;
	     i++) {
		e = last_seen - i;
		n_ops++;
		if (probe_at(c, p, e)) {
			*path = RADIANT_SEC_COMPAT_PATH_BACKWARD;
			hit = e;
			goto done;
		}
	}
	for (e = 0u; e <= RADIANT_SEC_COMPAT_EPOCH_SCAN; e++) {
		n_ops++;
		if (probe_at(c, p, e)) {
			*path = RADIANT_SEC_COMPAT_PATH_SCAN;
			hit = e;
			goto done;
		}
	}

miss:
	*ops = n_ops;
	return RADIANT_SEC_EBADMAC;

done:
	*found = hit;
	*ops = n_ops;
	stat_bump(&c->stats.epoch_recoveries);
	return RADIANT_SEC_OK;
}

static int recover(uint8_t ch, const struct epoch_probe *p, uint32_t last_seen,
		   uint32_t *found, uint32_t *ops, uint8_t *path)
{
	struct compat_ctx *c = ctx_of(ch);
	uint32_t           scratch_ops;
	uint8_t            scratch_path;

	if (c == NULL || !c->used) {
		return RADIANT_SEC_ENOKEY;
	}
	if (found == NULL ||
	    (p->flags & ~RADIANT_SEC_COMPAT_ADOPT_REPROVISION) != 0u) {
		return RADIANT_SEC_EINVAL;
	}
	if (ops == NULL) {
		ops = &scratch_ops;
	}
	if (path == NULL) {
		path = &scratch_path;
	}
	return epoch_search(c, p, last_seen, found, ops, path);
}

int radiant_sec_compat_recover_hint(uint8_t ch,
				    const uint8_t hint[RADIANT_SEC_COMPAT_HINT_BYTES],
				    uint32_t last_seen, uint32_t *found,
				    uint32_t *ops, uint8_t *path, uint8_t flags)
{
	struct epoch_probe p;

	if (hint == NULL) {
		return RADIANT_SEC_EINVAL;
	}
	memset(&p, 0, sizeof(p));
	p.hint = hint;
	p.flags = flags;
	return recover(ch, &p, last_seen, found, ops, path);
}

int radiant_sec_compat_recover_tier1(uint8_t ch, uint16_t devnum,
				     uint16_t att_counter,
				     const uint8_t tag[RADIANT_SEC_COMPAT_TIER_I_TAG_BYTES],
				     uint32_t last_seen, uint32_t *found,
				     uint32_t *ops, uint8_t *path, uint8_t flags)
{
	struct epoch_probe p;

	if (tag == NULL) {
		return RADIANT_SEC_EINVAL;
	}
	memset(&p, 0, sizeof(p));
	p.tag = tag;
	p.devnum = devnum;
	p.counter = att_counter;
	p.taglen = RADIANT_SEC_COMPAT_TIER_I_TAG_BYTES;
	p.flags = flags;
	return recover(ch, &p, last_seen, found, ops, path);
}

int radiant_sec_compat_recover_tier2(uint8_t ch, uint16_t devnum,
				     uint16_t window_index, const uint8_t *msgs,
				     uint8_t n,
				     const uint8_t tag[RADIANT_SEC_COMPAT_TIER_II_TAG_BYTES],
				     uint32_t last_seen, uint32_t *found,
				     uint32_t *ops, uint8_t *path, uint8_t flags)
{
	struct epoch_probe p;

	if (tag == NULL || msgs == NULL || !window_is_legal(n)) {
		return RADIANT_SEC_EINVAL;
	}
	memset(&p, 0, sizeof(p));
	p.tag = tag;
	p.msgs = msgs;
	p.n = n;
	p.devnum = devnum;
	p.counter = window_index;
	p.taglen = RADIANT_SEC_COMPAT_TIER_II_TAG_BYTES;
	p.flags = flags;
	return recover(ch, &p, last_seen, found, ops, path);
}

int radiant_sec_compat_adopt_epoch(uint8_t ch, uint32_t epoch, uint8_t flags)
{
	struct compat_ctx *c = ctx_of(ch);

	if (c == NULL || !c->used) {
		return RADIANT_SEC_ENOKEY;
	}
	if (!c->epoch_set ||
	    (flags & ~RADIANT_SEC_COMPAT_ADOPT_REPROVISION) != 0u) {
		/* No epoch: there is no anchor and no period yet, so there is
		 * nothing for a recovered epoch to be a correction to. */
		return RADIANT_SEC_EINVAL;
	}
	if (epoch > 0xFFFFFFFFu - RADIANT_SEC_EPOCH_HEADROOM) {
		return RADIANT_SEC_EINVAL;
	}
	/* The held epoch is the floor: old genuine pages verify below it, so
	 * only the user's say-so (a re-provisioned sensor) may go under it.
	 * The held epoch itself changes nothing and keeps the Tier I lock. */
	if (epoch == c->epoch) {
		return RADIANT_SEC_OK;
	}
	if (epoch < c->epoch &&
	    (flags & RADIANT_SEC_COMPAT_ADOPT_REPROVISION) == 0u) {
		return RADIANT_SEC_EINVAL;
	}

	c->base_epoch = epoch;
	c->wraps = 0u;
	c->epoch = epoch;

	/* Everything in flight belonged to the previous epoch, and the replay
	 * high-water mark most of all: a fresh epoch has its own counter space,
	 * and judging it against the old one's mark would reject every page. */
	rx_forget(c);

	return derive_auth(c);
}

#endif /* CONFIG_RADIANT_SEC_COMPAT */
