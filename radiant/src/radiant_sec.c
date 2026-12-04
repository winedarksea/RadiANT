/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_sec.c - per-channel policy for the two payload transforms.
 *
 * docs/radiant-security.md is normative. This is the policy layer of the
 * primitive/policy/host cut: decides what happens to which bytes and when,
 * computes nothing itself.
 *
 * THIS FILE CONTAINS NO CALL TO radiant_sec_aes_ecb(). Level 1 is for
 * backends; Level 2 (radiant_sec_ctr_xor(), radiant_sec_cmac*(), and the
 * portable helpers over them) is for policy. The `zero-cost` CI job greps for
 * that call, since a seam whose policy layer reaches past it is only a seam
 * in the prototypes.
 *
 * Context: TX transform runs in thread context under api_lock, immediately
 * before the frame is built - the TX body is DMA'd and armed arbitrarily
 * early, so ciphertext must be final before radiant_sched_request_tx(). RX
 * ingest is ISR context and does no crypto (classifies and copies 8 bytes);
 * RX crypto runs in the pump, on the event thread, regardless of
 * caps.block_us.
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <radiant/radiant_channel.h>
#include <radiant/radiant_radio_hal.h>
#include <radiant/radiant_sec.h>

LOG_MODULE_DECLARE(radiant, CONFIG_RADIANT_LOG_LEVEL);

#define SEC_PAGE_BYTES  8u
#define SEC_MAX_CH      CONFIG_RADIANT_SEC_MAX_CHANNELS

/* The ISR-to-pump queue, sized so a full window of every secured channel can
 * be in flight at once (the deepest backlog possible). Overflow drops the
 * OLDEST entry: a dropped packet breaks its window either way, and dropping
 * the newest would also break every window after it. */
#define SEC_QUEUE_DEPTH (SEC_MAX_CH * RADIANT_SEC_W_MAX)

struct sec_pkt {
	uint64_t t_sync;
	uint8_t  pay[SEC_PAGE_BYTES];
	uint8_t  len;
	uint8_t  ch;
};

struct sec_ctx {
	bool     used;
	uint8_t  ch;

	uint8_t  switches;
	uint8_t  w;
	uint8_t  page_lo;
	uint8_t  page_hi;

	uint16_t period_counts;
	uint16_t devnum;        /* on air, in the nonce */
	uint16_t base_devnum;   /* provisioning time, in the KDF */

	/* D3/D17: no transform enables until the host advances the epoch after
	 * a reset - a reboot restarting the counter under an unchanged epoch
	 * is a two-time pad for X_CONF and a full replay against X_AUTH. While
	 * it is false a keyed channel is PENDING and fails closed: secured-range
	 * TX withheld, RX dropped. Only a different root clears it again. */
	bool     epoch_set;
	/* One past the newest VERIFIED window this epoch: a counter below it is
	 * a replay (docs/radiant-security.md 7.6). 0 = nothing verified since
	 * the last reset, which is also "the anchor has not locked yet" (3.1).
	 * Raised only by a verdict - never by an unverified packet, or one
	 * forged expected+127 would blind the receiver for 32 s. */
	uint16_t rx_floor;
	uint32_t epoch;
	/* The epoch ceiling, stored inverted so a zeroed context means "none"
	 * (0xFFFFFFFF, i.e. only the headroom test) with no init code. Nonzero
	 * also means "an epoch authority follows this channel": only then do
	 * the epoch hooks fire. While set, set_epoch is refused; set_key with a
	 * different root clears it (the same root is a no-op and keeps it).
	 * atomic_t for the authority's lock-free raise (a CAS); every other
	 * access is a plain load or store. See
	 * radiant_sec_set_epoch_ceiling(). */
	atomic_t ceil_inv;
	/* epoch_anchor error, in us, implied by rx_prev's closing packet and
	 * applied only if rx_prev verifies. rx_floor and this sit where they do
	 * because both fill alignment holes on a 32-bit target, so the fix that
	 * added them cost no RAM. */
	int32_t  rx_prev_err;
	/* The guess budget (rx_close_window()), in the low 32 bits of the
	 * t_sync clock: a failed judgement moves this W periods on from
	 * max(itself, the closing packet's t_sync), a verified one moves it to
	 * that max, and no judgement runs while it is more than W (and at most
	 * 2W) periods ahead of that t_sync. Stale (never set, or no judgement
	 * for a whole 71.6-minute wrap), it can land in that band for a window or
	 * two. rx_discard() leaves it, so an epoch advance or a reopen
	 * cannot refill it; release zeroes it. The last alignment hole before
	 * epoch_anchor on a 32-bit target, so it costs no RAM. */
	uint32_t rx_judge_tat;
	/* radiant_radio_now() at us_into_epoch == 0. Signed: an epoch normally
	 * began before this clock's zero (a receiver joins a sender that has
	 * run for hours), and clamping that to zero counted from boot instead
	 * (review 2026-11-17 item 3). */
	int64_t  epoch_anchor;

	struct radiant_sec_key k_root;
	struct radiant_sec_key k_enc;
	struct radiant_sec_key k_auth;

	/* ── TX ── */
	/* The counter is the SLOT index on the sender's own clock, derived from
	 * each slot's t_sync (TODO item 7; docs/radiant-security.md 3.1).
	 * tx_zero_t is the instant slot 0 of this epoch would have had, latched
	 * by the first secured transform after set_epoch: from then on the index
	 * is (t_sync - tx_zero_t) / slot, rounded, so the host anchor's offset
	 * between slots is absorbed once and the phase cannot creep. Signed: a
	 * latch close to an anchor near zero can put slot 0 before time 0. */
	int64_t  tx_zero_t;
	/* The last slot built, and its bytes as they went on the air: a slot
	 * posted again resends them (no second ciphertext under one nonce, no
	 * second absorb), and a slot before it is refused. */
	uint32_t tx_last_idx;
	uint16_t tx_win_start;
	/* Counter wraps applied since the latch: idx >> 16 above this advances
	 * the epoch, by more than one after a long enough silence. */
	uint16_t tx_wraps;
	bool     tx_win_open;
	bool     tx_latched;
	bool     tx_last_valid;
	bool     tx_prev_valid;   /* tx_prev_tag holds a closed window's tag */
	/* Epoch exhausted at a wrap: no further secured TX until a new epoch. */
	bool     tx_spent;
	/* tx_last_out was built under a policy configure() has since replaced:
	 * that slot posted again is withheld, not resent and not rebuilt (review
	 * 2026-11-17 item 2). Fills an alignment hole, so no RAM. */
	bool     tx_last_stale;
	uint8_t  tx_last_out[SEC_PAGE_BYTES];
	struct radiant_sec_cmac_ctx tx_cmac;
	/* The tag of the window that just closed, transmitted one byte per
	 * packet across the NEXT window. See the header comment on the lag. */
	uint8_t  tx_prev_tag[RADIANT_SEC_W_MAX];

	/* ── RX ── */
	bool     rx_win_open;
	uint16_t rx_win_start;
	uint8_t  rx_absorbed;
	bool     rx_broken;
	struct radiant_sec_cmac_ctx rx_cmac;
	/* Tag bytes collected during the CURRENT window, which authenticate the
	 * PREVIOUS one. */
	uint8_t  rx_tag[RADIANT_SEC_W_MAX];
	uint8_t  rx_tag_have;
	/* The previous window: whether there WAS one, what it started at, and
	 * the tag computed for it. `seen`/`valid` are separate: a window with
	 * a hole produces no tag to compare, but the host must still be told
	 * it was unverifiable rather than silently look verified. */
	bool     rx_prev_seen;
	bool     rx_prev_valid;
	uint16_t verdict_seq;    /* the next verdict's sequence number */
	uint16_t rx_prev_start;
	uint8_t  rx_prev_tag[RADIANT_SEC_BLOCK_BYTES];

	/* The drop policy's holding buffers. The default (deliver marked
	 * unverifiable) needs none; dropping means holding a window until
	 * ITS OWN verdict is known, and that verdict exists only once the
	 * window after it has closed (its tag rides in that window). So two:
	 * hold[hold_cur] fills with the window now open, hold[hold_cur ^ 1]
	 * holds the window before it, the one whose verdict the next close
	 * computes. ONE buffer was review D1-1: it released the closing
	 * window on its predecessor's verdict, so a forged packet in any
	 * window went out VERIFIED behind a genuine one. Delivery latency
	 * under the policy is therefore W to 2W-1 packet periods, the same
	 * as detection latency (docs/radiant-security.md 7.5).
	 *
	 * hold_start is the window each buffer belongs to, checked against
	 * the verdict's window before anything is released - aligned by
	 * construction (both advance only in rx_close_window()), checked
	 * anyway because this is the last gate before VERIFIED. No hold_len:
	 * rx_process() refuses len < 8 and ingest clamps to 8, so every held
	 * packet is SEC_PAGE_BYTES. Paid by every secured channel whether or
	 * not it sets the bit - a static table can't be conditional. */
	uint8_t  hold[2][RADIANT_SEC_W_MAX][SEC_PAGE_BYTES];
	uint64_t hold_t[2][RADIANT_SEC_W_MAX];
	uint16_t hold_start[2];
	uint8_t  n_hold[2];
	uint8_t  hold_cur;

	enum radiant_sec_verdict last_verdict;
	struct radiant_sec_stats stats;
};

static struct sec_ctx sec[SEC_MAX_CH];

/* channel -> context index, 0xFF for none. Allocation is by first SET_KEY. */
static uint8_t sec_of[RADIANT_CHANNEL_COUNT];
static bool    sec_map_inited;

static struct sec_pkt sec_q[SEC_QUEUE_DEPTH];
static uint16_t       sec_q_head;   /* next to consume */
static uint16_t       sec_q_count;

