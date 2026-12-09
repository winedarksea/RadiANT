/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The bridged-device record decoder (src/matter/bridge_storage_codec.h)
 * against hand-built records - security review 2026-11-20 item 2.
 *
 * Record is a struct of exactly BridgeStorageManager::BridgedDeviceV2's
 * shape: the real one is nested in a class whose header pulls in CHIP, and
 * the decoder reads every capacity with sizeof() off the field, so the shape
 * is what matters. kUniqueIDSize is CHIP's kMaxUniqueIDLength (32) and
 * kNodeLabelSize is 32, as in matter_bridged_device.h.
 *
 * The cases whose names start with test_wrap_ give a length near SIZE_MAX.
 * Upstream's `readSize < counter + length` wraps for those and memcpy()s
 * gigabytes, so against the old logic they crash rather than fail - they are
 * named to sort last so the other cases report first.
 */

#include <zephyr/ztest.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "bridge_storage_codec.h"

using namespace RadiantMatter::StorageCodec;
using namespace RadiantMatter;

namespace
{

constexpr size_t kUniqueIDSize = 32;
constexpr size_t kNodeLabelSize = 32;
constexpr size_t kMaxUserDataSize = 128;

struct RecordV2 {
	uint16_t mEndpointId;
	uint16_t mDeviceType;
	size_t mUniqueIDLength;
	char mUniqueID[kUniqueIDSize] = { 0 };
	size_t mNodeLabelLength;
	char mNodeLabel[kNodeLabelSize] = { 0 };
	size_t mUserDataSize = 0;
	uint8_t *mUserData = nullptr;
};

/* The same shape contract bridge_core_asserts.cpp asserts on the real
 * BridgedDeviceV2 (types and field order), so the mirror cannot drift from
 * it without one side failing to compile. */
RADIANT_MATTER_ASSERT_RECORD_V2_SHAPE(RecordV2);

/* The decoded struct with guard bytes behind it: an overrun of the last
 * string lands in the guard instead of somewhere unobservable. */
struct Guarded {
	RecordV2 rec;
	uint8_t guard[256];
};

/* The loader's own source-buffer size, sizeof(BridgedDeviceV2) + 128. */
constexpr size_t kLoaderBufSize = sizeof(RecordV2) + kMaxUserDataSize;

/* Builds a serialised record field by field. Strings are passed with an
 * explicit declared length and an explicit count of bytes actually present,
 * so a record can claim more than it carries. */
struct Writer {
	uint8_t buf[512];
	size_t n = 0;

	Writer() { memset(buf, 0xA5, sizeof(buf)); }

	void Bytes(const void *p, size_t len)
	{
		zassert_true(n + len <= sizeof(buf), "test record too big");
		memcpy(buf + n, p, len);
		n += len;
	}
	void U16(uint16_t v) { Bytes(&v, sizeof(v)); }
	void Size(size_t v) { Bytes(&v, sizeof(v)); }
	void Fill(char c, size_t len)
	{
		zassert_true(n + len <= sizeof(buf), "test record too big");
		memset(buf + n, c, len);
		n += len;
	}
	/* A well-formed string: its length, then that many bytes. */
	void Str(char c, size_t len)
	{
		Size(len);
		Fill(c, len);
	}
};

/* Endpoint 7, device type 0x0107, then the unique ID. */
void Header(Writer &w, char idChar, size_t idLen)
{
	w.U16(7);
	w.U16(0x0107);
	w.Str(idChar, idLen);
}

void ValidV2(Writer &w, size_t idLen, size_t labelLen)
{
	Header(w, 'i', idLen);
	w.Str('l', labelLen);
}

bool AllAre(const char *p, char c, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		if (p[i] != c) {
			return false;
		}
	}
	return true;
}

bool GuardIntact(const Guarded &g)
{
	for (size_t i = 0; i < sizeof(g.guard); i++) {
		if (g.guard[i] != 0xEE) {
			return false;
		}
	}
	return true;
}

void InitGuarded(Guarded &g)
{
	g.rec = RecordV2();
	memset(g.guard, 0xEE, sizeof(g.guard));
}

} /* namespace */

ZTEST_SUITE(matter_storage, NULL, NULL, NULL, NULL, NULL);

/* ---- well-formed records ---------------------------------------------- */

/* What ant_bridge.cpp actually stores: an 18-character unique ID and a
 * label, no user data.
 *
 * NOT A STORE/LOAD ROUND TRIP. The record is built by the hand-written Writer
 * above, not by StoreBridgedDevice()'s serialiser, which lives in the vendored
 * bridge_storage_manager.cpp behind CHIP and persistent-storage headers. That
 * the Writer's layout matches StoreBridgedDevice() (endpoint, type, length,
 * ID, length, label, then optional user-data size and bytes, each scalar as
 * its own native bytes) was established by reading it, in the 2026-11-20
 * review. */
ZTEST(matter_storage, test_v2_typical_record_round_trips)
{
	Writer w;
	RecordV2 r;

	w.U16(42);
	w.U16(0x0302);
	w.Size(18);
	w.Bytes("0123456789abcdef01", 18);
	w.Size(11);
	w.Bytes("HRM 12345 A", 11);

	zassert_true(DecodeBridgedDeviceV2(w.buf, w.n, r));
	zassert_equal(r.mEndpointId, 42);
	zassert_equal(r.mDeviceType, 0x0302);
	zassert_equal(r.mUniqueIDLength, 18);
	zassert_str_equal(r.mUniqueID, "0123456789abcdef01");
	zassert_equal(r.mNodeLabelLength, 11);
	zassert_str_equal(r.mNodeLabel, "HRM 12345 A");
	zassert_equal(r.mUserDataSize, 0);
}

ZTEST(matter_storage, test_v2_zero_length_strings_accepted)
{
	Writer w;
	RecordV2 r;

	memset(r.mUniqueID, 'X', sizeof(r.mUniqueID));
	memset(r.mNodeLabel, 'X', sizeof(r.mNodeLabel));
	ValidV2(w, 0, 0);

	zassert_true(DecodeBridgedDeviceV2(w.buf, w.n, r));
	zassert_equal(r.mUniqueIDLength, 0);
	zassert_equal(r.mNodeLabelLength, 0);
	zassert_equal(r.mUniqueID[0], '\0', "empty unique ID not terminated");
	zassert_equal(r.mNodeLabel[0], '\0', "empty label not terminated");
}

/* Capacity - 1 is the longest string that still has room for its NUL. */
ZTEST(matter_storage, test_v2_capacity_minus_one_accepted)
{
	Writer w;
	RecordV2 r;

	ValidV2(w, kUniqueIDSize - 1, kNodeLabelSize - 1);

	zassert_true(DecodeBridgedDeviceV2(w.buf, w.n, r));
	zassert_equal(r.mUniqueIDLength, kUniqueIDSize - 1);
	zassert_true(AllAre(r.mUniqueID, 'i', kUniqueIDSize - 1));
	zassert_equal(r.mUniqueID[kUniqueIDSize - 1], '\0');
	zassert_equal(r.mNodeLabelLength, kNodeLabelSize - 1);
	zassert_true(AllAre(r.mNodeLabel, 'l', kNodeLabelSize - 1));
	zassert_equal(r.mNodeLabel[kNodeLabelSize - 1], '\0');
}

/* The terminator is written, not inherited from a zeroed struct: a reused
 * struct holding a longer string from an earlier load must not show its
 * tail. */
ZTEST(matter_storage, test_v2_terminator_written_over_stale_content)
{
	Writer w;
	RecordV2 r;

	memset(r.mUniqueID, 'X', sizeof(r.mUniqueID));
	memset(r.mNodeLabel, 'X', sizeof(r.mNodeLabel));
	ValidV2(w, 5, 7);

	zassert_true(DecodeBridgedDeviceV2(w.buf, w.n, r));
	zassert_equal(strlen(r.mUniqueID), 5);
	zassert_equal(strlen(r.mNodeLabel), 7);
}

/* ---- destination capacity --------------------------------------------- */

ZTEST(matter_storage, test_v2_unique_id_at_capacity_rejected)
{
	Writer w;
	Guarded g;

	InitGuarded(g);
	ValidV2(w, kUniqueIDSize, 4);
	zassert_false(DecodeBridgedDeviceV2(w.buf, w.n, g.rec), "no room for the NUL");
	zassert_true(GuardIntact(g));
}

ZTEST(matter_storage, test_v2_unique_id_over_capacity_rejected)
{
	Writer w;
	Guarded g;

	InitGuarded(g);
	ValidV2(w, kUniqueIDSize + 1, 4);
	zassert_false(DecodeBridgedDeviceV2(w.buf, w.n, g.rec));
	zassert_true(GuardIntact(g));
}

ZTEST(matter_storage, test_v2_label_at_capacity_rejected)
{
	Writer w;
	Guarded g;

	InitGuarded(g);
	ValidV2(w, 18, kNodeLabelSize);
	zassert_false(DecodeBridgedDeviceV2(w.buf, w.n, g.rec), "no room for the NUL");
	zassert_true(GuardIntact(g));
}

ZTEST(matter_storage, test_v2_label_over_capacity_rejected)
{
	Writer w;
	Guarded g;

	InitGuarded(g);
	ValidV2(w, 18, kNodeLabelSize + 1);
	zassert_false(DecodeBridgedDeviceV2(w.buf, w.n, g.rec));
	zassert_true(GuardIntact(g));
}

/* The finding itself: a label length that fits in the loader's source buffer
 * (sizeof(BridgedDeviceV2) + 128 bytes) but not in mNodeLabel. Upstream copied
 * it, running ~170 bytes past the struct in RestoreBridgedDevices()'s frame. */
ZTEST(matter_storage, test_v2_label_fitting_source_buffer_but_not_field_rejected)
{
	Writer w;
	Guarded g;

	InitGuarded(g);
	Header(w, 'i', 0);
	const size_t fill = kLoaderBufSize - w.n - sizeof(size_t);
	w.Str('l', fill);
	zassert_equal(w.n, kLoaderBufSize);
	zassert_true(fill > kNodeLabelSize + 100, "case lost its point: %zu", fill);

	zassert_false(DecodeBridgedDeviceV2(w.buf, w.n, g.rec));
	zassert_true(GuardIntact(g), "decoder wrote past the struct");
}

/* ---- bytes left in the record ----------------------------------------- */

ZTEST(matter_storage, test_v2_unique_id_longer_than_record_rejected)
{
	Writer w;
	RecordV2 r;

	w.U16(7);
	w.U16(0x0107);
	w.Size(20);
	w.Fill('i', 10);

	zassert_false(DecodeBridgedDeviceV2(w.buf, w.n, r));
}

ZTEST(matter_storage, test_v2_label_longer_than_record_rejected)
{
	Writer w;
	RecordV2 r;

	Header(w, 'i', 18);
	w.Size(12);
	w.Fill('l', 11);

	zassert_false(DecodeBridgedDeviceV2(w.buf, w.n, r));
	/* ... and the exact length is accepted, so the bound is not off by one. */
	w.Fill('l', 1);
	zassert_true(DecodeBridgedDeviceV2(w.buf, w.n, r));
}

ZTEST(matter_storage, test_v2_truncated_header_rejected)
{
	Writer w;
	RecordV2 r;

	ValidV2(w, 4, 4);
	/* Every proper prefix of a valid record is refused. */
	for (size_t len = 0; len < w.n; len++) {
		zassert_false(DecodeBridgedDeviceV2(w.buf, len, r), "prefix of %zu accepted", len);
	}
	zassert_true(DecodeBridgedDeviceV2(w.buf, w.n, r));
}

ZTEST(matter_storage, test_v2_null_buffer_rejected)
{
	RecordV2 r;

	zassert_false(DecodeBridgedDeviceV2(static_cast<const uint8_t *>(nullptr), 100, r));
}

/* ---- user data: upstream's bounds, unchanged ------------------------- */

/* No buffer from the caller: whatever follows is ignored, size reads 0. */
ZTEST(matter_storage, test_user_data_not_requested_ignores_trailer)
{
	Writer w;
	RecordV2 r;

	ValidV2(w, 4, 4);
	w.Size(3);
	w.Fill('u', 3);
	r.mUserDataSize = 99;

	zassert_true(DecodeBridgedDeviceV2(w.buf, w.n, r));
	zassert_equal(r.mUserDataSize, 0);
}

ZTEST(matter_storage, test_user_data_copied_when_it_fits)
{
	Writer w;
	RecordV2 r;
	uint8_t ud[8] = { 0 };

	ValidV2(w, 4, 4);
	w.Size(5);
	w.Bytes("\x01\x02\x03\x04\x05", 5);
	r.mUserData = ud;
	r.mUserDataSize = sizeof(ud);

	zassert_true(DecodeBridgedDeviceV2(w.buf, w.n, r));
	zassert_equal(r.mUserDataSize, 5);
	zassert_mem_equal(ud, "\x01\x02\x03\x04\x05", 5);
	zassert_equal(ud[5], 0, "copied past the stored size");
}

ZTEST(matter_storage, test_user_data_exactly_caller_capacity_accepted)
{
	Writer w;
	RecordV2 r;
	uint8_t ud[kMaxUserDataSize];

	ValidV2(w, 18, 31);
	w.Size(sizeof(ud));
	w.Fill('u', sizeof(ud));
	r.mUserData = ud;
	r.mUserDataSize = sizeof(ud);

	zassert_true(DecodeBridgedDeviceV2(w.buf, w.n, r));
	zassert_equal(r.mUserDataSize, sizeof(ud));
}

ZTEST(matter_storage, test_user_data_zero_size_accepted)
{
	Writer w;
	RecordV2 r;
	uint8_t ud[4];

	ValidV2(w, 4, 4);
	w.Size(0);
	r.mUserData = ud;
	r.mUserDataSize = sizeof(ud);

	zassert_true(DecodeBridgedDeviceV2(w.buf, w.n, r));
	zassert_equal(r.mUserDataSize, 0);
}

ZTEST(matter_storage, test_user_data_over_caller_capacity_rejected)
{
	Writer w;
	RecordV2 r;
	uint8_t ud[4];

	ValidV2(w, 4, 4);
	w.Size(5);
	w.Fill('u', 5);
	r.mUserData = ud;
	r.mUserDataSize = sizeof(ud);

	zassert_false(DecodeBridgedDeviceV2(w.buf, w.n, r));
}

/* A caller who asked for user data gets a failure, not silence, when the
 * record has none - upstream's behaviour. */
ZTEST(matter_storage, test_user_data_size_field_missing_rejected)
{
	Writer w;
	RecordV2 r;
	uint8_t ud[4];

	ValidV2(w, 4, 4);
	r.mUserData = ud;
	r.mUserDataSize = sizeof(ud);

	zassert_false(DecodeBridgedDeviceV2(w.buf, w.n, r));
}

ZTEST(matter_storage, test_user_data_shorter_than_declared_rejected)
{
	Writer w;
	RecordV2 r;
	uint8_t ud[8];

	ValidV2(w, 4, 4);
	w.Size(6);
	w.Fill('u', 5);
	r.mUserData = ud;
	r.mUserDataSize = sizeof(ud);

	zassert_false(DecodeBridgedDeviceV2(w.buf, w.n, r));
}

/* ---- store side --------------------------------------------------------- */

ZTEST(matter_storage, test_store_refuses_what_load_would_refuse)
{
	RecordV2 r;

	r.mUniqueIDLength = kUniqueIDSize - 1;
	r.mNodeLabelLength = kNodeLabelSize - 1;
	zassert_true(StorableBridgedDeviceV2(r));

	r.mUniqueIDLength = 0;
	r.mNodeLabelLength = 0;
	zassert_true(StorableBridgedDeviceV2(r));

	r.mUniqueIDLength = kUniqueIDSize;
	zassert_false(StorableBridgedDeviceV2(r));
	r.mUniqueIDLength = 18;
	r.mNodeLabelLength = kNodeLabelSize;
	zassert_false(StorableBridgedDeviceV2(r));
	r.mNodeLabelLength = SIZE_MAX;
	zassert_false(StorableBridgedDeviceV2(r));
}

