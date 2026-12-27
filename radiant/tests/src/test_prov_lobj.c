/* SPDX-License-Identifier: Apache-2.0 */
/*
 * test_prov_lobj.c - provenance large-object carriage through the core and
 * node port: an 8 KB synthetic object announced by its descriptor, sent as
 * segment bursts with injected loss, and repaired with GET_SEGMENTS until
 * the verifier's copy is whole; the refusals, the cap and the hold.
 *
 * Provenance: docs/radiant-provenance-spec.md 12.3.16 and 12.3.3 (op 6);
 * docs/decisions.md#adr-0030. Expected bytes are written from the spec
 * text, not read back from src/radiant_sec_prov_lobj.c.
 *
 * Runs in radiant.unit.provenance_lobj only
 * (CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ, fake crypto).
 */

#include <zephyr/ztest.h>

#include <string.h>

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ) && \
	!defined(CONFIG_RADIANT_SEC_PROVENANCE_PSA)

#include <radiant/radiant_node_provenance.h>
#include <radiant/radiant_sec.h>
#include <radiant/radiant_sec_prov_lobj.h>
#include <radiant/radiant_sec_provenance.h>

#include "fake_nvm.h"
#include "fake_prov_crypto.h"
#include "prov_test_util.h"
#include "rx_sweep.h"

extern bool fake_ant_radio_open;

#define OBJ_LEN 8192u
#define NSEG    32u

static const uint8_t chan_bp[4] = { 0x34, 0x12, 0x0B, 0x05 };
static uint8_t obj[OBJ_LEN];
static uint8_t got[OBJ_LEN];
static uint64_t have;
static uint8_t pages[64][8];

static int manifest_fn(uint8_t out[RADIANT_SEC_PROV_MANIFEST_BYTES], void *ctx)
{
	ARG_UNUSED(ctx);
	memset(out, 0, RADIANT_SEC_PROV_MANIFEST_BYTES);
	out[0] = 1u;
	return RADIANT_SEC_OK;
}

static void lobj_before(void *f)
{
	uint8_t pub[33];
	uint8_t cert[120];
	struct radiant_sec_prov_serve_cfg cfg;

	ARG_UNUSED(f);
	fake_prov_crypto_reset();
	fake_nvm_wipe();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_UNPROVISIONED);
	zassert_ok(radiant_node_provenance_pubkey(pub));
	pt_cert(cert, pub, 0x03u, 1u);
	zassert_ok(radiant_node_provenance_cert_replace(cert));
	fake_nvm_reboot();
	zassert_equal(radiant_node_provenance_init(), RADIANT_SEC_PROV_ACTIVE);
	memset(&cfg, 0, sizeof(cfg));
	memcpy(cfg.channel_id, chan_bp, 4u);
	cfg.budget16 = 9u;
	zassert_ok(radiant_node_provenance_serve(PT_CH, &cfg, manifest_fn, NULL));
	k_sleep(K_SECONDS(31));
	for (uint32_t i = 0u; i < OBJ_LEN; i++) {
		obj[i] = (uint8_t)(i * 7u + (i >> 8));
	}
	memset(got, 0, sizeof(got));
	have = 0u;
}

static void lobj_after(void *f)
{
	ARG_UNUSED(f);
	fake_ant_radio_open = false;
	radiant_node_provenance_quiesce();
}

ZTEST_SUITE(provenance_lobj, NULL, NULL, lobj_before, lobj_after, NULL);

/* Start the object and read its descriptor off the page carriage; returns
 * the toggle. */
static uint8_t start_and_read_descriptor(void)
{
	struct pt_obj o;
	uint32_t n;

	zassert_ok(radiant_sec_prov_test_large_object(k_uptime_get_32(),
						      RADIANT_SEC_PROV_KIND_CERT, 0x00u,
						      obj, OBJ_LEN));
	n = pt_drain(pages, ARRAY_SIZE(pages));
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_CERT);
	for (uint32_t i = 0u; i < n; i++) {
		(void)pt_obj_feed(&o, pages[i]);
	}
	zassert_true(pt_obj_done(&o), "descriptor not whole (%u pages)", n);
	zassert_equal(o.len, 12u);
	zassert_equal(o.subtype, 0x80u, "descriptor flag is subtype bit 7");
	zassert_equal(o.b[0] | (o.b[1] << 8), OBJ_LEN);
	zassert_equal(o.b[2], NSEG);
	zassert_equal(o.b[3], CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ_RF);
	zassert_equal(o.b[4] | (o.b[5] << 8), CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ_PERIOD);
	zassert_mem_equal(o.b + 6, chan_bp, 3u);
	zassert_equal(o.b[9], chan_bp[3] ^ CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ_TXTYPE_XOR);
	zassert_not_equal(o.b[3], 57u, "the transfer channel is not ANT+'s RF");
	zassert_equal(o.b[10] | o.b[11], 0u);
	return o.toggle;
}

