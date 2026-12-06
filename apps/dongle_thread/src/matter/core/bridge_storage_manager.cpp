/*
 * Copyright (c) 2023 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include "bridge_storage_manager.h"
#include "bridge_manager.h"
/* RadiANT: the bounds-checked record decoder (security review 2026-11-20 item 2). */
#include "bridge_storage_codec.h"
#include "platform/ConfigurationManager.h"

#include <app/server/Server.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

LOG_MODULE_DECLARE(app, CONFIG_CHIP_APP_LOG_LEVEL);

namespace
{
/* RadiANT: outside br/ so an interrupted subtree delete can be retried. */
constexpr char kFactoryResetPendingKey[] = "br_reset";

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

#ifdef CONFIG_BRIDGE_MIGRATE_VERSION_1
template <> bool BridgeStorageManager::LoadBridgedDevice(BridgedDeviceV1 &device, uint8_t index)
{
	Nrf::PersistentStorageNode id = CreateIndexNode(index, &mBridgedDevice);
	size_t readSize = 0;
	uint8_t buffer[sizeof(BridgedDeviceV1) + kMaxUserDataSize];

	if (Nrf::GetPersistentStorage().NonSecureLoad(&id, buffer, sizeof(BridgedDeviceV1) + kMaxUserDataSize,
						      readSize) != PSErrorCode::Success) {
		return false;
	}

	/* RadiANT: the same destination bound as version 2's (see there). */
	return RadiantMatter::StorageCodec::DecodeBridgedDeviceV1(buffer, readSize, device);
}
#endif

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

	if (status != PSErrorCode::Success) {
		return false;
	}

	/* RadiANT: CHIP posts kFactoryReset before deleting fabrics. Wait until
	 * boot has loaded an empty fabric table before allowing endpoint reuse.
	 * This runs before the high-water mark or any bridged devices are read. */
	if (chip::Server::GetInstance().GetFabricTable().FabricCount() == 0) {
		const ssize_t pending = settings_get_val_len(kFactoryResetPendingKey);
		if (pending < 0) {
			LOG_ERR("Could not check pending Matter bridge reset: %zd", pending);
			return false;
		}
		if (pending > 0 && !FactoryReset()) {
			return false;
		}
	}

#if defined(CONFIG_ANT_DONGLE_MATTER_BENCH_EP_HW_POKE) && CONFIG_ANT_DONGLE_MATTER_BENCH_EP_HW_POKE >= 0
	/* RadiANT: bench_ep_hw.conf only (TODO.md, Matter endpoint ids check 3).
	 * Overwrites the high-water mark before BridgeManager reads it: 0 writes
	 * one byte (a malformed mark, which must read as Unreadable), any other
	 * value writes that value as a valid mark. Every boot, so the image is the
	 * fault. The release check refuses the symbol in a shipping row. */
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

	/* RadiANT: check the store's version; nothing is converted. */
	return CheckStoreVersion();
}

void BridgeStorageManager::MarkFactoryResetPending()
{
	/* RadiANT: keep the request through the CHIP reboot. */
	const uint8_t pending = 1;
	const int err = settings_save_one(kFactoryResetPendingKey, &pending, sizeof(pending));
	if (err != 0) {
		LOG_ERR("Could not record pending Matter bridge reset: %d", err);
	}
}

bool BridgeStorageManager::FactoryReset()
{
	/* RadiANT: keep the request until the bridge subtree has been cleared. */
	if (Nrf::GetPersistentStorage().NonSecureFactoryReset() != PSErrorCode::Success) {
		LOG_ERR("Could not clear Matter bridge settings");
		return false;
	}

	const int err = settings_delete(kFactoryResetPendingKey);
	if (err != 0) {
		LOG_ERR("Could not retire pending Matter bridge reset: %d", err);
		return false;
	}
	LOG_INF("Matter bridge settings cleared by factory reset");
	return true;
}