ZTEST(matter_storage, test_string_fits_edges)
{
	zassert_false(StringFits(0, 0), "a zero-size array holds no NUL");
	zassert_true(StringFits(0, 1));
	zassert_false(StringFits(1, 1));
	zassert_true(StringFits(31, 32));
	zassert_false(StringFits(32, 32));
	zassert_false(StringFits(SIZE_MAX, 32));
}

/* ---------------------------------------------------------------------------
 * The endpoint high-water mark (security review 2026-11-20 item B), the
 * missing-versus-unreadable mark and the provider quota (security review
 * 2026-11-21).
 *
 * Bridge mirrors what BridgeManager and RestoreBridgedDevices() do with the
 * EndpointHighWater and ProviderSlots functions - Init's load and seed, the
 * restore and its raise, the write-back, AddSingleDevice()'s admission, mark
 * gate, insert, mark store and unwind - over a fake key-value store, so a
 * "reboot" is Boot() again with the persisted state kept. The CHIP side does
 * not build on native_sim; the logic it calls is what is under test here.
 * ------------------------------------------------------------------------- */

namespace
{

/* Fixed endpoints 0 (root), 1 (aggregator), 2 (placeholder). */
constexpr uint16_t kFirstDynamic = 3;

struct Bridge {
	/* Persisted. */
	bool hwPresent = false;
	uint8_t hw[EndpointHighWater::kSize + 1] = { 0 };
	size_t hwLen = 0;
	struct {
		uint16_t ep;
		bool present;
		bool restorable;
		bool live;
	} recs[8] = {};
	size_t nRecs = 0;
	unsigned hwWrites = 0;
	bool mkPresent = false; /* br/brd_ep_mk, the format marker */
	unsigned mkWrites = 0;

	/* Faults. */
	bool hwReadFault = false;  /* the key exists, its load fails */
	bool hwWriteFault = false; /* every store of the key fails */
	bool mkWriteFault = false; /* every store of the marker fails */
	bool createFault = false;  /* CreateEndpoint()'s internal-error path */

	/* Runtime. */
	uint16_t current = 0;
	EndpointHighWater::Mark mark; /* sEndpointMark */
	unsigned live = 0;            /* endpoints a controller could see */
	uint16_t providers = 0;       /* mNumberOfProviders */
	uint16_t maxProviders = 8;    /* kMaxDataProviders */

	bool StoreHw(uint16_t next)
	{
		uint8_t b[EndpointHighWater::kSize];

		if (hwWriteFault) {
			return false;
		}
		EndpointHighWater::Encode(next, b);
		memcpy(hw, b, sizeof(b));
		hwLen = sizeof(b);
		hwPresent = true;
		hwWrites++;
		/* BridgeStorageManager::StoreEndpointHighWater(): the marker
		 * after the mark, best effort. */
		if (EndpointHighWater::NeedsMarker(true, mkPresent)) {
			StoreMk();
		}
		return true;
	}

	void StoreMk()
	{
		if (!mkWriteFault) {
			mkPresent = true;
			mkWrites++;
		}
	}

	/* The ZMS settings loader's answer to an entry that fails to read: it
	 * deletes the setting and never reports it, so it is simply gone. */
	void HideHw()
	{
		hwPresent = false;
		hwLen = 0;
	}

	/* A value put in the store behind the bridge's back (corruption, or a
	 * repair). */
	void PokeHw(const uint8_t *b, size_t n)
	{
		memcpy(hw, b, n);
		hwLen = n;
		hwPresent = true;
	}

	/* BridgeStorageManager::LoadEndpointHighWater(). */
	EndpointHighWater::MarkLoad LoadHw(uint16_t &stored)
	{
		const bool loaded = hwPresent && !hwReadFault;
		const EndpointHighWater::MarkLoad load =
			EndpointHighWater::Classify(loaded, hw, hwLen, hwPresent, mkPresent, stored);

		if (EndpointHighWater::NeedsMarker(load == EndpointHighWater::MarkLoad::Valid, mkPresent)) {
			StoreMk();
		}
		return load;
	}

	/* BridgeManager::Init(): load and seed, restore, persist a raised
	 * counter. */
	void Boot()
	{
		uint16_t stored = 0;
		const EndpointHighWater::MarkLoad load = LoadHw(stored);

		mark = EndpointHighWater::Mark{};
		live = 0;
		providers = 0;
		current = EndpointHighWater::Adopt(mark, kFirstDynamic, load, stored, kFirstDynamic);
		for (size_t i = 0; i < nRecs; i++) {
			recs[i].live = false;
			if (recs[i].present && recs[i].restorable) {
				/* AddSingleDevice() with an index: no mark gate. */
				zassert_true(ProviderSlots::Admit(providers, maxProviders, true));
				ProviderSlots::Inserted(providers, true);
				recs[i].live = true;
				live++;
				current = EndpointHighWater::Raise(current, recs[i].ep, kFirstDynamic);
			}
		}
		if (EndpointHighWater::NeedsWriteBack(mark, kFirstDynamic, current) && StoreHw(current)) {
			mark.persisted = current;
		}
	}

	/* AddSingleDevice() with no index: admit the provider, check the mark is
	 * known (re-reading it if not), insert, mark the id if the stored mark
	 * does not cover it, then CreateEndpoint() makes it live, then (in
	 * ant_bridge.cpp) the record is stored, unless power fails first.
	 * Returns 0 for a refused bind. */
	uint16_t Bind(bool recordStored = true)
	{
		if (!ProviderSlots::Admit(providers, maxProviders, true)) {
			return 0;
		}
		if (!EndpointHighWater::MayAllocate(mark)) {
			uint16_t stored = 0;
			const EndpointHighWater::MarkLoad load = LoadHw(stored);

			current = EndpointHighWater::Adopt(mark, kFirstDynamic, load, stored, current);
			if (!EndpointHighWater::MayAllocate(mark)) {
				return 0;
			}
		}
		ProviderSlots::Inserted(providers, true);

		const uint16_t id = current;
		const uint16_t next = EndpointHighWater::Advance(id, kFirstDynamic);

		if (EndpointHighWater::NeedsMark(id, next, mark.persisted)) {
			if (!StoreHw(next)) {
				ProviderSlots::Erased(providers, true, true);
				return 0;
			}
			mark.persisted = next;
		}
		current = next;
		if (createFault) {
			/* CreateEndpoint() -> SafelyRemoveDevice(): erases the pair and
			 * gives the slot back itself; AddSingleDevice()'s own erase
			 * then finds nothing. */
			providers--;
			ProviderSlots::Erased(providers, true, false);
			return 0;
		}
		live++;
		if (!recordStored) {
			return id;
		}
		zassert_true(nRecs < ARRAY_SIZE(recs));
		recs[nRecs].ep = id;
		recs[nRecs].present = true;
		recs[nRecs].restorable = true;
		recs[nRecs].live = true;
		nRecs++;
		return id;
	}

	/* RemoveEndpointForRow(): SafelyRemoveDevice() gives the slot back. */
	void Unbind(uint16_t ep)
	{
		for (size_t i = 0; i < nRecs; i++) {
			if (recs[i].ep == ep) {
				recs[i].present = false;
				if (recs[i].live) {
					recs[i].live = false;
					live--;
					providers--;
				}
			}
		}
	}

	/* A record that will not restore: corrupt, no heap, unserved type. */
	void Spoil(uint16_t ep)
	{
		for (size_t i = 0; i < nRecs; i++) {
			if (recs[i].ep == ep) {
				recs[i].restorable = false;
			}
		}
	}

	/* A store from a build before the key: records only. */
	void AddLegacyRecord(uint16_t ep)
	{
		zassert_true(nRecs < ARRAY_SIZE(recs));
		recs[nRecs].ep = ep;
		recs[nRecs].present = true;
		recs[nRecs].restorable = true;
		recs[nRecs].live = false;
		nRecs++;
	}
};

} /* namespace */

ZTEST(matter_storage, test_endpoint_hw_round_trip)
{
	static const uint16_t values[] = { kFirstDynamic, 4, 0x0100, 0x7FFF, 0xFFFE };

	for (size_t i = 0; i < ARRAY_SIZE(values); i++) {
		uint8_t b[EndpointHighWater::kSize];
		uint16_t out = 0;

		EndpointHighWater::Encode(values[i], b);
		zassert_true(EndpointHighWater::Decode(b, sizeof(b), out), "value %u", values[i]);
		zassert_equal(out, values[i]);
	}
}

ZTEST(matter_storage, test_endpoint_hw_decode_rejects_bad_values)
{
	uint8_t b[EndpointHighWater::kSize + 1] = { 9, 0, 0 };
	uint8_t invalid[EndpointHighWater::kSize];
	uint16_t out = 1234;

	zassert_false(EndpointHighWater::Decode(nullptr, EndpointHighWater::kSize, out));
	zassert_false(EndpointHighWater::Decode(b, 0, out));
	zassert_false(EndpointHighWater::Decode(b, EndpointHighWater::kSize - 1, out));
	zassert_false(EndpointHighWater::Decode(b, EndpointHighWater::kSize + 1, out));
	EndpointHighWater::Encode(EndpointHighWater::kInvalid, invalid);
	zassert_false(EndpointHighWater::Decode(invalid, sizeof(invalid), out));
	zassert_equal(out, 1234, "a refused value was written out");
}

ZTEST(matter_storage, test_endpoint_hw_seed)
{
	zassert_equal(EndpointHighWater::Seed(kFirstDynamic, false, 40), kFirstDynamic);
	zassert_equal(EndpointHighWater::Seed(kFirstDynamic, true, 1), kFirstDynamic);
	zassert_equal(EndpointHighWater::Seed(kFirstDynamic, true, kFirstDynamic), kFirstDynamic);
	zassert_equal(EndpointHighWater::Seed(kFirstDynamic, true, 40), 40);
}

ZTEST(matter_storage, test_endpoint_hw_advance_keeps_the_wrap_guard)
{
	zassert_equal(EndpointHighWater::Advance(kFirstDynamic, kFirstDynamic), kFirstDynamic + 1);
	zassert_equal(EndpointHighWater::Advance(0xFFFF, kFirstDynamic), kFirstDynamic);
	zassert_equal(EndpointHighWater::Raise(10, 4, kFirstDynamic), 10);
	zassert_equal(EndpointHighWater::Raise(4, 10, kFirstDynamic), 11);
}

/* 0xFFFF is chip::kInvalidEndpointId: never tried, never stored. Upstream's
 * guard only caught the wrap to 0, so 0xFFFE advanced (or a restored 0xFFFE
 * raised) to 0xFFFF - CreateEndpoint() then failed, and the stored 0xFFFF
 * was refused at the next boot, which fell back to reuse. */
ZTEST(matter_storage, test_endpoint_hw_never_yields_the_invalid_id)
{
	zassert_equal(EndpointHighWater::Advance(0xFFFE, kFirstDynamic), kFirstDynamic);
	zassert_equal(EndpointHighWater::Advance(0xFFFD, kFirstDynamic), 0xFFFE);
	zassert_equal(EndpointHighWater::Raise(10, 0xFFFE, kFirstDynamic), kFirstDynamic);
	zassert_equal(EndpointHighWater::Raise(kFirstDynamic, 0xFFFD, kFirstDynamic), 0xFFFE);
}

ZTEST(matter_storage, test_endpoint_hw_needs_mark)
{
	zassert_true(EndpointHighWater::NeedsMark(3, 4, 0), "nothing stored yet");
	zassert_true(EndpointHighWater::NeedsMark(3, 4, 3), "mark 3 does not cover id 3");
	zassert_false(EndpointHighWater::NeedsMark(3, 4, 4), "mark 4 covers id 3");
	zassert_false(EndpointHighWater::NeedsMark(5, 6, 9), "a covered id cost a write");
	zassert_false(EndpointHighWater::NeedsMark(0xFFFE, kFirstDynamic, 0xFFFE), "the wrap lowered the mark");
}

/* Power lost after CreateEndpoint() exposed the id and before its record was
 * stored: the mark was written first, so the id is not handed out again. */
ZTEST(matter_storage, test_endpoint_hw_power_loss_before_the_record_does_not_reuse)
{
	Bridge br;

	br.Boot();
	zassert_equal(br.Bind(), 3);
	zassert_equal(br.Bind(false), 4);
	br.Boot();
	zassert_equal(br.Bind(), 5, "endpoint 4 was exposed, lost, and reused");
	zassert_equal(br.hwWrites, 3, "one write per new id, and only one");
}

/* No key at all: exactly upstream's max(restored) + 1. */
ZTEST(matter_storage, test_endpoint_hw_missing_key_falls_back_to_max_restored_plus_one)
{
	Bridge br;

	br.AddLegacyRecord(3);
	br.AddLegacyRecord(7);
	br.AddLegacyRecord(5);
	br.Boot();
	zassert_equal(br.current, 8);

	Bridge empty;

	empty.Boot();
	zassert_equal(empty.current, kFirstDynamic);
	zassert_equal(empty.hwWrites, 0, "an empty bridge wrote the key at boot");
}

/* The plain case: unbind the newest sensor, reboot, bind another. */
ZTEST(matter_storage, test_endpoint_hw_removed_top_endpoint_not_reused_after_reboot)
{
	Bridge br;

	br.Boot();
	zassert_equal(br.Bind(), 3);
	zassert_equal(br.Bind(), 4);
	zassert_equal(br.Bind(), 5);
	br.Unbind(5);
	br.Boot();
	zassert_equal(br.Bind(), 6, "endpoint 5 was reused for a different device");
}

/* The top record does not restore (corrupt, heap, unserved type). */
ZTEST(matter_storage, test_endpoint_hw_skipped_top_record_not_reused_after_reboot)
{
	Bridge br;

	br.Boot();
	br.Bind();
	br.Bind();
	const uint16_t top = br.Bind();

	br.Spoil(top);
	br.Boot();
	zassert_equal(br.Bind(), top + 1, "endpoint %u was reused for a different device", top);

	/* Every record gone, two reboots: still past everything ever used. */
	br.Unbind(3);
	br.Unbind(4);
	br.Unbind(top + 1);
	br.Boot();
	br.Boot();
	zassert_equal(br.Bind(), top + 2);
}

/* A store from before the key: the first boot persists what it restored, so
 * unbinding the top device before any new bind cannot reuse it either. */
ZTEST(matter_storage, test_endpoint_hw_upgraded_store_persists_restored_high_water)
{
	Bridge br;

	br.AddLegacyRecord(3);
	br.AddLegacyRecord(4);
	br.AddLegacyRecord(5);
	br.Boot();
	zassert_equal(br.current, 6);
	zassert_true(br.hwPresent, "the restored high-water mark was not persisted");
	br.Unbind(5);
	br.Boot();
	zassert_equal(br.Bind(), 6, "endpoint 5 was reused after an upgrade");

	/* And a boot that changes nothing writes nothing. */
	const unsigned writes = br.hwWrites;

	br.Boot();
	zassert_equal(br.hwWrites, writes, "an unchanged boot rewrote the key");
}

/* ---- missing versus unreadable mark (security review 2026-11-21) ------- */