/* The queue is written from the radio ISR and read from the event thread, so
 * it needs the same discipline radiant_event.c uses for its ring. A spinlock
 * rather than a mutex: one end of this is an interrupt. */
static struct k_spinlock sec_q_lock;

/* ── Small helpers ──────────────────────────────────────────────────────── */

static void sec_map_init(void)
{
	if (!sec_map_inited) {
		memset(sec_of, 0xFF, sizeof(sec_of));
		sec_map_inited = true;
	}
}

static struct sec_ctx *ctx_of(uint8_t ch)
{
	sec_map_init();
	if (ch >= RADIANT_CHANNEL_COUNT) {
		return NULL;
	}
	if (sec_of[ch] >= SEC_MAX_CH) {
		return NULL;
	}
	return &sec[sec_of[ch]];
}

/* Keyed: a root and a switch that protects something. From here a secured-range
 * page never travels in the clear, armed or not (review 2026-11-13 item 5).
 * Every hot-path entry point asks this first: a few loads and a branch. */
static bool ctx_keyed(const struct sec_ctx *c)
{
	return c != NULL && c->used &&
	       (c->switches & (RADIANT_SEC_SW_CONF | RADIANT_SEC_SW_AUTH)) != 0u;
}

/* Armed: keyed and an epoch set, so the transforms run. Keyed and not armed is
 * PENDING: secured-range TX withheld, RX dropped. */
static bool ctx_armed(const struct sec_ctx *c)
{
	return ctx_keyed(c) && c->epoch_set;
}

static bool page_secured(const struct sec_ctx *c, uint8_t page)
{
	return page >= c->page_lo && page <= c->page_hi;
}

/* The 0xF1 tuple installed is exactly this one. */
static bool cfg_same(const struct sec_ctx *c, uint8_t switches, uint8_t w,
		     uint8_t page_lo, uint8_t page_hi)
{
	return c->switches == switches && c->w == w && c->page_lo == page_lo &&
	       c->page_hi == page_hi;
}

static void stat_bump(uint32_t *counter)
{
	if (*counter != UINT32_MAX) {
		(*counter)++;
	}
}

/* A hold_start no window can have: W is 2, 4 or 8, so every window starts on
 * an even counter. A buffer marked with it can never match a verdict's window
 * and is dropped whole when flushed. */
#define HOLD_START_POISON 0xFFFFu

/*
 * Empty both drop-policy buffers, counting what they held into dropped_policy.
 * Every site that throws the RX window state away calls this, because a held
 * window is only releasable by a verdict computed under the same window state:
 * left behind across a configure, an epoch change or a new try_devnum
 * candidate, it would be judged by the next state's MAC. Counted rather than
 * silent so a host can tell "held and discarded" from "never heard" - which
 * makes every try_devnum trial under the policy a visible bump.
 */
static void hold_reset(struct sec_ctx *c)
{
	uint8_t b;
	uint8_t i;

	for (b = 0u; b < 2u; b++) {
		for (i = 0u; i < c->n_hold[b]; i++) {
			stat_bump(&c->stats.dropped_policy);
		}
		c->n_hold[b] = 0u;
	}
	c->hold_cur = 0u;
}

/*
 * Throw the receive window state away: every site that does (configure, a
 * new epoch, an epoch advance, a try_devnum candidate, a channel close or
 * open) loses a window that was waiting for its verdict, and that verdict
 * will never be sent. So one sequence number is spent here: the next 0xF8
 * shows the host a gap, and a packet it still holds - a forgery among them -
 * is settled unverified instead of being bound by a later window's verdict.
 * The replay floor is each caller's business: a close keeps it.
 */
static void rx_discard(struct sec_ctx *c)
{
	c->rx_win_open = false;
	c->rx_prev_valid = false;
	c->rx_prev_seen = false;
	hold_reset(c);
	c->verdict_seq++;
}

/* The channel period in us. 0 only for period_counts 0 (no epoch yet). */
static uint64_t period_us_of(const struct sec_ctx *c)
{
	return ((uint64_t)c->period_counts * 1000000u) / 32768u;
}

/* Microseconds from the anchor to `t`, 0 for an instant before it. Unsigned
 * subtraction, then signed: modular rather than undefined, and exact for any
 * two instants less than 2^63 us apart (radiant_sec_compat.c elapsed_us()). */
static uint64_t since_anchor(const struct sec_ctx *c, uint64_t t)
{
	int64_t d = (int64_t)(t - (uint64_t)c->epoch_anchor);

	return (d > 0) ? (uint64_t)d : 0u;
}

/* D4: expected slot index, from TIME rather than arrival history - a receiver
 * joining mid-epoch (the normal case) has none to count from. The sender's
 * counter is its slot index too (tx_slot_index()), one count per slot whether
 * that slot carried a secured page, a clear one or nothing at all, so the two
 * clocks advance together however much of the stream is not secured. */
static uint32_t expected_index(const struct sec_ctx *c, uint64_t now)
{
	uint64_t period_us = period_us_of(c);

	if (period_us == 0u) {
		return 0u;
	}
	/* set_epoch refuses a phase past INT32_MAX periods, which leaves as
	 * many again of uptime before this cast truncates; each wrap moves the
	 * anchor 65536 periods on. */
	return (uint32_t)(since_anchor(c, now) / period_us);
}

/*
 * The 16-bit counter, from the on-air byte and the expected index: pick the
 * rollover nearest what time says. `epoch_delta` reports how many counter
 * wraps that implies (a wrap advances the epoch by 1 on both sides, D14).
 * Drift budget: nearest-rollover resolution needs combined clock error below
 * +/-128 periods, and the anchor re-establishes on every VERIFIED window
 * (rx_close_window()), so drift only accumulates across a gap with nothing
 * verified. Clear, skipped and silent slots cost nothing here: the sender
 * counts them as slots, exactly as `expected` does.
 */
static uint16_t resolve_counter(uint32_t expected, uint8_t low,
				uint16_t *epoch_delta)
{
	uint32_t base = expected & ~0xFFu;
	uint32_t best = base + low;
	uint32_t candidate;
	uint32_t best_err;

	best_err = (best > expected) ? (best - expected) : (expected - best);

	if (base >= 256u) {
		candidate = base - 256u + low;
		if ((candidate > expected ? candidate - expected
					  : expected - candidate) < best_err) {
			best = candidate;
			best_err = (candidate > expected) ? candidate - expected
							  : expected - candidate;
		}
	}
	candidate = base + 256u + low;
	if ((candidate > expected ? candidate - expected
				  : expected - candidate) < best_err) {
		best = candidate;
	}

	*epoch_delta = (uint16_t)(best >> 16);
	return (uint16_t)(best & 0xFFFFu);
}

#if defined(CONFIG_ZTEST)
/* Test-only seam, in ztest images only: a failure returned here stands in for
 * the KDF failing in derive_keys() (an opaque backend out of key slots), which
 * the portable backend cannot do on demand. Review 2026-11-14 item 7. */
int radiant_sec_test_kdf_fault(void);

__weak int radiant_sec_test_kdf_fault(void)
{
	return RADIANT_SEC_OK;
}
#endif

/* Derive K_enc and K_auth for the context's current epoch. */
static int derive_keys(struct sec_ctx *c)
{
	int rc;

	radiant_sec_key_destroy(&c->k_enc);
	radiant_sec_key_destroy(&c->k_auth);

#if defined(CONFIG_ZTEST)
	rc = radiant_sec_test_kdf_fault();
	if (rc == RADIANT_SEC_OK)
#endif
	{
		rc = radiant_sec_kdf(&c->k_root, RADIANT_SEC_LABEL_ENC,
				     c->epoch, c->base_devnum, &c->k_enc);
	}
	if (rc == RADIANT_SEC_OK) {
		rc = radiant_sec_kdf(&c->k_root, RADIANT_SEC_LABEL_AUTH,
				     c->epoch, c->base_devnum, &c->k_auth);
	}
	if (rc != RADIANT_SEC_OK) {
		/* No keys for this epoch: nothing secured goes out until a new
		 * one (set_epoch clears this). X_CONF refused already, at the
		 * empty K_enc; X_AUTH alone sent the page with no MAC behind
		 * it (review 2026-11-14 item 7). */
		c->tx_spent = true;
	}
	return rc;
}

/* D14: a counter wrap advances the epoch by 1 on both sides and re-derives
 * keys - without it the 16-bit counter wraps at ~4.5 h at 4 Hz and reuses
 * keystream within one epoch. 65536 divides every legal W, so window
 * alignment survives the wrap untouched. */
static int advance_epoch(struct sec_ctx *c, uint16_t by)
{
	if (by == 0u) {
		return RADIANT_SEC_OK;
	}
	/* `by` is more than 1 after a silence longer than a wrap (a sparse
	 * sender's next slot, a receiver back from a long gap), so the headroom
	 * test alone could let epoch + by overflow into an epoch already used. */
	if (c->epoch > 0xFFFFFFFFu - RADIANT_SEC_EPOCH_HEADROOM ||
	    by > 0xFFFFFFFFu - c->epoch) {
		return RADIANT_SEC_EINVAL;
	}
	/* The authority's reservation (docs/radiant-security.md 3.5): not
	 * past the ceiling, but not spent either - the caller withholds and
	 * retries at the next slot. The authority is told which epoch is
	 * wanted, so a catch-up of several wraps (a long silence) cannot wait
	 * for an advance that never comes. Overflow is excluded above. */
	if (c->epoch + by > ~(uint32_t)c->ceil_inv) {
		radiant_sec_epoch_wanted(c->ch, c->epoch + by);
		return RADIANT_SEC_EAGAIN;
	}
	c->epoch += by;
	stat_bump(&c->stats.epoch_advances);
	if (c->ceil_inv != 0u) {
		radiant_sec_epoch_advanced(c->ch, c->epoch);
	}

	/* Move the anchor with it so the phase stays continuous: 65536 packets
	 * per wrap. */
	c->epoch_anchor += (int64_t)((uint64_t)by * 65536u * period_us_of(c));

	return derive_keys(c);
}

