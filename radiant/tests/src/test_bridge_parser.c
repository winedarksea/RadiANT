/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The host-frame parser in apps/common/ant_serial_bridge.c, on its own.
 *
 * The bridge is built with ANT_BRIDGE_PARSER_ONLY, which compiles only
 * process_byte() and its state; dispatch() and the health counter are this
 * file's. The cases are the two ways one lost host byte used to cost more
 * than one frame (archive/benchmarks/2026-11-16-ti-cmd-stall/): a lost LEN
 * byte that made the message id a length, and a lost last byte that made the
 * next frame's SYNC a checksum.
 *
 * Suite bridge_rx_boundary, at the end, drives the bridge thread's stream
 * cursor (rx_cursor_step()) from a fake transport built on the real
 * apps/common/ant_rx_boundary.h: a partial frame left by a host tool that
 * died mid-write is abandoned when the next bytes arrive after an idle gap.
 */

#include <stdint.h>
#include <string.h>

#include <zephyr/ztest.h>

#define ANT_BRIDGE_PARSER_ONLY 1
#define CONFIG_ANT_DONGLE_HEALTH_COUNTERS 1
#define ant_health_note test_parser_health_note
#define ANT_BRIDGE_PROX_SEARCH_SET test_prox_search_set

#include "../../../apps/common/ant_health.h"

static void dispatch(uint8_t msg_id, const uint8_t *body, uint8_t len);

#include <radiant/radiant_ant.h>
#include <radiant/radiant_wire.h>

/* What dispatch()'s 0x71 case hands the API (prox_search_dispatch()). */
static struct {
	unsigned int calls;
	uint8_t      channel;
	uint8_t      threshold;
	uint8_t      custom;
} prox_set;

static radiant_ant_err_t test_prox_search_set(uint8_t channel, uint8_t threshold,
					      uint8_t custom)
{
	prox_set.calls++;
	prox_set.channel = channel;
	prox_set.threshold = threshold;
	prox_set.custom = custom;
	return RADIANT_WIRE_RESPONSE_NO_ERROR;
}

#include "../../../apps/common/ant_serial_bridge.c"

static unsigned int n_dispatched;
static uint8_t last_id;
static uint8_t last_body[RADIANT_WIRE_MAX_SIZE_VALUE];
static uint8_t last_len;
static unsigned int n_desync;
static unsigned int n_csum;

void test_parser_health_note(enum ant_health_counter c)
{
	if (c == ANT_HEALTH_HOST_DESYNC) {
		n_desync++;
	} else if (c == ANT_HEALTH_HOST_CSUM) {
		n_csum++;
	}
}

static void dispatch(uint8_t msg_id, const uint8_t *body, uint8_t len)
{
	n_dispatched++;
	last_id = msg_id;
	last_len = len;
	memcpy(last_body, body, MIN(len, sizeof(last_body)));
}

static void feed(const uint8_t *b, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		process_byte(b[i]);
	}
}

/* A4 len id body... xor */
static size_t frame(uint8_t *out, uint8_t id, const uint8_t *body, uint8_t len)
{
	uint8_t x = RADIANT_WIRE_SYNC_TX ^ len ^ id;

	out[0] = RADIANT_WIRE_SYNC_TX;
	out[1] = len;
	out[2] = id;
	for (uint8_t i = 0; i < len; i++) {
		out[3 + i] = body[i];
		x ^= body[i];
	}
	out[3 + len] = x;
	return 4u + len;
}

static void parser_before(void *f)
{
	ARG_UNUSED(f);
	parser_reset();
	n_dispatched = 0;
	n_desync = 0;
	n_csum = 0;
	last_id = 0;
	last_len = 0;
}

ZTEST_SUITE(bridge_parser, NULL, NULL, parser_before, NULL, NULL);

ZTEST(bridge_parser, test_a_valid_frame_dispatches)
{
	uint8_t f[16];
	const uint8_t body[] = {0x00, 0x39};

	feed(f, frame(f, RADIANT_WIRE_MESG_CHANNEL_RADIO_FREQ_ID, body, sizeof(body)));
	zassert_equal(1u, n_dispatched);
	zassert_equal(RADIANT_WIRE_MESG_CHANNEL_RADIO_FREQ_ID, last_id);
	zassert_equal(2u, last_len);
	zassert_equal(0u, n_desync + n_csum);
}

/* ASSIGN with its LEN byte lost: the id 0x42 would have been a 66-byte
 * length and swallowed the next frame. It is above RADIANT_WIRE_MAX_SIZE_VALUE, so
 * the parser hunts instead and the following frame gets through. */
ZTEST(bridge_parser, test_a_lost_len_byte_costs_only_its_own_frame)
{
	uint8_t a[16], b[16];
	const uint8_t assign[] = {0x00, 0x00, 0x00, 0x01};
	const uint8_t freq[] = {0x00, 0x39};
	size_t na = frame(a, RADIANT_WIRE_MESG_ASSIGN_CHANNEL_ID, assign, sizeof(assign));
	size_t nb = frame(b, RADIANT_WIRE_MESG_CHANNEL_RADIO_FREQ_ID, freq, sizeof(freq));

	zassert_true(RADIANT_WIRE_MESG_ASSIGN_CHANNEL_ID > RADIANT_WIRE_MAX_SIZE_VALUE);

	/* Drop a[1], the LEN. */
	process_byte(a[0]);
	feed(&a[2], na - 2);
	feed(b, nb);

	zassert_equal(1u, n_dispatched, "the frame after the damaged one was lost");
	zassert_equal(RADIANT_WIRE_MESG_CHANNEL_RADIO_FREQ_ID, last_id);
	zassert_true(n_desync > 0u, "the damage was not counted");
	zassert_equal(0u, n_csum);
}