/* Pump every waiting burst; drop() decides which are lost on the air.
 * Returns the bursts sent. */
static uint32_t pump(bool (*drop)(uint8_t seg, uint32_t round), uint32_t round,
		     uint8_t toggle)
{
	static uint8_t b[RADIANT_SEC_PROV_LOBJ_BURST_MAX];
	uint32_t sent = 0u;
	size_t n;

	while ((n = radiant_node_provenance_lobj_peek(b, sizeof(b))) != 0u) {
		uint8_t seg = b[1];
		uint16_t olen = (uint16_t)(b[2] | (b[3] << 8));
		uint16_t slen = (uint16_t)(b[4] | (b[5] << 8));

		radiant_node_provenance_lobj_commit();
		sent++;
		zassert_true(sent < 200u, "the pump never ran dry");
		zassert_equal(n % 8u, 0u);
		zassert_equal(b[0], (uint8_t)((RADIANT_SEC_PROV_KIND_CERT << 6) | (toggle << 5)));
		zassert_equal(olen, OBJ_LEN);
		zassert_true(seg < NSEG);
		zassert_equal(slen, 256u);
		zassert_equal(n, 8u + 256u);
		zassert_equal(b[6] | b[7], 0u);
		if (drop != NULL && drop(seg, round)) {
			continue;
		}
		memcpy(got + 256u * seg, b + 8, slen);
		have |= UINT64_C(1) << seg;
	}
	return sent;
}

static bool drop_some(uint8_t seg, uint32_t round)
{
	/* First pass: every fifth segment lost, and segment 31. First repair:
	 * segment 7 lost again. */
	if (round == 0u) {
		return (seg % 5u) == 2u || seg == 31u;
	}
	return round == 1u && seg == 7u;
}

static void get_segments(uint8_t tid, uint8_t kind, uint8_t toggle, uint8_t first,
			 uint32_t mask24)
{
	uint8_t pl[5];
	uint8_t f[8];

	pl[0] = (uint8_t)((kind << 6) | (toggle << 5));
	pl[1] = first;
	pl[2] = (uint8_t)mask24;
	pl[3] = (uint8_t)(mask24 >> 8);
	pl[4] = (uint8_t)(mask24 >> 16);
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_SEGMENTS, tid, pl);
	(void)pt_send(f);
}

/* Ask for every missing segment, 24 at a time from the lowest missing. */
static void ask_missing(uint8_t *tid, uint8_t toggle)
{
	uint64_t miss = ~have & ((UINT64_C(1) << NSEG) - 1u);

	while (miss != 0u) {
		uint8_t first = (uint8_t)__builtin_ctzll(miss);
		uint32_t m = (uint32_t)((miss >> first) & 0xFFFFFFu);

		get_segments((*tid)++ & 0x0Fu, RADIANT_SEC_PROV_KIND_CERT, toggle, first, m);
		miss &= ~((uint64_t)m << first);
	}
}

