/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Package E4's temperature, humidity and pressure bridged device types, plus
 * the section 8.3b passenger's flow sensor. See
 * measurement_sensor.h for why they share one class and four sets of static
 * metadata.
 */

#include "measurement_sensor.h"

namespace
{
DESCRIPTOR_CLUSTER_ATTRIBUTES(descriptorAttrs);
BRIDGED_DEVICE_BASIC_INFORMATION_CLUSTER_ATTRIBUTES(bridgedDeviceBasicAttrs);
}; /* namespace */

using namespace ::chip;
using namespace ::chip::app;
using namespace Nrf;

/* ── Temperature Measurement (0x0402) ───────────────────────────────────── */

DECLARE_DYNAMIC_ATTRIBUTE_LIST_BEGIN(tempSensorAttrs)
DECLARE_DYNAMIC_ATTRIBUTE(Clusters::TemperatureMeasurement::Attributes::MeasuredValue::Id, INT16S, 2, ZAP_ATTRIBUTE_MASK(NULLABLE)),
	DECLARE_DYNAMIC_ATTRIBUTE(Clusters::TemperatureMeasurement::Attributes::MinMeasuredValue::Id, INT16S, 2, ZAP_ATTRIBUTE_MASK(NULLABLE)),
	DECLARE_DYNAMIC_ATTRIBUTE(Clusters::TemperatureMeasurement::Attributes::MaxMeasuredValue::Id, INT16S, 2, ZAP_ATTRIBUTE_MASK(NULLABLE)),
	DECLARE_DYNAMIC_ATTRIBUTE(Clusters::TemperatureMeasurement::Attributes::FeatureMap::Id, BITMAP32, 4, 0),
	DECLARE_DYNAMIC_ATTRIBUTE_LIST_END();

DECLARE_DYNAMIC_CLUSTER_LIST_BEGIN(bridgedTempClusters)
DECLARE_DYNAMIC_CLUSTER(Clusters::TemperatureMeasurement::Id, tempSensorAttrs, ZAP_CLUSTER_MASK(SERVER), nullptr,
			nullptr),
	DECLARE_DYNAMIC_CLUSTER(Clusters::Descriptor::Id, descriptorAttrs, ZAP_CLUSTER_MASK(SERVER), nullptr, nullptr),
	DECLARE_DYNAMIC_CLUSTER(Clusters::BridgedDeviceBasicInformation::Id, bridgedDeviceBasicAttrs,
				ZAP_CLUSTER_MASK(SERVER), nullptr, nullptr),
	DECLARE_DYNAMIC_CLUSTER_LIST_END;

DECLARE_DYNAMIC_ENDPOINT(bridgedTempEndpoint, bridgedTempClusters);

static constexpr EmberAfDeviceType kBridgedTempDeviceTypes[] = {
	{ static_cast<chip::DeviceTypeId>(RadiantMatter::kDeviceTypeTemperatureSensor),
	  RadiantMatter::kTemperatureSensorDeviceVersion },
	{ static_cast<chip::DeviceTypeId>(MatterBridgedDevice::DeviceType::BridgedNode),
	  MatterBridgedDevice::kDefaultDynamicEndpointVersion }
};

/* ── Relative Humidity Measurement (0x0405) ─────────────────────────────── */

DECLARE_DYNAMIC_ATTRIBUTE_LIST_BEGIN(humiSensorAttrs)
DECLARE_DYNAMIC_ATTRIBUTE(Clusters::RelativeHumidityMeasurement::Attributes::MeasuredValue::Id, INT16U, 2, ZAP_ATTRIBUTE_MASK(NULLABLE)),
	DECLARE_DYNAMIC_ATTRIBUTE(Clusters::RelativeHumidityMeasurement::Attributes::MinMeasuredValue::Id, INT16U, 2,
				  ZAP_ATTRIBUTE_MASK(NULLABLE)),
	DECLARE_DYNAMIC_ATTRIBUTE(Clusters::RelativeHumidityMeasurement::Attributes::MaxMeasuredValue::Id, INT16U, 2,
				  ZAP_ATTRIBUTE_MASK(NULLABLE)),
	DECLARE_DYNAMIC_ATTRIBUTE(Clusters::RelativeHumidityMeasurement::Attributes::FeatureMap::Id, BITMAP32, 4, 0),
	DECLARE_DYNAMIC_ATTRIBUTE_LIST_END();

