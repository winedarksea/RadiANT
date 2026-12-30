/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_ant.c - integration layer: <radiant/radiant_ant.h>'s radiant_ant_* entry points
 * on top of the radiant modules, plus the seams none of them own.
 *
 * Clean-room: nothing here derives from sdk-ant, libant.a, disassembly, or ANT+
 * profile documents. See docs/decisions.md#adr-0002.
 *
 * This file owns the key -> address table, the SDU masks, the advanced burst
 * config, encryption slots, per-channel device ID lists, one broadcast payload
 * per channel, the event thread, and the surrogate operation ids that attribute
 * terminal events to channels. Everything else forwards to the channel, sched,
 * search, event and transfer modules.
 *
 * Posting is not committing: radiant_sched_request_rx()/_tx() change the plan
 * and radiant_sched_tick() acts on it. Thread context posts everything and ticks
 * once at the end of pump(), so overlapping windows can merge. Callbacks never
 * tick. radiant_sched.c has no timer, so a request refused with EBUSY or ESTATE
 * is retried by the event thread, which then wakes every
 * RADIANT_API_HOUSEKEEP_MS until it is armed (radiant_sched_recheck_at()).
 *
 * The event thread wakes only for work or a deadline (battery plan, Stream A).
 * Work: a queued message, every scheduler completion (api_sched_done()), a
 * frame deferred to the security pump, and the host calls that create timed
 * work (api_pump_kick_locked(); the per-slot broadcast write and the pairing
 * start only when the thread sleeps past it, radiant_ant_kick_locked()). After
 * each pass api_wait_locked() picks the next wait: the 50 ms tick while a
 * channel searches or closes, or the pump owes a post it could not make; else
 * the earliest deadline; else CONFIG_RADIANT_API_IDLE_WAKE_MS. A tracked
 * channel needs no tick: its windows and a master's slots are re-posted from
 * the completion chain, and each completion wakes the thread anyway.
 *
 * radiant_event_drain() is thread context only and is never re-entered, so it
 * never runs inside an radiant_ant_* call (radiant_ant_stack_reset() flushes instead). It runs
 * on this file's event thread, woken by radiant_event_wakeup().
 *
 * Key -> address (ADR 0029, amending ADR 0002). Garmin's derivation is not
 * public and is never fitted from samples, so the known-key table below holds
 * only published keys whose address is known: ANT+ (-> A6 C5), the public
 * network key (-> 5B 25) and ANT-FS (-> 3B A3); the last two were measured
 * from owned hardware on 2026-12-09 (docs/ant-radio-link.md, "Known keys"). An unkeyed
 * network is on the public network, as on a real ANT part. Every other key is
 * accepted and given the RadiANT-native address, radiant_net_addr_native():
 * RadiANT devices sharing a key hear each other, and Garmin ANT devices on
 * that key are NOT heard. For A/B work against libant.a, use one of the three
 * known keys.
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>
#if defined(CONFIG_HWINFO)
#include <zephyr/drivers/hwinfo.h>
#endif

#include <radiant/radiant_wire.h>
#include <radiant/radiant_ant.h>

#include "radiant_ant_internal.h"
#include "radiant_ant_priv.h"
#include <radiant/radiant_channel.h>
#include <radiant/radiant_count.h>
#include <radiant/radiant_crc_repair.h>
#include <radiant/radiant_diag.h>
#include <radiant/radiant_event.h>
#include <radiant/radiant_frame.h>
#include <radiant/radiant_noise.h>
#include <radiant/radiant_own_frame.h>
#include <radiant/radiant_profile_sanity.h>
#include <radiant/radiant_radio_hal.h>
#include <radiant/radiant_sched.h>
#if defined(CONFIG_RADIANT_SCHED_DIAG)
#include <radiant/radiant_sched_diag.h>
#endif
#if defined(CONFIG_RADIANT_SWI)
#include <radiant/radiant_swi.h>
#endif
#include <radiant/radiant_search.h>
#include <radiant/radiant_sec.h>
#include <radiant/radiant_sec_compat.h>
#include <radiant/radiant_transfer.h>

/* Uses CONFIG_RADIANT_LOG_LEVEL so this module can be raised when debugging. */
LOG_MODULE_REGISTER(radiant_api, CONFIG_RADIANT_LOG_LEVEL);

/*
 * RADIANT_TRANSFER_SEG_* equal RADIANT_ANT_BURST_SEGMENT_* so radiant_ant_burst_tx() forwards
 * the byte unchanged. A wrong END value marks every burst's last block as a
 * middle block, so each transfer times out at 1000 ms.
 */
BUILD_ASSERT(RADIANT_TRANSFER_SEG_CONTINUE == RADIANT_ANT_BURST_SEGMENT_CONTINUE,
	     "burst segment drift: CONTINUE");
BUILD_ASSERT(RADIANT_TRANSFER_SEG_START == RADIANT_ANT_BURST_SEGMENT_START,
	     "burst segment drift: START");
BUILD_ASSERT(RADIANT_TRANSFER_SEG_END == RADIANT_ANT_BURST_SEGMENT_END,
	     "burst segment drift: END");

/* The channel ceiling must agree everywhere it sizes an array. The wire limit
 * is the burst header's low five bits, which still carry any channel below a
 * smaller CONFIG_RADIANT_MAX_CHANNELS, so that check is an upper bound. */
BUILD_ASSERT(RADIANT_CHANNEL_COUNT == RADIANT_SCHED_MAX_CHANNELS,
	     "channel count drift: radiant_channel vs radiant_sched");
BUILD_ASSERT(RADIANT_CHANNEL_COUNT <= (RADIANT_SEARCH_MAX_CHANNELS),
	     "channel count drift: radiant_channel vs radiant_search");
BUILD_ASSERT(RADIANT_CHANNEL_COUNT <= (RADIANT_WIRE_BURST_HEADER_CHANNEL_MASK + 1),
	     "channel count drift: radiant_channel vs the burst header");

/* ---------------------------------------------------------------------------
 * Sizing
 * ---------------------------------------------------------------------------
 */

#define API_CHANNELS ((uint8_t)RADIANT_CHANNEL_COUNT)
#define API_NETWORKS ((uint8_t)RADIANT_CHANNEL_NETWORK_COUNT)

/* Four SDU masks, matching apps/common/ant_radio_stub.c and tools/ant_features.py. */
#define API_SDU_MASKS 4u

/* Four encryption key slots, as in the stub, so A/B diffs do not flag it. */
#define API_CRYPTO_KEYS 4u
#define API_CRYPTO_ID_SIZE                                                    \
	(RADIANT_WIRE_MESG_CONFIG_ENCRYPT_REQ_CONFIG_ID_SIZE - RADIANT_WIRE_CHANNEL_NUM_SIZE)

/* Device IDs per inclusion/exclusion list: four, what a retail stick
 * accepts. Beyond that: RADIANT_WIRE_INVALID_LIST_ID. */
#define API_ID_LIST_MAX 4u
#define API_ID_LIST_BYTES 4u /* [devnum_lo][devnum_hi][dtype][ttype] */

/*
 * Half-width of a tracked channel's receive window (us). Only the ceiling and the
 * fallback when the estimator has nothing to say; radiant_channel_guard_us() is
 * the adaptive value in use.
 */
#define API_SLOT_GUARD_US RADIANT_CHANNEL_GUARD_MAX_US

/*
 * The guard's invariants: the ceiling must cover worst-case drift over every miss
 * up to RX_FAIL_TO_SEARCH, and the adaptive floor must cover one drift period.
 */
BUILD_ASSERT(RADIANT_CHANNEL_GUARD_MAX_US >=
	     (uint32_t)RADIANT_CHANNEL_RX_FAIL_TO_SEARCH *
		     RADIANT_CHANNEL_DRIFT_WORST_US,
	     "the tracked-channel guard ceiling no longer covers worst-case LF "
	     "clock drift across every consecutive miss up to RX_FAIL_TO_SEARCH");
BUILD_ASSERT(RADIANT_CHANNEL_GUARD_MIN_US >= RADIANT_CHANNEL_DRIFT_WORST_US,
	     "the adaptive guard's floor no longer covers one period of "
	     "worst-case LF clock drift, so a narrowed window is weaker than "
	     "the wide one it replaced");

/* Extended assignment bit for background scanning (ANT Message Protocol
 * and Usage Rev 5.1). Hand-defined: not in the generated radiant_wire.h. */
#define API_EXT_ASSIGN_BACKGROUND_SCAN 0x01u

/* Noise-floor log interval: 60 s gives enough windows for a 10th percentile. */
#define API_NOISE_REPORT_US 60000000u

/*
 * Receive-path rate log interval: short enough to give a rate over a bench run.
 * Not shorter, since LOG_MODE_DEFERRED consoles drop other messages when a chatty
 * line fills the buffer. Lower it by hand when chasing a bench problem.
 */
#define API_RXPATH_REPORT_US 30000000u

/*
 * CRC-repair counter log: debug level only. Repair ships on in the dongle apps
 * (owner acceptance, 2026-11-15) and 0xF7 page 10 is the read path for its
 * counters. The periodic line and its timer exist only when this module is
 * raised to DBG, so a shipping image carries neither.
 */
#if defined(CONFIG_RADIANT_CRC_REPAIR) && (CONFIG_RADIANT_LOG_LEVEL >= LOG_LEVEL_DBG)
#define API_CRC_LOG 1
/* CRC-repair counter interval: 10 s, so every sensitivity rung shows a line. */
#define API_CRC_REPORT_US 10000000u
#endif

/*
 * Event thread: 1280 B covers radiant_event_drain()'s frame and pump()'s
 * arithmetic. Priority 6 is below the bridge's parser thread (5), and the order
 * is the point: a higher-priority event thread could preempt the parser between
 * dispatching a command and sending its response, so the event would reach the
 * host first. Keep it greater than BRIDGE_PRIORITY (apps/common/ant_serial_bridge.c);
 * the BUILD_ASSERT below enforces it.
 */
/*
 * Stack sizing. Security transforms add 256 B for radiant_sec_pump()'s CMAC
 * frame. Deliberately generous: an overrun here shows as a wrong answer, not a
 * fault. An arbitrated backend adds 1024 B: the pump's call chain continues
 * through the MPSL gate, and 1280 B overflowed on channel open.
 */
#if defined(CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL)
#define API_EVENT_STACK_GATE 1024
#elif defined(CONFIG_RADIANT_BACKEND_CC26XX)
/* CC26x2's RF_postCmd() path is deeper still (queue walk, power
 * negotiation), so the same stack size applies. */
#define API_EVENT_STACK_GATE 1024
#else
#define API_EVENT_STACK_GATE 0
#endif

#if defined(CONFIG_RADIANT_SEC)
#define API_EVENT_STACK_SIZE (1280 + 256 + API_EVENT_STACK_GATE)
#else
#define API_EVENT_STACK_SIZE (1280 + API_EVENT_STACK_GATE)
#endif
#define API_EVENT_PRIORITY   6

/* radiant_ant_stack_reset()'s bound on waiting for an in-progress delivery. */
#define API_RESET_DRAIN_WAIT_MS 10

BUILD_ASSERT(API_EVENT_PRIORITY > RADIANT_ANT_HOST_THREAD_PRIORITY,
	     "the radiant event thread must be LOWER priority than the "
	     "thread the bridge makes radiant_ant_* calls on, or an event raised "
	     "inside a command is delivered before that command's response");

/* ---------------------------------------------------------------------------
 * The known-key table: permitted sources only (ADR 0029). Any other key gets
 * radiant_net_addr_native() in radiant_ant_network_address_set().
 * ---------------------------------------------------------------------------
 */

/* Keys from Garmin's public network-keys page. The ANT+ address is
 * [rtl_433] [patent US8855246B2] [measured]; the public and ANT-FS ones are
 * [measured] (docs/ant-radio-link.md "Known keys": Garmin USB-m transmitting, CRC-solved,
 * against an A6 C5 control). The all-zero key is not a valid ANT key: a Garmin
 * USB-m given it (or any key it does not accept) stays on the public network,
 * measured the same way, so it maps to the public address here too. Zwift
 * writes it on network 2. */
static const struct {
	uint8_t key[8];
	uint8_t addr[RADIANT_NET_ADDR_LEN];
} api_known_keys[] = {
	{ { 0xB9u, 0xA5u, 0x21u, 0xFBu, 0xBDu, 0x72u, 0xC3u, 0x45u },
	  { RADIANT_NET_ADDR_ANT_PLUS_0, RADIANT_NET_ADDR_ANT_PLUS_1 } },
	{ { 0xE8u, 0xE4u, 0x21u, 0x3Bu, 0x55u, 0x7Au, 0x67u, 0xC1u },
	  { RADIANT_NET_ADDR_PUBLIC_0, RADIANT_NET_ADDR_PUBLIC_1 } },
	{ { 0xA8u, 0xA4u, 0x23u, 0xB9u, 0xF5u, 0x5Eu, 0x63u, 0xC1u },
	  { RADIANT_NET_ADDR_ANT_FS_0, RADIANT_NET_ADDR_ANT_FS_1 } },
	{ { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u },
	  { RADIANT_NET_ADDR_PUBLIC_0, RADIANT_NET_ADDR_PUBLIC_1 } },
};

/* The known address for key, or false. */
static bool api_known_key_addr(const uint8_t *key, uint8_t out[RADIANT_NET_ADDR_LEN])
{
	for (size_t i = 0u; i < ARRAY_SIZE(api_known_keys); i++) {
		if (memcmp(key, api_known_keys[i].key, sizeof(api_known_keys[i].key)) == 0) {
			memcpy(out, api_known_keys[i].addr, RADIANT_NET_ADDR_LEN);
			return true;
		}
	}
	return false;
}

/* ---------------------------------------------------------------------------
 * State
 * ---------------------------------------------------------------------------
 */

/* What this channel's scheduler slot holds, so a completion can be attributed to its requester. */
enum api_slot_kind {
	API_SLOT_NONE = 0,
	API_SLOT_TRACK_RX,  /* a tracked channel's predicted receive window */
	API_SLOT_MASTER_TX, /* a master's own slot */
	API_SLOT_MASTER_RX, /* the turnaround a master listens in after its slot */
	API_SLOT_SEARCH     /* the shared wildcard sweep, carried on this slot */
};

struct api_chan {
	/* Surrogate operation id for radiant_channel.c. radiant_sched.c merges
	 * channels with no id of its own, so this file mints a non-zero token per
	 * accepted post, used only for attribution. */
	uint32_t op;

	uint8_t slot_kind;
	/* Set when anything arrived in the window now ending. */
	bool slot_heard;

	/* The HAL keeps this filter array until the terminal event, so it
	 * cannot be a stack local. */
	struct radiant_rx_filter filter;

	/* Likewise the transmit body: backends DMA straight out of it. */
	uint8_t tx_body[RADIANT_FRAME_BODY_MAX];
	uint8_t tx_body_len;
#if defined(CONFIG_RADIANT_MASTER_BROADCAST_REPLACES_REPEAT)
	/* A master's broadcasts alternate between tx_body and this, so a host
	 * write can replace a booked slot (api_bcast_replace_booked()) without
	 * writing the body the backend may still hold for it. */
	uint8_t tx_body_alt[RADIANT_FRAME_BODY_MAX];
	bool    tx_body_alt_next;
#endif

	/* Broadcast payload: queued by radiant_ant_broadcast_message_tx(), and also
	 * the acknowledgement payload. */
	uint8_t bcast[RADIANT_WIRE_ANT_MAX_PAYLOAD_SIZE];
	bool    bcast_valid;
	bool    bcast_pending;
	/* Host write generation. bcast_gen_tx is the generation the frame in
	 * flight carries. A completion clears bcast_pending only if no newer write
	 * landed since, or that write is lost. */
	uint8_t bcast_gen;
	uint8_t bcast_gen_tx;
	/* Last data packet this master sent, as plaintext. Rev 5.1 p.109: the
	 * next broadcast repeats it after a transfer, until the host writes a
	 * broadcast (which clears last_tx_newer). With
	 * CONFIG_RADIANT_MASTER_BROADCAST_REPLACES_REPEAT it is never sent, and
	 * last_tx_newer only marks a booked slot as the one after a transfer. */
	uint8_t last_tx[RADIANT_TRANSFER_PKT_BYTES];
	bool    last_tx_newer;
#if defined(CONFIG_RADIANT_ANT_TX_SENT_HOOK)
	/* The payload of the master frame that is posted: what the slot sends if
	 * it runs, whatever the host has written since. */
	uint8_t air[RADIANT_WIRE_ANT_MAX_PAYLOAD_SIZE];
#endif
	/* A slave keeps receiving until a real master slot opens the exchange. */
	bool ack_pending;
	uint8_t ack_data[RADIANT_TRANSFER_PKT_BYTES];
	radiant_time_t ack_deadline;
	/* A shared slave's own address (channel type 0x20): the first two
	 * bytes of the host's last broadcast or acknowledged write, as MP
	 * Rev 5.1 sec 8.2 p.47 configures it. Compared at the width the
	 * received frame's transmission type gives (api_shared_to()). */
	uint8_t shared_addr[2];
	bool    shared_addr_set;

#if defined(CONFIG_RADIANT_SEC)
	/* The current slot's ciphertext, sent as the ack payload so host
	 * plaintext never goes on the air. bcast is never modified: its readback
	 * must return what was written. */
	uint8_t sec_pay[RADIANT_WIRE_ANT_MAX_PAYLOAD_SIZE];
	bool    sec_pay_valid;
#endif

	/* One word per entry, wire order [devnum_lsb, devnum_msb, device_type,
	 * trans_type], so radiant_ant_id_list_add() can replace an entry with one store. */
	uint32_t id_list[API_ID_LIST_MAX];
	uint8_t id_list_size;
	bool    id_list_exclude;

	/* radiant_ant_channel_burst_air_set(): the packets of a burst a tracked
	 * window holds air for, 0 none. Cleared by unassign. */
	uint8_t burst_air;

	/* Next host-facing burst sequence number: 0 = no transfer in progress,
	 * 1-3 = mid-transfer. Acknowledged data is a one-packet burst ending LAST. */
	uint8_t in_pkts;

	/* Master turnaround, deferred from api_sched_tx() to api_sched_done().
	 * Posting it from the TX callback reuses the slot still in flight and
	 * swallows that TX's own done(). The TX's time is turn_t_sync. */
	bool    turn_pending;

	/* A tracked RX window is armed and the channel owes its next one on
	 * completion. Bounds the re-post to depth one (see api_sched_done()). Also
	 * set for a master's next TX slot after MISSED/DENIED MASTER_TX. */
	bool    track_repost;

	/* Watchdog state for api_housekeep(): xfer_stuck_since is when the engine
	 * was first seen busy with nothing armed; in_last is the last inbound
	 * packet. Each has a validity flag, since zero is a valid time. */
	bool    xfer_stuck_valid;
	bool    in_last_valid;

	/* Told once per assignment that its search is on a network address the
	 * sweep does not hear (api_search_begin()). offaddr_acquire: it searches
	 * in ACQUIRE mode there, so api_search_permit() refuses every claim.
	 * Written in thread context before the search record is published, read
	 * in the radio interrupt. */
	bool    offaddr_logged;
	bool    offaddr_acquire;

#if defined(CONFIG_RADIANT_SEARCH_PAST_UNANSWERED)
	/* This search passed over an exchange, and in passed_since when it did
	 * first (api_search_takes()). Cleared in thread context before the
	 * search record is published, written in the radio interrupt. */
	bool    passed;
#endif

	/* The times that go with the flags above. Last and together, because
	 * each needs 8-byte alignment: next to its flag it costs 7 bytes. */
	radiant_time_t turn_t_sync;
	radiant_time_t xfer_stuck_since;
	radiant_time_t in_last;
#if defined(CONFIG_RADIANT_SEARCH_PAST_UNANSWERED)
	radiant_time_t passed_since;
#endif
};

static struct api_chan     api_ch[API_CHANNELS];
static struct radiant_transfer api_xfer[API_CHANNELS];
static struct radiant_search   api_search;

static uint8_t api_net_addr[API_NETWORKS][RADIANT_NET_ADDR_LEN];

/* Which api_net_addr[] rows a host installed. An uninstalled row holds the
 * public network's address (api_reset_state()), as a real ANT part's
 * networks default to the public key (Rev 5.1 sec 5.2.5, 9.5.2.7). The sweep
 * still never chooses an unset row while a set one exists, and an assign to
 * an unset network is accepted with a note (radiant_ant_channel_assign()). */
static bool api_net_valid[API_NETWORKS];

/* What a USB host sets and reads back. A bare-metal image has no such host, so
 * it has neither these nor the functions that set and get them. */
#if !defined(CONFIG_RADIANT_PORT_BAREMETAL)
/* [enable, rf payload size, required modes, 0, 0, optional modes, 0, 0,
 *  stall count lsb, stall count msb, retry extension] */
static uint8_t api_adv_burst[11];

static uint8_t api_sdu_mask[API_SDU_MASKS][RADIANT_WIRE_ANT_MAX_PAYLOAD_SIZE];

static uint8_t api_crypto_id[API_CRYPTO_ID_SIZE];
static uint8_t api_crypto_user[RADIANT_WIRE_ENCRYPTION_USER_DATA_SIZE];
#define API_ADV_BURST_ON() (api_adv_burst[0] != 0u)
#else
#define API_ADV_BURST_ON() false
#endif

static uint32_t api_op_next = 1u;
static uint8_t  api_search_slot = RADIANT_SCHED_CH_NONE;
/* Sweep holds api_search_cut_locked() found with no chunk behind them. Zero
 * unless some path replaces the carrier's chunk without ending the hold. */
static uint32_t api_search_stale_holds;
/* Network-0 key install deferred while a sweep chunk is live; applied by
 * the next pump with no carrier. */
static bool     api_search_reinit_pending;
static bool     api_inited;

/* Single-bit CRC repair on this build and backend. Resolved once in
 * radiant_ant_init() by api_crc_repair_setup(). api_post_track_rx() asks the backend
 * for CRC failures; api_sched_rx() acts on them. */
static bool api_crc_repair_on;

/* Repaired frames are also checked by radiant_profile_sanity.c. Only true
 * when api_crc_repair_on is. */
static bool api_profile_sanity_on;

#if defined(CONFIG_RADIANT_CRC_REPAIR)
/* What each tracked channel's clean payloads held still: a repaired one must
 * agree (radiant_crc_repair.h). Written in the radio callback, and in thread
 * context inside radiant_event_crit_enter() (api_repair_forget()). */
static struct radiant_crc_repair_history api_repair_hist;

static void api_repair_forget(uint8_t ch)
{
	unsigned int key = radiant_event_crit_enter();

	radiant_crc_repair_forget(&api_repair_hist, ch);
	radiant_event_crit_exit(key);
}
#else
#define api_repair_forget(ch) ((void)(ch))
#endif

#if RADIANT_COUNTERS
static struct radiant_api_stats api_stats;
#else
/* Each use is a zeroed object of its own, gone after the block it is in, so the
 * compiler drops `api_stats.x++` and a read is 0. The lines that count need no
 * RADIANT_COUNT() this way. Never take its address. */
#define api_stats ((struct radiant_api_stats){0})
#endif

/*
 * Serialises thread-context scheduling passes (the parser and event threads).
 * Thread context only, around bounded work; never around a drain. Radio-callback
 * passes are serialised in radiant_sched.c instead (in_pass, interrupts off).
 */
K_MUTEX_DEFINE(api_lock);

#if defined(CONFIG_RADIANT_SEC_LOCK_CHECK)
uint32_t radiant_ant_api_lock_violations;

bool radiant_ant_api_lock_held(void)
{
	/* k_current_get() in an ISR is the interrupted thread, which would pass
	 * exactly the dangerous case, so an ISR never holds the lock. */
	return !k_is_in_isr() && api_lock.lock_count > 0u &&
	       api_lock.owner == k_current_get();
}

/* The port's half of radiant_sec's lock check (radiant_sec.h). radiant_sec
 * is not re-entrant, so reaching it without api_lock is a bug whether or not
 * a race happens to land. */
void radiant_sec_port_lock_check(const char *who)
{
	if (!radiant_ant_api_lock_held()) {
		radiant_ant_api_lock_violations++;
		__ASSERT(false, "radiant_sec: %s without api_lock", who);
	}
	ARG_UNUSED(who);
}
#endif

#if defined(CONFIG_RADIANT_ACT_SEC_LOCK)
/* See src/profiles/radiant_act_sec_lock.h. */
void radiant_act_port_sec_lock(void)
{
	(void)k_mutex_lock(&api_lock, K_FOREVER);
}

void radiant_act_port_sec_unlock(void)
{
	(void)k_mutex_unlock(&api_lock);
}
#endif

#if defined(CONFIG_RADIANT_SEC_PROVENANCE)
/* See radiant_ant.h. Ported from the phase 0 spike's
 * radiant_ant_prov_spike_locked() (branch wip/prov-spike). */
radiant_ant_err_t radiant_ant_provenance_locked(void (*fn)(void *arg), void *arg)
{
	if (fn == NULL || k_is_in_isr()) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE;
	}
	k_mutex_lock(&api_lock, K_FOREVER);
	fn(arg);
	k_mutex_unlock(&api_lock);
	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}

bool radiant_ant_provenance_radio_quiet(void)
{
	bool quiet = true;

	k_mutex_lock(&api_lock, K_FOREVER);
	for (uint8_t ch = 0u; ch < API_CHANNELS; ch++) {
		uint8_t st = 0u;

		/* Channel status bits 1..0: 0 unassigned, 1 assigned (closed),
		 * 2 searching, 3 tracking. */
		if (radiant_channel_status_get(ch, &st) == RADIANT_CH_OK &&
		    (st & 0x03u) >= 2u) {
			quiet = false;
			break;
		}
	}
	k_mutex_unlock(&api_lock);
	return quiet;
}
#endif

/* The event thread's doorbell: given once per queued message (possibly from
 * the radio ISR), per scheduler completion, per frame deferred to the
 * security pump, and by a host call that needs an earlier wake. Its timeout
 * is api_wait_locked()'s. */
static K_SEM_DEFINE(api_event_sem, 0, 1);

#if !defined(CONFIG_RADIANT_PORT_BAREMETAL)
/* Created in radiant_ant_init(), not K_THREAD_DEFINE: the drain calls
 * radiant_ant_on_message(), which must not run before radiant_ant_init() returns. */
K_THREAD_STACK_DEFINE(api_event_stack, API_EVENT_STACK_SIZE);
static struct k_thread api_event_thread_data;
#else
/* A bare-metal build has no event thread: the main loop calls
 * radiant_ant_poll(), which runs the same pass (radiant/port/README.md).
 * When that pass is next due, on the radio clock; 0 = at once. */
static radiant_time_t api_poll_due;
#endif

#if defined(CONFIG_ZTEST)
/* The fake radio clock stands still while a test sleeps, so a wait computed
 * from a radio deadline never runs out there; a test that sleeps to let
 * housekeeping run rings the doorbell instead. */
void radiant_ant_test_kick(void)
{
	k_sem_give(&api_event_sem);
}
#endif

#if !defined(CONFIG_RADIANT_PORT_BAREMETAL)
static void api_event_thread(void *a, void *b, void *c);
#endif
static void api_pump_locked(void);
static void api_pump_kick_locked(void);
static void api_ack_pending_lost_track(uint8_t ch);
static bool api_search_release_carrier(uint8_t ch, bool *released);

/* Port hooks that radiant_event.c declares but leaves undefined, so a
 * build that omits one fails to link. */

unsigned int radiant_event_crit_enter(void)
{
	/* irq_lock(), not a mutex: the producer may be a radio ISR and must not block. */
	return irq_lock();
}

void radiant_event_crit_exit(unsigned int key)
{
	irq_unlock(key);
}

#if defined(CONFIG_RADIANT_SWI)
/* Runs at ordinary interrupt priority from the trampoline, which is what
 * makes it safe to call from the wakeup. */
static void event_wakeup_swi(uint32_t bits)
{
	ARG_UNUSED(bits);
	k_sem_give(&api_event_sem);
}
#endif

void radiant_event_wakeup(void)
{
	/* O(1), ISR-safe, never calls back into radiant_event. The limit-1
	 * semaphore collapses a burst of arrivals into one wake; the drain empties
	 * the queue anyway. */
#if defined(CONFIG_RADIANT_SWI)
	/*
	 * Under the MPSL gate this runs from MPSL's zero-latency signal callback, above
	 * every irq_lock(). Giving the semaphore there wakes a thread whose timeout is
	 * pending, and the kernel's timeout list is then touched from a context that
	 * cannot hold its lock (bus faults, reboot loops). Pending the SWI defers the
	 * give. See docs/evidence/p4-coexistence-bugs.md.
	 */
	radiant_swi_pend(RADIANT_SWI_EVENT_WAKEUP);
#else
	/* Ordinary radio interrupt here, so a direct semaphore give is legal and cheaper. */
	k_sem_give(&api_event_sem);
#endif
}

/*
 * Port hook: radiant_event.c calls radiant_on_message(), which forwards field for
 * field to radiant_ant_on_message(). The bridge stays the single definition of
 * radiant_ant_on_message() for every backend; the two message structs are layout-identical.
 */
void radiant_on_message(const struct radiant_msg *msg)
{
	struct radiant_ant_msg m = {
		.id = msg->id,
		.len = msg->len,
		.data = msg->data,
		.blocks_released = msg->blocks_released,
	};

	radiant_ant_on_message(&m);
}

/* Adapter between radiant_channel.c and radiant_event.c, which name the
 * same operation differently. event_code is an RADIANT_WIRE_EVENT_* byte in both.
 * May run in a radio callback, so it must not block. */
void radiant_channel_event_out(uint8_t channel, uint8_t event_code)
{
#if defined(CONFIG_RADIANT_SEC_PAIRING_X25519)
	/* A peer lost mid-pairing raises only RX_FAIL_GO_TO_SEARCH, so the
	 * half-finished exchange is freed here. Otherwise the device-wide key
	 * exchange would deadlock every channel (docs/radiant-security.md 8.1). */
	if (event_code == (uint8_t)RADIANT_WIRE_EVENT_RX_FAIL_GO_TO_SEARCH) {
		radiant_sec_pair_on_search(channel);
	}
#endif
	/* Every way off the air ends here: a host's close, a search timeout, a
	 * reset. No window is left to learn from. radiant_profile_handoff_apply()
	 * opens and acquires below this adapter, so what the last sensor held
	 * still must be gone already when a channel closes. */
	if (event_code == (uint8_t)RADIANT_WIRE_EVENT_CHANNEL_CLOSED) {
		api_repair_forget(channel);
	}
	(void)radiant_event_post_channel_event(channel, event_code);
	/* After the event, as the Garmin USB-m orders them (GO_TO_SEARCH, then
	 * TX_FAILED about 1 ms later, 43 of 43 in the 2026-11-15 22:06 capture).
	 * A searching channel can't open the command's slot, so holding it to
	 * its deadline only refuses the host's next command (TODO item 3). */
	if (event_code == (uint8_t)RADIANT_WIRE_EVENT_RX_FAIL_GO_TO_SEARCH) {
		api_ack_pending_lost_track(channel);
	}
}

/* ---------------------------------------------------------------------------
 * Small helpers
 * ---------------------------------------------------------------------------
 */

static bool api_ch_valid(uint8_t channel)
{
	return channel < API_CHANNELS;
}

static uint32_t api_next_op(void)
{
	/* Never zero: radiant_channel_op_owner() treats 0 as "no operation". */
	api_op_next++;
	if (api_op_next == 0u) {
		api_op_next = 1u;
	}
	return api_op_next;
}

static void api_bind_accepted(uint8_t ch, enum api_slot_kind kind)
{
	api_ch[ch].op = api_next_op();
	api_ch[ch].slot_kind = (uint8_t)kind;
	api_ch[ch].slot_heard = false;
	radiant_channel_bind_op(ch, api_ch[ch].op);
}

/*
 * A host-originated transfer has taken this channel's slot, so the binding (usually
 * a queued MASTER_TX) no longer describes the slot. Clear only the kind: `op`
 * stays, so a close during the transfer still completes on the engine's terminal.
 * Otherwise the transfer's done() is taken for a missed MASTER_TX and the clock
 * advances an extra period. Called only from a submit that posts into the slot
 * (a transfer's start, or a burst block the engine was waiting for), under
 * radiant_event_crit_enter(), after the engine's post.
 *
 * On the sweep's carrier the post has also replaced the scan chunk, and the
 * scheduler tells the reposting channel nothing (drop_slot()), so the sweep's
 * hold on this slot ends here. Kept, api_search_slot named a slot carrying
 * no chunk: api_post_search_window() refused every later sweep, and no
 * channel that dropped to search ever reacquired (bench 2026-12-21, a fan
 * sink's bursts on a channel searching for its rebooting fan). Credit
 * nothing, as a close does: the same set is retried on the next carrier.
 */
static void api_search_drop_hold(uint8_t ch);

static void api_xfer_superseded(uint8_t ch)
{
	/* Packet 0 waits for the master's frame: its window runs on. */
	if (radiant_transfer_state(&api_xfer[ch]) == RADIANT_TRANSFER_STATE_WAIT_SLOT) {
		return;
	}
	api_ch[ch].slot_kind = (uint8_t)API_SLOT_NONE;
	api_search_drop_hold(ch);
}

static void api_bind_rejected(uint8_t ch)
{
	api_ch[ch].op = 0u;
	api_ch[ch].slot_kind = (uint8_t)API_SLOT_NONE;
	radiant_channel_bind_op(ch, 0u);
}

static const uint8_t *api_net_addr_for(uint8_t ch)
{
	uint8_t net = radiant_channel_network_get(ch);

	if (net >= API_NETWORKS) {
		net = 0u;
	}
	return api_net_addr[net];
}

static uint8_t api_rf_of(uint8_t ch)
{
	uint8_t rf = RADIANT_RF_INDEX_ANT_PLUS;

	(void)radiant_channel_rf_freq_get(ch, &rf);
	return rf;
}

/* Levels 0..5 are -20, -12, -4, 0, +4, +8 dBm. The HAL rounds dBm to the
 * nearest setting; the custom bit is a raw part-specific escape hatch, set
 * only when a host asks for it by name. */
static struct radiant_tx_power api_power_of(uint8_t ch)
{
	static const int8_t dbm[6] = { -20, -12, -4, 0, 4, 8 };
	struct radiant_tx_power p;
	uint8_t level = 3u;
	uint8_t custom = 0u;

	memset(&p, 0, sizeof(p));
	(void)radiant_channel_tx_power_get(ch, &level, &custom);

	if ((level & (uint8_t)RADIANT_WIRE_RADIO_TX_POWER_LVL_CUSTOM) != 0u) {
		p.use_raw = true;
		p.raw = custom;
		return p;
	}
	p.dbm = (level < 6u) ? dbm[level] : 0;
	return p;
}

/* Maps radiant_transfer return codes to wire responses (mapping per radiant_transfer.h). */
static radiant_ant_err_t api_xfer_err(int rc)
{
	switch (rc) {
	case RADIANT_TRANSFER_OK:
		return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
	case RADIANT_TRANSFER_EBUSY:
		return (radiant_ant_err_t)RADIANT_WIRE_TRANSFER_IN_PROGRESS;
	case RADIANT_TRANSFER_ESTATE:
		return (radiant_ant_err_t)RADIANT_WIRE_CHANNEL_IN_WRONG_STATE;
	case RADIANT_TRANSFER_ESEQ:
		return (radiant_ant_err_t)RADIANT_WIRE_TRANSFER_SEQUENCE_NUMBER_ERROR;
	case RADIANT_TRANSFER_ENOTSUP:
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	case RADIANT_TRANSFER_EIO:
		return (radiant_ant_err_t)RADIANT_WIRE_TRANSFER_IN_ERROR;
	case RADIANT_TRANSFER_EINVAL:
	default:
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE;
	}
}

static enum radiant_radio_status api_done_to_status(enum radiant_sched_done why)
{
	switch (why) {
	case RADIANT_SCHED_DONE_OK:
		return RADIANT_RADIO_STATUS_TIMEOUT; /* the window closed */
	case RADIANT_SCHED_DONE_ABORTED:
		return RADIANT_RADIO_STATUS_ABORTED;
	case RADIANT_SCHED_DONE_DENIED:
		/*
		 * FAILED: a denied ack reply missed the peer's receive window. The engine
		 * still opens the next window inside an inbound burst; a denied continuation
		 * ends it (RX_FAILED). The originator's burst retry runs only on TIMEOUT,
		 * never on a denial. The denial is counted in api_stats.sched_denied from
		 * `why` at the top of api_sched_done(), so this lossy mapping loses nothing.
		 */
		return RADIANT_RADIO_STATUS_FAILED;
	case RADIANT_SCHED_DONE_MISSED:
	case RADIANT_SCHED_DONE_FAILED:
	default:
		return RADIANT_RADIO_STATUS_FAILED;
	}
}

/*
 * Device ID inclusion/exclusion list, enforced through cbs.permit (api_search_permit()):
 * at steer time, and at offer time before the frame's ACQUIRE claim, so a refused
 * device neither costs a wildcard channel nor drops this channel from the search.
 * A stored but unused list would be worse than a refused one, so it is enforced.
 *
 * Runs in the radio interrupt and in thread context: read-only and bounded. The
 * list may be rewritten while open, so on an MPSL build a zero-latency interrupt
 * can preempt a writer. Each field is read once, and writers order their stores so
 * any prefix is the old list, switched off, or the new one.
 */
static bool api_id_list_permits(uint8_t ch, const struct radiant_channel_id *id)
{
	const struct api_chan *c = &api_ch[ch];
	uint8_t n = *(const volatile uint8_t *)&c->id_list_size;
	uint8_t i;
	bool    hit = false;

	if (n == 0u) {
		return true;
	}
	if (n > API_ID_LIST_MAX) {
		n = API_ID_LIST_MAX;
	}

	for (i = 0u; i < n; i++) {
		uint32_t w = *(const volatile uint32_t *)&c->id_list[i];
		const uint8_t *e = (const uint8_t *)&w;
		uint16_t dn = (uint16_t)((uint16_t)e[0] | ((uint16_t)e[1] << 8));

		/* Zero is the wildcard in each field, as with a channel ID. */
		if (dn != 0u && dn != id->device_number) {
			continue;
		}
		if (e[2] != 0u &&
		    (uint8_t)(e[2] & RADIANT_DEVICE_TYPE_MASK) !=
			    (uint8_t)(id->device_type & RADIANT_DEVICE_TYPE_MASK)) {
			continue;
		}
		if (e[3] != 0u && e[3] != id->trans_type) {
			continue;
		}
		hit = true;
		break;
	}

	return *(const volatile bool *)&c->id_list_exclude ? !hit : hit;
}

/* ---------------------------------------------------------------------------
 * Handing a received frame to the host
 * ---------------------------------------------------------------------------
 */
/*
 * prox_dbm is the proximity threshold to report in the RSSI field's byte 2
 * (radiant_event_rx.prox_dbm): the one in force, except for the acquiring
 * frame, whose threshold the acquisition has just cleared (api_post_rx_prox()).
 */
