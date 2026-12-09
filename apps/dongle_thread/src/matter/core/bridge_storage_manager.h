/*
 * Copyright (c) 2023 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#pragma once

#include "matter_bridged_device.h"
#include "persistent_storage/persistent_storage.h"
/* RadiANT: EndpointHighWater::MarkLoad (security review 2026-11-21). */
#include "bridge_storage_codec.h"

namespace Nrf
{

/*
 * The class implements the following key-values storage structure:
 *
 * /br/
 *		/brd_cnt/ /<uint8_t>/
 *		/brd_ids/ /<uint8_t[brd_cnt]>/
 * 		/brd/
 *			/0/ /<BridgedDevice>/
 *			/1/ /<BridgedDevice>/
 *			.
 *			.
 *			/n/ /<BridgedDevice>/
 *		/ver/ <uint8_t>
 *		/brd_ep_hw/ <uint16_t>   (RadiANT: the next dynamic endpoint id, see
 *		                         bridge_storage_codec.h EndpointHighWater)
 *		/brd_ep_mk/ <uint8_t>    (RadiANT: 1, the mark's format marker, see
 *		                         bridge_storage_codec.h MarkLoad)
 */
class BridgeStorageManager {
public:
	static inline constexpr auto kMaxUserDataSize = 128u;

	/* RadiANT: the key names and kCurrentVersion below are upstream's values,
	 * taken from bridge_storage_codec.h's StorageLayout so that
	 * tests/matter_storage pins them (frozen at first release, ADR 0028). */
	constexpr static auto kBridgePrefix = RadiantMatter::StorageLayout::kBridge;
	constexpr static auto kBridgedDevicesCountPrefix = RadiantMatter::StorageLayout::kDevicesCount;
	constexpr static auto kBridgedDevicesIndexesPrefix = RadiantMatter::StorageLayout::kDevicesIndexes;
	constexpr static auto kBridgedDevicePrefix = RadiantMatter::StorageLayout::kDevice;
	constexpr static auto kVersionPrefix = RadiantMatter::StorageLayout::kVersion;
	/* RadiANT: security review 2026-11-20 item B. "br/brd_ep_hw" is 12 of the
	 * 18 bytes CONFIG_NCS_SAMPLE_MATTER_STORAGE_MAX_KEY_LEN allows. */
	constexpr static auto kEndpointHighWaterPrefix = RadiantMatter::StorageLayout::kEndpointHighWater;
	/* RadiANT: security review 2026-11-22. The high-water mark's format
	 * marker (bridge_storage_codec.h, MarkLoad): written once the mark is in
	 * storage, so that a mark that later vanishes reads as lost, not legacy.
	 * "br/brd_ep_mk" is 12 bytes, like the mark's key. */
	constexpr static auto kEndpointHighWaterMarkerPrefix = RadiantMatter::StorageLayout::kEndpointHighWaterMarker;

	struct BridgedDeviceV2 {
		uint16_t mEndpointId;
		uint16_t mDeviceType;
		size_t mUniqueIDLength;
		char mUniqueID[MatterBridgedDevice::kUniqueIDSize] = { 0 };
		size_t mNodeLabelLength;
		char mNodeLabel[MatterBridgedDevice::kNodeLabelSize] = { 0 };
		size_t mUserDataSize = 0;
		uint8_t *mUserData = nullptr;
	};

	using BridgedDevice = BridgedDeviceV2;
	static constexpr uint8_t kCurrentVersion = RadiantMatter::StorageLayout::kCurrentVersion;

	static constexpr auto kMaxIndexLength = 3;

	BridgeStorageManager()
		: mBridge(kBridgePrefix, strlen(kBridgePrefix)),
		  mBridgedDevicesCount(kBridgedDevicesCountPrefix, strlen(kBridgedDevicesCountPrefix), &mBridge),
		  mBridgedDevicesIndexes(kBridgedDevicesIndexesPrefix, strlen(kBridgedDevicesIndexesPrefix), &mBridge),
		  mBridgedDevice(kBridgedDevicePrefix, strlen(kBridgedDevicePrefix), &mBridge),
		  mVersion(kVersionPrefix, strlen(kVersionPrefix), &mBridge),
		  mEndpointHighWater(kEndpointHighWaterPrefix, strlen(kEndpointHighWaterPrefix), &mBridge),
		  mEndpointHighWaterMarker(kEndpointHighWaterMarkerPrefix, strlen(kEndpointHighWaterMarkerPrefix),
					   &mBridge)
	{
	}

