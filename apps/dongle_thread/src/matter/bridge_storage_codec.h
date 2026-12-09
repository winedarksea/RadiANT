/*
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The bounds-checked half of BridgeStorageManager: turning one stored bridged
 * device record back into a struct, and refusing to store one whose strings
 * would not come back.
 *
 * WHY THIS IS NOT IN bridge_storage_manager.cpp. Upstream's loader checked
 * only that a stored length fitted in the bytes read, never that it fitted in
 * the destination array: mUniqueID and mNodeLabel are char[32], the source
 * buffer is sizeof(BridgedDeviceV2) + 128 bytes, so a corrupted record with a
 * length near 200 overran the stack struct in RestoreBridgedDevices() at
 * boot - every boot. And `counter + length` could wrap. The decoding lives
 * here so that it includes no CHIP and no persistent-storage header and can be
 * tested on its own (apps/dongle_thread/tests/matter_storage).
 *
 * The rules, for every length-prefixed string:
 *   - the length must leave room for a NUL in the destination
 *     (length <= sizeof(dst) - 1), and the NUL is written;
 *   - the length must fit in the bytes LEFT, compared by subtraction
 *     (length > size - counter fails), never by `counter + length`, which
 *     wraps for a length near SIZE_MAX.
 * The user-data bounds are upstream's.
 *
 * The record format does not change: what was stored by any earlier build
 * decodes the same, because every writer this tree has ever had stored
 * NUL-terminated strings of at most 31 bytes.
 *
 * The decoders are templates over the record struct so that the struct stays
 * where upstream put it (nested in BridgeStorageManager, sized from a CHIP
 * constant) and every capacity is read with sizeof() off the real field.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/*
 * The shape a V2 record struct must have, stated once and asserted on both
 * sides: by bridge_core_asserts.cpp against the vendored
 * BridgeStorageManager::BridgedDeviceV2, and by
 * apps/dongle_thread/tests/matter_storage against its mirror RecordV2. If a
 * future NCS re-copy changes a field's type or reorders the struct, the
 * Matter build stops instead of the test quietly checking a different shape.
 *
 * Types: the serialised record holds each length as the field's own bytes
 * (sizeof(size_t), little-endian on every target), so the types ARE the
 * format. Order: the decoder reads by field name, so struct order does not
 * change the format; it is pinned so the mirror stays recognisably the same
 * struct, in the serialised order. The array capacities are asserted
 * separately on each side, as numbers, because the test needs them as
 * numbers.
 *
 * __is_same is the GCC/Clang builtin rather than std::is_same because the
 * test builds with Zephyr's minimal C++ library, which has no <type_traits>.
 */