static bool api_post_rx_prox(uint8_t ch, uint8_t msg_id,
			     const struct radiant_channel_id *id,
			     const struct radiant_rx_event *hal, const uint8_t *payload,
			     uint8_t payload_len, uint8_t burst_seq, bool burst_last,
			     int8_t prox_dbm)
{
	struct radiant_event_rx r;

	memset(&r, 0, sizeof(r));
	r.prox_dbm = prox_dbm;
	r.hal = hal;
	r.msg_id = msg_id;
	r.channel = ch;
	r.burst_seq = burst_seq;
	r.burst_last = burst_last;
	r.id = *id;
	r.payload = payload;
	r.payload_len = payload_len;

	if (radiant_event_post_rx(&r) == RADIANT_EVENT_OK) {
		api_stats.rx_posted++;
		return true;
	}
	api_stats.rx_dropped++;
	return false;
}

static bool api_post_rx(uint8_t ch, uint8_t msg_id,
			const struct radiant_channel_id *id,
			const struct radiant_rx_event *hal, const uint8_t *payload,
			uint8_t payload_len, uint8_t burst_seq, bool burst_last)
{
	int8_t prox_dbm = 0;

	(void)radiant_channel_prox_min_rssi(ch, &prox_dbm);
	return api_post_rx_prox(ch, msg_id, id, hal, payload, payload_len,
				burst_seq, burst_last, prox_dbm);
}

#if defined(CONFIG_RADIANT_SEC)
/*
 * The sender of each frame the search handed to the RX hook and the hook held.
 * radiant_sec carries a held page with its t_sync only, and a background scan's
 * channel ID wildcards the device and transmission types, so without this a
 * released scan frame went up under the channel's wildcard ID with no RSSI,
 * when the per-frame sender and RSSI are what a scan is for. Written in the
 * radio interrupt (api_search_acquired()), read in radiant_sec_deliver(),
 * matched on the full 64-bit t_sync: one radio hears one frame per instant,
 * the folded clock does not repeat while it runs, and a frame offered to two
 * channels has the same sender on both. Tracked deliveries look here too, and
 * a match can only be the same frame on air (a 32-bit key matched another
 * sender's frame 2^32 us later: review 2026-12-04). The whole channel ID is
 * kept: a key survives a close, and the closed channel may take a wildcard
 * ID before it reopens, so the channel's own number says nothing. An empty
 * entry holds RADIANT_TIME_NEVER, which no capture equals. api_reset_state()
 * empties the table, since a clock restarted by radiant_radio_init() can
 * repeat a t_sync. The interrupt writes inside a sequence count the reader
 * checks around its copy; a reader that sees a write twice gives up the
 * sender, never takes a torn one. Eight
 * entries: under the deliver policy a frame is released at the next pump, and
 * under DROP_UNVER a scan rarely completes a window at all
 * (docs/radiant-security.md 3.2). A frame that has fallen out goes up under
 * the channel's ID, as before.
 * t_sync_exact stays true for every released frame, tracked or searched, as it
 * was: the backends capture t_sync at the ADDRESS event.
 */
#define API_SEC_SEEN_N 8u

static struct api_sec_seen {
	radiant_time_t            t; /* RADIANT_TIME_NEVER: empty */
	struct radiant_channel_id id;
	uint8_t                   rssi[2]; /* has_rssi, rssi_dbm */
} api_sec_seen[API_SEC_SEEN_N];
static uint8_t api_sec_seen_next;
/* Odd while the radio interrupt rewrites an entry. */
static volatile uint32_t api_sec_seen_seq;

static void api_sec_seen_clear(void)
{
	api_sec_seen_seq++;
	compiler_barrier();
	for (uint8_t i = 0u; i < API_SEC_SEEN_N; i++) {
		api_sec_seen[i].t = RADIANT_TIME_NEVER;
	}
	api_sec_seen_next = 0u;
	compiler_barrier();
	api_sec_seen_seq++;
}

/* The RSSI pair is copied as one, so it must sit together at both ends. */
BUILD_ASSERT(offsetof(struct radiant_search_result, rssi_dbm) ==
	     offsetof(struct radiant_search_result, has_rssi) + 1u);
BUILD_ASSERT(offsetof(struct radiant_rx_event, rssi_dbm) ==
	     offsetof(struct radiant_rx_event, has_rssi) + 1u);
BUILD_ASSERT((API_SEC_SEEN_N & (API_SEC_SEEN_N - 1u)) == 0u);

/*
 * Where radiant_sec_pump() delivers plaintext. A direct call that overrides a weak
 * definition: a registered ops struct would be a .data relocation the linker
 * cannot discard, and the unit-test app has no radiant_api.c. Event-thread context.
 *
 * The verdict does not reach the wire, so the data path is the same whatever the
 * channel asked for. It is reported per channel via 0xF4 and per window via 0xF8.
 */
void radiant_sec_deliver(uint8_t ch, const uint8_t *pay, uint8_t len,
			 enum radiant_sec_verdict verdict, uint64_t t_sync)
{
	struct radiant_channel_id id;
	struct radiant_rx_event   hal;

	ARG_UNUSED(verdict);

	if (!api_ch_valid(ch) || pay == NULL) {
		return;
	}
	if (radiant_channel_id_get(ch, &id) != RADIANT_CH_OK) {
		return;
	}
	/* Data after CHANNEL_CLOSED is a protocol violation, so it is dropped. */
	if (!radiant_channel_is_open(ch)) {
		return;
	}

	memset(&hal, 0, sizeof(hal));
	hal.status = RADIANT_RADIO_STATUS_OK;
	hal.t_sync = (radiant_time_t)t_sync;
	/* Carried from the radio's ADDRESS-event capture, not re-read when the pump runs. */
	hal.t_sync_exact = true;

	/* A frame the search held: its own sender and RSSI. Read without a
	 * crit section while the radio interrupt may rewrite an entry: a copy
	 * taken while the sequence count stood still and even is whole. One
	 * retry; after that the channel's own ID and no RSSI. */
	for (uint8_t tries = 0u; tries < 2u; tries++) {
		const uint32_t            seq = api_sec_seen_seq;
		struct radiant_channel_id sid;
		uint8_t                   rssi[2];
		bool                      hit = false;

		compiler_barrier();
		for (uint8_t i = 0u; i < API_SEC_SEEN_N; i++) {
			const struct api_sec_seen *s = &api_sec_seen[i];

			if (s->t == (radiant_time_t)t_sync) {
				sid = s->id;
				memcpy(rssi, s->rssi, 2u);
				hit = true;
				break;
			}
		}
		compiler_barrier();
		if ((seq & 1u) == 0u && api_sec_seen_seq == seq) {
			if (hit) {
				id = sid;
				memcpy(&hal.has_rssi, rssi, 2u);
			}
			break;
		}
	}