DECLARE_DYNAMIC_CLUSTER_LIST_BEGIN(bridgedHumidityClusters)
DECLARE_DYNAMIC_CLUSTER(Clusters::RelativeHumidityMeasurement::Id, humiSensorAttrs, ZAP_CLUSTER_MASK(SERVER), nullptr,
			nullptr),
	DECLARE_DYNAMIC_CLUSTER(Clusters::Descriptor::Id, descriptorAttrs, ZAP_CLUSTER_MASK(SERVER), nullptr, nullptr),
	DECLARE_DYNAMIC_CLUSTER(Clusters::BridgedDeviceBasicInformation::Id, bridgedDeviceBasicAttrs,
				ZAP_CLUSTER_MASK(SERVER), nullptr, nullptr),
	DECLARE_DYNAMIC_CLUSTER_LIST_END;

DECLARE_DYNAMIC_ENDPOINT(bridgedHumidityEndpoint, bridgedHumidityClusters);

static constexpr EmberAfDeviceType kBridgedHumidityDeviceTypes[] = {
	{ static_cast<chip::DeviceTypeId>(RadiantMatter::kDeviceTypeHumiditySensor),
	  RadiantMatter::kHumiditySensorDeviceVersion },
	{ static_cast<chip::DeviceTypeId>(MatterBridgedDevice::DeviceType::BridgedNode),
	  MatterBridgedDevice::kDefaultDynamicEndpointVersion }
};

/* ── Pressure Measurement (0x0403) ──────────────────────────────────────── */

DECLARE_DYNAMIC_ATTRIBUTE_LIST_BEGIN(pressureSensorAttrs)
DECLARE_DYNAMIC_ATTRIBUTE(Clusters::PressureMeasurement::Attributes::MeasuredValue::Id, INT16S, 2, ZAP_ATTRIBUTE_MASK(NULLABLE)),
	DECLARE_DYNAMIC_ATTRIBUTE(Clusters::PressureMeasurement::Attributes::MinMeasuredValue::Id, INT16S, 2, ZAP_ATTRIBUTE_MASK(NULLABLE)),
	DECLARE_DYNAMIC_ATTRIBUTE(Clusters::PressureMeasurement::Attributes::MaxMeasuredValue::Id, INT16S, 2, ZAP_ATTRIBUTE_MASK(NULLABLE)),
	DECLARE_DYNAMIC_ATTRIBUTE(Clusters::PressureMeasurement::Attributes::ScaledValue::Id, INT16S, 2, ZAP_ATTRIBUTE_MASK(NULLABLE)),
	DECLARE_DYNAMIC_ATTRIBUTE(Clusters::PressureMeasurement::Attributes::MinScaledValue::Id, INT16S, 2, ZAP_ATTRIBUTE_MASK(NULLABLE)),
	DECLARE_DYNAMIC_ATTRIBUTE(Clusters::PressureMeasurement::Attributes::MaxScaledValue::Id, INT16S, 2, ZAP_ATTRIBUTE_MASK(NULLABLE)),
	DECLARE_DYNAMIC_ATTRIBUTE(Clusters::PressureMeasurement::Attributes::Scale::Id, INT8S, 1, 0),
	DECLARE_DYNAMIC_ATTRIBUTE(Clusters::PressureMeasurement::Attributes::FeatureMap::Id, BITMAP32, 4, 0),
	DECLARE_DYNAMIC_ATTRIBUTE_LIST_END();