/* UNASSIGN with its last byte (the checksum) lost: the next frame's SYNC
 * arrives in the checksum position. It fails the checksum and starts the next
 * frame, which dispatches. */
ZTEST(bridge_parser, test_a_sync_in_the_checksum_slot_starts_the_next_frame)
{
	uint8_t a[16], b[16];
	const uint8_t unassign[] = {0x00};
	const uint8_t assign[] = {0x00, 0x00, 0x00, 0x01};
	size_t na = frame(a, RADIANT_WIRE_MESG_UNASSIGN_CHANNEL_ID, unassign,
			  sizeof(unassign));
	size_t nb = frame(b, RADIANT_WIRE_MESG_ASSIGN_CHANNEL_ID, assign, sizeof(assign));

	zassert_not_equal(RADIANT_WIRE_SYNC_TX, a[na - 1],
			  "the test needs a checksum that is not SYNC");

	feed(a, na - 1);
	feed(b, nb);

	zassert_equal(1u, n_dispatched);
	zassert_equal(RADIANT_WIRE_MESG_ASSIGN_CHANNEL_ID, last_id);
	zassert_equal(1u, n_csum);
	zassert_equal(0u, n_desync, "the next frame was hunted past");
}

/* The other reading of the same byte: a frame whose real, corrupt checksum
 * happens to be 0xA4. The re-seed takes it as a SYNC, the real next SYNC
 * then arrives as a LEN, and S_LEN re-seeds on that - one desync count, and
 * the next frame still dispatches. */
ZTEST(bridge_parser, test_a_corrupt_checksum_of_a4_does_not_cost_the_next_frame)
{
	uint8_t a[16], b[16];
	const uint8_t unassign[] = {0x00};
	const uint8_t freq[] = {0x00, 0x39};
	size_t na = frame(a, RADIANT_WIRE_MESG_UNASSIGN_CHANNEL_ID, unassign,
			  sizeof(unassign));
	size_t nb = frame(b, RADIANT_WIRE_MESG_CHANNEL_RADIO_FREQ_ID, freq, sizeof(freq));

	zassert_not_equal(RADIANT_WIRE_SYNC_TX, a[na - 1]);
	a[na - 1] = RADIANT_WIRE_SYNC_TX;

	feed(a, na);
	feed(b, nb);

	zassert_equal(1u, n_dispatched);
	zassert_equal(RADIANT_WIRE_MESG_CHANNEL_RADIO_FREQ_ID, last_id);
	zassert_equal(1u, n_csum);
	zassert_equal(1u, n_desync);
}

/* A LEN above the maximum is refused outright: nothing dispatches, even a
 * frame with a correct checksum for its length (the conformance tool's
 * frame/malformed-oversize, LEN 42). */
ZTEST(bridge_parser, test_an_oversize_len_is_dropped_silently)
{
	uint8_t f[64];
	uint8_t body[RADIANT_WIRE_MAX_SIZE_VALUE + 4] = {0};

	feed(f, frame(f, RADIANT_WIRE_MESG_CHANNEL_RADIO_FREQ_ID, body, sizeof(body)));
	zassert_equal(0u, n_dispatched);
	zassert_true(n_desync > 0u);
}

/*
 * 0x46, 0xF1, 0xF2 and 0xF3 have one length in protocol/ant_wire.yaml and no
 * optional bytes, and dispatch() refuses any other length before an arm runs
 * (security review 2026-11-22, Hardening): it used to check minimums only, so
 * an over-long body was acted on by its prefix. 0xF5 already refused one.
 * Messages with optional trailing bytes keep their minimum checks.
 */
ZTEST(bridge_parser, test_exact_length_messages_refuse_any_other_length)
{
	static const struct {
		uint8_t id;
		uint8_t len;
	} exact[] = {
		{ RADIANT_WIRE_MESG_NETWORK_KEY_ID, 9u },
		{ RADIANT_WIRE_MESG_RADIANT_SEC_CONFIG_ID, 5u },
		{ RADIANT_WIRE_MESG_RADIANT_SET_KEY_ID, 18u },
		{ RADIANT_WIRE_MESG_RADIANT_EPOCH_ID, 14u },
	};

	for (size_t i = 0; i < ARRAY_SIZE(exact); i++) {
		zassert_true(body_len_ok(exact[i].id, exact[i].len),
			     "0x%02x refused at its own length %u", exact[i].id,
			     exact[i].len);
		zassert_false(body_len_ok(exact[i].id, (uint8_t)(exact[i].len - 1u)),
			      "0x%02x accepted one byte short", exact[i].id);
		zassert_false(body_len_ok(exact[i].id, (uint8_t)(exact[i].len + 1u)),
			      "0x%02x accepted one byte over", exact[i].id);
		zassert_false(body_len_ok(exact[i].id, RADIANT_WIRE_MAX_SIZE_VALUE),
			      "0x%02x accepted a maximum-length body", exact[i].id);
	}

	/* Optional trailing bytes are not this gate's business: 0x42 with and
	 * without its extended-assignment byte, 0x5E with its stall fields. */
	zassert_true(body_len_ok(RADIANT_WIRE_MESG_ASSIGN_CHANNEL_ID, 3u));
	zassert_true(body_len_ok(RADIANT_WIRE_MESG_ASSIGN_CHANNEL_ID, 4u));
	zassert_true(body_len_ok(RADIANT_WIRE_MESG_CONFIG_ADV_BURST_ID, 12u));
}

/* 0x71 takes two to five bytes: the optional third is Nordic's custom
 * threshold, accepted since build 1 from hosts that model Nordic's API, and
 * Android's ANT service sends five. */