	api_post_rx(ch, (uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID, &id, &hal, pay,
		    len, 0u, false);
}

/*
 * One window's verdict, MESG_RADIANT_SEC_VERDICT (0xF8):
 * [ch, verdict, window_start u16 LE, W, seq u16 LE]. Sent only when the channel set
 * RADIANT_SEC_SW_VERDICT_EVENT in 0xF1, and only from an X_AUTH window close.
 * Event-thread context under api_lock. It posts to the same ring as the data, so
 * it stays behind the data it judges. A full ring drops it (counted in
 * verdict_events_dropped); the host sees the gap as a hole in seq and treats
 * unverified packets as such.
 */
void radiant_sec_window_verdict(uint8_t ch, uint16_t window_start,
				enum radiant_sec_verdict verdict, uint8_t w,
				uint8_t switches, uint16_t seq)
{
	uint8_t body[7];

	if ((switches & RADIANT_SEC_SW_VERDICT_EVENT) == 0u) {
		return;
	}
	/* As for data: nothing after CHANNEL_CLOSED. */
	if (!api_ch_valid(ch) || !radiant_channel_is_open(ch)) {
		return;
	}

	body[0] = ch;
	body[1] = (uint8_t)verdict;
	body[2] = (uint8_t)window_start;
	body[3] = (uint8_t)(window_start >> 8);
	body[4] = w;
	body[5] = (uint8_t)seq;
	body[6] = (uint8_t)(seq >> 8);
	if (radiant_event_post_raw((uint8_t)RADIANT_WIRE_MESG_RADIANT_SEC_VERDICT_ID,
				   body, (uint8_t)sizeof(body)) !=
	    RADIANT_EVENT_OK) {
		radiant_sec_stat_verdict_dropped(ch);
	}
}
#endif /* CONFIG_RADIANT_SEC */

#if defined(CONFIG_RADIANT_SCHED_DIAG)
/*
 * CONFIG_RADIANT_SCHED_DIAG (radiant_sched_diag.h): which terminal is being
 * fed to the transfer engine right now, so a FAIL_RADIO it ends in can say
 * whether the packet's transmit or its acknowledgement window was lost.
 * feed_ch is RADIANT_SCHED_CH_NONE outside api_feed_xfer_terminal(); a
 * FAIL_RADIO outside it is a request the engine could not post.
 */
static struct {
	uint8_t feed_ch;
	uint8_t feed_sub;
	bool    watchdog;
} api_sd = { .feed_ch = RADIANT_SCHED_CH_NONE };

static void api_sd_xfer_fail(uint8_t ch, const struct radiant_transfer_result *r)
{
	bool fed = (api_sd.feed_ch == ch);
	uint8_t sub = fed ? api_sd.feed_sub : (uint8_t)RADIANT_SCHED_DIAG_SUB_ARM;
	uint32_t acked = (r->packets > 255u) ? 255u : r->packets;
	uint32_t on_air = acked +
			  ((sub == (uint8_t)RADIANT_SCHED_DIAG_SUB_ACKWIN) ? 1u : 0u);

	radiant_sched_diag_xfer_fail(
		ch, (enum radiant_sched_diag_sub)sub, (uint8_t)acked,
		(uint8_t)((on_air > 255u) ? 255u : on_air),
		fed && sub != (uint8_t)RADIANT_SCHED_DIAG_SUB_WATCHDOG,
		(uint32_t)(radiant_radio_now() / 1000u));
}
#endif

/*
 * Transfer-engine callbacks. They may run in radio interrupt context (the engine
 * re-arms from its own completions), so each one only posts to the ISR-safe event ring.
 */

static void api_xfer_done(void *ctx, const struct radiant_transfer_result *r)
{
	uint8_t ch = (uint8_t)(uintptr_t)ctx;

	if (!api_ch_valid(ch) || r == NULL) {
		return;
	}
	if (r->ev == RADIANT_TRANSFER_EV_TX_FAILED) {
		switch (r->fail) {
		case RADIANT_TRANSFER_FAIL_NO_ACK: api_stats.xfer_no_ack++; break;
		case RADIANT_TRANSFER_FAIL_BAD_ACK: api_stats.xfer_bad_ack++; break;
		case RADIANT_TRANSFER_FAIL_RADIO:
			api_stats.xfer_radio_failed++;
#if defined(CONFIG_RADIANT_SCHED_DIAG)
			api_sd_xfer_fail(ch, r);
#endif
			break;
		default: break;
		}
		LOG_DBG("ch=%u transfer failed reason=%u", ch, (unsigned)r->fail);
	}
	/* Completion of a transfer owes the channel its next tracking window. */
	if (r->ev != RADIANT_TRANSFER_EV_NEXT_BLOCK) {
		api_ch[ch].track_repost = true;
	}

	/*
	 * Buffer contract: the bridge holds its 24-byte blocks (two: one in flight,
	 * one staged) behind a counting semaphore, released only by these events.
	 * A missed NEXT_DATA_BLOCK stalls a burst 1000 ms per packet. The engine
	 * carries each block in exactly one done(): NEXT_BLOCK returns one, a
	 * terminal returns up to two (r->block, unless NEXT_BLOCK already did,
	 * and r->staged_block), and the terminal says how many. The count is what
	 * the bridge frees, not every block the channel holds: the engine is idle
	 * from the moment finish() runs, so the bridge can hand it the next
	 * burst's block before this event is drained, and that block is not ours
	 * to return.
	 *
	 * A post the full ring refuses does not lose its blocks: radiant_event.c
	 * keeps the count and returns them at its next drain.
	 */
	switch (r->ev) {
	case RADIANT_TRANSFER_EV_NEXT_BLOCK:
		(void)radiant_event_post_transfer_next_block(ch);
		break;
	case RADIANT_TRANSFER_EV_TX_COMPLETED:
	case RADIANT_TRANSFER_EV_TX_FAILED:
	default:
		(void)radiant_event_post_transfer_end(
			ch, r->ev == RADIANT_TRANSFER_EV_TX_COMPLETED,
			(uint8_t)((r->block != NULL ? 1u : 0u) +
				  (r->staged_block != NULL ? 1u : 0u)));
		break;
	}
}

static void api_xfer_rx_data(void *ctx, const uint8_t *payload, uint8_t len,
			     bool last)
{
	uint8_t ch = (uint8_t)(uintptr_t)ctx;
	struct radiant_channel_id id;
	struct radiant_rx_event   hal;
	uint8_t               msg_id;
	uint8_t               seq;

	if (!api_ch_valid(ch) || payload == NULL) {
		return;
	}

	api_stats.rx_data_up++;

	if (radiant_channel_id_get(ch, &id) != RADIANT_CH_OK) {
		return;
	}

	/* 0 on a transfer's first packet, then 1,2,3,1,2,3..., as handle_burst() decodes. */
	seq = api_ch[ch].in_pkts;

	/* One packet ending LAST is acknowledged data; longer runs are bursts.
	 * The air cannot tell them apart, so it is decided here. */
	if (last && api_ch[ch].in_pkts == 0u) {
		msg_id = (uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID;
	} else {
		msg_id = (uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID;
	}

	/* Wraps 3 -> 1, never to 0: 0 means a new transfer, so a wrapped
	 * counter would mislabel a LAST. */
	api_ch[ch].in_pkts = last ? 0u : (uint8_t)((seq == 3u) ? 1u : (seq + 1u));
	/* Feeds the abandoned-burst watchdog (api_watchdogs_locked()). */
	api_ch[ch].in_last = radiant_radio_now();
	api_ch[ch].in_last_valid = true;

	/* rx_data carries no clock reading, so t_sync_exact is false and the
	 * 0xE0 timestamp is suppressed rather than faking a radio time. */
	memset(&hal, 0, sizeof(hal));
	hal.status = RADIANT_RADIO_STATUS_OK;
	hal.t_sync = radiant_radio_now();
	hal.t_sync_exact = false;

	api_post_rx(ch, msg_id, &id, &hal, payload, len, seq, last);
}

/*
 * Shared channels (MP Rev 5.1 sec 5.6, sec 8.2). The shared address replaces
 * payload byte 0 when transmission type bits 1:0 are 10 (one byte), and bytes
 * 0-1 otherwise: 11 is two bytes, and sec 8.2.1 says older modules use two
 * whatever the type says. A shared slave releases a master's frame only when
 * the address is its own or 0, and answers in the reverse window only when it
 * is its own (sec 5.6 p.26: "ANT will only release the data to the slave's
 * host if the shared address field matches ... or ... holds a value 0"). A
 * frame for another slave still syncs the channel. Its own address is
 * whatever the host's writes carry (sec 8.2 p.47); before the first write it
 * has none, and only address 0 gets through. A shared master (0x30) needs
 * nothing: its host writes the address into each payload, and it hears every
 * slave's reply.
 */
enum api_shared_dest {
	API_SHARED_NA,    /* not a shared slave: nothing filtered */
	API_SHARED_MINE,  /* this slave's own, non-zero address */
	API_SHARED_ALL,   /* address 0: every slave, nobody replies */
	API_SHARED_OTHER  /* another slave's, or this one has none yet */
};

static bool api_is_shared_slave(uint8_t ch)
{
	return radiant_channel_type_get(ch) ==
	       (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SHARED_SLAVE;
}

static uint8_t api_shared_width(uint8_t trans_type)
{
	return ((trans_type & 0x03u) == 0x02u) ? 1u : 2u;
}

static enum api_shared_dest api_shared_to(uint8_t ch, const uint8_t *payload,
					  uint8_t len, uint8_t trans_type)
{
	const struct api_chan *c = &api_ch[ch];
	uint8_t w = api_shared_width(trans_type);
	bool    zero = true;

	if (!api_is_shared_slave(ch)) {
		return API_SHARED_NA;
	}
	if (payload == NULL || len < w) {
		return API_SHARED_OTHER;
	}
	for (uint8_t i = 0u; i < w; i++) {
		if (payload[i] != 0u) {
			zero = false;
		}
	}
	if (zero) {
		return API_SHARED_ALL;
	}
	if (c->shared_addr_set && memcmp(payload, c->shared_addr, w) == 0) {
		return API_SHARED_MINE;
	}
	return API_SHARED_OTHER;
}

/* Whether a master frame of this destination opens this slave's reverse
 * window: on a shared slave only its own address does (sec 5.6). */
static bool api_shared_may_reply(enum api_shared_dest to)
{
	return to == API_SHARED_NA || to == API_SHARED_MINE;
}

/* A host write on a shared slave sets its address. Caller holds the event
 * critical section, which the radio IRQ's api_shared_to() reads under. */
static void api_shared_learn(uint8_t ch, const uint8_t *data)
{
	if (api_is_shared_slave(ch)) {
		memcpy(api_ch[ch].shared_addr, data, sizeof(api_ch[ch].shared_addr));
		api_ch[ch].shared_addr_set = true;
	}
}

/*
 * An acknowledged or burst packet heard on a shared slave. True: hand it to
 * the transfer engine as on any channel. The first packet of a master's
 * transfer is its slot opener (0xAA/0x8A) and carries the address; the rest of
 * a burst does not (sec 5.6 p.27), so a continuation reaching an idle engine
 * belongs to a burst this slave did not accept and is dropped. Acknowledged
 * data for all slaves (address 0) is delivered here without an
 * acknowledgement; a burst for all slaves is dropped, since no slave
 * acknowledges its packet 0 and the master fails it there.
 */
static bool api_shared_exchange(uint8_t ch, const struct radiant_frame *f,
				uint8_t trans_type)
{
	enum api_shared_dest to;

	if (!api_is_shared_slave(ch)) {
		return true;
	}
	if (!radiant_ctrl_is_slot_opener(f->ctrl_byte)) {
		/* No address. A busy engine decides for itself (WAIT_NEXT is a
		 * burst this slave accepted); an idle one has none to continue. */
		if (!radiant_transfer_is_idle(&api_xfer[ch])) {
			return true;
		}
		api_stats.shared_rx_other++;
		return false;
	}
	/* An opener carries the address in every engine state: one for
	 * another slave inside an accepted burst's window is still not ours. */
	to = api_shared_to(ch, f->payload, f->payload_len, trans_type);
	if (to == API_SHARED_MINE) {
		return true;
	}
	if (to == API_SHARED_ALL && radiant_ctrl_is_last(f->ctrl_byte) &&
	    radiant_transfer_is_idle(&api_xfer[ch])) {
		api_stats.shared_ack_to_all++;
		api_xfer_rx_data((void *)(uintptr_t)ch, f->payload, f->payload_len,
				 true);
		return false;
	}
	api_stats.shared_rx_other++;
	return false;
}

#if defined(CONFIG_RADIANT_ANT_ANSWER_FILTER)
/* The app's filter (radiant_ant_answer_filter_set()). Kept out of api_ch[],
 * which unassign clears. */
static struct {
	radiant_ant_answer_filter_fn fn;
	void                        *ctx;
} api_answer_filter[API_CHANNELS];

radiant_ant_err_t radiant_ant_answer_filter_set(uint8_t channel,
						radiant_ant_answer_filter_fn fn,
						void *ctx)
{
	unsigned int key;

	if (!api_ch_valid(channel)) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE;
	}
	key = radiant_event_crit_enter();
	api_answer_filter[channel].fn = fn;
	api_answer_filter[channel].ctx = ctx;
	radiant_event_crit_exit(key);
	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}

/* The app leaves the message this opener begins to another slave. */
static bool api_answer_refused(uint8_t ch, const struct radiant_frame *f)
{
	return api_answer_filter[ch].fn != NULL && !radiant_channel_is_master(ch) &&
	       !api_answer_filter[ch].fn(api_answer_filter[ch].ctx, ch, f->payload);
}

/*
 * An acknowledged or burst packet outside a burst this slave accepted (that
 * one's packets go from WAIT_NEXT to the engine). True: hand it to the engine.
 * Only an opener says whom it is for; anything else, a continuation or a
 * slave's own transfer to the master, was not accepted.
 */
static bool api_answer_wanted(uint8_t ch, const struct radiant_frame *f)
{
	if (api_answer_filter[ch].fn == NULL || radiant_channel_is_master(ch) ||
	    (radiant_ctrl_is_slot_opener(f->ctrl_byte) && !api_answer_refused(ch, f))) {
		return true;
	}
	api_stats.answer_filtered++;
	return false;
}
#else
#define api_answer_refused(ch, f) false
#define api_answer_wanted(ch, f)  true
#endif

/* What an inbound burst's continuation window heard, before the engine sees it. */
enum api_wait_next_rx {
	API_WAIT_NEXT_RX_ENGINE,       /* the engine's: continuation or retry */
	API_WAIT_NEXT_RX_OTHER_TTYPE,  /* another sensor's: ignored */
	API_WAIT_NEXT_RX_OTHER_OPENER, /* the master opened for another slave */
};

/*
 * Classifies a frame heard in an inbound burst's continuation window
 * (transfer state WAIT_NEXT), where it would otherwise go straight to the
 * transfer engine.
 *
 * Transmission type first, as api_tracked_frame() does: the address match
 * cannot prove byte 0, so a frame carrying another type is another sensor's.
 * It must neither end the burst nor reach the engine, or the legitimate
 * sender's next continuation is dropped (review 2026-12-12). A wildcard type
 * (0) checks nothing.
 *
 * Then, on a shared slave, a master's slot opener not addressed to it. Only an
 * opener carries the address (sec 5.6 p.27), and the master's retry of packet
 * 0 still carries this slave's, so that one stays the engine's to deduplicate.
 */
static enum api_wait_next_rx api_wait_next_classify(uint8_t ch,
						    const struct radiant_rx_event *evt)
{
	struct radiant_channel_id id;
	struct radiant_frame_wire w;
	struct radiant_frame      f;
	int                       n;

	if (evt->status != RADIANT_RADIO_STATUS_OK ||
	    evt->body == NULL || evt->body_len == 0u ||
	    (size_t)evt->body_len > sizeof(w.body) ||
	    radiant_channel_id_get(ch, &id) != RADIANT_CH_OK) {
		return API_WAIT_NEXT_RX_ENGINE;
	}
	memset(&w, 0, sizeof(w));
	n = radiant_frame_addr(RADIANT_FRAME_CFG_TRACKING, api_net_addr_for(ch), &id,
			       w.addr, sizeof(w.addr));
	if (n < 0) {
		return API_WAIT_NEXT_RX_ENGINE;
	}
	w.addr_len = (uint8_t)n;
	memcpy(w.body, evt->body, evt->body_len);
	w.body_len = evt->body_len;
	if (radiant_frame_decode(RADIANT_FRAME_CFG_TRACKING, &w,
				 RADIANT_FRAME_TRUSTED_CRC, &f) != RADIANT_FRAME_OK) {
		return API_WAIT_NEXT_RX_ENGINE;
	}
	if (id.trans_type != 0u &&
	    f.payload_len > 0u && w.body[0] != id.trans_type) {
		return API_WAIT_NEXT_RX_OTHER_TTYPE;
	}
	if (api_is_shared_slave(ch) &&
	    radiant_ctrl_is_master_opener(f.ctrl_byte) &&
	    radiant_frame_msg_type(f.ctrl_byte) != RADIANT_MSG_BROADCAST &&
	    api_shared_to(ch, f.payload, f.payload_len, w.body[0]) !=
		    API_SHARED_MINE) {
		return API_WAIT_NEXT_RX_OTHER_OPENER;
	}
#if defined(CONFIG_RADIANT_ANT_ANSWER_FILTER)
	if (radiant_ctrl_is_master_opener(f.ctrl_byte) &&
	    radiant_frame_msg_type(f.ctrl_byte) != RADIANT_MSG_BROADCAST &&
	    api_answer_refused(ch, &f)) {
		return API_WAIT_NEXT_RX_OTHER_OPENER;
	}
#endif
	return API_WAIT_NEXT_RX_ENGINE;
}

static bool api_xfer_broadcast(void *ctx, uint8_t out[RADIANT_TRANSFER_PKT_BYTES])
{
	uint8_t ch = (uint8_t)(uintptr_t)ctx;

	if (!api_ch_valid(ch)) {
		return false;
	}

	/*
	 * An unwritten broadcast buffer is valid: it reads as eight zero bytes. Refusing
	 * it meant a slave could never acknowledge anything, since no host writes
	 * broadcast data to a listen-only channel. The engine then returned ESTATE and
	 * dropped every acknowledged packet silently. The acknowledgement still carries
	 * the channel's own buffer, whatever it holds (api_post_master_tx() sends zeros
	 * for the same reason).
	 */
	if (!api_ch[ch].bcast_valid) {
		api_stats.acks_from_unwritten_buffer++;
	}

#if defined(CONFIG_RADIANT_SEC)
	/* Secured channel: ack with the ciphertext already built for this
	 * counter. Same nonce and plaintext, so no nonce reuse, and never the
	 * host's plaintext. A keyed master with nothing built - its last slot
	 * withheld (pending with no epoch, past the ceiling, spent) - does not
	 * acknowledge: the plaintext buffer would be the fail-open path. A
	 * slave never builds sec_pay; its ack carries its own buffer, armed or
	 * pending alike: a receiver's traffic is not the secured stream
	 * (docs/radiant-security.md section 3.2, "Non-broadcast traffic"). */
	if (radiant_sec_channel_is_secured(ch)) {
		if (api_ch[ch].sec_pay_valid) {
			memcpy(out, api_ch[ch].sec_pay,
			       RADIANT_TRANSFER_PKT_BYTES);
			return true;
		}
		if (radiant_channel_is_master(ch)) {
			return false;
		}
	}
#endif

	memcpy(out, api_ch[ch].bcast, RADIANT_TRANSFER_PKT_BYTES);
	return true;
}

#if defined(CONFIG_ZTEST)
/*
 * Test seams, ztest images only (review 2026-11-14, item 3). The seam runs in
 * api_post_master_tx() between taking the host's plaintext and publishing the
 * secured copy the acknowledgement path sends; a test overrides it to stand in
 * for an inbound acknowledged message landing there, and asks the ack payload
 * path what it would send through radiant_ant_test_ack_payload().
 */
__weak void radiant_ant_test_master_tx_seam(uint8_t ch)
{
	ARG_UNUSED(ch);
}

/* The 0xF1/0xF2 take-back has happened and the pump has not run: what an
 * acknowledged request landing during set_key's crypto would be answered
 * with (review 2026-11-20 item C). */
__weak void radiant_ant_test_take_back_seam(uint8_t ch)
{
	ARG_UNUSED(ch);
}

bool radiant_ant_test_ack_payload(uint8_t ch, uint8_t out[RADIANT_TRANSFER_PKT_BYTES])
{
	return api_xfer_broadcast((void *)(uintptr_t)ch, out);
}
#endif

#if defined(CONFIG_RADIANT_ACK_FAULTS)
/*
 * ACK fault instrument forwarding (CONFIG_RADIANT_ACK_FAULTS, test images only).
 * Kept out of api_ch[], which is cleared on unassign, so the hook survives it.
 * Set before the channel opens (see radiant_ant_reply_plan_hook_set()).
 */
BUILD_ASSERT((int)RADIANT_ANT_REPLY_ACK == (int)RADIANT_REPLY_ACK &&
	     (int)RADIANT_ANT_REPLY_MUTE == (int)RADIANT_REPLY_MUTE &&
	     (int)RADIANT_ANT_REPLY_DEAF == (int)RADIANT_REPLY_DEAF,
	     "radiant_ant_reply_action must mirror radiant_reply_action");

static struct {
	radiant_ant_reply_plan_fn fn;
	void              *ctx;
} api_reply_hook[API_CHANNELS];

static void api_xfer_reply_plan(void *ctx, const struct radiant_frame *f,
				radiant_time_t t_sync,
				struct radiant_reply_plan *out)
{
	uint8_t                ch = (uint8_t)(uintptr_t)ctx;
	radiant_ant_reply_plan_fn     fn;
	struct radiant_ant_reply_plan plan = { .action = RADIANT_ANT_REPLY_ACK, .offset_us = 0 };

	if (!api_ch_valid(ch)) {
		return;
	}
	fn = api_reply_hook[ch].fn;
	if (fn == NULL) {
		return;
	}
	fn(api_reply_hook[ch].ctx, ch, f->payload, (uint64_t)t_sync, &plan);
	out->action = (enum radiant_reply_action)plan.action;
	out->offset_us = plan.offset_us;
}

radiant_ant_err_t radiant_ant_reply_plan_hook_set(uint8_t channel, radiant_ant_reply_plan_fn fn,
				    void *ctx)
{
	if (!api_ch_valid(channel)) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE;
	}
	api_reply_hook[channel].fn = NULL;
	api_reply_hook[channel].ctx = ctx;
	api_reply_hook[channel].fn = fn;
	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}

radiant_ant_err_t radiant_ant_reply_stats_get(uint8_t channel, struct radiant_ant_reply_stats *out)
{
	const struct radiant_transfer_stats *s;

	if (!api_ch_valid(channel) || out == NULL) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE;
	}
	s = radiant_transfer_stats(&api_xfer[channel]);
	out->acks_sent = s->acks_sent;
	out->too_early = s->reply_plan_too_early;
	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}
#endif /* CONFIG_RADIANT_ACK_FAULTS */

static bool api_xfer_t_sync_for(uint8_t ch, radiant_time_t after, radiant_time_t *at);
static void api_xfer_inbound_ended(void *ctx);

/* Retry point for a slave's burst packet 0: the master's next reply window,
 * or NEVER when none can be reached (the transfer then ends). */
#if defined(CONFIG_RADIANT_BURST_GIVE_WAY)
static radiant_time_t api_xfer_retry_t_sync(void *ctx, radiant_time_t after)
{
#else
static radiant_time_t api_xfer_retry_t_sync(void *ctx)
{
	const radiant_time_t after = 0u;
#endif
	uint8_t ch = (uint8_t)(uintptr_t)ctx;
	radiant_time_t at;

	if (!api_ch_valid(ch) || !api_xfer_t_sync_for(ch, after, &at)) {
		return RADIANT_TIME_NEVER;
	}
	if (at == RADIANT_TRANSFER_AT_SLOT) {
		/* The window of this slot is spent, and the next one is owed. */
		api_ch[ch].slot_kind = (uint8_t)API_SLOT_NONE;
		api_xfer_inbound_ended(ctx);
	}
	return at;
}

/*
 * Ends an unfinished inbound burst: EVENT_TRANSFER_RX_FAILED (0x04) to the host, and
 * numbering restarts at 0 so a later acknowledged message is labelled as such. Every
 * path that ends a burst comes here: engine end, close, drop to search, and the
 * abandoned-burst watchdog. Radio interrupt or thread context; O(1).
 */
static void api_inbound_failed(uint8_t ch)
{
	api_ch[ch].in_pkts = 0u;
	api_ch[ch].in_last_valid = false;
	api_stats.rx_bursts_failed++;
	(void)radiant_event_post_channel_event(
		ch, (uint8_t)RADIANT_WIRE_EVENT_TRANSFER_RX_FAILED);
}

/* The engine ended an inbound burst before its LAST was acknowledged. */
static void api_xfer_rx_failed(void *ctx)
{
	uint8_t ch = (uint8_t)(uintptr_t)ctx;

	if (!api_ch_valid(ch)) {
		return;
	}
	api_inbound_failed(ch);
}

/*
 * The notice the channel's next own slot needs. A slave's is a receive window: the
 * full arm lead. A master's is a transmit, so caps.min_arm_lead_tx_us where the
 * backend offers it (the MPSL gate's adaptive lead), as the scheduler plans it
 * (tx_lead()). Stepping a 120 Hz master over the full 24 ms placement lead left it
 * silent for four slots after every inbound burst and before every one of its own
 * (ADR 0021 decision 15). Withdrawn (0) means the full lead again.
 */
#if defined(CONFIG_RADIANT_SCHED_TX_SHORT_LEAD)
static uint32_t api_own_slot_lead_us(uint8_t ch, const struct radiant_radio_caps *caps)
{
	const uint32_t tx = caps->min_arm_lead_tx_us;

#if defined(CONFIG_RADIANT_SCHED_RX_SHORT_LEAD)
	/* A slave's window may have a shorter one too (decision 16). */
	if (!radiant_channel_is_master(ch)) {
		return radiant_sched_rx_lead_us();
	}
#endif
	return (tx != 0u && tx < caps->min_arm_lead_us && radiant_channel_is_master(ch))
		       ? tx
		       : caps->min_arm_lead_us;
}
#define API_OWN_SLOT_LEAD_US(ch, caps) api_own_slot_lead_us((ch), (caps))
#else
#define API_OWN_SLOT_LEAD_US(ch, caps) ((caps)->min_arm_lead_us)
#endif

/*
 * The engine is idle after an inbound burst. The channel was owed no tracked work
 * during the burst (the pump skips a busy engine), so its next window is armed now,
 * from this terminal. Its slot clock may be stale, since continuation packets never
 * re-anchor it. Step it past the instants already gone, charging nothing: posting
 * them would count a miss for each and could send the slave to search.
 */
static void api_xfer_inbound_ended(void *ctx)
{
	uint8_t ch = (uint8_t)(uintptr_t)ctx;
	const struct radiant_radio_caps *caps = radiant_radio_caps_get();
	radiant_time_t earliest;

	if (!api_ch_valid(ch)) {
		return;
	}
	earliest = radiant_radio_now() +
		   (radiant_time_t)radiant_channel_guard_us(ch) +
		   (radiant_time_t)((caps != NULL) ? API_OWN_SLOT_LEAD_US(ch, caps) : 0u);
	radiant_channel_catch_up(ch, earliest);
	/* Stepping widens the guard, which can open the window before the
	 * instant just checked. Recheck with the wide guard so the first window
	 * after the burst stays reachable. */
	earliest = radiant_radio_now() +
		   (radiant_time_t)radiant_channel_guard_us(ch) +
		   (radiant_time_t)((caps != NULL) ? API_OWN_SLOT_LEAD_US(ch, caps) : 0u);
	radiant_channel_catch_up(ch, earliest);
	api_ch[ch].track_repost = true;
}

#if defined(CONFIG_RADIANT_SCHED_BOOKING)
/* A slave burst's packet 0 asks for the air its channel's tracked windows
 * ask for (radiant_ant_channel_burst_air_set()), since it takes the
 * window's slot. Defined with API_BURST_STEP_US below. */
static uint16_t api_xfer_burst_air_us(void *ctx);
#endif

static const struct radiant_transfer_ops api_xfer_ops = {
	.done = api_xfer_done,
	.rx_data = api_xfer_rx_data,
	.broadcast_payload = api_xfer_broadcast,
	.retry_t_sync = api_xfer_retry_t_sync,
	.rx_failed = api_xfer_rx_failed,
	.inbound_ended = api_xfer_inbound_ended,
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
	.burst_air_us = api_xfer_burst_air_us,
#endif
#if defined(CONFIG_RADIANT_ACK_FAULTS)
	.reply_plan = api_xfer_reply_plan,
#endif
};

/* Configures one channel's engine at open, not assign: it reads the ID,
 * network address, RF index and power at init, and the host may still be
 * setting them. */
static int api_xfer_setup(uint8_t ch)
{
	struct radiant_transfer_cfg cfg;
	struct radiant_channel_id   id;

	memset(&cfg, 0, sizeof(cfg));
	if (radiant_channel_id_get(ch, &id) != RADIANT_CH_OK) {
		return RADIANT_TRANSFER_EINVAL;
	}

	cfg.id = id;
	memcpy(cfg.net_addr, api_net_addr_for(ch), RADIANT_NET_ADDR_LEN);
	cfg.rf_index = api_rf_of(ch);
	cfg.power = api_power_of(ch);
	/* No safe default for the slot bit (0x82 vs 0x8A): wrong either way and
	 * invisible without a sniffer. Channel type decides it. */
	cfg.slot_opener = radiant_channel_is_master(ch);
	cfg.rx_only = radiant_channel_type_get(ch) ==
		      (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY;
	cfg.channel = ch;
	/* Kconfig's 0 means no repeats; the engine's 0 means its default. */
	cfg.in_ack_repeats = (CONFIG_RADIANT_INBOUND_ACK_REPEATS == 0) ?
				     (uint8_t)RADIANT_TRANSFER_IN_ACK_REPEATS_NONE :
				     (uint8_t)CONFIG_RADIANT_INBOUND_ACK_REPEATS;
	cfg.ops = &api_xfer_ops;
	cfg.ctx = (void *)(uintptr_t)ch;

	return radiant_transfer_init(&api_xfer[ch], &cfg);
}

/* Acquisition resolves wildcards after open() copied the ID, and a re-key
 * moves the network address. Refresh only an idle engine, and never discard
 * an owned burst block: the address and the filter move together, since
 * decode_rx() rebuilds the received address from cfg.net_addr. */
static void api_xfer_refresh_id(uint8_t ch)
{
	struct radiant_channel_id id;
	struct radiant_transfer *t = &api_xfer[ch];
	uint8_t addr[RADIANT_RADIO_ADDR_MAX];
	int n;

	if (!radiant_transfer_is_idle(t) || !t->ready ||
	    radiant_channel_id_get(ch, &id) != RADIANT_CH_OK) {
		return;
	}
	n = radiant_frame_addr(RADIANT_FRAME_CFG_TRACKING, api_net_addr_for(ch),
			       &id, addr, sizeof(addr));
	if (n > 0) {
		t->cfg.id = id;
		memcpy(t->cfg.net_addr, api_net_addr_for(ch),
		       sizeof(t->cfg.net_addr));
		memcpy(t->filter.addr, addr, (size_t)n);
		t->filter.addr_len = (uint8_t)n;
	}
}

/* Sends the pending command from the master's frame that opens this slave's reply
 * slot, not from the window's terminal (a merged window can leave less than an arm
 * lead before the slot). Posting aborts the window, as the engine's own ACK reply
 * does; the transmit's completion retires the receive's op token. Radio interrupt context.
 *
 * Never on a secured channel: its MAC verdict lags a window, so the opener is not
 * authenticated in time. radiant_ant_acknowledge_message_tx() keeps secured channels off
 * this path; the check here covers a channel secured after acceptance. */
static bool api_ack_pending_sendable(uint8_t ch)
{
	/* An expired command is the watchdog's to fail. */
	return !radiant_sec_channel_is_secured(ch) &&
	       radiant_channel_state_get(ch) == RADIANT_CH_STATE_TRACKING &&
	       radiant_transfer_is_idle(&api_xfer[ch]) &&
	       radiant_radio_now() < api_ch[ch].ack_deadline;
}

static void api_ack_pending_send(uint8_t ch, radiant_time_t t_sync)
{
	struct api_chan *c = &api_ch[ch];

	if (!api_ack_pending_sendable(ch)) {
		return;
	}
	api_xfer_refresh_id(ch);
	c->ack_pending = false;
	if (radiant_transfer_ack_data(&api_xfer[ch], c->ack_data,
				      RADIANT_TRANSFER_PKT_BYTES,
				      t_sync + RADIANT_TRANSFER_SLOT_REPLY_US) !=
	    RADIANT_TRANSFER_OK) {
		api_stats.xfer_radio_failed++;
#if defined(CONFIG_RADIANT_SCHED_DIAG)
		radiant_sched_diag_xfer_fail(ch, RADIANT_SCHED_DIAG_SUB_ACKDATA, 0u, 0u,
					     false,
					     (uint32_t)(radiant_radio_now() / 1000u));
#endif
		(void)radiant_event_post_transfer_tx_failed(ch);
	}
}

/*
 * Slave broadcast to the master: control byte 0x02 (RADIANT_CTRL_SLAVE_BROADCAST),
 * sent RADIANT_TRANSFER_SLOT_REPLY_US after the master frame, once per host write
 * (as a Garmin USB-m slave does). Called from a master frame's receive callback,
 * after api_ack_pending_send(), which takes priority. Bidirectional slaves only; a
 * secured channel keeps the write pending. A refused post leaves bcast_pending set,
 * so the next master frame retries. Completion is api_sched_tx().
 */
static void api_post_slave_bcast(uint8_t ch, radiant_time_t t_sync)
{
	struct radiant_ctrl_fields fields;
	struct radiant_channel_id  id;
	struct radiant_frame       f;
	struct radiant_frame_wire  w;
	struct radiant_sched_tx    req;
	uint8_t                    pay[RADIANT_TRANSFER_PKT_BYTES];
	unsigned int               key;

	if (!api_ch[ch].bcast_pending || api_ch[ch].ack_pending ||
	    (radiant_channel_type_get(ch) != (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE &&
	     !api_is_shared_slave(ch)) ||
	    radiant_sec_channel_is_secured(ch) ||
	    radiant_channel_state_get(ch) != RADIANT_CH_STATE_TRACKING ||
	    !radiant_transfer_is_idle(&api_xfer[ch])) {
		return;
	}
	if (radiant_channel_id_get(ch, &id) != RADIANT_CH_OK) {
		return;
	}

	key = radiant_event_crit_enter();
	memcpy(pay, api_ch[ch].bcast, sizeof(pay));
	api_ch[ch].bcast_gen_tx = api_ch[ch].bcast_gen;
	radiant_event_crit_exit(key);

	/* 0x02, all flags clear: radiant_frame_make() refuses control bytes
	 * outside the captured table, and this one is in it. */
	memset(&fields, 0, sizeof(fields));
	if (radiant_frame_make(&f, &id, &fields, pay,
			       RADIANT_FRAME_PAYLOAD_STD) != RADIANT_FRAME_OK ||
	    radiant_frame_encode(RADIANT_FRAME_CFG_TRACKING, api_net_addr_for(ch),
				 &f, &w) != RADIANT_FRAME_OK ||
	    (size_t)w.body_len > sizeof(api_ch[ch].tx_body) ||
	    w.addr_len > sizeof(req.addr)) {
		return;
	}
	memcpy(api_ch[ch].tx_body, w.body, w.body_len);
	api_ch[ch].tx_body_len = w.body_len;

	memset(&req, 0, sizeof(req));
	req.fmt = radiant_frame_format(RADIANT_FRAME_CFG_TRACKING);
	req.rf_index = api_rf_of(ch);
	req.power = api_power_of(ch);
	memcpy(req.addr, w.addr, w.addr_len);
	req.addr_len = w.addr_len;
	req.body = api_ch[ch].tx_body;
	req.body_len = api_ch[ch].tx_body_len;
	req.t_sync_at = t_sync + (radiant_time_t)RADIANT_TRANSFER_SLOT_REPLY_US;
	req.follow_on_us = 0u;

	if (radiant_sched_request_tx(ch, &req) == RADIANT_RADIO_OK_RC) {
		api_stats.slave_bcast_posted++;
	}
}

/* Ends an accepted command that was never sent, with its one terminal
 * event. Every path that takes the channel off air must come here before
 * CHANNEL_CLOSED, or unassign drops the command with no outcome. */
static void api_ack_pending_fail(uint8_t ch)
{
	unsigned int key = radiant_event_crit_enter();

	if (api_ch[ch].ack_pending) {
		api_ch[ch].ack_pending = false;
		(void)radiant_event_post_transfer_tx_failed(ch);
	}
	radiant_event_crit_exit(key);
}

/* The channel dropped to search with a command still waiting for its
 * opener: fail it now rather than at its deadline. A transfer whose packet 0
 * still waits for a master frame goes the same way; one on the air ends through
 * its own terminal, and bcast_pending simply waits. Radio callback context. */
static void api_ack_pending_lost_track(uint8_t ch)
{
	unsigned int key;

	if (!api_ch_valid(ch)) {
		return;
	}
	key = radiant_event_crit_enter();
	if (api_ch[ch].ack_pending) {
		api_stats.xfer_pending_lost_track++;
		api_ack_pending_fail(ch);
	}
	if (radiant_transfer_state(&api_xfer[ch]) == RADIANT_TRANSFER_STATE_WAIT_SLOT) {
		api_stats.xfer_pending_lost_track++;
		(void)radiant_transfer_abort(&api_xfer[ch]);
	}
	radiant_event_crit_exit(key);
}

/* ---------------------------------------------------------------------------
 * The search
 * ---------------------------------------------------------------------------
 */

/* The network whose address the sweep hears: network 0, where nearly every
 * host installs the ANT+ key. If only another network has a key, the lowest
 * such network instead of network 0's unkeyed (public) address. With no key
 * anywhere it stays on network 0, the public network, as a real ANT part. */
static uint8_t api_search_net(void)
{
	if (!api_net_valid[0]) {
		for (uint8_t n = 1u; n < API_NETWORKS; n++) {
			if (api_net_valid[n]) {
				return n;
			}
		}
	}
	return 0u;
}

static void api_search_cfg_build(struct radiant_search_cfg *cfg)
{
	radiant_search_cfg_default(cfg);
	memcpy(cfg->net_addr, api_net_addr[api_search_net()], RADIANT_NET_ADDR_LEN);
}

#if !defined(CONFIG_RADIANT_SEARCH_MULTI_ADDR)
/* Does this channel's network address equal the one the sweep hears? */
static bool api_ch_on_sweep_addr(uint8_t ch)
{
	return memcmp(api_net_addr_for(ch), api_net_addr[api_search_net()],
		      RADIANT_NET_ADDR_LEN) == 0;
}
#endif

#if defined(CONFIG_RADIANT_SEARCH_COVERAGE)
uint32_t radiant_search_sets_uncovered_get(void)
{
	const struct radiant_search_stats *st = radiant_search_get_stats(&api_search);

	return (st != NULL) ? st->sets_advanced_uncovered : 0u;
}
#endif

#if defined(CONFIG_RADIANT_SEARCH_PHASE_DIAG)
/* ADR 0018 bench diagnostic for tools/ant_disc_phase.py: each frame's
 * phase against channel 0's tracked slot (heart-rate period). Filled in the
 * radio interrupt, logged from api_housekeep(). */
#define PHASE_DIAG_PERIOD_US 246277u
#define PHASE_DIAG_RING      32u
#define PHASE_DIAG_BIN_US    10000u

struct phase_diag_frame {
	uint16_t dev;
	uint8_t  type;
	uint8_t  tt;
	uint8_t  set;
	uint8_t  nact;
	uint8_t  nmatch;
	uint8_t  ch0_state;
	int8_t   claim;
	uint32_t ph;
};

static struct phase_diag_frame phase_diag_ring[PHASE_DIAG_RING];
static volatile uint32_t phase_diag_wr;
static volatile uint32_t phase_diag_rd;
static uint32_t phase_diag_lost;
static uint32_t phase_diag_ok;
static uint32_t phase_diag_ab;
static uint32_t phase_diag_other;
static uint32_t phase_diag_bins;
static uint64_t phase_diag_us;

void radiant_search_phase_diag_frame(const struct radiant_channel_id *id,
				     radiant_time_t t_sync, int claim,
				     uint8_t nact, uint8_t nmatch, uint8_t set)
{
	radiant_time_t ref = radiant_channel_next_slot(0u);
	struct phase_diag_frame *e;

	if (phase_diag_wr - phase_diag_rd >= PHASE_DIAG_RING) {
		phase_diag_lost++;
		return;
	}
	e = &phase_diag_ring[phase_diag_wr % PHASE_DIAG_RING];
	e->dev = id->device_number;
	e->type = id->device_type;
	e->tt = id->trans_type;
	e->set = set;
	e->nact = nact;
	e->nmatch = nmatch;
	e->claim = (int8_t)claim;
	e->ch0_state = (uint8_t)radiant_channel_state_get(0u);
	e->ph = (ref == RADIANT_TIME_NEVER || ref == 0u)
			? 0xFFFFFFFFu
			: (uint32_t)((t_sync + PHASE_DIAG_PERIOD_US * 64u - ref) %
				     PHASE_DIAG_PERIOD_US);
	phase_diag_wr++;
}

/* Tallies a finished scan chunk into 10 ms bins of the period. Call before
 * radiant_search_on_done() clears the bounds. */
static void phase_diag_chunk(enum radiant_sched_done why, radiant_time_t now)
{
	radiant_time_t o = api_search.t_open;
	radiant_time_t c = api_search.t_close;
	radiant_time_t ref = radiant_channel_next_slot(0u);

	if (why == RADIANT_SCHED_DONE_OK) {
		phase_diag_ok++;
	} else if (why == RADIANT_SCHED_DONE_ABORTED) {
		phase_diag_ab++;
		c = now;
	} else {
		phase_diag_other++;
		c = o;
	}
	if (c > o && api_search.op != 0u) {
		phase_diag_us += (uint64_t)(c - o);
		if (ref != RADIANT_TIME_NEVER && ref != 0u) {
			for (radiant_time_t t = o; t < c; t += PHASE_DIAG_BIN_US) {
				radiant_time_t ph = (t + PHASE_DIAG_PERIOD_US * 64u - ref) %
						    PHASE_DIAG_PERIOD_US;

				phase_diag_bins |= 1u << (ph / PHASE_DIAG_BIN_US);
			}
		}
	}
}

/* Log what the interrupt collected. Called from api_housekeep(). */
static void phase_diag_housekeep(radiant_time_t now)
{
	static radiant_time_t last;
	const struct radiant_search_stats *ss = radiant_search_get_stats(&api_search);

	while (phase_diag_rd != phase_diag_wr) {
		const struct phase_diag_frame *e =
			&phase_diag_ring[phase_diag_rd % PHASE_DIAG_RING];

		LOG_INF("TDIAG frame dev=%u type=0x%02x tt=%u ph=%u set=%u claim=%d "
			"nact=%u nmatch=%u ch0=%u",
			e->dev, e->type, e->tt, (unsigned int)e->ph, e->set, e->claim,
			e->nact, e->nmatch, e->ch0_state);
		phase_diag_rd++;
	}
	if (now - last >= 5000000u) {
		last = now;
		LOG_INF("TEMPDIAG chunks: ok=%u aborted=%u other=%u credited_ms=%u "
			"phase_bins=0x%08x sets=%u ok_frames=%u acq=%u idrej=%u lost=%u",
			(unsigned int)phase_diag_ok, (unsigned int)phase_diag_ab,
			(unsigned int)phase_diag_other,
			(unsigned int)(phase_diag_us / 1000u),
			(unsigned int)phase_diag_bins, (unsigned int)ss->sets_advanced,
			(unsigned int)ss->frames_ok, (unsigned int)ss->acquired,
			(unsigned int)api_stats.id_list_rejects,
			(unsigned int)phase_diag_lost);
		phase_diag_bins = 0u;
	}
}
#endif /* CONFIG_RADIANT_SEARCH_PHASE_DIAG */

/*
 * What a background scan posts for one frame it heard, by the frame's kind.
 * Rev 5.1 section 9.5.4.5: a continuous scan "will pick up any message", and
 * its synchronous-packets-only option exists "to filter out acknowledged
 * messages occurring in the reverse direction (slave to master), and broken
 * burst messages" - so an unfiltered scan reports acknowledged and burst
 * messages as what they are, not as broadcasts. A background scan (5.2.1.4.2)
 * reports the same way here.
 *
 *   - a broadcast (0x0A, 0x02): BROADCAST_DATA;
 *   - a slot-opening last packet (0xAA): ACKNOWLEDGED_DATA, which is what a
 *     one-packet exchange from a master is;
 *   - any other data packet: BURST_DATA. The sequence comes from the control
 *     byte, as a scan follows no transfer: 0 for a slot opener (0x8A, a
 *     master's packet 0), else 1 or 2 by the on-air sequence bit - the host
 *     form's 1,2,3 rotation cannot be rebuilt from one bit. LAST from b5. A
 *     continuation (sequence 1..3) goes up without extended data (7.1.1), as
 *     every received burst does.
 *
 * In-slot 0xA2/0xB2 stay BURST_DATA: on air an in-slot acknowledged message
 * (a slave's, in the reverse direction) and a burst's last packet are the same
 * bytes, and only the transfer they belong to tells them apart.
 *
 * Returns false for an acknowledgement (0xC2..0xF2) or an unknown control
 * byte: an ACK carries the acknowledger's broadcast buffer, not a message, and
 * an unknown byte is no message at all. The caller counts them.
 */
static bool api_scan_msg(uint8_t ctrl, enum radiant_msg_type mt, uint8_t *msg_id,
			 uint8_t *seq, bool *last)
{
	*seq = 0u;
	*last = false;
	switch (mt) {
	case RADIANT_MSG_BROADCAST:
		*msg_id = (uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID;
		return true;
	case RADIANT_MSG_BURST_DATA:
	case RADIANT_MSG_BURST_LAST:
		if (mt == RADIANT_MSG_BURST_LAST &&
		    radiant_ctrl_is_slot_opener(ctrl)) {
			*msg_id = (uint8_t)RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID;
			return true;
		}
		*msg_id = (uint8_t)RADIANT_WIRE_MESG_BURST_DATA_ID;
		if (!radiant_ctrl_is_slot_opener(ctrl)) {
			*seq = (radiant_ctrl_seq(ctrl) != 0u) ? 1u : 2u;
		}
		*last = (mt == RADIANT_MSG_BURST_LAST);
		return true;
	case RADIANT_MSG_BURST_ACK:
	case RADIANT_MSG_TRANSFER_ACK:
	case RADIANT_MSG_UNKNOWN:
	default:
		return false;
	}
}

/*
 * An acknowledged-data or burst opener (0x8A/0xAA) acquired an ACQUIRE
 * channel: deliver it as the tracked path does (api_tracked_frame()'s data
 * case), through radiant_transfer_on_data(), which posts it from
 * api_xfer_rx_data() as ACKNOWLEDGED_DATA or as BURST_DATA sequence 0.
 *
 * A SLAVE_RX_ONLY channel acknowledges nothing: the engine delivers and arms
 * nothing, so nothing here is timing-bound.
 *
 * A bidirectional channel owes the master an acknowledgement at
 * RADIANT_TRANSFER_OPENER_REPLY_US. Delivered only when that reply can still
 * be armed, under the held command's guards (below in api_search_acquired()):
 * an exact timestamp, the reply instant ahead of the arm lead (an MPSL search
 * frame can reach this callback ~23 ms late), an idle engine, and the sweep's
 * carrier released if this channel is it. Otherwise the message is dropped,
 * unacknowledged and undelivered, as a missed packet would be: the master
 * learns of it from the missing ACK and resends (spec behaviour, owner
 * decision 2026-11-25). Counted in acq_exchange_dropped. Delivering it
 * unacknowledged instead would tell the host of a message its sender
 * believes failed, and the resend would then arrive twice.
 *
 * Called after radiant_search_end(), so no search bookkeeping for this
 * channel follows the transmit request. Radio interrupt context.
 */
static void api_search_acquired_exchange(uint8_t ch,
					 const struct radiant_search_result *r)
{
	bool released = false;
	int  rc;

	if (radiant_channel_type_get(ch) ==
	    (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY) {
		api_stats.rx_on_data++;
		if (radiant_transfer_on_data(&api_xfer[ch], &r->frame, r->t_sync) !=
		    RADIANT_TRANSFER_OK) {
			api_stats.acq_exchange_dropped++;
		}
		return;
	}

	if (!r->t_sync_exact ||
	    radiant_radio_now() +
			    (radiant_time_t)radiant_radio_caps_get()->min_arm_lead_us >=
		    r->t_sync + (radiant_time_t)RADIANT_TRANSFER_OPENER_REPLY_US ||
	    !radiant_transfer_is_idle(&api_xfer[ch]) ||
	    !api_search_release_carrier(ch, &released)) {
		api_stats.acq_exchange_dropped++;
		return;
	}

	api_stats.rx_on_data++;
	rc = radiant_transfer_on_data(&api_xfer[ch], &r->frame, r->t_sync);
	if (rc != RADIANT_TRANSFER_OK) {
		api_stats.acq_exchange_dropped++;
	}
	if (released && radiant_transfer_is_idle(&api_xfer[ch])) {
		/* No acknowledgement took the slot (the engine refused, or a
		 * test fault plan muted it). As for the held command below: a
		 * released carrier's continuous chunk would otherwise hold the
		 * slot for good, so cancel it as api_search_cut_locked() does;
		 * the cancel is silent, so the binding goes too. */
		unsigned int key = radiant_event_crit_enter();

		(void)radiant_sched_cancel(ch);
		api_bind_rejected(ch);
		radiant_event_crit_exit(key);
		radiant_event_wakeup();
	}
}

/*
 * Can a held command still go in the reply slot of the frame that acquired
 * the channel (t_sync + RADIANT_TRANSFER_SLOT_REPLY_US)? Radio callback.
 *
 * With the ordinary lead it can whenever the frame reached us early enough.
 * On an arbitrated backend (the MPSL gate) that lead is the placement notice,
 * 3250 us at the fastest configuration, which never fits the 2190 us offset:
 * a lever with BLE never answered the first beacon it heard (bench
 * 2026-12-15, Pro Micro, 200 of 200 sent a frame later, P50 18.8 ms against
 * 7.4 ms on the direct backend). The scan chunk's own grant usually still
 * covers the reply, so the send goes at the in-grant lead when the backend
 * says its held air runs past the whole exchange: the command and the
 * acknowledgement window radiant_burst.c opens after it (one-packet data
 * reserves nothing past that window). Short of that the command is kept for
 * the next tracked frame, as before: a send the backend refused would spend
 * it, since acknowledged data is not retried.
 */
static bool api_acquire_reply_armable(radiant_time_t t_sync)
{
	const struct radiant_radio_caps *caps = radiant_radio_caps_get();
	const radiant_time_t t_reply =
		t_sync + (radiant_time_t)RADIANT_TRANSFER_SLOT_REPLY_US;
	const radiant_time_t now = radiant_radio_now();
	const uint32_t       ig = caps->min_arm_lead_in_grant_us;
	radiant_time_t       held;
	radiant_time_t       need;

	if (now + (radiant_time_t)caps->min_arm_lead_us < t_reply) {
		return true;
	}
	if (ig == 0u || ig >= caps->min_arm_lead_us ||
	    now + (radiant_time_t)ig >= t_reply) {
		return false;
	}
	held = radiant_radio_held_until();
	need = t_reply + (radiant_time_t)RADIANT_TRANSFER_REPLY_US +
	       (radiant_time_t)RADIANT_TRANSFER_ACK_GUARD_US +
	       (radiant_time_t)radiant_frame_tail_us(
		       radiant_frame_format(RADIANT_FRAME_CFG_TRACKING)) +
	       (radiant_time_t)caps->rx_close_hold_us;
	if (held == 0u || held < need) {
		return false;
	}
	api_stats.xfer_reply_in_grant++;
	return true;
}

/* The sweep offered this channel a device. Runs in the radio interrupt. */
static void api_search_acquired(uint8_t channel,
				const struct radiant_search_result *r, void *user)
{
	struct radiant_rx_event hal;
	enum radiant_msg_type mt;
	bool                 is_scan;
	bool                 exchange;
	bool                 post = true;
	bool                 released = false;
	bool                 last = false;
	uint8_t              msg_id = (uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID;
	uint8_t              seq = 0u;
	int8_t               prox_dbm = 0;
	enum api_shared_dest shared;

	(void)user;
	if (!api_ch_valid(channel) || r == NULL) {
		return;
	}
	/* Read before radiant_channel_on_acquired() clears it (proximity search
	 * is one-shot): the acquiring frame reports the threshold it passed. */
	(void)radiant_channel_prox_min_rssi(channel, &prox_dbm);

	/* Backstop only: api_search_permit() refuses the device before it is
	 * offered. Reaching here means that wiring was lost; the frame is dropped. */
	if (!api_id_list_permits(channel, &r->id)) {
		api_stats.id_list_rejects++;
		return;
	}

	/* A scan never leaves its search. Query the mode before anything below
	 * changes the channel state. */
	is_scan = radiant_search_chan_mode(&api_search, channel) ==
		  RADIANT_SEARCH_MODE_SCAN;
	mt = radiant_frame_msg_type(r->frame.ctrl_byte);

	/* A scan reports each frame as its kind, and an ACK or an unknown
	 * control byte not at all (api_scan_msg()). */
	if (is_scan && !api_scan_msg(r->frame.ctrl_byte, mt, &msg_id, &seq, &last)) {
		api_stats.scan_unposted++;
		return;
	}

	/*
	 * An ACQUIRE channel is only ever offered a master's slot opener
	 * (radiant_search.c handle_ok(), radiant_ctrl_is_master_opener()), so
	 * the anchor below is never a slave reply or an ACK. The opener keeps
	 * its kind: a broadcast (0x0A) is posted here as the channel's first
	 * broadcast, and acknowledged data or a burst's packet 0 (0xAA/0x8A)
	 * goes through the transfer engine (api_search_acquired_exchange())
	 * after radiant_search_end(), as ACKNOWLEDGED_DATA or BURST_DATA - never
	 * as a broadcast. Anything else here would be a wiring fault, and the
	 * engine refuses it (counted in acq_exchange_dropped).
	 */
	exchange = !is_scan && mt != RADIANT_MSG_BROADCAST;

	if (!is_scan) {
		radiant_channel_on_acquired(channel, &r->id, r->t_sync);
		/* A slave the sweep acquired: after an open, or again after a loss.
		 * Maybe another sensor, so its history starts again. A handed-off
		 * one never comes here (radiant_channel_event_out()). */
		api_repair_forget(channel);
		api_xfer_refresh_id(channel);
		api_stats.acquired++;
	}

	/* The HAL event for a frame posted here, built from the search result. */
	memset(&hal, 0, sizeof(hal));
	hal.status = RADIANT_RADIO_STATUS_OK;
	hal.t_sync = r->t_sync;
	hal.t_sync_exact = r->t_sync_exact;
	hal.has_rssi = r->has_rssi;
	hal.rssi_dbm = r->rssi_dbm;

#if defined(CONFIG_RADIANT_SEC)
	/* The tracked broadcast's RX policy guard, before the frame goes up.
	 * The acquiring frame, a re-acquiring one, and every frame a background
	 * scan hears come only through here: posted as they stood, they reached
	 * the host as ciphertext under X_CONF and with no verdict under X_AUTH
	 * (review 2026-11-14, item 1). The search acquires on acknowledged data
	 * too, so the message type is passed as the tracked switch does: D15
	 * drops a secured-range page that is not a broadcast. A deferred or
	 * dropped frame has still acquired the channel above. A shared
	 * slave's frame for another slave skips it (filtered below), as the
	 * tracked switch does. */
	shared = is_scan ? API_SHARED_NA
			 : api_shared_to(channel, r->frame.payload,
					 r->frame.payload_len, r->id.trans_type);
	if (shared != API_SHARED_OTHER) {
		int sec = radiant_sec_rx_ingest(
			channel, r->frame.payload, r->frame.payload_len,
			mt == RADIANT_MSG_BROADCAST, (uint64_t)r->t_sync);

		if (sec == RADIANT_SEC_RX_DEFER) {
			/* For radiant_sec_deliver(): who sent it. */
			struct api_sec_seen *s =
				&api_sec_seen[api_sec_seen_next++ &
					      (API_SEC_SEEN_N - 1u)];

			api_sec_seen_seq++;
			compiler_barrier();
			s->t = r->t_sync;
			s->id = r->id;
			memcpy(s->rssi, &r->has_rssi, 2u);
			compiler_barrier();
			api_sec_seen_seq++;
		}
		if (sec != RADIANT_SEC_RX_PLAIN) {
			post = false;
		}
	}
#endif
	/* A shared slave's acquiring broadcast is filtered as a tracked one
	 * (api_shared_to()); a scan's is not, as a scan is no shared slave's.
	 * Computed here too for builds without CONFIG_RADIANT_SEC. */
	shared = is_scan ? API_SHARED_NA
			 : api_shared_to(channel, r->frame.payload,
					 r->frame.payload_len, r->id.trans_type);
	if (post && !exchange) {
		if (shared == API_SHARED_OTHER) {
			api_stats.shared_rx_other++;
		} else {
			api_post_rx_prox(channel, msg_id, &r->id, &hal,
					 r->frame.payload, r->frame.payload_len,
					 seq, last, prox_dbm);
		}
	}

	/*
	 * A frame held for the security pump posted nothing above, so no
	 * message rang the doorbell: ring it here, or the frame waits for the
	 * chunk's done (a scan's chunks are kept on DENIED and wake nobody) or
	 * for a tick the thread may no longer be taking. Constant-false
	 * without CONFIG_RADIANT_SEC, where post is never cleared.
	 */
	bool wake = !post;

	/* ACQUIRE leaves the search; a scan stays SEARCHING, so radiant_search_end() is skipped. */
	if (radiant_channel_state_get(channel) == RADIANT_CH_STATE_TRACKING) {
		(void)radiant_search_end(&api_search, channel);
		/* The carrier left the search: the pump may end the sweep chunk
		 * (api_search_cut_locked()), and posts the first tracked window. */
		if (api_search_slot == channel) {
			wake = true;
		}
	}
	if (wake) {
		radiant_event_wakeup();
	}

	/* After radiant_search_end(), for the reason the held command below
	 * gives. A frame the policy guard dropped (D15) is not delivered. */
	if (exchange && post &&
	    api_shared_exchange(channel, &r->frame, r->id.trans_type) &&
	    api_answer_wanted(channel, &r->frame)) {
		api_search_acquired_exchange(channel, r);
	}

	/*
	 * A command held while the channel searched gets the reacquiring frame
	 * as its opener, as a tracked frame would give it (TODO item 3: in the
	 * 2026-11-15 21:53 ride the master was heard 50 ms before the deadline
	 * and the command still expired). After radiant_search_end(), so no
	 * search bookkeeping for this channel follows the TX request.
	 *
	 * On the sweep's carrier, radiant_sched_request_tx() drops the armed
	 * scan chunk without a done(), so api_search_release_carrier() ends
	 * the search's hold first - only when nobody else is searching (the
	 * ride case). Otherwise the carrier's next tracked frame, a period
	 * later, sends the command if it is still inside its deadline.
	 * Bench 2026-11-17: a lone FE-C channel IS the carrier, and skipping
	 * it left every held command to expire.
	 *
	 * Only while the reply slot can still be armed. Under the MPSL gate a
	 * search frame reaches this callback up to ~23 ms after its sync
	 * (bench 2026-11-17, L15: 10 of 10 sends expired in the scheduler,
	 * page 2 tx_margin_min_us -22607), and a send that cannot make its
	 * slot fails the command; kept, it goes from the next tracked frame.
	 *
	 * Only from a master's broadcast (radiant_ctrl_is_master_opener(),
	 * 0x0A): the continuous search also hears another slave's 0x02 reply
	 * to the same master, and a send timed from that lands where no reply
	 * slot is open. An exchange opener's reply slot belongs to its
	 * acknowledgement (api_search_acquired_exchange()), as on a tracked
	 * window, where only a broadcast sends a held command.
	 */
	if (post && !is_scan && !exchange && api_ch[channel].ack_pending &&
	    !radiant_channel_is_master(channel) && api_shared_may_reply(shared) &&
	    radiant_ctrl_is_master_opener(r->frame.ctrl_byte) &&
	    r->t_sync_exact && api_ack_pending_sendable(channel) &&
	    api_acquire_reply_armable(r->t_sync) &&
	    api_search_release_carrier(channel, &released)) {
		api_ack_pending_send(channel, r->t_sync);
		if (radiant_transfer_is_idle(&api_xfer[channel])) {
			/* No transmit took the slot: the command expired between
			 * the checks above and the send, or the submit failed. A
			 * released carrier's continuous chunk would otherwise hold
			 * the slot for good, and the pump never posts a tracked
			 * window for a channel with a pending slot. Cancel it as
			 * api_search_cut_locked() does; the cancel is silent, so
			 * the binding goes too. */
			if (released) {
				unsigned int key = radiant_event_crit_enter();

				(void)radiant_sched_cancel(channel);
				api_bind_rejected(channel);
				radiant_event_crit_exit(key);
				radiant_event_wakeup();
			}
		} else if (!api_ch[channel].ack_pending) {
			api_stats.xfer_pending_reacquired++;
		}
	}
}

/*
 * End a sweep chunk that serves nobody (security review 2026-11-14, item 6).
 *
 * The sweep rides its carrier's slot. When the carrier acquires,
 * radiant_search_end() clears only the search record: the chunk (the set's
 * remaining dwell, up to about one period plus 14 ms) holds the slot, so the
 * pump cannot post the channel's tracked window. A device acquired early in
 * the dwell then has frame 1 land in the chunk, dropped with no searcher (on
 * air about 2 % of acquisitions, seen as a collision; in the fake radio every
 * one). Under X_AUTH that first window is UNVERIFIED.
 *
 * Cut only when the carrier is TRACKING and no channel is searching or
 * SEARCHING: the chunk then hears nothing anyone wants, so discovery is
 * untouched. A carrier that acquires while others search keeps today's chunk
 * (TODO follow-up). A background scan never leaves its search, so a Zwift-style
 * rig never reaches the cut.
 *
 * Thread context, under api_lock, not from the acquisition callback: on the
 * TI backend an RX arm from inside the drain loop (the scheduler's pass after
 * a cancel) resets the entry queue the loop is still walking. This is the
 * release radiant_ant_channel_unassign() and radiant_ant_channel_close() make. The cancel is
 * silent, so the binding is dropped here too: a channel left holding the
 * chunk's op would park in CLOSING on its next close, waiting for a terminal
 * the scheduler now discards as stale.
 */
static void api_search_cut_locked(void)
{
	unsigned int key;
	uint8_t      c;
	uint8_t      ch;

	key = radiant_event_crit_enter();
	c = api_search_slot;
	/* Backstop for a path that replaced the carrier's chunk without ending
	 * the hold (api_xfer_superseded() is the one known): the hold always
	 * comes with slot_kind SEARCH, so without it no chunk is running and a
	 * kept hold would stop the sweep for good. Cancel nothing: the slot
	 * holds someone else's request, or none. */
	if (c != RADIANT_SCHED_CH_NONE &&
	    api_ch[c].slot_kind != (uint8_t)API_SLOT_SEARCH) {
		api_search_drop_hold(c);
		api_search_stale_holds++;
		radiant_event_crit_exit(key);
		LOG_WRN("search: dropped a stale sweep hold on ch=%u (%u)",
			(unsigned int)c, (unsigned int)api_search_stale_holds);
		return;
	}
	if (c == RADIANT_SCHED_CH_NONE ||
	    api_ch[c].slot_kind != (uint8_t)API_SLOT_SEARCH ||
	    radiant_channel_state_get(c) != RADIANT_CH_STATE_TRACKING) {
		radiant_event_crit_exit(key);
		return;
	}
	for (ch = 0u; ch < API_CHANNELS; ch++) {
		if (radiant_search_is_searching(&api_search, ch) ||
		    radiant_channel_state_get(ch) == RADIANT_CH_STATE_SEARCHING) {
			radiant_event_crit_exit(key);
			return;
		}
	}
	/* Credit nothing: nobody is searching, and the next search begins a
	 * fresh set from api_search_begin(). */
	radiant_search_on_done(&api_search, false, false, 0u);
	(void)radiant_sched_cancel(c);
	api_search_slot = RADIANT_SCHED_CH_NONE;
	api_bind_rejected(c);
	api_ch[c].slot_heard = false;
	radiant_event_crit_exit(key);
}

/* End the sweep's hold on `ch`'s slot, if it has one, with no chunk credited
 * and no cancel: the caller's slot no longer carries the chunk. Under
 * radiant_event_crit_enter(). See api_xfer_superseded(). */
static void api_search_drop_hold(uint8_t ch)
{
	if (api_search_slot != ch) {
		return;
	}
	radiant_search_on_done(&api_search, false, false, 0u);
	api_search_slot = RADIANT_SCHED_CH_NONE;
}

/*
 * Before a carrier that just reacquired sends its held command from the
 * reacquiring frame (api_search_acquired()). The transmit request replaces
 * the channel's slot, which aborts the armed scan chunk WITHOUT a done(), so
 * the chunk's bookkeeping is ended here, as api_search_cut_locked() ends it,
 * minus the cancel (the request is the cancel, and no arm happens from this
 * callback). The kind is cleared so the transmit's done() reaches the
 * transfer engine, not the search; `op` stays, as api_xfer_superseded()
 * keeps it, so the transmit's completion retires the chunk's op.
 *
 * Only when nobody else is searching, which is the ride case (Zwift closes
 * its scan channel once riding): with others searching the chunk still
 * serves them, and the carrier sends from its next tracked frame instead.
 * Returns whether the channel may transmit now (true for a non-carrier).
 * *released says whether this call ended the hold: the continuous chunk is
 * then still in the slot, and only a transmit request drops it, so a caller
 * that ends up not sending must cancel it (api_search_acquired()).
 * Radio callback context.
 */
static bool api_search_release_carrier(uint8_t ch, bool *released)
{
	unsigned int key;
	uint8_t      o;
	bool         ok = true;

	*released = false;
	key = radiant_event_crit_enter();
	if (api_search_slot == ch) {
		for (o = 0u; o < API_CHANNELS; o++) {
			if (o != ch &&
			    (radiant_search_is_searching(&api_search, o) ||
			     radiant_channel_state_get(o) ==
				     RADIANT_CH_STATE_SEARCHING)) {
				ok = false;
				break;
			}
		}
		if (ok) {
			radiant_search_on_done(&api_search, false, false, 0u);
			api_search_slot = RADIANT_SCHED_CH_NONE;
			api_xfer_superseded(ch);
			api_ch[ch].slot_heard = false;
			*released = true;
		}
	}
	radiant_event_crit_exit(key);
	return ok;
}

/* Search timeout is raised by radiant_channel.c, which orders
 * RX_SEARCH_TIMEOUT before CHANNEL_CLOSED. Callers pass
 * RADIANT_SEARCH_TIMEOUT_NONE, so this never fires. */
static void api_search_timeout(uint8_t channel, void *user)
{
	(void)channel;
	(void)user;
}

/* May this channel acquire this device? Asked by radiant_search before it
 * spends anything on the answer. See api_id_list_permits().
 *
 * Only a SEARCHING channel may (security review 2026-11-22, Low). A channel
 * leaves the sweep after its state changes: a timed-out one at the next pump,
 * a closed one when the close path reaches radiant_search_end(). A frame in
 * that gap went to it, so a broadcast followed CHANNEL_CLOSED and the frame's
 * one ACQUIRE claim was spent on a dead channel. A scan stays SEARCHING, so
 * it is unaffected; radiant_search_begin() asks only for a SEARCHING channel.
 */
static bool api_search_permit(uint8_t channel, const struct radiant_channel_id *id,
			      void *user)
{
	(void)user;
	if (!api_ch_valid(channel) || id == NULL ||
	    radiant_channel_state_get(channel) != RADIANT_CH_STATE_SEARCHING) {
		return false;
	}
#if !defined(CONFIG_RADIANT_SEARCH_MULTI_ADDR)
	/* An ACQUIRE channel on a network address the sweep does not hear would
	 * take a device it then tracks on its own address and never hears again
	 * (ADR 0029). Refused here, before the claim. A background scan never
	 * tracks, so it is still offered what the sweep hears. */
	if (api_ch[channel].offaddr_acquire) {
		return false;
	}
#endif
	return api_id_list_permits(channel, id);
}

#if defined(CONFIG_RADIANT_SEARCH_PAST_UNANSWERED)
/* How long a search passes over exchanges it cannot answer. A master that
 * opens an exchange in every slot is then taken as without the option, well
 * inside the shortest search timeout (2.5 s). */
#define API_SEARCH_PAST_US 1000000u

/*
 * May this channel's search end on this frame? Not on an exchange that
 * api_search_acquired_exchange() would drop unanswered: the channel would track
 * its slot and the host be told nothing, and when the frame was the repeat of
 * a burst's packet 0 (the same bytes, 3.74 ms later) it is no slot of the
 * sender's. The search goes on instead, as if the frame had been missed, to a
 * broadcast or an exchange that can be answered. Radio interrupt context.
 */
static bool api_search_takes(uint8_t channel,
			     const struct radiant_search_result *r, void *user)
{
	struct api_chan *c = &api_ch[channel];
	bool             shared = false;

	(void)user;
	if (radiant_frame_msg_type(r->frame.ctrl_byte) == RADIANT_MSG_BROADCAST ||
	    radiant_channel_type_get(channel) ==
		    (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY) {
		return true;
	}
	/* The guards of api_search_acquired_exchange(), repeated: a helper for
	 * both would change builds without the option. The sweep's carrier is
	 * not released while another channel searches
	 * (api_search_release_carrier()). */
	if (api_search_slot == channel) {
		for (uint8_t o = 0u; o < API_CHANNELS; o++) {
			shared = shared ||
				 (o != channel &&
				  radiant_channel_state_get(o) ==
					  RADIANT_CH_STATE_SEARCHING);
		}
	}
	if (!shared && r->t_sync_exact &&
	    radiant_radio_now() +
			    (radiant_time_t)radiant_radio_caps_get()->min_arm_lead_us <
		    r->t_sync + (radiant_time_t)RADIANT_TRANSFER_OPENER_REPLY_US &&
	    radiant_transfer_is_idle(&api_xfer[channel])) {
		return true;
	}
	if (!c->passed) {
		c->passed = true;
		c->passed_since = r->t_sync;
	} else if (r->t_sync - c->passed_since >= API_SEARCH_PAST_US) {
		return true;
	}
	api_stats.acq_exchange_passed++;
	return false;
}
#endif

static const struct radiant_search_cbs api_search_cbs = {
	.acquired = api_search_acquired,
	.timeout = api_search_timeout,
	.permit = api_search_permit,
#if defined(CONFIG_RADIANT_SEARCH_PAST_UNANSWERED)
	.takes = api_search_takes,
#endif
};

/* Does the channel's network have a key installed? */
static bool api_net_keyed(uint8_t ch)
{
	uint8_t net = radiant_channel_network_get(ch);

	if (net >= API_NETWORKS) {
		net = 0u;
	}
	return api_net_valid[net];
}

static void api_search_begin(uint8_t ch, radiant_time_t now)
{
	struct radiant_search_id_filter want;
	struct radiant_channel_id       id;
	enum radiant_search_mode        mode;
	/* Does this channel's network address mean something to the sweep? A
	 * keyed network's does. So does an unkeyed one's while NO network has a
	 * key: the sweep is then on network 0's public address (5B 25), and every
	 * unkeyed network is genuinely on the public network, as on a real ANT
	 * part, so its RF is where its devices are. Once any key is installed an
	 * unkeyed channel goes back to being offered what the sweep hears. */
	const bool addressed = api_net_keyed(ch) || !api_net_valid[api_search_net()];

	if (radiant_channel_id_get(ch, &id) != RADIANT_CH_OK) {
		return;
	}
#if defined(CONFIG_RADIANT_SEARCH_PAST_UNANSWERED)
	api_ch[ch].passed = false;
#endif

	memset(&want, 0, sizeof(want));
	want.device_number = id.device_number;
	want.device_type = id.device_type;
	want.trans_type = id.trans_type;
	/* The 0x71 threshold, enforced at the claim. The search core ignores
	 * it on a background scan. One-shot: cleared by the acquisition, so a
	 * re-search after a drop begins with 0 unless the host set it again
	 * (while tracking, or here mid-search: radiant_ant_prox_search_set()
	 * pushes a new one into a live search). */
	(void)radiant_channel_prox_min_rssi(ch, &want.min_rssi_dbm);

	mode = ((radiant_channel_ext_assign_get(ch) &
		 API_EXT_ASSIGN_BACKGROUND_SCAN) != 0u)
		       ? RADIANT_SEARCH_MODE_SCAN
		       : RADIANT_SEARCH_MODE_ACQUIRE;

#if defined(CONFIG_RADIANT_SEARCH_MULTI_ADDR)
	/*
	 * A keyed channel searches its own network's address: the sweep takes
	 * turns on every address a searching channel wants (ADR 0029), and a
	 * frame reaches only channels on the address it was heard on. Its RF is
	 * declared, and followed within that address's turns. A keyless channel
	 * declares neither and hears the primary address, as before.
	 */
	if (addressed) {
		want.has_addr = true;
		memcpy(want.net_addr, api_net_addr_for(ch), RADIANT_NET_ADDR_LEN);
	}
	if (addressed) {
#else
	/*
	 * A channel on the sweep's own address declares its RF, and the sweep
	 * follows it. Any other channel declares nothing: a keyless one, or one on
	 * a private network the sweep does not hear (ADR 0029). Its RF says
	 * nothing about where the sweep's devices are, and declaring it would drag
	 * the sweep off the frequency they are on. Such a channel is still offered
	 * what the sweep hears, as a keyless channel always was.
	 */
	api_ch[ch].offaddr_acquire = addressed && !api_ch_on_sweep_addr(ch) &&
				     mode == RADIANT_SEARCH_MODE_ACQUIRE;
	if (addressed && !api_ch_on_sweep_addr(ch) &&
	    !api_ch[ch].offaddr_logged) {
		api_ch[ch].offaddr_logged = true;
		LOG_INF("ch%u searches network %u, whose address the sweep does "
			"not hear: it acquires nothing there, and a scan hears "
			"only the sweep's address "
			"(see CONFIG_RADIANT_SEARCH_MULTI_ADDR)",
			ch, radiant_channel_network_get(ch));
	}
	if (addressed && api_ch_on_sweep_addr(ch)) {
#endif
		(void)radiant_search_begin_rf(&api_search, ch, mode, &want, now,
					      RADIANT_SEARCH_TIMEOUT_NONE,
					      api_rf_of(ch));
	} else {
		(void)radiant_search_begin(&api_search, ch, mode, &want, now,
					   RADIANT_SEARCH_TIMEOUT_NONE);
	}
}

/* ---------------------------------------------------------------------------
 * Posting requests to the scheduler. Thread context, under api_lock.
 * ---------------------------------------------------------------------------
 */

/*
 * True while a radiant_sched_*() call that may complete synchronously is in
 * progress. A refused arm completes inline, so posting from that completion would
 * recurse without bound against a backend that refuses every arm. A refused arm
 * leaves the retry to the next (rate-limited) pump.
 */
static bool api_arming;
static uint16_t api_search_follow_on(void);

static RADIANT_OWN_FRAME void api_post_search_window(radiant_time_t now)
{
	const struct radiant_radio_caps *caps = radiant_radio_caps_get();
	struct radiant_search_window     w;
	struct radiant_sched_rx          req;
	uint8_t                      ch;

	/* Not from inside an arm - see api_arming above. */
	if (api_arming) {
		return;
	}

	/* One sweep at a time: radiant_search.c holds one window in flight,
	 * which keeps its filters[] pointer valid for the HAL. */
	if (api_search_slot != RADIANT_SCHED_CH_NONE) {
		return;
	}

	/*
	 * One sweep serves every searching channel, riding the first one whose slot is
	 * free: a busy slot is skipped, not waited on. any_searching lets the 0xF6
	 * SWEEP_BUSY note tell "none searching" from "one searching but busy".
	 */
	bool any_searching = false;

	for (ch = 0u; ch < API_CHANNELS; ch++) {
		if (!radiant_search_is_searching(&api_search, ch)) {
			continue;
		}
		any_searching = true;
		if (!radiant_sched_pending(ch)) {
			break;
		}
	}
	if (ch >= API_CHANNELS) {
		/* Only the BUSY half is noted: the idle half would climb forever and
		 * saturate the reply. See ANT_HEALTH_SWEEP_BUSY. */
		if (any_searching) {
			radiant_ant_health_note(RADIANT_ANT_HEALTH_SWEEP_BUSY);
		}
		return;
	}

	if (radiant_search_window(&api_search,
			      now + (radiant_time_t)caps->min_arm_lead_us,
			      &w) != RADIANT_SEARCH_OK) {
		return;
	}

	/*
	 * The sweep is a continuous background scan (t_close = RADIANT_TIME_NEVER), not
	 * a bounded window. A bounded window holds the radio for its whole dwell, so a
	 * tracked slave's window inside it is never armed and expires MISSED. The scan
	 * is capped by the scheduler's limit and pauses for later bounded requests.
	 * Do not compute a shorter limit here: a refused bounded post is a lost pass,
	 * while a declined scan chunk is free and reconsidered next pass.
	 *
	 * chunk_us is the dwell still owed to the current set: a ceiling, not a period.
	 */
	memset(&req, 0, sizeof(req));
	req.fmt = w.fmt;
	req.rf_index = w.rf_index;
	req.filters = w.filters;
	req.n_filters = w.n_filters;
	req.t_open = w.t_open;
	req.t_close = RADIANT_TIME_NEVER;
	req.chunk_us = (uint32_t)(w.t_close - w.t_open);
	req.report_crc_fail = (w.flags & RADIANT_RX_REPORT_CRC_FAIL) != 0u;
	/* Never STOP_ON_FIRST here: the HAL forbids it with more than one
	 * filter, and several masters may transmit in one dwell. */
	req.stop_on_first = false;
	/* A searching slave that can send may answer the first master frame it
	 * hears (Phase 3R): hold air for that exchange. */
	req.follow_on_us = api_search_follow_on();

	if (radiant_sched_request_rx(ch, &req) != RADIANT_RADIO_OK_RC) {
		radiant_search_arm_failed(&api_search);
		return;
	}

	api_search_slot = ch;
	api_bind_accepted(ch, API_SLOT_SEARCH);
	/* Not radiant_search_armed() here: the scheduler decides the chunk
	 * bounds, so api_sched_armed() credits the dwell once per granted chunk. */
}

/*
 * Follow-on reserve: air an arbitrated backend must hold past an operation's end
 * for the reply the core may arm from its completion (struct radiant_rx_req::
 * follow_on_us). Zero cost on a backend that owns the radio outright. Derived
 * here, the only file holding both the transfer turnaround constants and the slot kinds.
 */

/*
 * One ANT+ frame at 1 Mbit/s: 1 preamble + 5 address + 10 body + 2 CRC = 18 B =
 * 144 us, rounded up to 150. A compile-time budget for the BUILD_ASSERTs below;
 * rounding errs toward over-reserving.
 */
#define API_FRAME_AIRTIME_US 150u

/*
 * A command can arrive after this RX is armed, so reserve the whole possible slave
 * data and ACK exchange up front. An empty window returns the unused air. This is
 * a grant budget, not a wider receive window.
 */
#define API_FOLLOW_ON_TRACK_US (RADIANT_TRANSFER_SLOT_REPLY_US + \
	RADIANT_TRANSFER_REPLY_US + RADIANT_TRANSFER_ACK_GUARD_US + API_FRAME_AIRTIME_US)

/* Separate from MERGE_SPAN, which caps the receive union. The slave data
 * and ACK exchange needs 4150 us past the latest receive sync; the 4200 us
 * ceiling stops a timing change from silently growing every grant. Check
 * before casting, since uint16_t truncation would hide overflow. Merged
 * requests take MAX of the members' reserves, never SUM. */
BUILD_ASSERT(API_FOLLOW_ON_TRACK_US <= RADIANT_RADIO_FOLLOW_ON_MAX_US,
	     "tracked follow-on exceeds the reviewed 4.2 ms grant budget, and "
	     "the backend's window ceiling leaves no room for it");
BUILD_ASSERT(API_FOLLOW_ON_TRACK_US <= UINT16_MAX,
	     "tracked follow-on does not fit the HAL field");
/* A master's slot-opening 0x8A is acknowledged on the slot-reply
 * turnaround (radiant_ack.c), the latest reply, so the reserve must reach
 * its end too. */
BUILD_ASSERT(RADIANT_TRANSFER_OPENER_REPLY_US + API_FRAME_AIRTIME_US <=
		     API_FOLLOW_ON_TRACK_US,
	     "the tracked reserve does not cover an opener's acknowledgement");

/*
 * One more packet of a burst past the tracked reserve, either way: the next
 * packet NEXT_PACKET_US after the acknowledgement, and its acknowledgement
 * REPLY_US after it, with the guard and the frame. A tracked window asked to
 * hold air for an N-packet burst (radiant_ant_channel_burst_air_set()) asks
 * N of these past API_FOLLOW_ON_TRACK_US: the N - 1 packets after the first,
 * and one retry.
 */
#define API_BURST_STEP_US (RADIANT_TRANSFER_NEXT_PACKET_US + RADIANT_TRANSFER_REPLY_US + \
	RADIANT_TRANSFER_ACK_GUARD_US + API_FRAME_AIRTIME_US)
#define API_BURST_AIR_MAX 8u

BUILD_ASSERT(API_BURST_AIR_MAX * API_BURST_STEP_US <= UINT16_MAX,
	     "a burst's air does not fit the scheduler's field");

#if defined(CONFIG_RADIANT_SCHED_BOOKING)
static uint16_t api_xfer_burst_air_us(void *ctx)
{
	uint8_t ch = (uint8_t)(uintptr_t)ctx;

	if (!api_ch_valid(ch)) {
		return 0u;
	}
	return (uint16_t)(api_ch[ch].burst_air * API_BURST_STEP_US);
}
#endif

/*
 * Follow-on reserve of a sweep chunk. A slave channel that can send may hold a
 * command while it searches, and sends it in the reply slot of the first master
 * frame it hears (api_search_acquired(); the receiver-initiated lever, Phase
 * 3R), so the sweep reserves a tracked window's exchange. Under the MPSL gate
 * this is what keeps the elastic scan grant far enough ahead of itself for the
 * reply and its ACK window (g.ext_lead_us there). Decided per channel, not by a
 * held command: a lever holds its command just after the channel opens, when the
 * first chunk is already placed. Re-posting that chunk lost 68 of 200 presses on
 * the bench (2026-12-15): MPSL refused grants and the first bites shrank, most
 * likely against the chunk's own outstanding request. A scan, a receive-only slave and a secured channel never
 * send from an acquiring frame, and reserve nothing. Zero cost where the backend
 * owns the radio.
 */
static uint16_t api_search_follow_on(void)
{
	for (uint8_t ch = 0u; ch < API_CHANNELS; ch++) {
		if (radiant_search_is_searching(&api_search, ch) &&
		    radiant_search_chan_mode(&api_search, ch) !=
			    RADIANT_SEARCH_MODE_SCAN &&
		    !radiant_channel_is_master(ch) &&
		    radiant_channel_type_get(ch) !=
			    (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY &&
		    !radiant_sec_channel_is_secured(ch)) {
			return (uint16_t)API_FOLLOW_ON_TRACK_US;
		}
	}
	return 0u;
}

/*
 * The turnaround's own reserve, from its t_close: a slave's acknowledged data
 * at the window's late edge is answered REPLY_US later, plus that reply's air.
 */
#define API_FOLLOW_ON_MASTER_RX_US                                       \
	((uint16_t)(RADIANT_TRANSFER_REPLY_US +                          \
		    RADIANT_TRANSFER_ACK_GUARD_US + API_FRAME_AIRTIME_US))

/*
 * A listening master's reserve covers its slave's reply (RADIANT_TRANSFER_SLOT_REPLY_US
 * after its own t_sync) and the turnaround's own reserve. An arbitrated backend serves
 * the turnaround from this grant only if everything it reserves fits inside it.
 */
#define API_FOLLOW_ON_MASTER_TX_US                                       \
	((uint16_t)(RADIANT_TRANSFER_SLOT_REPLY_US +                     \
		    RADIANT_TRANSFER_ACK_GUARD_US + API_FRAME_AIRTIME_US + \
		    API_FOLLOW_ON_MASTER_RX_US))

BUILD_ASSERT(RADIANT_TRANSFER_SLOT_REPLY_US + RADIANT_TRANSFER_ACK_GUARD_US +
		     API_FRAME_AIRTIME_US + RADIANT_TRANSFER_REPLY_US +
		     RADIANT_TRANSFER_ACK_GUARD_US + API_FRAME_AIRTIME_US <=
		     UINT16_MAX,
	     "the master follow-on does not fit the HAL field");

static void api_post_track_rx(uint8_t ch)
{
	struct radiant_channel_id id;
	struct radiant_sched_rx   req;
	radiant_time_t            t = radiant_channel_next_slot(ch);
	radiant_time_t            guard;
	int                   n;

	if (t == RADIANT_TIME_NEVER) {
		return;
	}
	if (radiant_channel_id_get(ch, &id) != RADIANT_CH_OK) {
		return;
	}

	/* An on-air address match IS a channel-ID match. */
	n = radiant_frame_addr(RADIANT_FRAME_CFG_TRACKING, api_net_addr_for(ch), &id,
			   api_ch[ch].filter.addr,
			   sizeof(api_ch[ch].filter.addr));
	if (n < 0) {
		return;
	}
	api_ch[ch].filter.addr_len = (uint8_t)n;

	memset(&req, 0, sizeof(req));
	req.fmt = radiant_frame_format(RADIANT_FRAME_CFG_TRACKING);
	req.rf_index = api_rf_of(ch);
	req.filters = &api_ch[ch].filter;
	req.n_filters = 1u;
	/* Per-channel window from the guard estimate; reverts to the wide
	 * default when not tracking. */
	guard = (radiant_time_t)radiant_channel_guard_us(ch);
	req.t_open = (t > guard) ? (t - guard) : 0u;
	req.t_close = t + guard;
	/* Request CRC failures only when repair uses them, so the noise floor
	 * does not cross the HAL. */
	req.report_crc_fail = api_crc_repair_on;
	/* A request, not a guarantee: the scheduler drops it if the window
	 * merges. Worth asking, since it frees the slot early on a single-channel
	 * window. */
	req.stop_on_first = true;
	/* Reserved unconditionally: any frame here may become a transmit 1.56 ms
	 * later, depending on a control byte not yet read. An empty window gives
	 * it back. SLAVE_RX_ONLY never transmits, so it reserves nothing. */
	req.follow_on_us =
		(radiant_channel_type_get(ch) ==
		 (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY) ?
			0u : API_FOLLOW_ON_TRACK_US;
	/* A burst's later packets, either way, when the owner asked for them
	 * (radiant_ant_channel_burst_air_set()). */
	req.burst_tail_us = (req.follow_on_us != 0u) ?
		(uint16_t)(api_ch[ch].burst_air * API_BURST_STEP_US) : 0u;

	if (radiant_sched_request_rx(ch, &req) != RADIANT_RADIO_OK_RC) {
		api_bind_rejected(ch);
		return;
	}
	api_bind_accepted(ch, API_SLOT_TRACK_RX);
}

/*
 * A master listens for slave replies (acknowledged data, burst starts) in its slot
 * turnaround. Without this window a master never hears a reply, and EVENT_TX looks
 * the same either way. Window: RADIANT_TRANSFER_SLOT_REPLY_US (2190 us) after the
 * master's t_sync, from CONFIG_RADIANT_MASTER_REPLY_EARLY_US before to
 * CONFIG_RADIANT_MASTER_REPLY_LATE_US after (both default to
 * RADIANT_TRANSFER_ACK_GUARD_US, 250). Same on-air address as the
 * master's TX. Never STOP_ON_FIRST, since several slaves may answer. Costs ~500 us
 * of receive per period, unconditionally, since a slave may reply in any slot.
 */
/*
 * The follow-on reserves above (API_FOLLOW_ON_MASTER_RX_US, ..._TX_US) are sized
 * on RADIANT_TRANSFER_ACK_GUARD_US, so the window may narrow but never reach
 * past them.
 */
BUILD_ASSERT(CONFIG_RADIANT_MASTER_REPLY_LATE_US <= RADIANT_TRANSFER_ACK_GUARD_US,
	     "the master turnaround's late edge must stay inside its follow-on reserve");
BUILD_ASSERT(CONFIG_RADIANT_MASTER_REPLY_EARLY_US <= RADIANT_TRANSFER_ACK_GUARD_US,
	     "the master turnaround's early edge must stay inside its follow-on reserve");

static RADIANT_OWN_FRAME void api_post_master_rx(uint8_t ch, radiant_time_t t_sync)
{
	struct radiant_channel_id id;
	struct radiant_sched_rx   req;
	int                       n;

	if (radiant_channel_id_get(ch, &id) != RADIANT_CH_OK) {
		RADIANT_DIAG_INC(mrx_skipped);
		return;
	}

	n = radiant_frame_addr(RADIANT_FRAME_CFG_TRACKING, api_net_addr_for(ch), &id,
			   api_ch[ch].filter.addr,
			   sizeof(api_ch[ch].filter.addr));
	if (n < 0) {
		RADIANT_DIAG_INC(mrx_skipped);
		return;
	}
	api_ch[ch].filter.addr_len = (uint8_t)n;

	memset(&req, 0, sizeof(req));
	req.fmt = radiant_frame_format(RADIANT_FRAME_CFG_TRACKING);
	req.rf_index = api_rf_of(ch);
	req.filters = &api_ch[ch].filter;
	req.n_filters = 1u;
	req.t_open = t_sync + (radiant_time_t)RADIANT_TRANSFER_SLOT_REPLY_US -
		     (radiant_time_t)CONFIG_RADIANT_MASTER_REPLY_EARLY_US;
	req.t_close = t_sync + (radiant_time_t)RADIANT_TRANSFER_SLOT_REPLY_US +
		      (radiant_time_t)CONFIG_RADIANT_MASTER_REPLY_LATE_US;
	req.stop_on_first = false;
	/*
	 * The same reserve the tracked window takes, for the same reason. A slave's
	 * acknowledged-data packet arrives in this window and its reply goes out
	 * RADIANT_TRANSFER_REPLY_US later. Without follow_on_us an arbitrated backend
	 * grants air only to t_close, so the reply would never leave. This is a
	 * separate constant from API_FOLLOW_ON_TRACK_US: the reply is due REPLY_US after
	 * the data packet's t_sync, which is at most this window's late edge. The
	 * transmit's reserve (API_FOLLOW_ON_MASTER_TX_US) must cover this one too.
	 */
	req.follow_on_us = API_FOLLOW_ON_MASTER_RX_US;

	if (radiant_sched_request_rx(ch, &req) != RADIANT_RADIO_OK_RC) {
		RADIANT_DIAG_INC(mrx_refused);
		api_bind_rejected(ch);
		return;
	}
	RADIANT_DIAG_INC(mrx_posted);
	api_bind_accepted(ch, API_SLOT_MASTER_RX);
}

/* Bit 4 is the master bit, but MASTER_TX_ONLY (0x50) does not listen, so test the type. */
static bool api_master_listens(uint8_t ch)
{
	uint8_t type = radiant_channel_type_get(ch);

	return ((type & RADIANT_CH_TYPE_MASTER_BIT) != 0u) &&
	       (type != (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_MASTER_TX_ONLY);
}

static void api_post_master_tx(uint8_t ch)
{
	struct radiant_ctrl_fields fields;
	struct radiant_channel_id  id;
	struct radiant_frame       f;
	struct radiant_frame_wire  w;
	struct radiant_sched_tx    req;
	uint8_t                    pay[RADIANT_TRANSFER_PKT_BYTES];
	radiant_time_t             t = radiant_channel_next_slot(ch);
#if defined(CONFIG_RADIANT_MASTER_BROADCAST_REPLACES_REPEAT)
	uint8_t                   *body;
#endif

	if (t == RADIANT_TIME_NEVER) {
		return;
	}
#if defined(CONFIG_RADIANT_SEC)
	/*
	 * A slot the transform withheld (pending, past the epoch ceiling, spent)
	 * was never requested, so nothing completed it and the clock did not
	 * move: t is then a slot already gone. Requested as it stands, the
	 * scheduler refuses it, the MISSED terminal advances one period, and a
	 * secured master is re-posted only by the next pump, so the master
	 * caught up one period per pump and stayed silent meanwhile. Skip the
	 * slots that have passed here instead. The completion of the slot
	 * that went unsent wakes the event thread (api_sched_done()), and a
	 * secured master left with nothing posted keeps that thread on the
	 * RADIANT_API_HOUSEKEEP_MS tick (api_wait_locked()), so this is one or
	 * two periods at most.
	 *
	 * Only when a slot may have gone by: sec_pay_valid is false when the
	 * last post built nothing on a keyed channel (or the channel was not
	 * keyed then), and the scheduler callback clears it when a keyed
	 * master's slot is missed or denied, since that master too waits for
	 * the pump. So a master transmitting normally pays one field compare
	 * per slot here, not a clock read.
	 */
	if (!api_ch[ch].sec_pay_valid && radiant_sec_channel_is_secured(ch)) {
		radiant_time_t now = radiant_radio_now();

		while (t != RADIANT_TIME_NEVER && t <= now) {
			(void)radiant_channel_on_slot_missed(ch, now);
			t = radiant_channel_next_slot(ch);
		}
		if (t == RADIANT_TIME_NEVER) {
			return;
		}
	}
#endif
	if (radiant_channel_id_get(ch, &id) != RADIANT_CH_OK) {
		return;
	}

	/*
	 * A master transmits from its first slot with or without host data. Refusing
	 * until written would deadlock hosts, which pace writes off EVENT_TX, so an
	 * unwritten buffer goes out as zeros.
	 */

	/* 0x0A: slot opener, all other flags clear. Built from fields so
	 * radiant_frame_make() refuses other combinations. */
	memset(&fields, 0, sizeof(fields));
	fields.slot_opener = true;

	/* The host's buffer, or the last transfer packet if one went out since
	 * the host last wrote (see last_tx). Copied under the crit section: the
	 * TX callback writes last_tx from radio context. Never the repeat with
	 * CONFIG_RADIANT_MASTER_BROADCAST_REPLACES_REPEAT: an Equipment
	 * Component's last burst packet is a tag, not a page (ruling 75). */
	{
		unsigned int key = radiant_event_crit_enter();

		memcpy(pay, (api_ch[ch].last_tx_newer &&
			     !IS_ENABLED(CONFIG_RADIANT_MASTER_BROADCAST_REPLACES_REPEAT)) ?
			    api_ch[ch].last_tx : api_ch[ch].bcast, sizeof(pay));
		api_ch[ch].bcast_gen_tx = api_ch[ch].bcast_gen;
		radiant_event_crit_exit(key);
	}

#if defined(CONFIG_RADIANT_SEC)
	/*
	 * TX hook, under api_lock, just before the frame is built (the TX body is DMA'd
	 * when armed, so this is the latest correct point). Transform into a copy:
	 * bcast's readback must stay the host's plaintext, and must not be re-encrypted
	 * on each retransmission.
	 *
	 * The transform runs on the local copy, and sec_pay only ever takes a
	 * finished ciphertext, under the crit section with its flag. The ack
	 * payload path (api_xfer_broadcast(), the radio interrupt) sends sec_pay
	 * whenever sec_pay_valid is set, and the previous slot left it set:
	 * copying the plaintext into sec_pay before clearing the flag acked an
	 * inbound message landing in between with the host's plaintext, and one
	 * landing mid-copy with half of each (review 2026-11-14, item 3).
	 *
	 * The counter derives from the slot instant t, so a re-post of the same
	 * slot gets the same bytes.
	 */
	{
		int          rc = radiant_sec_tx_transform(ch, pay,
							   (uint8_t)sizeof(pay),
							   (uint64_t)t);
		bool         secured = radiant_sec_channel_is_secured(ch);
		unsigned int key;

#if defined(CONFIG_ZTEST)
		radiant_ant_test_master_tx_seam(ch);
#endif
		key = radiant_event_crit_enter();
		if (rc == RADIANT_SEC_OK) {
			memcpy(api_ch[ch].sec_pay, pay,
			       sizeof(api_ch[ch].sec_pay));
			api_ch[ch].sec_pay_valid = secured;
		} else {
			api_ch[ch].sec_pay_valid = false;
		}
		radiant_event_crit_exit(key);
		if (rc != RADIANT_SEC_OK) {
			/* Transmit nothing rather than send in the clear: a
			 * channel the host believes is protected must not fail
			 * open. */
			return;
		}
	}
#endif
	if (radiant_frame_make(&f, &id, &fields, pay,
			   RADIANT_FRAME_PAYLOAD_STD) != RADIANT_FRAME_OK) {
		return;
	}
	if (radiant_frame_encode(RADIANT_FRAME_CFG_TRACKING, api_net_addr_for(ch), &f,
			     &w) != RADIANT_FRAME_OK) {
		return;
	}
	if ((size_t)w.body_len > sizeof(api_ch[ch].tx_body)) {
		return;
	}

	/* Per-channel buffer: the HAL DMAs from it until the completion callback. */
#if defined(CONFIG_RADIANT_MASTER_BROADCAST_REPLACES_REPEAT)
	/* Not the buffer of the request this one may replace: that one can be
	 * staged with the backend until the replacement drops it. */
	body = api_ch[ch].tx_body_alt_next ? api_ch[ch].tx_body_alt
					   : api_ch[ch].tx_body;
	api_ch[ch].tx_body_alt_next = !api_ch[ch].tx_body_alt_next;
	memcpy(body, w.body, w.body_len);
#else
	memcpy(api_ch[ch].tx_body, w.body, w.body_len);
#endif
	api_ch[ch].tx_body_len = w.body_len;

	memset(&req, 0, sizeof(req));
	req.fmt = radiant_frame_format(RADIANT_FRAME_CFG_TRACKING);
	req.rf_index = api_rf_of(ch);
	req.power = api_power_of(ch);
	/* The address radiant_frame_encode() just derived, not re-derived. */
	if (w.addr_len > sizeof(req.addr)) {
		return;
	}
	memcpy(req.addr, w.addr, w.addr_len);
	req.addr_len = w.addr_len;
#if defined(CONFIG_RADIANT_MASTER_BROADCAST_REPLACES_REPEAT)
	req.body = body;
#else
	req.body = api_ch[ch].tx_body;
#endif
	req.body_len = api_ch[ch].tx_body_len;
	req.t_sync_at = t;
	/* Only a listening master needs the reserve: MASTER_TX_ONLY arms no turnaround. */
	req.follow_on_us = api_master_listens(ch) ? API_FOLLOW_ON_MASTER_TX_US
						  : 0u;

#if defined(CONFIG_RADIANT_ANT_TX_SENT_HOOK)
	uint8_t air_was[sizeof(api_ch[ch].air)];

	/* Before the post: the slot may run as soon as it is accepted. A refused
	 * post leaves the request booked before it, and its payload. */
	memcpy(air_was, api_ch[ch].air, sizeof(air_was));
	memcpy(api_ch[ch].air, pay, sizeof(api_ch[ch].air));
#endif
	if (radiant_sched_request_tx(ch, &req) != RADIANT_RADIO_OK_RC) {
#if defined(CONFIG_RADIANT_ANT_TX_SENT_HOOK)
		memcpy(api_ch[ch].air, air_was, sizeof(air_was));
#endif
		api_bind_rejected(ch);
		return;
	}
	api_bind_accepted(ch, API_SLOT_MASTER_TX);
}

#if defined(CONFIG_RADIANT_MASTER_BROADCAST_REPLACES_REPEAT) ||                                    \
	defined(CONFIG_RADIANT_MASTER_LATE_WRITE)
/*
 * How far ahead a booked slot must still be for a host write to replace it,
 * on top of the backend's arm lead. Covers the re-arm a replacement of an
 * armed slot needs, and a booking backend's own arm (the MPSL gate stages a
 * booked transmit only the in-grant lead plus RADIANT_SCHED_BOOK_ARM_US
 * before it), so on that backend a replaced slot was never armed. A write
 * later than this leaves the slot as booked: it carries the host's previous
 * page (api_post_master_tx()), and the new one goes in the slot after.
 */
#define API_BCAST_REPLACE_MARGIN_US 3000u

/*
 * Owner ruling 75: a host write after a transfer goes out in the slot the
 * core booked when the transfer ended, not one period later. From
 * radiant_ant_broadcast_message_tx() under api_lock, with the write already
 * in bcast and last_tx_newer cleared; was_after_xfer is last_tx_newer as it
 * stood before the write. Only the slot after a transfer is re-booked, and
 * every other write keeps its timing.
 *
 * CONFIG_RADIANT_MASTER_LATE_WRITE is for those others: the slot after a
 * broadcast is booked as the reply window closes, 2.4 ms after the frame, and
 * a host that answers EVENT_TX later than that still gets it. The slot after a
 * transfer then keeps the repeat of Rev 5.1 p.109.
 *
 * The post replaces the scheduler's request for the same instant
 * (radiant_sched_request_tx() drops the booked one, aborting it if armed)
 * from a body buffer the booked request does not use. (With LATE_WRITE alone
 * there is one buffer, written again: `lead` keeps this clear of any backend's
 * reading it.) Under the crit
 * section, so the radio cannot run the booked slot between the checks and
 * the post. Not on a secured channel: its payload is encrypted under the
 * slot's counter, and a second plaintext under one counter must never go
 * out.
 */
static void api_bcast_replace_booked(uint8_t ch, bool was_after_xfer)
{
	const struct radiant_radio_caps *caps = radiant_radio_caps_get();
	radiant_time_t                   lead = API_BCAST_REPLACE_MARGIN_US;
	radiant_time_t                   t;
	unsigned int                     key;

	if (!(was_after_xfer ? IS_ENABLED(CONFIG_RADIANT_MASTER_BROADCAST_REPLACES_REPEAT)
			     : IS_ENABLED(CONFIG_RADIANT_MASTER_LATE_WRITE)) ||
	    !radiant_channel_is_master(ch) ||
	    radiant_sec_channel_is_secured(ch)) {
		return;
	}
	if (caps != NULL) {
		lead += (radiant_time_t)caps->min_arm_lead_us;
	}

	key = radiant_event_crit_enter();
	t = radiant_channel_next_slot(ch);
	if (radiant_channel_state_get(ch) == RADIANT_CH_STATE_TRACKING &&
	    radiant_sched_pending(ch) &&
	    api_ch[ch].slot_kind == (uint8_t)API_SLOT_MASTER_TX &&
	    radiant_transfer_is_idle(&api_xfer[ch]) &&
	    t != RADIANT_TIME_NEVER && t > radiant_radio_now() + lead) {
		api_post_master_tx(ch);
	}
	radiant_event_crit_exit(key);
}
#endif

/* One scheduling pass, from thread context: post everything, then tick once.
 * Callers hold api_lock. */
static void api_pump_locked(void)
{
	radiant_time_t now;
	uint8_t    ch;

	if (!api_inited) {
		return;
	}

	now = radiant_radio_now();

	/* First, so a carrier that has just acquired gets its first tracked
	 * window in this same pass (the loop below sees its slot free). */
	api_search_cut_locked();

	/* Apply a deferred network-0 key once no sweep chunk is in flight. The
	 * re-init orphans nothing with no carrier; dropped members rejoin below. */
	if (api_search_reinit_pending &&
	    api_search_slot == RADIANT_SCHED_CH_NONE) {
		struct radiant_search_cfg scfg;

		api_search_cfg_build(&scfg);
		(void)radiant_search_init(&api_search, &scfg, &api_search_cbs,
				      NULL);
		api_search_reinit_pending = false;
		api_stats.search_reinits++;
	}

	for (ch = 0u; ch < API_CHANNELS; ch++) {
		enum radiant_channel_state st = radiant_channel_state_get(ch);
		bool searching = radiant_search_is_searching(&api_search, ch);

		/* Keep the sweep's membership in step with the state machine. A
		 * channel that fell back to SEARCHING rejoins here, steered at once
		 * and then revisited with backoff (RADIANT_SEARCH_REVISIT_FIRST). */
		if (st == RADIANT_CH_STATE_SEARCHING) {
			if (!searching) {
				api_search_begin(ch, now);
			}
		} else if (searching) {
			/* api_search_slot is left alone: the window in flight keeps
			 * serving other searching channels until its own completion
			 * releases it. Clearing it here would start a second live sweep. */
			(void)radiant_search_end(&api_search, ch);
		}

		if (radiant_sched_pending(ch)) {
			continue;
		}
		/* The transfer engine arms through the same slot, with the tighter
		 * deadline (1.55 ms against a 250 ms period). */
		if (radiant_transfer_busy(&api_xfer[ch])) {
			continue;
		}

		if (st != RADIANT_CH_STATE_TRACKING) {
			continue;
		}
		if (radiant_channel_is_master(ch)) {
			api_post_master_tx(ch);
		} else {
			api_post_track_rx(ch);
		}
	}

	api_post_search_window(now);

	/* The one commit. An arm refused here completes synchronously; see api_arming. */
	api_arming = true;
	(void)radiant_sched_tick();
	api_arming = false;
	api_stats.pumps++;
}

/* ---------------------------------------------------------------------------
 * The scheduler's calls back into us. Usually radio interrupt context;
 * synchronous arm failures/cancellation can also complete in thread context
 * under the scheduler critical section (see api_sched_done).
 * ---------------------------------------------------------------------------
 */

/* Resolves the CRC-repair and profile-sanity switches once, at radiant_ant_init(). */
static void api_crc_repair_setup(void)
{
	const struct radiant_radio_caps *caps = radiant_radio_caps_get();

	api_crc_repair_on = false;

#if defined(CONFIG_RADIANT_CRC_REPAIR)
	if (caps == NULL || !caps->has_rx_crc) {
		LOG_WRN("CRC repair is enabled but this backend reports no "
			"received CRC; the feature is inert");
		return;
	}
	if (!radiant_crc_repair_init()) {
		/* Single-bit errors sharing a syndrome should not occur for this
		 * CRC on a frame this short. If they do, repair is unsafe. */
		LOG_ERR("CRC repair table is not a bijection; repair disabled");
		return;
	}
	api_crc_repair_on = true;
	LOG_INF("CRC repair: on, tracked windows only");

#if defined(CONFIG_RADIANT_PROFILE_SANITY)
	api_profile_sanity_on = true;
	LOG_INF("CRC repair: profile sanity on (bpwr>%uW, hr>%ubpm dropped)",
		(unsigned)RADIANT_PROFILE_SANITY_BPWR_MAX_WATTS,
		(unsigned)RADIANT_PROFILE_SANITY_HR_MAX_BPM);
#endif
#else
	(void)caps;
#endif
}

#if defined(CONFIG_RADIANT_DIAG_CRC_BITS)
/* Which bit each delivered repair flipped: 0xF7 page 12 fields 5-7
 * (radiant_diag.h). Saturating; not atomic, like every diag counter.
 * Lanes stop one short of all-ones so a full field never reads as
 * RADIANT_DIAG_NOT_MEASURED (0xFFFFFFFF). */
#define API_CRC_BITS_MAX8  (UINT8_MAX - 1u)
#define API_CRC_BITS_MAX16 (UINT16_MAX - 1u)
static struct {
	uint16_t rx1;     /* received 1 where 0 was sent */
	uint16_t rx0;     /* received 0 where 1 was sent */
	uint8_t  syn[8];  /* in-CRC repairs by syndrome bit pair {0,1}..{14,15} */
} api_crc_bits;

static void api_crc_bits_note(const struct radiant_rx_event *evt,
			      const struct radiant_frame_wire *w)
{
	/* w holds the repaired body. Its CRC equals the received one when the
	 * repair was in the body; otherwise the syndrome is the one CRC bit. */
	uint16_t c = radiant_crc16(RADIANT_CRC_INIT, w->addr, w->addr_len);
	uint16_t syn;
	bool     rx1 = false;
	uint16_t k;

	c = radiant_crc16(c, w->body, w->body_len);
	syn = (uint16_t)((uint16_t)evt->crc_rx ^ c);
	if (syn != 0u) {
		uint8_t *p = &api_crc_bits.syn[(31u - (uint32_t)__builtin_clz(syn)) / 2u];

		rx1 = (((uint16_t)evt->crc_rx & syn) != 0u);
		if (*p < API_CRC_BITS_MAX8) {
			(*p)++;
		}
	} else {
		for (k = 0u; k < w->body_len; k++) {
			uint8_t d = (uint8_t)(evt->body[k] ^ w->body[k]);

			if (d != 0u) {
				rx1 = ((evt->body[k] & d) != 0u);
				break;
			}
		}
	}
	if (rx1 && api_crc_bits.rx1 < API_CRC_BITS_MAX16) {
		api_crc_bits.rx1++;
	} else if (!rx1 && api_crc_bits.rx0 < API_CRC_BITS_MAX16) {
		api_crc_bits.rx0++;
	}
}
#endif

/*
 * One frame heard in a tracked window (or a master's turnaround). Returns
 * whether it counts as this channel's own sensor heard, which is what
 * slot_heard records: a clean frame that decodes to a known message kind, or a
 * repair that was accepted. False for a repair that failed or was refuted, for
 * a clean frame whose transmission type names another sensor, and for a clean
 * frame that does not decode or decodes to RADIANT_MSG_UNKNOWN (a control byte
 * never transmitted): a matching address and a valid CRC do not make a frame
 * this sensor's. api_sched_rx() puts back what the window had before such a
 * frame, so an earlier valid frame in the same window still counts. Three
 * internal failures still return !crc_failed, as before: no channel ID, a body
 * the HAL handed over empty or oversized, and an address that cannot be
 * rebuilt. None of them says anything about the frame.
 */
static bool api_tracked_frame(uint8_t ch, const struct radiant_rx_event *evt,
			      bool crc_failed)
{
	struct radiant_channel_id id;
	struct radiant_frame_wire w;
	struct radiant_frame      f;
	struct radiant_rx_event   repaired;
#if defined(CONFIG_RADIANT_DIAG_CRC_BITS)
	const struct radiant_rx_event *heard = evt; /* as received, for the bit diag */
#endif
	enum radiant_msg_type     mt;
	enum api_shared_dest      shared;
	int                   n;
	int                   rc;

	api_stats.rx_tracked_frames++;

	if (radiant_channel_id_get(ch, &id) != RADIANT_CH_OK) {
		return !crc_failed;
	}
	if (evt->body == NULL || evt->body_len == 0u ||
	    (size_t)evt->body_len > sizeof(w.body)) {
		return !crc_failed;
	}

	/* Matched address bytes never reach RAM, so the address half is
 * regenerated from the ID this window filtered on. Status OK implies a
 * verified CRC. */
	memset(&w, 0, sizeof(w));
	n = radiant_frame_addr(RADIANT_FRAME_CFG_TRACKING, api_net_addr_for(ch), &id,
			   w.addr, sizeof(w.addr));
	if (n < 0) {
		return !crc_failed;
	}
	w.addr_len = (uint8_t)n;
	memcpy(w.body, evt->body, evt->body_len);
	w.body_len = evt->body_len;

	/* Repair runs here, where address and body are both present (the CRC covers both). */
	if (crc_failed) {
#if defined(CONFIG_RADIANT_CRC_REPAIR)
		rc = radiant_crc_repair(RADIANT_FRAME_CFG_TRACKING, w.addr,
					w.addr_len, w.body, w.body_len,
					evt->crc_rx);
		if (rc != RADIANT_CRC_REPAIR_BODY &&
		    rc != RADIANT_CRC_REPAIR_IN_CRC) {
			api_stats.crc_unrepairable++;
			LOG_DBG("crc repair ch=%u rc=%d", (unsigned)ch, rc);
			return false;
		}
#else
		/* Unreachable: api_crc_repair_on stays false without the feature,
		 * so api_sched_rx() never offers a failed frame. Compiled out so
		 * the 960 B syndrome table is not linked into images that never
		 * build it. */
		return false;
#endif
	}

	if (radiant_frame_decode(RADIANT_FRAME_CFG_TRACKING, &w, RADIANT_FRAME_TRUSTED_CRC,
			     &f) != RADIANT_FRAME_OK) {
		if (crc_failed) {
			/* A mis-repair in the control byte is usually rejected here by an
			 * existing check. Counted separately. */
			api_stats.crc_repair_refuted++;
		} else {
			api_stats.rx_undecoded++;
		}
		return false;
	}

	/* Repaired frames are broadcasts only: acknowledged or burst data would
	 * be ACKed on air from a possible mis-repair. A repaired frame never
	 * makes this node transmit. */
	if (crc_failed &&
	    radiant_frame_msg_type(f.ctrl_byte) != RADIANT_MSG_BROADCAST) {
		api_stats.crc_repair_refuted++;
		return false;
	}

	/*
	 * Byte 0 of a tracked body is the transmission type, which the address match
	 * (device number and type only) cannot prove. ANT+ carries device-number
	 * bits 16-19 in its upper nibble, so a frame whose byte 0 differs from the
	 * channel's configured or acquired type is another sensor sharing the low
	 * 16 bits and the device type: dropped here, before it re-anchors the slot,
	 * is ACKed, or reaches the host under this channel's ID. A real ANT
	 * receiver matches the whole channel ID, and search already filters the
	 * type at acquisition (radiant_search.c id_match()); this closes tracking.
	 * Every participant of a channel, shared channels and slave replies
	 * included, transmits the one channel ID (TODO.md, Hardening, has the
	 * assessment). On a repaired frame the mismatch is a mis-repair instead,
	 * and keeps its own counter. A wildcard type (0) checks nothing.
	 */
	if (id.trans_type != 0u &&
	    f.payload_len > 0u && w.body[0] != id.trans_type) {
		if (crc_failed) {
			api_stats.crc_repair_refuted++;
			LOG_DBG("crc repair ch=%u refuted: ttype %u != %u",
				(unsigned)ch, (unsigned)w.body[0],
				(unsigned)id.trans_type);
		} else {
			api_stats.rx_ttype_mismatch++;
			LOG_DBG("rx ch=%u dropped: ttype %u != %u", (unsigned)ch,
				(unsigned)w.body[0], (unsigned)id.trans_type);
		}
		return false;
	}

	/*
	 * The only check reading the payload: radiant_profile_sanity.c rejects power
	 * or heart rate that is physically impossible. Repaired frames only; a clean
	 * implausible frame is a fact about the sensor and is never dropped.
	 */
	if (crc_failed && api_profile_sanity_on &&
	    radiant_profile_sanity_implausible(id.device_type, f.payload,
						f.payload_len)) {
		api_stats.crc_repair_implausible++;
		LOG_DBG("crc repair ch=%u refuted: implausible payload for "
			"device type %u", (unsigned)ch,
			(unsigned)(id.device_type & RADIANT_DEVICE_TYPE_MASK));
		return false;
	}

#if defined(CONFIG_RADIANT_CRC_REPAIR)
	/*
	 * And it must agree with what this channel's clean frames held still.
	 * Three wrong bits can look like one, in any payload bit or in the CRC,
	 * and no check above sees most of them. Only clean broadcasts are
	 * learned from: a wrong repair must not vouch for the next one.
	 */
	if (crc_failed) {
		if (!radiant_crc_repair_agrees(&api_repair_hist, ch, f.payload,
					       f.payload_len)) {
			api_stats.crc_repair_unproven++;
			LOG_DBG("crc repair ch=%u refused: page 0x%02X does not "
				"agree with its history", (unsigned)ch,
				(unsigned)f.payload[0]);
			return false;
		}
	} else if (api_crc_repair_on &&
		   radiant_frame_msg_type(f.ctrl_byte) == RADIANT_MSG_BROADCAST) {
		radiant_crc_repair_note(&api_repair_hist, ch, f.payload,
					f.payload_len);
	}
#endif

	if (crc_failed) {
		/*
		 * The repair is accepted, so from here on this is a good frame. The
		 * HAL event still says CRC_FAIL, and radiant_event_post_rx() rejects
		 * every CRC_FAIL as its last gate before the host, so posting it
		 * as-is lost every repaired frame (and, the slot being heard, raised
		 * no RX_FAIL either: archive/benchmarks/2026-11-18-power-g1-diag).
		 * Post a copy that carries the repaired body and an OK status, as
		 * radiant_sec_deliver() builds its own OK event. crc_failed stays
		 * true below, so the frame still opens no pending command's slot.
		 */
		repaired = *evt;
		repaired.status = RADIANT_RADIO_STATUS_OK;
		repaired.body = w.body;
		repaired.has_crc_rx = false; /* the HAL contract for an OK event */
		repaired.crc_rx = 0u;
		evt = &repaired;
	}

	/*
	 * A slave re-anchors its slot clock on the master's slot opener, and on
	 * nothing else. A slave reply (0x02) or an ACK heard in the window sits
	 * 2.19 ms into the period, an in-slot burst packet a burst step past it:
	 * anchoring there walks the grid off the master's, and the next windows
	 * miss. Skipping the anchor costs little: a missed anchor only extrapolates
	 * one period, while a wrong one moves the grid. The window still counts as
	 * heard, since a reply or ACK proves the master transmitted that period:
	 * slot_heard (api_sched_rx()), and on_heard_unanchored() retires the miss
	 * and denial counts as on_slot() would, so misses with heard windows
	 * between them do not add up to RX_FAIL_GO_TO_SEARCH. Repaired frames are
	 * broadcasts only (0x0A, an opener), so they re-anchor as before. A
	 * retried burst packet 0 keeps the opener bit and re-anchors too, a burst
	 * step late (radiant_ctrl_is_slot_opener(), known gap). A master never
	 * re-anchors here: it owns the slot grid, and the frame it hears is a
	 * slave's reply.
	 *
	 * A heard window does not advance the clock by itself (only on_slot() and
	 * the miss paths do), so the extrapolation is explicit: the frame came
	 * from this window's slot, t_next <= t_sync + guard, and the catch-up steps
	 * whole periods past that instant - one, keeping the master's phase and
	 * charging the guard only (the retired misses move to the skip count, so
	 * the guard stays as wide). Without it the next window is posted at the
	 * slot already gone, runs empty, and counts a miss.
	 *
	 * A control byte no stack transmits (RADIANT_MSG_UNKNOWN: 0x2A, 0x4A,
	 * 0x6A and the rest) is neither heard nor an anchor: it returns before
	 * both, and the window keeps what it had. The opener test is
	 * radiant_ctrl_is_master_opener(), the slot bit with a master's kind.
	 */
	mt = radiant_frame_msg_type(f.ctrl_byte);
	if (mt == RADIANT_MSG_UNKNOWN) {
		api_stats.rx_undecoded++;
		return false;
	}
	if (!radiant_channel_is_master(ch)) {
		if (radiant_ctrl_is_master_opener(f.ctrl_byte)) {
			radiant_channel_on_slot(ch, evt->t_sync);
#if defined(CONFIG_RADIANT_SEARCH_MULTI_ADDR)
			radiant_search_seen_note_addr(&api_search, &id, evt->t_sync,
						      api_rf_of(ch),
						      api_net_addr_for(ch));
#else
			radiant_search_seen_note_rf(&api_search, &id, evt->t_sync,
						    api_rf_of(ch));
#endif
		} else {
			radiant_channel_on_heard_unanchored(
				ch, evt->t_sync +
					    (radiant_time_t)radiant_channel_guard_us(ch) +
					    1u);
		}
	}

	LOG_DBG("frame ch=%u kind=%u ctrl=0x%02X mt=%d xfer=%d reply=0x%02X bc=%u",
		(unsigned)ch, (unsigned)api_ch[ch].slot_kind,
		(unsigned)f.ctrl_byte, (int)mt,
		(int)radiant_transfer_state(&api_xfer[ch]),
		(unsigned)radiant_transfer_reply_ctrl(f.ctrl_byte),
		(unsigned)api_ch[ch].bcast_valid);
	switch (mt) {
	case RADIANT_MSG_BROADCAST:
		/* The master listens now: a transfer's packet 0 that waits for
		 * its frame goes, from this window's completion. Not from a
		 * repaired frame, as a held command does not. On a secured
		 * channel the frame is not verified yet, but it moves nothing
		 * the slot clock above has not taken from it, and packet 0 goes
		 * in this slot heard or not. */
		if (!crc_failed && radiant_ctrl_is_slot_opener(f.ctrl_byte)) {
			radiant_transfer_slot_heard(&api_xfer[ch],
				evt->t_sync + RADIANT_TRANSFER_SLOT_REPLY_US);
		}
		/* A shared slave's frame for another slave is synced on and goes
		 * no further (sec 5.6): ahead of the policy guard, which would
		 * otherwise hold it and deliver it later, unfiltered. */
		shared = api_shared_to(ch, f.payload, f.payload_len, w.body[0]);
		if (shared == API_SHARED_OTHER) {
			api_stats.shared_rx_other++;
			break;
		}
#if defined(CONFIG_RADIANT_SEC)
		/*
		 * RX policy guard: classification only, no crypto, so it is safe in ISR context.
		 * XOR, CMAC and verdict run later in radiant_sec_pump(), which keeps ordering.
		 */
		{
			int sec = radiant_sec_rx_ingest(ch, f.payload,
							f.payload_len, true,
							(uint64_t)evt->t_sync);

			if (sec != RADIANT_SEC_RX_PLAIN) {
				break;
			}
		}
#endif
		/* After the policy guard, so a frame it defers or drops never
		 * opens a pending command's slot. Only a master's frame opens
		 * one: another slave's 0x02 reply in a widened window does not.
		 * On a shared slave, only a master frame with its own address
		 * (api_shared_to()). */
		if (crc_failed || radiant_channel_is_master(ch) ||
		    !radiant_ctrl_is_slot_opener(f.ctrl_byte) ||
		    !api_shared_may_reply(shared)) {
			/* nothing to send from this frame */
		} else if (api_ch[ch].ack_pending) {
			api_ack_pending_send(ch, evt->t_sync);
		} else if (api_ch[ch].bcast_pending) {
			api_post_slave_bcast(ch, evt->t_sync);
		}
		/* crc_repaired means repaired AND delivered: counted only once the
		 * host queue took the frame, so a repair the policy guard held or
		 * dropped, or a full queue refused, is not counted. Only broadcasts
		 * reach here repaired (the others are refuted above). */
		if (api_post_rx(ch, (uint8_t)RADIANT_WIRE_MESG_BROADCAST_DATA_ID, &id, evt,
				f.payload, f.payload_len, 0u, false) &&
		    crc_failed) {
			api_stats.crc_repaired++;
#if defined(CONFIG_RADIANT_DIAG_CRC_BITS)
			api_crc_bits_note(heard, &w);
#endif
		}
		break;
	case RADIANT_MSG_BURST_DATA:
	case RADIANT_MSG_BURST_LAST:
#if defined(CONFIG_RADIANT_SEC)
		/*
		 * D15: this switch also decodes acknowledged data and bursts. Without this
		 * check an injector could send a secured-range page as acknowledged data
		 * and skip the MAC. Secured-range pages are dropped here.
		 */
		if (radiant_sec_rx_ingest(ch, f.payload, f.payload_len, false,
					  (uint64_t)evt->t_sync) ==
		    RADIANT_SEC_RX_DROP) {
			LOG_DBG("sec ch=%u dropped non-broadcast page 0x%02X",
				(unsigned)ch, (unsigned)f.payload[0]);
			break;
		}
#endif
		/* radiant_transfer_on_data() arms the ack within 1.55 ms, before the
		 * payload goes up. The host message is posted from api_xfer_rx_data(). */
		if (!api_shared_exchange(ch, &f, w.body[0]) ||
		    !api_answer_wanted(ch, &f)) {
			break;
		}
		/* Kept out of the LOG_DBG argument list: side effects there vanish
		 * in release builds. */
		api_stats.rx_on_data++;
		rc = radiant_transfer_on_data(&api_xfer[ch], &f, evt->t_sync);
		LOG_DBG("on_data rc=%d", rc);
		break;
	case RADIANT_MSG_BURST_ACK:
	case RADIANT_MSG_TRANSFER_ACK:
	case RADIANT_MSG_UNKNOWN:
	default:
		/* An acknowledgement with no transfer behind it, or an unmeasured
		 * flag combination. Not counted in 0xF6: nothing the host awaited
		 * was lost. */
		break;
	}

	return true;
}

static void api_sched_rx(uint8_t ch, uint8_t filter_index,
			 const struct radiant_rx_event *evt, void *user)
{
	bool slot_was_heard;

	(void)user;

	if (!api_ch_valid(ch) || evt == NULL) {
		return;
	}

	api_stats.rx_sched_events++;
	if (api_ch[ch].slot_kind == (uint8_t)API_SLOT_MASTER_RX &&
	    evt->status == RADIANT_RADIO_STATUS_OK) {
		RADIANT_DIAG_INC(mrx_frames);
	}

	if (api_ch[ch].slot_kind == (uint8_t)API_SLOT_SEARCH) {
		/* Use the indexed form: the scheduler has already remapped a merged
		 * window's filter_index to this channel's filters. */
		radiant_search_on_rx_indexed(&api_search, evt, filter_index);
		return;
	}

	if (evt->status != RADIANT_RADIO_STATUS_OK) {
		/*
		 * CRC failures are noise floor (~1.4/s in a quiet room). On a tracked window
		 * with repair on, a matched address means this is the tracked sensor, likely
		 * one bit off, so the checks below mirror the repair module's.
		 */
		if (!api_crc_repair_on || !evt->has_crc_rx) {
			return;
		}
		if (radiant_channel_op_owner(api_ch[ch].op) != (int)ch) {
			/* Same condition as the ownership check below, without LOG_DBG:
			 * this runs on CRC_FAIL events. */
			radiant_ant_health_note(RADIANT_ANT_HEALTH_RX_NOT_OWNER);
			return;
		}
		if (radiant_transfer_busy(&api_xfer[ch])) {
			/* A transfer in flight is arming an ack within a 1.55 ms
			 * turnaround, so it is not offered repaired frames. */
			return;
		}
		if (api_tracked_frame(ch, evt, true)) {
			/* The slot was heard; counting it as a miss would send a working
			 * channel back to search. */
			api_ch[ch].slot_heard = true;
		}
		return;
	}

	/*
	 * Ownership: the event must belong to the request the channel still owns.
	 * evt->op is the HAL's id; radiant_channel.c holds the surrogate minted here.
	 * The transfer engine posts its own requests, and scheduler routing (not the
	 * retired tracking token) establishes ownership of the ACK window.
	 */
	if (radiant_transfer_state(&api_xfer[ch]) == RADIANT_TRANSFER_STATE_WAIT_ACK) {
		api_stats.rx_to_xfer++;
		(void)radiant_transfer_on_rx_event(&api_xfer[ch], evt);
		return;
	}
	/* An inbound burst's continuation window. Its packets must never reach
	 * api_tracked_frame(): that re-anchors a slave's slot clock, and each
	 * burst packet would walk it by 3.11 ms. The one frame handed back is a
	 * broadcast, which ends the burst. */
	if (radiant_transfer_state(&api_xfer[ch]) == RADIANT_TRANSFER_STATE_WAIT_NEXT) {
		enum api_wait_next_rx heard = api_wait_next_classify(ch, evt);

		if (heard == API_WAIT_NEXT_RX_OTHER_TTYPE) {
			/* Another sensor's frame: the burst stays open for
			 * its sender's next packet. */
			api_stats.rx_ttype_mismatch++;
			return;
		}
		if (heard == API_WAIT_NEXT_RX_OTHER_OPENER) {
			/* The master opened a transfer for another slave (or
			 * for all): the burst this slave accepted is over, as
			 * with a broadcast in the window. Not the engine's:
			 * it would take 0xAA for a duplicate of packet 0 and
			 * replay that ACK, or another seq-1 opener for the
			 * next packet. The frame goes on as a tracked one,
			 * where api_shared_exchange() filters it. */
			(void)radiant_transfer_abort(&api_xfer[ch]);
			api_xfer_inbound_ended((void *)(uintptr_t)ch);
			(void)api_tracked_frame(ch, evt, false);
			return;
		}
		api_stats.rx_to_xfer++;
		if (!radiant_transfer_on_rx_event(&api_xfer[ch], evt)) {
			(void)api_tracked_frame(ch, evt, false);
		}
		return;
	}
	if (radiant_channel_op_owner(api_ch[ch].op) != (int)ch) {
		/* Without this, a channel that heard its peer but is dropped
		 * here looks identical to a window never armed. */
		LOG_DBG("rx drop ch=%u not-owner op=%d owner=%d", (unsigned)ch,
			(int)api_ch[ch].op,
			radiant_channel_op_owner(api_ch[ch].op));
		radiant_ant_health_note(RADIANT_ANT_HEALTH_RX_NOT_OWNER);
		return;
	}

	/*
	 * Set before api_tracked_frame(), as it always was, so nothing that frame
	 * posts can see the slot unheard. A frame that turns out to be another
	 * sensor's (api_tracked_frame() false, which returns before anything is
	 * posted) puts back what the window had: a channel whose sensor left but
	 * whose neighbour remains must keep missing and return to search. The
	 * non-idle transfer branch below keeps the unconditional mark and has no
	 * transmission-type check (TODO.md, Hardening).
	 */
	slot_was_heard = api_ch[ch].slot_heard;
	api_ch[ch].slot_heard = true;

	if (radiant_transfer_busy(&api_xfer[ch])) {
		/* A frame routed to a non-idle transfer never reaches
		 * api_tracked_frame(), so a wedged engine looks like silence. */
		LOG_DBG("rx to xfer ch=%u xfer=%d", (unsigned)ch,
			(int)radiant_transfer_state(&api_xfer[ch]));
		api_stats.rx_to_xfer++;
		radiant_transfer_on_rx_event(&api_xfer[ch], evt);
		return;
	}

	if (!api_tracked_frame(ch, evt, false)) {
		api_ch[ch].slot_heard = slot_was_heard;
	}
}

#if defined(CONFIG_RADIANT_ANT_TX_SENT_HOOK)
__weak void radiant_ant_on_broadcast_sent(uint8_t channel, const uint8_t *payload)
{
	ARG_UNUSED(channel);
	ARG_UNUSED(payload);
}
#endif

static void api_sched_tx(uint8_t ch, const struct radiant_tx_event *evt, void *user)
{
	(void)user;

	if (!api_ch_valid(ch) || evt == NULL) {
		return;
	}

	if (radiant_transfer_busy(&api_xfer[ch])) {
		/* EVENT_TRANSFER_TX_START (0x0A): the first packet of a multi-packet
		 * burst. Not raised for acknowledged data, a one-packet burst or a
		 * retry. */
		if (evt->status == RADIANT_RADIO_STATUS_OK &&
		    radiant_transfer_cur_starts_burst(&api_xfer[ch])) {
			(void)radiant_event_post_channel_event(
				ch, (uint8_t)RADIANT_WIRE_EVENT_TRANSFER_TX_START);
		}
		if (radiant_channel_is_master(ch) &&
		    radiant_transfer_state(&api_xfer[ch]) == RADIANT_TRANSFER_STATE_TX_DATA &&
		    evt->status == RADIANT_RADIO_STATUS_OK) {
			const uint8_t *sent =
				radiant_transfer_cur_payload(&api_xfer[ch]);

			/* Only packet 0's first attempt occupies the master's slot:
			 * continuation packets and retries go out between slots. */
			if (radiant_transfer_cur_is_slot(&api_xfer[ch])) {
				radiant_channel_on_slot(ch, evt->t_sync);
			}
			if (sent != NULL) {
				memcpy(api_ch[ch].last_tx, sent,
				       RADIANT_TRANSFER_PKT_BYTES);
				api_ch[ch].last_tx_newer = true;
			}
		}
		radiant_transfer_on_tx_event(&api_xfer[ch], evt);
		return;
	}

	/* A slave's broadcast went out in its master's reply window. Not a slot
	 * of this channel's own (the master's frame already anchored the clock),
	 * so no radiant_channel_on_slot(); the next tracked window is re-posted
	 * from api_sched_done(). */
	if (!radiant_channel_is_master(ch)) {
		if (evt->status == RADIANT_RADIO_STATUS_OK) {
			/* A write that landed after the snapshot is still
			 * pending: it goes out on the next master frame. */
			if (api_ch[ch].bcast_gen_tx == api_ch[ch].bcast_gen) {
				api_ch[ch].bcast_pending = false;
			}
			api_stats.slave_bcast_sent++;
			(void)radiant_event_post_channel_event(ch,
							       (uint8_t)RADIANT_WIRE_EVENT_TX);
		}
		api_ch[ch].track_repost = true;
		return;
	}

	/* Our own broadcast went out. EVENT_TX is the outcome; broadcast is
	 * unacknowledged by design so there's no failure event. */
	api_ch[ch].slot_heard = true;
	if (api_ch[ch].bcast_gen_tx == api_ch[ch].bcast_gen) {
		api_ch[ch].bcast_pending = false;
	}
	radiant_channel_on_slot(ch, evt->t_sync);
	(void)radiant_event_post_channel_event(ch, (uint8_t)RADIANT_WIRE_EVENT_TX);
#if defined(CONFIG_RADIANT_ANT_TX_SENT_HOOK)
	if (evt->status == RADIANT_RADIO_STATUS_OK) {
		radiant_ant_on_broadcast_sent(ch, api_ch[ch].air);
	}
#endif

	/*
	 * The turnaround is requested here but posted from api_sched_done()
	 * (see api_chan::turn_pending) - the H3 fix. Requested here because
	 * this is the only place with the achieved t_sync (hardware ADDRESS-
	 * event capture, needed since the reply is only 2.19 ms away). Posted
	 * from the completion, not here, because posting here would reuse the
	 * slot the scheduler still holds in flight and silently eat this same
	 * transmit's done(); the completion is the same interrupt, one callback
	 * later, with no extra tick or jitter. api_master_listens() is asked
	 * here for the same answer either way, but the TRACKING check moves to
	 * the post, after radiant_channel_on_terminal() has run.
	 */
	if (api_master_listens(ch)) {
		api_ch[ch].turn_pending = true;
		api_ch[ch].turn_t_sync = evt->t_sync;
	}
}

/*
 * The scheduler consumed a request. Feed the transfer engine the terminal event
 * it is waiting for, because the scheduler swallowed the HAL's.
 */
#if defined(CONFIG_RADIANT_SCHED_DIAG)
static void api_feed_xfer_terminal_body(uint8_t ch, enum radiant_radio_status st);

/* Names the sub-reason of a FAIL_RADIO the terminal ends in (api_sd). Saved
 * and restored: the engine's done() can reach a nested feed. */
static void api_feed_xfer_terminal(uint8_t ch, enum radiant_radio_status st)
{
	const uint8_t prev_ch = api_sd.feed_ch;
	const uint8_t prev_sub = api_sd.feed_sub;

	api_sd.feed_ch = ch;
	if (api_sd.watchdog) {
		api_sd.feed_sub = (uint8_t)RADIANT_SCHED_DIAG_SUB_WATCHDOG;
	} else if (radiant_transfer_state(&api_xfer[ch]) ==
		   RADIANT_TRANSFER_STATE_WAIT_ACK) {
		api_sd.feed_sub = (uint8_t)RADIANT_SCHED_DIAG_SUB_ACKWIN;
	} else {
		api_sd.feed_sub = (uint8_t)RADIANT_SCHED_DIAG_SUB_TX;
	}
	api_sd.watchdog = false;
	api_feed_xfer_terminal_body(ch, st);
	api_sd.feed_ch = prev_ch;
	api_sd.feed_sub = prev_sub;
}

static void api_feed_xfer_terminal_body(uint8_t ch, enum radiant_radio_status st)
#else
static void api_feed_xfer_terminal(uint8_t ch, enum radiant_radio_status st)
#endif
{
	switch (radiant_transfer_state(&api_xfer[ch])) {
	case RADIANT_TRANSFER_STATE_TX_DATA:
	case RADIANT_TRANSFER_STATE_TX_REPLY:
	case RADIANT_TRANSFER_STATE_ABORTING: {
		struct radiant_tx_event e;

		memset(&e, 0, sizeof(e));
		e.op = RADIANT_TRANSFER_OP_EXTERNAL;
		e.status = st;
		/*
		 * The HAL's value for a transmit that did not go out is the t_sync it
		 * was armed for, but the scheduler's completion carries only the
		 * outcome, not the request, so it is not known here. now() stands in.
		 * Harmless: t_sync is meaningful only on OK, this path never carries
		 * an OK (an OK transmit reaches the engine through api_sched_tx()),
		 * and the engine anchors a failed transmit on its own in_ack_at.
		 */
		e.t_sync = radiant_radio_now();
		e.t_sync_exact = false;
		radiant_transfer_on_tx_event(&api_xfer[ch], &e);
		break;
	}
	case RADIANT_TRANSFER_STATE_WAIT_ACK:
	case RADIANT_TRANSFER_STATE_WAIT_NEXT: {
		struct radiant_rx_event e;

		memset(&e, 0, sizeof(e));
		e.op = RADIANT_TRANSFER_OP_EXTERNAL;
		/* An empty window is TIMEOUT: the engine retries a burst packet (Rev
		 * 5.1 sec 5.4.3) and otherwise fails with FAIL_NO_ACK. In WAIT_NEXT,
		 * TIMEOUT repeats our acknowledgement, or ends the burst after LAST;
		 * any other status ends it. */
		e.status = st;
		e.t_sync = radiant_radio_now();
		(void)radiant_transfer_on_rx_event(&api_xfer[ch], &e);
		break;
	}
	case RADIANT_TRANSFER_STATE_IDLE:
	case RADIANT_TRANSFER_STATE_WAIT_BLOCK:
	default:
		break;
	}
}

/*
 * A window was armed with the bounds it really got. Only the sweep uses this: the
 * scheduler arms scan chunks from pending work this layer cannot see, so the
 * proposed bounds would overcount.
 */
static void api_sched_armed(uint8_t ch, radiant_time_t t_open, radiant_time_t t_close,
			void *user)
{
	(void)user;
	if (!api_ch_valid(ch)) {
		return;
	}
	/*
	 * A tracked window that really got armed owes its successor. Set here, from a
	 * terminal rather than a post, which keeps it bounded. A window that never
	 * armed reaches api_sched_done() as MISSED or DENIED and sets the flag there.
	 */
	if (api_ch[ch].slot_kind == (uint8_t)API_SLOT_TRACK_RX) {
		api_ch[ch].track_repost = true;
	}
	if (api_search_slot != ch ||
	    api_ch[ch].slot_kind != (uint8_t)API_SLOT_SEARCH) {
		return;
	}
	/* RADIANT_SEARCH_OP_EXTERNAL: the scheduler merges channels, so there
	 * is no HAL op id; the module trusts our routing. */
	radiant_search_armed(&api_search, RADIANT_SEARCH_OP_EXTERNAL, t_open, t_close);
}

/* Can run in thread context: pass() may report a missed arm synchronously,
 * under the scheduler critical section. A pending slave command is sent
 * from the frame (api_ack_pending_send()), not from here. */
static void api_sched_done(uint8_t ch, enum radiant_sched_done why, void *user)
{
	enum radiant_radio_status st;
	radiant_time_t            now;
	uint32_t              op;
	bool                  keep_search = false;
	radiant_time_t            packet_0 = RADIANT_TIME_NEVER;

	(void)user;
	if (!api_ch_valid(ch)) {
		return;
	}

	now = radiant_radio_now();
	st = api_done_to_status(why);

	api_stats.sched_dones++;
	if (why == RADIANT_SCHED_DONE_MISSED) {
		api_stats.sched_missed++;
		radiant_ant_health_note(RADIANT_ANT_HEALTH_SCHED_MISSED);
	} else if (why == RADIANT_SCHED_DONE_FAILED) {
		api_stats.sched_failed++;
		radiant_ant_health_note(RADIANT_ANT_HEALTH_SCHED_FAILED);
	} else if (why == RADIANT_SCHED_DONE_DENIED) {
		radiant_ant_health_note(RADIANT_ANT_HEALTH_SCHED_DENIED);
		/* Counted from `why`: api_done_to_status() folds a denial into
		 * FAILED for the transfer engine, so this is the one point the
		 * distinction survives. */
		api_stats.sched_denied++;
	}
#if defined(CONFIG_RADIANT_SCHED_DIAG)
	/* What the lost slot was for, by the same tests, in the same order, as
	 * the branches below: TRACK is exactly the slots counted collided or
	 * denied as tracked windows, XFER the ones fed to the transfer engine. */
	if (why != RADIANT_SCHED_DONE_OK) {
		enum radiant_sched_diag_role role = RADIANT_SCHED_DIAG_ROLE_OTHER;

		if (api_ch[ch].slot_kind == (uint8_t)API_SLOT_SEARCH) {
			role = RADIANT_SCHED_DIAG_ROLE_OTHER;
		} else if (radiant_transfer_busy(&api_xfer[ch]) &&
			   !radiant_sched_pending(ch)) {
			role = RADIANT_SCHED_DIAG_ROLE_XFER;
		} else if (api_ch[ch].slot_kind == (uint8_t)API_SLOT_MASTER_RX) {
			role = RADIANT_SCHED_DIAG_ROLE_OTHER;
		} else if (api_ch[ch].slot_kind == (uint8_t)API_SLOT_MASTER_TX &&
			   !api_ch[ch].slot_heard) {
			role = RADIANT_SCHED_DIAG_ROLE_MTX;
		} else if (api_ch[ch].slot_kind == (uint8_t)API_SLOT_TRACK_RX &&
			   !api_ch[ch].slot_heard) {
			role = RADIANT_SCHED_DIAG_ROLE_TRACK;
		}
		radiant_sched_diag_role(ch, role, why);
	}
#endif
	if (api_ch[ch].slot_kind == (uint8_t)API_SLOT_MASTER_RX) {
		if (why == RADIANT_SCHED_DONE_OK) {
			RADIANT_DIAG_INC(mrx_done_ok);
		} else if (why == RADIANT_SCHED_DONE_MISSED) {
			RADIANT_DIAG_INC(mrx_done_missed);
		} else {
			RADIANT_DIAG_INC(mrx_done_other);
		}
	}

	if (api_ch[ch].slot_kind == (uint8_t)API_SLOT_SEARCH) {
		/*
		 * A scan chunk ended. OK credits the whole chunk; ABORTED (a nearer deadline
		 * took the radio) credits the time actually listened; MISSED, FAILED and
		 * DENIED credit nothing. DENIED credits zero on purpose: under an arbiter the
		 * sweep is the elastic consumer (ADR 0013), and crediting unopened chunks would
		 * advance the address set on a fraction of its real dwell.
		 */
#if defined(CONFIG_RADIANT_SEARCH_PHASE_DIAG)
		phase_diag_chunk(why, now);
#endif
		radiant_search_on_done(&api_search, why == RADIANT_SCHED_DONE_OK,
				   why == RADIANT_SCHED_DONE_ABORTED, now);
		/*
		 * A denied chunk gives zero dwell, but a channel's ACQUIRE deadline keeps
		 * running, so each denial extends it by one housekeeping interval. The
		 * deadline that fires is the channel layer's (radiant_channel_tick()).
		 * The credit is still the tick: a SEARCHING channel keeps the event
		 * thread on the RADIANT_API_HOUSEKEEP_MS wait (api_wait_locked()),
		 * since the sweep's chunks come only from the pump, so one interval
		 * is still what a refused attempt costs in wall clock.
		 */
		if (why == RADIANT_SCHED_DONE_DENIED) {
			radiant_search_note_denied(&api_search,
						RADIANT_API_HOUSEKEEP_MS * 1000u);
			radiant_channel_search_note_denied(
				now, RADIANT_API_HOUSEKEEP_MS * 1000u);
		}
		/*
		 * A continuous request outlives its chunks, so the slot is kept across them.
		 * Dropping it at each chunk end would round-trip every chunk through the
		 * event thread and slow the sweep. Drop it only when the set finishes, since
		 * the filters describe one address set. MISSED and FAILED drop the slot and
		 * let the rate-limited pump decide.
		 */
		if (api_search_slot == ch) {
			/*
			 * DENIED counts as "ran" here, unlike the dwell credit: the scheduler may
			 * keep the request and retry on its own way out. Its EDENIED path ends the
			 * pass on a kept request, so a retry costs one refused arm per pass.
			 */
			bool ran = (why == RADIANT_SCHED_DONE_OK) ||
				   (why == RADIANT_SCHED_DONE_ABORTED) ||
				   (why == RADIANT_SCHED_DONE_DENIED);

			/* The channel state, not only search membership: the
			 * pump syncs membership one pass late, and a channel the
			 * tick has just closed must not get a search op re-bound
			 * after on_terminal() below has raised CHANNEL_CLOSED. */
			if (ran && !radiant_search_set_complete(&api_search) &&
			    radiant_search_is_searching(&api_search, ch) &&
			    radiant_channel_state_get(ch) ==
				    RADIANT_CH_STATE_SEARCHING) {
				/* Re-bound below after the clear: without slot_kind SEARCH the
				 * sweep would stop advancing. */
				keep_search = true;

				/* Lower the ceiling to the remaining budget, or the set's last
				 * chunk overruns it. */
				(void)radiant_sched_rechunk(
					ch,
					radiant_search_dwell_remaining(&api_search));
			} else {
				/* Cancel is silent, so no second done() arrives; the pump posts
				 * the next request. */
				(void)radiant_sched_cancel(ch);
				api_search_slot = RADIANT_SCHED_CH_NONE;
			}
		}
	} else if (radiant_transfer_busy(&api_xfer[ch]) &&
		   !radiant_sched_pending(ch)) {
		/* If the engine has not re-posted, this completion ends its
		 * operation. If it has, the slot holds the new request. */
		api_feed_xfer_terminal(ch, st);
	} else if (api_ch[ch].slot_kind == (uint8_t)API_SLOT_MASTER_RX) {
		/*
		 * A master's turnaround closed. The clock is already anchored by its
		 * transmit, and an empty turnaround is normal, so there is no RX_FAIL.
		 *
		 * The master's next transmit is posted here, from the callback, as a
		 * slave's next window is: the scheduler's pass runs straight after this
		 * callback, and if the master has nothing pending then, the pass may
		 * commit the radio to another channel's transmit up to a period away.
		 * The master's slot, posted later by the event thread's pump, then
		 * expires behind it (2026-12-06 comparison: an 8 Hz master beside three
		 * 4 Hz ones sent 87 % of its slots). The flag routes the post through the
		 * re-post block below, which checks state and leaves a secured master to
		 * the pump. The payload is snapshotted here, at the turnaround's close,
		 * rather than when the pump runs a moment later; a write that lands
		 * after this goes out one period later, as any write after the post
		 * always has (unless CONFIG_RADIANT_MASTER_LATE_WRITE).
		 *
		 * MASTER_TX_ONLY has no turnaround and is not posted from its transmit's
		 * completion: that runs before the event thread delivers EVENT_TX, and
		 * the post copies the payload, so every write would go out one period
		 * late. The pump posts it.
		 *
		 * A secured master is not flagged at all: the re-post block would leave
		 * it to the pump anyway, but would also drop its published ciphertext
		 * (sec_pay_valid, meant for a slot that passed unsent), and an
		 * acknowledgement in the gap before the pump would then be refused.
		 */
		if (!radiant_sec_channel_is_secured(ch)) {
			api_ch[ch].track_repost = true;
		}
	} else if (api_ch[ch].slot_kind == (uint8_t)API_SLOT_MASTER_TX &&
		   !api_ch[ch].slot_heard) {
		/*
		 * A master's slot that did not go out: the clock must move. This trusts that
		 * the binding still describes this request, which is why
		 * api_xfer_superseded() clears the kind when a host transfer takes the slot.
		 * The clock advances from the missed slot, not from now, and a DENIED
		 * transmit gets the same advance, with its own counter.
		 *
		 * A slot our own scheduling skipped (MISSED: it expired behind another
		 * channel's operation; ABORTED: another operation cut it short) is
		 * reported as EVENT_CHANNEL_COLLISION, as the ANT spec gives the blocked
		 * channel and as tracked windows already do (ADR 0024). A DENIED transmit
		 * (another stack held the radio) and a FAILED one (the backend refused
		 * it) stay silent: owner decision, ADR 0024.
		 */
		if (why == RADIANT_SCHED_DONE_DENIED) {
			api_stats.slots_denied++;
			(void)radiant_channel_on_slot_denied(ch, now);
		} else {
			api_stats.slots_missed++;
			(void)radiant_channel_on_slot_missed(ch, now);
			/* Not on a channel that is closing: an abort that ends a
			 * close is no collision. */
			if ((why == RADIANT_SCHED_DONE_MISSED ||
			     why == RADIANT_SCHED_DONE_ABORTED) &&
			    radiant_channel_state_get(ch) ==
				    RADIANT_CH_STATE_TRACKING) {
				(void)radiant_event_post_channel_event(
					ch,
					(uint8_t)RADIANT_WIRE_EVENT_CHANNEL_COLLISION);
			}
		}
		/*
		 * The master owes itself the next slot now, not after the 50 ms pump. The
		 * re-post is bounded: the clock advanced a full period past the dead slot,
		 * so the next slot is strictly later. An arbiter may still refuse it at
		 * once; the scheduler then holds it (RADIANT_SCHED_HELD_RETRY_US).
		 * The flag routes it through the re-post block below, which checks state.
		 */
		api_ch[ch].track_repost = true;
	} else if (api_ch[ch].slot_kind == (uint8_t)API_SLOT_TRACK_RX &&
		   !api_ch[ch].slot_heard) {
		/*
		 * A predicted window ran and heard nothing. The clock advances from the missed
		 * slot, and after eight misses the channel returns to search
		 * (RX_FAIL_GO_TO_SEARCH).
		 * A window that did not run, or did not run to its close, says nothing about
		 * the sensor: the loss is ours. That covers a DENIED window (the arbiter
		 * lent the radio to another protocol stack) and a MISSED or ABORTED one (the
		 * scheduler's own drop: it never armed, it expired behind another channel's
		 * window, or another operation cut it short). All three are collisions
		 * (owner decisions 2026-11-15 and 2026-11-21 for DENIED, ADR 0024): they charge the guard, not the miss counter, and raise
		 * EVENT_CHANNEL_COLLISION in place of RX_FAIL, as Garmin reports it, so a
		 * host's loss accounting closes. Only the counter tells them apart:
		 * slots_denied (another stack) versus slots_collided (our scheduling). Only
		 * a window that ran to its close empty (DONE_OK) counts toward search.
		 * The exception is the slot that takes a run of them past
		 * RADIANT_CHANNEL_DENY_TO_SEARCH: it returns the channel to search and
		 * reports RX_FAIL_GO_TO_SEARCH instead of a collision, never both.
		 */
		if (why == RADIANT_SCHED_DONE_DENIED ||
		    why == RADIANT_SCHED_DONE_MISSED ||
		    why == RADIANT_SCHED_DONE_ABORTED) {
			if (why == RADIANT_SCHED_DONE_DENIED) {
				api_stats.slots_denied++;
			} else {
				api_stats.slots_collided++;
			}
			if (!radiant_channel_on_slot_denied(ch, now)) {
				(void)radiant_event_post_channel_event(
					ch,
					(uint8_t)RADIANT_WIRE_EVENT_CHANNEL_COLLISION);
			} else if (api_ch[ch].in_pkts != 0u) {
				/* Promoted to search (DENY_TO_SEARCH): the
				 * channel layer raised RX_FAIL_GO_TO_SEARCH,
				 * the slot's one event. A half-delivered
				 * inbound burst cannot finish now. */
				api_inbound_failed(ch);
			}
		} else {
			/* A transfer's packet 0 that waits for the frame goes
			 * where it would have put it: read before the miss moves
			 * the clock. */
			packet_0 = radiant_channel_next_slot(ch) +
				   (radiant_time_t)RADIANT_TRANSFER_SLOT_REPLY_US;
			api_stats.slots_missed++;
			if (!radiant_channel_on_slot_missed(ch, now)) {
				(void)radiant_event_post_channel_event(
					ch, (uint8_t)RADIANT_WIRE_EVENT_RX_FAIL);
			} else if (api_ch[ch].in_pkts != 0u) {
				/* Back to search with an inbound burst
				 * half-delivered: it cannot finish now. */
				api_inbound_failed(ch);
			}
		}
		/*
		 * The channel owes itself the next window now. A MISSED or DENIED window may
		 * never have armed, so nothing else re-posts it. The re-post is bounded: the
		 * clock advanced a full period, so the next window is strictly later. The
		 * flag routes it through the repost block below, which checks state.
		 */
		api_ch[ch].track_repost = true;
	}

	/* A transfer's packet 0 that waits for this window's frame goes, if the
	 * master broadcast or was not heard; not if the window never ran, or an
	 * exchange took the slot. From here, not from the frame: a transmit posted
	 * there ends a merged window, and with it another channel's wait for an
	 * acknowledgement. A merged window is shorter than the slot reply's
	 * turnaround (RADIANT_SCHED_MERGE_SPAN_MAX_US), an unmerged one is over with
	 * its frame. */
	if (api_ch[ch].slot_kind == (uint8_t)API_SLOT_TRACK_RX) {
		radiant_transfer_slot(&api_xfer[ch], packet_0);
	}

	op = api_ch[ch].op;
	api_ch[ch].op = 0u;
	api_ch[ch].slot_kind = (uint8_t)API_SLOT_NONE;

	/* Every terminal reaches here, even with no channel: the HAL always
	 * delivers a cancelled operation's terminal. */
	(void)radiant_channel_on_terminal(op, st, now);

	/* Re-bind the sweep with a fresh op id: the scheduler arms the next
	 * chunk on the way out, and that arm needs slot_kind SEARCH. */
	if (keep_search) {
		api_bind_accepted(ch, API_SLOT_SEARCH);
	}

	/*
	 * A listening master's turnaround is posted here, not from api_sched_tx() (which
	 * would reuse the slot still in flight). The flag is cleared before the post and
	 * set only by a transmit that went out, so a refused arm cannot loop. The
	 * TRACKING check runs after the terminal, so a channel just closed gets no turnaround.
	 */
	if (api_ch[ch].turn_pending) {
		radiant_time_t t_sync = api_ch[ch].turn_t_sync;

		api_ch[ch].turn_pending = false;
		if (radiant_channel_state_get(ch) == RADIANT_CH_STATE_TRACKING) {
			api_post_master_rx(ch, t_sync);
		} else {
			RADIANT_DIAG_INC(turn_dropped);
		}
	}

	/*
	 * Keeps a background scan bounded while anything is tracked. The scheduler caps a
	 * scan chunk only for work it can already see, so the tracked window is re-posted
	 * here rather than a moment later from the pump: otherwise a scan is armed with no
	 * end and then preempted straight away. Re-post in both directions, in the same
	 * order as api_pump_locked(), so the two posts never disagree.
	 */
	if (api_ch[ch].track_repost) {
		api_ch[ch].track_repost = false;
		if (radiant_channel_state_get(ch) == RADIANT_CH_STATE_TRACKING &&
		    !radiant_sched_pending(ch) &&
		    !radiant_transfer_busy(&api_xfer[ch])) {
			if (radiant_channel_is_master(ch)) {
				/* A secured master is not re-posted from this callback: the
				 * transform runs the shared AES key schedule, so the pump posts
				 * it in thread context under api_lock. */
				if (!radiant_sec_channel_is_secured(ch)) {
					api_post_master_tx(ch);
				}
#if defined(CONFIG_RADIANT_SEC)
				else {
					/* The slot passed unsent, so nothing is
					 * built for the next one, and the pump's
					 * post skips whatever else has passed by
					 * then (api_post_master_tx()). */
					api_ch[ch].sec_pay_valid = false;
				}
#endif
			} else {
				api_post_track_rx(ch);
			}
		}
	}

	/*
	 * Post nothing else from here: against a backend that refuses every arm, posting
	 * from a radio callback is an unbounded loop. A kept sweep request on DENIED does
	 * not wake the event thread either, or a refused arm would spin the pump forever.
	 * A denied master TX is the exception, since its request was consumed.
	 */
	if (why == RADIANT_SCHED_DONE_DENIED && keep_search) {
		return;
	}

	k_sem_give(&api_event_sem);
}

static const struct radiant_sched_cbs api_sched_cbs = {
	.rx = api_sched_rx,
	.tx = api_sched_tx,
	.armed = api_sched_armed,
	.done = api_sched_done,
};

/* ---------------------------------------------------------------------------
 * The event thread
 * ---------------------------------------------------------------------------
 */

/* Is this a state the radio must finish? Not WAIT_BLOCK: it waits on the
 * host, and terminating it would release a block the bridge still owns. */
static bool api_xfer_awaits_radio(uint8_t ch)
{
	switch (radiant_transfer_state(&api_xfer[ch])) {
	case RADIANT_TRANSFER_STATE_TX_DATA:
	case RADIANT_TRANSFER_STATE_TX_REPLY:
	case RADIANT_TRANSFER_STATE_WAIT_ACK:
	case RADIANT_TRANSFER_STATE_WAIT_NEXT:
	case RADIANT_TRANSFER_STATE_ABORTING:
		return true;
	case RADIANT_TRANSFER_STATE_IDLE:
	case RADIANT_TRANSFER_STATE_WAIT_BLOCK:
	default:
		return false;
	}
}

/*
 * A search is about to time out: end the channel's transfer first, as
 * radiant_ant_channel_close() does, so its one terminal event (and the host's
 * blocks with it) comes before CHANNEL_CLOSED. A host reopens on that, and the
 * open re-initialises the engine. Under api_lock.
 */
static void api_xfer_timeout_end(uint8_t ch)
{
	(void)radiant_transfer_abort(&api_xfer[ch]);
	if (radiant_transfer_state(&api_xfer[ch]) == RADIANT_TRANSFER_STATE_ABORTING) {
		/* Its request is posted but not on the air. The cancel is
		 * silent, so the binding goes too, or the close would wait for
		 * a terminal. */
		(void)radiant_sched_cancel(ch);
		api_bind_rejected(ch);
		api_feed_xfer_terminal(ch, RADIANT_RADIO_STATUS_ABORTED);
	}
}

/*
 * Recovery watchdogs, run under api_lock. They should never fire on a healthy link.
 * They cover silent, permanent failures: a transfer with no completion coming, or an
 * acknowledgement that never got its opener.
 */
static void api_watchdogs_locked(radiant_time_t now)
{
	const radiant_time_t limit =
		(radiant_time_t)RADIANT_API_XFER_WATCHDOG_MS * 1000u;
	uint8_t ch;

	for (ch = 0u; ch < API_CHANNELS; ch++) {
		struct api_chan *c = &api_ch[ch];
		unsigned int key = radiant_event_crit_enter();

		if (c->ack_pending && now >= c->ack_deadline) {
			api_stats.xfer_no_opener++;
			api_ack_pending_fail(ch);
		}
		radiant_event_crit_exit(key);
		/* Backstop: every close path fails the command before closing;
		 * one that does not must still not leave it for unassign. */
		if (!radiant_channel_is_open(ch)) {
			api_ack_pending_fail(ch);
		}

		/* Non-idle with nothing armed means no done() is coming. */
		if (api_xfer_awaits_radio(ch) && !radiant_sched_pending(ch)) {
			if (!c->xfer_stuck_valid) {
				c->xfer_stuck_valid = true;
				c->xfer_stuck_since = now;
			} else if (now - c->xfer_stuck_since >= limit) {
				LOG_WRN("ch=%u transfer wedged in state %d, "
					"terminating", (unsigned)ch,
					(int)radiant_transfer_state(&api_xfer[ch]));
				api_stats.xfer_watchdogs++;
				c->xfer_stuck_valid = false;
#if defined(CONFIG_RADIANT_SCHED_DIAG)
				api_sd.watchdog = true;
#endif
				api_feed_xfer_terminal(
					ch, RADIANT_RADIO_STATUS_FAILED);
			}
		} else {
			c->xfer_stuck_valid = false;
		}

		/* in_pkts clears only on LAST, so a burst that lost its LAST would
		 * mislabel later messages. Backstop for bursts the engine did not
		 * follow; skipped while the engine is busy. */
		if (c->in_pkts != 0u && c->in_last_valid &&
		    (now - c->in_last) >= limit &&
		    radiant_transfer_is_idle(&api_xfer[ch])) {
			LOG_DBG("ch=%u inbound transfer abandoned at seq %u",
				(unsigned)ch, (unsigned)c->in_pkts);
			/* Re-check under the crit section: the radio callback also resets it. */
			key = radiant_event_crit_enter();
			if (c->in_pkts != 0u) {
				api_inbound_failed(ch);
			}
			radiant_event_crit_exit(key);
		}
	}
}

/*
 * How the event thread waits once a pass is done (battery plan, Stream A).
 *
 * TICK, RADIANT_API_HOUSEKEEP_MS, only where that interval is the recovery
 * path: a channel SEARCHING (the sweep's chunks and the search timeout come
 * only from the pump) or CLOSING (a lost terminal is reclaimed by the
 * scheduler's ARMED_STALE pass); a request waiting with nothing armed
 * (EBUSY/ESTATE/a kept EDENIED, radiant_sched_recheck_at() == 0); a TRACKING
 * channel the pump owes a post it could not make (refused, or a secured
 * master's withheld slot); a network-0 key waiting for the sweep; a transfer
 * busy with nothing armed and not yet seen by its watchdog.
 *
 * DEADLINE otherwise, the earliest of: a held slave command's ack_deadline,
 * a wedged transfer's xfer_stuck_since and an abandoned inbound burst's
 * in_last plus RADIANT_API_XFER_WATCHDOG_MS, an open pairing window's
 * expiry, and the scheduler's own bound for the armed operation. That last
 * one is what a tracked channel waits on: the operation's completion wakes
 * the thread first, so the deadline only ever fires for a lost terminal.
 *
 * IDLE, CONFIG_RADIANT_API_IDLE_WAKE_MS, when none of those exist.
 *
 * A wait that ends early costs one pass that finds nothing due. A wait that
 * ends late is a stall, so everything that creates timed work after this ran
 * must wake the thread: the radio side does (a message, every completion, a
 * deferred frame), and the host side rings (api_pump_kick_locked()) or asks
 * (radiant_ant_kick_locked()).
 *
 * Not here: the security pump's deferred-RX queue (every deferral is
 * followed by a give, from the window's completion or from
 * api_search_acquired(), and each wake pumps it empty), and the search
 * seen-cache expiry (each reader checks an entry's age, so the wipe in
 * radiant_search_tick() is housekeeping only; the idle bound runs it).
 *
 * Under api_lock. `until` is a radio-clock instant.
 */
enum api_wait {
	API_WAIT_TICK = 0,
	API_WAIT_DEADLINE,
	API_WAIT_IDLE,
};

/* The radio instant the event thread's present wait ends at. Under api_lock. */
static radiant_time_t api_wake_at = RADIANT_TIME_NEVER;
#if defined(CONFIG_ZTEST)
static enum api_wait api_wait_last;
#endif

static enum api_wait api_wait_locked(radiant_time_t now, radiant_time_t *until)
{
	const radiant_time_t limit =
		(radiant_time_t)RADIANT_API_XFER_WATCHDOG_MS * 1000u;
	const radiant_time_t idle =
		now + (radiant_time_t)CONFIG_RADIANT_API_IDLE_WAKE_MS * 1000u;
	radiant_time_t at = radiant_sched_recheck_at();

	if (api_search_reinit_pending || at <= now) {
		goto tick;
	}
	for (uint8_t ch = 0u; ch < API_CHANNELS; ch++) {
		const struct api_chan     *c = &api_ch[ch];
		enum radiant_channel_state st = radiant_channel_state_get(ch);

		if (st == RADIANT_CH_STATE_SEARCHING ||
		    st == RADIANT_CH_STATE_CLOSING) {
			goto tick;
		}
		if (!radiant_sched_pending(ch)) {
			/* What api_pump_locked() would post. */
			if (st == RADIANT_CH_STATE_TRACKING &&
			    !radiant_transfer_busy(&api_xfer[ch])) {
				goto tick;
			}
			if (api_xfer_awaits_radio(ch)) {
				if (!c->xfer_stuck_valid) {
					goto tick;
				}
				if (c->xfer_stuck_since + limit < at) {
					at = c->xfer_stuck_since + limit;
				}
			}
		}
		if (c->ack_pending && c->ack_deadline < at) {
			at = c->ack_deadline;
		}
		/* As api_watchdogs_locked(): only an idle engine's. */
		if (c->in_pkts != 0u && c->in_last_valid &&
		    radiant_transfer_is_idle(&api_xfer[ch]) &&
		    c->in_last + limit < at) {
			at = c->in_last + limit;
		}
	}
#if defined(CONFIG_RADIANT_SEC_PAIRING_X25519)
	{
		uint32_t ms;

		if (radiant_sec_pair_next_expiry(&ms)) {
			int32_t left = (int32_t)(ms - k_uptime_get_32());

			/* +1 ms: the kernel's millisecond must have passed. */
			left = (left > 0) ? left + 1 : 1;
			if (now + (radiant_time_t)left * 1000u < at) {
				at = now + (radiant_time_t)left * 1000u;
			}
		}
	}
#endif
	if (at >= idle) {
		*until = idle;
		return API_WAIT_IDLE;
	}
	if (at > now) {
		*until = at;
		return API_WAIT_DEADLINE;
	}
	/* A deadline its handler has not cleared yet: the tick, never a spin. */
tick:
	*until = now + (radiant_time_t)RADIANT_API_HOUSEKEEP_MS * 1000u;
	return API_WAIT_TICK;
}

void radiant_ant_kick_locked(void)
{
	radiant_time_t until;

	(void)api_wait_locked(radiant_radio_now(), &until);
	if (until < api_wake_at) {
		api_wake_at = until;
		k_sem_give(&api_event_sem);
	}
}

/*
 * A host entry point's scheduling pass, and the doorbell: open, close, a
 * network key, acknowledged data, a burst block and the 0xF1/0xF2 take-back
 * are rare, so the thread runs a pass at once rather than computing whether
 * it must. The per-slot broadcast write asks first (radiant_ant_kick_locked()).
 * Not inlined, so the security adapter's callers stay one call each against
 * the security text budget.
 */
static __noinline void api_pump_kick_locked(void)
{
	api_pump_locked();
	k_sem_give(&api_event_sem);
}

#if defined(CONFIG_RADIANT_SCHED_DIAG)
/* One "schedd" line per channel that lost a slot since the last report, then
 * the count of failure events the queue had no room for. Thread context. */
static void api_sd_report(uint32_t dt_ms)
{
	struct radiant_sched_diag_chan c;
	char buf[280];
	uint32_t dropped;

	for (uint8_t ch = 0u; ch < (uint8_t)RADIANT_SCHED_MAX_CHANNELS; ch++) {
		if (!radiant_sched_diag_take(ch, &c)) {
			continue;
		}
		(void)radiant_sched_diag_format(ch, &c, buf, sizeof(buf));
		LOG_INF("schedd/%ums %s", (unsigned int)dt_ms, buf);
	}
	dropped = radiant_sched_diag_events_dropped();
	if (dropped != 0u) {
		LOG_INF("schedd fail events dropped=%u", (unsigned int)dropped);
	}
}

/* At most one "schedd fail" line per 250 ms (4/s). Thread context: the
 * failures were queued from wherever they happened. */
static void api_sd_event_log(radiant_time_t now)
{
	static radiant_time_t last;
	struct radiant_sched_diag_event e;

	if (now - last < 250000u || !radiant_sched_diag_event_pop(&e)) {
		return;
	}
	last = now;
	if (e.on_air != 0u && IS_ENABLED(CONFIG_RADIANT_SCHED_BOOKING)) {
		/* The burst's air as booked, and what the lost step lacked. */
		LOG_INF("schedd air ch=%u t=%u air=%s near=%u%+dus held=%u short=%dus",
			(unsigned int)e.ch, (unsigned int)e.t_ms,
			radiant_sched_diag_air_name(e.burst.air),
			(unsigned int)e.burst.near_ch, (int)e.burst.near_us,
			(unsigned int)e.burst.held, (int)e.burst.short_us);
	}
	if (e.win_ch != RADIANT_SCHED_CH_NONE) {
		LOG_INF("schedd fail ch=%u t=%u sub=%s why=%s win=%s%u acked=%u on_air=%u",
			(unsigned int)e.ch, (unsigned int)e.t_ms,
			radiant_sched_diag_sub_name(e.sub),
			radiant_sched_diag_why_name(e.why),
			radiant_sched_diag_win_name(e.win), (unsigned int)e.win_ch,
			(unsigned int)e.acked, (unsigned int)e.on_air);
	} else {
		LOG_INF("schedd fail ch=%u t=%u sub=%s why=%s win=%s acked=%u on_air=%u",
			(unsigned int)e.ch, (unsigned int)e.t_ms,
			radiant_sched_diag_sub_name(e.sub),
			radiant_sched_diag_why_name(e.why),
			radiant_sched_diag_win_name(e.win),
			(unsigned int)e.acked, (unsigned int)e.on_air);
	}
}
#endif

/* One housekeeping pass. Returns how long the event thread then sleeps, and
 * in *mode why. */
static k_timeout_t api_housekeep(enum api_wait *mode)
{
	radiant_time_t now;
	radiant_time_t until;

	k_mutex_lock(&api_lock, K_FOREVER);
	now = radiant_radio_now();

	/* A pending slave command or a transfer fails before a timed-out search
	 * closes its channel, or a reopen or unassign would wipe it with no
	 * outcome. */
	for (uint8_t ch = 0u; ch < API_CHANNELS; ch++) {
		if (radiant_channel_search_deadline(ch) <= now) {
			api_ack_pending_fail(ch);
			api_xfer_timeout_end(ch);
		}
	}

	/* A SEARCHING channel past its deadline raises RX_SEARCH_TIMEOUT, then closes. */
	(void)radiant_channel_tick(now);

	/* Seen-cache expiry. The timeout half never fires; see api_search_timeout(). */
	radiant_search_tick(&api_search, now);

	/* Before the pump, so a transfer released here gets its slot re-posted in the same pass. */
	api_watchdogs_locked(now);

#if defined(CONFIG_RADIANT_SEC_PAIRING_X25519)
	/* The pairing release that radiant_sec_pair_on_search() cannot do from
	 * the radio callback. */
	radiant_sec_pair_service();
#endif
	api_pump_locked();
	api_stats.housekeeps++;

	/* Noise floor per frequency, once per interval, at INF so it shows on a
	 * bench log. Cleared after reporting, so each line covers its interval. */
	{
		static radiant_time_t noise_last;
		uint8_t slot;

		if (now - noise_last >= API_NOISE_REPORT_US) {
			noise_last = now;
			for (slot = 0u; slot < RADIANT_NOISE_SLOTS; slot++) {
				struct radiant_noise_report r;

				if (!radiant_noise_get(slot, &r)) {
					continue;
				}
				LOG_INF("noise rf=%u n=%u floor=%d busy=%d "
					"min=%d max=%d clip=%u/%u lost=%u",
					(unsigned int)r.rf_index,
					(unsigned int)r.samples, (int)r.floor_dbm,
					(int)r.busy_dbm, (int)r.min_dbm,
					(int)r.max_dbm,
					(unsigned int)r.below_range,
					(unsigned int)r.above_range,
					(unsigned int)radiant_noise_unslotted());
				radiant_noise_clear(slot);
			}
		}
	}

	/* Receive-path counters, one line per interval, only when they moved.
	 * See struct radiant_api_stats::rx_sched_events. */
	{
		static radiant_time_t rxpath_last;
		static uint32_t       rxpath_seen;

		if (now - rxpath_last >= API_RXPATH_REPORT_US &&
		    api_stats.rx_sched_events != rxpath_seen) {
			/* sched is a delta over the interval; the rest are cumulative
			 * since boot. missed/denied/collided split the slots that got no
			 * frame: the air (missed), the arbiter refusing the radio (denied,
			 * master transmits included) and our own scheduler's drop
			 * (collided). Compare a denied delta with the gate's tracked
			 * acquired - granted over the same window only when the DUT
			 * runs no master channel: denied counts master TX refusals
			 * too (the diag page fixes its meaning), and the gate's
			 * tracked figure does not. Search chunks are in neither. */
			uint32_t dt_ms = (uint32_t)((now - rxpath_last) / 1000u);

			LOG_INF("rxpath/%ums sched=%u tracked=%u on_data=%u "
				"up=%u posted=%u | xfer=%u dropped=%u tot=%u "
				"| missed=%u denied=%u collided=%u",
				(unsigned int)dt_ms,
				(unsigned int)(api_stats.rx_sched_events - rxpath_seen),
				(unsigned int)api_stats.rx_tracked_frames,
				(unsigned int)api_stats.rx_on_data,
				(unsigned int)api_stats.rx_data_up,
				(unsigned int)api_stats.rx_posted,
				(unsigned int)api_stats.rx_to_xfer,
				(unsigned int)api_stats.rx_dropped,
				(unsigned int)api_stats.rx_sched_events,
				(unsigned int)api_stats.slots_missed,
				(unsigned int)api_stats.slots_denied,
				(unsigned int)api_stats.slots_collided);
			LOG_INF("xfer failures: no_opener=%u lost_track=%u no_ack=%u "
				"bad_ack=%u radio=%u no_slot=%u",
				(unsigned int)api_stats.xfer_no_opener,
				(unsigned int)api_stats.xfer_pending_lost_track,
				(unsigned int)api_stats.xfer_no_ack,
				(unsigned int)api_stats.xfer_bad_ack,
				(unsigned int)api_stats.xfer_radio_failed,
				(unsigned int)api_stats.xfer_no_slot);
#if defined(CONFIG_RADIANT_SCHED_DIAG)
			api_sd_report((uint32_t)((now - rxpath_last) / 1000u));
#endif
			rxpath_last = now;
			rxpath_seen = api_stats.rx_sched_events;
		}
	}
#if defined(CONFIG_RADIANT_SCHED_DIAG)
	api_sd_event_log(now);
#endif

#if defined(CONFIG_RADIANT_SEARCH_PHASE_DIAG)
	phase_diag_housekeep(now);
#endif

#if defined(API_CRC_LOG)
	/*
	 * CRC-repair counters, logged at debug level (0xF7 page 10 is the read
	 * path otherwise). Cumulative, not cleared per interval:
	 * a sensitivity run reads a rate as a delta across the run. A null result is
	 * only readable if the counters show repair engaged.
	 */
	{
		static radiant_time_t crc_last;

		if ((radiant_time_t)(now - crc_last) >= API_CRC_REPORT_US) {
			crc_last = now;
			LOG_DBG("crc repaired=%u unrepairable=%u refuted=%u "
				"implausible=%u unproven=%u",
				(unsigned int)api_stats.crc_repaired,
				(unsigned int)api_stats.crc_unrepairable,
				(unsigned int)api_stats.crc_repair_refuted,
				(unsigned int)api_stats.crc_repair_implausible,
				(unsigned int)api_stats.crc_repair_unproven);
		}
	}
#endif /* API_CRC_LOG */

	*mode = api_wait_locked(now, &until);
	api_wake_at = until;
#if defined(CONFIG_ZTEST)
	api_wait_last = *mode;
#endif
	k_mutex_unlock(&api_lock);

	/* From this pass's now, so the wait never ends before `until`. */
	return K_USEC((int64_t)(until - now));
}

#if defined(CONFIG_ZTEST)
int radiant_ant_test_wait(uint64_t *until)
{
	int mode;

	k_mutex_lock(&api_lock, K_FOREVER);
	mode = (int)api_wait_last;
	*until = api_wake_at;
	k_mutex_unlock(&api_lock);
	return mode;
}
BUILD_ASSERT((int)API_WAIT_TICK == RADIANT_ANT_TEST_WAIT_TICK &&
	     (int)API_WAIT_DEADLINE == RADIANT_ANT_TEST_WAIT_DEADLINE &&
	     (int)API_WAIT_IDLE == RADIANT_ANT_TEST_WAIT_IDLE,
	     "the test view of the event thread's wait drifted");
#endif

/* Why the event pass woke, counted by the reason the last pass chose. */
static void api_count_wake(bool rung, enum api_wait mode)
{
	if (rung) {
		api_stats.wakes_event++;
	} else if (mode == API_WAIT_TICK) {
		api_stats.wakes_tick++;
	} else if (mode == API_WAIT_DEADLINE) {
		api_stats.wakes_deadline++;
	} else {
		api_stats.wakes_idle++;
	}
}

/* One pass of the event loop: pump, drain, housekeep. Returns how long until
 * the next pass is due, and in *mode why. */
static k_timeout_t api_event_pass(enum api_wait *mode)
{
	uint32_t n;

	/* RX crypto runs under api_lock before the drain, so packets are in
	 * the ring when the drain delivers them. The lock keeps unassign from
	 * wiping state mid-pump. */
#if defined(CONFIG_RADIANT_SEC)
	k_mutex_lock(&api_lock, K_FOREVER);
	radiant_sec_pump();
	k_mutex_unlock(&api_lock);
#endif

	/* Drain outside api_lock: the drain calls radiant_ant_on_message(), and
	 * holding a lock across that can deadlock. */
	n = radiant_event_drain(0u);
	if (n != 0u) {
		api_stats.drains++;
		api_stats.delivered += n;
	}

	return api_housekeep(mode);
}

#if !defined(CONFIG_RADIANT_PORT_BAREMETAL)
static void api_event_thread(void *a, void *b, void *c)
{
	(void)a;
	(void)b;
	(void)c;

	k_timeout_t   wait = K_MSEC(RADIANT_API_HOUSEKEEP_MS);
	enum api_wait mode = API_WAIT_TICK;

	for (;;) {
		/* The doorbell, or the wait api_wait_locked() chose: radiant_sched.c
		 * has no timer of its own. */
		api_count_wake(k_sem_take(&api_event_sem, wait) == 0, mode);
		wait = api_event_pass(&mode);
	}
}
#else
static enum api_wait api_poll_mode = API_WAIT_TICK;

radiant_time_t radiant_ant_poll(void)
{
	bool rung;

	if (!api_inited) {
		return RADIANT_TIME_NEVER;
	}
	/* The doorbell, or the wait the last pass chose. */
	rung = k_sem_take(&api_event_sem, K_NO_WAIT) == 0;
	if (!rung && radiant_radio_now() < api_poll_due) {
		return api_poll_due;
	}
	api_count_wake(rung, api_poll_mode);
	(void)api_event_pass(&api_poll_mode);
	/* The instant the pass computed, read under the lock it was set under. */
	k_mutex_lock(&api_lock, K_FOREVER);
	api_poll_due = api_wake_at;
	k_mutex_unlock(&api_lock);
	/* A doorbell rung during the pass (a message queued by the radio, a
	 * kick from radiant_ant_on_message()) wants another pass at once. */
	return (k_sem_count_get(&api_event_sem) != 0u) ? 0u : api_poll_due;
}
#endif

/* ---------------------------------------------------------------------------
 * Initialisation and stack lifecycle
 * ---------------------------------------------------------------------------
 */

static void api_reset_state(void)
{
	uint8_t i;

	memset(api_ch, 0, sizeof(api_ch));
	for (i = 0u; i < API_NETWORKS; i++) {
		api_net_addr[i][0] = RADIANT_NET_ADDR_PUBLIC_0;
		api_net_addr[i][1] = RADIANT_NET_ADDR_PUBLIC_1;
	}
	memset(api_net_valid, 0, sizeof(api_net_valid));
#if !defined(CONFIG_RADIANT_PORT_BAREMETAL)
	memset(api_adv_burst, 0, sizeof(api_adv_burst));
	memset(api_sdu_mask, 0, sizeof(api_sdu_mask));
	memset(api_crypto_id, 0, sizeof(api_crypto_id));
	memset(api_crypto_user, 0, sizeof(api_crypto_user));
#endif

	for (i = 0u; i < API_CHANNELS; i++) {
		memset(&api_xfer[i], 0, sizeof(api_xfer[i]));
	}

	/* Keys are write-only and do not survive a reset, so epoch monotonicity
	 * can only be enforced while a channel keeps its root and number (an
	 * unassign or a different root also reopen it; the epoch authority's
	 * persisted floor is the real guarantee). Compat contexts too: a
	 * stale one would still count as a live twin to node_ident's arm. */
	radiant_sec_reset();
	radiant_sec_compat_reset();
#if defined(CONFIG_RADIANT_SEC)
	/* And the held frames' senders: the radio is not running here (init
	 * enables it later; a stack reset aborted it first). */
	api_sec_seen_clear();
#endif
#if defined(CONFIG_RADIANT_SEC_PAIRING_X25519)
	/* And every half-finished exchange, so no scalar is left in RAM behind
	 * an unreachable state. */
	radiant_sec_pair_reset();
#endif

	api_search_slot = RADIANT_SCHED_CH_NONE;
	api_search_reinit_pending = false;
	/* Unknown until the thread's next pass: the next kick rings. */
	api_wake_at = RADIANT_TIME_NEVER;
}

radiant_ant_err_t radiant_ant_init(void)
{
	struct radiant_search_cfg scfg;
	int                   rc;

	/* Taken although no other thread exists yet: radiant_sec_reset() asserts the lock. */
	k_mutex_lock(&api_lock, K_FOREVER);
	api_reset_state();
	k_mutex_unlock(&api_lock);
	RADIANT_COUNT(memset(&api_stats, 0, sizeof(api_stats)));
#if defined(CONFIG_RADIANT_DIAG_CRC_BITS)
	memset(&api_crc_bits, 0, sizeof(api_crc_bits));
#endif

	/* Order matters: the event ring must exist before the radio is enabled,
	 * since an earlier post returns ESTATE. */
	radiant_channel_init();
	radiant_event_init();

	/* The scheduler owns radio events; the radio lifecycle stays in this file. */
	rc = radiant_sched_init(&api_sched_cbs, NULL);
	if (rc != RADIANT_RADIO_OK_RC) {
		LOG_ERR("radiant_sched_init: %d", rc);
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	}

	rc = radiant_radio_init(radiant_sched_radio_cbs(), NULL);
	if (rc != RADIANT_RADIO_OK_RC) {
		LOG_ERR("radiant_radio_init: %d", rc);
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	}
	rc = radiant_radio_enable();
	if (rc != RADIANT_RADIO_OK_RC) {
		LOG_ERR("radiant_radio_enable: %d", rc);
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	}

	/*
	 * The adaptive guard needs a hardware t_sync. Without one, pin the floor at the
	 * ceiling and switch the mechanism off. Otherwise the floor is the core minimum
	 * plus two ticks of the backend's timebase.
	 */
	{
		const struct radiant_radio_caps *caps = radiant_radio_caps_get();
		uint32_t floor_us = RADIANT_CHANNEL_GUARD_MIN_US;

		if (caps == NULL || !caps->has_sync_timestamp) {
			floor_us = RADIANT_CHANNEL_GUARD_MAX_US;
		} else {
			floor_us += 2u * (((uint32_t)caps->time_resolution_ns +
					   999u) / 1000u);
		}
		radiant_channel_guard_floor_set((uint16_t)floor_us);
		LOG_DBG("tracked-window guard: floor %u us, ceiling %u us",
			(unsigned int)floor_us,
			(unsigned int)RADIANT_CHANNEL_GUARD_MAX_US);
	}

	api_crc_repair_setup();

	api_search_cfg_build(&scfg);
	rc = radiant_search_init(&api_search, &scfg, &api_search_cbs, NULL);
	if (rc != RADIANT_SEARCH_OK) {
		/* ENOTSUP: the backend advertises a wildcard device-number filter
		 * that the rx filter cannot express. Fail rather than fake it. */
		LOG_ERR("radiant_search_init: %d", rc);
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	}

	api_inited = true;
#if defined(CONFIG_RADIANT_SWI)
	/* Claim the SWI trampoline before the event thread exists: pends are
	 * dropped until it is claimed. Failure is fatal, since every wakeup goes
	 * through it. */
	{
		int swi_rc = radiant_swi_register(RADIANT_SWI_EVENT_WAKEUP,
						  event_wakeup_swi);

		if (swi_rc != 0) {
			LOG_ERR("radiant_swi_register: %d", swi_rc);
			return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
		}
	}
#endif
#if !defined(CONFIG_RADIANT_PORT_BAREMETAL)
	(void)k_thread_create(&api_event_thread_data, api_event_stack,
			      K_THREAD_STACK_SIZEOF(api_event_stack),
			      api_event_thread, NULL, NULL, NULL,
			      API_EVENT_PRIORITY, 0, K_NO_WAIT);
	(void)k_thread_name_set(&api_event_thread_data, "radiant_event");
#else
	api_poll_due = 0u;
	api_poll_mode = API_WAIT_TICK;
#endif

	LOG_INF("radiant up: %u channels, %u filters/window, %u search sets",
		(unsigned int)API_CHANNELS,
		(unsigned int)radiant_search_filters_per_window(&api_search),
		(unsigned int)radiant_search_sets(&api_search));

	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}

radiant_ant_err_t radiant_ant_stack_reset(void)
{
	struct radiant_search_cfg scfg;
	uint8_t               i;

	k_mutex_lock(&api_lock, K_FOREVER);

	/* Abort the radio before resetting channels: the channel layer cannot
	 * abort an operation itself. */
	radiant_sched_reset();
	(void)radiant_radio_abort();

	for (i = 0u; i < API_CHANNELS; i++) {
		(void)radiant_transfer_abort(&api_xfer[i]);
		(void)radiant_search_end(&api_search, i);
	}

	radiant_channel_reset_all();

	/* Discard, do not drain: draining would re-enter radiant_ant_on_message(),
	 * which docs/sdk-ant-contract.md forbids. Pending ACK commands end
	 * without a terminal event, since the single-outcome guarantee does not
	 * span a reset. */
	radiant_event_flush();

	api_reset_state();

	api_search_cfg_build(&scfg);
	(void)radiant_search_init(&api_search, &scfg, &api_search_cbs, NULL);

	k_mutex_unlock(&api_lock);

	/*
	 * The flush emptied the ring, but the event thread may already have
	 * taken a message off it and not yet delivered it: the caller pre-empts
	 * that thread, and the drain delivers outside any lock. Wait for that
	 * drain to finish, so that when this returns no message from before the
	 * reset is still on its way to radiant_ant_on_message(). The bridge drops what
	 * arrives meanwhile, since it has its reset flag set. Outside api_lock,
	 * because the delivery may take it. Never on the event thread itself,
	 * which would wait for itself. Bounded so a wedged delivery cannot hang
	 * the reset; that drain is normally one message from done.
	 */
	/* A bare-metal build has one context: either this call is inside the
	 * drain (and must not wait for it) or no drain is running. */
#if !defined(CONFIG_RADIANT_PORT_BAREMETAL)
	if (k_current_get() != &api_event_thread_data) {
		k_timepoint_t end = sys_timepoint_calc(K_MSEC(API_RESET_DRAIN_WAIT_MS));

		while (radiant_event_draining()) {
			if (sys_timepoint_expired(end)) {
				LOG_WRN("stack reset: event delivery busy after %d ms",
					API_RESET_DRAIN_WAIT_MS);
				break;
			}
			k_sleep(K_TICKS(1));
		}
	}
#endif

	/* "Returns 0. There is no failure case a host could act on." */
	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}

/* ---------------------------------------------------------------------------
 * Channel lifecycle
 * ---------------------------------------------------------------------------
 */

radiant_ant_err_t radiant_ant_channel_assign(uint8_t channel, uint8_t type, uint8_t network,
			       uint8_t ext_assign)
{
	radiant_ant_err_t rc;

	k_mutex_lock(&api_lock, K_FOREVER);

	/*
	 * An in-range network with no installed key is accepted with a warning, not
	 * refused: a refused assign leaves a host with no recovery path, and it can
	 * spin on close forever. A keyless network is the public network (5B 25),
	 * as on a real ANT part. A background scan on it still reports what the
	 * sweep hears, which is the lowest keyed network's address once any key is
	 * installed. Out-of-range network numbers are still refused by
	 * radiant_channel_assign().
	 */
	if (network > 0u && network < API_NETWORKS && !api_net_valid[network]) {
		LOG_INF("ch%u assigned to network %u, which has no key installed: "
			"it is on the public network (5B 25); a background scan "
			"hears the sweep's address",
			channel, network);
	}

	rc = radiant_channel_assign(channel, type, network, ext_assign);
	if (rc == RADIANT_CH_OK) {
		/* Assignment resets every config byte to default, so this
		 * file's own bytes (broadcast payload, ID list) go with them. */
		memset(&api_ch[channel], 0, sizeof(api_ch[channel]));
#if defined(CONFIG_RADIANT_SEC_HOST_MESSAGES)
		/* So does the host's 0x43: 0xF3 waits for a new one. */
		radiant_ant_sec_period_mask &= ~BIT(channel);
#endif
	}
	k_mutex_unlock(&api_lock);

	return rc;
}

radiant_ant_err_t radiant_ant_channel_ext_assign_set(uint8_t channel, uint8_t ext_assign)
{
	radiant_ant_err_t rc;

	/* Unlike assign, api_ch[] and the security context are kept: keeping
	 * them is the whole point (0x5B on a keyed channel 0). */
	k_mutex_lock(&api_lock, K_FOREVER);
	rc = radiant_channel_ext_assign_set(channel, ext_assign);
	k_mutex_unlock(&api_lock);

	return rc;
}

radiant_ant_err_t radiant_ant_channel_unassign(uint8_t channel)
{
	radiant_ant_err_t rc;

	k_mutex_lock(&api_lock, K_FOREVER);
	rc = radiant_channel_unassign(channel);
	if (rc == RADIANT_CH_OK) {
		(void)radiant_search_end(&api_search, channel);
		if (api_search_slot == channel) {
			/* Same carrier release as radiant_ant_channel_close(): the
			 * cancel below is silent, so nothing else would. */
			radiant_search_on_done(&api_search, false, false, 0u);
			api_search_slot = RADIANT_SCHED_CH_NONE;
		}
		(void)radiant_sched_cancel(channel);
		/* Backstop: the wipe below must not be a command's silent end. */
		api_ack_pending_fail(channel);
		/* Keys and derived values go with the channel, or they'd stay
		 * installed on a number the host is free to reassign. Both
		 * kinds: a stale compat context blocks node_ident's next arm
		 * under the same root and number (EBUSY) until reboot. */
		radiant_sec_channel_release(channel);
		radiant_sec_compat_channel_release(channel);
#if defined(CONFIG_RADIANT_SEC_PAIRING_X25519)
		/* And the exchange: a late completion would key the next
		 * sensor on this number with the old root (review 2026-11-21). */
		radiant_sec_pair_leave(channel);
#endif
		memset(&api_ch[channel], 0, sizeof(api_ch[channel]));
		memset(&api_xfer[channel], 0, sizeof(api_xfer[channel]));
	}
	k_mutex_unlock(&api_lock);

	return rc;
}

/*
 * Warns once per open if a master's on-air address has a long alternating run,
 * which nRF receivers can miss (ADR 0019). Nothing is refused.
 */
static void api_warn_slip_prone_id(uint8_t ch)
{
	struct radiant_channel_id id;
	uint8_t run;

	if (!radiant_channel_is_master(ch) ||
	    radiant_channel_id_get(ch, &id) != RADIANT_CH_OK ||
	    id.device_number == 0u) {
		return;
	}
	run = radiant_channel_id_alt_run(api_net_addr_for(ch), id.device_number,
					 id.device_type);
	if (run >= RADIANT_ADDR_ALT_RUN_AVOID) {
		LOG_WRN("ch %u: device #%u type 0x%02x has a %u-bit alternating "
			"run in its address; nRF-based receivers can lose up to "
			"~5%% of its frames (ADR 0019). Prefer another device "
			"number",
			(unsigned int)ch, (unsigned int)id.device_number,
			(unsigned int)id.device_type, (unsigned int)run);
	}
}

/* Warns once per open for a slave off RF 57. On a keyed network the sweep
 * retunes to follow it; on a keyless one it stays put. */
static void api_warn_off_57_slave(uint8_t ch)
{
	uint8_t rf = api_rf_of(ch);

	if (radiant_channel_is_master(ch) || rf == RADIANT_RF_INDEX_ANT_PLUS) {
		return;
	}
	if (api_net_keyed(ch)) {
		LOG_WRN("ch %u: slave opened on RF %u (not %u): the discovery "
			"sweep retunes to follow it, and alternates passes "
			"when channels disagree",
			(unsigned int)ch, (unsigned int)rf,
			(unsigned int)RADIANT_RF_INDEX_ANT_PLUS);
	} else {
		LOG_WRN("ch %u: slave opened on RF %u (not %u) on a network with "
			"no key: the discovery sweep stays on RF %u and this "
			"channel takes what it hears there",
			(unsigned int)ch, (unsigned int)rf,
			(unsigned int)RADIANT_RF_INDEX_ANT_PLUS,
			(unsigned int)RADIANT_RF_INDEX_ANT_PLUS);
	}
}

radiant_ant_err_t radiant_ant_channel_open_with_offset(uint8_t channel, uint16_t offset)
{
	radiant_ant_err_t rc;

	k_mutex_lock(&api_lock, K_FOREVER);
	rc = radiant_channel_open(channel, offset, radiant_radio_now());
	if (rc == RADIANT_CH_OK) {
		int trc = api_xfer_setup(channel);

		/* A master hears its slaves without an acquisition. */
		api_repair_forget(channel);

		/* A secured channel's receive windows start afresh, so one left
		 * pending before a close can't be judged by tag bytes heard
		 * after it (an alias 256 counters on). Nothing for any other
		 * channel: no context, an immediate return. */
		radiant_sec_rx_restart(channel);

		api_warn_slip_prone_id(channel);
		api_warn_off_57_slave(channel);

		if (trc != RADIANT_TRANSFER_OK) {
			/* radiant_transfer_init() refuses a backend too slow for
			 * RADIANT_TRANSFER_REPLY_US. Open still succeeds
			 * (broadcast and tracking still work), but acknowledged
			 * data/burst will answer CHANNEL_IN_WRONG_STATE. */
			LOG_WRN("ch %u: no transfer engine (%d): acknowledged "
				"data and burst unavailable",
				(unsigned int)channel, trc);
		}
		api_pump_kick_locked();
	}
	k_mutex_unlock(&api_lock);

	return rc;
}

radiant_ant_err_t radiant_ant_channel_close(uint8_t channel)
{
	radiant_ant_err_t rc;

	k_mutex_lock(&api_lock, K_FOREVER);

	/* An open inbound burst fails before CHANNEL_CLOSED, so the host hears
	 * EVENT_TRANSFER_RX_FAILED first. */
	if (api_ch_valid(channel) &&
	    (radiant_channel_state_get(channel) == RADIANT_CH_STATE_SEARCHING ||
	     radiant_channel_state_get(channel) == RADIANT_CH_STATE_TRACKING)) {
		enum radiant_transfer_state xs =
			radiant_transfer_state(&api_xfer[channel]);

		if (xs == RADIANT_TRANSFER_STATE_TX_REPLY ||
		    xs == RADIANT_TRANSFER_STATE_WAIT_NEXT) {
			(void)radiant_transfer_abort(&api_xfer[channel]);
		}
		if (api_ch[channel].in_pkts != 0u) {
			unsigned int key = radiant_event_crit_enter();

			if (api_ch[channel].in_pkts != 0u) {
				api_inbound_failed(channel);
			}
			radiant_event_crit_exit(key);
		}
	}

	rc = radiant_channel_close(channel, radiant_radio_now());
	if (rc == RADIANT_CH_OK) {
		uint32_t op = api_ch[channel].op;

		/* Also drops this channel's packets queued for the pump, so none
		 * opens a window after the close. */
		radiant_sec_rx_restart(channel);

		(void)radiant_transfer_abort(&api_xfer[channel]);
		api_ack_pending_fail(channel);
		(void)radiant_search_end(&api_search, channel);
		if (api_search_slot == channel) {
			/* This channel carried the sweep and its request is cancelled
			 * silently. Credit nothing, so the same set is retried. */
			radiant_search_on_done(&api_search, false, false, 0u);
			api_search_slot = RADIANT_SCHED_CH_NONE;
		}

		/* Cancel is silent, so no done() arrives; the terminal below raises
		 * RADIANT_WIRE_EVENT_CHANNEL_CLOSED exactly once. */
		(void)radiant_sched_cancel(channel);
		/* Finish an ABORTING transfer now, so its TX_FAILED is posted before
		 * the host can unassign. An armed request already finished in the
		 * abort, so this never double-reports. */
		if (radiant_transfer_state(&api_xfer[channel]) ==
		    RADIANT_TRANSFER_STATE_ABORTING) {
			api_feed_xfer_terminal(channel, RADIANT_RADIO_STATUS_ABORTED);
		}
		api_ch[channel].op = 0u;
		api_ch[channel].slot_kind = (uint8_t)API_SLOT_NONE;
		/* Per-channel state that must not outlive the channel: a
		 * pending turnaround, a half-received burst, both watchdogs. */
		api_ch[channel].turn_pending = false;
		api_ch[channel].track_repost = false;
		api_ch[channel].in_pkts = 0u;
		api_ch[channel].in_last_valid = false;
		api_ch[channel].xfer_stuck_valid = false;
		(void)radiant_channel_on_terminal(op, RADIANT_RADIO_STATUS_ABORTED,
					      radiant_radio_now());

		api_pump_kick_locked();

#if defined(CONFIG_RADIANT_CRC_REPAIR)
		/* CRC-repair counters at close, so the last seconds before a close
		 * are logged. Cumulative across channels: read as a delta. Debug
		 * level: 0xF7 page 10 is the read path on a shipping image. */
		LOG_DBG("crc at close ch=%u repaired=%u unrepairable=%u "
			"refuted=%u implausible=%u unproven=%u",
			(unsigned int)channel,
			(unsigned int)api_stats.crc_repaired,
			(unsigned int)api_stats.crc_unrepairable,
			(unsigned int)api_stats.crc_repair_refuted,
			(unsigned int)api_stats.crc_repair_implausible,
			(unsigned int)api_stats.crc_repair_unproven);
#endif /* CONFIG_RADIANT_CRC_REPAIR */
	}
	k_mutex_unlock(&api_lock);

	return rc;
}

/* ---------------------------------------------------------------------------
 * Channel configuration - forwards, and nothing else
 * ---------------------------------------------------------------------------
 */

radiant_ant_err_t radiant_ant_channel_id_set(uint8_t channel, uint16_t device_number,
			       uint8_t device_type, uint8_t trans_type)
{
#if defined(CONFIG_RADIANT_SEC_HOST_MESSAGES)
	/* A keyed master's number is bound (radiant_ant_sec_rebind()). */
	return radiant_ant_sec_rebind(channel, device_number,
				      (int32_t)device_type |
					      ((int32_t)trans_type << 8));
#else
	return radiant_channel_id_set(channel, device_number, device_type,
				  trans_type);
#endif
}

radiant_ant_err_t radiant_ant_channel_period_set(uint8_t channel, uint16_t period)
{
#if defined(CONFIG_RADIANT_SEC_HOST_MESSAGES)
	/* An epoch's period is bound, and 0xF3 needs this call first
	 * (radiant_ant_sec_rebind()). */
	return radiant_ant_sec_rebind(channel, period, -1);
#else
	return radiant_channel_period_set(channel, period);
#endif
}

#if defined(CONFIG_RADIANT_MASTER_STANDBY)
radiant_ant_err_t radiant_ant_master_slot_every_set(uint8_t channel, uint8_t every)
{
	const struct radiant_radio_caps *caps = radiant_radio_caps_get();
	radiant_time_t lead = RADIANT_TRANSFER_ARM_SLACK_US;
	radiant_ant_err_t rc;
	unsigned int key;
	bool moved;

	if (!api_ch_valid(channel)) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE;
	}
	if (caps != NULL) {
		lead += (radiant_time_t)caps->min_arm_lead_us;
	}

	k_mutex_lock(&api_lock, K_FOREVER);
	/* Every slot stays allowed: a channel keyed while thinned has to be able
	 * to leave standby. If its far slot was already built, the slots before
	 * it are withheld (radiant_sec_tx_transform() never goes back), so it
	 * wakes at that slot at the latest. */
	if (every != 1u && radiant_sec_channel_is_secured(channel)) {
		k_mutex_unlock(&api_lock);
		return (radiant_ant_err_t)RADIANT_WIRE_CHANNEL_IN_WRONG_STATE;
	}
	key = radiant_event_crit_enter();
	rc = radiant_channel_slot_every_set(channel, every,
					    radiant_radio_now() + lead, &moved);
	/* Only the staged broadcast is taken back: it is at least a period away.
	 * A turnaround or a transfer (the acknowledgement of the message that
	 * woke the host, say) runs on, and its completion posts the moved slot. */
	if (moved && api_ch[channel].slot_kind == (uint8_t)API_SLOT_MASTER_TX &&
	    radiant_transfer_is_idle(&api_xfer[channel])) {
		(void)radiant_sched_cancel(channel);
		api_bind_rejected(channel);
	}
	radiant_event_crit_exit(key);
	if (moved) {
		api_pump_kick_locked();
	}
	k_mutex_unlock(&api_lock);

	return rc;
}
#endif

radiant_ant_err_t radiant_ant_channel_burst_air_set(uint8_t channel, uint8_t packets)
{
	if (!api_ch_valid(channel)) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE;
	}
	if (packets > API_BURST_AIR_MAX) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	}
	k_mutex_lock(&api_lock, K_FOREVER);
	/* Read by the next tracked window's post, on the radio's side. */
	api_ch[channel].burst_air = packets;
	k_mutex_unlock(&api_lock);
	return 0;
}

#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)
radiant_ant_err_t radiant_ant_fast_offset_set(uint8_t channel, bool on)
{
	radiant_channel_err_t rc;
	unsigned int key;

	if (!api_ch_valid(channel)) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE;
	}
	k_mutex_lock(&api_lock, K_FOREVER);
	key = radiant_event_crit_enter();
	rc = radiant_channel_fast_offset_set(channel, on);
	radiant_event_crit_exit(key);
	k_mutex_unlock(&api_lock);

	return (radiant_ant_err_t)rc;
}
#endif

radiant_ant_err_t radiant_ant_channel_radio_freq_set(uint8_t channel, uint8_t freq)
{
	return radiant_channel_rf_freq_set(channel, freq);
}

radiant_ant_err_t radiant_ant_channel_radio_tx_power_set(uint8_t channel, uint8_t level,
					   uint8_t custom)
{
	radiant_ant_err_t rc;

	k_mutex_lock(&api_lock, K_FOREVER);
	rc = radiant_channel_tx_power_set(channel, level, custom);
	/* The engine reads power at open; a change must reach its data and ack packets as well. */
	if (rc == RADIANT_CH_OK && api_xfer[channel].ready) {
		(void)radiant_transfer_set_power(&api_xfer[channel],
						 api_power_of(channel));
	}
	k_mutex_unlock(&api_lock);

	return rc;
}

radiant_ant_err_t radiant_ant_channel_search_timeout_set(uint8_t channel, uint8_t timeout)
{
	return radiant_channel_search_timeout_set(channel, timeout);
}

radiant_ant_err_t radiant_ant_channel_low_priority_rx_search_timeout_set(uint8_t channel,
							   uint8_t timeout)
{
	return radiant_channel_lp_search_timeout_set(channel, timeout);
}

radiant_ant_err_t radiant_ant_channel_radio_crc_mode_set(uint8_t channel, uint8_t mode)
{
	return radiant_channel_crc_mode_set(channel, mode);
}

radiant_ant_err_t radiant_ant_auto_freq_hop_table_set(uint8_t channel, uint8_t freq0,
					uint8_t freq1, uint8_t freq2)
{
	return radiant_channel_freq_hop_table_set(channel, freq0, freq1, freq2);
}

radiant_ant_err_t radiant_ant_enhanced_channel_spacing_enable(uint8_t enable)
{
	/* Device-wide and unmodeled: only enable == 0 (the default) is honest to accept. */
	return (enable == 0u) ? (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR
			      : (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
}

/* ---------------------------------------------------------------------------
 * Search behaviour
 * ---------------------------------------------------------------------------
 */

radiant_ant_err_t radiant_ant_search_waveform_set(uint8_t channel, uint16_t waveform)
{
	return radiant_channel_search_waveform_set(channel, waveform);
}

radiant_ant_err_t radiant_ant_prox_search_set(uint8_t channel, uint8_t threshold,
				uint8_t custom)
{
	const struct radiant_radio_caps *caps = radiant_radio_caps_get();
	radiant_ant_err_t rc;
	unsigned int      key;
	int8_t            dbm = 0;

	k_mutex_lock(&api_lock, K_FOREVER);
	/*
	 * A radio with no RSSI on its frames cannot run the gate, so a
	 * non-zero threshold is refused there (radiant_channel.h).
	 *
	 * A channel already searching takes the new threshold at once.
	 * api_search_begin() copies it into the search record only when a
	 * search starts, so without this a 0x71 sent after the open returned OK
	 * and whether it applied came down to timing. Store and push under the
	 * critical section: the acquisition (radio interrupt) clears the stored
	 * threshold and the record together, so neither lands between them.
	 * A channel that is tracking just stores it for its next search.
	 */
	key = radiant_event_crit_enter();
	rc = radiant_channel_prox_search_set(channel, threshold, custom,
					     caps != NULL && caps->has_rssi);
	if (rc == RADIANT_CH_OK &&
	    radiant_channel_state_get(channel) == RADIANT_CH_STATE_SEARCHING &&
	    radiant_channel_prox_min_rssi(channel, &dbm) == RADIANT_CH_OK) {
		(void)radiant_search_set_min_rssi(&api_search, channel, dbm);
	}
	radiant_event_crit_exit(key);
	k_mutex_unlock(&api_lock);

	return rc;
}

radiant_ant_err_t radiant_ant_search_channel_priority_set(uint8_t channel, uint8_t priority)
{
	return radiant_channel_search_priority_set(channel, priority);
}

radiant_ant_err_t radiant_ant_search_channel_priority_get(uint8_t channel, uint8_t *priority)
{
	return radiant_channel_search_priority_get(channel, priority);
}

radiant_ant_err_t radiant_ant_active_search_sharing_cycles_set(uint8_t channel,
						 uint8_t cycles)
{
	return radiant_channel_sharing_cycles_set(channel, cycles);
}

radiant_ant_err_t radiant_ant_active_search_sharing_cycles_get(uint8_t channel,
						 uint8_t *cycles)
{
	return radiant_channel_sharing_cycles_get(channel, cycles);
}

radiant_ant_err_t radiant_ant_id_list_add(uint8_t channel, const uint8_t *device_id,
			    uint8_t index)
{
	if (!api_ch_valid(channel)) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE;
	}
	if (device_id == NULL) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE;
	}
	/* No open-channel refusal: see radiant_ant_id_list_config(). */
	if (index >= API_ID_LIST_MAX) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_LIST_ID;
	}

	/* One aligned word store, so an interrupt preempting this sees the old
	 * entry or the new one. */
	uint32_t w;

	BUILD_ASSERT(API_ID_LIST_BYTES == sizeof(w));
	memcpy(&w, device_id, sizeof(w));
	k_mutex_lock(&api_lock, K_FOREVER);
	*(volatile uint32_t *)&api_ch[channel].id_list[index] = w;
	k_mutex_unlock(&api_lock);
	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}

radiant_ant_err_t radiant_ant_id_list_config(uint8_t channel, uint8_t size, uint8_t inc_exc)
{
	struct api_chan *c;
	bool exclude = (inc_exc != 0u);

	if (!api_ch_valid(channel)) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE;
	}
	if (size > API_ID_LIST_MAX) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_LIST_ID;
	}

	/*
	 * Accepted on an open channel: the Android ANT stack rewrites its exclusion
	 * list while searching, and a retail stick accepts this (Rev 5.1 sec
	 * 9.5.2.10/12 sets no channel-state condition). The list is consulted only at
	 * steer, offer and acquire time, so a change leaves a tracking channel alone.
	 *
	 * Store order matters for api_id_list_permits() in an interrupt: when the
	 * include/exclude sense flips, the list is switched off first and back on last,
	 * so no reader pairs old entries with the new sense. Off admits anything for
	 * those few instructions; api_search_acquired() re-checks against the result.
	 */
	c = &api_ch[channel];
	k_mutex_lock(&api_lock, K_FOREVER);
	if (c->id_list_exclude != exclude) {
		*(volatile uint8_t *)&c->id_list_size = 0u;
		compiler_barrier();
		*(volatile bool *)&c->id_list_exclude = exclude;
		compiler_barrier();
	}
	*(volatile uint8_t *)&c->id_list_size = size;
	k_mutex_unlock(&api_lock);
	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}

#if defined(CONFIG_ZTEST)
void radiant_ant_test_id_list_get(uint8_t ch, uint32_t *entry0, uint8_t *size,
			   bool *exclude)
{
	k_mutex_lock(&api_lock, K_FOREVER);
	*entry0 = api_ch[ch].id_list[0];
	*size = api_ch[ch].id_list_size;
	*exclude = api_ch[ch].id_list_exclude;
	k_mutex_unlock(&api_lock);
}
#endif

/* ---------------------------------------------------------------------------
 * Networks and keys (ADR 0029)
 * ---------------------------------------------------------------------------
 */

radiant_ant_err_t radiant_ant_network_address_set(uint8_t network, const uint8_t *key)
{
	uint8_t addr[RADIANT_NET_ADDR_LEN];
	uint8_t sweep_was[RADIANT_NET_ADDR_LEN];
	bool    native;
	bool    changed;
	bool    first_key;
	unsigned int ckey;

	if (network >= API_NETWORKS) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_NETWORK_NUMBER;
	}
	if (key == NULL) {
		api_stats.key_rejects++;
		radiant_ant_health_note(RADIANT_ANT_HEALTH_KEY_REJECT);
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	}

	/* The known-key table (published keys only) first; every other key
	 * gets the RadiANT-native address. */
	native = !api_known_key_addr(key, addr);
	if (native) {
		radiant_net_addr_native(key, addr);
	}

	k_mutex_lock(&api_lock, K_FOREVER);
	memcpy(sweep_was, api_net_addr[api_search_net()], sizeof(sweep_was));
	first_key = !api_net_valid[api_search_net()];
	changed = !api_net_valid[network] ||
		  memcmp(api_net_addr[network], addr, sizeof(addr)) != 0;

	/* A re-key with a different key takes effect: channels read their
	 * network's address at every post (api_net_addr_for()), and the radio
	 * interrupt reads it per tracked frame, so no torn write. */
	ckey = radiant_event_crit_enter();
	memcpy(api_net_addr[network], addr, sizeof(addr));
	radiant_event_crit_exit(ckey);
	/* The only place this is ever set. Everything above this line can fail,
	 * and each failure path returns without reaching here. */
	api_net_valid[network] = true;

	/* A searching channel on this network chose whether to declare its RF
	 * from the old address (api_search_begin()); drop it from the sweep and
	 * the next pump re-begins it against the new one. An open channel's
	 * transfer engine copied the address at open (api_xfer_setup()): if it
	 * is idle, give it the new address and filter together now; a busy one
	 * keeps the old pair, consistent, until its next acquisition or held
	 * command (api_xfer_refresh_id()). Under the critical section, since
	 * the engine is also driven from the radio interrupt. */
	if (changed) { /* always so when first_key: that network had no key */
		for (uint8_t ch = 0u; ch < API_CHANNELS; ch++) {
			if (radiant_channel_network_get(ch) != network) {
				/* The first key anywhere also ends the keyless
				 * era for every UNKEYED network: its searches
				 * declared their RF (api_search_begin()'s
				 * `addressed`) and must stop steering the sweep.
				 * The sweep's address may not change (the public
				 * key is the 5B 25 it already heard), so no
				 * re-init would re-begin them. */
				if (first_key && !api_net_keyed(ch) &&
				    radiant_search_end(&api_search, ch) ==
					    RADIANT_SEARCH_OK) {
					api_pump_kick_locked();
				}
				continue;
			}
			if (radiant_search_end(&api_search, ch) == RADIANT_SEARCH_OK) {
				api_pump_kick_locked();
			}
			if (api_xfer[ch].ready) {
				ckey = radiant_event_crit_enter();
				api_xfer_refresh_id(ch);
				radiant_event_crit_exit(ckey);
			}
		}
	}

	if (native) {
		api_stats.native_keys++;
		radiant_ant_health_note(RADIANT_ANT_HEALTH_NATIVE_KEY);
		if (changed) {
			LOG_INF("network %u: RadiANT-native address %02X %02X "
				"(RadiANT-only; Garmin ANT devices on this key "
				"will not be heard)",
				network, addr[0], addr[1]);
		}
	}

	/* The sweep's address is fixed at radiant_search_init(), so a re-init is
	 * owed only when the address the sweep should hear has changed. Keys on
	 * other networks (Zwift's networks 1 and 2 at startup) leave it alone, and
	 * the sweep keeps its phase and seen cache. Never under a live carrier,
	 * which would orphan that request: the re-init waits for the next pump
	 * with no carrier. */
	if (memcmp(sweep_was, api_net_addr[api_search_net()], sizeof(sweep_was)) != 0) {
		if (api_search_slot == RADIANT_SCHED_CH_NONE) {
			struct radiant_search_cfg scfg;

			api_search_cfg_build(&scfg);
			(void)radiant_search_init(&api_search, &scfg,
					      &api_search_cbs, NULL);
			api_search_reinit_pending = false;
			api_stats.search_reinits++;
			api_pump_kick_locked();
		} else {
			api_search_reinit_pending = true;
		}
	}
	k_mutex_unlock(&api_lock);

	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}

/* ---------------------------------------------------------------------------
 * Library configuration
 * ---------------------------------------------------------------------------
 */

radiant_ant_err_t radiant_ant_lib_config_set(uint8_t config)
{
	return radiant_event_lib_config_set(config);
}

radiant_ant_err_t radiant_ant_lib_config_clear(uint8_t config)
{
	return radiant_event_lib_config_clear(config);
}

radiant_ant_err_t radiant_ant_lib_config_get(uint8_t *config)
{
	return radiant_event_lib_config_get(config);
}

radiant_ant_err_t radiant_ant_event_filtering_set(uint16_t filter)
{
	return radiant_event_filter_set(filter);
}

radiant_ant_err_t radiant_ant_event_filtering_get(uint16_t *filter)
{
	return radiant_event_filter_get(filter);
}

#if !defined(CONFIG_RADIANT_PORT_BAREMETAL)
radiant_ant_err_t radiant_ant_adv_burst_config_set(const uint8_t *config, uint8_t size)
{
	/* Size 8 minimum, 11 maximum. Reject rather than pad, so a bridge bug is visible. */
	if (config == NULL || size < 8u || size > sizeof(api_adv_burst)) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	}

	memset(api_adv_burst, 0, sizeof(api_adv_burst));
	memcpy(api_adv_burst, config, size);
	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}

radiant_ant_err_t radiant_ant_adv_burst_config_get(uint8_t request_type, uint8_t *config)
{
	if (config == NULL) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	}

