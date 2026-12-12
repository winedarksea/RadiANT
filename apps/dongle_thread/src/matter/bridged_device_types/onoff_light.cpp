/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * CONFIG_RADIANT_MATTER_BIKE_LIGHT. See onoff_light.h: the attribute is the
 * light, a write is a request to it.
 */

#include "onoff_light.h"

#include "ant/ant_bridge.h"

#include <app-common/zap-generated/ids/Commands.h>

namespace
{
DESCRIPTOR_CLUSTER_ATTRIBUTES(descriptorAttrs);
BRIDGED_DEVICE_BASIC_INFORMATION_CLUSTER_ATTRIBUTES(bridgedDeviceBasicAttrs);
}; /* namespace */

using namespace ::chip;
using namespace ::chip::app;
using namespace Nrf;

/* OnOff and FeatureMap; ClusterRevision is appended by LIST_END. All
 * external storage (the macro ORs it in): this object is the storage. */
DECLARE_DYNAMIC_ATTRIBUTE_LIST_BEGIN(onOffAttrs)
DECLARE_DYNAMIC_ATTRIBUTE(Clusters::OnOff::Attributes::OnOff::Id, BOOLEAN, 1, 0),
	DECLARE_DYNAMIC_ATTRIBUTE(Clusters::OnOff::Attributes::FeatureMap::Id, BITMAP32, 4, 0),
	DECLARE_DYNAMIC_ATTRIBUTE_LIST_END();

/* The three commands the cluster mandates without the Lighting feature. The
 * on-off-server is already in the image (default_zap's endpoint 2, the ANT+
 * Discovery switch), and its handlers serve any endpoint that lists them. */
constexpr CommandId onOffIncomingCommands[] = {
	Clusters::OnOff::Commands::Off::Id,
	Clusters::OnOff::Commands::On::Id,
	Clusters::OnOff::Commands::Toggle::Id,
	kInvalidCommandId,
};

DECLARE_DYNAMIC_CLUSTER_LIST_BEGIN(bridgedLightClusters)
DECLARE_DYNAMIC_CLUSTER(Clusters::OnOff::Id, onOffAttrs, ZAP_CLUSTER_MASK(SERVER), onOffIncomingCommands, nullptr),
	DECLARE_DYNAMIC_CLUSTER(Clusters::Descriptor::Id, descriptorAttrs, ZAP_CLUSTER_MASK(SERVER), nullptr, nullptr),
	DECLARE_DYNAMIC_CLUSTER(Clusters::BridgedDeviceBasicInformation::Id, bridgedDeviceBasicAttrs,
				ZAP_CLUSTER_MASK(SERVER), nullptr, nullptr),
	DECLARE_DYNAMIC_CLUSTER_LIST_END;

DECLARE_DYNAMIC_ENDPOINT(bridgedLightEndpoint, bridgedLightClusters);

static constexpr EmberAfDeviceType kBridgedOnOffLightDeviceTypes[] = {
	{ static_cast<chip::DeviceTypeId>(RadiantMatter::kDeviceTypeOnOffLight),
	  RadiantMatter::kOnOffLightDeviceVersion },
	{ static_cast<chip::DeviceTypeId>(MatterBridgedDevice::DeviceType::BridgedNode),
	  MatterBridgedDevice::kDefaultDynamicEndpointVersion }
};

static constexpr uint8_t kOnOffLightDataVersionSize = MATTER_ARRAY_SIZE(bridgedLightClusters);

OnOffLightDevice::OnOffLightDevice(const char *uniqueID, const char *nodeLabel)
	: RadiantMatter::RadiantBridgedDevice(uniqueID, nodeLabel)
{
	mDataVersionSize = kOnOffLightDataVersionSize;
	mEp = &bridgedLightEndpoint;
	mDeviceTypeList = kBridgedOnOffLightDeviceTypes;
	mDeviceTypeListSize = ARRAY_SIZE(kBridgedOnOffLightDeviceTypes);
	/* CHIP's heap; a null is CreateEndpoint()'s CHIP_ERROR_NO_MEMORY, as for
	 * the other types. */
	mDataVersion = static_cast<DataVersion *>(chip::Platform::MemoryAlloc(sizeof(DataVersion) * mDataVersionSize));
}

CHIP_ERROR OnOffLightDevice::HandleRead(ClusterId clusterId, AttributeId attributeId, uint8_t *buffer,
					uint16_t maxReadLength)
{
	if (clusterId != Clusters::OnOff::Id) {
		return CHIP_ERROR_INVALID_ARGUMENT;
	}
	switch (attributeId) {
	case Clusters::OnOff::Attributes::OnOff::Id:
		return CopyAttribute(&mOnOff, sizeof(mOnOff), buffer, maxReadLength);
	case Clusters::OnOff::Attributes::ClusterRevision::Id: {
		uint16_t clusterRevision = GetOnOffClusterRevision();
		return CopyAttribute(&clusterRevision, sizeof(clusterRevision), buffer, maxReadLength);
	}
	case Clusters::OnOff::Attributes::FeatureMap::Id: {
		uint32_t featureMap = GetOnOffFeatureMap();
		return CopyAttribute(&featureMap, sizeof(featureMap), buffer, maxReadLength);
	}
	default:
		return CHIP_ERROR_INVALID_ARGUMENT;
	}
}

CHIP_ERROR OnOffLightDevice::HandleWrite(ClusterId clusterId, AttributeId attributeId, uint8_t *buffer, size_t size)
{
	if (clusterId != Clusters::OnOff::Id) {
		/* NodeLabel, and the refusal of everything else. */
		return RadiantBridgedDevice::HandleWrite(clusterId, attributeId, buffer, size);
	}
	/* OnOff is not writable over the air (no WRITABLE mask): this is the
	 * on-off-server's own write for a command, on the CHIP thread. */
	if (attributeId != Clusters::OnOff::Attributes::OnOff::Id || buffer == nullptr || size < 1) {
		return CHIP_ERROR_INVALID_ARGUMENT;
	}
	/* Queued, not stored: see onoff_light.h. */
	return RadiantMatter::LightCommand(GetEndpointId(), buffer[0] != 0);
}

CHIP_ERROR OnOffLightDevice::HandleAttributeChange(chip::ClusterId clusterId, chip::AttributeId attributeId,
						   void *data, size_t dataSize)
{
	int64_t v;

	if (!data) {
		return CHIP_ERROR_INVALID_ARGUMENT;
	}
	switch (clusterId) {
	case Clusters::BridgedDeviceBasicInformation::Id:
		return HandleWriteDeviceBasicInformation(clusterId, attributeId, data, dataSize);
	case Clusters::OnOff::Id:
		if (attributeId != Clusters::OnOff::Attributes::OnOff::Id || !Narrow(data, dataSize, 0, 1, v)) {
			return CHIP_ERROR_INVALID_ARGUMENT;
		}
		mOnOff = (v != 0);
		return CHIP_NO_ERROR;
	default:
		return CHIP_ERROR_INVALID_ARGUMENT;
	}
}