ZTEST(bridge_parser, test_prox_search_takes_an_optional_custom_byte)
{
	static const uint8_t two[] = { 3u, 0x80u };
	static const uint8_t custom3[] = { 3u, 0x80u, 60u };
	static const uint8_t bin3[] = { 3u, 3u, 0x55u };
	uint8_t threshold = 0xEEu;
	uint8_t custom = 0xEEu;

	zassert_false(body_len_ok(RADIANT_WIRE_MESG_PROX_SEARCH_CONFIG_ID, 1u));
	zassert_true(body_len_ok(RADIANT_WIRE_MESG_PROX_SEARCH_CONFIG_ID, 2u));
	zassert_true(body_len_ok(RADIANT_WIRE_MESG_PROX_SEARCH_CONFIG_ID, 3u));
	zassert_true(body_len_ok(RADIANT_WIRE_MESG_PROX_SEARCH_CONFIG_ID, 4u));
	zassert_true(body_len_ok(RADIANT_WIRE_MESG_PROX_SEARCH_CONFIG_ID, 5u));
	zassert_false(body_len_ok(RADIANT_WIRE_MESG_PROX_SEARCH_CONFIG_ID, 6u));

	/* 0x80 + 60: the custom form reaches the API whole (and the API test
	 * test_prox_search_is_advertised_and_a_bin_is_accepted answers it
	 * NO_ERROR). */
	prox_search_args(custom3, sizeof(custom3), &threshold, &custom);
	zassert_equal(0x80u, threshold);
	zassert_equal(60u, custom);

	/* A bin with a third byte: passed on, and the API ignores it. */
	prox_search_args(bin3, sizeof(bin3), &threshold, &custom);
	zassert_equal(3u, threshold);
	zassert_equal(0x55u, custom);

	/* Two bytes: custom 0, so a two-byte 0x80 is refused by the API. */
	prox_search_args(two, sizeof(two), &threshold, &custom);
	zassert_equal(0x80u, threshold);
	zassert_equal(0u, custom);
}

/* dispatch()'s 0x71 case end to end: the channel, threshold and the optional
 * custom byte reach the API, and a one-byte body never calls it. */
ZTEST(bridge_parser, test_prox_search_dispatch_passes_all_three_bytes)
{
	static const uint8_t custom3[] = { 5u, 0x80u, 60u };
	static const uint8_t two[] = { 2u, 3u };
	static const uint8_t one[] = { 2u };
	/* What Android sends, archive/benchmarks/2026-11-11-android-host-trace.
	 * Refused INVALID_MESSAGE from 2026-11-24 to 2026-12-31, and Zwift on
	 * Android did not work with that. */
	static const uint8_t android[] = { 0u, 0u, 0u, 0u, 0u };
	/* Five bytes that all differ: bytes 3 and 4 must change nothing. */
	static const uint8_t extra[] = { 4u, 0x80u, 60u, 0xAAu, 0xBBu };

	memset(&prox_set, 0, sizeof(prox_set));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      prox_search_dispatch(custom3, sizeof(custom3)));
	zassert_equal(1u, prox_set.calls);
	zassert_equal(5u, prox_set.channel);
	zassert_equal(0x80u, prox_set.threshold);
	zassert_equal(60u, prox_set.custom, "the custom byte was dropped");

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      prox_search_dispatch(two, sizeof(two)));
	zassert_equal(2u, prox_set.calls);
	zassert_equal(2u, prox_set.channel);
	zassert_equal(3u, prox_set.threshold);
	zassert_equal(0u, prox_set.custom);

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_INVALID_MESSAGE,
		      prox_search_dispatch(one, sizeof(one)));
	zassert_equal(2u, prox_set.calls, "a one-byte body reached the API");

	zassert_true(body_len_ok(RADIANT_WIRE_MESG_PROX_SEARCH_CONFIG_ID,
				 sizeof(android)));
	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      prox_search_dispatch(android, sizeof(android)));
	zassert_equal(3u, prox_set.calls);
	zassert_equal(0u, prox_set.channel);
	zassert_equal(0u, prox_set.threshold, "Android's off is not off");
	zassert_equal(0u, prox_set.custom);

	zassert_equal((radiant_ant_err_t)RADIANT_WIRE_RESPONSE_NO_ERROR,
		      prox_search_dispatch(extra, sizeof(extra)));
	zassert_equal(4u, prox_set.calls);
	zassert_equal(4u, prox_set.channel);
	zassert_equal(0x80u, prox_set.threshold);
	zassert_equal(60u, prox_set.custom, "custom is not body byte 2");
}

/* ── bridge_rx_boundary: stale partial frames expire after an idle gap ──────
 *
 * The bridge thread's stream cursor (rx_cursor_step()) driven by a fake
 * transport that uses the real apps/common/ant_rx_boundary.h, exactly as the
 * three transports do: host_chunk() stamps the chunk at its receipt time and
 * then puts it into a fake ring; host_rearm() is the re-arm after
 * backpressure; host_session() is a USB SET_CONFIGURATION. bridge_drain()
 * is the bridge thread's loop body: get, read (seq, at), step, parse.
 *
 * The bug these pin (tools/bench_midframe_reopen.py): a host tool that dies
 * part way through a frame leaves the parser in S_BODY, and the next tool's
 * first command - RESET_SYSTEM here - is eaten as the dead frame's tail.
 */

#include "../../../apps/common/ant_rx_boundary.h"

#define FK_RING 512u

static struct ant_rx_boundary fk_bnd;
static uint8_t fk_ring[FK_RING];
static uint32_t fk_put_total;	/* the transport's rx_put_total */
static uint32_t fk_gap_ms;
static struct rx_cursor fk_cur;

/* SYNC LEN ID body..: a LEN 2 frame cut inside its payload, the 4-byte
 * partial of the bench's failing arm. */
static const uint8_t stale4[] = { RADIANT_WIRE_SYNC_TX, 0x02u,
				  RADIANT_WIRE_MESG_CHANNEL_RADIO_FREQ_ID,
				  0x00u };