	/* Two lengths: the caller sizes its buffer from request_type alone, so
	 * the wrong one shifts fields. */
	if (request_type != 0u) {
		memcpy(config, &api_adv_burst[1], sizeof(api_adv_burst) - 1u);
	} else {
		memset(config, 0,
		       RADIANT_WIRE_MESG_CONFIG_ADV_BURST_REQ_CAPABILITIES_SIZE);
		/* radiant_burst.c sends 8-byte packets on air, so 8 is reported as the
		 * maximum packet size. ANT Message Protocol and Usage Rev 5.1:
		 * sec 9.5.7.7 p.123 defines the capability
		 * maximum as a size the device can send or receive, and sec 9.5.2.27
		 * pp.82-83 allows a smaller maximum. Config set still accepts
		 * 16/24-byte host blocks; they are fragmented into 8-byte packets. */
		config[0] = (uint8_t)RADIANT_WIRE_ADV_BURST_MODES_SIZE_8_BYTES;
		/* Supported modes: none. Nothing hops, so advertising hopping would
		 * mislead a host. */
		config[1] = 0u;
	}
	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}

radiant_ant_err_t radiant_ant_sdu_mask_set(uint8_t mask_index, const uint8_t *mask)
{
	if (mask_index >= API_SDU_MASKS || mask == NULL) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	}
	memcpy(api_sdu_mask[mask_index], mask, RADIANT_WIRE_ANT_MAX_PAYLOAD_SIZE);
	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}