/* ── Weak delivery hooks ────────────────────────────────────────────────── */

#if defined(CONFIG_RADIANT_SEC_LOCK_CHECK)
__weak void radiant_sec_port_lock_check(const char *who)
{
	ARG_UNUSED(who);
}
#endif

__weak void radiant_sec_deliver(uint8_t ch, const uint8_t *pay, uint8_t len,
				enum radiant_sec_verdict verdict,
				uint64_t t_sync)
{
	ARG_UNUSED(ch);
	ARG_UNUSED(pay);
	ARG_UNUSED(len);
	ARG_UNUSED(verdict);
	ARG_UNUSED(t_sync);
}

__weak void radiant_sec_window_verdict(uint8_t ch, uint16_t window_start,
				       enum radiant_sec_verdict verdict,
				       uint8_t w, uint8_t switches, uint16_t seq)
{
	ARG_UNUSED(ch);
	ARG_UNUSED(window_start);
	ARG_UNUSED(verdict);
	ARG_UNUSED(w);
	ARG_UNUSED(switches);
	ARG_UNUSED(seq);
}

__weak void radiant_sec_epoch_advanced(uint8_t ch, uint32_t epoch)
{
	ARG_UNUSED(ch);
	ARG_UNUSED(epoch);
}

__weak void radiant_sec_epoch_wanted(uint8_t ch, uint32_t epoch)
{
	ARG_UNUSED(ch);
	ARG_UNUSED(epoch);
}

__weak int radiant_sec_policy_changing(uint8_t ch)
{
	ARG_UNUSED(ch);
	return RADIANT_SEC_OK;
}

__weak void radiant_sec_key_replacing(uint8_t ch)
{
	ARG_UNUSED(ch);
}

/* ── Configuration ──────────────────────────────────────────────────────── */

static void q_purge(uint8_t ch);

/*
 * Is `root` the root `held` already holds? Compared by key check value,
 * CMAC(key, 0^16) under each, because a handle may be opaque (a hardware slot)
 * and its bytes cannot be read back. Never stored and never reported, so it
 * costs no RAM and discloses nothing; the set_key cold paths only (this
 * file's and radiant_sec_compat.c's). The KDF's messages start with the
 * counter byte 0x01, so 0^16 is no KDF input.
 */
int radiant_sec_key_same(const struct radiant_sec_key *held,
			 const uint8_t *root, size_t bits, bool *same)
{
	struct radiant_sec_key k;
	uint8_t                zero[RADIANT_SEC_BLOCK_BYTES];
	uint8_t                kcv_old[RADIANT_SEC_BLOCK_BYTES];
	uint8_t                kcv_new[RADIANT_SEC_BLOCK_BYTES];
	int                    rc;

	memset(zero, 0, sizeof(zero));
	rc = radiant_sec_key_import(&k, root, bits);
	if (rc != RADIANT_SEC_OK) {
		return rc;
	}
	rc = radiant_sec_cmac(&k, zero, sizeof(zero), kcv_new);
	radiant_sec_key_destroy(&k);
	if (rc == RADIANT_SEC_OK) {
		rc = radiant_sec_cmac(held, zero, sizeof(zero), kcv_old);
	}
	if (rc == RADIANT_SEC_OK) {
		*same = radiant_sec_ct_equal(kcv_old, kcv_new, sizeof(kcv_new));
	}
	radiant_sec_wipe(kcv_old, sizeof(kcv_old));
	radiant_sec_wipe(kcv_new, sizeof(kcv_new));
	return rc;
}

/* Two held keys, by key check value as above. An error answers true, so a
 * caller that refuses on a match fails closed. */
bool radiant_sec_keys_match(const struct radiant_sec_key *a,
			    const struct radiant_sec_key *b)
{
	uint8_t zero[RADIANT_SEC_BLOCK_BYTES];
	uint8_t kcv_a[RADIANT_SEC_BLOCK_BYTES];
	uint8_t kcv_b[RADIANT_SEC_BLOCK_BYTES];
	bool    match;

	memset(zero, 0, sizeof(zero));
	match = radiant_sec_cmac(a, zero, sizeof(zero), kcv_a) != RADIANT_SEC_OK ||
		radiant_sec_cmac(b, zero, sizeof(zero), kcv_b) != RADIANT_SEC_OK ||
		radiant_sec_ct_equal(kcv_a, kcv_b, sizeof(kcv_b));
	radiant_sec_wipe(kcv_a, sizeof(kcv_a));
	radiant_sec_wipe(kcv_b, sizeof(kcv_b));
	return match;
}

int radiant_sec_set_key(uint8_t ch, const uint8_t *root, size_t bits,
			uint16_t base_devnum)
{
	RADIANT_SEC_ASSERT_LOCKED();
	struct sec_ctx *c;
	uint8_t         i;
	int             rc;
	bool            fresh = false;
	struct radiant_sec_key k;

	sec_map_init();
	if (ch >= RADIANT_CHANNEL_COUNT || root == NULL) {
		return RADIANT_SEC_EINVAL;
	}

	c = ctx_of(ch);
	if (c == NULL) {
		fresh = true;
		/* Allocation is the first SET_KEY and nothing else - a build
		 * that never keys a channel never touches this table. */
		for (i = 0u; i < SEC_MAX_CH; i++) {
			if (!sec[i].used) {
				memset(&sec[i], 0, sizeof(sec[i]));
				sec[i].used = true;
				sec[i].ch = ch;
				sec[i].w = RADIANT_SEC_W_DEFAULT;
				sec[i].page_lo = RADIANT_SEC_PAGE_LO_DEFAULT;
				sec[i].page_hi = RADIANT_SEC_PAGE_HI_DEFAULT;
				sec_of[ch] = i;
				c = &sec[i];
				break;
			}
		}
		if (c == NULL) {
			return RADIANT_SEC_ENOTSUP;
		}
	}

	if (!fresh) {
		bool same = false;

		/* Item 9: the same root again (an idempotent 0xF2 re-send) is a
		 * no-op - epoch, armed state, ceiling and windows kept - so it
		 * is neither a gap nor a reset of D3's monotonicity gate. A
		 * failed import or KCV leaves the context untouched. */
		rc = radiant_sec_key_same(&c->k_root, root, bits, &same);
		if (rc != RADIANT_SEC_OK) {
			return rc;
		}
		if (same && base_devnum == c->base_devnum) {
			return RADIANT_SEC_OK;
		}
	}

	/* Into a temporary, before the old root is touched (review 2026-11-22
	 * hardening): a rekey whose import failed after the destroy released
	 * the context, and an unkeyed master sends its secured range in the
	 * clear - after a 0xF2 that only returned an error. Now a failed import
	 * leaves the old root, its epoch and its windows exactly as they were.
	 * Only an opaque backend can fail here (a full key store); the portable
	 * one fails an import only where radiant_sec_key_same() already did. */
	rc = radiant_sec_key_import(&k, root, bits);
	if (rc != RADIANT_SEC_OK) {
		if (fresh) {
			/* Undo the allocation: a keyless slot left behind
			 * accepted configure/set_epoch where ENOKEY is owed,
			 * and held a context forever (review 2026-10-31,
			 * D1-6(b)). */
			memset(c, 0, sizeof(*c));
			sec_of[ch] = 0xFFu;
		}
		return rc;
	}
	if (!fresh) {
		/* A real rekey: the port takes back what it built under the
		 * old root while that root still stands (review 2026-11-20
		 * item C). */
		radiant_sec_key_replacing(ch);
		radiant_sec_key_destroy(&c->k_root);
	}
	/* Moved, not copied: the handle (a hardware slot on an opaque backend)
	 * now belongs to the context, so the temporary is wiped, never
	 * destroyed. */
	c->k_root = k;
	radiant_sec_wipe(&k, sizeof(k));
	/* The on-air number restarts at the provisioning one with every root
	 * that is installed, and only then: the same-root no-op above returns
	 * first, so a Tier 2 receiver's trial number (radiant_sec_try_devnum())
	 * survives an idempotent 0xF2. Until 2026-11-14 the 0xF2 adapter reset
	 * it after every call, the no-op included. */
	c->base_devnum = base_devnum;
	c->devnum = base_devnum;
	/* A new root's epochs owe nothing to the old root's authority: the
	 * ceiling (and the following) goes with it, and set_epoch is free. */
	c->ceil_inv = 0;

	/* A new root closes the epoch gate: the channel is PENDING (keyed, not
	 * armed) and fails closed until set_epoch, which then accepts any epoch.
	 * That is NOT "no nonce under these keys was ever used": root A, then B,
	 * then A again (or number X, Y, X) is back on A's keys with the gate
	 * open, and an epoch A already used is accepted. So are SYSTEM_RESET and
	 * an unassign, which drop the context. The firmware's gate holds only
	 * while a channel keeps its root and number; past that, nonce freshness
	 * is the epoch authority's persisted floor (docs/radiant-security.md
	 * 3.5, review 2026-11-22). */
	c->epoch_set = false;
	radiant_sec_key_destroy(&c->k_enc);
	radiant_sec_key_destroy(&c->k_auth);
	if (!fresh) {
		/* Ciphertext queued under the old root is not this key's. */
		q_purge(ch);
	}
	return RADIANT_SEC_OK;
}