ZTEST(provenance_lobj, test_8kb_object_repaired_through_segment_loss)
{
	uint8_t toggle = start_and_read_descriptor();
	uint8_t tid = 1u;
	uint32_t round;
	struct radiant_sec_prov_lobj_chan ch;

	zassert_true(radiant_node_provenance_lobj_chan(&ch));
	zassert_equal(ch.rf, CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ_RF);
	zassert_equal(pump(drop_some, 0u, toggle), NSEG, "first pass sends each once");
	zassert_not_equal(have, (UINT64_C(1) << NSEG) - 1u);
	for (round = 1u; round < 4u && have != (UINT64_C(1) << NSEG) - 1u; round++) {
		uint32_t want = NSEG - (uint32_t)__builtin_popcountll(have);

		ask_missing(&tid, toggle);
		zassert_equal(pump(drop_some, round, toggle), want,
			      "round %u re-sent other than the missing", round);
		/* Nothing on the serving channel: no status for an accepted
		 * GET_SEGMENTS. */
		zassert_equal(pt_drain(pages, ARRAY_SIZE(pages)), 0u);
	}
	zassert_equal(have, (UINT64_C(1) << NSEG) - 1u, "not whole after %u rounds", round);
	zassert_equal(round, 3u, "segment 7 needed exactly two repairs");
	zassert_mem_equal(got, obj, OBJ_LEN);
}

/* Arbitrary segment requests: what goes out is a segment of the object, never
 * one past it (pump() checks each). */
ZTEST(provenance_lobj, test_arbitrary_segment_requests)
{
	static uint8_t pl[5];
	uint32_t seed = 0x10B1u;
	uint32_t taken = 0u;

	for (uint32_t obj_no = 0u; obj_no < 40u; obj_no++) {
		uint8_t toggle = start_and_read_descriptor();

		for (uint32_t i = 0u; i < 100u; i++) {
			uint32_t r = sweep_rnd(&seed);

			sweep_at(obj_no * 100u + i);
			sweep_bytes(&seed, pl, sizeof(pl));
			if ((r & 3u) != 0u) {
				pl[0] = (uint8_t)((RADIANT_SEC_PROV_KIND_CERT << 6) |
						  (toggle << 5));
				pl[1] = (uint8_t)((r >> 2) % 70u);
			}
			taken += radiant_sec_prov_lobj_request(k_uptime_get_32(),
							       (uint8_t)(r >> 16) & 15u, pl) ==
				 RADIANT_SEC_PROV_LOBJ_OK;
			(void)pump(NULL, 0u, toggle);
		}
		k_sleep(K_SECONDS(31)); /* the hold ends */
	}
	sweep_end();
	zassert_true(taken > 100u, "%u taken", taken);
}

ZTEST(provenance_lobj, test_refusals_repeat_cap_and_hold)
{
	uint8_t toggle = start_and_read_descriptor();
	uint8_t st, req, d;
	uint32_t n;

	(void)pump(NULL, 0u, toggle);
	/* Kind 2 (a status is not an object): malformed. */
	get_segments(1u, RADIANT_SEC_PROV_KIND_STATUS, 0u, 0u, 1u);
	n = pt_drain(pages, ARRAY_SIZE(pages));
	zassert_true(pt_find_status(pages, n, &st, &req, &d));
	zassert_equal(st, RADIANT_SEC_PROV_ST_NOT_SUPPORTED);
	zassert_equal(d, RADIANT_SEC_PROV_NS_MALFORMED);
	/* The other toggle names no held object: detail 2. */
	k_sleep(K_SECONDS(3));
	get_segments(2u, RADIANT_SEC_PROV_KIND_CERT, toggle ^ 1u, 0u, 1u);
	n = pt_drain(pages, ARRAY_SIZE(pages));
	zassert_true(pt_find_status(pages, n, &st, &req, &d));
	zassert_equal(d, RADIANT_SEC_PROV_NS_NOT_HELD);
	/* Empty mask, and a mask naming only segments past the object. */
	k_sleep(K_SECONDS(3));
	get_segments(3u, RADIANT_SEC_PROV_KIND_CERT, toggle, 0u, 0u);
	n = pt_drain(pages, ARRAY_SIZE(pages));
	zassert_true(pt_find_status(pages, n, &st, &req, &d));
	zassert_equal(d, RADIANT_SEC_PROV_NS_MALFORMED);
	k_sleep(K_SECONDS(3));
	get_segments(4u, RADIANT_SEC_PROV_KIND_CERT, toggle, NSEG, 1u);
	n = pt_drain(pages, ARRAY_SIZE(pages));
	zassert_true(pt_find_status(pages, n, &st, &req, &d));
	zassert_equal(d, RADIANT_SEC_PROV_NS_MALFORMED);

	/* An exact repeat is ignored and counts once. */
	get_segments(5u, RADIANT_SEC_PROV_KIND_CERT, toggle, 3u, 1u);
	get_segments(5u, RADIANT_SEC_PROV_KIND_CERT, toggle, 3u, 1u);
	zassert_equal(pump(NULL, 0u, toggle), 1u);
	/* Up to the cap, then RATE_LIMITED 255. One was spent above. */
	for (uint32_t i = 1u; i < CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ_REQ_MAX; i++) {
		/* Paced under the request-frame bucket (12.3.10: 16 burst,
		 * 8 per second), which would otherwise drop the frame. */
		k_sleep(K_MSEC(250));
		get_segments((uint8_t)(6u + i), RADIANT_SEC_PROV_KIND_CERT, toggle,
			     (uint8_t)(i % NSEG), 1u);
		zassert_equal(pump(NULL, 0u, toggle), 1u, "request %u", i);
	}
	k_sleep(K_SECONDS(3));
	get_segments(0u, RADIANT_SEC_PROV_KIND_CERT, toggle, 0u, 3u);
	n = pt_drain(pages, ARRAY_SIZE(pages));
	zassert_true(pt_find_status(pages, n, &st, &req, &d));
	zassert_equal(st, RADIANT_SEC_PROV_ST_RATE_LIMITED);
	zassert_equal(d, 255u);
	zassert_equal(pump(NULL, 0u, toggle), 0u);

	/* The hold: 30 s after the last burst the object and channel go. */
	{
		struct radiant_sec_prov_lobj_chan ch;

		zassert_true(radiant_node_provenance_lobj_chan(&ch));
		k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_HOLD_S + 1));
		zassert_false(radiant_node_provenance_lobj_chan(&ch));
	}
}