#ifdef CONFIG_BRIDGE_MIGRATE_PRE_2_7_0
bool BridgeStorageManager::MigrateDataOldScheme(uint8_t bridgedDeviceIndex)
{
	BridgedDevice device;
	if (!LoadBridgedDeviceEndpointId(device.mEndpointId, bridgedDeviceIndex)) {
		return false;
	}

	/* Ignore an error, as node label is optional, so it may not be found. */
	/* RadiANT: one byte short of the array, so the label keeps its NUL and
	 * StoreBridgedDevice() below accepts its length. */
	if (!LoadBridgedDeviceNodeLabel(device.mNodeLabel, sizeof(device.mNodeLabel) - 1, device.mNodeLabelLength,
					bridgedDeviceIndex)) {
		device.mNodeLabelLength = 0;
	}

	if (!LoadBridgedDeviceType(device.mDeviceType, bridgedDeviceIndex)) {
		return false;
	}

#ifdef CONFIG_BRIDGED_DEVICE_BT
	bt_addr_le_t btAddr;

	if (!LoadBtAddress(btAddr, bridgedDeviceIndex)) {
		return false;
	}

	/* Insert Bluetooth LE address as a part of implementation specific user data. */
	device.mUserDataSize = sizeof(btAddr);
	device.mUserData = reinterpret_cast<uint8_t *>(&btAddr);
#endif

	/* Generate UniqueID */
	CHIP_ERROR result =
		chip::DeviceLayer::ConfigurationMgrImpl().GenerateUniqueId(device.mUniqueID, sizeof(device.mUniqueID));
	if (result != CHIP_NO_ERROR) {
		return false;
	}
	device.mUniqueIDLength = strlen(device.mUniqueID);

	/* Store all information using a new scheme. */
	if (!StoreBridgedDevice(device, bridgedDeviceIndex)) {
		return false;
	}

	/* Remove all information described using an old scheme. */
	RemoveBridgedDeviceEndpointId(bridgedDeviceIndex);
	RemoveBridgedDeviceNodeLabel(bridgedDeviceIndex);
	RemoveBridgedDeviceType(bridgedDeviceIndex);

#ifdef CONFIG_BRIDGED_DEVICE_BT
	RemoveBtAddress(bridgedDeviceIndex);
#endif

	return true;
}
#endif