DECLARE_DYNAMIC_CLUSTER_LIST_BEGIN(bridgedPressureClusters)
DECLARE_DYNAMIC_CLUSTER(Clusters::PressureMeasurement::Id, pressureSensorAttrs, ZAP_CLUSTER_MASK(SERVER), nullptr,
			nullptr),
	DECLARE_DYNAMIC_CLUSTER(Clusters::Descriptor::Id, descriptorAttrs, ZAP_CLUSTER_MASK(SERVER), nullptr, nullptr),
	DECLARE_DYNAMIC_CLUSTER(Clusters::BridgedDeviceBasicInformation::Id, bridgedDeviceBasicAttrs,
				ZAP_CLUSTER_MASK(SERVER), nullptr, nullptr),
	DECLARE_DYNAMIC_CLUSTER_LIST_END;

DECLARE_DYNAMIC_ENDPOINT(bridgedPressureEndpoint, bridgedPressureClusters);

static constexpr EmberAfDeviceType kBridgedPressureDeviceTypes[] = {
	{ static_cast<chip::DeviceTypeId>(RadiantMatter::kDeviceTypePressureSensor),
	  RadiantMatter::kPressureSensorDeviceVersion },
	{ static_cast<chip::DeviceTypeId>(MatterBridgedDevice::DeviceType::BridgedNode),
	  MatterBridgedDevice::kDefaultDynamicEndpointVersion }
};

/* ── Flow Measurement (0x0404) - the section 8.3b raw-bpm passenger ─────── */

/* MeasuredValue, Min and Max only: Tolerance is optional and there is no
 * honest tolerance for a mislabelled quantity. All three are int16u. */
DECLARE_DYNAMIC_ATTRIBUTE_LIST_BEGIN(flowSensorAttrs)
DECLARE_DYNAMIC_ATTRIBUTE(Clusters::FlowMeasurement::Attributes::MeasuredValue::Id, INT16U, 2, ZAP_ATTRIBUTE_MASK(NULLABLE)),
	DECLARE_DYNAMIC_ATTRIBUTE(Clusters::FlowMeasurement::Attributes::MinMeasuredValue::Id, INT16U, 2, ZAP_ATTRIBUTE_MASK(NULLABLE)),
	DECLARE_DYNAMIC_ATTRIBUTE(Clusters::FlowMeasurement::Attributes::MaxMeasuredValue::Id, INT16U, 2, ZAP_ATTRIBUTE_MASK(NULLABLE)),
	DECLARE_DYNAMIC_ATTRIBUTE(Clusters::FlowMeasurement::Attributes::FeatureMap::Id, BITMAP32, 4, 0),
	DECLARE_DYNAMIC_ATTRIBUTE_LIST_END();

DECLARE_DYNAMIC_CLUSTER_LIST_BEGIN(bridgedFlowClusters)
DECLARE_DYNAMIC_CLUSTER(Clusters::FlowMeasurement::Id, flowSensorAttrs, ZAP_CLUSTER_MASK(SERVER), nullptr, nullptr),
	DECLARE_DYNAMIC_CLUSTER(Clusters::Descriptor::Id, descriptorAttrs, ZAP_CLUSTER_MASK(SERVER), nullptr, nullptr),
	DECLARE_DYNAMIC_CLUSTER(Clusters::BridgedDeviceBasicInformation::Id, bridgedDeviceBasicAttrs,
				ZAP_CLUSTER_MASK(SERVER), nullptr, nullptr),
	DECLARE_DYNAMIC_CLUSTER_LIST_END;

DECLARE_DYNAMIC_ENDPOINT(bridgedFlowEndpoint, bridgedFlowClusters);

static constexpr EmberAfDeviceType kBridgedFlowDeviceTypes[] = {
	{ static_cast<chip::DeviceTypeId>(RadiantMatter::kDeviceTypeFlowSensor),
	  RadiantMatter::kFlowSensorDeviceVersion },
	{ static_cast<chip::DeviceTypeId>(MatterBridgedDevice::DeviceType::BridgedNode),
	  MatterBridgedDevice::kDefaultDynamicEndpointVersion }
};