	static BridgeStorageManager &Instance()
	{
		static BridgeStorageManager sInstance;
		return sInstance;
	}

	/**
	 * @brief Initialize BridgeStorageManager module.
	 *
	 * @return true if module has been initialized successfully
	 * @return false an error occurred
	 */
	bool Init();

	/**
	 * @brief RadiANT (review 2026-12-08): the fabric table has just emptied.
	 *
	 * Clears br/ synchronously and stops every later br/ write until the
	 * reboot (NCS's, or the bridge's own if NCS skips it; bridge_storage_codec.h,
	 * NoFabricClear). A failure records br_refuse, so every boot retries the
	 * clear before restoring anything. Called on the CHIP thread by the
	 * fabric-table delegate Init() registers.
	 */
	void ClearAtLastFabricRemoval();

	/**
	 * @brief Store bridged devices count into settings
	 *
	 * @param count count value to be stored
	 * @return true if key has been written successfully
	 * @return false an error occurred
	 */
	bool StoreBridgedDevicesCount(uint8_t count);

	/**
	 * @brief Load bridged devices count from settings
	 *
	 * @param count reference to the count object to be filled with loaded data
	 * @return true if key has been loaded successfully
	 * @return false an error occurred
	 */
	bool LoadBridgedDevicesCount(uint8_t &count);

	/**
	 * @brief Store bridged devices indexes into settings
	 *
	 * @param indexes address of array containing indexes to be stored
	 * @param count size of indexes array to be stored
	 * @return true if key has been written successfully
	 * @return false an error occurred
	 */
	bool StoreBridgedDevicesIndexes(uint8_t *indexes, uint8_t count);

	/**
	 * @brief Load bridged devices indexes from settings
	 *
	 * @param indexes address of indexes array to be filled with loaded data
	 * @param maxCount maximum size that can be used for indexes array
	 * @param count reference to the count object to be filled with size of actually loaded data
	 * @return true if key has been loaded successfully
	 * @return false an error occurred
	 */
	bool LoadBridgedDevicesIndexes(uint8_t *indexes, uint8_t maxCount, size_t &count);

	/**
	 * @brief RadiANT (review 2026-12-05, round 3): load the index list, telling a
	 * missing list from an unreadable one (RadiantMatter::StoredIndexes::Classify()).
	 * br/brd_ids is trusted over br/brd_cnt, which is only checked and logged.
	 *
	 * @param indexes filled for Loaded, up to maxCount bytes (pass
	 *        StoredIndexes::kReadBytes so any list an image can write loads)
	 * @return Absent, Loaded or Unreadable
	 */
	RadiantMatter::StoredIndexes::ListLoad LoadBridgedDevicesList(uint8_t *indexes, uint8_t maxCount, size_t &count);

	/**
	 * @brief Load bridged device from settings
	 *
	 * If the caller wants to load the optional user data, the mUserData must be set to the valid buffer to store
	 * data and mUserDataSize must be set to this data size. On success, the method overrides mUserDataSize with
	 * the data size actually obtained from the storage.
	 *
	 * @param device instance of bridged device object to be filled with loaded data.
	 * @param index index describing specific bridged device
	 * @return true if key has been loaded successfully
	 * @return false an error occurred
	 */
	template <typename T = BridgedDevice> bool LoadBridgedDevice(T &device, uint8_t index);

	/**
	 * @brief Store bridged device into settings. Helper method allowing to store endpoint id, node label and device
	 * type of specific bridged device using a single call.
	 *
	 * @param device instance of bridged device object to be stored
	 * @param index index describing specific bridged device
	 * @return true if key has been written successfully
	 * @return false an error occurred
	 */
	bool StoreBridgedDevice(BridgedDevice &device, uint8_t index);

	/**
	 * @brief Remove bridged device entry from settings
	 *
	 * @param bridgedDeviceIndex index describing specific bridged device to be removed
	 * @return true if key entry has been removed successfully
	 * @return false an error occurred
	 */
	bool RemoveBridgedDevice(uint8_t bridgedDeviceIndex);