radiant_ant_err_t radiant_ant_sdu_mask_get(uint8_t mask_index, uint8_t *mask)
{
	if (mask_index >= API_SDU_MASKS || mask == NULL) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	}
	memcpy(mask, api_sdu_mask[mask_index], RADIANT_WIRE_ANT_MAX_PAYLOAD_SIZE);
	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}
#endif /* !CONFIG_RADIANT_PORT_BAREMETAL */

radiant_ant_err_t radiant_ant_sdu_mask_config(uint8_t channel, uint8_t mask_config)
{
	/* A bad channel is INVALID_MESSAGE, a bad mask
	 * INVALID_PARAMETER_PROVIDED. The ack-data bit is masked off first. */
	if (!api_ch_valid(channel)) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE;
	}
	if (mask_config != (uint8_t)RADIANT_WIRE_INVALID_SDU_MASK &&
	    (uint8_t)(mask_config & (uint8_t)~RADIANT_WIRE_SDU_MASK_ACK_CONFIG_BIT) >=
		    API_SDU_MASKS) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	}

	return radiant_channel_sdu_mask_config_set(channel, mask_config);
}

/* ---------------------------------------------------------------------------
 * Data transfer
 * ---------------------------------------------------------------------------
 */

radiant_ant_err_t radiant_ant_broadcast_message_tx(uint8_t channel, uint8_t size,
				     const uint8_t *data)
{
	if (!api_ch_valid(channel) || data == NULL ||
	    size != (uint8_t)RADIANT_WIRE_ANT_MAX_PAYLOAD_SIZE) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE;
	}
	if (!radiant_channel_is_open(channel)) {
		return (radiant_ant_err_t)RADIANT_WIRE_CHANNEL_NOT_OPENED;
	}
	/* Compare the whole type nibble: masking only the master bit would read
	 * MASTER_TX_ONLY (0x50) as SLAVE_RX_ONLY (0x40). */
	if ((uint8_t)(radiant_channel_type_get(channel) &
		      (uint8_t)RADIANT_CH_STATUS_TYPE_MASK) ==
	    (uint8_t)RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY) {
		return (radiant_ant_err_t)RADIANT_WIRE_CHANNEL_IN_WRONG_STATE;
	}

	k_mutex_lock(&api_lock, K_FOREVER);
	/*
	 * Refused only while a transfer this host started owns the channel. A write
	 * during TX_REPLY (acknowledging a peer) is accepted: the reply copied its
	 * payload when the frame arrived, and this write goes out on the next slot.
	 * Under the crit section, since the radio IRQ reads bcast.
	 */
	unsigned int key = radiant_event_crit_enter();
	enum radiant_transfer_state st = radiant_transfer_state(&api_xfer[channel]);

	/* WAIT_NEXT is treated like TX_REPLY: each new packet's acknowledgement
	 * copies bcast afresh. */
	if (st != RADIANT_TRANSFER_STATE_IDLE &&
	    st != RADIANT_TRANSFER_STATE_TX_REPLY &&
	    st != RADIANT_TRANSFER_STATE_WAIT_NEXT) {
		radiant_event_crit_exit(key);
		k_mutex_unlock(&api_lock);
		return (radiant_ant_err_t)RADIANT_WIRE_TRANSFER_IN_PROGRESS;
	}

	/* Copied before return. One payload per slot: a second write before the
	 * slot fires replaces the first. */
	memcpy(api_ch[channel].bcast, data, RADIANT_WIRE_ANT_MAX_PAYLOAD_SIZE);
	api_ch[channel].bcast_valid = true;
	api_ch[channel].bcast_pending = true;
	api_shared_learn(channel, data);
	api_ch[channel].bcast_gen++;