/* ── The class ──────────────────────────────────────────────────────────── */

/*
 * THE NULLS (owner decision 2026-12-01). MeasuredValue (and pressure's
 * ScaledValue) is nullable in every one of these clusters, and the ember
 * metadata above says so, so the two bytes copied out by HandleRead*() are
 * read as null when they hold the type's null: 0x8000 for an int16s, 0xFFFF
 * for an int16u. A value starts null - a restored endpoint nobody has heard
 * since boot has no reading - and goes null again whenever radiant_matter.c
 * writes RadiantMatter::kValueNull, at its sensor's stale edge.
 * Min/MaxMeasuredValue are nullable in the spec too and are marked so, but
 * are constants here and never null.
 */
namespace
{
constexpr int16_t kNullInt16s = INT16_MIN;			   /* 0x8000 */
constexpr int16_t kNullInt16uBits = static_cast<int16_t>(0xFFFF); /* int16u null, as stored */
constexpr uint16_t kNullInt16u = UINT16_MAX;
} /* namespace */

MeasurementSensorDevice::MeasurementSensorDevice(uint16_t deviceType, const char *uniqueID, const char *nodeLabel)
	: RadiantMatter::RadiantBridgedDevice(uniqueID, nodeLabel), mDeviceType(deviceType)
{
	switch (deviceType) {
	case RadiantMatter::kDeviceTypeTemperatureSensor:
		mEp = &bridgedTempEndpoint;
		mDeviceTypeList = kBridgedTempDeviceTypes;
		mDeviceTypeListSize = ARRAY_SIZE(kBridgedTempDeviceTypes);
		mDataVersionSize = MATTER_ARRAY_SIZE(bridgedTempClusters);
		/* -40.00 to +125.00 degC in the cluster's 0.01 degC units. The
		 * envelope of every ANT+ thermometer this product decodes, not
		 * the range of any one of them: the cluster asks what the
		 * endpoint is capable of reporting. */
		mMinMeasuredValue = -4000;
		mMaxMeasuredValue = 12500;
		break;
	case RadiantMatter::kDeviceTypeHumiditySensor:
		mEp = &bridgedHumidityEndpoint;
		mDeviceTypeList = kBridgedHumidityDeviceTypes;
		mDeviceTypeListSize = ARRAY_SIZE(kBridgedHumidityDeviceTypes);
		mDataVersionSize = MATTER_ARRAY_SIZE(bridgedHumidityClusters);
		/* 0.00 to 100.00 %RH in 0.01 % units - the whole of the
		 * quantity, so there is nothing narrower to claim. */
		mMinMeasuredValue = 0;
		mMaxMeasuredValue = 10000;
		break;
	case RadiantMatter::kDeviceTypePressureSensor:
		mEp = &bridgedPressureEndpoint;
		mDeviceTypeList = kBridgedPressureDeviceTypes;
		mDeviceTypeListSize = ARRAY_SIZE(kBridgedPressureDeviceTypes);
		mDataVersionSize = MATTER_ARRAY_SIZE(bridgedPressureClusters);
		/* 30.0 to 120.0 kPa in MeasuredValue's 0.1 kPa units (Matter
		 * 1.5.1 section 2.4.5.1, MeasuredValue = 10 x P[kPa]). 30 kPa is
		 * above the summit of Everest and 120 kPa below any recorded
		 * sea-level pressure; wider would be dishonest and narrower
		 * would clip a legitimate reading. */
		mMinMeasuredValue = 300;
		mMaxMeasuredValue = 1200;
		/* The same envelope in ScaledValue's units, which are NOT
		 * MeasuredValue's: section 2.4.5.5 puts ScaledValue in Pa x
		 * 10^Scale, and at radiant_matter.h's RADIANT_MATTER_PRESSURE_SCALE of
		 * -1 that is 10 Pa per count, so 30 kPa is 3000. Mandatory
		 * under the EXT feature this endpoint advertises - serving
		 * ScaledValue without its bounds was a conformance gap, not a
		 * choice. Constants for the reason the header gives for
		 * Min/MaxMeasuredValue. */
		mMinScaledValue = 3000;
		mMaxScaledValue = 12000;
		break;
	case RadiantMatter::kDeviceTypeFlowSensor:
		mEp = &bridgedFlowEndpoint;
		mDeviceTypeList = kBridgedFlowDeviceTypes;
		mDeviceTypeListSize = ARRAY_SIZE(kBridgedFlowDeviceTypes);
		mDataVersionSize = MATTER_ARRAY_SIZE(bridgedFlowClusters);
		/* The bounds are served from HandleReadFlow()'s constants. */
		break;
	default:
		/* mEp stays null. See the header: CreateEndpoint() rejects it. */
		return;
	}

	/* Null until heard; see THE NULLS above. Humidity is the int16u one. */
	mMeasuredValue = (deviceType == RadiantMatter::kDeviceTypeHumiditySensor) ? kNullInt16uBits : kNullInt16s;
	mScaledValue = kNullInt16s;
	mFlowMeasuredValue = kNullInt16u;

	mDataVersion = static_cast<DataVersion *>(chip::Platform::MemoryAlloc(sizeof(DataVersion) * mDataVersionSize));
}