#ifdef CONFIG_BRIDGE_MIGRATE_VERSION_1
bool BridgeStorageManager::MigrateDataVersion1(uint8_t bridgedDeviceIndex)
{
	BridgedDeviceV1 v1;
	BridgedDevice device;

#ifdef CONFIG_BRIDGED_DEVICE_BT
	bt_addr_le_t btAddr;

	/* Insert Bluetooth LE address as a part of implementation specific user data. */
	v1.mUserDataSize = sizeof(btAddr);
	v1.mUserData = reinterpret_cast<uint8_t *>(&btAddr);
#endif

	/* Load all information from old scheme */
	if (!LoadBridgedDevice(v1, bridgedDeviceIndex)) {
		return false;
	}

	/* Copy all information to new scheme */
	device.mEndpointId = v1.mEndpointId;
	device.mDeviceType = v1.mDeviceType;
	/* RadiANT: bounded here too, although the V1 loader already enforced it. */
	if (!RadiantMatter::StorageCodec::StringFits(v1.mNodeLabelLength, sizeof(device.mNodeLabel))) {
		return false;
	}
	device.mNodeLabelLength = v1.mNodeLabelLength;
	memcpy(device.mNodeLabel, v1.mNodeLabel, v1.mNodeLabelLength);
	device.mNodeLabel[v1.mNodeLabelLength] = '\0';
	device.mUserDataSize = v1.mUserDataSize;
	device.mUserData = v1.mUserData;

	/* Generate UniqueID */
	CHIP_ERROR result =
		chip::DeviceLayer::ConfigurationMgrImpl().GenerateUniqueId(device.mUniqueID, sizeof(device.mUniqueID));
	if (result != CHIP_NO_ERROR) {
		return false;
	}
	device.mUniqueIDLength = strlen(device.mUniqueID);

	/* Store all information using new scheme */
	if (!StoreBridgedDevice(device, bridgedDeviceIndex)) {
		return false;
	}

	return true;
}
#endif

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
	const bool otherKeys = RadiantMatter::StoreStartup::NeedsStoreProbe(version) && BridgeSubtreeHasKeys();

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
		LOG_ERR("Matter bridge store is version %u, this build reads only %u: bridge not started, store left "
			"untouched (a Matter factory reset clears it)",
			value, kCurrentVersion);
		return false;
	case Action::RefuseUnreadable:
	default:
		LOG_ERR("Matter bridge store version %s: bridge not started, store left untouched (a Matter factory "
			"reset clears it)",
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

#ifdef CONFIG_BRIDGE_MIGRATE_PRE_2_7_0
bool BridgeStorageManager::LoadBridgedDeviceEndpointId(uint16_t &endpointId, uint8_t bridgedDeviceIndex)
{
	Nrf::PersistentStorageNode id = CreateIndexNode(bridgedDeviceIndex, &mBridgedDeviceEndpointId);

	return LoadDataToObject(&id, endpointId);
}

bool BridgeStorageManager::RemoveBridgedDeviceEndpointId(uint8_t bridgedDeviceIndex)
{
	Nrf::PersistentStorageNode id = CreateIndexNode(bridgedDeviceIndex, &mBridgedDeviceEndpointId);
	const PSErrorCode status = Nrf::GetPersistentStorage().NonSecureRemove(&id);

	return status == PSErrorCode::Success;
}

bool BridgeStorageManager::LoadBridgedDeviceNodeLabel(char *label, size_t labelMaxLength, size_t &labelLength,
						      uint8_t bridgedDeviceIndex)
{
	Nrf::PersistentStorageNode id = CreateIndexNode(bridgedDeviceIndex, &mBridgedDeviceNodeLabel);
	const PSErrorCode status = Nrf::GetPersistentStorage().NonSecureLoad(&id, label, labelMaxLength, labelLength);

	return status == PSErrorCode::Success;
}

bool BridgeStorageManager::RemoveBridgedDeviceNodeLabel(uint8_t bridgedDeviceIndex)
{
	Nrf::PersistentStorageNode id = CreateIndexNode(bridgedDeviceIndex, &mBridgedDeviceNodeLabel);
	const PSErrorCode status = Nrf::GetPersistentStorage().NonSecureRemove(&id);

	return status == PSErrorCode::Success;
}

bool BridgeStorageManager::LoadBridgedDeviceType(uint16_t &deviceType, uint8_t bridgedDeviceIndex)
{
	Nrf::PersistentStorageNode id = CreateIndexNode(bridgedDeviceIndex, &mBridgedDeviceType);

	return LoadDataToObject(&id, deviceType);
}

bool BridgeStorageManager::RemoveBridgedDeviceType(uint8_t bridgedDeviceIndex)
{
	Nrf::PersistentStorageNode id = CreateIndexNode(bridgedDeviceIndex, &mBridgedDeviceType);
	const PSErrorCode status = Nrf::GetPersistentStorage().NonSecureRemove(&id);

	return status == PSErrorCode::Success;
}
#endif

bool BridgeStorageManager::StoreBridgedDevice(BridgedDevice &device, uint8_t index)
{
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
	Nrf::PersistentStorageNode id = CreateIndexNode(index, &mBridgedDevice);
	const PSErrorCode status = Nrf::GetPersistentStorage().NonSecureRemove(&id);

	return status == PSErrorCode::Success;
}

/* RadiANT: the endpoint high-water mark (security review 2026-11-20 item B). */
bool BridgeStorageManager::StoreEndpointHighWater(uint16_t next)
{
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
	 * and Zephyr's NVS settings loader deletes an entry it cannot read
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

#ifdef CONFIG_BRIDGE_MIGRATE_PRE_2_7_0
#ifdef CONFIG_BRIDGED_DEVICE_BT
bool BridgeStorageManager::LoadBtAddress(bt_addr_le_t &addr, uint8_t bridgedDeviceIndex)
{
	Nrf::PersistentStorageNode id = CreateIndexNode(bridgedDeviceIndex, &mBtAddress);

	return LoadDataToObject(&id, addr);
}

bool BridgeStorageManager::RemoveBtAddress(uint8_t bridgedDeviceIndex)
{
	Nrf::PersistentStorageNode id = CreateIndexNode(bridgedDeviceIndex, &mBtAddress);
	const PSErrorCode status = Nrf::GetPersistentStorage().NonSecureRemove(&id);

	return status == PSErrorCode::Success;
}
#endif
#endif

} /* namespace Nrf */