ZTEST(matter_storage, test_endpoint_hw_classify)
{
	uint8_t good[EndpointHighWater::kSize];
	uint8_t invalid[EndpointHighWater::kSize];
	uint16_t out = 1234;

	EndpointHighWater::Encode(9, good);
	EndpointHighWater::Encode(EndpointHighWater::kInvalid, invalid);

	zassert_equal(EndpointHighWater::Classify(false, good, 0, false, false, out), EndpointHighWater::MarkLoad::Absent);
	zassert_equal(EndpointHighWater::Classify(false, good, 0, true, false, out), EndpointHighWater::MarkLoad::Unreadable,
		      "a key that exists but did not load was taken for a legacy store");
	zassert_equal(EndpointHighWater::Classify(true, good, 1, true, false, out), EndpointHighWater::MarkLoad::Unreadable,
		      "a short value was taken for a legacy store");
	zassert_equal(EndpointHighWater::Classify(true, good, EndpointHighWater::kSize + 1, true, false, out),
		      EndpointHighWater::MarkLoad::Unreadable, "an oversized value was taken for a legacy store");
	zassert_equal(EndpointHighWater::Classify(true, invalid, sizeof(invalid), true, false, out),
		      EndpointHighWater::MarkLoad::Unreadable, "0xFFFF was taken for a legacy store");
	zassert_equal(out, 1234, "a refused value was written out");
	zassert_equal(EndpointHighWater::Classify(true, good, sizeof(good), true, false, out), EndpointHighWater::MarkLoad::Valid);
	zassert_equal(out, 9);

	/* With the marker (security review 2026-11-22): a missing key is a
	 * lost one. Every other row reads as without it. */
	out = 1234;
	zassert_equal(EndpointHighWater::Classify(false, good, 0, false, true, out),
		      EndpointHighWater::MarkLoad::Unreadable, "a hidden key on a marked store was taken for a legacy store");
	zassert_equal(EndpointHighWater::Classify(false, good, 0, true, true, out), EndpointHighWater::MarkLoad::Unreadable);
	zassert_equal(EndpointHighWater::Classify(true, invalid, sizeof(invalid), true, true, out),
		      EndpointHighWater::MarkLoad::Unreadable);
	zassert_equal(out, 1234);
	zassert_equal(EndpointHighWater::Classify(true, good, sizeof(good), true, true, out), EndpointHighWater::MarkLoad::Valid);
	zassert_equal(out, 9);

	/* The marker follows the mark, never precedes it. */
	zassert_true(EndpointHighWater::NeedsMarker(true, false));
	zassert_false(EndpointHighWater::NeedsMarker(true, true));
	zassert_false(EndpointHighWater::NeedsMarker(false, false), "a marker beside no mark reads as a lost mark");
	zassert_false(EndpointHighWater::NeedsMarker(false, true));
}

ZTEST(matter_storage, test_endpoint_hw_unknown_mark_blocks_allocation_and_write_back)
{
	EndpointHighWater::Mark mark;

	zassert_equal(EndpointHighWater::Adopt(mark, kFirstDynamic, EndpointHighWater::MarkLoad::Unreadable, 0, 7), 7);
	zassert_false(EndpointHighWater::MayAllocate(mark), "an unreadable mark allowed a new id");
	zassert_false(EndpointHighWater::NeedsWriteBack(mark, kFirstDynamic, 7),
		      "an unreadable mark would be overwritten with max(restored) + 1");

	/* A later read that succeeds raises the counter to the stored mark, or
	 * keeps a counter the restore raised past it. */
	zassert_equal(EndpointHighWater::Adopt(mark, kFirstDynamic, EndpointHighWater::MarkLoad::Valid, 12, 7), 12);
	zassert_true(EndpointHighWater::MayAllocate(mark));
	zassert_equal(mark.persisted, 12);
	zassert_equal(EndpointHighWater::Adopt(mark, kFirstDynamic, EndpointHighWater::MarkLoad::Valid, 5, 7), 7);

	/* Confirmed absence is the legacy fallback, as before. */
	EndpointHighWater::Mark legacy;

	zassert_equal(EndpointHighWater::Adopt(legacy, kFirstDynamic, EndpointHighWater::MarkLoad::Absent, 0,
					       kFirstDynamic),
		      kFirstDynamic);
	zassert_true(EndpointHighWater::MayAllocate(legacy));
	zassert_true(EndpointHighWater::NeedsWriteBack(legacy, kFirstDynamic, 6));
	zassert_false(EndpointHighWater::NeedsWriteBack(legacy, kFirstDynamic, kFirstDynamic));
}

/* The review's case: the top endpoint was unbound, then the mark cannot be
 * read at the next boot. The fallback would hand its id to a new sensor. */
ZTEST(matter_storage, test_endpoint_hw_read_fault_does_not_reuse_unbound_top)
{
	Bridge br;

	br.Boot();
	zassert_equal(br.Bind(), 3);
	zassert_equal(br.Bind(), 4);
	zassert_equal(br.Bind(), 5);
	br.Unbind(5);

	const unsigned writes = br.hwWrites;

	br.hwReadFault = true;
	br.Boot();
	zassert_equal(br.live, 2, "the stored devices were not restored");
	zassert_equal(br.hwWrites, writes, "the unreadable mark was overwritten at boot");
	for (int i = 0; i < 3; i++) {
		zassert_equal(br.Bind(), 0, "a new id (endpoint 5?) was handed out under an unreadable mark");
	}
	zassert_equal(br.providers, 2, "a deferred bind kept a provider slot");

	/* The store recovers: the next retry reads the mark and goes on past it. */
	br.hwReadFault = false;
	zassert_equal(br.Bind(), 6, "endpoint 5 was reused after the read recovered");
}

/* A malformed value (wrong size, or 0xFFFF) is unreadable too, not legacy. */
ZTEST(matter_storage, test_endpoint_hw_malformed_mark_defers_until_repaired)
{
	uint8_t invalid[EndpointHighWater::kSize];
	uint8_t repaired[EndpointHighWater::kSize];
	const uint8_t shortValue[1] = { 9 };
	Bridge br;

	EndpointHighWater::Encode(EndpointHighWater::kInvalid, invalid);
	br.AddLegacyRecord(3);
	br.AddLegacyRecord(4);
	br.AddLegacyRecord(5);
	br.PokeHw(invalid, sizeof(invalid));
	br.Boot();
	zassert_equal(br.live, 3);
	zassert_equal(br.current, 6, "restored ids did not raise the counter");
	zassert_equal(br.hwWrites, 0, "a malformed mark was overwritten at boot");
	zassert_equal(br.Bind(), 0, "a new id was handed out under a malformed mark");

	br.PokeHw(shortValue, sizeof(shortValue));
	zassert_equal(br.Bind(), 0, "a new id was handed out under a short mark");

	EndpointHighWater::Encode(9, repaired);
	br.PokeHw(repaired, sizeof(repaired));
	zassert_equal(br.Bind(), 9, "the repaired mark was not adopted");
	zassert_equal(br.Bind(), 10);
}

/* ---- a hidden mark: the format marker (security review 2026-11-22) ----- */

/* The review's case again, with the fault Zephyr really produces: the mark is
 * not unreadable but GONE (the ZMS loader deleted it). Without the marker this
 * is a legacy store and max(restored) + 1 hands out the unbound top id. */
ZTEST(matter_storage, test_endpoint_hw_hidden_mark_on_a_marked_store_does_not_reuse)
{
	Bridge br;

	br.Boot();
	zassert_equal(br.Bind(), 3);
	zassert_equal(br.Bind(), 4);
	zassert_equal(br.Bind(), 5);
	zassert_true(br.mkPresent, "the first stored mark wrote no marker");
	br.Unbind(5);

	br.HideHw();
	br.Boot();
	zassert_equal(br.live, 2, "the stored devices were not restored");
	zassert_false(br.hwPresent, "the hidden mark was overwritten with max(restored) + 1 at boot");
	for (int i = 0; i < 3; i++) {
		zassert_equal(br.Bind(), 0, "endpoint 5 was handed out after its mark vanished");
	}
	zassert_equal(br.providers, 2, "a deferred bind kept a provider slot");
}

/* One marker write per store, not one per mark write. */
ZTEST(matter_storage, test_endpoint_hw_marker_is_written_once)
{
	Bridge br;

	br.Boot();
	zassert_false(br.mkPresent, "an empty bridge wrote the marker before any mark");
	for (int i = 0; i < 4; i++) {
		zassert_not_equal(br.Bind(), 0);
	}
	br.Boot();
	zassert_equal(br.Bind(), 7);
	zassert_equal(br.mkWrites, 1);
}

/* A store from before the marker (it has the mark): the boot that finds the
 * mark Valid writes the marker, so the next loss is caught. */
ZTEST(matter_storage, test_endpoint_hw_upgraded_store_gets_its_marker_at_boot)
{
	Bridge br;
	uint8_t b[EndpointHighWater::kSize];

	br.AddLegacyRecord(3);
	br.AddLegacyRecord(4);
	EndpointHighWater::Encode(6, b);
	br.PokeHw(b, sizeof(b));
	br.Boot();
	zassert_true(br.mkPresent, "a Valid mark on an unmarked store got no marker");
	zassert_equal(br.hwWrites, 0, "an unchanged mark was rewritten");

	br.HideHw();
	br.Boot();
	zassert_equal(br.Bind(), 0, "endpoint 5 or 6 was handed out after the mark vanished");
}

/* The marker lost alone: the mark still loads, nothing is at risk, and the
 * marker is put back. Both lost is the double fault the design accepts. */
ZTEST(matter_storage, test_endpoint_hw_lost_marker_alone_is_rewritten)
{
	Bridge br;

	br.Boot();
	zassert_equal(br.Bind(), 3);
	zassert_equal(br.Bind(), 4);
	br.mkPresent = false;
	br.Boot();
	zassert_true(br.mkPresent);
	zassert_equal(br.Bind(), 5);
}

/* A marker write that fails is retried with the next mark write or load, and
 * until then the store reads as unmarked (as before the marker existed). */
ZTEST(matter_storage, test_endpoint_hw_failed_marker_write_is_retried)
{
	Bridge br;

	br.mkWriteFault = true;
	br.Boot();
	zassert_equal(br.Bind(), 3);
	zassert_false(br.mkPresent);
	br.mkWriteFault = false;
	zassert_equal(br.Bind(), 4);
	zassert_true(br.mkPresent, "the marker was not retried with the next mark");
}

/* ---- the provider quota (security review 2026-11-21) ------------------- */

ZTEST(matter_storage, test_provider_slots_follow_the_map)
{
	uint16_t count = 0;

	zassert_true(ProviderSlots::Admit(count, 2, true));
	zassert_equal(count, 0, "admission alone took a slot");
	ProviderSlots::Inserted(count, true);
	zassert_equal(count, 1);
	ProviderSlots::Erased(count, true, false);
	zassert_equal(count, 1, "an erase that removed nothing gave a slot back");
	ProviderSlots::Erased(count, true, true);
	zassert_equal(count, 0);

	/* A provider already in the map (a second device on it) is not counted. */
	ProviderSlots::Inserted(count, false);
	ProviderSlots::Erased(count, false, true);
	zassert_equal(count, 0);

	count = 2;
	zassert_false(ProviderSlots::Admit(count, 2, true), "the quota was not enforced");
	zassert_true(ProviderSlots::Admit(count, 2, false), "a known provider was refused");
	zassert_equal(count, 2);
}

/* The review's case: the mark write fails on every retry; once storage
 * recovers, a bind must still succeed. */
ZTEST(matter_storage, test_provider_slot_returned_after_failed_reservations)
{
	Bridge br;

	br.maxProviders = 2;
	br.Boot();
	br.hwWriteFault = true;
	for (int i = 0; i < 5; i++) {
		zassert_equal(br.Bind(), 0);
	}
	zassert_equal(br.providers, 0, "failed endpoint reservations kept %u provider slots", br.providers);

	br.hwWriteFault = false;
	zassert_equal(br.Bind(), 3, "storage recovered but the bind was refused");
	zassert_equal(br.Bind(), 4);
	zassert_equal(br.Bind(), 0, "the provider quota is no longer enforced");
	zassert_equal(br.providers, 2);
}

/* CreateEndpoint()'s internal-error path already gives the slot back through
 * SafelyRemoveDevice(); AddSingleDevice()'s unwind must not do it again. */
ZTEST(matter_storage, test_provider_slot_not_returned_twice)
{
	Bridge br;

	br.maxProviders = 2;
	br.Boot();
	zassert_equal(br.Bind(), 3);
	br.createFault = true;
	zassert_equal(br.Bind(), 0);
	zassert_equal(br.Bind(), 0);
	zassert_equal(br.providers, 1, "provider count %u after two failed creations", br.providers);
	br.createFault = false;
	zassert_equal(br.Bind(), 6);
	zassert_equal(br.Bind(), 0, "a double give-back let a third provider in");
}

/* ---- renamed-label writes (security review 2026-11-22) ----------------- */

namespace
{

/* ant_bridge.cpp's flush, reduced to the write decision: every row of a
 * source composes the same label in a pass and asks LabelPersist whether to
 * store it. Counts the StoreBridgedDevice() calls that would happen. */
struct ModelSource {
	static constexpr size_t kRows = 3;
	LabelPersist::Stored rows[kRows] = {};
	LabelPersist::Budget budget = {};
	uint32_t writes = 0;

	void Create(const char *label)
	{
		for (LabelPersist::Stored &r : rows) {
			LabelPersist::Persisted(r, LabelPersist::Hash(label, kNodeLabelSize - 1));
		}
	}

	void Pass(const char *label, uint32_t pass)
	{
		uint32_t h = LabelPersist::Hash(label, kNodeLabelSize - 1);

		for (LabelPersist::Stored &r : rows) {
			if (LabelPersist::Decide(r, h, budget, pass) == LabelPersist::Decision::Persist) {
				writes++;
				LabelPersist::Persisted(r, h);
			}
		}
	}
};

} /* namespace */

ZTEST(matter_storage, test_label_persist_hash_is_fnv1a_over_the_stored_bytes)
{
	/* FNV-1a 32 reference vectors. */
	zassert_equal(LabelPersist::Hash("", 31), 0x811c9dc5u);
	zassert_equal(LabelPersist::Hash("a", 31), 0xe40c292cu);
	zassert_equal(LabelPersist::Hash("foobar", 31), 0xbf9cf968u);
	/* Bounded by maxLen (a record stores at most capacity - 1 bytes) and
	 * by the NUL, whichever comes first. */
	zassert_equal(LabelPersist::Hash("foobar", 3), LabelPersist::Hash("foo", 31));
	zassert_equal(LabelPersist::Hash(nullptr, 31), 0x811c9dc5u);
}

ZTEST(matter_storage, test_label_persist_unchanged_label_writes_nothing)
{
	/* The adoption case: every boot re-pushes each adopted row's composed
	 * name, which is normally the stored one. */
	ModelSource src;

	src.Create("Indoor Bike 51234 Speed");
	for (uint32_t pass = 1; pass <= 100; pass++) {
		src.Pass("Indoor Bike 51234 Speed", pass);
	}
	zassert_equal(src.writes, 0, "%u writes for an unchanged label", src.writes);
	zassert_equal(src.budget.used, 0, "an unchanged label charged the budget");
}

ZTEST(matter_storage, test_label_persist_unknown_stored_label_persists)
{
	/* A creation whose store failed: nothing is known about the record. */
	LabelPersist::Stored stored = {};
	LabelPersist::Budget budget = {};
	uint32_t h = LabelPersist::Hash("Treadmill 7 Speed", kNodeLabelSize - 1);

	zassert_equal(LabelPersist::Decide(stored, h, budget, 1), LabelPersist::Decision::Persist);
	zassert_equal(budget.used, 1);
	LabelPersist::Persisted(stored, h);
	zassert_equal(LabelPersist::Decide(stored, h, budget, 2), LabelPersist::Decision::Unchanged);
}

ZTEST(matter_storage, test_label_persist_alternating_label_is_bounded_per_boot)
{
	/* The review's attack: the equipment type flips each second, so the
	 * composed label alternates. Every row of the source used to be
	 * rewritten every pass - 300 writes here. */
	ModelSource src;
	uint32_t pass;

	src.Create("Indoor Bike 51234 Speed");
	for (pass = 1; pass <= 100; pass++) {
		src.Pass((pass & 1u) ? "Treadmill 51234 Speed" : "Indoor Bike 51234 Speed", pass);
	}
	zassert_equal(src.budget.used, LabelPersist::kMaxPersistedRenamesPerSource);
	zassert_equal(src.writes, LabelPersist::kMaxPersistedRenamesPerSource * ModelSource::kRows,
		      "%u writes", src.writes);

	/* Over budget the stored label stays whatever the last write left
	 * (here the bike name, written by pass 4), and a label equal to it is
	 * still Unchanged rather than OverBudget. */
	uint32_t bike = LabelPersist::Hash("Indoor Bike 51234 Speed", kNodeLabelSize - 1);
	uint32_t mill = LabelPersist::Hash("Treadmill 51234 Speed", kNodeLabelSize - 1);

	zassert_equal(LabelPersist::Decide(src.rows[0], bike, src.budget, pass),
		      LabelPersist::Decision::Unchanged);
	zassert_equal(LabelPersist::Decide(src.rows[0], mill, src.budget, pass + 1),
		      LabelPersist::Decision::OverBudget);
}