CHIP_ERROR MeasurementSensorDevice::HandleRead(ClusterId clusterId, AttributeId attributeId, uint8_t *buffer,
					       uint16_t maxReadLength)
{
	switch (clusterId) {
	case Clusters::TemperatureMeasurement::Id:
	case Clusters::RelativeHumidityMeasurement::Id:
		return HandleReadMeasurement(attributeId, buffer, maxReadLength);
	case Clusters::PressureMeasurement::Id:
		return HandleReadPressure(attributeId, buffer, maxReadLength);
	case Clusters::FlowMeasurement::Id:
		return HandleReadFlow(attributeId, buffer, maxReadLength);
	default:
		return CHIP_ERROR_INVALID_ARGUMENT;
	}
}

/*
 * Temperature and humidity share this: the three MeasuredValue attributes and
 * FeatureMap have the same ids in both clusters (0x0000/0x0001/0x0002 and
 * 0xFFFC), and the only thing that differs is signedness, which the ember
 * metadata above already states and which does not change the two bytes copied
 * out here. ClusterRevision is the one that has to know which cluster it is.
 */
CHIP_ERROR MeasurementSensorDevice::HandleReadMeasurement(AttributeId attributeId, uint8_t *buffer,
							  uint16_t maxReadLength)
{
	switch (attributeId) {
	case Clusters::TemperatureMeasurement::Attributes::MeasuredValue::Id:
		return CopyAttribute(&mMeasuredValue, sizeof(mMeasuredValue), buffer, maxReadLength);
	case Clusters::TemperatureMeasurement::Attributes::MinMeasuredValue::Id:
		return CopyAttribute(&mMinMeasuredValue, sizeof(mMinMeasuredValue), buffer, maxReadLength);
	case Clusters::TemperatureMeasurement::Attributes::MaxMeasuredValue::Id:
		return CopyAttribute(&mMaxMeasuredValue, sizeof(mMaxMeasuredValue), buffer, maxReadLength);
	case Clusters::TemperatureMeasurement::Attributes::ClusterRevision::Id: {
		uint16_t rev = (mDeviceType == RadiantMatter::kDeviceTypeTemperatureSensor) ?
				       GetTemperatureMeasurementClusterRevision() :
				       GetRelativeHumidityMeasurementClusterRevision();
		return CopyAttribute(&rev, sizeof(rev), buffer, maxReadLength);
	}
	case Clusters::TemperatureMeasurement::Attributes::FeatureMap::Id: {
		uint32_t featureMap = 0;
		return CopyAttribute(&featureMap, sizeof(featureMap), buffer, maxReadLength);
	}
	default:
		return CHIP_ERROR_INVALID_ARGUMENT;
	}
}