static void host_chunk(uint32_t now, const uint8_t *b, size_t n)
{
	(void)ant_rx_boundary_chunk(&fk_bnd, now, fk_put_total, fk_gap_ms,
				    n > 0);
	for (size_t i = 0; i < n; i++) {
		fk_ring[(fk_put_total + i) % FK_RING] = b[i];
	}
	fk_put_total += (uint32_t)n;
}

static void host_rearm(uint32_t now)
{
	ant_rx_boundary_ready(&fk_bnd, now);
}

static void host_session(void)
{
	ant_rx_boundary_publish(&fk_bnd, fk_put_total, ANT_RX_BOUNDARY_SESSION);
}

/* Entries still waiting in the FIFO. */
static uint32_t fk_pending(void)
{
	return (uint32_t)atomic_get(&fk_bnd.head) -
	       (uint32_t)atomic_get(&fk_bnd.tail);
}

/* Get and parse up to @p max queued bytes, as bridge_thread_fn() does. */
static void bridge_drain_max(size_t max)
{
	while (max-- > 0 && fk_cur.got != fk_put_total) {
		uint8_t b = fk_ring[fk_cur.got % FK_RING];

		rx_cursor_step(&fk_cur, &fk_bnd, b);
		process_byte(b);
	}
}

static void bridge_drain(void)
{
	bridge_drain_max(SIZE_MAX);
}

static size_t reset_frame(uint8_t *out)
{
	static const uint8_t zero[] = { 0x00u };

	return frame(out, RADIANT_WIRE_MESG_SYSTEM_RESET_ID, zero, sizeof(zero));
}

/* Start both counts at @p start, as if that many bytes had already passed. */
static void fk_start_at(uint32_t start)
{
	fk_put_total = start;
	rx_cursor_init(&fk_cur);
	fk_cur.got = start;
}

static void boundary_before(void *f)
{
	parser_before(f);
	memset(&fk_bnd, 0, sizeof(fk_bnd));
	memset(fk_ring, 0, sizeof(fk_ring));
	fk_gap_ms = 20u;
	fk_start_at(0u);
}

ZTEST_SUITE(bridge_rx_boundary, NULL, NULL, boundary_before, NULL, NULL);

/* The bug, fixed: the next tool's RESET_SYSTEM 100 ms after the cut is
 * answered, and the dead frame counts once. */
ZTEST(bridge_rx_boundary, test_stale_partial_then_frame_after_gap_is_answered)
{
	uint8_t f[8];
	size_t nf = reset_frame(f);

	host_chunk(1000u, stale4, sizeof(stale4));
	bridge_drain();
	zassert_equal(S_BODY, parser.state);

	host_chunk(1100u, f, nf);
	bridge_drain();
	zassert_equal(1u, n_dispatched, "the next tool's first command was eaten");
	zassert_equal(RADIANT_WIRE_MESG_SYSTEM_RESET_ID, last_id);
	zassert_equal(1u, n_desync);
	zassert_equal(0u, n_csum);
}

/* Pins the threshold from below: 5 ms is a pause inside one frame, not a
 * reopen, so the frame is still swallowed - as it was before the fix. */
ZTEST(bridge_rx_boundary, test_stale_partial_then_frame_after_5ms_is_swallowed)
{
	uint8_t f[8];
	size_t nf = reset_frame(f);

	host_chunk(1000u, stale4, sizeof(stale4));
	bridge_drain();
	host_chunk(1005u, f, nf);
	bridge_drain();
	zassert_equal(0u, n_dispatched);
}

/* Exactly the gap is not more than the gap. */
ZTEST(bridge_rx_boundary, test_a_pause_of_exactly_gap_ms_is_not_a_gap)
{
	uint8_t f[8];
	size_t nf = reset_frame(f);

	host_chunk(1000u, stale4, sizeof(stale4));
	host_chunk(1020u, f, nf);
	bridge_drain();
	zassert_equal(0u, n_dispatched);

	parser_reset();
	host_chunk(2000u, stale4, sizeof(stale4));
	host_chunk(2021u, f, nf);
	bridge_drain();
	zassert_equal(1u, n_dispatched);
}

/* CONFIG_ANT_DONGLE_HOST_FRAME_GAP_MS=0: the rule is off. */
ZTEST(bridge_rx_boundary, test_gap_ms_zero_disables_the_rule)
{
	uint8_t f[8];
	size_t nf = reset_frame(f);

	fk_gap_ms = 0u;
	host_chunk(1000u, stale4, sizeof(stale4));
	bridge_drain();
	host_chunk(60000u, f, nf);
	bridge_drain();
	zassert_equal(0u, n_dispatched);
	zassert_equal(0u, (uint32_t)atomic_get(&fk_bnd.head),
		      "a boundary was published");
}

/* A host that splits one frame across two writes 15 ms apart (one Windows
 * scheduler tick) keeps it whole. */
ZTEST(bridge_rx_boundary, test_a_split_frame_15ms_apart_stays_intact)
{
	uint8_t f[8];
	size_t nf = reset_frame(f);

	host_chunk(1000u, f, 3);
	bridge_drain();
	host_chunk(1015u, &f[3], nf - 3);
	bridge_drain();
	zassert_equal(1u, n_dispatched);
	zassert_equal(0u, n_desync + n_csum);
}

/* Backpressure: the transport stopped taking data for 200 ms while the host
 * kept retrying. Silence runs from the re-arm, so the frame's second half,
 * accepted 5 ms after it, is not a new frame. */
ZTEST(bridge_rx_boundary, test_a_split_frame_across_backpressure_stays_intact)
{
	uint8_t f[8];
	size_t nf = reset_frame(f);

	host_chunk(1000u, f, 2);
	bridge_drain();
	host_rearm(1200u);
	host_chunk(1205u, &f[2], nf - 2);
	bridge_drain();
	zassert_equal(1u, n_dispatched);
	zassert_equal(0u, n_desync + n_csum);
}