#if defined(CONFIG_RADIANT_MASTER_BROADCAST_REPLACES_REPEAT) ||                                    \
	defined(CONFIG_RADIANT_MASTER_LATE_WRITE)
	bool after_xfer = api_ch[channel].last_tx_newer;
#endif
	/* A host write supersedes the repeat of the last transfer packet. */
	api_ch[channel].last_tx_newer = false;
	radiant_event_crit_exit(key);

#if defined(CONFIG_RADIANT_MASTER_BROADCAST_REPLACES_REPEAT) ||                                    \
	defined(CONFIG_RADIANT_MASTER_LATE_WRITE)
	/* And goes out in the slot already booked. */
	api_bcast_replace_booked(channel, after_xfer);
#endif

	/* Once per slot on a master: wake the thread only if this pass left it
	 * something sooner than what it sleeps on (a refused post). */
	api_pump_locked();
	radiant_ant_kick_locked();
	k_mutex_unlock(&api_lock);

	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}

/*
 * Transmit instant of an originated transfer, resolved from the channel's own grid.
 * radiant_transfer_submit() takes a slave's reply instant as the master's t_sync plus
 * RADIANT_TRANSFER_SLOT_REPLY_US, and a master's own slot instant. Passing
 * RADIANT_TIME_NEVER put the packet at an arbitrary phase of the period, where a
 * peer listening for a few hundred microseconds almost never hears it. The cost
 * is up to one channel period of latency; an acknowledged transfer is a slotted
 * exchange, so it cannot be sent early. The slot is later than `after`, the
 * attempt this one repeats, or 0 for a first one: a packet that gave its slot up
 * unsent does so while the slot is still ahead.
 *
 * A tracking slave has no instant to give: packet 0 waits for the master's frame
 * (RADIANT_TRANSFER_AT_SLOT; ADR 0021 decision 14), as Rev 5.1 sec 9.5.5.2 has it: sent
 * "immediately after a message is received from the master".
 *
 * False on a channel that is closing or closed, and when the grid has no slot
 * left to reach: the clock is more than
 * API_XFER_SLIP_MAX steps behind. Only a searching channel gets there, since
 * nothing moves its clock, and past that the phase is a guess. *at is then in
 * the past and must not be posted: it was, and the scheduler refused it at once
 * (MISSED), so a sender that retries on TX_FAILED spun about once a millisecond,
 * each post replacing the scan chunk that would have reacquired the master
 * (bench 2026-12-21, B3: 5995 attempts in 30 s, none on the air).
 */