CHIP_ERROR MeasurementSensorDevice::HandleReadPressure(AttributeId attributeId, uint8_t *buffer,
						       uint16_t maxReadLength)
{
	switch (attributeId) {
	case Clusters::PressureMeasurement::Attributes::MeasuredValue::Id:
		return CopyAttribute(&mMeasuredValue, sizeof(mMeasuredValue), buffer, maxReadLength);
	case Clusters::PressureMeasurement::Attributes::MinMeasuredValue::Id:
		return CopyAttribute(&mMinMeasuredValue, sizeof(mMinMeasuredValue), buffer, maxReadLength);
	case Clusters::PressureMeasurement::Attributes::MaxMeasuredValue::Id:
		return CopyAttribute(&mMaxMeasuredValue, sizeof(mMaxMeasuredValue), buffer, maxReadLength);
	case Clusters::PressureMeasurement::Attributes::ScaledValue::Id:
		return CopyAttribute(&mScaledValue, sizeof(mScaledValue), buffer, maxReadLength);
	case Clusters::PressureMeasurement::Attributes::MinScaledValue::Id:
		return CopyAttribute(&mMinScaledValue, sizeof(mMinScaledValue), buffer, maxReadLength);
	case Clusters::PressureMeasurement::Attributes::MaxScaledValue::Id:
		return CopyAttribute(&mMaxScaledValue, sizeof(mMaxScaledValue), buffer, maxReadLength);
	case Clusters::PressureMeasurement::Attributes::Scale::Id:
		return CopyAttribute(&mScale, sizeof(mScale), buffer, maxReadLength);
	case Clusters::PressureMeasurement::Attributes::ClusterRevision::Id: {
		uint16_t rev = GetPressureMeasurementClusterRevision();
		return CopyAttribute(&rev, sizeof(rev), buffer, maxReadLength);
	}
	case Clusters::PressureMeasurement::Attributes::FeatureMap::Id: {
		uint32_t featureMap = kPressureFeatureMapExt;
		return CopyAttribute(&featureMap, sizeof(featureMap), buffer, maxReadLength);
	}
	default:
		return CHIP_ERROR_INVALID_ARGUMENT;
	}
}

/*
 * The passenger's three. The bounds are the range of the quantity actually
 * carried, not of any flow: ANT+ heart rate is one byte, 0-255 bpm, so 0 to
 * 2550 in MeasuredValue's units (radiant_matter.c writes bpm x 10, the
 * cluster's 0.1 m^3/h encoding, so HA displays exactly 0-255).
 */
CHIP_ERROR MeasurementSensorDevice::HandleReadFlow(AttributeId attributeId, uint8_t *buffer, uint16_t maxReadLength)
{
	static constexpr uint16_t kMinFlow = 0;
	static constexpr uint16_t kMaxFlow = 2550;

	switch (attributeId) {
	case Clusters::FlowMeasurement::Attributes::MeasuredValue::Id:
		return CopyAttribute(&mFlowMeasuredValue, sizeof(mFlowMeasuredValue), buffer, maxReadLength);
	case Clusters::FlowMeasurement::Attributes::MinMeasuredValue::Id: {
		uint16_t v = kMinFlow;
		return CopyAttribute(&v, sizeof(v), buffer, maxReadLength);
	}
	case Clusters::FlowMeasurement::Attributes::MaxMeasuredValue::Id: {
		uint16_t v = kMaxFlow;
		return CopyAttribute(&v, sizeof(v), buffer, maxReadLength);
	}
	case Clusters::FlowMeasurement::Attributes::ClusterRevision::Id: {
		uint16_t rev = GetFlowMeasurementClusterRevision();
		return CopyAttribute(&rev, sizeof(rev), buffer, maxReadLength);
	}
	case Clusters::FlowMeasurement::Attributes::FeatureMap::Id: {
		uint32_t featureMap = 0;
		return CopyAttribute(&featureMap, sizeof(featureMap), buffer, maxReadLength);
	}
	default:
		return CHIP_ERROR_INVALID_ARGUMENT;
	}
}