/* The common case: whole frames a second apart. Each gap publishes a
 * boundary, each finds the parser idle, none counts. */
ZTEST(bridge_rx_boundary, test_idle_gaps_between_whole_frames_count_nothing)
{
	uint8_t f[8];
	size_t nf = reset_frame(f);

	host_chunk(1000u, f, nf);
	bridge_drain();
	host_chunk(2000u, f, nf);
	bridge_drain();
	host_chunk(3000u, f, nf);
	bridge_drain();
	zassert_equal(3u, n_dispatched);
	zassert_equal(0u, n_desync + n_csum);
}

/* A busy bridge (a burst wait, a reset's fences) that gets to the stale
 * partial and the next tool's frame only together: the receipt stamps, not
 * the drain, decide, so the frame is still answered. */
ZTEST(bridge_rx_boundary, test_a_busy_bridge_still_answers_after_a_stale_partial)
{
	uint8_t f[8];
	size_t nf = reset_frame(f);

	host_chunk(1000u, stale4, sizeof(stale4));
	host_chunk(1100u, f, nf);
	bridge_drain();
	zassert_equal(1u, n_dispatched);
	zassert_equal(1u, n_desync);
	zassert_equal(0u, n_csum);
}

/* ...and does not take a split frame's queued halves for a gap, however late
 * it drains them. */
ZTEST(bridge_rx_boundary, test_a_busy_bridge_keeps_a_split_frame_intact)
{
	uint8_t f[8];
	size_t nf = reset_frame(f);

	host_chunk(1000u, f, 3);
	host_chunk(1010u, &f[3], nf - 3);
	/* Drained a whole second later. */
	bridge_drain();
	zassert_equal(1u, n_dispatched);
	zassert_equal(0u, n_desync + n_csum);
}

/* Cut after the last payload byte, so the parser waits in S_CSUM: the next
 * frame's SYNC used to arrive as a failed checksum (the 0xA4 resync then
 * rescued the frame, charging host_csum). The gap abandons it first: one
 * desync, no checksum error. */
ZTEST(bridge_rx_boundary, test_a_cut_at_the_checksum_is_answered_without_a_csum)
{
	uint8_t f[8];
	size_t nf = reset_frame(f);
	static const uint8_t stale5[] = { RADIANT_WIRE_SYNC_TX, 0x02u,
					  RADIANT_WIRE_MESG_CHANNEL_RADIO_FREQ_ID,
					  0x00u, 0x39u };

	host_chunk(1000u, stale5, sizeof(stale5));
	bridge_drain();
	zassert_equal(S_CSUM, parser.state);

	host_chunk(1100u, f, nf);
	bridge_drain();
	zassert_equal(1u, n_dispatched);
	zassert_equal(1u, n_desync);
	zassert_equal(0u, n_csum, "host_csum charged for a frame that was cut");
}

/* A USB session boundary and a gap boundary at the same stream index (the
 * host re-configured the bus, then sent after a pause): one reset, one
 * desync. */
ZTEST(bridge_rx_boundary, test_session_and_gap_at_one_index_reset_once)
{
	uint8_t f[8];
	size_t nf = reset_frame(f);

	host_chunk(1000u, stale4, sizeof(stale4));
	bridge_drain();
	host_session();
	host_rearm(1050u);
	host_chunk(1100u, f, nf);
	bridge_drain();
	zassert_equal(1u, n_dispatched);
	zassert_equal(1u, n_desync);
	zassert_equal(0u, n_csum);
}

/* The bridge notices the boundary while it is still behind it (bytes of the
 * stale partial left in the ring) and stops draining: the boundary stays
 * pending across drains, and the reset happens at the right byte. */
ZTEST(bridge_rx_boundary, test_a_boundary_stays_pending_across_drains)
{
	uint8_t f[8];
	size_t nf = reset_frame(f);

	host_chunk(1000u, stale4, sizeof(stale4));
	host_chunk(1100u, f, nf);
	bridge_drain_max(2);
	zassert_equal(1u, fk_pending(), "the boundary was consumed early");
	zassert_equal(S_ID, parser.state);
	bridge_drain_max(2);
	zassert_equal(1u, fk_pending());
	zassert_equal(S_BODY, parser.state, "reset before reaching the boundary");
	bridge_drain();
	zassert_equal(0u, fk_pending());
	zassert_equal(1u, n_dispatched);
	zassert_equal(1u, n_desync);
}

/* k_uptime_get_32() wraps after 49.7 days: compared by difference, a gap
 * across the wrap is still a gap and a short pause still is not. */
ZTEST(bridge_rx_boundary, test_the_gap_survives_the_uptime_wrap)
{
	uint8_t f[8];
	size_t nf = reset_frame(f);

	host_chunk(0xFFFFFFF0u, stale4, sizeof(stale4));
	host_chunk(0x00000050u, f, nf);		/* 96 ms later */
	bridge_drain();
	zassert_equal(1u, n_dispatched);
	zassert_equal(1u, n_desync);

	host_chunk(0xFFFFFFF8u, f, 3);		/* after a long idle */
	host_chunk(0x00000004u, &f[3], nf - 3);	/* 12 ms later */
	/* That first chunk follows 0x50 by almost 2^32 ms: a gap, at a frame
	 * start, harmless. The second follows it by 12 ms: none. */
	bridge_drain();
	zassert_equal(2u, n_dispatched);
	zassert_equal(1u, n_desync);
}

/* The stream indices are uint32_t and wrap; boundary and cursor compare by
 * difference. A stale partial straddling the wrap, then a frame. */