int radiant_sec_configure(uint8_t ch, uint8_t switches, uint8_t w,
			  uint8_t page_lo, uint8_t page_hi)
{
	RADIANT_SEC_ASSERT_LOCKED();
	struct sec_ctx *c = ctx_of(ch);

	if (c == NULL) {
		/* Configuring a channel with no key is a host sequencing
		 * error, not a state to invent a context for. */
		return RADIANT_SEC_ENOKEY;
	}

	/* Descriptor encryption refused in v1: the descriptor has no counter
	 * (byte [1] is a frame index), so no nonce and nothing to reconstruct. */
	if ((switches & RADIANT_SEC_SW_DESC_CONF) != 0u) {
		return RADIANT_SEC_ENOTSUP;
	}
	if ((switches & ~(uint8_t)(RADIANT_SEC_SW_CONF | RADIANT_SEC_SW_AUTH |
				   RADIANT_SEC_SW_DROP_UNVER |
				   RADIANT_SEC_SW_VERDICT_EVENT)) != 0u) {
		return RADIANT_SEC_EINVAL;
	}
	/* A verdict event without X_AUTH would be a promise of verdicts that
	 * never come - a host reading silence as "nothing failed". */
	if ((switches & RADIANT_SEC_SW_VERDICT_EVENT) != 0u &&
	    (switches & RADIANT_SEC_SW_AUTH) == 0u) {
		return RADIANT_SEC_EINVAL;
	}
	/* W in {2,4,8}. W must divide 256 and 65536 or the counter-derived
	 * window stops resynchronising after a lost packet, and W=1 needs a
	 * data-page layout no text defines. */
	if (w != 2u && w != 4u && w != 8u) {
		return RADIANT_SEC_EINVAL;
	}
	/* Bounded so the descriptor (0x00) and ANT+ common pages stay in the
	 * clear mechanically, and a host can't make its own node
	 * undiscoverable by accident. */
	if (page_lo < RADIANT_SEC_PAGE_LO_MIN ||
	    page_hi > RADIANT_SEC_PAGE_HI_MAX || page_hi < page_lo) {
		return RADIANT_SEC_EINVAL;
	}

	if ((switches & RADIANT_SEC_SW_CONF) != 0u &&
	    !IS_ENABLED(CONFIG_RADIANT_SEC_CONF)) {
		return RADIANT_SEC_ENOTSUP;
	}
	if ((switches & RADIANT_SEC_SW_AUTH) != 0u &&
	    !IS_ENABLED(CONFIG_RADIANT_SEC_AUTH)) {
		return RADIANT_SEC_ENOTSUP;
	}

	/* The same tuple again (a host retrying a 0xF1 it never saw answered)
	 * changes nothing: no windows discarded, no TX tag restarted, no port
	 * hook. Until review 2026-11-17 item 4 it cleared the replay floor, so
	 * a window verified just before the retry could verify, and be
	 * delivered, a second time. */
	if (!cfg_same(c, switches, w, page_lo, page_hi)) {
		/* A change: the port may refuse it (a master with a transfer
		 * accepted under the old policy) or take back what it staged
		 * under it (radiant_ant_sec_policy_set()). Nothing is written yet. */
		int rc = radiant_sec_policy_changing(c->ch);

		if (rc != RADIANT_SEC_OK) {
			return rc;
		}
		/* The slot last built carries the old policy's bytes, and its
		 * re-post is withheld: resending it is the old policy on the air
		 * after the change was acknowledged, and building it again is a
		 * second ciphertext under its nonce. */
		c->tx_last_stale = true;
		c->switches = switches;
		c->w = w;
		c->page_lo = page_lo;
		c->page_hi = page_hi;

		/* Any window in flight is meaningless under a new W or a new
		 * range, and so is the TX window. The replay floor stays: it is
		 * a counter value, and a counter already verified under this key
		 * and epoch is a replay under any W. Only a new epoch or device
		 * number clears it. */
		rx_discard(c);
		c->tx_win_open = false;
		c->tx_prev_valid = false;
		/* So are pages queued under the old policy: the pump would read
		 * them with the new switches and range (review 2026-11-21). */
		q_purge(ch);
	}
	/* The slot clock's latch and the last-slot guard stay: neither the
	 * epoch nor the period changes here, so a fresh latch could only move
	 * the phase, and the guard is what stops one slot being built twice
	 * under one nonce. */
	return RADIANT_SEC_OK;
}

int radiant_sec_set_epoch(uint8_t ch, uint32_t epoch, uint64_t us_into_epoch,
			  uint16_t period_counts)
{
	RADIANT_SEC_ASSERT_LOCKED();
	struct sec_ctx *c = ctx_of(ch);
	uint64_t        now;
	uint64_t        slots;

	if (c == NULL) {
		return RADIANT_SEC_ENOKEY;
	}
	if (period_counts == 0u) {
		return RADIANT_SEC_EINVAL;
	}
	/* An epoch authority follows this channel (review 2026-11-13 re-review
	 * M1): an epoch from anyone else - a host 0xF3 under the same root -
	 * would run wraps the authority never reserved, and its next boot
	 * could issue one of them again. Refused until a new root (set_key) or
	 * the authority itself clears the ceiling. */
	if (c->ceil_inv != 0) {
		return RADIANT_SEC_ESTATE;
	}
	/* Monotone - the whole of D3's enforceable half; the rest is a
	 * normative obligation on the epoch authority since nothing here
	 * survives a reset, an unassign or a different root to check it. */
	if (c->epoch_set && epoch <= c->epoch) {
		return RADIANT_SEC_EINVAL;
	}
	/* Leave room for a counter wrap to advance into. */
	if (epoch > 0xFFFFFFFFu - RADIANT_SEC_EPOCH_HEADROOM) {
		return RADIANT_SEC_EINVAL;
	}
	/* The phase as slots: past INT32_MAX of them the 32-bit expected index
	 * and the 16-bit wrap count of advance_epoch() overflow, and the whole
	 * wraps must land on an epoch this call would accept itself. Refused
	 * before anything is written. Wraps are not folded in here:
	 * the first packet or slot advances them as after any silence, and
	 * folding would lose the +/-128-slot tolerance at a wrap boundary. */
	slots = us_into_epoch /
		(((uint64_t)period_counts * 1000000u) / 32768u);
	if (slots > (uint64_t)INT32_MAX ||
	    (uint64_t)epoch + (slots >> 16) >
		    0xFFFFFFFFu - RADIANT_SEC_EPOCH_HEADROOM) {
		return RADIANT_SEC_EINVAL;
	}

	now = (uint64_t)radiant_radio_now();
	c->epoch = epoch;
	/* Before this clock's zero whenever the epoch is older than the uptime,
	 * which is the normal case for a receiver joining a running sender. */
	c->epoch_anchor = (int64_t)(now - us_into_epoch);
	c->period_counts = period_counts;
	c->epoch_set = true;

	/* Everything in flight belonged to the old epoch, the slot clock's
	 * phase included: the next secured transform latches it afresh. */
	c->tx_latched = false;
	c->tx_wraps = 0u;
	c->tx_last_valid = false;
	c->tx_spent = false;
	c->tx_win_open = false;
	c->tx_prev_valid = false;
	rx_discard(c);
	c->rx_floor = 0u;
	/* Pages queued under the old epoch: decrypted with the new key they
	 * reached the host as garbage under X_CONF (review 2026-11-21). */
	q_purge(ch);

	return derive_keys(c);
}

int radiant_sec_set_epoch_ceiling(uint8_t ch, uint32_t max_epoch)
{
	RADIANT_SEC_ASSERT_LOCKED();
	struct sec_ctx *c = ctx_of(ch);

	if (c == NULL) {
		return RADIANT_SEC_ENOKEY;
	}
	c->ceil_inv = (atomic_val_t)(uint32_t)~max_epoch;
	return RADIANT_SEC_OK;
}

bool radiant_sec_live_twin(uint8_t ch)
{
	RADIANT_SEC_ASSERT_LOCKED();
	const struct sec_ctx *c = ctx_of(ch);
	uint8_t               i;

	/* No context: nothing to arm, and set_epoch answers ENOKEY. Running is
	 * an epoch or a ceiling, followed or not: a host-epoched twin (no
	 * ceiling) at the node's E collides with no wrap at all. */
	for (i = 0u; c != NULL && i < SEC_MAX_CH; i++) {
		const struct sec_ctx *o = &sec[i];

		if (o != c && o->used && (o->epoch_set || o->ceil_inv != 0) &&
		    o->base_devnum == c->base_devnum &&
		    radiant_sec_keys_match(&o->k_root, &c->k_root)) {
			return true;
		}
	}
	return false;
}