#define API_XFER_SLIP_MAX 16u

static bool api_xfer_t_sync_for(uint8_t ch, radiant_time_t after, radiant_time_t *at)
{
	const struct radiant_radio_caps *caps = radiant_radio_caps_get();
	radiant_time_t                   slot = radiant_channel_next_slot(ch);
	radiant_time_t                   reply = 0u;
	radiant_time_t                   earliest;
	uint16_t                         period_counts = 0u;
	uint32_t                         lead;

	/* No grid to sit on (a slave that has not heard its master, or a master
	 * that has not transmitted yet): send as soon as the backend can. A
	 * channel leaving the air has none either, and starts nothing. */
	if (slot == RADIANT_TIME_NEVER) {
		*at = RADIANT_TIME_NEVER;
		return radiant_channel_state_get(ch) == RADIANT_CH_STATE_SEARCHING ||
		       radiant_channel_state_get(ch) == RADIANT_CH_STATE_TRACKING;
	}

	/* A slave replies in its master's reply window: the master's expected
	 * t_sync plus the 2190 us turnaround. */
	if (!radiant_channel_is_master(ch)) {
		if (radiant_channel_state_get(ch) == RADIANT_CH_STATE_TRACKING) {
			*at = RADIANT_TRANSFER_AT_SLOT;
			return true;
		}
		reply = (radiant_time_t)RADIANT_TRANSFER_SLOT_REPLY_US;
		slot += reply;
	}

	/*
	 * Far enough out to arm: radiant_transfer_submit() does not clamp an explicit
	 * instant, and a refused one reaches the host as TRANSFER_IN_ERROR. Slipping a
	 * period keeps the same phase, so it costs only latency.
	 */
	lead = (caps != NULL) ? (uint32_t)API_OWN_SLOT_LEAD_US(ch, caps) : 0u;
	earliest = radiant_radio_now() + (radiant_time_t)lead +
		   (radiant_time_t)RADIANT_TRANSFER_ARM_SLACK_US;
#if defined(CONFIG_RADIANT_BURST_GIVE_WAY)
	if (earliest <= after) {
		earliest = after + 1u;
	}
#else
	ARG_UNUSED(after);
#endif

	if (slot < earliest &&
	    radiant_channel_period_get(ch, &period_counts) == RADIANT_CH_OK &&
	    period_counts != 0u) {
		uint32_t n;

		/* Whole steps of the channel's own grid (radiant_channel_slot_after()):
		 * a thinned master slips to the next slot it keeps, since one period
		 * on is a slot its standby listeners do not hear; and a slot with a
		 * fast-beacon offset has its own. A loop, since one step may not clear the arm
		 * lead at a short period. Bounded: radiant_time_t wraps, so the
		 * comparison is not a true ordering near the wrap. */
		for (n = 1u; n <= API_XFER_SLIP_MAX && slot < earliest; n++) {
			slot = radiant_channel_slot_after(ch, n) + reply;
		}
	}

	*at = slot;
	return slot >= earliest;
}

#if defined(CONFIG_RADIANT_SEC)
/*
 * A keyed master refuses host acknowledged data and bursts: they would carry
 * the host's plaintext on a channel whose broadcasts are protected, and look
 * like part of that stream. A slave's acked data is its own traffic. No host
 * opt-in exists (docs/radiant-security.md section 3.2). Caller holds api_lock.
 */
static bool api_sec_master_refuses(uint8_t ch)
{
	return radiant_channel_is_master(ch) &&
	       radiant_sec_channel_is_secured(ch);
}
#endif