ZTEST(bridge_rx_boundary, test_the_boundary_survives_the_stream_index_wrap)
{
	uint8_t f[8];
	size_t nf = reset_frame(f);

	fk_start_at(0xFFFFFFFEu);
	host_chunk(1000u, stale4, sizeof(stale4));
	bridge_drain();
	zassert_equal(2u, fk_put_total, "the index did not wrap");
	host_chunk(1100u, f, nf);
	bridge_drain();
	zassert_equal(1u, n_dispatched);
	zassert_equal(1u, n_desync);
}

/* A key frame cut part way leaves key bytes in the parser's body buffer;
 * the reset at the boundary wipes them before the next frame is parsed. */
ZTEST(bridge_rx_boundary, test_a_cut_key_frame_is_wiped_at_the_boundary)
{
	uint8_t f[8];
	size_t nf = reset_frame(f);
	/* 0x46 SET_NETWORK_KEY, LEN 9 (net + 8 key bytes), cut after four. */
	static const uint8_t cut_key[] = { RADIANT_WIRE_SYNC_TX, 0x09u,
					   RADIANT_WIRE_MESG_NETWORK_KEY_ID,
					   0x00u, 0xC1u, 0xC2u, 0xC3u, 0xC4u };
	static const uint8_t zero[sizeof(parser.msg_body)];

	host_chunk(1000u, cut_key, sizeof(cut_key));
	bridge_drain();
	zassert_equal(0xC1u, parser.msg_body[1], "the test holds no key");

	host_chunk(1100u, f, nf);
	bridge_drain();
	zassert_equal(1u, n_dispatched);
	zassert_mem_equal(zero, parser.msg_body, sizeof(zero),
			  "key bytes outlived the cut frame");
}

/* ── Review round: boundary FIFO, SYNC filter, start path ─────────────────── */

static size_t freq_frame(uint8_t *out, uint8_t mhz)
{
	const uint8_t body[] = { 0x00u, mhz };

	return frame(out, RADIANT_WIRE_MESG_CHANNEL_RADIO_FREQ_ID, body,
		     sizeof(body));
}

/* A bridge blocked through a dead tool's partial frame, the next tool's
 * RESET 100 ms later and its next command 700 ms after that: two gap
 * boundaries queued. With one latest-value slot only the second was seen
 * and the RESET was eaten; the FIFO honours both, in order. */
ZTEST(bridge_rx_boundary, test_two_queued_gaps_are_both_honoured)
{
	uint8_t r[8], q[8];
	size_t nr = reset_frame(r);
	size_t nq = freq_frame(q, 0x39u);

	host_chunk(1000u, stale4, sizeof(stale4));
	host_chunk(1100u, r, nr);
	host_chunk(1800u, q, nq);
	bridge_drain();
	zassert_equal(2u, n_dispatched, "the RESET behind the partial was eaten");
	zassert_equal(1u, n_desync);
	zassert_equal(0u, n_csum);
}

/* A session boundary not yet reached when a later gap is published: the gap
 * must not overwrite it. The new session's RESET follows the configure with
 * no gap, so only the session entry marks where it starts. */
ZTEST(bridge_rx_boundary, test_a_gap_does_not_overwrite_a_pending_session)
{
	uint8_t r[8], q[8];
	size_t nr = reset_frame(r);
	size_t nq = freq_frame(q, 0x39u);

	host_chunk(1000u, stale4, sizeof(stale4));
	host_session();
	host_rearm(1050u);
	host_chunk(1055u, r, nr);
	host_chunk(1800u, q, nq);
	bridge_drain();
	zassert_equal(2u, n_dispatched, "the new session's RESET was eaten");
	zassert_equal(RADIANT_WIRE_MESG_CHANNEL_RADIO_FREQ_ID, last_id);
	zassert_equal(1u, n_desync);
}

/* More boundaries than the FIFO holds while the bridge is blocked: the
 * EARLIEST are kept (the first is the one that ends the partial frame), the
 * middle ones are lost and counted, and the FIFO works again once drained. */
ZTEST(bridge_rx_boundary, test_a_full_fifo_keeps_the_earliest_boundaries)
{
	uint8_t r[8];
	size_t nr = reset_frame(r);
	uint32_t t = 1000u;
	const uint32_t frames = ANT_RX_BOUNDARY_FIFO + 4u;

	/* The partial's own gap (from boot) plus a frame per gap. */
	host_chunk(t, stale4, sizeof(stale4));
	for (uint32_t i = 0; i < frames; i++) {
		t += 100u;
		host_chunk(t, r, nr);
	}
	zassert_equal(ANT_RX_BOUNDARY_FIFO, fk_pending());
	zassert_equal(frames + 1u - ANT_RX_BOUNDARY_FIFO,
		      (uint32_t)atomic_get(&fk_bnd.overflow));

	bridge_drain();
	zassert_equal(frames, n_dispatched, "the first RESET was eaten");
	zassert_equal(1u, n_desync);
	zassert_equal(0u, fk_pending());

	host_chunk(t + 1000u, stale4, sizeof(stale4));
	host_chunk(t + 1100u, r, nr);
	bridge_drain();
	zassert_equal(frames + 1u, n_dispatched);
	zassert_equal(2u, n_desync);
}

/* A CPU stall between the two chunks of one healthy frame delays the second
 * chunk's callback past the gap, so its stamp shows a gap the host never
 * left. The byte there is a continuation byte, not SYNC: the frame is kept. */
ZTEST(bridge_rx_boundary, test_a_stalled_callback_mid_frame_does_not_cut_it)
{
	uint8_t f[8];
	size_t nf = reset_frame(f);

	host_chunk(1000u, f, 2);		/* SYNC, LEN */
	bridge_drain();
	host_chunk(1100u, &f[2], nf - 2);	/* id 0x4A ... after a stall */
	zassert_equal(1u, fk_pending(), "the stall published no gap");
	bridge_drain();
	zassert_equal(1u, n_dispatched, "a stalled callback cut the frame");
	zassert_equal(0u, n_desync + n_csum);
	zassert_equal(0u, fk_pending());
}