/* An exact repeat is the same transfer id and payload, as RESEND's (12.3.3,
 * 12.3.16): the same payload under a new transfer id is a new request, sent
 * again and counted; only a repeat of the last one is ignored. */
ZTEST(provenance_lobj, test_repeat_is_keyed_on_transfer_id_and_payload)
{
	uint8_t toggle = start_and_read_descriptor();

	(void)pump(NULL, 0u, toggle);
	get_segments(1u, RADIANT_SEC_PROV_KIND_CERT, toggle, 3u, 1u);
	zassert_equal(pump(NULL, 0u, toggle), 1u);
	k_sleep(K_MSEC(250));
	/* Same payload, new transfer id: not a repeat. */
	get_segments(2u, RADIANT_SEC_PROV_KIND_CERT, toggle, 3u, 1u);
	zassert_equal(pump(NULL, 0u, toggle), 1u,
		      "the same payload under a new transfer id was taken as a repeat");
	k_sleep(K_MSEC(250));
	/* Same transfer id and payload as the last: ignored. */
	get_segments(2u, RADIANT_SEC_PROV_KIND_CERT, toggle, 3u, 1u);
	zassert_equal(pump(NULL, 0u, toggle), 0u);
	/* Nothing on the serving channel for any of them. */
	zassert_equal(pt_drain(pages, ARRAY_SIZE(pages)), 0u);
}

/* The store's hold runs from its last burst, so it can outlive the
 * descriptor's. A new accepted request still drops it with the descriptor
 * (12.3.6, 12.3.16): nothing is left on the transfer channel. */
ZTEST(provenance_lobj, test_new_request_drops_a_store_its_descriptor_outlived)
{
	struct radiant_sec_prov_lobj_chan ch;
	uint8_t f[8];
	uint8_t toggle = start_and_read_descriptor();

	k_sleep(K_SECONDS(CONFIG_RADIANT_SEC_PROVENANCE_HOLD_S - 5));
	(void)pump(NULL, 0u, toggle);
	k_sleep(K_SECONDS(10));
	/* The descriptor's hold is over; the store's is not. */
	zassert_true(radiant_node_provenance_lobj_chan(&ch));
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 1u, NULL);
	zassert_true(pt_send(f));
	(void)pt_drain(pages, ARRAY_SIZE(pages));
	zassert_false(radiant_node_provenance_lobj_chan(&ch),
		      "a new request left the old object on the transfer channel");
}

