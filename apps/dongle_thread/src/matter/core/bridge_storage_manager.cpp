/*
 * Copyright (c) 2023 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include "bridge_storage_manager.h"
#include "bridge_manager.h"
/* RadiANT: the bounds-checked record decoder (security review 2026-11-20 item 2). */
#include "bridge_storage_codec.h"

#include <app/server/Server.h>
#include <platform/CHIPDeviceLayer.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/reboot.h>

LOG_MODULE_DECLARE(app, CONFIG_CHIP_APP_LOG_LEVEL);

/* RadiANT (review 2026-12-08): the last-fabric clear below relies on the reboot
 * that follows it. ERASE_ONLY or PAIRING_START would keep the live endpoints in
 * RAM - labels for sensors an earlier fabric saw - in front of the next
 * commissioner, with the store sealed (bridge_storage_codec.h, NoFabricClear). */
#if !defined(CONFIG_CHIP_LAST_FABRIC_REMOVED_ERASE_AND_REBOOT)
#error "The Matter bridge needs CONFIG_CHIP_LAST_FABRIC_REMOVED_ERASE_AND_REBOOT (NoFabricClear)"
#endif

namespace
{
/* RadiANT: the pending-reset key older firmware wrote outside br/. Nothing
 * reads it now; a boot with no fabric deletes it (NoFabricClear). */
constexpr char kLegacyResetPendingKey[] = "br_reset";

/* RadiANT: a clear that was needed failed (NoFabricClear: a failed clear is
 * sticky). Outside br/, so the clear does not take it with it, and outside
 * radiant/bind/. One byte, 1. */
constexpr char kRefusalKey[] = "br_refuse";

/* RadiANT: if NCS's erase-and-reboot has not rebooted by then (a fabric was
 * added inside its delay, so its timer found the table non-empty), reboot
 * anyway: the store is sealed and the live endpoints are an earlier fabric's. */
constexpr uint32_t kSealRebootMs = CONFIG_CHIP_LAST_FABRIC_REMOVED_ACTION_DELAY + 10000;

void SealRebootOnChipThread(intptr_t)
{
	LOG_WRN("Last Matter fabric removed and no reboot followed: rebooting to lift the bridge store seal");
	sys_reboot(SYS_REBOOT_COLD);
}

void SealRebootHandler(k_work *)
{
	/* On the CHIP thread, so no CHIP KVS write is cut in half. */
	if (chip::DeviceLayer::PlatformMgr().ScheduleWork(SealRebootOnChipThread) != CHIP_NO_ERROR) {
		sys_reboot(SYS_REBOOT_COLD);
	}
}

K_WORK_DELAYABLE_DEFINE(sSealReboot, SealRebootHandler);

/* RadiANT: clears br/ the moment the fabric table empties. Same condition as
 * NCS's AppFabricTableDelegate (fabric_table_delegate.h), which closes the
 * commissioning window and schedules the erase-and-reboot; FabricTable::Delete()
 * calls OnFabricRemoved() after the fabric is gone from storage and from the
 * count. It also does so when a fail-safe expires after AddNOC on a fresh
 * bridge (whatever fabric was deleted, the delegates hear it): the clear then
 * finds an empty or freshly rebuilt br/, which is harmless, and NCS reboots
 * on the same condition. Runs on the CHIP thread. */
class LastFabricDelegate : public chip::FabricTable::Delegate {
public:
	void OnFabricRemoved(const chip::FabricTable &fabricTable, chip::FabricIndex fabricIndex) override
	{
		ARG_UNUSED(fabricIndex);
		if (fabricTable.FabricCount() == 0) {
			Nrf::BridgeStorageManager::Instance().ClearAtLastFabricRemoval();
		}
	}
};

LastFabricDelegate sLastFabricDelegate;

template <class T> bool LoadDataToObject(Nrf::PersistentStorageNode *node, T &data)
{
	size_t readSize = 0;
	const Nrf::PSErrorCode status = Nrf::GetPersistentStorage().NonSecureLoad(node, &data, sizeof(T), readSize);

	return status == Nrf::PSErrorCode::Success ? sizeof(T) == readSize : false;
}

Nrf::PersistentStorageNode CreateIndexNode(uint8_t bridgedDeviceIndex, Nrf::PersistentStorageNode *parent)
{
	char index[Nrf::BridgeStorageManager::kMaxIndexLength + 1] = { 0 };

	snprintf(index, sizeof(index), "%d", bridgedDeviceIndex);

	return Nrf::PersistentStorageNode(index, strnlen(index,sizeof(index)), parent);
}

/* RadiANT: settings_load_subtree_direct() callback for BridgeSubtreeHasKeys():
 * any entry found under the subtree, the subtree's own key included. */
int AnyKeyCallback(const char *name, size_t len, settings_read_cb readCb, void *cbArg, void *param)
{
	ARG_UNUSED(name);
	ARG_UNUSED(len);
	ARG_UNUSED(readCb);
	ARG_UNUSED(cbArg);
	*static_cast<bool *>(param) = true;
	return 1; /* one is enough: stop */
}

} /* namespace */