/* The filter's known limit, pinned: a false gap right before a continuation
 * byte that happens to be 0xA4 still cuts the frame (1 in 256). */
ZTEST(bridge_rx_boundary, test_a_false_gap_before_a_continuation_a4_still_cuts)
{
	uint8_t q[8];
	size_t nq = freq_frame(q, RADIANT_WIRE_SYNC_TX);

	host_chunk(1000u, q, 4);		/* SYNC LEN ID 00 */
	host_chunk(1100u, &q[4], nq - 4);	/* 0xA4, checksum */
	bridge_drain();
	zassert_equal(0u, n_dispatched);
	/* The cut frame, then its checksum (0x47) refused as a LEN. */
	zassert_equal(2u, n_desync);
}

/* A session boundary resets whatever byte it lands on: no SYNC filter. */
ZTEST(bridge_rx_boundary, test_a_session_boundary_resets_at_any_byte)
{
	uint8_t r[8];
	size_t nr = reset_frame(r);
	static const uint8_t junk[] = { 0x4Au };

	host_chunk(1000u, stale4, sizeof(stale4));
	host_session();
	host_rearm(1050u);
	host_chunk(1051u, junk, sizeof(junk));
	host_chunk(1052u, r, nr);
	bridge_drain();
	zassert_equal(1u, n_dispatched);
	/* One for the abandoned frame, one for the junk byte hunted past. */
	zassert_equal(2u, n_desync);
}

/* The production start path: rx_cursor_init() as bridge_thread_fn() calls
 * it, with a session (the host configured us before the thread ran), a
 * partial frame and a gapped frame all queued before the first drain. */
ZTEST(bridge_rx_boundary, test_boundaries_queued_before_the_first_drain_count)
{
	uint8_t r[8];
	size_t nr = reset_frame(r);

	rx_cursor_init(&fk_cur);
	host_session();
	host_rearm(900u);
	host_chunk(1000u, stale4, sizeof(stale4));
	host_chunk(1100u, r, nr);
	zassert_equal(3u, fk_pending());
	bridge_drain();
	zassert_equal(1u, n_dispatched);
	zassert_equal(RADIANT_WIRE_MESG_SYSTEM_RESET_ID, last_id);
	zassert_equal(1u, n_desync);
	zassert_equal(0u, fk_pending());
}

/* ── Review round 2: overflow policy, SYNC window, dropped chunks, wrap ──── */

/* A host polling more than 20 ms apart while the bridge is blocked fills the
 * FIFO with no-op gaps between whole frames. A dead tool's partial frame and
 * the next tool's RESET then arrive: the RESET's boundary (the latest) must
 * survive, or the RESET is eaten. */
ZTEST(bridge_rx_boundary, test_polled_gaps_then_a_partial_keep_the_latest)
{
	uint8_t q[8], r[8];
	size_t nq = freq_frame(q, 0x39u);
	size_t nr = reset_frame(r);
	uint32_t t = 1000u;

	for (int i = 0; i < 20; i++) {
		host_chunk(t, q, nq);
		t += 50u;
	}
	host_chunk(t, stale4, sizeof(stale4));
	host_chunk(t + 100u, r, nr);
	bridge_drain();
	zassert_equal(21u, n_dispatched, "the RESET after the partial was eaten");
	zassert_equal(RADIANT_WIRE_MESG_SYSTEM_RESET_ID, last_id);
	zassert_equal(1u, n_desync);
}

/* On a full FIFO a session entry takes the newest slot, and a later gap does
 * not displace it. */
ZTEST(bridge_rx_boundary, test_a_session_survives_a_full_fifo)
{
	uint8_t q[8], r[8];
	size_t nq = freq_frame(q, 0x39u);
	size_t nr = reset_frame(r);
	uint32_t t = 1000u;

	for (int i = 0; i < 20; i++) {
		host_chunk(t, q, nq);
		t += 50u;
	}
	host_chunk(t, stale4, sizeof(stale4));
	host_session();
	host_rearm(t + 50u);
	host_chunk(t + 51u, r, nr);		/* no gap: the session marks it */
	host_chunk(t + 200u, q, nq);		/* a gap, dropped */
	zassert_equal(ANT_RX_BOUNDARY_FIFO, fk_pending());
	bridge_drain();
	zassert_equal(22u, n_dispatched, "the new session's RESET was eaten");
	zassert_equal(RADIANT_WIRE_MESG_CHANNEL_RADIO_FREQ_ID, last_id);
	zassert_equal(1u, n_desync);
}

/* A noise or padding byte ahead of the new host's first SYNC: the gap lands
 * on it, and the SYNC one byte later still ends the dead partial frame. */
ZTEST(bridge_rx_boundary, test_a_noise_byte_before_the_reset_is_tolerated)
{
	uint8_t buf[16];
	size_t n;

	buf[0] = 0x00u;
	n = 1u + reset_frame(&buf[1]);

	host_chunk(1000u, stale4, sizeof(stale4));
	host_chunk(1100u, buf, n);
	bridge_drain();
	zassert_equal(1u, n_dispatched, "one noise byte left the partial in place");
	zassert_equal(RADIANT_WIRE_MESG_SYSTEM_RESET_ID, last_id);
	zassert_equal(1u, n_desync);
}

/* An 8-byte body: SYNC LEN ID, then 1..5, then the given byte, then 7, 8. */
static size_t long_frame(uint8_t *out, uint8_t sixth)
{
	const uint8_t body[] = { 1u, 2u, 3u, 4u, 5u, sixth, 7u, 8u };

	return frame(out, 0x4Eu, body, sizeof(body));
}