ZTEST(provenance_lobj, test_suite_1_objects_never_take_the_large_path)
{
	uint8_t f[8];
	uint32_t n;
	struct pt_obj o;
	struct radiant_sec_prov_lobj_chan ch;

	/* A certificate is 120 bytes: frames, no descriptor, no segments. */
	pt_frame(f, 0u, 1u, RADIANT_SEC_PROV_OP_GET_CERT, 1u, NULL);
	zassert_true(pt_send(f));
	n = pt_drain(pages, ARRAY_SIZE(pages));
	zassert_equal(n, 21u);
	pt_obj_init(&o, RADIANT_SEC_PROV_KIND_CERT);
	for (uint32_t i = 0u; i < n; i++) {
		zassert_true(pt_obj_feed(&o, pages[i]));
	}
	zassert_equal(o.subtype, 0x00u);
	zassert_equal(o.len, 120u);
	zassert_false(radiant_node_provenance_lobj_chan(&ch));
	/* And the store refuses an object that fits the page carriage. */
	zassert_equal(radiant_sec_prov_test_large_object(k_uptime_get_32(),
							 RADIANT_SEC_PROV_KIND_CERT, 0u,
							 obj, 190u),
		      RADIANT_SEC_EINVAL);
}

#if defined(CONFIG_RADIANT_SEC_PROVENANCE_BLE)
ZTEST(provenance_lobj, test_ble_carries_the_descriptor_then_kind_5_segments)
{
	static struct radiant_sec_prov_ble_object b;
	bool desc = false;
	uint32_t n = 0u;
	uint8_t pl[5];

	zassert_ok(radiant_sec_prov_test_large_object(k_uptime_get_32(),
						      RADIANT_SEC_PROV_KIND_STATEMENT, 0x00u,
						      obj, OBJ_LEN));
	while (radiant_node_provenance_ble_object_take(&b)) {
		zassert_true(n++ < 100u);
		if (b.kind == RADIANT_SEC_PROV_KIND_STATEMENT) {
			/* The descriptor: 12 bytes, subtype bit 7. */
			zassert_equal(b.subtype, 0x80u);
			zassert_equal(b.len, 12u);
			zassert_equal(b.bytes[0] | (b.bytes[1] << 8), OBJ_LEN);
			desc = true;
			continue;
		}
		zassert_true(desc, "a segment before its descriptor");
		zassert_equal(b.kind, RADIANT_SEC_PROV_BLE_KIND_SEGMENT);
		zassert_equal(b.bytes[0], RADIANT_SEC_PROV_KIND_STATEMENT);
		zassert_equal(b.bytes[2] | (b.bytes[3] << 8), OBJ_LEN);
		zassert_equal(b.len, 4u + 256u);
		zassert_true(b.bytes[1] < NSEG);
		if (b.bytes[1] == 9u) {
			continue; /* lost */
		}
		memcpy(got + 256u * b.bytes[1], b.bytes + 4, 256u);
		have |= UINT64_C(1) << b.bytes[1];
	}
	zassert_true(desc);
	zassert_equal(have, ((UINT64_C(1) << NSEG) - 1u) & ~(UINT64_C(1) << 9));
	/* GET_SEGMENTS as a BLE request (opcode 6). */
	pl[0] = (uint8_t)(RADIANT_SEC_PROV_KIND_STATEMENT << 6);
	pl[1] = 9u;
	pl[2] = 1u;
	pl[3] = 0u;
	pl[4] = 0u;
	/* The object's toggle is the descriptor's: the first object after
	 * boot, toggle 0. */
	zassert_ok(radiant_node_provenance_ble_request(RADIANT_SEC_PROV_OP_GET_SEGMENTS, 2u,
						       pl, sizeof(pl)));
	zassert_true(radiant_node_provenance_ble_object_take(&b));
	zassert_equal(b.kind, RADIANT_SEC_PROV_BLE_KIND_SEGMENT);
	zassert_equal(b.bytes[1], 9u);
	memcpy(got + 256u * 9u, b.bytes + 4, 256u);
	zassert_false(radiant_node_provenance_ble_object_take(&b));
	zassert_mem_equal(got, obj, OBJ_LEN);
}
#endif

#endif /* CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ && !CONFIG_RADIANT_SEC_PROVENANCE_PSA */