ZTEST(matter_storage, test_label_persist_one_charge_per_rename_event_per_source)
{
	ModelSource a;
	ModelSource b;

	a.Create("Fitness Equip 1 Speed");
	b.Create("Fitness Equip 2 Speed");

	/* One rename of A: all three rows written, one charge. */
	a.Pass("Indoor Bike 1 Speed", 1);
	zassert_equal(a.writes, ModelSource::kRows);
	zassert_equal(a.budget.used, 1, "one rename event charged %u", a.budget.used);

	/* A spending its whole budget leaves B's untouched. */
	a.Pass("Treadmill 1 Speed", 2);
	a.Pass("Rower 1 Speed", 3);
	a.Pass("Climber 1 Speed", 4);
	a.Pass("Elliptical 1 Speed", 5);
	zassert_equal(a.budget.used, LabelPersist::kMaxPersistedRenamesPerSource);
	b.Pass("Indoor Bike 2 Speed", 5);
	zassert_equal(b.writes, ModelSource::kRows, "a busy source spent another source's budget");
	zassert_equal(b.budget.used, 1);
}

/* ---- UniqueID forms (TODO 2026-11-24) ----------------------------------- */

namespace
{
constexpr uint64_t kKey = 0x3f2a91c40e77b212ULL;
constexpr uint8_t kTypeTemperature = 0x10; /* RADIANT_FIELD_TEMPERATURE */
constexpr uint8_t kTypeOccupancy = 0x02;   /* RADIANT_FIELD_OCCUPANCY */
} /* namespace */

ZTEST(matter_storage, test_unique_id_derived_is_the_old_form_byte_for_byte)
{
	static const uint64_t keys[] = { kKey, 0, UINT64_MAX, 0x00000001ffffffffULL, 0xabcdef0000000000ULL };
	static const uint8_t ids[] = { 0, 1, 4, 0x26, 0xff };
	char got[kUniqueIDSize + 1];
	char old[kUniqueIDSize + 1];

	/* A known vector, then the formatter ant_bridge.cpp used before. */
	zassert_equal(UniqueId::Format(got, sizeof(got), kKey, 5, kTypeOccupancy, true), 18u);
	zassert_mem_equal(got, "3f2a91c40e77b21205", 19);

	for (size_t k = 0; k < ARRAY_SIZE(keys); k++) {
		for (size_t i = 0; i < ARRAY_SIZE(ids); i++) {
			snprintf(old, sizeof(old), "%08x%08x%02x", static_cast<unsigned int>(keys[k] >> 32),
				 static_cast<unsigned int>(keys[k] & 0xFFFFFFFFu), ids[i]);
			/* The field type does not enter a derived id. */
			zassert_equal(UniqueId::Format(got, sizeof(got), keys[k], ids[i], kTypeTemperature, true),
				      UniqueId::kDerivedLength);
			zassert_mem_equal(got, old, UniqueId::kDerivedLength + 1, "key %u/%u id %u", (unsigned)k,
					  (unsigned)i, ids[i]);
		}
	}
}

ZTEST(matter_storage, test_unique_id_measured_carries_the_field_type)
{
	char temp[kUniqueIDSize + 1];
	char other[kUniqueIDSize + 1];
	char derived[kUniqueIDSize + 1];

	zassert_equal(UniqueId::Format(temp, sizeof(temp), kKey, 0, kTypeTemperature, false), 21u);
	zassert_mem_equal(temp, "3f2a91c40e77b21200t10", 22);
	zassert_equal(strlen(temp), UniqueId::kMeasuredLength);

	/* Within Matter's 32 and a stored record's 31 plus NUL. */
	zassert_true(UniqueId::kMeasuredLength <= UniqueId::kMatterMaxLength);
	zassert_true(UniqueId::kMeasuredLength < kUniqueIDSize);

	/* Same sensor and field id: another type, or the rule output on that id,
	 * is another device. */
	zassert_equal(UniqueId::Format(other, sizeof(other), kKey, 0, kTypeOccupancy, false), 21u);
	zassert_true(strcmp(temp, other) != 0);
	zassert_equal(UniqueId::Format(derived, sizeof(derived), kKey, 0, kTypeTemperature, true), 18u);
	zassert_true(strcmp(temp, derived) != 0);
	/* And the measured form is the derived one plus the suffix, so the stored
	 * prefix still reads as the sensor's key and field. */
	zassert_mem_equal(temp, derived, UniqueId::kDerivedLength);
	zassert_mem_equal(temp + UniqueId::kDerivedLength, "t10", 4);
}

ZTEST(matter_storage, test_unique_id_refuses_a_buffer_without_room_for_the_nul)
{
	char buf[kUniqueIDSize + 1];

	memset(buf, 'x', sizeof(buf));
	zassert_equal(UniqueId::Format(buf, UniqueId::kMeasuredLength, kKey, 0, kTypeTemperature, false), 0u);
	zassert_equal(buf[0], '\0');
	zassert_equal(buf[1], 'x', "wrote past the refusal");
	zassert_equal(UniqueId::Format(buf, UniqueId::kMeasuredLength + 1, kKey, 0, kTypeTemperature, false),
		      UniqueId::kMeasuredLength);
	zassert_equal(buf[UniqueId::kMeasuredLength], '\0');

	zassert_equal(UniqueId::Format(buf, UniqueId::kDerivedLength, kKey, 0, 0, true), 0u);
	zassert_equal(UniqueId::Format(buf, UniqueId::kDerivedLength + 1, kKey, 0, 0, true),
		      UniqueId::kDerivedLength);
	zassert_equal(UniqueId::Format(nullptr, 64, kKey, 0, 0, true), 0u);
	zassert_equal(UniqueId::Format(buf, 0, kKey, 0, 0, true), 0u);
}

/* ---- The frozen endpoint scheme (ADR 0028, 2026-12-04) ------------------ */

/*
 * Golden vectors. NOT derived from reading the code: generated on 2026-12-04
 * by compiling master ff4e1c17's StableKey() (ant_bridge.cpp:326, verbatim)
 * and UniqueId::Format() on a host and printing their output. That scheme
 * passed on air on 2026-12-03 and is frozen at first release: if one of these
 * fails, the change re-identifies endpoints a controller already knows, and
 * needs a migration (ADR 0028), not a new vector.
 */
namespace
{
struct GoldenId {
	uint16_t devnum;
	uint8_t devtype;
	uint8_t transType;
	uint8_t fieldId;
	uint8_t fieldType;
	bool derived;
	uint64_t key;
	const char *uniqueId;
};

const GoldenId kGolden[] = {
	/* HR strap #11625: a measured field, and a derived rule output (whose
	 * field type does not enter the id). */
	{ 11625u, 0x78u, 0x01u, 0x00u, 0x01u, false, 0xc22421c43b40a478ULL, "c22421c43b40a47800t01" },
	{ 11625u, 0x78u, 0x01u, 0x40u, 0x00u, true, 0xc22421c43b40a478ULL, "c22421c43b40a47840" },
	{ 11625u, 0x78u, 0x01u, 0x40u, 0x37u, true, 0xc22421c43b40a478ULL, "c22421c43b40a47840" },
	/* The same strap with another transmission type is another sensor. */
	{ 11625u, 0x78u, 0x81u, 0x00u, 0x01u, false, 0xc223a1c43b3fcaf8ULL, "c223a1c43b3fcaf800t01" },
	/* FE-C trainer. */
	{ 54321u, 0x11u, 0x05u, 0x0Du, 0x22u, false, 0x80f336edd3f25e6aULL, "80f336edd3f25e6a0dt22" },
	{ 54321u, 0x11u, 0x05u, 0x41u, 0x00u, true, 0x80f336edd3f25e6aULL, "80f336edd3f25e6a41" },
	/* Environment sensor: one field id, two field types, two devices. */
	{ 1234u, 0x19u, 0x05u, 0x00u, 0x10u, false, 0x666ed05642852bd1ULL, "666ed05642852bd100t10" },
	{ 1234u, 0x19u, 0x05u, 0x00u, 0x11u, false, 0x666ed05642852bd1ULL, "666ed05642852bd100t11" },
	/* Edges. */
	{ 0u, 0x00u, 0x00u, 0x00u, 0x00u, true, 0x4d25767f9dce13f5ULL, "4d25767f9dce13f500" },
	{ 0u, 0x00u, 0x00u, 0x00u, 0x00u, false, 0x4d25767f9dce13f5ULL, "4d25767f9dce13f500t00" },
	{ 65535u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, false, 0x994f76653e2a3951ULL, "994f76653e2a3951fftff" },
	{ 65535u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, true, 0x994f76653e2a3951ULL, "994f76653e2a3951ff" },
};
} /* namespace */

ZTEST(matter_storage, test_frozen_stable_key_golden_vectors)
{
	for (size_t i = 0; i < ARRAY_SIZE(kGolden); i++) {
		const GoldenId &g = kGolden[i];

		zassert_equal(UniqueId::StableKey(g.devnum, g.devtype, g.transType), g.key, "vector %u",
			      static_cast<unsigned>(i));
	}
}

ZTEST(matter_storage, test_frozen_unique_id_golden_vectors)
{
	for (size_t i = 0; i < ARRAY_SIZE(kGolden); i++) {
		const GoldenId &g = kGolden[i];
		const uint64_t key = UniqueId::StableKey(g.devnum, g.devtype, g.transType);
		char got[kUniqueIDSize + 1];
		uint64_t parsedKey = 0;
		uint8_t parsedId = 0;
		bool parsedDerived = !g.derived;

		zassert_equal(UniqueId::Format(got, sizeof(got), key, g.fieldId, g.fieldType, g.derived),
			      strlen(g.uniqueId), "vector %u", static_cast<unsigned>(i));
		zassert_str_equal(got, g.uniqueId, "vector %u", static_cast<unsigned>(i));

		/* And a stored id reads back to the same sensor and field. */
		zassert_true(UniqueId::Parse(g.uniqueId, &parsedKey, &parsedId, &parsedDerived), "vector %u",
			     static_cast<unsigned>(i));
		zassert_equal(parsedKey, g.key);
		zassert_equal(parsedId, g.fieldId);
		zassert_equal(parsedDerived, g.derived);
	}
}

ZTEST(matter_storage, test_frozen_storage_keys_and_versions)
{
	struct {
		const char *node;
		const char *full;
	} const keys[] = {
		{ StorageLayout::kDevicesCount, "br/brd_cnt" },
		{ StorageLayout::kDevicesIndexes, "br/brd_ids" },
		{ StorageLayout::kDevice, "br/brd" },
		{ StorageLayout::kVersion, "br/ver" },
		{ StorageLayout::kEndpointHighWater, "br/brd_ep_hw" },
		{ StorageLayout::kEndpointHighWaterMarker, "br/brd_ep_mk" },
	};
	/* CONFIG_NCS_SAMPLE_MATTER_STORAGE_MAX_KEY_LEN's default, NUL included;
	 * PersistentStorageNode::GetKey() refuses a longer key. */
	constexpr size_t kMaxKeyLen = 18;
	char full[32];

	zassert_str_equal(StorageLayout::kBridge, "br");
	for (size_t i = 0; i < ARRAY_SIZE(keys); i++) {
		/* GetKey()'s "%s/%s" join. */
		snprintf(full, sizeof(full), "%s/%s", StorageLayout::kBridge, keys[i].node);
		zassert_str_equal(full, keys[i].full);
		zassert_true(strlen(full) + 1 <= kMaxKeyLen, "%s", full);
	}
	/* The longest device record key: index 255. */
	snprintf(full, sizeof(full), "%s/%s/%u", StorageLayout::kBridge, StorageLayout::kDevice, 255u);
	zassert_true(strlen(full) + 1 <= kMaxKeyLen);

	/* No version bump during beta, and none after release without a
	 * migration (ADR 0028). */
	zassert_equal(StorageLayout::kCurrentVersion, 2);
	zassert_equal(StorageLayout::kEndpointHighWaterMarkerValue, 1);
	zassert_equal(EndpointHighWater::kSize, 2u);
}

/* ---- orphan collection (TODO 2026-11-24) -------------------------------- */

namespace
{
/* ant_bridge.cpp's RestoredDevice, as far as the policy reads it. */
struct ModelRestored {
	bool used;
	bool claimed;
	char uniqueID[kUniqueIDSize + 1];
};

ModelRestored Entry(bool used, bool claimed, const char *uniqueID)
{
	ModelRestored r = {};

	r.used = used;
	r.claimed = claimed;
	strncpy(r.uniqueID, uniqueID, sizeof(r.uniqueID) - 1);
	return r;
}

/* No current row wants anything. */
bool NoRowAdopts(const ModelRestored &)
{
	return false;
}

/* ant_bridge.cpp's RowWouldAdopt(): the UniqueIDs of the rows that exist now. */
struct RowsAdopt {
	const char *const *ids;
	size_t n;

	bool operator()(const ModelRestored &r) const
	{
		for (size_t i = 0; i < n; i++) {
			if (strcmp(ids[i], r.uniqueID) == 0) {
				return true;
			}
		}
		return false;
	}
};
} /* namespace */

ZTEST(matter_storage, test_orphan_collected_only_when_the_bridge_is_full)
{
	zassert_false(Orphans::Needed(0, 16));
	zassert_false(Orphans::Needed(15, 16));
	zassert_true(Orphans::Needed(16, 16));
	zassert_true(Orphans::Needed(17, 16));
}

ZTEST(matter_storage, test_orphan_pick_is_the_oldest_unclaimed)
{
	/* Creation order: 0 claimed, 1 a skipped (unreadable) record, 2 and 3
	 * unclaimed. 2 is the oldest orphan. */
	ModelRestored r[] = { Entry(true, true, "a"), Entry(false, false, ""), Entry(true, false, "c"),
			      Entry(true, false, "d") };

	zassert_equal(Orphans::PickOldest(r, ARRAY_SIZE(r), NoRowAdopts), 2);

	/* Collected (ant_bridge.cpp clears `used`): the next one is 3. */
	r[2].used = false;
	zassert_equal(Orphans::PickOldest(r, ARRAY_SIZE(r), NoRowAdopts), 3);

	/* A claim before collection takes it out of the running. */
	r[3].claimed = true;
	zassert_equal(Orphans::PickOldest(r, ARRAY_SIZE(r), NoRowAdopts), Orphans::kNone);
}

ZTEST(matter_storage, test_orphan_none_when_every_restored_endpoint_is_claimed)
{
	ModelRestored all[16];

	for (size_t i = 0; i < ARRAY_SIZE(all); i++) {
		all[i] = Entry(true, true, "x");
	}
	zassert_equal(Orphans::PickOldest(all, ARRAY_SIZE(all), NoRowAdopts), Orphans::kNone);

	ModelRestored none[4] = {};

	zassert_equal(Orphans::PickOldest(none, ARRAY_SIZE(none), NoRowAdopts), Orphans::kNone);
	zassert_equal(Orphans::PickOldest(static_cast<const ModelRestored *>(nullptr), 4, NoRowAdopts),
		      Orphans::kNone);

	/* The last entry alone. */
	all[15].claimed = false;
	zassert_equal(Orphans::PickOldest(all, ARRAY_SIZE(all), NoRowAdopts), 15);
}