CHIP_ERROR MeasurementSensorDevice::HandleAttributeChange(chip::ClusterId clusterId, chip::AttributeId attributeId,
							  void *data, size_t dataSize)
{
	int64_t v;

	if (!data) {
		return CHIP_ERROR_INVALID_ARGUMENT;
	}

	if (clusterId == Clusters::BridgedDeviceBasicInformation::Id) {
		return HandleWriteDeviceBasicInformation(clusterId, attributeId, data, dataSize);
	}

	/* The null, BEFORE the narrowing, which would refuse it: INT64_MIN fits
	 * no attribute (radiant_bridged_device.h's IsNull()). Only the
	 * per-sample values go null, never Scale. */
	const bool isNull = IsNull(data, dataSize);

	/* Flow's MeasuredValue is a nullable int16u: 0xFFFF is null, so the
	 * largest storable reading is 0xFFFE. Refused, not clamped. */
	if (clusterId == Clusters::FlowMeasurement::Id) {
		if (attributeId != Clusters::FlowMeasurement::Attributes::MeasuredValue::Id) {
			return CHIP_ERROR_INVALID_ARGUMENT;
		}
		if (isNull) {
			mFlowMeasuredValue = kNullInt16u;
			return CHIP_NO_ERROR;
		}
		if (!Narrow(data, dataSize, 0, UINT16_MAX - 1, v)) {
			return CHIP_ERROR_INVALID_ARGUMENT;
		}
		mFlowMeasuredValue = static_cast<uint16_t>(v);
		return CHIP_NO_ERROR;
	}

	if (clusterId == Clusters::PressureMeasurement::Id &&
	    attributeId == Clusters::PressureMeasurement::Attributes::Scale::Id) {
		if (isNull || !Narrow(data, dataSize, INT8_MIN, INT8_MAX, v)) {
			return CHIP_ERROR_INVALID_ARGUMENT;
		}
		mScale = static_cast<int8_t>(v);
		return CHIP_NO_ERROR;
	}

	if (clusterId != Clusters::TemperatureMeasurement::Id &&
	    clusterId != Clusters::RelativeHumidityMeasurement::Id && clusterId != Clusters::PressureMeasurement::Id) {
		return CHIP_ERROR_INVALID_ARGUMENT;
	}

	/*
	 * INT16S for temperature and pressure, INT16U for humidity, and the
	 * bound is taken from the DEVICE TYPE rather than from the cluster id
	 * so that a humidity value of -1 is refused rather than stored as
	 * 65535. Refused, not clamped: see radiant_bridged_device.h.
	 */
	const bool isUnsigned = (mDeviceType == RadiantMatter::kDeviceTypeHumiditySensor);

	/* Each type's null is excluded from its range: 0x8000 for int16s,
	 * 0xFFFF for int16u, so no reading can be stored as null. */
	if (isNull) {
		v = isUnsigned ? kNullInt16uBits : kNullInt16s;
	} else if (!Narrow(data, dataSize, isUnsigned ? 0 : INT16_MIN + 1, isUnsigned ? UINT16_MAX - 1 : INT16_MAX,
			   v)) {
		return CHIP_ERROR_INVALID_ARGUMENT;
	}

	/* MeasuredValue is 0x0000 in all three clusters, ScaledValue is 0x0010
	 * in Pressure Measurement only. */
	if (attributeId == Clusters::TemperatureMeasurement::Attributes::MeasuredValue::Id) {
		mMeasuredValue = static_cast<int16_t>(v);
		return CHIP_NO_ERROR;
	}
	if (clusterId == Clusters::PressureMeasurement::Id &&
	    attributeId == Clusters::PressureMeasurement::Attributes::ScaledValue::Id) {
		mScaledValue = isNull ? kNullInt16s : static_cast<int16_t>(v);
		return CHIP_NO_ERROR;
	}

	return CHIP_ERROR_INVALID_ARGUMENT;
}