#define RADIANT_MATTER_ASSERT_RECORD_V2_SHAPE(T)                                                                   \
	static_assert(__is_same(decltype(T::mEndpointId), uint16_t), #T "::mEndpointId is not uint16_t"); \
	static_assert(__is_same(decltype(T::mDeviceType), uint16_t), #T "::mDeviceType is not uint16_t"); \
	static_assert(__is_same(decltype(T::mUniqueIDLength), size_t),                                   \
		      #T "::mUniqueIDLength is not size_t");                                                        \
	static_assert(__is_same(decltype(T::mUniqueID), char[sizeof(T::mUniqueID)]),                \
		      #T "::mUniqueID is not a char array");                                                        \
	static_assert(__is_same(decltype(T::mNodeLabelLength), size_t),                                  \
		      #T "::mNodeLabelLength is not size_t");                                                       \
	static_assert(__is_same(decltype(T::mNodeLabel), char[sizeof(T::mNodeLabel)]),               \
		      #T "::mNodeLabel is not a char array");                                                       \
	static_assert(__is_same(decltype(T::mUserDataSize), size_t), #T "::mUserDataSize is not size_t"); \
	static_assert(__is_same(decltype(T::mUserData), uint8_t *), #T "::mUserData is not uint8_t *");  \
	static_assert(offsetof(T, mEndpointId) < offsetof(T, mDeviceType) &&                                       \
			      offsetof(T, mDeviceType) < offsetof(T, mUniqueIDLength) &&                           \
			      offsetof(T, mUniqueIDLength) < offsetof(T, mUniqueID) &&                             \
			      offsetof(T, mUniqueID) < offsetof(T, mNodeLabelLength) &&                            \
			      offsetof(T, mNodeLabelLength) < offsetof(T, mNodeLabel) &&                           \
			      offsetof(T, mNodeLabel) < offsetof(T, mUserDataSize) &&                              \
			      offsetof(T, mUserDataSize) < offsetof(T, mUserData),                                 \
		      #T "'s fields are not in the serialised order")

namespace RadiantMatter
{
namespace StorageCodec
{

/* Copies `size` bytes at buf[counter] into dst and advances counter. False,
 * with nothing copied, if fewer than `size` bytes are left. */
bool ReadField(const uint8_t *buf, size_t size, size_t &counter, void *dst, size_t fieldSize);

/* True if a string of strLen bytes plus its NUL fits in dstSize bytes. */
inline bool StringFits(size_t strLen, size_t dstSize)
{
	return dstSize > 0 && strLen <= dstSize - 1;
}

/* Copies a strLen-byte string at buf[counter] into dst, NUL-terminates it and
 * advances counter. False, with nothing copied, if it does not fit in dst
 * with its NUL or if fewer than strLen bytes are left. */
bool ReadString(const uint8_t *buf, size_t size, size_t &counter, size_t strLen, char *dst, size_t dstSize);

/* The optional trailing user data, upstream's rules: a null userData means
 * the caller does not want it (userDataSize becomes 0, success, whatever
 * follows). Otherwise a size field must follow, its value must not exceed the
 * caller's userDataSize, and that many bytes must be left. */
bool ReadUserData(const uint8_t *buf, size_t size, size_t &counter, uint8_t *userData, size_t &userDataSize);

/*
 * Version 2 record: endpoint id, device type, unique-id length, unique id,
 * node-label length, node label, then optional user-data size and user data.
 * T is BridgeStorageManager::BridgedDeviceV2 (or a struct of the same shape).
 */
template <class T> bool DecodeBridgedDeviceV2(const uint8_t *buf, size_t size, T &out)
{
	size_t counter = 0;

	if (buf == nullptr) {
		return false;
	}

	return ReadField(buf, size, counter, &out.mEndpointId, sizeof(out.mEndpointId)) &&
	       ReadField(buf, size, counter, &out.mDeviceType, sizeof(out.mDeviceType)) &&
	       ReadField(buf, size, counter, &out.mUniqueIDLength, sizeof(out.mUniqueIDLength)) &&
	       ReadString(buf, size, counter, out.mUniqueIDLength, out.mUniqueID, sizeof(out.mUniqueID)) &&
	       ReadField(buf, size, counter, &out.mNodeLabelLength, sizeof(out.mNodeLabelLength)) &&
	       ReadString(buf, size, counter, out.mNodeLabelLength, out.mNodeLabel, sizeof(out.mNodeLabel)) &&
	       ReadUserData(buf, size, counter, out.mUserData, out.mUserDataSize);
}

/* The store-side twin: a V2 record is only written if both of its strings
 * would decode, so a bad caller fails at store time instead of producing a
 * record that is refused at every boot. */
template <class T> bool StorableBridgedDeviceV2(const T &device)
{
	return StringFits(device.mUniqueIDLength, sizeof(device.mUniqueID)) &&
	       StringFits(device.mNodeLabelLength, sizeof(device.mNodeLabel));
}

} /* namespace StorageCodec */

/*
 * The bridged-endpoint high-water mark (security review 2026-11-20 item B).
 *
 * Matter forbids reusing a bridged endpoint id for a different device.
 * Upstream BridgeManager rebuilt its next-id counter at every boot as
 * max(restored ids) + 1, so an id came back into use whenever its record was
 * not restored: the highest endpoint was unbound before a reboot, or its
 * record failed to load or to restore (corrupt, CHIP heap, a device type this
 * build does not serve). BridgeManager now persists the next id it will hand
 * out (br/brd_ep_hw, see BridgeStorageManager) before each new id goes live and
 * seeds the counter from it at boot. A store written before the key existed
 * decodes as absent and behaves as upstream did; restoring then raises the
 * counter and writes the key once.
 *
 * The stored value is the NEXT id (one past the highest ever handed out), as
 * a uint16_t in native byte order (little-endian on every target), the way
 * brd_cnt stores its uint8_t. These functions are the whole of the counter
 * arithmetic BridgeManager uses, so apps/dongle_thread/tests/matter_storage
 * can test it, and a model of the bind/unbind/reboot sequence, without CHIP.
 * The test does not exercise bridge_manager.cpp itself (see src/matter/README.md).
 */
namespace EndpointHighWater
{

constexpr size_t kSize = sizeof(uint16_t);
/* chip::kInvalidEndpointId. Never a valid next id: stored, it is corrupt. */
constexpr uint16_t kInvalid = 0xFFFF;

void Encode(uint16_t next, uint8_t (&out)[kSize]);

/* False (next untouched) unless buf holds exactly one valid stored value. */
bool Decode(const uint8_t *buf, size_t size, uint16_t &next);

/* The counter at boot, before any record is restored: the stored next id if
 * there is one and it is past the first dynamic id, else the first. */
uint16_t Seed(uint16_t first, bool haveStored, uint16_t storedNext);

/* Upstream's raise past a restored endpoint id, and upstream's step after a
 * fresh allocation with its wrap guard. Both differ from upstream in one
 * way: a result of kInvalid (from 0xFFFE) wraps to `first` like the wrap to 0
 * already did, so 0xFFFF is never tried as an endpoint id and never stored -
 * a stored 0xFFFF reads as Unreadable at boot (see MarkLoad). */
uint16_t Raise(uint16_t current, uint16_t restoredId, uint16_t first);
uint16_t Advance(uint16_t current, uint16_t first);

/* True if trying endpoint `id` (whose successor is `next`) needs the mark
 * written first: the stored mark `persistedNext` does not cover it yet.
 * BridgeManager writes `next` BEFORE CreateEndpoint() makes `id` visible to a
 * controller, so a power loss between the two cannot leave an exposed id
 * uncovered; a failed creation only burns an id nobody saw. An id the mark
 * already covers (the ENDPOINT_EXISTS skip loop only meets those) costs no
 * write. At the 16-bit wrap (next <= id) nothing is written: the mark keeps
 * its top value, and ids after the wrap are upstream's reuse, as before. */
bool NeedsMark(uint16_t id, uint16_t next, uint16_t persistedNext);

/*
 * Missing versus unreadable (security review 2026-11-21). Only a key that is
 * confirmed ABSENT may fall back to max(restored) + 1: that is a store from
 * before the key (or an empty bridge). A key that is present but does not
 * load, or loads a malformed value, says nothing about which ids were handed
 * out, and falling back there hands the id of a device unbound before the
 * reboot to a different device. So an unreadable mark restores the stored
 * devices (their ids are their own) and refuses NEW allocations until a later
 * read establishes the mark; the bridge's bind retry asks again every second.
 *
 * "Confirmed absent" needs a second key (security review 2026-11-22). Zephyr's
 * ZMS settings loader (settings_zms.c, settings_zms_load()) deletes a setting
 * whose name or value entry fails to read and never reports it, and
 * settings_load_subtree_direct() returns 0 whatever its backend did, so a
 * fault that hides `br/brd_ep_hw` makes both
 * NonSecureLoad() and NonSecureHasEntry() say "no such key". The format marker
 * `br/brd_ep_mk` is written once, only after the mark itself is in storage
 * (NeedsMarker()), and never removed except with the whole bridge store (a
 * settings-partition erase; see src/matter/README.md for why a Matter factory
 * reset does not). So a store with the marker and no mark lost the mark: Unreadable,
 * not Absent. Losing the marker alone is harmless (the mark still loads, and
 * the marker is written again). Losing both is a double fault and still reads
 * as a legacy store. A mark lost this way never comes back, so new
 * allocations stay refused until the bridge store is cleared - the same price
 * as a malformed mark.
 */
enum class MarkLoad : uint8_t {
	Absent,     /* no key, on a store with no marker */
	Valid,      /* the key holds a valid next id */
	Unreadable, /* the key exists but did not load, or holds a malformed value,
		     * or is missing from a store that has the marker */
};

/* What a load found. `loaded` is the storage load's result and buf/size what
 * it read; `present` whether the key exists at all (checked when the load
 * failed); `marked` whether the format marker exists. next is written only for
 * Valid. */
MarkLoad Classify(bool loaded, const uint8_t *buf, size_t size, bool present, bool marked, uint16_t &next);

/* True if the format marker must be written now: the mark is known to be in
 * storage (`markStored`: a load found it Valid, or a store of it succeeded)
 * and the marker is not. Never before the mark: a marker beside no mark would
 * read as a lost mark. */
bool NeedsMarker(bool markStored, bool marked);

/* BridgeManager's view of the stored mark. */
struct Mark {
	uint16_t persisted = 0; /* the next id last known stored; 0: none */
	bool known = true;      /* false while the stored mark is unreadable */
};

/* Folds a load into the mark and returns the counter: raised to the stored
 * mark if Valid, unchanged if Absent or Unreadable. At boot `current` is the
 * first dynamic id (this is then Seed()); on a retry it is the counter the
 * restore raised. */
uint16_t Adopt(Mark &mark, uint16_t first, MarkLoad load, uint16_t storedNext, uint16_t current);

/* True if the counter after the restore must be written back (a restored id
 * at or above the stored mark raised it). Never while the mark is unknown:
 * that write would replace the unreadable mark with max(restored) + 1. Never
 * kInvalid either: stored, it would read as corrupt. */
bool NeedsWriteBack(const Mark &mark, uint16_t first, uint16_t current);

/* False while the mark is unknown: no new endpoint id may be handed out. */
bool MayAllocate(const Mark &mark);

/*
 * A SKIPPED RECORD'S ID (2026-12-05). A stored record the boot could not
 * restore still owns its endpoint id, so BridgeManager::NoteEndpointId()
 * raises the counter past it (NoteMax()) as a restore would. During
 * the boot restore NeedsWriteBack() then stores a mark that covers it - which
 * matters on a store with no mark key, whose counter would otherwise start at
 * max(restored) + 1 and could hand the skipped id to a new device. After boot
 * (a record that only reads later) the raise is written at once, but only
 * forward: true when the raise moved the counter (before != after) past the
 * stored mark, and the mark is known. Never lower: the live counter can sit
 * below the mark after a failed creation (Advance() is skipped, the mark
 * already covers the id), and writing it back would uncover ids. Never
 * kInvalid, as for NeedsWriteBack().
 */
bool NeedsRaiseWrite(const Mark &mark, uint16_t before, uint16_t after);

/*
 * NoteEndpointId()'s raise (review 2026-12-05, rounds 3 and 4): a maximum,
 * never a wrap. Raise() wraps to `first` past 0xFFFE, which is right for
 * upstream's restore loop but not for an id read from a record nobody
 * restored: a record holding 0xFFFE would drop the counter to `first` and,
 * through NeedsRaiseWrite(), store a mark of `first`. So:
 *   - an id below `first` (not a dynamic endpoint), kInvalid itself (not an
 *     endpoint id) or 0xFFFE is ignored. 0xFFFE's successor is kInvalid;
 *     clamping the counter there would stop every new endpoint for the boot
 *     because of one corrupt record. Ignoring it risks a collision only after
 *     the counter climbs ~65k ids, which no real store reaches;
 *   - any other id gives max(current, id + 1).
 * The result is never below `current`.
 */
uint16_t NoteMax(uint16_t current, uint16_t id, uint16_t first);

} /* namespace EndpointHighWater */

/*
 * The data-provider quota (security review 2026-11-21). BridgeManager counts
 * distinct providers in mNumberOfProviders against kMaxDataProviders. The
 * count follows the map: it rises when a new provider's pair is INSERTED, and
 * falls when that entry is erased - by SafelyRemoveDevice() (unbind, or
 * CreateEndpoint()'s internal-error path; upstream's own decrement) or by
 * AddSingleDevice() unwinding a pair it inserted but could not register.
 * FiniteMap::Erase() succeeds once per entry, so passing its result makes the
 * decrement happen exactly once, whichever path erased first. Upstream
 * counted at admission and never gave the slot back on a failed add, so each
 * failed endpoint reservation (the bind retries every second) leaked one.
 */
namespace ProviderSlots
{

/* Room for one more provider? A provider already in the map always fits. */
bool Admit(uint16_t count, uint16_t max, bool isNewProvider);

/* The pair is in the map. */
void Inserted(uint16_t &count, bool isNewProvider);

/* AddSingleDevice() erased a pair it had inserted; `erased` is
 * FiniteMap::Erase()'s result. */
void Erased(uint16_t &count, bool isNewProvider, bool erased);

} /* namespace ProviderSlots */

/*
 * When a renamed endpoint's NodeLabel is written back to flash (security
 * review 2026-11-22). ant_bridge.cpp renames a source's endpoints whenever
 * a naming input changes - the FE-C equipment type learned from page 16, a
 * re-bind's label - and used to rewrite every row's stored record on every
 * rename. A transmitter using a bound trainer's channel ID and alternating
 * the equipment type drove one settings write per endpoint per second, on the
 * partition that also holds the fabrics and the Thread dataset.
 *
 * Two rules, both here so apps/dongle_thread/tests/matter_storage tests them:
 *   - COMPARE: a row keeps the FNV-1a hash of the label last stored for it
 *     (seeded at creation and at adoption from the restored record), and a
 *     write whose label hashes the same is skipped. A 32-bit hash rather than
 *     the 32-byte label, because RAM is the Matter image's limit; a collision
 *     only skips one rename's write, and the live name is still pushed.
 *   - BUDGET: at most kMaxPersistedRenamesPerSource renames per source per
 *     boot reach flash. One rename event charges once however many rows the
 *     source has (all rows of a source rename in the same flush pass). Over
 *     the budget the live NodeLabel still updates; the next boot restores the
 *     stored name. The budget does not reset on a re-bind: only a reboot
 *     refills it, so the bound is absolute.
 * Together with the adapter's equipment-type debounce
 * (RADIANT_POWER_FEC_TYPE_CONFIRM) this bounds the writes a spoofer can
 * cause to kMaxPersistedRenamesPerSource rename events per source per boot.
 */
namespace LabelPersist
{

constexpr uint8_t kMaxPersistedRenamesPerSource = 4;

/* FNV-1a, 32-bit, over the label's bytes up to its NUL or maxLen, whichever
 * comes first - pass the stored capacity (or the stored length) so the hash
 * covers exactly what a record holds. */
uint32_t Hash(const char *label, size_t maxLen);

/* A row's view of its stored record's label. Plain data, zero is "nothing
 * known" - ant_bridge.cpp memsets the rows that hold one. */
struct Stored {
	bool known; /* false: never stored, or the store failed */
	uint32_t hash;
};

/* A source's rename budget for this boot. `pass` is the flush pass that last
 * charged it, so every row of one rename event persists on one charge. */
struct Budget {
	uint8_t used;
	uint32_t pass;
};

enum class Decision : uint8_t {
	Persist,    /* write the record */
	Unchanged,  /* the stored label is this one: no write */
	OverBudget, /* the source has used its renames this boot: no write */
};

/* Decide one row's write in flush pass `pass` (never 0: the Budget's initial
 * value). Charges `budget` on the first Persist of a pass. */
Decision Decide(const Stored &stored, uint32_t newHash, Budget &budget, uint32_t pass);

/* The record was written: the row's stored label is now `newHash`. */
void Persisted(Stored &stored, uint32_t newHash);

} /* namespace LabelPersist */

/*
 * A bridged endpoint's UniqueID (the Matter core spec's Bridged Device Basic
 * Information cluster: unique per bridged device, persistent, at most 32
 * characters). It is what ant_bridge.cpp stores with each endpoint
 * and matches at boot to adopt a restored one, so a change to it re-identifies
 * the endpoint: the old record becomes an orphan (see Orphans below) and the
 * controller sees a new device.
 *
 * `key` is the 64-bit hash of the sensor's ANT channel identity (TRAP 8 in
 * ant_bridge.cpp); fieldId and fieldType are radiant_matter.c's endpoint key.
 *
 *   DERIVED  "%08x%08x%02x" over (key, fieldId): 18 characters, the form every
 *            endpoint had before 2026-11-24, kept byte for byte so the HR and
 *            FE-C occupancy endpoints a controller already knows are adopted
 *            unchanged. The rule outputs own their ids (one producer), so the
 *            id alone is unique among them.
 *   MEASURED the same 18, then 't' and the field type in two hex digits: 21
 *            characters. A measurement's field_id is unique only within its
 *            producer, and radiant_matter.c keys on the type as well, so the
 *            UniqueID has to: an Environment sensor's temperature and a WORN
 *            output on field 0 of one source would otherwise share one.
 *
 * The two forms never collide: a derived id is 18 hex digits, a measured one
 * is 21 characters with a 't'. Lowercase hex, zero-padded, as printf's %x.
 */
namespace UniqueId
{

constexpr size_t kDerivedLength = 18;
constexpr size_t kMeasuredLength = 21;
/* Matter's ceiling for the attribute. Both forms are well inside it and inside
 * the stored record's 31 characters plus NUL. */
constexpr size_t kMatterMaxLength = 32;

/*
 * The `key` above: FNV-1a 64 over the sensor's channel identity, the bytes
 * (devnum low, devnum high, device type, transmission type) in that order.
 * Moved here verbatim from ant_bridge.cpp (2026-12-04) so that
 * tests/matter_storage pins its output with golden vectors. The scheme is
 * frozen at first release (docs/decisions.md#adr-0028):
 * a change to this function or to Format() re-identifies every endpoint a
 * controller already knows.
 */
uint64_t StableKey(uint16_t devnum, uint8_t devtype, uint8_t transType);

/* Writes the NUL-terminated UniqueID into out[len] and returns its length, or
 * 0 (and an empty string when len > 0) if it does not fit with its NUL. */
size_t Format(char *out, size_t len, uint64_t key, uint8_t fieldId, uint8_t fieldType, bool derived);

/*
 * The inverse of Format(), for a restored record's stored UniqueID: true, with
 * *key, *fieldId and *derived written, only for a string Format() could have
 * produced - exactly 18 lowercase hex digits (derived), or those 18, 't' and
 * two more lowercase hex digits (measured). Anything else - another length,
 * an uppercase or non-hex digit, a missing or misplaced 't', a null pointer -
 * is false and writes nothing. The form is decided by the length alone, so a
 * measured id is never read as derived (its 18-digit prefix is not the whole
 * string) nor a derived one as measured. The measured form's field type is
 * checked, not returned: no caller needs it.
 *
 * A record from before 2026-11-24 has the 18-digit form whatever it holds -
 * every endpoint used it then - so a stored measured endpoint of that age
 * parses as derived. Harmless for the callers below: such a record is never
 * claimed by a measured row (those use the 21-character form now).
 */
bool Parse(const char *s, uint64_t *key, uint8_t *fieldId, bool *derived);

} /* namespace UniqueId */

/*
 * Restored endpoints nobody claims (TODO 2026-11-24). Every endpoint a
 * previous boot stored is re-created at boot and waits, unreachable, for its
 * sensor to adopt it. One whose sensor never comes back - a replaced sensor,
 * a UniqueID scheme that changed, a device type the row no longer has - used
 * to stay forever, and sixteen of them fill CHIP's dynamic endpoint table:
 * every new row then failed to create, retried each second for good.
 *
 * The rule: an orphan is collected ONLY when the bridge has no free device
 * slot (a sensor that is merely away keeps its endpoint while there is room),
 * and then the OLDEST unclaimed one. ant_bridge.cpp's restored list is in the
 * stored index order (StoredIndexes below: creation order, appended at
 * creation and closed up on removal), so the first unclaimed entry is the
 * oldest.
 *
 * SKIPPED RECORDS ARE UNCLAIMED ENTRIES TOO (2026-12-05). A record the boot
 * could not restore - unreadable, out of CHIP heap, a type this build does not
 * serve, the add failed - keeps its entry, its place in the stored list and
 * its storage slot (BridgeManager reserves it), with no live endpoint. It is
 * counted against the bridge's capacity, collected oldest-first like any other
 * unclaimed entry, and otherwise waits to be rebuilt when its sensor is heard
 * (RebuildPolicy below). An unreadable record has an empty UniqueID, so only
 * PickOldest can ever select it: NextDuplicate, RestoredToPurgeForKey and
 * RestoredToRetireAtBoot match a UniqueID, and "" matches no row's.
 */
namespace Orphans
{

constexpr int kNone = -1;

/* True when no device can be added without removing one first. */
inline bool Needed(size_t devicesInUse, size_t maxDevices)
{
	return devicesInUse >= maxDevices;
}

/*
 * The index of the oldest restored entry that is in use, unclaimed and not
 * `wanted`, or kNone. `wanted(entry)` is true when a row that exists now
 * would adopt the entry - a row still waiting for its creation, possibly one
 * the same flush pass reaches after this one. Such an entry is not an orphan,
 * only not adopted yet, so it is skipped; if every unclaimed entry is wanted,
 * nothing is collected and the caller's create fails and retries as before.
 * T has `used` and `claimed` (ant_bridge.cpp's RestoredDevice).
 */
template <class T, class Wanted> int PickOldest(const T *restored, size_t count, Wanted wanted)
{
	if (restored == nullptr) {
		return kNone;
	}
	for (size_t i = 0; i < count; i++) {
		if (restored[i].used && !restored[i].claimed && !wanted(restored[i])) {
			return static_cast<int>(i);
		}
	}
	return kNone;
}

/*
 * LEGACY DUPLICATES. Before 2026-11-24 the device-type-mismatch adoption path
 * created a new endpoint beside the stored one and persisted it under the
 * SAME UniqueID, so a store can hold two (or more) records with one UniqueID.
 * Whichever entry a row adopts (or, when none matches its device type, after
 * the mismatched ones are retired), every OTHER unclaimed entry with that
 * UniqueID is retired too, so no two endpoints share one whatever the stored
 * order.
 *
 * The index of the next such entry - in use, unclaimed, not `keep`, UniqueID
 * equal to `uniqueID` - or kNone. The caller retires it and asks again. T has
 * `used`, `claimed` and a NUL-terminated `uniqueID`. An empty `uniqueID` is
 * no identity at all (an unreadable skipped record's), so it has no
 * duplicates.
 */
template <class T> int NextDuplicate(const T *restored, size_t count, const char *uniqueID, int keep)
{
	if (restored == nullptr || uniqueID == nullptr || uniqueID[0] == '\0') {
		return kNone;
	}
	for (size_t i = 0; i < count; i++) {
		if (static_cast<int>(i) != keep && restored[i].used && !restored[i].claimed &&
		    strcmp(restored[i].uniqueID, uniqueID) == 0) {
			return static_cast<int>(i);
		}
	}
	return kNone;
}

/*
 * RESTORED ENDPOINTS THAT CAN NEVER BE CLAIMED (2026-11-26). Waiting for the
 * bridge to fill is right for a sensor that is only away, wrong for one that
 * cannot come back to its endpoint. Two cases are known at once, and their
 * entries are retired without waiting for Needed():
 *
 *   - a DISABLED OUTPUT: a derived (rule output) entry whose field this build
 *     does not derive (a per-output Kconfig turned it off, or the rules sink
 *     is not built). No row will ever have its UniqueID. Checked once, at
 *     boot, after the restore.
 *   - an EVICTED SENSOR: its source was unbound while the entry was still
 *     unclaimed (evicted after a reboot, before it was heard again). Its live
 *     rows are removed by the unbind; this is the same for its restored
 *     entries. Matched on the parsed key, so every form and field of that
 *     sensor goes. A claimed entry belongs to a live row and is the row's to
 *     remove.
 *
 * Both return the index of the next matching entry at or after `from`, or
 * kNone; the caller retires it and asks again from the next index, so an entry
 * that could not be retired is not asked about forever. An entry whose
 * UniqueID does not parse is left alone (Orphans::PickOldest still collects
 * it when the bridge is full). T has `used`, `claimed` and a NUL-terminated
 * `uniqueID`. `outputEnabled(fieldId)` is true when this build derives that
 * rule output; ant_bridge.cpp passes radiant_rules_output_enabled(), the test
 * a model, so this header needs nothing from radiant/.
 */
template <class T, class OutputEnabled>
int RestoredToRetireAtBoot(const T *restored, size_t count, size_t from, OutputEnabled outputEnabled)
{
	if (restored == nullptr) {
		return kNone;
	}
	for (size_t i = from; i < count; i++) {
		uint64_t key;
		uint8_t fieldId;
		bool derived;

		if (restored[i].used && !restored[i].claimed &&
		    UniqueId::Parse(restored[i].uniqueID, &key, &fieldId, &derived) && derived &&
		    !outputEnabled(fieldId)) {
			return static_cast<int>(i);
		}
	}
	return kNone;
}

template <class T> int RestoredToPurgeForKey(const T *restored, size_t count, size_t from, uint64_t key)
{
	if (restored == nullptr) {
		return kNone;
	}
	for (size_t i = from; i < count; i++) {
		uint64_t parsed;
		uint8_t fieldId;
		bool derived;

		if (restored[i].used && !restored[i].claimed &&
		    UniqueId::Parse(restored[i].uniqueID, &parsed, &fieldId, &derived) && parsed == key) {
			return static_cast<int>(i);
		}
	}
	return kNone;
}

/*
 * REACHABLE MEANS BOUND (owner decision 2026-12-01). A sensor that is asleep
 * is still the user's sensor, so a restored endpoint nobody has claimed yet
 * reads Reachable exactly when some bound source has its key: the sensor's
 * binding came back at boot (src/binding_store.c), and the first sample will
 * adopt the endpoint. An endpoint whose binding is gone stays unreachable
 * until it is purged, collected, or the sensor is paired again.
 *
 * True when `uniqueID` parses (either form) and its key is one of the
 * `boundCount` keys. An unparseable id, a null id or a null key list is
 * false. Whether the entry is used or claimed is the caller's business: a
 * claimed entry's reachability follows its row.
 */
inline bool RestoredReachable(const char *uniqueID, const uint64_t *boundKeys, size_t boundCount)
{
	uint64_t key;
	uint8_t fieldId;
	bool derived;

	if (boundKeys == nullptr || !UniqueId::Parse(uniqueID, &key, &fieldId, &derived)) {
		return false;
	}
	for (size_t i = 0; i < boundCount; i++) {
		if (boundKeys[i] == key) {
			return true;
		}
	}
	return false;
}

/*
 * The keys of sources unbound since the last flush, whose unclaimed restored
 * entries the flush retires (RestoredToPurgeForKey). Written under
 * ant_bridge.cpp's shadow lock by the unbind (self-channel thread), drained by
 * the flush (CHIP thread): RetireRestored() is a CHIP call, so the unbind can
 * only record what is owed.
 *
 * Add() ignores a key already held. A re-bind of the same sensor before the
 * flush Cancel()s its key: the sensor is back, and a row is about to adopt
 * those entries. OVERFLOW: a key that finds the set full is dropped and
 * `dropped` counts it; the flush logs that and clears it. Dropping is safe -
 * those entries are left exactly as before this purge existed, to be adopted
 * if the sensor returns or collected as orphans when the bridge fills. A set
 * of RADIANT_BINDING_MAX keys (ant_bridge.cpp's choice) only fills if every
 * binding slot unbinds a different sensor within one flush period.
 */
template <size_t N> struct PurgeKeys {
	uint64_t keys[N];
	uint8_t count;
	uint8_t dropped;

	static_assert(N > 0 && N < 256, "count is a uint8_t");

	/* True if `key` is held (now or already); false if dropped. */
	bool Add(uint64_t key)
	{
		for (uint8_t i = 0; i < count; i++) {
			if (keys[i] == key) {
				return true;
			}
		}
		if (count >= N) {
			if (dropped < UINT8_MAX) {
				dropped++;
			}
			return false;
		}
		keys[count++] = key;
		return true;
	}

	void Cancel(uint64_t key)
	{
		for (uint8_t i = 0; i < count; i++) {
			if (keys[i] == key) {
				keys[i] = keys[--count];
				return;
			}
		}
	}

	bool Pending() const
	{
		return count > 0 || dropped > 0;
	}
};

/*
 * THE EVICTED-KEY RING (review 2026-12-05, rounds 3 and 4). The eviction purge
 * (RestoredToPurgeForKey) matches restored entries by UniqueID, so it cannot
 * see a skipped record that has not read yet (empty UniqueID). While such an
 * entry exists, each USER unbind - a long press, or the pairing window
 * evicting a sensor to make room - also puts its sensor's key here; when the
 * entry's identity fills later and its key is here, it is retired
 * (RebuildPolicy::Reread::Evicted) - the purge it missed.
 *
 * Not a host-takeover release (the self channels give a sensor up when the
 * host takes its channel): that sensor is the user's and pins again, so a
 * record that reads during a Zwift session must stay. A key whose sensor is
 * bound again is Cancel()led by the re-bind. Under ant_bridge.cpp's shadow
 * lock. Cleared (Clear()) once no entry's identity is unknown.
 *
 * KNOWN LIMIT: RAM only. A user eviction followed by a reboot before the
 * record reads leaves that record kept, unreachable, until orphan collection
 * takes it when the bridge is full.
 *
 * A RING: when full, Add() drops the OLDEST key and returns false; the caller
 * logs it. That sensor's unread entry is then left as before this ring
 * existed, to be adopted if the sensor returns or collected as an orphan.
 */
template <size_t N> struct EvictedKeys {
	uint64_t keys[N];
	uint8_t count;

	static_assert(N > 0 && N < 256, "count is a uint8_t");

	bool Contains(uint64_t key) const
	{
		for (uint8_t i = 0; i < count; i++) {
			if (keys[i] == key) {
				return true;
			}
		}
		return false;
	}

	/* True if `key` is held without loss (now or already); false if the
	 * oldest key was dropped to make room. */
	bool Add(uint64_t key)
	{
		if (Contains(key)) {
			return true;
		}
		bool kept = true;

		if (count >= N) {
			for (uint8_t i = 0; i + 1 < count; i++) {
				keys[i] = keys[i + 1];
			}
			count--;
			kept = false;
		}
		keys[count++] = key;
		return kept;
	}

	void Cancel(uint64_t key)
	{
		for (uint8_t i = 0; i < count; i++) {
			if (keys[i] == key) {
				for (uint8_t m = i; m + 1 < count; m++) {
					keys[m] = keys[m + 1];
				}
				count--;
				return;
			}
		}
	}

	void Clear()
	{
		count = 0;
	}

	/* True if `uniqueID` parses (either form) to a key held here. */
	bool HoldsUniqueID(const char *uniqueID) const
	{
		uint64_t key;
		uint8_t fieldId;
		bool derived;

		return count > 0 && UniqueId::Parse(uniqueID, &key, &fieldId, &derived) && Contains(key);
	}
};

} /* namespace Orphans */

/*
 * THE STORED INDEX LIST (br/brd_ids) AS THE BRIDGE'S OWN RECORD (2026-12-05).
 * ant_bridge.cpp used to rewrite br/brd_ids from BridgeManager's live list,
 * so a record the boot had skipped (see Orphans) dropped out of the list at
 * the next create, unbind or retirement, and its slot was then handed to a new
 * endpoint, overwriting the record. The list is now kept beside the store: it
 * starts as the loaded list (Sanitize), gains an index when a record is
 * stored and loses one only when a record is deliberately removed. It keeps
 * creation order, which Orphans::PickOldest relies on, even when a skipped
 * record is restored late (BridgeManager appends that one at the end of its
 * own list) - with one accepted exception: a record whose first store failed
 * is listed when a later rename stores it (ant_bridge.cpp PersistRowLabel()),
 * at the end, so after a reboot it counts as newer than it is.
 */
namespace StoredIndexes
{

template <size_t N> struct List {
	uint8_t idx[N];
	uint8_t count;

	static_assert(N > 0 && N < 256, "count is a uint8_t");

	bool Contains(uint8_t i) const
	{
		for (uint8_t k = 0; k < count; k++) {
			if (idx[k] == i) {
				return true;
			}
		}
		return false;
	}

	/* Appends `i`. True if it is held (now or already); false when full. */
	bool Add(uint8_t i)
	{
		if (Contains(i)) {
			return true;
		}
		if (count >= N) {
			return false;
		}
		idx[count++] = i;
		return true;
	}

	/* Removes `i`, closing the gap so the rest keep their order (as
	 * BridgeManager::SafelyRemoveDevice() does). False if it was not held. */
	bool Remove(uint8_t i)
	{
		for (uint8_t k = 0; k < count; k++) {
			if (idx[k] == i) {
				for (uint8_t m = k; m + 1 < count; m++) {
					idx[m] = idx[m + 1];
				}
				count--;
				return true;
			}
		}
		return false;
	}
};

/*
 * Loads the stored list into `out`, in order, keeping only indexes below `max`
 * (a storage slot is also the CHIP dynamic endpoint index, so nothing at or
 * past the endpoint count can ever restore) and the first of any repeat. A
 * repeated index used to fail its second add at boot, be "skipped" and - now
 * that skipped records stay in the list - would be written back for ever.
 * Stops at N entries. True if anything was dropped: the caller then persists
 * the cleaned list once. A null `in` with n > 0 drops everything.
 */
template <size_t N> bool Sanitize(const uint8_t *in, size_t n, uint8_t max, List<N> &out)
{
	bool dropped = false;

	out.count = 0;
	if (in == nullptr) {
		return n > 0;
	}
	for (size_t k = 0; k < n; k++) {
		if (in[k] >= max || out.Contains(in[k]) || !out.Add(in[k])) {
			dropped = true;
		}
	}
	return dropped;
}

/*
 * WHAT THE BOOT FOUND (review 2026-12-05; rounds 3 and 4). Now that the list
 * above is what gets written, a list that failed to READ must not be taken
 * for an empty one: the next create would write a one-entry list over it, and
 * its automatic slot could overwrite a stored record.
 *
 * br/brd_ids IS THE LIST; br/brd_cnt is not consulted. PersistIndexes() writes
 * the ids first and the count second, so a count write that fails after the
 * ids landed leaves a stale count beside the real list - a count of 0 next to
 * a non-empty brd_ids is that, and the ids win, as upstream's loader let them
 * (it read brd_ids whatever the count said). An emptied bridge deletes brd_ids
 * (a zero-length settings store is a delete), so "no ids key" is "no list".
 *
 * The ids are read into kReadBytes: br/brd_ids is written with a uint8_t
 * count, so no image can store more, and a list longer than this build's slot
 * count (a build with more dynamic endpoints wrote it) loads whole and is cut
 * down by Sanitize() at once instead of failing the read.
 *
 * NonSecureLoad() fails alike for a missing key and a read error, so a failed
 * load asks NonSecureHasEntry() whether the key exists (`idsPresent`):
 *
 *   Absent      no brd_ids key: a fresh or emptied store. Nothing to restore.
 *   Loaded      brd_ids read, `size` bytes (at most kReadBytes).
 *   Unreadable  brd_ids exists and did not read (the backend gives no reason).
 *               The list is REBUILT by probing the record keys (Probe()): every
 *               slot whose br/brd/<i> exists, in slot order - creation order
 *               is lost, so the boot logs an error - and written back once.
 *               A stale or unreadable brd_ids beside no records probes to
 *               nothing. A record a removal kept because its list write
 *               failed (Forget() below) is readable, so it probes back and
 *               restores as an unclaimed endpoint.
 */
enum class ListLoad : uint8_t {
	Absent,
	Loaded,
	Unreadable,
};

constexpr size_t kReadBytes = UINT8_MAX;

inline ListLoad Classify(bool idsLoaded, bool idsPresent, size_t size)
{
	if (idsLoaded && size <= kReadBytes) {
		return ListLoad::Loaded;
	}
	return (idsLoaded || idsPresent) ? ListLoad::Unreadable : ListLoad::Absent;
}

/* The rebuilt list for Unreadable: each slot below `max` for which
 * `hasRecord(slot)` is true, in slot order, at most N. Returns out.count. */
template <size_t N, class HasRecord> uint8_t Probe(uint8_t max, HasRecord hasRecord, List<N> &out)
{
	out.count = 0;
	for (uint8_t i = 0; i < max; i++) {
		if (hasRecord(i)) {
			(void)out.Add(i);
		}
	}
	return out.count;
}

/*
 * REMOVING A STORED RECORD (ant_bridge.cpp ForgetStoredRecord()): unlist it,
 * write the list, and delete the record ONLY IF THE LIST WROTE (review
 * 2026-12-08). The list in flash must never name a record that is gone: the
 * next boot cannot read such a record, reserves its slot as unreadable, and
 * reads it again every minute for good, since storage cannot tell a missing
 * key from a failed read. Unlisting first closed the power-loss window
 * (2572ae8a); deleting after a FAILED list write reopened it, because the old
 * list, still naming the index, stayed in flash.
 *
 * On a failed write the index stays out of `list` (RAM) and the record stays
 * in flash. Flash then holds the old list naming a readable record, which the
 * next boot restores as an ordinary unclaimed endpoint. The purge keys
 * (sPurgeKeys) are RAM and gone after a reboot, so only the orphan collector
 * retires it, and only when the bridge is full: until then it is an
 * unreachable, unclaimed endpoint. That is the state a power loss between the
 * in-RAM removal and the list write already leaves (2572ae8a's accepted
 * order), and strictly better than the old permanent unreadable reservation.
 * Any later successful write in the same boot (any create, removal or rename
 * that lists) writes `list` without the index, which leaves an unlisted
 * record: nothing restores it and the next record stored at that slot
 * overwrites it.
 *
 * NOT put back in the list (the other fix considered): the caller has already
 * removed the endpoint and freed its slot, so a new device can take the slot
 * this boot. Re-listed, that device's record would inherit the removed
 * record's place in creation order and count as the oldest after a reboot
 * (PickOldest collects it first); for the orphan collector, which frees a slot
 * only because the bridge is full, that is every time. Keeping the slot
 * reserved instead would cost the bridge a device until reboot and make the
 * collection free nothing.
 *
 * `persist(list)` writes `list` and is true only if every key landed;
 * `deleteRecord(index)` deletes br/brd/<index>. The list is written even when
 * `index` was not in it: an earlier failed write may have left flash naming
 * it. True if the list wrote and the delete was attempted. A failed delete is
 * not reported: it leaves an unlisted leftover record, which the next store at
 * that slot overwrites.
 */
template <size_t N, class Persist, class DeleteRecord>
bool Forget(List<N> &list, uint8_t index, Persist persist, DeleteRecord deleteRecord)
{
	(void)list.Remove(index);
	if (!persist(static_cast<const List<N> &>(list))) {
		return false;
	}
	deleteRecord(index);
	return true;
}

} /* namespace StoredIndexes */

/*
 * WHEN A SKIPPED RECORD IS TRIED AGAIN (owner rulings 2026-12-05). Both bounds
 * are here, without CHIP, so tests/matter_storage pins them.
 *
 *   REBUILD. A readable skipped record is rebuilt (re-read, then added at its
 *   own slot and endpoint id) by the flush, once its sensor's row exists and
 *   asks for an endpoint: at most one attempt per pass, spaced by BackoffMs()
 *   below (about 30 s for all five). After kMaxRebuildTries failures the record is retired and
 *   the row gets a new endpoint, so a sensor is never kept out for good by a
 *   record that will not come back. The count restarts only at boot.
 *
 *   RE-READ. An unreadable skipped record (empty UniqueID) is read again about
 *   once a minute, counted on the pacer's 1 Hz tick, with no give-up: the
 *   bridge-full collection bounds what it costs, since a slot that is needed is
 *   collected.
 */
namespace RebuildPolicy
{

constexpr uint8_t kMaxRebuildTries = 5;
constexpr uint32_t kRereadPeriodTicks = 60;

/* Rebuild attempts this entry still has. */
inline uint8_t TriesLeft(uint8_t tries)
{
	return tries < kMaxRebuildTries ? static_cast<uint8_t>(kMaxRebuildTries - tries) : 0u;
}

/* Counts a failed rebuild. True when that was the last allowed one: retire
 * the record and create a new endpoint. Saturates. */
inline bool Failed(uint8_t &tries)
{
	if (tries < UINT8_MAX) {
		tries++;
	}
	return TriesLeft(tries) == 0u;
}

/* True at the pacer ticks where unreadable records are read again: every
 * kRereadPeriodTicks-th tick, never tick 0 (the counter's start, or its wrap). */
inline bool RereadDue(uint32_t tick)
{
	return tick != 0u && (tick % kRereadPeriodTicks) == 0u;
}

/* True for an entry the re-read is for: in use, no live endpoint, and no
 * UniqueID (its record has never been read this boot). */
inline bool WantsReread(bool used, bool live, const char *uniqueID)
{
	return used && !live && (uniqueID == nullptr || uniqueID[0] == '\0');
}

/*
 * THE BACKOFF BETWEEN REBUILDS (review 2026-12-05). A rebuild that fails for
 * a passing reason - a dip in the CHIP heap - should not use up all its tries
 * in five seconds. After failure n the next attempt waits kFirstBackoffMs << n:
 * 2, 4, 8 and 16 s, so the fifth (last) attempt comes about 30 s after the
 * first. The first attempt is immediate (tries 0).
 */
constexpr uint32_t kFirstBackoffMs = 1000;

inline uint32_t BackoffMs(uint8_t tries)
{
	if (tries == 0u) {
		return 0u;
	}
	return kFirstBackoffMs << (tries < kMaxRebuildTries ? tries : kMaxRebuildTries);
}

/* True when an entry with `tries` failures, the last at lastFailMs, may try
 * again at nowMs (k_uptime_get_32(): unsigned difference, so it survives the
 * 49-day wrap). */
inline bool TryDue(uint8_t tries, uint32_t lastFailMs, uint32_t nowMs)
{
	return tries == 0u || static_cast<uint32_t>(nowMs - lastFailMs) >= BackoffMs(tries);
}

/*
 * WHAT AN ENTRY BECOMES WHEN ITS IDENTITY FILLS (review 2026-12-05, round 3):
 * a skipped record that reads again, or the rebuild's Changed path (the slot
 * now holds another record). In this order:
 *   NoUniqueID  the record read but holds no UniqueID: nothing can ever adopt
 *               it, and re-reading it each minute would never end. Retire.
 *   Duplicate   a row already has a live endpoint with this UniqueID (its
 *               sensor was heard while the record was unreadable). Retire.
 *   Disabled    a rule output this build does not derive. Retire.
 *   Evicted     its sensor's key is in the evicted-key ring (Orphans::
 *               EvictedKeys): the user unbound it while this entry's identity
 *               was unknown, so the eviction purge could not see it. Retire.
 *   Keep        wait, not live, for the sensor's row to rebuild it.
 * "Not bound right now" is NOT a reason: the self channels' host takeover
 * (Zwift) releases every binding for a while, and a sensor merely away must
 * keep its endpoint. Only an unbind the purge actually missed retires.
 */
enum class Reread : uint8_t {
	Keep,
	NoUniqueID,
	Duplicate,
	Disabled,
	Evicted,
};

inline Reread DecideReread(bool hasUniqueID, bool rowHasEndpoint, bool disabledOutput, bool evicted)
{
	if (!hasUniqueID) {
		return Reread::NoUniqueID;
	}
	if (rowHasEndpoint) {
		return Reread::Duplicate;
	}
	if (disabledOutput) {
		return Reread::Disabled;
	}
	if (evicted) {
		return Reread::Evicted;
	}
	return Reread::Keep;
}

} /* namespace RebuildPolicy */

/*
 * The bridge store's key names and format numbers, frozen at first release
 * (docs/decisions.md#adr-0028). BridgeStorageManager
 * takes its prefixes and kCurrentVersion from here, so tests/matter_storage pins
 * the values the image actually uses. Every key is the node names joined with
 * '/' under kBridge (PersistentStorageNode::GetKey()), so the stored keys are
 * br/brd_cnt, br/brd_ids, br/brd/<index>, br/ver, br/brd_ep_hw and br/brd_ep_mk.
 *
 * Do not change any of these, and do not bump a version, without a migration:
 * a store written by a published image must still load.
 */
namespace StorageLayout
{

inline constexpr char kBridge[] = "br";
inline constexpr char kDevicesCount[] = "brd_cnt";
inline constexpr char kDevicesIndexes[] = "brd_ids";
inline constexpr char kDevice[] = "brd";
inline constexpr char kVersion[] = "ver";
inline constexpr char kEndpointHighWater[] = "brd_ep_hw";
inline constexpr char kEndpointHighWaterMarker[] = "brd_ep_mk";

/* The value stored under br/ver: record format V2 (BridgedDeviceV2). */
constexpr uint8_t kCurrentVersion = 2;
/* The value stored under br/brd_ep_mk (EndpointHighWater::NeedsMarker()). */
constexpr uint8_t kEndpointHighWaterMarkerValue = 1;

} /* namespace StorageLayout */

/*
 * WHAT BridgeStorageManager::Init() DOES WITH THE STORE IT FINDS. br/ver is
 * written once, by the first boot of an empty store, before any other br/ key
 * can be written, and says the records are version 2 (BridgedDeviceV2), the
 * only format this bridge stores. Nothing is converted: a store this build
 * cannot read as version 2 is left exactly as it is and Init() fails. Only a
 * truly empty store gets br/ver written.
 *
 * WHAT A REFUSED STORE LEAVES RUNNING. Init() failing makes
 * BridgeManager::Init() return CHIP_ERROR_INTERNAL, and ant_bridge.cpp's
 * PostServerInit() returns it before arming the flush timer: no bridged
 * endpoint is restored or created. PostServerInit() is
 * InitData::mPostServerInitClbk, which NCS runs from DoInitChipServer() after
 * Server::Init() (nrf/samples/matter/common/src/app/matter_init.cpp), so the
 * CHIP event loop keeps running: fabrics, commissioning, the root and
 * aggregator endpoints, and endpoint 2 while the discovery switch is on (it is
 * on in both Matter builds) are still served. StartServer() in
 * the same file then returns the error before nrf_matter_cluster_init_run_all(),
 * and matter_app.cpp's thread logs it and returns without draining the
 * application task queue. The ANT side does not depend on any of this and
 * keeps running. The way out is removing the last Matter fabric (that clears
 * br/, and so does every boot with no fabric: NoFabricClear) or the sw0
 * long-hold full wipe (src/factory_reset.c), which also works while fabrics
 * remain.
 *
 * TRULY EMPTY means no key at all under br/: no br/ver, and none of br/brd_cnt,
 * br/brd_ids, br/brd/<n> (any n), the endpoint mark br/brd_ep_hw or its marker
 * br/brd_ep_mk, nor any key of a layout this bridge does not write. Every one
 * of those is written after br/ver (the bench poke of br/brd_ep_hw too, which
 * runs after this check), so finding one without br/ver means br/ver was lost
 * - Zephyr's ZMS settings loader (settings_zms.c, settings_zms_load()) deletes
 * an entry whose name or value it cannot read, without reporting it - or the
 * store is not this bridge's. Writing version 2 there would vouch for data
 * nobody has checked, and for the endpoint mark it would hide that the store
 * lost its version. The count and the mark carry no records, but they still
 * make the store non-empty: the rule needs no exception, and a store holding
 * them without br/ver is already damaged.
 * Init() finds `otherKeys` with ONE pass over the br/ subtree, so the answer
 * does not depend on any build's slot count (a record at a slot this build
 * cannot restore still counts) and costs one settings scan, the price of a
 * single NonSecureHasEntry(). The settings name match keeps br_reset and
 * br_refuse (NoFabricClear) out of the br/ subtree. "Truly empty" is what
 * that scan and a direct settings_get_val_len() on the fixed keys (br/ver,
 * br/brd_cnt, br/brd_ids, br/brd_ep_hw, br/brd_ep_mk) can see: the scan
 * cannot report an iteration the backend failed (settings_load_subtree_direct()
 * drops csi_load's result), so a store that hides every key from both - only
 * records br/brd/<n> left, and an iteration that fails - reads as empty.
 *
 * Telling "absent" from "unreadable" (ReadVersion()) works as for the list
 * and the endpoint mark: NonSecureLoad() fails alike for a missing key and a
 * read error, so a failed load asks NonSecureHasEntry() whether the key
 * exists (`present`). The value is read into kVersionReadBytes, one byte over
 * the version's size: a 2-byte value loads and reads as Malformed; a value of
 * 3 or more bytes does not fit, fails the load and reads as Unreadable.
 *
 *   br/ver          other keys under br/   Action
 *   Value 2         any                    RestoreV2
 *   Value other     any                    RefuseUnsupported
 *   Unreadable      any                    RefuseUnreadable
 *   Malformed       any                    RefuseUnreadable
 *   Absent          none                   InitEmpty
 *   Absent          some                   RefuseUnreadable
 *
 * Losing br/ver and every other br/ key at once is a double fault and reads
 * as an empty store, as losing both the endpoint mark and its marker does.
 * The list itself (br/brd_ids) is the restore's to read
 * (StoredIndexes::Classify()), after RestoreV2 or InitEmpty.
 *
 * Only br/ver Absent consults the subtree (NeedsStoreProbe()), so a normal
 * boot reads one key here.
 */
namespace StoreStartup
{

enum class Version : uint8_t {
	Absent,     /* no br/ver key */
	Value,      /* br/ver holds one byte */
	Unreadable, /* the key exists and did not load */
	Malformed,  /* the key loaded with a length other than one byte */
};

constexpr size_t kVersionReadBytes = 2;

/* What the br/ver load found. `loaded` is the storage load's result and
 * buf/size what it read; `present` whether the key exists (checked when the
 * load failed). value is written only for Value. */
Version ReadVersion(bool loaded, const uint8_t *buf, size_t size, bool present, uint8_t &value);

enum class Action : uint8_t {
	InitEmpty,         /* write br/ver = kCurrentVersion, then start */
	RestoreV2,         /* start; the restore reads the list */
	RefuseUnreadable,  /* log, fail Init(), write nothing */
	RefuseUnsupported, /* log, fail Init(), write nothing */
};

/* The table above. `otherKeys`: some key other than br/ver exists under br/.
 * Ignored unless version is Absent. */
Action Classify(Version version, uint8_t value, bool otherKeys);

/* True when Classify() needs the br/ subtree scan. */
inline bool NeedsStoreProbe(Version version)
{
	return version == Version::Absent;
}

} /* namespace StoreStartup */

/*
 * NO FABRIC, NO BRIDGE STORE (review 2026-12-08, owner decision). A bridge
 * that belongs to no Matter fabric must not restore, or let a commissioner
 * read, endpoint records written for an earlier fabric: their labels name
 * sensors that may no longer be there. So br/ is cleared in two places, and
 * the ANT+ pairings (radiant/bind/...) are kept in both:
 *
 *   - AT LAST-FABRIC REMOVAL, synchronously, from BridgeStorageManager's own
 *     FabricTable::Delegate::OnFabricRemoved() when FabricCount() reaches 0.
 *     That is the same condition NCS's AppFabricTableDelegate uses to close
 *     the commissioning window and schedule the erase-and-reboot
 *     (CONFIG_CHIP_LAST_FABRIC_REMOVED_ERASE_AND_REBOOT), so the ~1 s before
 *     the reboot holds no stale records IN STORAGE. The live endpoints stay
 *     in RAM until the reboot, and the store stops writing br/ so they cannot
 *     write a list back. NCS reboots only if the table is still empty when
 *     its timer fires, so the bridge arms its own reboot a little later: a
 *     fabric added inside the delay cannot leave the store sealed. The same
 *     callback also fires when a fail-safe expires after AddNOC on a fresh
 *     bridge (FabricTable::Delete() notifies whatever was deleted); clearing
 *     an empty br/ then is harmless, and NCS reboots alike.
 *   - AT EVERY BOOT WITH AN EMPTY FABRIC TABLE, in BridgeStorageManager::Init()
 *     before the store version is checked or anything is restored. PostServerInit()
 *     runs inside DoInitChipServer(), one work item on the CHIP event loop,
 *     and every BLE write or UDP datagram reaches CHIP as a later event on
 *     that same loop, so no PASE exchange can be served before the clear
 *     has finished, although Server::Init() has already opened the window.
 *
 * A FAILED CLEAR IS STICKY. Either clear that fails writes br_refuse, a key
 * outside br/ (and outside radiant/bind/...). While it is there EVERY boot,
 * with fabrics or without, retries the clear and refuses the restore until a
 * clear is verified; only then is br_refuse deleted. Without it a bridge that
 * failed its clear, was commissioned and rebooted would restore the old
 * records to the new fabric. If the br_refuse write itself fails that is
 * logged and nothing more can be done: the residual is a store that refuses
 * deletes AND writes, and is recommissioned before any boot clears it.
 *
 * The clear is confirmed by probing br/ again: settings_load_subtree_direct()
 * returns 0 whatever its callbacks did, so a key that is still there after the
 * clear is a failure (`residue`), the same as the clear reporting one. That
 * subtree scan cannot see an iteration the backend failed (the load ignores
 * csi_load's result), so the probe also asks settings_get_val_len() - ZMS's
 * direct lookup, not the scan - for the fixed keys br/ver, br/brd_cnt,
 * br/brd_ids, br/brd_ep_hw and br/brd_ep_mk. A record br/brd/<n> left behind
 * by a failed iteration beside none of those is not seen.
 *
 *   fabrics  br_refuse  clear   residue  Outcome  br_refuse afterwards
 *   > 0      absent     -       -        Keep     absent (br/ untouched)
 *   0        any        ok      none     Cleared  deleted if it was there
 *   any      present    ok      none     Cleared  deleted
 *   0        any        failed  any      Refuse   written if it was not there
 *   any      present    failed  any      Refuse   kept
 *   (residue found counts as failed)
 *
 * Refuse leaves what StoreStartup's refusal leaves (above): commissioning,
 * root, aggregator and endpoint 2 keep working, no bridged endpoint is
 * restored or created, so the records stay unreadable over Matter.
 *
 * Reading br_refuse and br_reset: settings_get_val_len() on ZMS returns 0
 * for a missing key and for a read error alike, so a read error reads as
 * "absent" for both. LegacyMarker::Unknown (a negative length) is kept for
 * backends that report one; it is not expected on ZMS.
 *
 * br_reset, the pending-reset key older firmware wrote outside br/ on CHIP's
 * kFactoryReset event, plays no part any more. A boot with no fabric deletes
 * it if it is there (`retireMarker`); a failure to delete it is only logged,
 * because nothing reads it now. With fabrics present it is left alone.
 *
 * Accepted consequences: an uncommissioned bridge rebuilds its endpoints and
 * endpoint ids at every boot, and a fabric table that fails to load and reads
 * as empty also clears br/.
 */
namespace NoFabricClear
{

enum class Outcome : uint8_t {
	Keep,    /* fabrics remain, no br_refuse: br/ untouched */
	Cleared, /* br/ cleared and probed empty */
	Refuse,  /* br/ had to be cleared and was not: Init() fails */
};

/* What settings_get_val_len("br_reset") said: < 0 an error (not expected on
 * ZMS, see above), 0 no key, > 0 the key is there. */
enum class LegacyMarker : uint8_t {
	Absent,
	Present,
	Unknown, /* the read reported an error */
};

LegacyMarker ReadLegacyMarker(long valueLength);

/* True when the clear has to run at all. refusalPending: br_refuse is there. */
inline bool NeedsClear(size_t fabricCount, bool refusalPending)
{
	return fabricCount == 0 || refusalPending;
}

struct Decision {
	Outcome outcome;
	bool retireMarker;  /* delete br_reset (best effort) */
	bool writeRefusal;  /* write br_refuse: a clear that was needed failed */
	bool deleteRefusal; /* delete br_refuse: a clear was verified */
};

/* The table above. clearOk and residue are ignored when no clear was needed
 * (nothing ran); marker only decides retireMarker. */
Decision Classify(size_t fabricCount, bool refusalPending, LegacyMarker marker, bool clearOk, bool residue);

} /* namespace NoFabricClear */
} /* namespace RadiantMatter */