ZTEST(matter_storage, test_orphan_pick_skips_one_a_current_row_will_adopt)
{
	/* 0 is the oldest unclaimed entry, but a row exists for it - created
	 * later in the same flush pass, say - so it is not an orphan. 1 is. */
	ModelRestored r[] = { Entry(true, false, "3f2a91c40e77b21200"), Entry(true, false, "00000000000000aa00t10"),
			      Entry(true, false, "00000000000000bb01") };
	static const char *const wantFirst[] = { "3f2a91c40e77b21200" };
	static const char *const wantTwo[] = { "00000000000000aa00t10", "3f2a91c40e77b21200" };

	zassert_equal(Orphans::PickOldest(r, ARRAY_SIZE(r), RowsAdopt{ wantFirst, ARRAY_SIZE(wantFirst) }), 1);
	zassert_equal(Orphans::PickOldest(r, ARRAY_SIZE(r), RowsAdopt{ wantTwo, ARRAY_SIZE(wantTwo) }), 2);
	/* A row whose UniqueID only shares a prefix does not protect it. */
	static const char *const prefix[] = { "00000000000000aa00" };

	zassert_equal(Orphans::PickOldest(r, ARRAY_SIZE(r), RowsAdopt{ prefix, ARRAY_SIZE(prefix) }), 0);
}

ZTEST(matter_storage, test_orphan_none_when_every_unclaimed_entry_is_wanted)
{
	ModelRestored r[] = { Entry(true, true, "a"), Entry(true, false, "b"), Entry(true, false, "c") };
	static const char *const want[] = { "c", "b" };

	/* Nothing to collect: the create fails and retries rather than evicting
	 * an endpoint a row is about to adopt. */
	zassert_equal(Orphans::PickOldest(r, ARRAY_SIZE(r), RowsAdopt{ want, ARRAY_SIZE(want) }), Orphans::kNone);
}

ZTEST(matter_storage, test_duplicates_of_an_adopted_unique_id_are_all_retired)
{
	/* A pre-2026-11-24 store: "x" three times (the mismatch path stored a
	 * second endpoint under the same UniqueID), in no useful order. Entry 2
	 * is adopted; 0 and 4 are its duplicates, 3 is unused, 1 is another
	 * device. */
	ModelRestored r[] = { Entry(true, false, "x"), Entry(true, false, "y"), Entry(true, true, "x"),
			      Entry(false, false, "x"), Entry(true, false, "x") };

	zassert_equal(Orphans::NextDuplicate(r, ARRAY_SIZE(r), "x", 2), 0);
	r[0].used = false; /* retired */
	zassert_equal(Orphans::NextDuplicate(r, ARRAY_SIZE(r), "x", 2), 4);
	r[4].used = false;
	zassert_equal(Orphans::NextDuplicate(r, ARRAY_SIZE(r), "x", 2), Orphans::kNone);
	zassert_true(r[1].used, "another device's record was touched");
}

ZTEST(matter_storage, test_duplicates_with_no_adopter_and_edges)
{
	ModelRestored r[] = { Entry(true, false, "x"), Entry(true, true, "x"), Entry(true, false, "xx") };

	/* No entry kept (the mismatch path): every unclaimed "x" goes, a
	 * claimed one never does, and "xx" is a different UniqueID. */
	zassert_equal(Orphans::NextDuplicate(r, ARRAY_SIZE(r), "x", Orphans::kNone), 0);
	r[0].used = false;
	zassert_equal(Orphans::NextDuplicate(r, ARRAY_SIZE(r), "x", Orphans::kNone), Orphans::kNone);

	zassert_equal(Orphans::NextDuplicate(static_cast<const ModelRestored *>(nullptr), 3, "x", 0), Orphans::kNone);
	zassert_equal(Orphans::NextDuplicate(r, ARRAY_SIZE(r), nullptr, 0), Orphans::kNone);
}

/* ---- restored endpoints that can never be claimed (2026-11-26) ---------- */

ZTEST(matter_storage, test_unique_id_parse_round_trips_both_forms)
{
	static const uint64_t keys[] = { kKey, 0, UINT64_MAX, 0x00000001ffffffffULL, 0xabcdef0000000000ULL };
	static const uint8_t ids[] = { 0, 1, 5, 0x26, 0xff };
	static const uint8_t types[] = { 0, kTypeOccupancy, kTypeTemperature, 0xff };
	char s[kUniqueIDSize + 1];

	for (size_t k = 0; k < ARRAY_SIZE(keys); k++) {
		for (size_t i = 0; i < ARRAY_SIZE(ids); i++) {
			for (size_t t = 0; t < ARRAY_SIZE(types); t++) {
				for (int d = 0; d < 2; d++) {
					uint64_t key = ~keys[k];
					uint8_t fieldId = static_cast<uint8_t>(~ids[i]);
					bool derived = d == 0;

					zassert_true(UniqueId::Format(s, sizeof(s), keys[k], ids[i], types[t], d != 0) > 0);
					zassert_true(UniqueId::Parse(s, &key, &fieldId, &derived), "%s", s);
					zassert_equal(key, keys[k], "%s", s);
					zassert_equal(fieldId, ids[i], "%s", s);
					zassert_equal(derived, d != 0, "%s", s);
				}
			}
		}
	}
}

ZTEST(matter_storage, test_unique_id_parse_rejects_bad_strings)
{
	static const char *const bad[] = {
		"",
		"3f2a91c40e77b2120",       /* 17: one short of derived */
		"3f2a91c40e77b212050",     /* 19 */
		"3f2a91c40e77b21205t1",    /* 20: one short of measured */
		"3f2a91c40e77b21205t100",  /* 22 */
		"3F2A91C40E77B21205",      /* uppercase: Format never writes it */
		"3f2a91c40e77b2120g",      /* non-hex field id */
		"3f2a91c4 e77b21205",      /* non-hex key */
		"-f2a91c40e77b21205",
		"3f2a91c40e77b21205x10",   /* measured without its 't' */
		"3f2a91c40e77b21205T10",
		"3f2a91c40e77b21205tg0",   /* non-hex field type */
		"3f2a91c40e77b2120t510",   /* 't' misplaced */
		"3f2a91c40e77b212051t0",
		"t3f2a91c40e77b21205a",
		"3f2a91c40e77b21205t10 ",
	};
	uint64_t key = 0x1234;
	uint8_t fieldId = 0x56;
	bool derived = true;

	for (size_t i = 0; i < ARRAY_SIZE(bad); i++) {
		zassert_false(UniqueId::Parse(bad[i], &key, &fieldId, &derived), "accepted \"%s\"", bad[i]);
	}
	/* Nothing written on a refusal. */
	zassert_equal(key, 0x1234u);
	zassert_equal(fieldId, 0x56);
	zassert_true(derived);

	/* A measured id is not derived, nor a derived one measured: the form is
	 * the whole string, never a prefix. */
	zassert_true(UniqueId::Parse("3f2a91c40e77b21205t10", &key, &fieldId, &derived));
	zassert_false(derived, "measured id read as derived");
	zassert_true(UniqueId::Parse("3f2a91c40e77b21205", &key, &fieldId, &derived));
	zassert_true(derived, "derived id read as measured");

	/* Nulls. */
	zassert_false(UniqueId::Parse(nullptr, &key, &fieldId, &derived));
	zassert_false(UniqueId::Parse("3f2a91c40e77b21205", nullptr, &fieldId, &derived));
	zassert_false(UniqueId::Parse("3f2a91c40e77b21205", &key, nullptr, &derived));
	zassert_false(UniqueId::Parse("3f2a91c40e77b21205", &key, &fieldId, nullptr));

	/* A string far longer than either form, unterminated within 22 bytes. */
	char longer[40];

	memset(longer, 'a', sizeof(longer) - 1);
	longer[sizeof(longer) - 1] = '\0';
	zassert_false(UniqueId::Parse(longer, &key, &fieldId, &derived));
}

namespace
{
/* radiant_rules_output_enabled() for a build with some outputs off: bit N set
 * means field id N is derived. */
struct OutputsOn {
	uint32_t mask;

	bool operator()(uint8_t fieldId) const
	{
		return fieldId < 32 && (mask & (1u << fieldId)) != 0;
	}
};

/* The field ids radiant_rules.h assigns (RADIANT_RULE_FIELD_*). */
constexpr uint8_t kFieldWorn = 0;
constexpr uint8_t kFieldAtRest = 2;
constexpr uint8_t kFieldZone2 = 3;
constexpr uint8_t kFieldZone3 = 5;
constexpr uint32_t kAllButZone3 = 0x1fu; /* 0..4 */

ModelRestored EntryFor(bool claimed, uint64_t key, uint8_t fieldId, uint8_t fieldType, bool derived)
{
	char id[kUniqueIDSize + 1];

	(void)UniqueId::Format(id, sizeof(id), key, fieldId, fieldType, derived);
	return Entry(true, claimed, id);
}
} /* namespace */

ZTEST(matter_storage, test_restored_retire_at_boot_picks_only_disabled_derived)
{
	constexpr uint64_t kOther = 0x00000000000000aaULL;
	/* 0 Zone 2 (on), 1 Zone 3 (off), 2 a temperature on field 5 (measured:
	 * not a rule output whatever its id), 3 unused, 4 another sensor's Zone
	 * 3, 5 an unparseable id, 6 At Rest (on). */
	ModelRestored r[] = { EntryFor(false, kKey, kFieldZone2, kTypeOccupancy, true),
			      EntryFor(false, kKey, kFieldZone3, kTypeOccupancy, true),
			      EntryFor(false, kKey, kFieldZone3, kTypeTemperature, false),
			      Entry(false, false, ""),
			      EntryFor(false, kOther, kFieldZone3, kTypeOccupancy, true),
			      Entry(true, false, "not a unique id"),
			      EntryFor(false, kKey, kFieldAtRest, kTypeOccupancy, true) };
	const OutputsOn noZone3{ kAllButZone3 };

	zassert_equal(Orphans::RestoredToRetireAtBoot(r, ARRAY_SIZE(r), 0, noZone3), 1);
	/* The caller asks again from the next index, retired or not. */
	zassert_equal(Orphans::RestoredToRetireAtBoot(r, ARRAY_SIZE(r), 2, noZone3), 4);
	zassert_equal(Orphans::RestoredToRetireAtBoot(r, ARRAY_SIZE(r), 5, noZone3), Orphans::kNone);

	/* Every output on: nothing goes. */
	zassert_equal(Orphans::RestoredToRetireAtBoot(r, ARRAY_SIZE(r), 0, OutputsOn{ 0xffffffffu }), Orphans::kNone);

	/* The rules sink not built (every output off): every derived entry, still
	 * no measured, unused or unparseable one. */
	const OutputsOn none{ 0 };
	int got[ARRAY_SIZE(r)];
	size_t n = 0;

	for (int i = Orphans::RestoredToRetireAtBoot(r, ARRAY_SIZE(r), 0, none); i != Orphans::kNone;
	     i = Orphans::RestoredToRetireAtBoot(r, ARRAY_SIZE(r), static_cast<size_t>(i) + 1, none)) {
		got[n++] = i;
	}
	zassert_equal(n, 4u);
	zassert_equal(got[0], 0);
	zassert_equal(got[1], 1);
	zassert_equal(got[2], 4);
	zassert_equal(got[3], 6);

	/* At Rest off alone picks only At Rest; Worn off picks nothing here. */
	zassert_equal(Orphans::RestoredToRetireAtBoot(r, ARRAY_SIZE(r), 0, OutputsOn{ ~(1u << kFieldAtRest) }), 6);
	zassert_equal(Orphans::RestoredToRetireAtBoot(r, ARRAY_SIZE(r), 0, OutputsOn{ ~(1u << kFieldWorn) }),
		      Orphans::kNone);

	/* Edges. */
	zassert_equal(Orphans::RestoredToRetireAtBoot(static_cast<const ModelRestored *>(nullptr), 4, 0, none),
		      Orphans::kNone);
	zassert_equal(Orphans::RestoredToRetireAtBoot(r, ARRAY_SIZE(r), ARRAY_SIZE(r), none), Orphans::kNone);
}

ZTEST(matter_storage, test_restored_purge_picks_only_unclaimed_with_the_key)
{
	constexpr uint64_t kOther = 0x00000000000000aaULL;
	/* The evicted sensor kKey: 0 Worn unclaimed, 1 Zone 2 claimed (a live
	 * row's, the unbind removes it), 2 a measured temperature unclaimed.
	 * 3 another sensor, 4 unused but kKey's, 5 kKey's Zone 3 unclaimed, 6 a
	 * key that differs only in its low bit. */
	ModelRestored r[] = { EntryFor(false, kKey, kFieldWorn, kTypeOccupancy, true),
			      EntryFor(true, kKey, kFieldZone2, kTypeOccupancy, true),
			      EntryFor(false, kKey, 0, kTypeTemperature, false),
			      EntryFor(false, kOther, kFieldWorn, kTypeOccupancy, true),
			      EntryFor(false, kKey, kFieldAtRest, kTypeOccupancy, true),
			      EntryFor(false, kKey, kFieldZone3, kTypeOccupancy, true),
			      EntryFor(false, kKey ^ 1u, kFieldWorn, kTypeOccupancy, true) };

	r[4].used = false;

	int got[ARRAY_SIZE(r)];
	size_t n = 0;

	for (int i = Orphans::RestoredToPurgeForKey(r, ARRAY_SIZE(r), 0, kKey); i != Orphans::kNone;
	     i = Orphans::RestoredToPurgeForKey(r, ARRAY_SIZE(r), static_cast<size_t>(i) + 1, kKey)) {
		got[n++] = i;
		r[i].used = false; /* retired */
	}
	zassert_equal(n, 3u);
	zassert_equal(got[0], 0);
	zassert_equal(got[1], 2);
	zassert_equal(got[2], 5);
	zassert_true(r[1].used && r[1].claimed, "a claimed entry was purged");
	zassert_true(r[3].used, "another sensor's entry was purged");
	zassert_true(r[6].used, "a neighbouring key's entry was purged");

	/* The other sensor's turn takes only its own. */
	zassert_equal(Orphans::RestoredToPurgeForKey(r, ARRAY_SIZE(r), 0, kOther), 3);
	zassert_equal(Orphans::RestoredToPurgeForKey(r, ARRAY_SIZE(r), 4, kOther), Orphans::kNone);

	/* An unparseable id never matches, not even key 0. */
	ModelRestored junk[] = { Entry(true, false, ""), Entry(true, false, "zz") };

	zassert_equal(Orphans::RestoredToPurgeForKey(junk, ARRAY_SIZE(junk), 0, 0), Orphans::kNone);
	zassert_equal(Orphans::RestoredToPurgeForKey(static_cast<const ModelRestored *>(nullptr), 4, 0, kKey),
		      Orphans::kNone);
}

ZTEST(matter_storage, test_restored_reachable_follows_the_bound_keys)
{
	constexpr uint64_t kOther = 0x00000000000000aaULL;
	const uint64_t bound[] = { kOther, kKey };
	ModelRestored worn = EntryFor(false, kKey, kFieldWorn, kTypeOccupancy, true);
	ModelRestored temp = EntryFor(false, kKey, 0, kTypeTemperature, false);
	ModelRestored near = EntryFor(false, kKey ^ 1u, kFieldWorn, kTypeOccupancy, true);

	/* Either form of a bound sensor's id is reachable, wherever its key
	 * sits in the list. */
	zassert_true(Orphans::RestoredReachable(worn.uniqueID, bound, ARRAY_SIZE(bound)));
	zassert_true(Orphans::RestoredReachable(temp.uniqueID, bound, ARRAY_SIZE(bound)));
	zassert_true(Orphans::RestoredReachable(worn.uniqueID, &bound[1], 1));

	/* Not bound: another key, a key one bit off, or nothing bound at all. */
	zassert_false(Orphans::RestoredReachable(worn.uniqueID, bound, 1));
	zassert_false(Orphans::RestoredReachable(near.uniqueID, bound, ARRAY_SIZE(bound)));
	zassert_false(Orphans::RestoredReachable(worn.uniqueID, bound, 0));
	zassert_false(Orphans::RestoredReachable(worn.uniqueID, nullptr, 2));

	/* An unparseable id never matches, not even a bound key 0. */
	const uint64_t zero[] = { 0 };

	zassert_false(Orphans::RestoredReachable("", zero, 1));
	zassert_false(Orphans::RestoredReachable("zz", zero, 1));
	zassert_false(Orphans::RestoredReachable(nullptr, zero, 1));
}