namespace Nrf
{

template <> bool BridgeStorageManager::LoadBridgedDevice(BridgedDeviceV2 &device, uint8_t index)
{
	Nrf::PersistentStorageNode id = CreateIndexNode(index, &mBridgedDevice);
	size_t readSize = 0;
	uint8_t buffer[sizeof(BridgedDeviceV2) + kMaxUserDataSize];

	if (Nrf::GetPersistentStorage().NonSecureLoad(&id, buffer, sizeof(BridgedDeviceV2) + kMaxUserDataSize,
						      readSize) != PSErrorCode::Success) {
		return false;
	}

	/* RadiANT: upstream checked each stored length against the bytes read but
	 * not against mUniqueID/mNodeLabel, so a corrupted record overran the
	 * caller's stack struct at boot. bridge_storage_codec.h has the rules. */
	return RadiantMatter::StorageCodec::DecodeBridgedDeviceV2(buffer, readSize, device);
}

bool BridgeStorageManager::Init()
{
	const PSErrorCode status = Nrf::GetPersistentStorage().NonSecureInit(&mBridge);

	/* RadiANT: after NonSecureInit(), which sets the root node the clear
	 * deletes under, and whether or not this Init() succeeds: a refused store
	 * is still cleared when the last fabric goes. AddFabricDelegate() fails
	 * only for nullptr and ignores a second registration, so its result is
	 * not checked. */
	(void)chip::Server::GetInstance().GetFabricTable().AddFabricDelegate(&sLastFabricDelegate);

	if (status != PSErrorCode::Success) {
		return false;
	}

	/* RadiANT: no fabric, no bridge store, and a failed clear stays refused
	 * (bridge_storage_codec.h, NoFabricClear). Before the version check, the
	 * bench poke and any restore; on the CHIP thread inside
	 * DoInitChipServer(), so no PASE exchange is served until it has
	 * finished. */
	if (!ClearIfNeeded()) {
		return false;
	}

	/* RadiANT: check the store's version; nothing is converted. */
	if (!CheckStoreVersion()) {
		return false;
	}

#if defined(CONFIG_ANT_DONGLE_MATTER_BENCH_EP_HW_POKE) && CONFIG_ANT_DONGLE_MATTER_BENCH_EP_HW_POKE >= 0
	/* RadiANT: bench_ep_hw.conf only (TODO.md, Matter endpoint ids check 3).
	 * Overwrites the high-water mark before BridgeManager reads it: 0 writes
	 * one byte (a malformed mark, which must read as Unreadable), any other
	 * value writes that value as a valid mark. Every boot, so the image is the
	 * fault. The release check refuses the symbol in a shipping row.
	 * After CheckStoreVersion(): before it, on an empty store, the poke would
	 * be the br/ key that makes the store read as damaged (StoreStartup), and
	 * a refused store is left untouched, poke included. BridgeManager reads
	 * the mark only after Init() returns, so the poke still comes first. */
	{
		const uint16_t poke = CONFIG_ANT_DONGLE_MATTER_BENCH_EP_HW_POKE;
		uint8_t buffer[RadiantMatter::EndpointHighWater::kSize] = { 0 };
		size_t length = 1;

		if (poke != 0) {
			RadiantMatter::EndpointHighWater::Encode(poke, buffer);
			length = sizeof(buffer);
		}
		const bool stored = Nrf::GetPersistentStorage().NonSecureStore(&mEndpointHighWater, buffer, length) ==
				    PSErrorCode::Success;
		LOG_WRN("BENCH: br/brd_ep_hw overwritten with %s %u: %s", poke == 0 ? "1-byte" : "valid", static_cast<unsigned int>(poke),
			stored ? "stored" : "store FAILED");
	}
#endif

	return true;
}

/* RadiANT: the subtree scan, then settings_get_val_len() on the fixed keys -
 * on ZMS a direct lookup, which still sees a key when the scan's iteration
 * failed (settings_load_subtree_direct() drops csi_load's result). A record
 * br/brd/<n> beside none of the fixed keys is the blind spot left. A key
 * name that cannot be built counts as present. */
bool BridgeStorageManager::BridgeStoreHasKeys()
{
	if (BridgeSubtreeHasKeys()) {
		return true;
	}

	Nrf::PersistentStorageNode *const fixed[] = { &mVersion, &mBridgedDevicesCount, &mBridgedDevicesIndexes,
						      &mEndpointHighWater, &mEndpointHighWaterMarker };

	for (Nrf::PersistentStorageNode *node : fixed) {
		char key[Nrf::PersistentStorageNode::kMaxKeyNameLength];

		if (!node->GetKey(key) || settings_get_val_len(key) != 0) {
			return true;
		}
	}
	return false;
}

/* RadiANT: delete every key under br/ and look again. The ANT+ pairings
 * (radiant/bind/...) and CHIP's own keys are outside br/ and stay. */
bool BridgeStorageManager::ClearBridgeSubtree(bool &residue)
{
	residue = false;
	if (Nrf::GetPersistentStorage().NonSecureFactoryReset() != PSErrorCode::Success) {
		return false;
	}
	/* settings_load_subtree_direct() returns 0 whatever its callbacks did:
	 * a key still there is the proof the clear did not take. */
	residue = BridgeStoreHasKeys();
	return true;
}

/* RadiANT: br_refuse, written or deleted as Classify() says. */
void BridgeStorageManager::ApplyRefusal(const RadiantMatter::NoFabricClear::Decision &decision)
{
	if (decision.writeRefusal) {
		const uint8_t one = 1;
		const int err = settings_save_one(kRefusalKey, &one, sizeof(one));

		if (err != 0) {
			/* The residual NoFabricClear names: nothing else can hold
			 * the refusal if the store will not write. */
			LOG_ERR("Could not record the bridge store refusal (br_refuse): %d; a boot with fabrics may "
				"restore it",
				err);
		} else {
			LOG_WRN("Bridge store refusal recorded (br_refuse): every boot retries the clear and restores "
				"nothing until it succeeds");
		}
	}
	if (decision.deleteRefusal) {
		const int err = settings_delete(kRefusalKey);

		if (err != 0) {
			LOG_WRN("Could not delete br_refuse after a verified clear: %d; the next boot clears again", err);
		} else {
			LOG_INF("Bridge store refusal lifted (br_refuse deleted) after a verified clear");
		}
	}
}

bool BridgeStorageManager::ClearIfNeeded()
{
	using namespace RadiantMatter::NoFabricClear;

	const size_t fabrics = chip::Server::GetInstance().GetFabricTable().FabricCount();
	/* 0 for a missing key and, on ZMS, for a read error too (NoFabricClear). */
	const bool refusalPending = settings_get_val_len(kRefusalKey) > 0;

	if (!NeedsClear(fabrics, refusalPending)) {
		return true; /* Keep: fabrics remain, nothing refused, br/ stays */
	}

	/* An empty br/ is not cleared again. One that holds only br/ver (an
	 * uncommissioned bridge that heard no sensor last boot) is: a delete and
	 * CheckStoreVersion()'s rewrite per boot. A probe that cannot look says
	 * "not empty", so the clear runs and fails. */
	const bool hadKeys = BridgeStoreHasKeys();
	bool clearOk = true;
	bool residue = false;

#if defined(CONFIG_ANT_DONGLE_MATTER_TEST_BR_CLEAR_FAULT) && CONFIG_ANT_DONGLE_MATTER_TEST_BR_CLEAR_FAULT >= 2
	/* bench_br_clear_fault.conf at 2 (Kconfig ANT_DONGLE_MATTER_TEST_BR_CLEAR_FAULT). */
	LOG_WRN("BENCH: br/ clear at boot skipped (TEST_BR_CLEAR_FAULT=%d): reporting it failed",
		CONFIG_ANT_DONGLE_MATTER_TEST_BR_CLEAR_FAULT);
	clearOk = false;
#else
	if (hadKeys) {
		clearOk = ClearBridgeSubtree(residue);
	}
#endif

	const long markerLength = static_cast<long>(settings_get_val_len(kLegacyResetPendingKey));
	const LegacyMarker marker = ReadLegacyMarker(markerLength);
	const Decision decision = Classify(fabrics, refusalPending, marker, clearOk, residue);

	if (decision.retireMarker) {
		const int err = settings_delete(kLegacyResetPendingKey);

		if (err != 0 || marker == LegacyMarker::Unknown) {
			LOG_WRN("br_reset from older firmware: read %ld, delete %d (unused now, ignored)", markerLength, err);
		} else {
			LOG_INF("br_reset from older firmware deleted");
		}
	}
	ApplyRefusal(decision);

	const char *const why = fabrics == 0 ? "No Matter fabric at boot" : "Bridge store refused earlier";

	switch (decision.outcome) {
	case Outcome::Cleared:
		LOG_INF("%s: bridge store %s; ANT+ pairings kept", why, hadKeys ? "cleared" : "already empty");
		return true;
	case Outcome::Refuse:
	default:
		LOG_ERR("%s: bridge store NOT cleared (%s): bridged endpoints off", why,
			clearOk ? "keys left under br/" : "clear failed");
		return false;
	case Outcome::Keep:
		return true; /* not reached: NeedsClear() was true */
	}
}

void BridgeStorageManager::ClearAtLastFabricRemoval()
{
	using namespace RadiantMatter::NoFabricClear;

	/* Whatever the clear does: the reboot NCS has scheduled is a second away,
	 * and nothing the live endpoints write before it may land in br/. NCS
	 * reboots only if the table is still empty when its timer fires, so a
	 * reboot of our own follows if it has not (kSealRebootMs). */
	mSealed = true;
	(void)k_work_reschedule(&sSealReboot, K_MSEC(kSealRebootMs));

	bool clearOk = false;
	bool residue = false;

#if defined(CONFIG_ANT_DONGLE_MATTER_TEST_BR_CLEAR_FAULT) && CONFIG_ANT_DONGLE_MATTER_TEST_BR_CLEAR_FAULT >= 1
	/* bench_br_clear_fault.conf (Kconfig ANT_DONGLE_MATTER_TEST_BR_CLEAR_FAULT). */
	LOG_WRN("BENCH: br/ clear at last-fabric removal skipped (TEST_BR_CLEAR_FAULT=%d): reporting it failed",
		CONFIG_ANT_DONGLE_MATTER_TEST_BR_CLEAR_FAULT);
#else
	clearOk = ClearBridgeSubtree(residue);
#endif

	const bool refusalPending = settings_get_val_len(kRefusalKey) > 0;
	const Decision decision = Classify(0, refusalPending, LegacyMarker::Absent, clearOk, residue);

	ApplyRefusal(decision);
	if (decision.outcome == Outcome::Cleared) {
		LOG_INF("Last Matter fabric removed: bridge store cleared, no bridge store writes until reboot; ANT+ "
			"pairings kept");
	} else {
		LOG_ERR("Last Matter fabric removed: bridge store NOT cleared (%s); every boot retries before restoring",
			clearOk ? "keys left under br/" : "clear failed");
	}
}

/* RadiANT: false once ClearAtLastFabricRemoval() has run (logged once). */
bool BridgeStorageManager::Writable()
{
	if (!mSealed) {
		return true;
	}
	if (!mSealedLogged) {
		mSealedLogged = true;
		LOG_WRN("Bridge store write refused: last Matter fabric removed, reboot pending");
	}
	return false;
}

/* RadiANT: no store is ever converted. bridge_storage_codec.h StoreStartup has
 * the rules: only a truly empty store gets br/ver written, version 2 starts, and
 * every other store is left exactly as it is while the bridge stays down. */
bool BridgeStorageManager::CheckStoreVersion()
{
	using RadiantMatter::StoreStartup::Action;
	using RadiantMatter::StoreStartup::Version;

	uint8_t buffer[RadiantMatter::StoreStartup::kVersionReadBytes] = { 0 };
	size_t readSize = 0;
	const bool loaded =
		Nrf::GetPersistentStorage().NonSecureLoad(&mVersion, buffer, sizeof(buffer), readSize) == PSErrorCode::Success;
	const bool present = loaded || Nrf::GetPersistentStorage().NonSecureHasEntry(&mVersion) == PSErrorCode::Success;
	uint8_t value = 0;
	const Version version = RadiantMatter::StoreStartup::ReadVersion(loaded, buffer, readSize, present, value);
	const bool otherKeys = RadiantMatter::StoreStartup::NeedsStoreProbe(version) && BridgeStoreHasKeys();

	switch (RadiantMatter::StoreStartup::Classify(version, value, otherKeys)) {
	case Action::RestoreV2:
		return true;
	case Action::InitEmpty: {
		const uint8_t current = kCurrentVersion;

		if (Nrf::GetPersistentStorage().NonSecureStore(&mVersion, &current, sizeof(current)) !=
		    PSErrorCode::Success) {
			LOG_ERR("Could not write the Matter bridge store version");
			return false;
		}
		return true;
	}
	case Action::RefuseUnsupported:
		LOG_ERR("Matter bridge store is version %u, this build reads only %u: bridged endpoints off, store "
			"left untouched (clear it: Matter factory reset, or hold sw0 for the full wipe)",
			value, kCurrentVersion);
		return false;
	case Action::RefuseUnreadable:
	default:
		LOG_ERR("Matter bridge store version %s: bridged endpoints off, store left untouched (clear it: "
			"Matter factory reset, or hold sw0 for the full wipe)",
			version == Version::Absent ? "missing beside stored data" :
			version == Version::Malformed ? "malformed" : "unreadable");
		return false;
	}
}

/* RadiANT: any key under br/ - one settings pass, whatever the slot (see
 * StoreStartup in bridge_storage_codec.h). */
bool BridgeStorageManager::BridgeSubtreeHasKeys()
{
	char key[Nrf::PersistentStorageNode::kMaxKeyNameLength];
	bool found = false;

	if (!mBridge.GetKey(key)) {
		/* Cannot look: not empty, so nothing is written. */
		return true;
	}
	(void)settings_load_subtree_direct(key, AnyKeyCallback, &found);
	return found;
}

bool BridgeStorageManager::StoreBridgedDevicesCount(uint8_t count)
{
	if (!Writable()) {
		return false;
	}
	const PSErrorCode status =
		Nrf::GetPersistentStorage().NonSecureStore(&mBridgedDevicesCount, &count, sizeof(count));

	return status == PSErrorCode::Success;
}

bool BridgeStorageManager::LoadBridgedDevicesCount(uint8_t &count)
{
	return LoadDataToObject(&mBridgedDevicesCount, count);
}

bool BridgeStorageManager::StoreBridgedDevicesIndexes(uint8_t *indexes, uint8_t count)
{
	if (!Writable()) {
		return false;
	}
	if (!indexes) {
		return false;
	}

	const PSErrorCode status = Nrf::GetPersistentStorage().NonSecureStore(&mBridgedDevicesIndexes, indexes, count);

	return status == PSErrorCode::Success;
}

bool BridgeStorageManager::LoadBridgedDevicesIndexes(uint8_t *indexes, uint8_t maxCount, size_t &count)
{
	if (!indexes) {
		return false;
	}

	const PSErrorCode status =
		Nrf::GetPersistentStorage().NonSecureLoad(&mBridgedDevicesIndexes, indexes, maxCount, count);

	return status == PSErrorCode::Success;
}

/* RadiANT (review 2026-12-05, round 3): br/brd_ids is the list and the count is
 * not consulted - a count write that failed after the ids landed must not hide
 * them (StoredIndexes::Classify() has the rules). A failed load asks HasEntry()
 * whether the key is there, as LoadEndpointHighWater() does, so a read error is
 * not taken for a fresh store. A count that disagrees is only logged. */
RadiantMatter::StoredIndexes::ListLoad BridgeStorageManager::LoadBridgedDevicesList(uint8_t *indexes, uint8_t maxCount,
										     size_t &count)
{
	count = 0;
	const bool idsLoaded = LoadBridgedDevicesIndexes(indexes, maxCount, count);
	const bool idsPresent =
		idsLoaded || Nrf::GetPersistentStorage().NonSecureHasEntry(&mBridgedDevicesIndexes) == PSErrorCode::Success;

	if (!idsLoaded) {
		count = 0;
	}

	const RadiantMatter::StoredIndexes::ListLoad load =
		RadiantMatter::StoredIndexes::Classify(idsLoaded, idsPresent, count);
	uint8_t storedCount = 0;

	if (load == RadiantMatter::StoredIndexes::ListLoad::Loaded && LoadBridgedDevicesCount(storedCount) &&
	    storedCount != count) {
		LOG_WRN("Bridged devices count %u disagrees with the stored list (%u entries); using the list",
			storedCount, static_cast<unsigned int>(count));
	}
	return load;
}

bool BridgeStorageManager::StoreBridgedDevice(BridgedDevice &device, uint8_t index)
{
	if (!Writable()) {
		return false;
	}
	uint8_t buffer[sizeof(BridgedDevice) + kMaxUserDataSize];
	uint16_t counter = 0;
	Nrf::PersistentStorageNode id = CreateIndexNode(index, &mBridgedDevice);

	/* RadiANT: refuse a record the loader would refuse. Without this an
	 * oversized length also overran mUniqueID/mNodeLabel as a memcpy source. */
	if (!RadiantMatter::StorageCodec::StorableBridgedDeviceV2(device)) {
		return false;
	}

	/* Serialize data structure and insert it into buffer. */
	memcpy(buffer, &device.mEndpointId, sizeof(device.mEndpointId));
	counter += sizeof(device.mEndpointId);
	memcpy(buffer + counter, &device.mDeviceType, sizeof(device.mDeviceType));
	counter += sizeof(device.mDeviceType);
	memcpy(buffer + counter, &device.mUniqueIDLength, sizeof(device.mUniqueIDLength));
	counter += sizeof(device.mUniqueIDLength);
	memcpy(buffer + counter, device.mUniqueID, device.mUniqueIDLength);
	counter += device.mUniqueIDLength;
	memcpy(buffer + counter, &device.mNodeLabelLength, sizeof(device.mNodeLabelLength));
	counter += sizeof(device.mNodeLabelLength);
	memcpy(buffer + counter, device.mNodeLabel, device.mNodeLabelLength);
	counter += device.mNodeLabelLength;

	/* Check if there are any user data to save. mUserData can be nullptr if not needed. */
	if (device.mUserData && device.mUserDataSize > 0) {
		if (device.mUserDataSize > kMaxUserDataSize) {
			return false;
		}

		memcpy(buffer + counter, &device.mUserDataSize, sizeof(device.mUserDataSize));
		counter += sizeof(device.mUserDataSize);
		memcpy(buffer + counter, device.mUserData, device.mUserDataSize);
		counter += device.mUserDataSize;
	}

	const PSErrorCode status = Nrf::GetPersistentStorage().NonSecureStore(&id, buffer, counter);

	return status == PSErrorCode::Success;
}

/* RadiANT (review 2026-12-05, round 4): for StoredIndexes::Probe(). */
bool BridgeStorageManager::HasBridgedDevice(uint8_t index)
{
	Nrf::PersistentStorageNode id = CreateIndexNode(index, &mBridgedDevice);

	return Nrf::GetPersistentStorage().NonSecureHasEntry(&id) == PSErrorCode::Success;
}

bool BridgeStorageManager::RemoveBridgedDevice(uint8_t index)
{
	if (!Writable()) {
		return false;
	}
	Nrf::PersistentStorageNode id = CreateIndexNode(index, &mBridgedDevice);
	const PSErrorCode status = Nrf::GetPersistentStorage().NonSecureRemove(&id);

	return status == PSErrorCode::Success;
}

/* RadiANT: the endpoint high-water mark (security review 2026-11-20 item B). */
bool BridgeStorageManager::StoreEndpointHighWater(uint16_t next)
{
	if (!Writable()) {
		return false;
	}
	uint8_t buffer[RadiantMatter::EndpointHighWater::kSize];

	RadiantMatter::EndpointHighWater::Encode(next, buffer);

	if (Nrf::GetPersistentStorage().NonSecureStore(&mEndpointHighWater, buffer, sizeof(buffer)) !=
	    PSErrorCode::Success) {
		return false;
	}
	/* RadiANT (security review 2026-11-22): the marker only ever follows a
	 * mark that is in storage. */
	if (RadiantMatter::EndpointHighWater::NeedsMarker(true, mEndpointHighWaterMarked)) {
		StoreEndpointHighWaterMarker();
	}
	return true;
}

bool BridgeStorageManager::EndpointHighWaterMarkerPresent()
{
	uint8_t marker = 0;
	size_t readSize = 0;

	/* Present-but-unloadable counts as present: the key is there, so the
	 * mark was stored once. */
	return Nrf::GetPersistentStorage().NonSecureLoad(&mEndpointHighWaterMarker, &marker, sizeof(marker),
							 readSize) == PSErrorCode::Success ||
	       Nrf::GetPersistentStorage().NonSecureHasEntry(&mEndpointHighWaterMarker) == PSErrorCode::Success;
}

void BridgeStorageManager::StoreEndpointHighWaterMarker()
{
	if (!Writable()) {
		return;
	}
	const uint8_t marker = RadiantMatter::StorageLayout::kEndpointHighWaterMarkerValue;

	if (Nrf::GetPersistentStorage().NonSecureStore(&mEndpointHighWaterMarker, &marker, sizeof(marker)) ==
	    PSErrorCode::Success) {
		mEndpointHighWaterMarked = true;
	}
}

RadiantMatter::EndpointHighWater::MarkLoad BridgeStorageManager::LoadEndpointHighWater(uint16_t &next)
{
	/* One byte over, so an oversized value reads as malformed, not truncated. */
	uint8_t buffer[RadiantMatter::EndpointHighWater::kSize + 1];
	size_t readSize = 0;

	const bool loaded = Nrf::GetPersistentStorage().NonSecureLoad(&mEndpointHighWater, buffer, sizeof(buffer),
								      readSize) == PSErrorCode::Success;
	/* RadiANT (security review 2026-11-21): NonSecureLoad() fails alike for
	 * a missing key, a read error, an oversized value and the backend's
	 * empty-value marker, so a failed load asks HasEntry() whether the key
	 * is there. That separates a key that is present but unreadable from a
	 * missing one, and nothing more: HasEntry() iterates the same backend,
	 * and Zephyr's ZMS settings loader (settings_zms.c, settings_zms_load())
	 * deletes an entry whose name or value it cannot read
	 * without reporting it, so a fault that HIDES the key reads as missing
	 * here too (security review 2026-11-22). The format marker below is what
	 * tells that loss from a store written before the key. */
	const bool present =
		loaded || Nrf::GetPersistentStorage().NonSecureHasEntry(&mEndpointHighWater) == PSErrorCode::Success;

	mEndpointHighWaterMarked = EndpointHighWaterMarkerPresent();

	const RadiantMatter::EndpointHighWater::MarkLoad load =
		RadiantMatter::EndpointHighWater::Classify(loaded, buffer, readSize, present, mEndpointHighWaterMarked, next);

	/* A store from before the marker, whose mark loads: mark it now, so the
	 * next loss is caught rather than taken for a legacy store. */
	if (RadiantMatter::EndpointHighWater::NeedsMarker(load == RadiantMatter::EndpointHighWater::MarkLoad::Valid,
							   mEndpointHighWaterMarked)) {
		StoreEndpointHighWaterMarker();
	}
	return load;
}

} /* namespace Nrf */