	/**
	 * @brief RadiANT (review 2026-12-05, round 4): whether the record key
	 * br/brd/<index> exists, for rebuilding an unreadable list
	 * (RadiantMatter::StoredIndexes::Probe()).
	 */
	bool HasBridgedDevice(uint8_t index);

	/**
	 * @brief RadiANT: store the next dynamic endpoint id BridgeManager will hand out
	 *
	 * Security review 2026-11-20 item B: persisted so that a reboot never hands out
	 * an id a removed or unrestorable device once had (Matter forbids the reuse).
	 * Security review 2026-11-22: then writes the format marker if the store has
	 * none yet (best effort: a failed marker write is retried with the next store
	 * or load, and does not fail this call).
	 *
	 * @param next one past the highest endpoint id ever assigned
	 * @return true if key has been written successfully
	 * @return false an error occurred
	 */
	bool StoreEndpointHighWater(uint16_t next);

	/**
	 * @brief RadiANT: load the value StoreEndpointHighWater() wrote
	 *
	 * Security review 2026-11-21: a missing key and an unreadable one are
	 * different answers. Only Absent may fall back to max(restored) + 1.
	 * Security review 2026-11-22: "missing" is believed only on a store with no
	 * format marker; a Valid load on an unmarked store writes the marker.
	 *
	 * @param next filled in for Valid only
	 * @return Valid the key holds a valid value
	 * @return Absent the key does not exist and neither does the marker (a store
	 *         from before both)
	 * @return Unreadable the key exists but did not load, or is malformed, or is
	 *         missing beside the marker (lost)
	 */
	RadiantMatter::EndpointHighWater::MarkLoad LoadEndpointHighWater(uint16_t &next);

private:
	/* RadiANT (review 2026-12-08, NoFabricClear): with an empty fabric table
	 * or br_refuse set, clear br/ (and retire older firmware's br_reset with no
	 * fabric). False: br/ could not be cleared - br_refuse is recorded, Init()
	 * fails and no bridged endpoint is restored or made. */
	bool ClearIfNeeded();

	/* RadiANT: delete br/ (NonSecureFactoryReset()), then probe it again.
	 * False: the delete failed. residue: a key is still there after it. */
	bool ClearBridgeSubtree(bool &residue);

	/* RadiANT: BridgeSubtreeHasKeys(), or a fixed br/ key found by direct
	 * lookup (sees past a failed subtree iteration). */
	bool BridgeStoreHasKeys();

	/* RadiANT: write or delete br_refuse as the decision says. */
	void ApplyRefusal(const RadiantMatter::NoFabricClear::Decision &decision);

	/* RadiANT: false once ClearAtLastFabricRemoval() has run. */
	bool Writable();
	bool mSealed = false;
	bool mSealedLogged = false;

	/**
	 * @brief RadiANT: decide what the store at boot is (RadiantMatter::StoreStartup::Classify()).
	 *
	 * Writes br/ver only to a truly empty store. Never converts a store.
	 * bridge_storage_codec.h (StoreStartup) says what a refused store leaves
	 * running and how to clear it.
	 *
	 * @return true the store holds br/ver = 2 (found, or written to an empty store)
	 * @return false the store is not one this build reads (left untouched), or the
	 *         br/ver write to an empty store failed
	 */
	bool CheckStoreVersion();

	/* RadiANT: some key exists under br/ (one settings pass, any slot). */
	bool BridgeSubtreeHasKeys();

	Nrf::PersistentStorageNode mBridge;
	Nrf::PersistentStorageNode mBridgedDevicesCount;
	Nrf::PersistentStorageNode mBridgedDevicesIndexes;
	Nrf::PersistentStorageNode mBridgedDevice;
	Nrf::PersistentStorageNode mVersion;
	Nrf::PersistentStorageNode mEndpointHighWater; /* RadiANT */
	Nrf::PersistentStorageNode mEndpointHighWaterMarker; /* RadiANT */
	bool mEndpointHighWaterMarked = false; /* RadiANT: the marker is known stored */

	/* RadiANT: the marker exists (it loads, or HasEntry() finds it). */
	bool EndpointHighWaterMarkerPresent();
	/* RadiANT: write the marker; sets mEndpointHighWaterMarked on success. */
	void StoreEndpointHighWaterMarker();
};

} /* namespace Nrf */