ZTEST(matter_storage, test_purge_keys_dedup_cancel_and_overflow)
{
	Orphans::PurgeKeys<3> set = {};

	zassert_false(set.Pending());
	zassert_true(set.Add(1));
	zassert_true(set.Add(1), "a held key is not dropped");
	zassert_equal(set.count, 1);
	zassert_true(set.Pending());

	/* A re-bind before the flush cancels; a key not held is a no-op. */
	zassert_true(set.Add(2));
	set.Cancel(1);
	set.Cancel(99);
	zassert_equal(set.count, 1);
	zassert_equal(set.keys[0], 2u);

	/* Full: the next new key is dropped and counted, a held one still fits. */
	zassert_true(set.Add(3));
	zassert_true(set.Add(4));
	zassert_false(set.Add(5));
	zassert_true(set.Add(4));
	zassert_equal(set.count, 3);
	zassert_equal(set.dropped, 1);

	/* A drop alone keeps the flush coming, so it is logged. */
	set.count = 0;
	zassert_true(set.Pending());
	set.dropped = 0;
	zassert_false(set.Pending());

	/* The drop count saturates. */
	Orphans::PurgeKeys<1> one = {};

	zassert_true(one.Add(7));
	for (int i = 0; i < 300; i++) {
		(void)one.Add(static_cast<uint64_t>(100 + i));
	}
	zassert_equal(one.dropped, UINT8_MAX);
}

/* ---- a failed restore is not permanent (2026-12-05) -------------------- */

namespace
{
template <size_t N> bool ListIs(const StoredIndexes::List<N> &l, const uint8_t *want, size_t n)
{
	if (l.count != n) {
		return false;
	}
	for (size_t i = 0; i < n; i++) {
		if (l.idx[i] != want[i]) {
			return false;
		}
	}
	return true;
}
} /* namespace */

ZTEST(matter_storage, test_stored_indexes_sanitize_drops_range_and_repeats_in_order)
{
	StoredIndexes::List<16> l = {};

	/* A clean list loads as is, in its own (creation) order, and asks for
	 * no write. */
	static const uint8_t clean[] = { 4, 0, 9, 2 };

	zassert_false(StoredIndexes::Sanitize(clean, ARRAY_SIZE(clean), 16, l));
	zassert_true(ListIs(l, clean, ARRAY_SIZE(clean)));

	/* Out of range (16 and up can never be a dynamic endpoint index) and
	 * repeats go; the first of a repeat keeps its place. */
	static const uint8_t dirty[] = { 3, 16, 1, 3, 255, 1, 0, 15 };
	static const uint8_t kept[] = { 3, 1, 0, 15 };

	zassert_true(StoredIndexes::Sanitize(dirty, ARRAY_SIZE(dirty), 16, l));
	zassert_true(ListIs(l, kept, ARRAY_SIZE(kept)));

	/* A reload replaces, it does not append. */
	zassert_false(StoredIndexes::Sanitize(clean, 2, 16, l));
	zassert_true(ListIs(l, clean, 2));

	/* Empty and null. */
	zassert_false(StoredIndexes::Sanitize(clean, 0, 16, l));
	zassert_equal(l.count, 0);
	zassert_false(StoredIndexes::Sanitize(static_cast<const uint8_t *>(nullptr), 0, 16, l));
	zassert_true(StoredIndexes::Sanitize(static_cast<const uint8_t *>(nullptr), 3, 16, l));
	zassert_equal(l.count, 0);

	/* More distinct indexes than the list holds: the rest are dropped. */
	StoredIndexes::List<2> small = {};
	static const uint8_t three[] = { 5, 6, 7 };
	static const uint8_t firstTwo[] = { 5, 6 };

	zassert_true(StoredIndexes::Sanitize(three, ARRAY_SIZE(three), 16, small));
	zassert_true(ListIs(small, firstTwo, ARRAY_SIZE(firstTwo)));
}

ZTEST(matter_storage, test_stored_indexes_add_remove_keep_order)
{
	StoredIndexes::List<4> l = {};

	zassert_true(l.Add(2));
	zassert_true(l.Add(0));
	zassert_true(l.Add(7));
	zassert_true(l.Add(0), "a held index is not refused");
	zassert_equal(l.count, 3, "a duplicate was appended");

	/* Removal closes the gap; the others keep their order. */
	static const uint8_t afterRemove[] = { 2, 7 };

	zassert_true(l.Remove(0));
	zassert_true(ListIs(l, afterRemove, ARRAY_SIZE(afterRemove)));
	zassert_false(l.Remove(0), "removed twice");
	zassert_false(l.Contains(0));
	zassert_true(l.Contains(7));

	/* A re-added index goes to the end: it is the newest record. */
	static const uint8_t readded[] = { 2, 7, 0 };

	zassert_true(l.Add(0));
	zassert_true(ListIs(l, readded, ARRAY_SIZE(readded)));

	/* Full: a new index is refused, a held one is still fine. */
	zassert_true(l.Add(9));
	zassert_false(l.Add(10));
	zassert_true(l.Add(9));
	zassert_equal(l.count, 4);

	/* First and last. */
	static const uint8_t ends[] = { 7, 0 };

	zassert_true(l.Remove(2));
	zassert_true(l.Remove(9));
	zassert_true(ListIs(l, ends, ARRAY_SIZE(ends)));
}

/*
 * A MODEL OF THE FAULT the plan fixes, at list and slot level (the CHIP half -
 * BridgeManager's map and reservation mask - modelled by two masks). Boot
 * loads [0, 1, 2] and index 1 fails to restore. A create, an unbind and
 * another create follow. Before the fix the stored list was rewritten from
 * the live map (losing 1) and a create could take slot 1, overwriting the
 * record.
 */
ZTEST(matter_storage, test_skipped_index_keeps_its_slot_through_create_and_unbind)
{
	StoredIndexes::List<16> stored = {};
	uint32_t live = 0;
	uint32_t reserved = 0;
	static const uint8_t loaded[] = { 0, 1, 2 };

	/* BridgeManager::AddSingleDevice()'s automatic index, with the patch. */
	auto allocate = [&]() -> int {
		for (int i = 0; i < 16; i++) {
			if ((live & (1u << i)) == 0 && (reserved & (1u << i)) == 0) {
				live |= 1u << i;
				return i;
			}
		}
		return -1;
	};

	zassert_false(StoredIndexes::Sanitize(loaded, ARRAY_SIZE(loaded), 16, stored));
	live = (1u << 0) | (1u << 2);
	reserved = 1u << 1;

	/* Create: not slot 1, and listed after the others. */
	const int a = allocate();

	zassert_equal(a, 3);
	zassert_true(stored.Add(static_cast<uint8_t>(a)));

	/* Unbind slot 0: its record goes, 1 stays listed. */
	live &= ~(1u << 0);
	zassert_true(stored.Remove(0));

	/* The next create reuses 0 (free), still not 1. */
	const int b = allocate();
	static const uint8_t want[] = { 1, 2, 3, 0 };

	zassert_equal(b, 0);
	zassert_true(stored.Add(static_cast<uint8_t>(b)));
	zassert_true(ListIs(stored, want, ARRAY_SIZE(want)), "the skipped index left the stored list");

	/* The bridge counts the reserved slot: 3 live + 1 reserved of 4. */
	zassert_true(Orphans::Needed(static_cast<size_t>(__builtin_popcount(live)) + __builtin_popcount(reserved), 4));
	zassert_false(Orphans::Needed(static_cast<size_t>(__builtin_popcount(live)) + __builtin_popcount(reserved), 5));

	/* A late restore releases the reservation; the list order is unchanged
	 * (BridgeManager appends to ITS list, which is no longer persisted). */
	reserved &= ~(1u << 1);
	live |= 1u << 1;
	zassert_true(ListIs(stored, want, ARRAY_SIZE(want)));
}

ZTEST(matter_storage, test_orphan_policy_with_skipped_entries)
{
	/* Creation order: 0 an unreadable skipped record (empty UniqueID), 1 a
	 * readable skipped record, 2 a live unclaimed one, 3 claimed. */
	char readable[kUniqueIDSize + 1];

	(void)UniqueId::Format(readable, sizeof(readable), kKey, kFieldWorn, kTypeOccupancy, true);

	ModelRestored r[] = { Entry(true, false, ""), Entry(true, false, readable),
			      EntryFor(false, kKey, kFieldZone2, kTypeOccupancy, true),
			      EntryFor(true, kKey, kFieldZone3, kTypeOccupancy, true) };

	/* Oldest first, skipped or not: the unreadable record is collected first. */
	zassert_equal(Orphans::PickOldest(r, ARRAY_SIZE(r), NoRowAdopts), 0);

	/* No row can want an empty UniqueID (row ids are never empty)... */
	const char *const rows[] = { readable };

	zassert_equal(Orphans::PickOldest(r, ARRAY_SIZE(r), RowsAdopt{ rows, ARRAY_SIZE(rows) }), 0);
	/* ...but a readable skipped record a row wants is spared: it is about to
	 * be rebuilt. */
	r[0].used = false;
	zassert_equal(Orphans::PickOldest(r, ARRAY_SIZE(r), RowsAdopt{ rows, ARRAY_SIZE(rows) }), 2);
	r[0].used = true;

	/* The empty UniqueID matches nothing else. */
	zassert_equal(Orphans::NextDuplicate(r, ARRAY_SIZE(r), "", Orphans::kNone), Orphans::kNone);
	zassert_equal(Orphans::NextDuplicate(r, ARRAY_SIZE(r), "", 1), Orphans::kNone);
	zassert_equal(Orphans::RestoredToPurgeForKey(r, ARRAY_SIZE(r), 0, 0), Orphans::kNone);
	zassert_equal(Orphans::RestoredToRetireAtBoot(r, 1, 0, OutputsOn{ 0 }), Orphans::kNone);
	const uint64_t zero[] = { 0 };

	zassert_false(Orphans::RestoredReachable(r[0].uniqueID, zero, 1));

	/* A readable skipped record is matched like any unclaimed entry: a
	 * duplicate of its UniqueID, its sensor's purge, a disabled output. */
	zassert_equal(Orphans::NextDuplicate(r, ARRAY_SIZE(r), readable, Orphans::kNone), 1);
	zassert_equal(Orphans::RestoredToPurgeForKey(r, ARRAY_SIZE(r), 0, kKey), 1);
	zassert_equal(Orphans::RestoredToRetireAtBoot(r, ARRAY_SIZE(r), 0, OutputsOn{ ~(1u << kFieldWorn) }), 1);
}

ZTEST(matter_storage, test_orphans_needed_counts_reserved_slots)
{
	/* CollectOrphanIfFull() passes live + reserved. */
	zassert_false(Orphans::Needed(14 + 1, 16));
	zassert_true(Orphans::Needed(15 + 1, 16));
	zassert_true(Orphans::Needed(0 + 16, 16), "a bridge of reserved slots is full");
	zassert_false(Orphans::Needed(15 + 0, 16));
}

ZTEST(matter_storage, test_rebuild_policy_bounds)
{
	/* Five tries, then give up; the count saturates. */
	uint8_t tries = 0;

	zassert_equal(RebuildPolicy::kMaxRebuildTries, 5);
	zassert_equal(RebuildPolicy::TriesLeft(tries), 5);
	for (uint8_t i = 1; i < RebuildPolicy::kMaxRebuildTries; i++) {
		zassert_false(RebuildPolicy::Failed(tries), "gave up after %u", i);
		zassert_equal(tries, i);
		zassert_equal(RebuildPolicy::TriesLeft(tries), RebuildPolicy::kMaxRebuildTries - i);
	}
	zassert_true(RebuildPolicy::Failed(tries), "did not give up after 5");
	zassert_equal(RebuildPolicy::TriesLeft(tries), 0);
	zassert_true(RebuildPolicy::Failed(tries), "past the limit it stays given up");

	tries = UINT8_MAX;
	zassert_true(RebuildPolicy::Failed(tries));
	zassert_equal(tries, UINT8_MAX, "the count wrapped");

	/* Re-read once a minute on the 1 Hz tick, never at tick 0. */
	zassert_equal(RebuildPolicy::kRereadPeriodTicks, 60u);
	zassert_false(RebuildPolicy::RereadDue(0));
	zassert_false(RebuildPolicy::RereadDue(1));
	zassert_false(RebuildPolicy::RereadDue(59));
	zassert_true(RebuildPolicy::RereadDue(60));
	zassert_false(RebuildPolicy::RereadDue(61));
	zassert_true(RebuildPolicy::RereadDue(120));
	zassert_true(RebuildPolicy::RereadDue(4294967280u)); /* 60 * 71582788, near the wrap */

	unsigned due = 0;

	for (uint32_t t = 1; t <= 600; t++) {
		due += RebuildPolicy::RereadDue(t) ? 1u : 0u;
	}
	zassert_equal(due, 10u, "not once a minute");

	/* Only a used, not-live entry with no UniqueID is re-read. */
	zassert_true(RebuildPolicy::WantsReread(true, false, ""));
	zassert_true(RebuildPolicy::WantsReread(true, false, nullptr));
	zassert_false(RebuildPolicy::WantsReread(true, false, "3f2a91c40e77b21205"), "a readable record re-read");
	zassert_false(RebuildPolicy::WantsReread(true, true, ""), "a live endpoint re-read");
	zassert_false(RebuildPolicy::WantsReread(false, false, ""), "an unused entry re-read");
}

ZTEST(matter_storage, test_rebuild_backoff_spaces_five_tries_over_30_s)
{
	/* 2, 4, 8, 16 s after failures 1-4; the first try is immediate. */
	zassert_equal(RebuildPolicy::BackoffMs(0), 0u);
	zassert_equal(RebuildPolicy::BackoffMs(1), 2000u);
	zassert_equal(RebuildPolicy::BackoffMs(2), 4000u);
	zassert_equal(RebuildPolicy::BackoffMs(3), 8000u);
	zassert_equal(RebuildPolicy::BackoffMs(4), 16000u);
	/* Past the limit it stops growing (the record is retired anyway). */
	zassert_equal(RebuildPolicy::BackoffMs(5), 32000u);
	zassert_equal(RebuildPolicy::BackoffMs(UINT8_MAX), 32000u);

	/* Model the flush: one pass a second, each pass tries if due; every try
	 * fails. Record when each try happened. */
	uint8_t tries = 0;
	uint32_t lastFail = 0;
	uint32_t at[RebuildPolicy::kMaxRebuildTries];
	size_t n = 0;
	const uint32_t t0 = 0xFFFFF000u; /* straddle the k_uptime_get_32() wrap */
	bool gaveUp = false;

	for (uint32_t s = 0; s < 120 && !gaveUp; s++) {
		const uint32_t now = t0 + s * 1000u;

		if (!RebuildPolicy::TryDue(tries, lastFail, now)) {
			continue;
		}
		at[n++] = s;
		lastFail = now;
		gaveUp = RebuildPolicy::Failed(tries);
	}
	zassert_true(gaveUp);
	zassert_equal(n, 5u, "not five tries");
	zassert_equal(at[0], 0u);
	zassert_equal(at[1], 2u);
	zassert_equal(at[2], 6u);
	zassert_equal(at[3], 14u);
	zassert_equal(at[4], 30u, "the last try is not ~30 s after the first");

	/* Due exactly at the boundary, not a millisecond before. */
	zassert_false(RebuildPolicy::TryDue(1, 1000, 2999));
	zassert_true(RebuildPolicy::TryDue(1, 1000, 3000));
	zassert_true(RebuildPolicy::TryDue(0, 123456, 0), "a first try waited");
}