int radiant_sec_raise_epoch_ceiling(uint8_t ch, uint32_t max_epoch)
{
	/* No lock check (see the header). A CAS, so a set_key clearing the
	 * ceiling between the test and the store is never undone. */
	struct sec_ctx *c = ctx_of(ch);
	atomic_val_t    old;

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

#if !defined(CONFIG_RADIANT_SEC_HAS_RNG)
/*
 * No entropy source in this build - the default, not a degraded mode: ADR
 * 0009 makes the deterministic KDF the primary pairing-scalar path so this
 * is supported rather than a hole. `out` is deliberately left untouched:
 * zeroing it would hand a caller that ignored the return code something that
 * looks like data.
 */
int radiant_sec_rng(uint8_t *out, size_t len)
{
	(void)out;
	(void)len;
	return RADIANT_SEC_ENOTSUP;
}
#endif /* !CONFIG_RADIANT_SEC_HAS_RNG */

int radiant_sec_set_devnum(uint8_t ch, uint16_t devnum)
{
	RADIANT_SEC_ASSERT_LOCKED();
	struct sec_ctx *c = ctx_of(ch);

	if (c == NULL) {
		return RADIANT_SEC_ENOKEY;
	}
	c->devnum = devnum;
	return RADIANT_SEC_OK;
}

int radiant_sec_try_devnum(uint8_t ch, uint16_t devnum)
{
	RADIANT_SEC_ASSERT_LOCKED();
	struct sec_ctx *c = ctx_of(ch);

	if (c == NULL) {
		return RADIANT_SEC_ENOKEY;
	}
	if (!c->epoch_set) {
		/* Nothing can verify before the epoch is known, so a trial
		 * started here would report "not my sensor" for every
		 * candidate, including the right one. */
		return RADIANT_SEC_EINVAL;
	}

	c->devnum = devnum;

	/* Clean slate: everything below belonged to the previous candidate.
	 * last_verdict goes back to CLEAR, not UNVERIFIED, since CLEAR is
	 * "no window judged yet" and the caller's loop is "is it VERIFIED
	 * yet". The floor too: the nonce binds the device number, so the
	 * previous candidate's verified windows say nothing about this one's
	 * counter (a Tier 2 power cycle restarts it at 0). */
	rx_discard(c);
	c->rx_floor = 0u;
	c->rx_absorbed = 0u;
	c->rx_tag_have = 0u;
	c->rx_broken = false;
	c->last_verdict = RADIANT_SEC_VERDICT_CLEAR;
	/* And pages still queued for the pump, as for a new epoch: heard under
	 * the previous candidate, they would be read with this one's nonce and,
	 * under X_CONF alone, delivered as garbage (review 2026-11-22). */
	q_purge(ch);

	return RADIANT_SEC_OK;
}

__attribute__((cold)) bool radiant_sec_binds_other(uint8_t ch, uint16_t v,
						   bool period)
{
	RADIANT_SEC_ASSERT_LOCKED();
	const struct sec_ctx *c = ctx_of(ch);

	if (c == NULL || (period && !c->epoch_set)) {
		return false;
	}
	return (period ? c->period_counts : c->base_devnum) != v;
}

/* Drop every queued packet for `ch`, keeping the order of the rest. */
static void q_purge(uint8_t ch)
{
	k_spinlock_key_t key = k_spin_lock(&sec_q_lock);
	uint16_t         i;
	uint16_t         n = 0u;

	for (i = 0u; i < sec_q_count; i++) {
		struct sec_pkt *p = &sec_q[(sec_q_head + i) % SEC_QUEUE_DEPTH];

		if (p->ch != ch) {
			sec_q[(sec_q_head + n) % SEC_QUEUE_DEPTH] = *p;
			n++;
		}
	}
	sec_q_count = n;
	k_spin_unlock(&sec_q_lock, key);
}

void radiant_sec_rx_restart(uint8_t ch)
{
	RADIANT_SEC_ASSERT_LOCKED();
	struct sec_ctx *c = ctx_of(ch);

	if (c != NULL) {
		/* Packets heard before the close and not yet pumped would open
		 * a window after the discard; the host has been told the
		 * channel closed, so they are dropped with it. */
		q_purge(ch);
		rx_discard(c);
	}
}

void radiant_sec_channel_release(uint8_t ch)
{
	RADIANT_SEC_ASSERT_LOCKED();
	struct sec_ctx *c = ctx_of(ch);

	if (c == NULL) {
		return;
	}

	/* Queued ciphertext belongs to the context being released; left here
	 * it is judged under whatever key this channel number gets next
	 * (review 2026-10-31, A6-1). */
	q_purge(ch);

	radiant_sec_key_destroy(&c->k_root);
	radiant_sec_key_destroy(&c->k_enc);
	radiant_sec_key_destroy(&c->k_auth);
	memset(c, 0, sizeof(*c));
	sec_of[ch] = 0xFFu;
}

void radiant_sec_reset(void)
{
	RADIANT_SEC_ASSERT_LOCKED();
	uint8_t i;

	sec_map_init();
	for (i = 0u; i < SEC_MAX_CH; i++) {
		radiant_sec_key_destroy(&sec[i].k_root);
		radiant_sec_key_destroy(&sec[i].k_enc);
		radiant_sec_key_destroy(&sec[i].k_auth);
	}
	memset(sec, 0, sizeof(sec));
	memset(sec_of, 0xFF, sizeof(sec_of));

	{
		/* The ISR end of the queue may be mid-ingest. */
		k_spinlock_key_t key = k_spin_lock(&sec_q_lock);

		sec_q_head = 0u;
		sec_q_count = 0u;
		k_spin_unlock(&sec_q_lock, key);
	}
}

enum radiant_sec_verdict radiant_sec_last_verdict(uint8_t ch)
{
	const struct sec_ctx *c = ctx_of(ch);

	return (c == NULL) ? RADIANT_SEC_VERDICT_CLEAR : c->last_verdict;
}

void radiant_sec_stat_enrolment(uint8_t ch)
{
	RADIANT_SEC_ASSERT_LOCKED();
	struct sec_ctx *c = ctx_of(ch);

	/* Silent for a channel with no context. Unreachable from the callers
	 * (each installs or wraps a key here first), but a counter that faulted
	 * on an unkeyed channel would be worse than one that missed a tick. */
	if (c != NULL) {
		stat_bump(&c->stats.enrolments);
	}
}

#if defined(CONFIG_RADIANT_SEC_PAIRING_X25519)
int radiant_sec_wrap_root(uint8_t ch, const struct radiant_sec_key *k_wrap,
			  const struct radiant_sec_key *k_mac, uint8_t *out)
{
	RADIANT_SEC_ASSERT_LOCKED();
	const struct sec_ctx *c = ctx_of(ch);

	/* Over-air enrolment delivers this root rather than replacing it, and
	 * the sealing starts here because nothing else may read k_root. */
	if (c == NULL || c->k_root.bits == 0u) {
		return RADIANT_SEC_ENOKEY;
	}
	if (c->k_root.bits != 128u) {
		return RADIANT_SEC_ENOTSUP;
	}
	memcpy(out, c->k_root.b, RADIANT_SEC_BLOCK_BYTES);
	return radiant_sec_pair_seal(k_wrap, k_mac, out);
}
#endif

void radiant_sec_stat_verdict_dropped(uint8_t ch)
{
	RADIANT_SEC_ASSERT_LOCKED();
	struct sec_ctx *c = ctx_of(ch);

	if (c != NULL) {
		stat_bump(&c->stats.verdict_events_dropped);
	}
}

void radiant_sec_get_stats(uint8_t ch, struct radiant_sec_stats *out)
{
	RADIANT_SEC_ASSERT_LOCKED();
	const struct sec_ctx *c = ctx_of(ch);

	if (out == NULL) {
		return;
	}
	if (c == NULL) {
		memset(out, 0, sizeof(*out));
		return;
	}
	*out = c->stats;
}

void radiant_sec_get_state(uint8_t ch, struct radiant_sec_state *out)
{
	RADIANT_SEC_ASSERT_LOCKED();
	const struct sec_ctx *c = ctx_of(ch);

	if (out == NULL) {
		return;
	}
	memset(out, 0, sizeof(*out));
	if (c == NULL) {
		out->last_verdict = RADIANT_SEC_VERDICT_CLEAR;
		return;
	}

	out->switches = c->switches;
	out->w = c->w;
	out->page_lo = c->page_lo;
	out->page_hi = c->page_hi;
	out->epoch = c->epoch;
	out->last_verdict = c->last_verdict;
	out->secured = ctx_armed(c);
	out->keyed = ctx_keyed(c);

	if (c->epoch_set) {
		/* Truncated to 16 bits because that is the counter's own width -
		 * the high bits are the epoch's business, not this field's. */
		out->expected_index =
			(uint16_t)expected_index(c, (uint64_t)radiant_radio_now());
	}
}

/* ── Transmit ───────────────────────────────────────────────────────────── */

/*
 * Absorb one transmitted packet into the running window CMAC, closing the
 * window when full. The resulting tag is sent across the NEXT window, one
 * byte per packet - forced, not chosen: encrypt-then-MAC means the tag
 * depends on all W packets, so the first packet's byte can't be known until
 * the last is built.
 */
static void tx_absorb(struct sec_ctx *c, const uint8_t *pay, uint16_t counter)
{
	uint16_t start = (uint16_t)(counter - (counter % c->w));
	uint8_t  tag[RADIANT_SEC_BLOCK_BYTES];
	uint8_t  nonce[RADIANT_SEC_BLOCK_BYTES];

	if (!c->tx_win_open || c->tx_win_start != start) {
		radiant_sec_nonce_block(nonce, c->epoch, c->devnum, start,
					RADIANT_SEC_DOM_SPREAD_MAC);
		if (radiant_sec_cmac_init(&c->tx_cmac, &c->k_auth) !=
		    RADIANT_SEC_OK) {
			c->tx_win_open = false;
			return;
		}
		(void)radiant_sec_cmac_update(&c->tx_cmac, nonce, sizeof(nonce));
		c->tx_win_open = true;
		c->tx_win_start = start;
	}

	/* Bytes [0..6] as they go on the air, including the page number - omit
	 * byte [0] and an attacker who flips it reinterprets the same
	 * authenticated bits under a different schema. Byte [7] carries the
	 * tag itself. */
	(void)radiant_sec_cmac_update(&c->tx_cmac, pay, 7u);

	if ((uint8_t)(counter % c->w) == (uint8_t)(c->w - 1u)) {
		if (radiant_sec_cmac_final(&c->tx_cmac, tag) == RADIANT_SEC_OK) {
			memcpy(c->tx_prev_tag, tag, c->w);
			c->tx_prev_valid = true;
		}
		c->tx_win_open = false;
		radiant_sec_wipe(tag, sizeof(tag));
	}
}

/*
 * The slot `t_sync` belongs to, counted from slot 0 of the epoch the host set.
 * The spacing is radiant_channel_counts_to_us() - the rounded microseconds a
 * channel advances its slot clock by, MISSED and DENIED slots included - so
 * every slot of a master lands exactly on an integer and the rounding below
 * only ever absorbs the latch's own offset. Exact 1/32768 counts would creep
 * against that clock by up to half a microsecond a slot.
 */
static int tx_slot_index(struct sec_ctx *c, uint64_t t_sync, uint32_t *idx)
{
	uint64_t slot_us = radiant_channel_counts_to_us(c->period_counts);
	uint64_t n;
	int64_t  d;

	if (slot_us == 0u) {
		return RADIANT_SEC_EINVAL;
	}
	if (!c->tx_latched) {
		/* The host's anchor need not fall on a slot; whatever slot is
		 * nearest is this one, and every later slot counts from it. */
		n = (since_anchor(c, t_sync) + slot_us / 2u) / slot_us;
		c->tx_zero_t = (int64_t)t_sync - (int64_t)(n * slot_us);
		c->tx_latched = true;
	}

	d = (int64_t)t_sync - c->tx_zero_t + (int64_t)(slot_us / 2u);
	if (d < 0) {
		return RADIANT_SEC_EINVAL;   /* before slot 0 */
	}
	n = (uint64_t)d / slot_us;
	if (n > UINT32_MAX) {
		return RADIANT_SEC_EINVAL;
	}
	*idx = (uint32_t)n;
	return RADIANT_SEC_OK;
}

int radiant_sec_tx_transform(uint8_t ch, uint8_t *pay, uint8_t len,
			     uint64_t t_sync)
{
	struct sec_ctx *c = ctx_of(ch);
	uint8_t         nonce[RADIANT_SEC_BLOCK_BYTES];
	uint32_t        idx;
	uint16_t        counter;
	int             rc;

	if (!ctx_keyed(c) || pay == NULL || len < SEC_PAGE_BYTES) {
		/* An unsecured channel is posted from the scheduler's terminal
		 * callback too and touches no shared state here, so it is not
		 * held to the lock. */
		return RADIANT_SEC_OK;
	}
	if (!c->epoch_set) {
		/* PENDING (item 5): keyed, no epoch. A secured-range page is
		 * withheld, never sent in the clear; the rest travel as on an
		 * armed channel. Field reads only, so it needs no lock and is
		 * the one extra branch an armed channel pays. */
		return page_secured(c, pay[0]) ? RADIANT_SEC_EUNARMED
					       : RADIANT_SEC_OK;
	}
	/* From here the call is a SECURED master's, and it reads and writes the
	 * channel's window state and the shared AES schedule: thread context
	 * under the port's lock. The port reaches it only from
	 * api_post_master_tx() via the pump; api_sched_done() leaves a secured
	 * master to the pump. */
	RADIANT_SEC_ASSERT_LOCKED();
	if (!page_secured(c, pay[0])) {
		/* The descriptor and the common pages travel in the clear, and
		 * the range is what makes that mechanical. They touch no state:
		 * the next secured slot's counter comes from time, so it already
		 * counts this one. */
		return RADIANT_SEC_OK;
	}
	if (c->tx_spent) {
		/* The last wrap found no epoch to advance into: every packet
		 * from here would reuse an (epoch, devnum, counter) nonce. The
		 * caller withholds TX on a non-OK return. A new epoch clears
		 * this (radiant_sec_set_epoch). */
		return RADIANT_SEC_EINVAL;
	}

	rc = tx_slot_index(c, t_sync, &idx);
	if (rc != RADIANT_SEC_OK) {
		return rc;
	}

	if (c->tx_last_valid) {
		if (idx == c->tx_last_idx) {
			/* The same slot posted again (request_tx refused, then
			 * re-posted): the bytes it already has, whatever the
			 * host wrote since. A second build would be a second
			 * ciphertext under this slot's nonce and a second
			 * absorb into its window's MAC. Unless a policy change
			 * since made those bytes the old policy's: then nothing
			 * goes out in this slot (review 2026-11-17 item 2). */
			if (c->tx_last_stale) {
				return RADIANT_SEC_EINVAL;
			}
			memcpy(pay, c->tx_last_out, SEC_PAGE_BYTES);
			return RADIANT_SEC_OK;
		}
		if (idx < c->tx_last_idx) {
			/* A slot already passed. Nothing goes out. */
			return RADIANT_SEC_EINVAL;
		}
	}

	if ((idx >> 16) > c->tx_wraps) {
		/* The wrap - one or several, after a long silence. Advancing the
		 * epoch stops the counter repeating under one (epoch, devnum);
		 * the receiver derives the same advance from time. If it cannot
		 * advance (no headroom left), nothing secured goes out again
		 * until a new epoch is installed - it used to carry on and reuse
		 * the keystream (review 2026-10-31, D1-6(a)). Past the epoch
		 * ceiling is different: withheld, not spent, and this same
		 * slot-by-slot retry advances once the authority raises it. */
		rc = advance_epoch(c, (uint16_t)((idx >> 16) - c->tx_wraps));
		if (rc != RADIANT_SEC_OK) {
			c->tx_spent = rc != RADIANT_SEC_EAGAIN;
			return rc;
		}
		c->tx_wraps = (uint16_t)(idx >> 16);
		c->tx_prev_valid = false;
		c->tx_win_open = false;
	}

	counter = (uint16_t)idx;

	/* radiant_sec owns byte [1] on a secured master channel: a
	 * host-maintained counter would repeat across retransmissions (a
	 * master resends its body every slot), and a repeated counter under
	 * one (epoch, devnum) is keystream reuse. It is the slot index, so it
	 * advances on every slot - transmitted, clear or skipped - exactly as
	 * the receiver's time-derived index does. */
	pay[1] = (uint8_t)counter;

	if ((c->switches & RADIANT_SEC_SW_AUTH) != 0u) {
		/* Tag of the previous window; zero until one has closed. So
		 * the first window of an epoch carries nothing in byte [7] -
		 * there is no window -1 for it to authenticate - but the
		 * window ITSELF is verified like any other, by the tag the
		 * second window carries. */
		pay[7] = c->tx_prev_valid
				 ? c->tx_prev_tag[counter % c->w]
				 : 0x00u;
	}

	if ((c->switches & RADIANT_SEC_SW_CONF) != 0u) {
		radiant_sec_nonce_block(nonce, c->epoch, c->devnum, counter,
					RADIANT_SEC_DOM_CTR);
		/* Byte [7] is X_AUTH's tag byte only when X_AUTH is on; without
		 * it that byte is payload and is ciphertext too. */
		rc = radiant_sec_ctr_xor(&c->k_enc, nonce, &pay[2],
					 ((c->switches & RADIANT_SEC_SW_AUTH) != 0u)
						 ? 5u
						 : 6u);
		if (rc != RADIANT_SEC_OK) {
			return rc;
		}
	}

	/* Encrypt then MAC, always, over what's on the air - the MAC covers
	 * ciphertext when X_CONF is on and plaintext when it isn't. */
	if ((c->switches & RADIANT_SEC_SW_AUTH) != 0u) {
		tx_absorb(c, pay, counter);
	}

	memcpy(c->tx_last_out, pay, SEC_PAGE_BYTES);
	c->tx_last_idx = idx;
	c->tx_last_valid = true;
	c->tx_last_stale = false;
	return RADIANT_SEC_OK;
}

/* The ciphertext the acknowledgement path must reuse: api_xfer_broadcast()
 * memcpys the plaintext host buffer as an ack payload, which under X_CONF
 * would leak plaintext. Returning the body already built for the current
 * counter fixes it with no second nonce and no ISR crypto. */
bool radiant_sec_channel_is_secured(uint8_t ch)
{
	/* Keyed, not armed: a pending channel keeps host plaintext off the air
	 * exactly as an armed one does, and a pending master is posted by the
	 * pump, not the scheduler's callback. */
	return ctx_keyed(ctx_of(ch));
}

/* ── Receive ────────────────────────────────────────────────────────────── */

int radiant_sec_rx_ingest(uint8_t ch, const uint8_t *pay, uint8_t len,
			  bool broadcast, uint64_t t_sync)
{
	struct sec_ctx *c = ctx_of(ch);
	k_spinlock_key_t key;
	struct sec_pkt  *slot;

	if (!ctx_keyed(c) || pay == NULL || len == 0u) {
		return RADIANT_SEC_RX_PLAIN;
	}
	if (!page_secured(c, pay[0])) {
		return RADIANT_SEC_RX_PLAIN;
	}

	/* D15: X_AUTH governs what a secured channel BROADCASTS; without this
	 * check an injector could send a secured-range page as acknowledged
	 * data, skip the MAC machinery, and be delivered as trusted. Dropped
	 * and counted here, in ISR context, with no crypto needed. */
	if (!broadcast) {
		stat_bump(&c->stats.dropped_non_broadcast);
		return RADIANT_SEC_RX_DROP;
	}
	/* Review 2026-11-13 item 2: a master's RX shares the epoch and keys its
	 * TX uses, and no legitimate slave sends a secured-range broadcast on
	 * a secured channel. Taken, a forged one near a wrap advanced the
	 * master's epoch for good, and the master's own windows reflected back
	 * verified (the nonce carries no direction). Refused here, behind the
	 * armed and range tests, so an unsecured channel pays nothing. */
	if (radiant_channel_is_master(ch)) {
		stat_bump(&c->stats.dropped_direction);
		return RADIANT_SEC_RX_DROP;
	}
	/* PENDING (item 5): keyed, no epoch, so nothing can be decrypted or
	 * verified. Dropped, never delivered as if it were plain, and counted
	 * in dropped_policy. One field test for an armed channel. */
	if (!c->epoch_set) {
		stat_bump(&c->stats.dropped_policy);
		return RADIANT_SEC_RX_DROP;
	}

	key = k_spin_lock(&sec_q_lock);
	if (sec_q_count == SEC_QUEUE_DEPTH) {
		/* Drop the OLDEST - dropping the newest would break every
		 * window after it too. Counted on the channel that lost it,
		 * which may not be this one (review 2026-12-04, item 2). A
		 * victim with no context has no 0xF4 status to count in; none
		 * should be queued, as q_purge() runs on every unkey and root. */
		struct sec_ctx *v = ctx_of(sec_q[sec_q_head].ch);

		if (v != NULL) {
			stat_bump(&v->stats.dropped_policy);
		}
		sec_q_head = (uint16_t)((sec_q_head + 1u) % SEC_QUEUE_DEPTH);
		sec_q_count--;
	}
	slot = &sec_q[(sec_q_head + sec_q_count) % SEC_QUEUE_DEPTH];
	slot->ch = ch;
	slot->len = (len > SEC_PAGE_BYTES) ? SEC_PAGE_BYTES : len;
	memcpy(slot->pay, pay, slot->len);
	slot->t_sync = t_sync;
	sec_q_count++;
	k_spin_unlock(&sec_q_lock, key);

	return RADIANT_SEC_RX_DEFER;
}

/*
 * Release drop-policy buffer `b` on `verdict`, which was computed for the
 * window starting at `window`. Delivered only if the verdict is VERIFIED AND
 * the buffer holds that window; anything else is dropped whole and counted. A
 * window mismatch is a bug, not an attack - the buffers advance with
 * rx_prev_start by construction - so it fails closed, into dropped_policy.
 *
 * No LOG_ERR for the mismatch, deliberately: this file has never logged, and
 * the Feather security.conf image registers no `radiant` log module for the
 * LOG_MODULE_DECLARE above to bind to - one LOG_* call here and that image
 * fails to link on `log_const_radiant`, while the ztest images link fine.
 */
static void hold_flush(struct sec_ctx *c, uint8_t b,
		       enum radiant_sec_verdict verdict, uint16_t window)
{
	bool    release = verdict == RADIANT_SEC_VERDICT_VERIFIED &&
			  c->hold_start[b] == window;
	uint8_t i;

	for (i = 0u; i < c->n_hold[b]; i++) {
		if (release) {
			radiant_sec_deliver(c->ch, c->hold[b][i],
					    SEC_PAGE_BYTES, verdict,
					    c->hold_t[b][i]);
		} else {
			stat_bump(&c->stats.dropped_policy);
		}
	}
	c->n_hold[b] = 0u;
}

/*
 * Close the window that just filled: compare its tag bytes against the tag
 * computed for the PREVIOUS window, then make this window's own tag the one
 * to compare next time. Order matters - window k's bytes authenticate window
 * k-1, so the comparison must happen before rx_prev_tag is overwritten.
 *
 * Under the drop policy the verdict computed here releases the PREVIOUS
 * window's buffer, never the closing one's: window k's packets are not
 * covered by anything until window k+1's tag bytes arrive, so they stay held
 * through this close and are judged at the next. Releasing the closing window
 * here - on window k-1's verdict - was review D1-1.
 *
 * Runs once per window HEARD, not once per window on the air: a window with
 * no packet received never opens and so never closes. That keeps the buffers
 * and rx_prev_* paired, since both advance here and only here - if window
 * k+1 is lost entirely, the close of k+2 judges k (against tag bytes meant
 * for k+1, so UNVERIFIED for a genuine sender) and flushes the buffer that
 * holds k. hold_start is the check on that pairing, not the mechanism.
 *
 * This is also the only place the clock (epoch_anchor) and the replay floor
 * move, and only on VERIFIED: unverified input must not move state that
 * judges later input. They used to move on every packet that passed the
 * replay check, a window or two before its verdict existed, so a keyless
 * injector could drag the clock 127 periods per forged packet
 * (docs/radiant-security.md 3.1). `last` is the packet that closed the window
 * in-window - its last counter - or NULL when a packet from another window
 * closed it. Only the former can have a tag of its own: a window that never
 * saw its last counter is incomplete unless a counter repeated, and a repeat
 * cannot verify either. `now` is the closing packet's t_sync, low 32 bits.
 *
 * Failed judgements are budgeted: at most one per W periods of receive time,
 * after one spare (rx_judge_tat). A tracked channel hears one frame per slot,
 * so a guess at a tag cost W periods there anyway; a background scan hears
 * every frame on the air, and a window may be reopened and judged again, so
 * without the budget an injector guessed a W=2 tag at air rate (security
 * review 2026-11-22; docs/radiant-security.md 7.5). Only a comparison that
 * ran and failed is charged; a genuine stream fails one only when a whole
 * window is lost, at most once per 2W periods, so it never meets the budget.
 */
static void rx_close_window(struct sec_ctx *c, const struct sec_pkt *last,
			    uint16_t counter, uint32_t now)
{
	uint8_t                  own[RADIANT_SEC_BLOCK_BYTES];
	enum radiant_sec_verdict verdict = RADIANT_SEC_VERDICT_UNVERIFIED;
	uint64_t                 period_us = period_us_of(c);
	/* W periods, at most 8 x 2 s: 32 bits, like the budget's clock. */
	uint32_t                 gap = c->w * (uint32_t)period_us;
	uint32_t                 ahead = c->rx_judge_tat - now;
	bool                     tag_full;
	bool                     own_ok;

	/* Did this window carry a complete tag? Judges the PREVIOUS window. */
	tag_full = c->rx_tag_have == (uint8_t)((1u << c->w) - 1u);

	/* Could this window produce a tag of its own? Will judge the NEXT. */
	own_ok = last != NULL && !c->rx_broken && c->rx_absorbed == c->w;

	if (c->rx_prev_seen) {
		/* The closing window must lie AFTER the judged one and less
		 * than 256 counters on. Usually it is the next window; a run of
		 * windows that carried only clear pages is skipped by the
		 * sender's tag (section 3.2), so adjacency can't be demanded.
		 * But 256 on is where byte [1] repeats: a window left pending
		 * across a quiet gap could be judged by forged pages aliasing
		 * it 256 counters later, carrying the recorded tag bytes of the
		 * window that followed it, and the host would bind the forgery
		 * to the VERIFIED (review of fix/sec-verdict-event, finding 1).
		 * A window at or behind the judged one is a reopen. Either is
		 * UNVERIFIED, for the event and the drop policy alike. */
		uint16_t span = (uint16_t)(c->rx_win_start - c->rx_prev_start);
		/* And the guess budget still holds a judgement: refused only
		 * while rx_judge_tat is more than W periods ahead. It is never
		 * more than 2W ahead, so anything further is behind, or stale
		 * past the 32-bit wrap: spare, not spent. */
		bool     judge = c->rx_prev_valid && tag_full && span >= c->w &&
			     span < 256u && (uint32_t)(ahead - gap - 1u) >= gap;

		if (judge &&
		    radiant_sec_ct_equal(c->rx_prev_tag, c->rx_tag, c->w)) {
			/* The previous window's closing packet is now known
			 * to be the sender's - bytes, counter and all; only
			 * its arrival time could be a replay's. The first
			 * verified window after a reset is taken whole (the
			 * host's 0xF3 anchor error, once); after that the
			 * clock slews at most period/16 per window. Real
			 * drift is ~0.004 period per window, so the limit
			 * binds only on a jam-and-replay-late attacker, who
			 * gains 1/16 period per window instead of 128. */
			int32_t step = c->rx_prev_err;
			int32_t lim = (int32_t)(period_us >> 4);

			if (c->rx_floor != 0u) {
				step = (step > lim) ? lim
						    : ((step < -lim) ? -lim : step);
			}
			/* Before boot is as good an anchor as any. */
			c->epoch_anchor += step;
			c->rx_floor = (uint16_t)(c->rx_prev_start + c->w);

			verdict = RADIANT_SEC_VERDICT_VERIFIED;
			stat_bump(&c->stats.windows_verified);
		} else {
			stat_bump(&c->stats.windows_unverified);
		}
		if (judge) {
			/* From max(rx_judge_tat, now): a failed guess spends W
			 * periods, and a pass keeps the 32-bit value fresh, so
			 * on a stream that verifies it never goes stale. */
			c->rx_judge_tat =
				now + ((ahead <= gap) ? ahead : 0u) +
				((verdict == RADIANT_SEC_VERDICT_VERIFIED) ? 0u
									   : gap);
		}
		c->last_verdict = verdict;
		if ((c->switches & RADIANT_SEC_SW_DROP_UNVER) != 0u) {
			hold_flush(c, c->hold_cur ^ 1u, verdict,
				   c->rx_prev_start);
		}
		/* After the release, so a port queueing both (the 0xF8 event)
		 * puts the verdict behind the packets it covers. */
		radiant_sec_window_verdict(c->ch, c->rx_prev_start, verdict,
					   c->w, c->switches, c->verdict_seq++);
	} else if ((c->switches & RADIANT_SEC_SW_DROP_UNVER) != 0u) {
		/* The first window heard since a reset: there is no previous
		 * window, so nothing to judge and the other buffer should be
		 * empty - flushed UNVERIFIED anyway, so a bug that left it
		 * full drops rather than delivers. The window closing now
		 * stays held. Its own tag bytes are zeros (no window -1), but
		 * the next window's bytes authenticate it like any other,
		 * which is why it is no longer dropped here. */
		hold_flush(c, c->hold_cur ^ 1u, RADIANT_SEC_VERDICT_UNVERIFIED,
			   c->rx_win_start);
	}

	if (own_ok &&
	    radiant_sec_cmac_final(&c->rx_cmac, own) == RADIANT_SEC_OK) {
		/* Where this window's closing packet says the epoch began,
		 * against the anchor as it now stands. Measured per window, not
		 * per packet, and applied only if this window verifies. Bounded
		 * by the replay slack to ~129 periods (258 s at the longest
		 * period); the saturation below is defence only. */
		int64_t err = (int64_t)last->t_sync -
			      (int64_t)((uint64_t)counter * period_us) -
			      c->epoch_anchor;

		c->rx_prev_err = (err > INT32_MAX)
					 ? INT32_MAX
					 : ((err < -INT32_MAX) ? -INT32_MAX
							       : (int32_t)err);
		memcpy(c->rx_prev_tag, own, RADIANT_SEC_BLOCK_BYTES);
		c->rx_prev_valid = true;
	} else {
		/* An incomplete window can't authenticate the next one
		 * either - say so rather than comparing against a tag
		 * computed over fewer packets than the sender used. */
		c->rx_prev_valid = false;
	}
	c->rx_prev_seen = true;
	c->rx_prev_start = c->rx_win_start;
	/* The closing window's buffer becomes the previous one, and the one
	 * just flushed takes the next window. Unconditional, policy bit or
	 * not, so the pairing never depends on which path ran. */
	c->hold_cur ^= 1u;

	radiant_sec_wipe(own, sizeof(own));
	c->rx_win_open = false;
}

static void rx_open_window(struct sec_ctx *c, uint16_t start, bool at_boundary)
{
	uint8_t nonce[RADIANT_SEC_BLOCK_BYTES];

	c->rx_win_start = start;
	c->rx_absorbed = 0u;
	c->rx_tag_have = 0u;
	c->rx_broken = !at_boundary;
	c->rx_win_open = true;
	memset(c->rx_tag, 0, sizeof(c->rx_tag));

	radiant_sec_nonce_block(nonce, c->epoch, c->devnum, start,
				RADIANT_SEC_DOM_SPREAD_MAC);
	if (radiant_sec_cmac_init(&c->rx_cmac, &c->k_auth) != RADIANT_SEC_OK) {
		c->rx_broken = true;
		return;
	}
	(void)radiant_sec_cmac_update(&c->rx_cmac, nonce, sizeof(nonce));
}

static void rx_process(struct sec_pkt *pkt)
{
	struct sec_ctx *c = ctx_of(pkt->ch);
	uint8_t         nonce[RADIANT_SEC_BLOCK_BYTES];
	uint32_t        expected;
	uint16_t        counter;
	uint16_t        epoch_delta = 0u;
	uint16_t        start;

	/* tx_latched: defence in depth behind the master refusal at ingest
	 * (which counts it) - nothing on the RX path may move the epoch of a
	 * context that transmits. */
	if (!ctx_armed(c) || pkt->len < SEC_PAGE_BYTES || c->tx_latched) {
		return;
	}

	expected = expected_index(c, pkt->t_sync);
	counter = resolve_counter(expected, pkt->pay[1], &epoch_delta);

	if (epoch_delta != 0u) {
		if (advance_epoch(c, epoch_delta) != RADIANT_SEC_OK) {
			/* A wrap past the headroom or the authority's ceiling:
			 * time says this page is from an epoch the channel may
			 * not take, so it is counted as time-inconsistent
			 * (sec review 2026-11-17 item 3), not dropped silently. */
			goto drop_time;
		}
		rx_discard(c);
		c->rx_floor = 0u;
		/* `expected` was computed against the old epoch's anchor (~65536)
		 * and the counter now counts from 0 again: compared as they
		 * stand, new-epoch packet 0 was refused as a replay, every
		 * time, so window 0 of a new epoch could never verify.
		 * advance_epoch() has moved the anchor; re-read it. */
		expected = expected_index(c, pkt->t_sync);
		/* The fourth reset site, and the one that had no hold reset
		 * at all while there was one buffer. Two make it load-bearing:
		 * the old epoch's last window would sit in the previous buffer
		 * and be judged by the new epoch's first verdict, and the open
		 * window's buffer would take new-epoch packets on top of
		 * old-epoch ones. Nothing dropped here could still verify: the
		 * last old-epoch window's tag would ride in new-epoch window 0,
		 * which carries zeros (the sender clears its tag at the wrap),
		 * and the window before it is still held only if that last
		 * window's tag bytes never all arrived. (rx_discard() above
		 * holds the hold reset.) */
	}

	/* D5's replay rejection; survives a receiver reboot in a way a
	 * volatile high-water mark can't. Slack is stated in packet counts
	 * because the anchor re-establishes on every verified window, so
	 * this bounds drift since the last one, not across a session. And the
	 * in-session floor beside it: below rx_floor is a window that has
	 * already verified, which must not verify twice (radiant-security.md
	 * 7.6). */
	if ((expected > counter && (uint32_t)(expected - counter) > 128u) ||
	    counter < c->rx_floor) {
drop_time:
		stat_bump(&c->stats.dropped_replay);
		return;
	}

	/* MAC first, then decrypt - the sender did encrypt-then-MAC, so the
	 * MAC covers ciphertext. Absorbing here while pkt->pay is still what
	 * was on the air makes that free; doing the XOR first would cost a
	 * second copy or re-deriving the keystream. */
	if ((c->switches & RADIANT_SEC_SW_AUTH) != 0u) {
		start = (uint16_t)(counter - (counter % c->w));
		if (!c->rx_win_open || c->rx_win_start != start) {
			if (c->rx_win_open) {
				rx_close_window(c, NULL, 0u,
						(uint32_t)pkt->t_sync);
			}
			rx_open_window(c, start, (counter % c->w) == 0u);
		}

		if (!c->rx_broken) {
			/* Bytes [0..6] as they arrived, including the page
			 * number. Byte [7] is the tag itself. */
			if (radiant_sec_cmac_update(&c->rx_cmac, pkt->pay, 7u) ==
			    RADIANT_SEC_OK) {
				c->rx_absorbed++;
			} else {
				c->rx_broken = true;
			}
		}

		c->rx_tag[counter % c->w] = pkt->pay[7];
		c->rx_tag_have |= (uint8_t)(1u << (counter % c->w));
	}

	if ((c->switches & RADIANT_SEC_SW_CONF) != 0u) {
		radiant_sec_nonce_block(nonce, c->epoch, c->devnum, counter,
					RADIANT_SEC_DOM_CTR);
		if (radiant_sec_ctr_xor(&c->k_enc, nonce, &pkt->pay[2],
					((c->switches & RADIANT_SEC_SW_AUTH) != 0u)
						? 5u
						: 6u) != RADIANT_SEC_OK) {
			return;
		}
	}

	if ((c->switches & RADIANT_SEC_SW_AUTH) == 0u) {
		/* X_CONF alone: no window, no verdict - CLEAR is honest here,
		 * confidential but unauthenticated. Weakest useful config,
		 * and the one ANT+ shipped. */
		c->last_verdict = RADIANT_SEC_VERDICT_CLEAR;
		radiant_sec_deliver(c->ch, pkt->pay, pkt->len,
				    RADIANT_SEC_VERDICT_CLEAR, pkt->t_sync);
		return;
	}

	/* No re-anchor here: this packet is not verified yet, and the clock
	 * moves only on a verified window (rx_close_window()). */

	if ((c->switches & RADIANT_SEC_SW_DROP_UNVER) != 0u) {
		uint8_t b = c->hold_cur;

		/* Into the open window's buffer, tagged with that window. A
		 * buffer only ever holds one window - a packet for another
		 * closes the open one first, above - so a mismatch here is a
		 * bug, and poisoning the tag makes its flush drop the lot. */
		if (c->n_hold[b] == 0u) {
			c->hold_start[b] = c->rx_win_start;
		} else if (c->hold_start[b] != c->rx_win_start) {
			c->hold_start[b] = HOLD_START_POISON;
		}
		if (c->n_hold[b] < RADIANT_SEC_W_MAX) {
			memcpy(c->hold[b][c->n_hold[b]], pkt->pay,
			       SEC_PAGE_BYTES);
			c->hold_t[b][c->n_hold[b]] = pkt->t_sync;
			c->n_hold[b]++;
		} else {
			/* Only a repeated counter fills a buffer past W, and
			 * that window cannot verify; counted, not silent. */
			stat_bump(&c->stats.dropped_policy);
		}
	} else {
		/* D6: delivered, marked, not discarded - genuinely unverified
		 * at this instant; the verdict follows via
		 * radiant_sec_window_verdict() once the tagging window
		 * completes. Discarding instead would cost W packets per one
		 * lost (3.2% loss at W=8 vs. the ~0.4% floor) and hand an
		 * attacker a W-for-1 denial of service. */
		c->last_verdict = RADIANT_SEC_VERDICT_UNVERIFIED;
		radiant_sec_deliver(c->ch, pkt->pay, pkt->len,
				    RADIANT_SEC_VERDICT_UNVERIFIED,
				    pkt->t_sync);
	}

	if ((uint8_t)(counter % c->w) == (uint8_t)(c->w - 1u)) {
		rx_close_window(c, pkt, counter, (uint32_t)pkt->t_sync);
	}
}

void radiant_sec_pump(void)
{
	RADIANT_SEC_ASSERT_LOCKED();
	for (;;) {
		k_spinlock_key_t key;
		struct sec_pkt   pkt;

		key = k_spin_lock(&sec_q_lock);
		if (sec_q_count == 0u) {
			k_spin_unlock(&sec_q_lock, key);
			return;
		}
		pkt = sec_q[sec_q_head];
		sec_q_head = (uint16_t)((sec_q_head + 1u) % SEC_QUEUE_DEPTH);
		sec_q_count--;
		k_spin_unlock(&sec_q_lock, key);

		/* Outside the spinlock: AES happens here and must not run
		 * with interrupts masked. */
		rx_process(&pkt);
	}
}