#if defined(CONFIG_RADIANT_SEC_HOST_MESSAGES)
/*
 * The other half of api_sec_master_refuses(): a master with host acked data
 * or a burst block already accepted must not be keyed by 0xF2, or that
 * transfer goes out in plaintext on a channel the host now believes is
 * protected. Reads the state radiant_ant_acknowledge_message_tx() refuses on, in the
 * same crit section (the radio interrupt moves both). Caller holds api_lock,
 * which serialises it against the acked and burst entry points.
 */
bool radiant_ant_master_xfer_busy(uint8_t ch)
{
	unsigned int key;
	bool         busy;

	if (!api_ch_valid(ch) || !radiant_channel_is_master(ch)) {
		return false;
	}
	key = radiant_event_crit_enter();
	busy = api_ch[ch].ack_pending ||
	       !radiant_transfer_is_idle(&api_xfer[ch]);
	radiant_event_crit_exit(key);
	return busy;
}

/*
 * 0xF1 (review 2026-11-17 item 2): on a master, a changed policy is the one on
 * the air from the moment radiant_ant_sec_policy_set() returns OK. The next slot is
 * built up to a period ahead and its bytes double as the ack payload, so both
 * are taken back: the master's scheduled slot is cancelled (a frame already on
 * the air is cut short on nRF; on TI RF_flushCmd is asynchronous and it may
 * complete) and the ack payload is dropped, then the pump posts again.
 * radiant_sec withholds the cancelled slot's re-post (tx_last_stale) and builds
 * the next under the new policy, so a change costs at most one silent slot.
 *
 * Refused (ESTATE, nothing changed) while the transfer engine holds host data
 * or a reply accepted under the old policy, the check 0xF2 makes. radiant_sec
 * asks radiant_sec_policy_changing() before it writes a changed tuple, so the
 * refusal comes before any write and the flush in the same crit section as
 * the write: the radio interrupt - which posts an unsecured master's next slot
 * and reads the ack payload - sees the old policy with its slot or the new one
 * with none. An identical tuple never asks, and a slave is never refused or
 * flushed. Caller holds api_lock.
 *
 * Both cold: host commands in the one file built at -O2 for its radio
 * callbacks, where they would otherwise grow to about twice their -Os size
 * against the security text budget.
 */
enum { POLICY_IDLE = 0, POLICY_ASKED, POLICY_FLUSHED };
static uint8_t api_sec_policy;

/* The take-back itself, shared by 0xF1 and 0xF2, in a crit section of its own
 * (0xF1's nests inside configure's). Not inlined: one copy for both. */
static __attribute__((cold, noinline)) void api_sec_take_back(uint8_t ch)
{
	unsigned int key = radiant_event_crit_enter();

	(void)radiant_sched_cancel(ch);
	api_bind_rejected(ch);
	api_ch[ch].sec_pay_valid = false;
	api_sec_policy = POLICY_FLUSHED;
	radiant_event_crit_exit(key);
}

/*
 * radiant_sec asks before it writes a changed tuple; inside
 * radiant_ant_sec_policy_set() only, so a direct radiant_sec_configure() keeps its
 * plain meaning. With the engine idle, a master's slot holds its staged
 * MASTER_TX or its turnaround, and either goes: the cancel is silent, so the
 * binding goes too (api_search_cut_locked()).
 */
__attribute__((cold)) int radiant_sec_policy_changing(uint8_t ch)
{
	/* is_master() also bounds ch for the api_ch[] use below. */
	if (api_sec_policy == POLICY_IDLE || !radiant_channel_is_master(ch)) {
		return RADIANT_SEC_OK;
	}
	if (radiant_ant_master_xfer_busy(ch)) {
		return RADIANT_SEC_ESTATE;
	}
	/* The engine's saved reply needs nothing: an idle engine's is reached
	 * only by radiant_transfer_reply_retransmit(), which radiant_ant never calls,
	 * and every other use is inside a burst, which is refused above. */
	api_sec_take_back(ch);
	return RADIANT_SEC_OK;
}

__attribute__((cold)) int radiant_ant_sec_policy_set(uint8_t ch, uint8_t switches,
					      uint8_t w, uint8_t page_lo,
					      uint8_t page_hi)
{
	unsigned int key = radiant_event_crit_enter();
	int          rc;

	api_sec_policy = POLICY_ASKED;
	rc = radiant_sec_configure(ch, switches, w, page_lo, page_hi);
	radiant_event_crit_exit(key);
	if (api_sec_policy == POLICY_FLUSHED) {
#if defined(CONFIG_ZTEST)
		radiant_ant_test_take_back_seam(ch);
#endif
		api_pump_kick_locked();
	}
	api_sec_policy = POLICY_IDLE;
	return rc;
}

/*
 * 0xF2 (review 2026-11-20 item C): a real rekey on a secured master takes back
 * the staged slot and ack payload the same way, since both are ciphertext
 * under the old keys - the old key holder's to read and, under X_AUTH, to
 * verify, after the host was told the new key is in. radiant_sec cues
 * radiant_sec_key_replacing() before it destroys the old root, inside
 * radiant_ant_sec_key_replace() only: pairing installs its keys with
 * radiant_sec_set_key() directly, inside its own exchange on the channel. The
 * busy refusal is the adapter's, before set_key (radiant_ant_master_xfer_busy()). A
 * slave, an unsecured master (its slot is plaintext the policy allows) and an
 * identical key are left alone. The new root leaves the channel pending, so
 * the pump's re-post is withheld until 0xF3; set_key's crypto runs outside the
 * crit section, which holds the flush alone - the radio interrupt reads the
 * ack payload, and only the pump (under api_lock, held here) posts a secured
 * master. The TI RF_flushCmd caveat above applies.
 */
__attribute__((cold)) void radiant_sec_key_replacing(uint8_t ch)
{
	/* is_master() also bounds ch for the api_ch[] use. */
	if (api_sec_policy != POLICY_IDLE && radiant_channel_is_master(ch) &&
	    radiant_sec_channel_is_secured(ch)) {
		api_sec_take_back(ch);
	}
}

__attribute__((cold)) int radiant_ant_sec_key_replace(uint8_t ch, const uint8_t *root,
					       size_t bits, uint16_t base_devnum)
{
	int rc;

	api_sec_policy = POLICY_ASKED;
	rc = radiant_sec_set_key(ch, root, bits, base_devnum);
	if (api_sec_policy == POLICY_FLUSHED) {
#if defined(CONFIG_ZTEST)
		radiant_ant_test_take_back_seam(ch);
#endif
		api_pump_kick_locked();
	}
	api_sec_policy = POLICY_IDLE;
	return rc;
}
#endif

radiant_ant_err_t radiant_ant_acknowledge_message_tx(uint8_t channel, uint8_t size,
				       const uint8_t *data)
{
	radiant_ant_err_t err;
	int        rc;

	if (!api_ch_valid(channel) || data == NULL ||
	    size != (uint8_t)RADIANT_TRANSFER_PKT_BYTES) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE;
	}
	if (!radiant_channel_is_open(channel)) {
		return (radiant_ant_err_t)RADIANT_WIRE_CHANNEL_NOT_OPENED;
	}
	if (radiant_channel_type_get(channel) == RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY ||
	    radiant_channel_type_get(channel) == RADIANT_WIRE_CHANNEL_TYPE_MASTER_TX_ONLY) {
		return (radiant_ant_err_t)RADIANT_WIRE_CHANNEL_IN_WRONG_STATE;
	}

	k_mutex_lock(&api_lock, K_FOREVER);
#if defined(CONFIG_RADIANT_SEC)
	/* A secured master sends no host plaintext beside its protected
	 * stream. Checked under api_lock, which serialises keying. */
	if (api_sec_master_refuses(channel)) {
		k_mutex_unlock(&api_lock);
		return (radiant_ant_err_t)RADIANT_WIRE_CHANNEL_IN_WRONG_STATE;
	}
#endif
	unsigned int key = radiant_event_crit_enter();
	if (api_ch[channel].ack_pending ||
	    !radiant_transfer_is_idle(&api_xfer[channel])) {
		radiant_event_crit_exit(key);
		k_mutex_unlock(&api_lock);
		return (radiant_ant_err_t)RADIANT_WIRE_TRANSFER_IN_PROGRESS;
	}
	api_xfer_refresh_id(channel);
	/* A shared slave sends only from a master frame carrying its address
	 * (sec 5.6); the projected slot below answers whatever frame comes
	 * next, so a shared slave that cannot hold the write refuses it. */
	if (api_is_shared_slave(channel) &&
	    (!api_xfer[channel].ready || radiant_sec_channel_is_secured(channel))) {
		radiant_event_crit_exit(key);
		k_mutex_unlock(&api_lock);
		return (radiant_ant_err_t)RADIANT_WIRE_CHANNEL_IN_WRONG_STATE;
	}
	/* A secured channel takes the projected slot below, never a received
	 * frame (see api_ack_pending_send()). */
	if (!radiant_channel_is_master(channel) && api_xfer[channel].ready &&
	    !radiant_sec_channel_is_secured(channel)) {
		uint16_t counts = 0u;
		radiant_time_t wait = RADIANT_API_XFER_WATCHDOG_MS * 1000u;

		(void)radiant_channel_period_get(channel, &counts);
		radiant_time_t periods = RADIANT_API_ACK_OPENER_PERIODS *
					 radiant_channel_counts_to_us(counts);
		if (periods > wait) {
			wait = periods;
		}
		memcpy(api_ch[channel].ack_data, data, size);
		api_ch[channel].ack_deadline = radiant_radio_now() + wait;
		api_ch[channel].ack_pending = true;
		api_shared_learn(channel, data);
		radiant_event_crit_exit(key);
		/* Nothing is posted (the next master frame sends it), but its
		 * expiry is a deadline the event thread must now wake for. */
		k_sem_give(&api_event_sem);
		k_mutex_unlock(&api_lock);
		return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
	}
	radiant_time_t at;

	if (!api_xfer_t_sync_for(channel, 0u, &at)) {
		api_stats.xfer_no_slot++;
		radiant_event_crit_exit(key);
		k_mutex_unlock(&api_lock);
		return (radiant_ant_err_t)RADIANT_WIRE_TRANSFER_IN_ERROR;
	}
	rc = radiant_transfer_ack_data(&api_xfer[channel], data, size, at);
	if (rc == RADIANT_TRANSFER_OK) {
		api_xfer_superseded(channel);
	}
	radiant_event_crit_exit(key);
	err = api_xfer_err(rc);
	if (rc == RADIANT_TRANSFER_OK) {
		api_pump_kick_locked();
	}
	k_mutex_unlock(&api_lock);

	return err;
}

radiant_ant_err_t radiant_ant_burst_tx(uint8_t channel, uint16_t size, uint8_t *data,
			 uint8_t segment)
{
	radiant_ant_err_t err;
	int        rc;
	bool       was_idle;
	bool       takes_slot;

	if (!api_ch_valid(channel) || data == NULL) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE;
	}
	if (size != 8u && size != 16u && size != 24u) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE;
	}
	/* Refuse blocks over 8 bytes until advanced burst is enabled:
	 * accepting and never sending is worse. */
	if (size > 8u && !API_ADV_BURST_ON()) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE;
	}
	if (!radiant_channel_is_open(channel)) {
		return (radiant_ant_err_t)RADIANT_WIRE_CHANNEL_NOT_OPENED;
	}
	/* As radiant_ant_acknowledge_message_tx(): SLAVE_RX_ONLY never transmits;
	 * MASTER_TX_ONLY never listens for the acknowledgement. */
	if (radiant_channel_type_get(channel) == RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY ||
	    radiant_channel_type_get(channel) == RADIANT_WIRE_CHANNEL_TYPE_MASTER_TX_ONLY) {
		return (radiant_ant_err_t)RADIANT_WIRE_CHANNEL_IN_WRONG_STATE;
	}
	/* A shared slave may burst only into the reverse window of a master
	 * frame carrying its address (MP Rev 5.1 sec 5.6), and the burst
	 * engine places packet 0 after any master frame. Refused rather than
	 * sent out of turn; inbound bursts addressed to it, and a shared
	 * master's bursts, are supported. */
	if (api_is_shared_slave(channel)) {
		return (radiant_ant_err_t)RADIANT_WIRE_CHANNEL_IN_WRONG_STATE;
	}

	k_mutex_lock(&api_lock, K_FOREVER);
#if defined(CONFIG_RADIANT_SEC)
	/* As radiant_ant_acknowledge_message_tx(): every block, START or not. */
	if (api_sec_master_refuses(channel)) {
		k_mutex_unlock(&api_lock);
		return (radiant_ant_err_t)RADIANT_WIRE_CHANNEL_IN_WRONG_STATE;
	}
#endif
	/*
	 * The segment byte is forwarded untouched. On a non-zero return the engine owns
	 * nothing and raises no event for this block (B2), and the bridge has already
	 * released its semaphore, so it must not be released again (B5). Only the START
	 * block is slot-aligned. Later packets are placed by radiant_burst.c from the
	 * preceding acknowledgement, a tighter grid that must not be overridden.
	 */
	unsigned int key = radiant_event_crit_enter();
	if (api_ch[channel].ack_pending) {
		radiant_event_crit_exit(key);
		k_mutex_unlock(&api_lock);
		return (radiant_ant_err_t)RADIANT_WIRE_TRANSFER_IN_PROGRESS;
	}
	api_xfer_refresh_id(channel);
	was_idle = radiant_transfer_is_idle(&api_xfer[channel]);
	/* Between two blocks the engine has nothing posted, so on a searching
	 * channel the pump may have put a scan chunk in the slot: the next block
	 * takes the slot as packet 0 does. A block staged behind a packet still
	 * on the air posts nothing. */
	takes_slot = was_idle || radiant_transfer_state(&api_xfer[channel]) ==
					 RADIANT_TRANSFER_STATE_WAIT_BLOCK;
	radiant_time_t at = RADIANT_TIME_NEVER;

	/* A new burst with no slot to go in is refused, nothing taken and the
	 * search left running: the caller offers it again. A busy engine
	 * refuses a START itself, whatever the instant. */
	if ((segment & RADIANT_ANT_BURST_SEGMENT_START) != 0u &&
	    !api_xfer_t_sync_for(channel, 0u, &at) && was_idle) {
		api_stats.xfer_no_slot++;
		radiant_event_crit_exit(key);
		k_mutex_unlock(&api_lock);
		return (radiant_ant_err_t)RADIANT_WIRE_TRANSFER_IN_ERROR;
	}
	rc = radiant_transfer_burst_block(&api_xfer[channel], data, (uint8_t)size,
				      segment, at);
	if (rc == RADIANT_TRANSFER_OK && takes_slot) {
		api_xfer_superseded(channel);
	}
	radiant_event_crit_exit(key);
	err = api_xfer_err(rc);
	if (rc == RADIANT_TRANSFER_OK) {
		api_pump_kick_locked();
	}
	k_mutex_unlock(&api_lock);

	return err;
}

radiant_ant_err_t radiant_ant_pending_transmit_get(uint8_t channel, uint8_t *pending)
{
	if (!api_ch_valid(channel) || pending == NULL) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE;
	}
	*pending = api_ch[channel].bcast_pending ? 1u : 0u;
	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}

radiant_ant_err_t radiant_ant_pending_transmit_clear(uint8_t channel, uint8_t *success)
{
	if (!api_ch_valid(channel) || success == NULL) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE;
	}

	/* Outcome reported through `success`, not the return value: "nothing to
	 * clear" is not an error. */
	*success = api_ch[channel].bcast_pending ? 1u : 0u;
	api_ch[channel].bcast_pending = false;
	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}

/* ---------------------------------------------------------------------------
 * Status and queries
 * ---------------------------------------------------------------------------
 */

radiant_ant_err_t radiant_ant_capabilities_get(uint8_t *capabilities)
{
	const struct radiant_radio_caps *caps = radiant_radio_caps_get();

	if (capabilities == NULL) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	}

	memset(capabilities, 0, RADIANT_WIRE_MESG_CAPABILITIES_SIZE);

	/* API_CHANNELS matches the radiant modules' sizes (asserted at the top)
	 * and the protocol ceiling (five bits in the burst header). */
	capabilities[RADIANT_WIRE_CAPABILITIES_OFFSET_MAX_CHANNELS] = API_CHANNELS;
	capabilities[RADIANT_WIRE_CAPABILITIES_OFFSET_MAX_NETWORKS] = API_NETWORKS;
	capabilities[RADIANT_WIRE_CAPABILITIES_OFFSET_STANDARD_OPTIONS] = 0x00u;

	/*
	 * The serial-number bit is set only when radiant_ant_serial_number_get() answers, so the
	 * bit and the request cannot disagree. This byte differs from the sdk_ant
	 * reference (0xb2) by exactly 0x08, on purpose.
	 */
	uint32_t serial;
	uint8_t serial_bit =
		(radiant_ant_serial_number_get(&serial) == RADIANT_WIRE_RESPONSE_NO_ERROR) ?
			(uint8_t)RADIANT_WIRE_CAPABILITIES_SERIAL_NUMBER_ENABLED : 0u;

	capabilities[RADIANT_WIRE_CAPABILITIES_OFFSET_ADVANCED_OPTIONS] =
		(uint8_t)(serial_bit |
			  RADIANT_WIRE_CAPABILITIES_NETWORK_ENABLED |
			  RADIANT_WIRE_CAPABILITIES_PER_CHANNEL_TX_POWER_ENABLED |
			  RADIANT_WIRE_CAPABILITIES_LOW_PRIORITY_SEARCH_ENABLED |
			  /* The device ID list really is honoured - consulted
			   * at acquisition in api_id_list_permits(). */
			  RADIANT_WIRE_CAPABILITIES_SEARCH_LIST_ENABLED);

	capabilities[RADIANT_WIRE_CAPABILITIES_OFFSET_ADVANCED_OPTIONS_2] =
		(uint8_t)(RADIANT_WIRE_CAPABILITIES_EXT_MESSAGE_ENABLED |
			  /* Background scan: radiant_search.c implements it as a
			   * first-class part of the sweep. */
			  RADIANT_WIRE_CAPABILITIES_SCAN_MODE_ENABLED |
			  RADIANT_WIRE_CAPABILITIES_EXT_ASSIGN_ENABLED |
			  /* Proximity search (0x71): enforced at the ACQUIRE
			   * claim in radiant_search.c, so only where the radio
			   * reports RSSI - the same test that refuses a
			   * threshold in radiant_ant_prox_search_set(). */
			  ((caps != NULL && caps->has_rssi)
				   ? RADIANT_WIRE_CAPABILITIES_PROX_SEARCH_ENABLED
				   : 0u));

	capabilities[RADIANT_WIRE_CAPABILITIES_OFFSET_MAX_SENSRCORE_CHANNELS] = 0x00u;

	capabilities[RADIANT_WIRE_CAPABILITIES_OFFSET_ADVANCED_OPTIONS_3] =
		(uint8_t)(RADIANT_WIRE_CAPABILITIES_ADVANCED_BURST_ENABLED |
			  /* Honoured: radiant_event.c filters at delivery. */
			  RADIANT_WIRE_CAPABILITIES_EVENT_FILTERING_ENABLED);
	/*
	 * Search sharing (0x10), selective data update (0x40) and encryption (0x80)
	 * are not advertised: the first two are stored but not applied, and the
	 * third is refused by radiant_ant_crypto_channel_enable(). Their commands are still
	 * accepted, since a host with no recovery path is worse off than one whose
	 * setting quietly does nothing.
	 */

	capabilities[RADIANT_WIRE_CAPABILITIES_OFFSET_ADVANCED_OPTIONS_4] = 0x00u;

	/* radiant_ant_channel_open_with_offset() is the real entry point, so the
	 * offset really is honoured. */
	capabilities[RADIANT_WIRE_CAPABILITIES_OFFSET_ADVANCED_OPTIONS_5] =
		(uint8_t)RADIANT_WIRE_CAPABILITIES_CHANNEL_START_OFFSET_ENABLED;

	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}

/* Identifies this build, not an AVN build (the stub reports "STUB0.01B00"). */
static const char api_version[] = "RADIANT0.01B00";
BUILD_ASSERT(sizeof(api_version) <= RADIANT_WIRE_MESG_VERSION_SIZE,
	     "version string does not fit MESG_VERSION_ID");

radiant_ant_err_t radiant_ant_version_get(uint8_t *version)
{
	if (version == NULL) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	}

	memset(version, 0, RADIANT_WIRE_MESG_VERSION_SIZE);
	memcpy(version, api_version, sizeof(api_version));
	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}

radiant_ant_err_t radiant_ant_serial_number_get(uint32_t *serial)
{
	if (serial == NULL) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	}
#if defined(CONFIG_HWINFO)
	/* Last four bytes of the hwinfo device ID, big-endian. On nRF this
	 * matches the last eight hex digits of the USB iSerial. */
	uint8_t id[8];
	ssize_t n = hwinfo_get_device_id(id, sizeof(id));

	if (n >= 4) {
		*serial = sys_get_be32(&id[n - 4]);
		return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
	}
#endif
	return (radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE;
}

radiant_ant_err_t radiant_ant_channel_status_get(uint8_t channel, uint8_t *status)
{
	return radiant_channel_status_get(channel, status);
}

radiant_ant_err_t radiant_ant_channel_id_get(uint8_t channel, uint16_t *device_number,
			       uint8_t *device_type, uint8_t *trans_type)
{
	struct radiant_channel_id id;
	radiant_ant_err_t            rc;

	if (device_number == NULL || device_type == NULL ||
	    trans_type == NULL) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE;
	}

	memset(&id, 0, sizeof(id));
	rc = radiant_channel_id_get(channel, &id);
	if (rc != RADIANT_CH_OK) {
		return rc;
	}

	*device_number = id.device_number;
	*device_type = id.device_type;
	*trans_type = id.trans_type;
	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}

radiant_ant_err_t radiant_ant_channel_period_get(uint8_t channel, uint16_t *period)
{
	return radiant_channel_period_get(channel, period);
}

radiant_ant_err_t radiant_ant_channel_radio_freq_get(uint8_t channel, uint8_t *freq)
{
	return radiant_channel_rf_freq_get(channel, freq);
}

radiant_ant_err_t radiant_ant_channel_radio_crc_mode_get(uint8_t channel, uint8_t *mode)
{
	return radiant_channel_crc_mode_get(channel, mode);
}

/*
 * Encryption stubs: reads succeed, the crypto ID and user data are held, a key is
 * accepted and dropped (nothing would use it), and encrypted modes are refused.
 * ANT+'s AES-CTR is malleable and unauthenticated; see docs/radiant-security.md.
 */

radiant_ant_err_t radiant_ant_crypto_channel_enable(uint8_t channel, uint8_t enable,
				      uint8_t key_num, uint8_t decimation)
{
	(void)decimation;

	if (!api_ch_valid(channel) || key_num >= API_CRYPTO_KEYS) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	}
	if (enable != 0u) {
		/* Not "unimplemented": declined. See the block comment. */
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	}

	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}

radiant_ant_err_t radiant_ant_crypto_key_set(uint8_t key_num, const uint8_t *key)
{
	if (key_num >= API_CRYPTO_KEYS || key == NULL) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	}
	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}

#if !defined(CONFIG_RADIANT_PORT_BAREMETAL)
radiant_ant_err_t radiant_ant_crypto_info_set(uint8_t type, const uint8_t *info)
{
	if (info == NULL) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	}

	/* No length parameter: the bridge bounds the read per type. */
	switch (type) {
	case RADIANT_WIRE_ENCRYPTION_INFO_SET_CRYPTO_ID:
		memcpy(api_crypto_id, info, sizeof(api_crypto_id));
		break;
	case RADIANT_WIRE_ENCRYPTION_INFO_SET_CUSTOM_USER_DATA:
		memcpy(api_crypto_user, info, sizeof(api_crypto_user));
		break;
	case RADIANT_WIRE_ENCRYPTION_INFO_SET_RNG_SEED:
		/* Accepted and dropped. The bridge refuses to send this one
		 * because no size is defined for it anywhere. */
		break;
	default:
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	}
	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}

radiant_ant_err_t radiant_ant_crypto_info_get(uint8_t type, uint8_t *info)
{
	if (info == NULL) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	}

	/* Write only what the type covers: the caller's buffer is sized for the
	 * largest reply, so zeroing it all could overrun. */
	switch (type) {
	case RADIANT_WIRE_ENCRYPTION_INFO_GET_SUPPORTED_MODE:
		info[0] = (uint8_t)RADIANT_WIRE_MAX_SUPPORTED_ENCRYPTION_MODE;
		break;
	case RADIANT_WIRE_ENCRYPTION_INFO_GET_CRYPTO_ID:
		memcpy(info, api_crypto_id, sizeof(api_crypto_id));
		break;
	case RADIANT_WIRE_ENCRYPTION_INFO_GET_CUSTOM_USER_DATA:
		memcpy(info, api_crypto_user, sizeof(api_crypto_user));
		break;
	default:
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	}
	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}
#endif /* !CONFIG_RADIANT_PORT_BAREMETAL */

/* ---------------------------------------------------------------------------
 * Inspection
 * ---------------------------------------------------------------------------
 */

#if RADIANT_COUNTERS
const struct radiant_api_stats *radiant_api_stats_get(void)
{
	return &api_stats;
}
#endif

#if defined(CONFIG_RADIANT_DIAG_COUNTERS)
/* One 0xF7 page: see radiant_diag.h and ADR 0023 for the layout. */
radiant_ant_err_t radiant_ant_diag_page(uint8_t page, uint8_t *out)
{
	uint32_t v[RADIANT_DIAG_FIELDS];
	struct radiant_radio_diag rd;
	uint8_t backend;
	const struct radiant_diag_core *dc = radiant_diag_core_get();

	if (out == NULL || page >= RADIANT_DIAG_PAGES) {
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	}

	/* Every page names its backend, so this runs for each page. */
	for (size_t i = 0; i < ARRAY_SIZE(rd.v); i++) {
		rd.v[i] = RADIANT_DIAG_NOT_MEASURED;
	}
	backend = radiant_radio_diag_get(&rd);

	switch (page) {
	case RADIANT_DIAG_PAGE_API:
		v[0] = api_stats.sched_dones;
		v[1] = api_stats.sched_missed;
		v[2] = api_stats.sched_failed;
		v[3] = api_stats.sched_denied;
		v[4] = api_stats.slots_missed;
		v[5] = api_stats.slots_denied;
		v[6] = api_stats.rx_sched_events;
		v[7] = api_stats.xfer_no_ack;
		break;
	case RADIANT_DIAG_PAGE_MASTER_RX:
		v[0] = dc->mrx_posted;
		v[1] = dc->mrx_refused;
		v[2] = dc->mrx_skipped;
		v[3] = dc->turn_dropped;
		v[4] = dc->mrx_done_ok;
		v[5] = dc->mrx_done_missed;
		v[6] = dc->mrx_done_other;
		v[7] = dc->mrx_frames;
		break;
	case RADIANT_DIAG_PAGE_TRANSFER: {
		const struct radiant_sched_stats *ss = radiant_sched_stats_get();

		v[0] = dc->cont_submits;
		v[1] = dc->cont_late;
		v[2] = dc->turn_seen ? dc->turn_min_us : RADIANT_DIAG_NOT_MEASURED;
		v[3] = dc->turn_seen ? dc->turn_max_us : RADIANT_DIAG_NOT_MEASURED;
		v[4] = dc->tx_expired;
		v[5] = dc->margin_seen ? (uint32_t)dc->tx_margin_min_us
				       : RADIANT_DIAG_NOT_MEASURED;
		v[6] = ss->arm_rejected;
		v[7] = ss->missed;
		break;
	}
	case RADIANT_DIAG_PAGE_BACKEND_A:
	case RADIANT_DIAG_PAGE_BACKEND_B: {
		size_t base = (page == RADIANT_DIAG_PAGE_BACKEND_A)
				      ? 0u : RADIANT_DIAG_FIELDS;

		memcpy(v, &rd.v[base], sizeof(v));
		break;
	}
	case RADIANT_DIAG_PAGE_HANDOFF:
		memcpy(v, &rd.v[RADIANT_RADIO_DIAG_HANDOFF_BASE], 3u * sizeof(v[0]));
		v[RADIANT_DIAG_HANDOFF_TRK_OPEN_LATE] = dc->trk_open_late;
		v[RADIANT_DIAG_HANDOFF_TRK_OPEN_LATE_MAX_US] = dc->trk_open_late_max_us;
		v[RADIANT_DIAG_HANDOFF_TRK_MISSED_BEHIND_SCAN] = dc->trk_missed_behind_scan;
		v[RADIANT_DIAG_HANDOFF_TX_START_MISSED] =
			rd.v[RADIANT_RADIO_DIAG_TX_START_MISSED];
		v[RADIANT_DIAG_HANDOFF_RX_START_MISSED] =
			rd.v[RADIANT_RADIO_DIAG_RX_START_MISSED];
		break;
	case RADIANT_DIAG_PAGE_TIMING:
		v[RADIANT_DIAG_TIMING_DRAIN_MAX_FRAMES] =
			rd.v[RADIANT_RADIO_DIAG_DRAIN_MAX_FRAMES];
		v[RADIANT_DIAG_TIMING_FRAME_MAX_US] = rd.v[RADIANT_RADIO_DIAG_FRAME_MAX_US];
		v[RADIANT_DIAG_TIMING_CRC_MAX_US] = rd.v[RADIANT_RADIO_DIAG_CRC_MAX_US];
		v[RADIANT_DIAG_TIMING_RX_CB_MAX_US] = rd.v[RADIANT_RADIO_DIAG_RX_CB_MAX_US];
		v[RADIANT_DIAG_TIMING_PASS_MAX_US] = dc->pass_max_us;
		v[RADIANT_DIAG_TIMING_PASS_STEPS_MAX] = dc->pass_steps_max;
		v[RADIANT_DIAG_TIMING_PASS_OVER_100US] = dc->pass_over_100us;
		v[RADIANT_DIAG_TIMING_DRAIN_OVER_250US] =
			rd.v[RADIANT_RADIO_DIAG_DRAIN_OVER_250US];
		break;
	case RADIANT_DIAG_PAGE_PASS:
		/* 0-4: the scheduler's per-pass sums, converted from A0 cycles
		 * here (RADIANT_DIAG_NOT_MEASURED where that clock does not run). */
		v[RADIANT_DIAG_PASS_SWEEP_MAX_US] =
			radiant_diag_cycles_to_us(dc->pb_sweep_max_cyc);
		v[RADIANT_DIAG_PASS_DECIDE_MAX_US] =
			radiant_diag_cycles_to_us(dc->pb_decide_max_cyc);
		v[RADIANT_DIAG_PASS_ARM_CALL_MAX_US] =
			radiant_diag_cycles_to_us(dc->pb_arm_max_cyc);
		v[RADIANT_DIAG_PASS_DONE_CB_MAX_US] =
			radiant_diag_cycles_to_us(dc->pb_done_max_cyc);
#if defined(CONFIG_RADIANT_SCHED_BOOKING)
		v[RADIANT_DIAG_PASS_BOOK_MAX_US] =
			radiant_diag_cycles_to_us(dc->pb_book_max_cyc);
#else
		v[RADIANT_DIAG_PASS_BOOK_MAX_US] = RADIANT_DIAG_NOT_MEASURED;
#endif
		v[RADIANT_DIAG_PASS_TO_ARM_MAX_US] =
			rd.v[RADIANT_RADIO_DIAG_PASS_TO_ARM_MAX_US];
		v[RADIANT_DIAG_PASS_ARM_SLACK_MIN_US] =
			rd.v[RADIANT_RADIO_DIAG_ARM_SLACK_MIN_US];
		v[RADIANT_DIAG_PASS_EARLY_ETIME] = rd.v[RADIANT_RADIO_DIAG_EARLY_ETIME];
		break;
	case RADIANT_DIAG_PAGE_RX_INTEGRITY:
#if defined(CONFIG_RADIANT_CRC_REPAIR)
		v[RADIANT_DIAG_RXI_CRC_REPAIRED] = api_stats.crc_repaired;
		v[RADIANT_DIAG_RXI_CRC_UNREPAIRABLE] = api_stats.crc_unrepairable;
		v[RADIANT_DIAG_RXI_CRC_REPAIR_REFUTED] = api_stats.crc_repair_refuted;
		v[RADIANT_DIAG_RXI_CRC_REPAIR_IMPLAUSIBLE] =
			api_stats.crc_repair_implausible;
#else
		v[RADIANT_DIAG_RXI_CRC_REPAIRED] = RADIANT_DIAG_NOT_MEASURED;
		v[RADIANT_DIAG_RXI_CRC_UNREPAIRABLE] = RADIANT_DIAG_NOT_MEASURED;
		v[RADIANT_DIAG_RXI_CRC_REPAIR_REFUTED] = RADIANT_DIAG_NOT_MEASURED;
		v[RADIANT_DIAG_RXI_CRC_REPAIR_IMPLAUSIBLE] = RADIANT_DIAG_NOT_MEASURED;
#endif
		v[RADIANT_DIAG_RXI_LATE_ISR_DROPS] =
			rd.v[RADIANT_RADIO_DIAG_LATE_ISR_DROPS];
		v[RADIANT_DIAG_RXI_END_LATE_MAX_US] =
			rd.v[RADIANT_RADIO_DIAG_END_LATE_MAX_US];
		v[RADIANT_DIAG_RXI_T_SYNC_MAX_US] = rd.v[RADIANT_RADIO_DIAG_T_SYNC_MAX_US];
		v[RADIANT_DIAG_RXI_MATCH_MAX_US] = rd.v[RADIANT_RADIO_DIAG_MATCH_MAX_US];
		break;
	case RADIANT_DIAG_PAGE_SCHED: {
		const struct radiant_sched_stats *ss = radiant_sched_stats_get();

		v[RADIANT_DIAG_SCHED_WINDOWS_MERGED] = ss->windows_merged;
		v[RADIANT_DIAG_SCHED_PREEMPTED] = ss->preempted;
		v[RADIANT_DIAG_SCHED_REPLANS] = ss->replans;
		v[RADIANT_DIAG_SCHED_ARM_REJECTED] = ss->arm_rejected;
		v[RADIANT_DIAG_SCHED_TX_ARMED] = ss->tx_armed;
		v[RADIANT_DIAG_SCHED_STALE_EVENTS] = ss->stale_events;
		v[RADIANT_DIAG_SCHED_SLOTS_COLLIDED] = api_stats.slots_collided;
		v[RADIANT_DIAG_SCHED_TURN_YIELDS] = ss->turn_yields;
		break;
	}
	case RADIANT_DIAG_PAGE_STALE:
		v[RADIANT_DIAG_STALE_RX_FRAME] = dc->stale_rx_frame;
		v[RADIANT_DIAG_STALE_RX_END] = dc->stale_rx_end;
		v[RADIANT_DIAG_STALE_RX_FILTER_INDEX] = dc->stale_rx_filter;
		v[RADIANT_DIAG_STALE_TX] = dc->stale_tx;
#if defined(CONFIG_RADIANT_ED_SCAN)
		v[RADIANT_DIAG_STALE_ED] = dc->stale_ed;
#else
		v[RADIANT_DIAG_STALE_ED] = RADIANT_DIAG_NOT_MEASURED;
#endif
#if defined(CONFIG_RADIANT_DIAG_CRC_BITS)
		v[RADIANT_DIAG_CRC_BIT_DIR] = (uint32_t)api_crc_bits.rx1 |
					      ((uint32_t)api_crc_bits.rx0 << 16);
		v[RADIANT_DIAG_CRC_SYN_0_7] = sys_get_le32(&api_crc_bits.syn[0]);
		v[RADIANT_DIAG_CRC_SYN_8_15] = sys_get_le32(&api_crc_bits.syn[4]);
#else
		v[5] = RADIANT_DIAG_NOT_MEASURED;
		v[6] = RADIANT_DIAG_NOT_MEASURED;
		v[7] = RADIANT_DIAG_NOT_MEASURED;
#endif
		break;
	case RADIANT_DIAG_PAGE_XFER:
		v[RADIANT_DIAG_XFER_WATCHDOGS] = api_stats.xfer_watchdogs;
		v[RADIANT_DIAG_XFER_NO_OPENER] = api_stats.xfer_no_opener;
		v[RADIANT_DIAG_XFER_LOST_TRACK] = api_stats.xfer_pending_lost_track;
		v[RADIANT_DIAG_XFER_REACQUIRED] = api_stats.xfer_pending_reacquired;
		v[RADIANT_DIAG_XFER_BAD_ACK] = api_stats.xfer_bad_ack;
		v[RADIANT_DIAG_XFER_RADIO_FAILED] = api_stats.xfer_radio_failed;
#if defined(CONFIG_RADIANT_CRC_REPAIR)
		v[RADIANT_DIAG_XFER_CRC_REPAIR_UNPROVEN] = api_stats.crc_repair_unproven;
#else
		v[RADIANT_DIAG_XFER_CRC_REPAIR_UNPROVEN] = RADIANT_DIAG_NOT_MEASURED;
#endif
		v[7] = RADIANT_DIAG_NOT_MEASURED;
		break;
	case RADIANT_DIAG_PAGE_SEARCH_A:
	case RADIANT_DIAG_PAGE_SEARCH_B: {
		const struct radiant_search_stats *st =
			radiant_search_get_stats(&api_search);

		if (page == RADIANT_DIAG_PAGE_SEARCH_A) {
			v[0] = st->windows;
			v[1] = st->sets_advanced;
			v[2] = st->sweeps;
			v[3] = st->frames_ok;
			v[4] = st->crc_fail;
			v[5] = st->acquired;
			v[6] = st->scan_reports;
			v[7] = st->timeouts;
		} else {
			v[0] = st->cache_steers;
			v[1] = st->cache_acquires;
			v[2] = st->permit_rejected;
			v[3] = st->rssi_rejected;
			v[4] = st->decode_failed;
			v[5] = st->bad_filter_index;
			v[6] = st->late_events;
#if defined(CONFIG_RADIANT_SEARCH_COVERAGE)
			v[7] = st->sets_advanced_uncovered;
#else
			v[7] = RADIANT_DIAG_NOT_MEASURED;
#endif
		}
		break;
	}
	default:
		return (radiant_ant_err_t)RADIANT_WIRE_INVALID_PARAMETER_PROVIDED;
	}

	out[0] = page;
	out[1] = RADIANT_DIAG_VERSION;
	out[2] = 0u;
	out[3] = backend;
	for (size_t i = 0; i < RADIANT_DIAG_FIELDS; i++) {
		if (v[i] == RADIANT_DIAG_NOT_MEASURED) {
			out[2] |= RADIANT_DIAG_FLAG_UNMEASURED;
		}
		sys_put_le32(v[i], &out[4u + 4u * i]);
	}
	return (radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR;
}
#endif /* CONFIG_RADIANT_DIAG_COUNTERS */

bool radiant_api_ready(void)
{
	return api_inited;
}