ZTEST(matter_storage, test_reread_outcome_order)
{
	using RebuildPolicy::DecideReread;
	using RebuildPolicy::Reread;

	/* No UniqueID wins over everything: retire once, never re-read again. */
	zassert_equal(DecideReread(false, false, false, false), Reread::NoUniqueID);
	zassert_equal(DecideReread(false, true, true, true), Reread::NoUniqueID);
	/* A live endpoint with the same UniqueID: the known window. */
	zassert_equal(DecideReread(true, true, false, false), Reread::Duplicate);
	zassert_equal(DecideReread(true, true, true, true), Reread::Duplicate);
	zassert_equal(DecideReread(true, false, true, false), Reread::Disabled);
	zassert_equal(DecideReread(true, false, true, true), Reread::Disabled);
	/* Its key is in the evicted-key ring: the purge it missed. */
	zassert_equal(DecideReread(true, false, false, true), Reread::Evicted);
	/* Not evicted - whether or not its sensor is bound right now (the host
	 * takeover releases every binding): wait for the rebuild. */
	zassert_equal(DecideReread(true, false, false, false), Reread::Keep);
}

ZTEST(matter_storage, test_stored_list_classify_read_error_vs_absent)
{
	using StoredIndexes::Classify;
	using StoredIndexes::ListLoad;

	/* Fresh or emptied store: no brd_ids key (a zero-length store is a
	 * delete). Never held, whatever the count says. */
	zassert_equal(Classify(false, false, 0), ListLoad::Absent);
	/* brd_ids read: the list, whatever the count says - including a count
	 * of 0 left by a count write that failed after the ids landed. */
	zassert_equal(Classify(true, true, 3), ListLoad::Loaded);
	zassert_equal(Classify(true, true, 1), ListLoad::Loaded);
	/* A list longer than this build's slots still loads (Sanitize() cuts
	 * it); the whole read buffer is the most any image can write. */
	zassert_equal(Classify(true, true, 40), ListLoad::Loaded);
	zassert_equal(Classify(true, true, StoredIndexes::kReadBytes), ListLoad::Loaded);
	zassert_equal(StoredIndexes::kReadBytes, static_cast<size_t>(UINT8_MAX), "brd_ids is written with a uint8_t count");
	/* A size past the buffer cannot be a list: not Loaded. */
	zassert_equal(Classify(true, true, StoredIndexes::kReadBytes + 1u), ListLoad::Unreadable);
	/* brd_ids there but unreadable: rebuilt by the probe (below). */
	zassert_equal(Classify(false, true, 0), ListLoad::Unreadable);
}

namespace
{
/* A model store for the probe: which br/brd/<i> keys exist. */
bool sProbeHas[16];

bool ProbeHas(uint8_t i)
{
	return i < ARRAY_SIZE(sProbeHas) && sProbeHas[i];
}
} /* namespace */

ZTEST(matter_storage, test_stored_list_probe_rebuilds_in_slot_order)
{
	StoredIndexes::List<16> l = {};

	/* Records at 0, 2, 5 and 15; the probe asks only below `max`. */
	memset(sProbeHas, 0, sizeof(sProbeHas));
	sProbeHas[5] = true;
	sProbeHas[0] = true;
	sProbeHas[15] = true;
	sProbeHas[2] = true;

	static const uint8_t all[] = { 0, 2, 5, 15 };

	zassert_equal(StoredIndexes::Probe(16, ProbeHas, l), 4u);
	zassert_true(ListIs(l, all, ARRAY_SIZE(all)), "slot order, every record found");

	static const uint8_t below[] = { 0, 2, 5 };

	zassert_equal(StoredIndexes::Probe(15, ProbeHas, l), 3u);
	zassert_true(ListIs(l, below, ARRAY_SIZE(below)), "a slot past max was probed");

	/* The review's edge: brd_cnt 0 and brd_ids unreadable is an emptied
	 * bridge, whose records were removed before its list - the probe finds
	 * nothing, so nothing restores and an empty list is written back. */
	memset(sProbeHas, 0, sizeof(sProbeHas));
	l.count = 7; /* stale */
	zassert_equal(StoredIndexes::Probe(16, ProbeHas, l), 0u);
	zassert_equal(l.count, 0u);

	/* A smaller list stops at N, keeping the lowest slots. */
	StoredIndexes::List<2> two = {};

	memset(sProbeHas, 1, sizeof(sProbeHas));
	zassert_equal(StoredIndexes::Probe(16, ProbeHas, two), 2u);
	zassert_equal(two.idx[0], 0u);
	zassert_equal(two.idx[1], 1u);
}

/* ---- a failed list write during removal (review 2026-12-08) ------------- */

namespace
{
/*
 * A model of the bridge store: br/brd_ids as last written, which br/brd/<i>
 * records exist, and a fault that fails list writes. Persist() and Delete()
 * are what ant_bridge.cpp's PersistIndexes() and RemoveBridgedDevice() do to
 * it; Boot() is RestoreFromList()'s split of the loaded list into slots that
 * restore (a readable record: an unclaimed endpoint) and slots it reserves
 * because the record does not read.
 */
struct ModelStore {
	uint8_t ids[16];
	uint8_t idsCount;
	bool record[16];
	bool failListWrites;
	unsigned int listWrites;

	bool Persist(const StoredIndexes::List<16> &l)
	{
		listWrites++;
		if (failListWrites) {
			return false;
		}
		memcpy(ids, l.idx, l.count);
		idsCount = l.count;
		return true;
	}

	void Delete(uint8_t i)
	{
		record[i] = false;
	}

	bool Forget(StoredIndexes::List<16> &l, uint8_t i)
	{
		return StoredIndexes::Forget(
			l, i, [this](const StoredIndexes::List<16> &w) { return Persist(w); },
			[this](uint8_t k) { Delete(k); });
	}

	/* The next boot: the loaded list, and how many of its slots are
	 * reserved as unreadable (a listed index with no record). */
	unsigned int Boot(StoredIndexes::List<16> &loaded) const
	{
		unsigned int reserved = 0;

		(void)StoredIndexes::Sanitize(ids, idsCount, 16, loaded);
		for (uint8_t k = 0; k < loaded.count; k++) {
			reserved += record[loaded.idx[k]] ? 0u : 1u;
		}
		return reserved;
	}
};

/* Records at 0, 1 and 2, listed in that (creation) order, loaded into `ram`. */
void ThreeStored(ModelStore &s, StoredIndexes::List<16> &ram)
{
	static const uint8_t three[] = { 0, 1, 2 };

	memset(&s, 0, sizeof(s));
	memcpy(s.ids, three, sizeof(three));
	s.idsCount = sizeof(three);
	s.record[0] = s.record[1] = s.record[2] = true;
	zassert_false(StoredIndexes::Sanitize(s.ids, s.idsCount, 16, ram));
}
} /* namespace */

/*
 * The TODO's regression: the list write fails on one removal, then a reboot.
 * The record must still be there, so the boot reserves nothing and the
 * endpoint comes back as an ordinary unclaimed one, in its creation-order
 * place. Before the fix the record was deleted anyway and the boot reserved
 * index 1 as unreadable for good.
 */
ZTEST(matter_storage, test_forget_failed_list_write_keeps_record_no_ghost)
{
	ModelStore s;
	StoredIndexes::List<16> ram = {};
	StoredIndexes::List<16> loaded = {};
	static const uint8_t ramAfter[] = { 0, 2 };
	static const uint8_t asBefore[] = { 0, 1, 2 };

	ThreeStored(s, ram);

	s.failListWrites = true;
	zassert_false(s.Forget(ram, 1), "reported deleted after a failed list write");
	zassert_equal(s.listWrites, 1u);
	zassert_true(s.record[1], "record deleted while flash still lists it");
	zassert_true(ListIs(ram, ramAfter, ARRAY_SIZE(ramAfter)), "RAM keeps the removal");

	/* Reboot with the fault gone: the old list, every record readable. */
	s.failListWrites = false;
	zassert_equal(s.Boot(loaded), 0u, "a slot is reserved as unreadable (ghost)");
	zassert_true(ListIs(loaded, asBefore, ARRAY_SIZE(asBefore)), "the record restores in its own place");

	/* That boot's retirement of the unclaimed endpoint now works. */
	zassert_true(s.Forget(loaded, 1));
	zassert_false(s.record[1]);
	zassert_equal(s.Boot(loaded), 0u);
	zassert_true(ListIs(loaded, ramAfter, ARRAY_SIZE(ramAfter)));
}

/*
 * The same boot goes on: a later removal's list write succeeds and drops the
 * index the failed one could not, leaving an unlisted record (benign: nothing
 * restores it, the next record at that slot overwrites it, and only the probe
 * of an unreadable list would bring it back, as an unclaimed endpoint). And
 * the write gates the delete even for an index RAM no longer lists: a device
 * created at the freed slot whose record store failed (so it is not listed)
 * and is then unbound must not delete a record flash still lists.
 */
ZTEST(matter_storage, test_forget_later_write_unlists_kept_record)
{
	ModelStore s;
	StoredIndexes::List<16> ram = {};
	StoredIndexes::List<16> loaded = {};
	static const uint8_t onlyZero[] = { 0 };
	static const uint8_t probed[] = { 0, 1 };

	ThreeStored(s, ram);

	s.failListWrites = true;
	zassert_false(s.Forget(ram, 1));
	zassert_true(s.record[1]);

	/* Created at slot 1, record store failed (not listed), unbound while list
	 * writes still fail: flash lists 1 beside the kept record, so it stays. */
	zassert_false(ram.Contains(1));
	zassert_false(s.Forget(ram, 1));
	zassert_equal(s.listWrites, 2u, "the list is written even for an index RAM does not list");
	zassert_true(s.record[1], "record deleted while flash still lists it");

	/* Writes work again: removing 2 writes [0], which drops 1 as well. */
	s.failListWrites = false;
	zassert_true(s.Forget(ram, 2));
	zassert_false(s.record[2]);
	zassert_true(ListIs(ram, onlyZero, ARRAY_SIZE(onlyZero)));

	zassert_equal(s.Boot(loaded), 0u, "a slot is reserved as unreadable (ghost)");
	zassert_true(ListIs(loaded, onlyZero, ARRAY_SIZE(onlyZero)), "index 1 is not listed after the later write");
	zassert_true(s.record[1], "the unlisted record stays until overwritten");

	/* Only an unreadable list's probe finds it, and it reads. */
	memset(sProbeHas, 0, sizeof(sProbeHas));
	for (uint8_t i = 0; i < 16; i++) {
		sProbeHas[i] = s.record[i];
	}
	zassert_equal(StoredIndexes::Probe(16, ProbeHas, loaded), 2u);
	zassert_true(ListIs(loaded, probed, ARRAY_SIZE(probed)));
}

/* ---- what Init() does with the store it finds (StoreStartup) ----------- */

ZTEST(matter_storage, test_store_startup_read_version)
{
	using namespace StoreStartup;
	const uint8_t two[kVersionReadBytes] = { 2, 0 };
	uint8_t value = 0xAA;

	/* No key. */
	zassert_equal(ReadVersion(false, two, 0, false, value), Version::Absent);
	zassert_equal(value, 0xAA, "value written for Absent");
	/* The key exists and did not load: a read error, the empty-value marker,
	 * or a value of 3 or more bytes, which does not fit the buffer. */
	zassert_equal(ReadVersion(false, two, 0, true, value), Version::Unreadable);
	zassert_equal(value, 0xAA, "value written for Unreadable");
	/* One byte: the version, whatever it is. */
	zassert_equal(ReadVersion(true, two, 1, true, value), Version::Value);
	zassert_equal(value, 2);
	/* Loaded with another length: the buffer is one byte over, so two bytes
	 * read as Malformed, not as a truncated version 2. */
	value = 0xAA;
	zassert_equal(ReadVersion(true, two, 2, true, value), Version::Malformed);
	zassert_equal(ReadVersion(true, two, 0, true, value), Version::Malformed);
	zassert_equal(ReadVersion(true, nullptr, 1, true, value), Version::Malformed);
	zassert_equal(value, 0xAA, "value written for Malformed");
}

/* br/ver is written only for a truly empty store: of every input
 * combination, exactly one gives InitEmpty. */
ZTEST(matter_storage, test_store_startup_only_an_empty_store_initialises)
{
	using namespace StoreStartup;
	static const Version versions[] = { Version::Absent, Version::Unreadable, Version::Malformed };
	unsigned int inits = 0;

	zassert_equal(Classify(Version::Absent, 0, false), Action::InitEmpty);

	for (int other = 0; other < 2; other++) {
		for (size_t v = 0; v < ARRAY_SIZE(versions); v++) {
			inits += Classify(versions[v], 0, other != 0) == Action::InitEmpty;
		}
		for (unsigned int value = 0; value <= UINT8_MAX; value++) {
			inits += Classify(Version::Value, static_cast<uint8_t>(value), other != 0) == Action::InitEmpty;
		}
	}
	zassert_equal(inits, 1u);
}

/* Version 2 starts whatever else the store holds: the restore, not Init(),
 * reads the list, and rebuilds an unreadable one from the records there
 * (StoredIndexes::Probe()). */
ZTEST(matter_storage, test_store_startup_version_2_restores)
{
	using namespace StoreStartup;

	zassert_equal(Classify(Version::Value, 2, false), Action::RestoreV2);
	zassert_equal(Classify(Version::Value, 2, true), Action::RestoreV2);
	zassert_equal(StorageLayout::kCurrentVersion, 2);
}

/* Any other value is refused and left as it is, whether or not other keys
 * exist - version 1 beside no list and no records included. */
ZTEST(matter_storage, test_store_startup_other_versions_refused)
{
	using namespace StoreStartup;
	static const uint8_t values[] = { 0, 1, 3, 0x7F, UINT8_MAX };

	for (size_t i = 0; i < ARRAY_SIZE(values); i++) {
		zassert_equal(Classify(Version::Value, values[i], false), Action::RefuseUnsupported, "version %u",
			      values[i]);
		zassert_equal(Classify(Version::Value, values[i], true), Action::RefuseUnsupported, "version %u",
			      values[i]);
	}
}

/* A br/ver that exists but cannot be read says nothing about the records:
 * refused whatever else the store holds - an unreadable list beside records
 * included. */
ZTEST(matter_storage, test_store_startup_unreadable_version_refused)
{
	using namespace StoreStartup;

	zassert_equal(Classify(Version::Unreadable, 0, true), Action::RefuseUnreadable);
	zassert_equal(Classify(Version::Unreadable, 0, false), Action::RefuseUnreadable);
	zassert_equal(Classify(Version::Malformed, 2, true), Action::RefuseUnreadable);
	zassert_equal(Classify(Version::Malformed, 2, false), Action::RefuseUnreadable);
}

/* No br/ver beside any other br/ key - a list (readable or not), a record at
 * any slot, the count, the endpoint mark or its marker: br/ver was lost or the
 * layout is one no published image wrote. Refused. */
ZTEST(matter_storage, test_store_startup_populated_store_without_version_refused)
{
	using namespace StoreStartup;

	zassert_equal(Classify(Version::Absent, 0, true), Action::RefuseUnreadable);

	/* Only Absent needs the subtree scan. */
	zassert_true(NeedsStoreProbe(Version::Absent));
	zassert_false(NeedsStoreProbe(Version::Value));
	zassert_false(NeedsStoreProbe(Version::Unreadable));
	zassert_false(NeedsStoreProbe(Version::Malformed));
}

/* ---- no fabric, no bridge store (NoFabricClear) ------------------------- */

/* An empty fabric table, a clear that worked and a br/ that probes empty:
 * Cleared. Without br_reset or br_refuse nothing is retired or written. */
ZTEST(matter_storage, test_no_fabric_clean_clear_is_cleared)
{
	using namespace NoFabricClear;
	const Decision d = Classify(0, false, LegacyMarker::Absent, true, false);

	zassert_true(NeedsClear(0, false));
	zassert_equal(d.outcome, Outcome::Cleared);
	zassert_false(d.retireMarker);
	zassert_false(d.writeRefusal);
	zassert_false(d.deleteRefusal);
}

/* The clear failed: refused whatever the probe said afterwards, and the
 * refusal is recorded (br_refuse) unless it already is. */