/* A stalled callback mid-frame with no SYNC in the 4 bytes after the false
 * gap: the window closes, and an 0xA4 later in the same frame (the sixth body
 * byte, 6 bytes past the gap) does not cut it. */
ZTEST(bridge_rx_boundary, test_a_stall_with_no_sync_in_the_window_is_intact)
{
	uint8_t f[16];
	size_t nf = long_frame(f, RADIANT_WIRE_SYNC_TX);

	host_chunk(1000u, f, 3);		/* SYNC LEN ID */
	host_chunk(1100u, &f[3], nf - 3);	/* 1 2 3 4 5 A4 7 8 cs */
	bridge_drain();
	zassert_equal(1u, n_dispatched, "the window reached past 4 bytes");
	zassert_equal(0u, n_desync + n_csum);
}

/* The window's residual, pinned: an 0xA4 within 4 bytes of a false gap
 * cuts the frame. */
ZTEST(bridge_rx_boundary, test_a_sync_inside_the_window_cuts_a_stalled_frame)
{
	uint8_t f[16];
	const uint8_t body[] = { 1u, RADIANT_WIRE_SYNC_TX, 3u, 4u, 5u, 6u, 7u, 8u };
	size_t nf = frame(f, 0x4Eu, body, sizeof(body));

	host_chunk(1000u, f, 3);
	host_chunk(1100u, &f[3], nf - 3);
	bridge_drain();
	zassert_equal(0u, n_dispatched);
	zassert_true(n_desync >= 1u);
}

/* The window closes when the frame open at the gap completes: a stall before
 * the checksum, then the next frame's SYNC right after, costs nothing. */
ZTEST(bridge_rx_boundary, test_the_window_closes_when_its_frame_completes)
{
	uint8_t r[8];
	size_t nr = reset_frame(r);

	host_chunk(1000u, r, nr - 1);
	host_chunk(1100u, &r[nr - 1], 1);	/* the checksum, late */
	host_chunk(1101u, r, nr);		/* next frame, no gap */
	bridge_drain();
	zassert_equal(2u, n_dispatched);
	zassert_equal(0u, n_desync + n_csum);
}

/* A UART chunk dropped whole (ring full) has no stream index to mark: no
 * boundary, but the silence still ends. And chunk() reports only a boundary
 * actually stored. */
ZTEST(bridge_rx_boundary, test_a_chunk_dropped_whole_publishes_nothing)
{
	zassert_false(ant_rx_boundary_chunk(&fk_bnd, 1000u, 0u, 20u, false));
	zassert_equal(0u, fk_pending());
	zassert_false(ant_rx_boundary_chunk(&fk_bnd, 1010u, 0u, 20u, true),
		      "the dropped chunk did not end the silence");
	zassert_true(ant_rx_boundary_chunk(&fk_bnd, 2000u, 0u, 20u, true));
	zassert_equal(1u, fk_pending());

	/* Full FIFO with a session newest: a gap is refused, and says so. */
	for (uint32_t i = 1u; i < ANT_RX_BOUNDARY_FIFO; i++) {
		(void)ant_rx_boundary_publish(&fk_bnd, i, ANT_RX_BOUNDARY_GAP);
	}
	zassert_true(ant_rx_boundary_publish(&fk_bnd, 99u,
					     ANT_RX_BOUNDARY_SESSION));
	zassert_false(ant_rx_boundary_chunk(&fk_bnd, 3000u, 100u, 20u, true));
}

/* The FIFO's running head and tail wrap: entries publish and consume across
 * 2^32, full and overwriting included, in order. */
ZTEST(bridge_rx_boundary, test_the_fifo_counters_wrap)
{
	uint32_t at;
	enum ant_rx_boundary_kind kind;

	atomic_set(&fk_bnd.head, (atomic_val_t)0xFFFFFFFEu);
	atomic_set(&fk_bnd.tail, (atomic_val_t)0xFFFFFFFEu);

	for (uint32_t i = 0u; i < 4u; i++) {
		zassert_true(ant_rx_boundary_publish(&fk_bnd, 10u + i,
						     ANT_RX_BOUNDARY_GAP));
	}
	for (uint32_t i = 0u; i < 4u; i++) {
		zassert_true(ant_rx_boundary_peek(&fk_bnd, &at, &kind));
		zassert_equal(10u + i, at);
		ant_rx_boundary_pop(&fk_bnd);
	}
	zassert_false(ant_rx_boundary_peek(&fk_bnd, &at, &kind));
	zassert_equal(2u, (uint32_t)atomic_get(&fk_bnd.head));

	/* Fill across the next wrap, then two more: the newest slot is
	 * overwritten twice, the earliest entries stay. */
	atomic_set(&fk_bnd.head, (atomic_val_t)0xFFFFFFF8u);
	atomic_set(&fk_bnd.tail, (atomic_val_t)0xFFFFFFF8u);
	for (uint32_t i = 0u; i < ANT_RX_BOUNDARY_FIFO + 2u; i++) {
		zassert_true(ant_rx_boundary_publish(&fk_bnd, 100u + i,
						     ANT_RX_BOUNDARY_GAP));
	}
	zassert_equal(ANT_RX_BOUNDARY_FIFO, fk_pending());
	zassert_equal(2u, (uint32_t)atomic_get(&fk_bnd.overflow));
	for (uint32_t i = 0u; i < ANT_RX_BOUNDARY_FIFO; i++) {
		uint32_t want = (i < ANT_RX_BOUNDARY_FIFO - 1u)
				? 100u + i : 100u + ANT_RX_BOUNDARY_FIFO + 1u;

		zassert_true(ant_rx_boundary_peek(&fk_bnd, &at, &kind));
		zassert_equal(want, at, "entry %u", i);
		ant_rx_boundary_pop(&fk_bnd);
	}
	zassert_false(ant_rx_boundary_peek(&fk_bnd, &at, &kind));
}