ZTEST(matter_storage, test_no_fabric_failed_clear_refuses_and_records)
{
	using namespace NoFabricClear;

	for (int residue = 0; residue < 2; residue++) {
		const Decision d = Classify(0, false, LegacyMarker::Absent, false, residue != 0);

		zassert_equal(d.outcome, Outcome::Refuse);
		zassert_true(d.writeRefusal);
		zassert_false(d.deleteRefusal);
	}
	zassert_equal(Classify(0, false, LegacyMarker::Present, false, false).outcome, Outcome::Refuse);

	const Decision again = Classify(0, true, LegacyMarker::Absent, false, false);

	zassert_equal(again.outcome, Outcome::Refuse);
	zassert_false(again.writeRefusal, "br_refuse rewritten");
	zassert_false(again.deleteRefusal);
}

/* The clear reported success but a key is still under br/
 * (settings_load_subtree_direct() returns 0 whatever happened): refused and
 * recorded, as a failed clear. */
ZTEST(matter_storage, test_no_fabric_residue_after_clear_refuses)
{
	using namespace NoFabricClear;
	const Decision d = Classify(0, false, LegacyMarker::Absent, true, true);

	zassert_equal(d.outcome, Outcome::Refuse);
	zassert_true(d.writeRefusal);
	zassert_equal(Classify(0, true, LegacyMarker::Absent, true, true).outcome, Outcome::Refuse);
	zassert_false(Classify(0, true, LegacyMarker::Absent, true, true).deleteRefusal);
}

/* Fabrics remain and nothing was refused: br/ is kept whatever the clear
 * inputs say (nothing ran), and a br_reset older firmware left is not
 * touched. */
ZTEST(matter_storage, test_fabrics_present_keep_the_store)
{
	using namespace NoFabricClear;
	static const LegacyMarker markers[] = { LegacyMarker::Absent, LegacyMarker::Present, LegacyMarker::Unknown };
	static const size_t counts[] = { 1, 2, 5, 254, 255 };

	for (size_t c = 0; c < ARRAY_SIZE(counts); c++) {
		zassert_false(NeedsClear(counts[c], false));
		for (size_t m = 0; m < ARRAY_SIZE(markers); m++) {
			for (int bits = 0; bits < 4; bits++) {
				const Decision d = Classify(counts[c], false, markers[m], (bits & 1) != 0, (bits & 2) != 0);

				zassert_equal(d.outcome, Outcome::Keep, "count %u", static_cast<unsigned int>(counts[c]));
				zassert_false(d.retireMarker || d.writeRefusal || d.deleteRefusal, "count %u",
					      static_cast<unsigned int>(counts[c]));
			}
		}
	}
}

/* A FAILED CLEAR IS STICKY. The review's sequence: the clear fails with no
 * fabric (refused, br_refuse written), the bridge is commissioned, and the
 * next boot - fabrics present - must still clear before restoring: with the
 * fault still there it stays refused, and once a clear is verified br_refuse
 * goes and the bridge starts from an empty store. */
ZTEST(matter_storage, test_failed_clear_stays_refused_after_commissioning)
{
	using namespace NoFabricClear;

	/* Boot 1, no fabric, the clear fails. */
	const Decision boot1 = Classify(0, false, LegacyMarker::Absent, false, false);

	zassert_equal(boot1.outcome, Outcome::Refuse);
	zassert_true(boot1.writeRefusal);

	/* Commissioned; boot 2 has a fabric and br_refuse. */
	zassert_true(NeedsClear(1, true));

	const Decision stillFailing = Classify(1, true, LegacyMarker::Absent, false, false);

	zassert_equal(stillFailing.outcome, Outcome::Refuse, "old records restored to the new fabric");
	zassert_false(stillFailing.writeRefusal);
	zassert_false(stillFailing.deleteRefusal);
	zassert_equal(Classify(1, true, LegacyMarker::Absent, true, true).outcome, Outcome::Refuse);

	/* Boot 3: the clear works. */
	const Decision healed = Classify(1, true, LegacyMarker::Absent, true, false);

	zassert_equal(healed.outcome, Outcome::Cleared);
	zassert_true(healed.deleteRefusal);
	zassert_false(healed.writeRefusal);

	/* Boot 4: fabric, no br_refuse: back to Keep. */
	zassert_equal(Classify(1, false, LegacyMarker::Absent, true, false).outcome, Outcome::Keep);
}

/* The removal-time clear failing records the refusal; succeeding over an
 * earlier refusal lifts it. */
ZTEST(matter_storage, test_removal_clear_records_and_lifts_the_refusal)
{
	using namespace NoFabricClear;

	zassert_true(Classify(0, false, LegacyMarker::Absent, false, false).writeRefusal);

	const Decision lifted = Classify(0, true, LegacyMarker::Absent, true, false);

	zassert_equal(lifted.outcome, Outcome::Cleared);
	zassert_true(lifted.deleteRefusal);
}

/* br_reset from older firmware: only a boot with no fabric retires it, and
 * it never decides the outcome - a stale one with fabrics present keeps br/.
 * A negative length (Unknown) is not expected on ZMS, where a read error
 * reads as 0, but a backend that reports one still gets the key retired. */
ZTEST(matter_storage, test_legacy_reset_marker_is_retired_not_obeyed)
{
	using namespace NoFabricClear;

	zassert_equal(ReadLegacyMarker(-5), LegacyMarker::Unknown);
	zassert_equal(ReadLegacyMarker(-1), LegacyMarker::Unknown);
	zassert_equal(ReadLegacyMarker(0), LegacyMarker::Absent);
	zassert_equal(ReadLegacyMarker(1), LegacyMarker::Present);
	zassert_equal(ReadLegacyMarker(64), LegacyMarker::Present);

	const Decision present = Classify(0, false, LegacyMarker::Present, true, false);
	const Decision unknown = Classify(0, false, LegacyMarker::Unknown, true, false);

	zassert_equal(present.outcome, Outcome::Cleared);
	zassert_true(present.retireMarker);
	zassert_equal(unknown.outcome, Outcome::Cleared);
	zassert_true(unknown.retireMarker);
	zassert_true(Classify(0, false, LegacyMarker::Present, false, false).retireMarker);

	const Decision stale = Classify(1, false, LegacyMarker::Present, true, false);

	zassert_equal(stale.outcome, Outcome::Keep);
	zassert_false(stale.retireMarker);

	/* With fabrics and br_refuse the clear runs, but br_reset stays. */
	zassert_false(Classify(1, true, LegacyMarker::Present, true, false).retireMarker);
}

ZTEST(matter_storage, test_evicted_keys_ring)
{
	constexpr uint64_t kOther = 0x00000000000000aaULL;
	Orphans::EvictedKeys<3> ring = {};
	ModelRestored worn = EntryFor(false, kKey, kFieldWorn, kTypeOccupancy, true);
	ModelRestored temp = EntryFor(false, kKey, 0, kTypeTemperature, false);
	ModelRestored near = EntryFor(false, kKey ^ 1u, kFieldWorn, kTypeOccupancy, true);

	zassert_false(ring.HoldsUniqueID(worn.uniqueID));
	zassert_true(ring.Add(kKey));
	zassert_true(ring.Add(kKey), "a held key is not a loss");
	zassert_equal(ring.count, 1);
	/* Either form of the evicted sensor's id matches; a key one bit off,
	 * an unparseable id or a null one does not. */
	zassert_true(ring.HoldsUniqueID(worn.uniqueID));
	zassert_true(ring.HoldsUniqueID(temp.uniqueID));
	zassert_false(ring.HoldsUniqueID(near.uniqueID));
	zassert_false(ring.HoldsUniqueID(""));
	zassert_false(ring.HoldsUniqueID(nullptr));

	/* Full: the oldest key goes, the new one is held, and Add() says so. */
	zassert_true(ring.Add(kOther));
	zassert_true(ring.Add(3));
	zassert_false(ring.Add(4));
	zassert_equal(ring.count, 3);
	zassert_false(ring.Contains(kKey), "the oldest key was kept");
	zassert_true(ring.Contains(kOther) && ring.Contains(3) && ring.Contains(4));

	/* A re-bind cancels its key and keeps the order; unknown keys are a
	 * no-op. The next overflow still drops the oldest. */
	ring.Cancel(3);
	ring.Cancel(99);
	zassert_equal(ring.count, 2);
	zassert_equal(ring.keys[0], kOther);
	zassert_equal(ring.keys[1], 4u);
	zassert_true(ring.Add(5));
	zassert_false(ring.Add(6));
	zassert_false(ring.Contains(kOther));

	ring.Clear();
	zassert_equal(ring.count, 0);
	zassert_false(ring.Contains(4));
}

/*
 * Finding 2 (review 2026-12-05): a readable record skipped at boot owns its
 * endpoint id. On a store with NO mark key the counter starts at the first
 * dynamic id and is raised only by what is noted, so the skipped id must be
 * noted (BridgeManager::NoteEndpointId() is NoteMax()) for the boot write-back
 * to cover it.
 */
ZTEST(matter_storage, test_skipped_record_id_is_covered_by_the_mark)
{
	constexpr uint16_t kFirst = 3;
	EndpointHighWater::Mark mark;
	uint16_t storedNext = 0;

	/* No key: Absent. Restored ids 3 and 4; the record with id 7 is skipped. */
	uint16_t current = EndpointHighWater::Adopt(mark, kFirst, EndpointHighWater::MarkLoad::Absent, storedNext, kFirst);
	uint16_t without = current;

	static const uint16_t restored[] = { 3, 4 };

	for (size_t i = 0; i < ARRAY_SIZE(restored); i++) {
		current = EndpointHighWater::Raise(current, restored[i], kFirst);
		without = EndpointHighWater::Raise(without, restored[i], kFirst);
	}
	current = EndpointHighWater::NoteMax(current, 7, kFirst); /* NoteEndpointId(7) */

	zassert_equal(without, 5u, "the old counter: a new device would get 5, then 6, then 7");
	zassert_equal(current, 8u);
	zassert_true(EndpointHighWater::NeedsWriteBack(mark, kFirst, current));
	mark.persisted = current;
	/* The next new id is 8, past the skipped record's 7. */
	zassert_true(EndpointHighWater::MayAllocate(mark));
	zassert_equal(current, 8u);

	/* A skipped id below the stored mark changes nothing and writes nothing. */
	EndpointHighWater::Mark valid;
	uint16_t c2 = EndpointHighWater::Adopt(valid, kFirst, EndpointHighWater::MarkLoad::Valid, 20, kFirst);

	zassert_equal(c2, 20u);
	zassert_equal(EndpointHighWater::NoteMax(c2, 7, kFirst), 20u);
	zassert_false(EndpointHighWater::NeedsWriteBack(valid, kFirst, EndpointHighWater::NoteMax(c2, 7, kFirst)));
}

/*
 * Rounds 3 and 4 (review 2026-12-05): NoteEndpointId() used Raise(), which
 * wraps to `first` past 0xFFFE. A skipped record holding 0xFFFE then dropped
 * the counter to 3 and, through NeedsRaiseWrite() (3 > a legacy mark of 0),
 * stored a mark of 3 - uncovering every id already handed out. NoteMax() is a
 * maximum that ignores 0xFFFE and kInvalid (a clamp to kInvalid would block
 * every new endpoint for the boot over one corrupt record).
 */
ZTEST(matter_storage, test_note_endpoint_id_never_wraps)
{
	constexpr uint16_t kFirst = 3;
	constexpr uint16_t kTop = EndpointHighWater::kInvalid - 1u; /* 0xFFFE */

	/* The old behaviour, for the record: Raise() wraps both to first. */
	zassert_equal(EndpointHighWater::Raise(20, kTop, kFirst), kFirst);
	zassert_equal(EndpointHighWater::Raise(20, EndpointHighWater::kInvalid, kFirst), kFirst);

	/* 0xFFFE is ignored: no wrap, and no clamp to kInvalid. */
	zassert_equal(EndpointHighWater::NoteMax(20, kTop, kFirst), 20u);
	/* kInvalid itself is not an id, and below the first dynamic id
	 * (endpoint 0, the aggregator): ignored. */
	zassert_equal(EndpointHighWater::NoteMax(20, EndpointHighWater::kInvalid, kFirst), 20u);
	zassert_equal(EndpointHighWater::NoteMax(20, 0, kFirst), 20u);
	zassert_equal(EndpointHighWater::NoteMax(20, kFirst - 1u, kFirst), 20u);
	/* Never lower: an id under the counter changes nothing. */
	zassert_equal(EndpointHighWater::NoteMax(20, 5, kFirst), 20u);
	zassert_equal(EndpointHighWater::NoteMax(20, 19, kFirst), 20u);
	/* A real id past the counter raises it to id + 1, up to the last id
	 * allowed (0xFFFD, next 0xFFFE). */
	zassert_equal(EndpointHighWater::NoteMax(20, 20, kFirst), 21u);
	zassert_equal(EndpointHighWater::NoteMax(kFirst, kFirst, kFirst), kFirst + 1u);
	zassert_equal(EndpointHighWater::NoteMax(20, kTop - 1u, kFirst), kTop);

	/* kInvalid is never stored: a stored kInvalid would read as corrupt. */
	EndpointHighWater::Mark legacy;

	zassert_false(EndpointHighWater::NeedsRaiseWrite(legacy, 20, EndpointHighWater::NoteMax(20, kTop, kFirst)));
	zassert_false(EndpointHighWater::NeedsRaiseWrite(legacy, 20,
							 EndpointHighWater::NoteMax(20, EndpointHighWater::kInvalid, kFirst)));
	zassert_false(EndpointHighWater::NeedsWriteBack(legacy, kFirst, EndpointHighWater::kInvalid));
	zassert_true(EndpointHighWater::NeedsWriteBack(legacy, kFirst, kTop), "0xFFFE as a next id is still stored");
}

ZTEST(matter_storage, test_runtime_raise_writes_only_forward)
{
	EndpointHighWater::Mark mark;

	mark.known = true;
	mark.persisted = 10;

	/* A record that reads after boot with id 12: the counter moves to 13,
	 * past the mark, and is written. */
	zassert_true(EndpointHighWater::NeedsRaiseWrite(mark, 10, 13));
	/* No raise: nothing to write. */
	zassert_false(EndpointHighWater::NeedsRaiseWrite(mark, 10, 10));
	/* After a failed creation the counter can sit BELOW the mark (9 < 10);
	 * a raise that stays at or under the mark must not write it lower. */
	zassert_false(EndpointHighWater::NeedsRaiseWrite(mark, 8, 9));
	zassert_false(EndpointHighWater::NeedsRaiseWrite(mark, 8, 10));
	/* Never while the mark is unreadable. */
	mark.known = false;
	zassert_false(EndpointHighWater::NeedsRaiseWrite(mark, 10, 13));
	/* A legacy store whose mark is not written yet (persisted 0). */
	EndpointHighWater::Mark legacy;

	zassert_true(EndpointHighWater::NeedsRaiseWrite(legacy, 3, 8));
}

/* ---- lengths near SIZE_MAX: `counter + length` wraps ------------------- */

ZTEST(matter_storage, test_wrap_unique_id_length_rejected)
{
	static const size_t lengths[] = {
		SIZE_MAX,
		/* counter + length wraps to just below counter, which is below any
		 * record size: upstream's check passes. */
		SIZE_MAX - 3,
		SIZE_MAX - (2 + 2 + sizeof(size_t)) + 1,
	};

	for (size_t i = 0; i < ARRAY_SIZE(lengths); i++) {
		Writer w;
		Guarded g;

		InitGuarded(g);
		w.U16(7);
		w.U16(0x0107);
		w.Size(lengths[i]);
		w.Fill('i', 64);
		zassert_false(DecodeBridgedDeviceV2(w.buf, w.n, g.rec), "length %zx accepted", lengths[i]);
		zassert_true(GuardIntact(g));
	}
}

ZTEST(matter_storage, test_wrap_label_length_rejected)
{
	static const size_t lengths[] = { SIZE_MAX, SIZE_MAX - 7 };

	for (size_t i = 0; i < ARRAY_SIZE(lengths); i++) {
		Writer w;
		Guarded g;

		InitGuarded(g);
		Header(w, 'i', 18);
		w.Size(lengths[i]);
		w.Fill('l', 64);
		zassert_false(DecodeBridgedDeviceV2(w.buf, w.n, g.rec), "length %zx accepted", lengths[i]);
		zassert_true(GuardIntact(g));
	}
}
