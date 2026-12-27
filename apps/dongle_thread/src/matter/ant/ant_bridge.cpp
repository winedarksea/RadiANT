/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Package E4 and the handoff half of E6: RadiANT's sample bus on one side, the
 * vendored Matter bridge core on the other, and the thread boundary between
 * them.
 *
 * ===========================================================================
 * THE CONCURRENCY RULE, WHICH IS THE WHOLE DESIGN
 * ===========================================================================
 *
 * CHIP's event loop is its own thread at K_PRIO_PREEMPT(1) - above the ANT
 * host thread (5), above radiant's event thread (6) and far above the bridge
 * pump (7), which is where samples are drained. Two things follow and both are
 * prohibitions:
 *
 *  1. THE PUMP THREAD MUST NEVER TAKE THE CHIP STACK LOCK. LockChipStack()
 *     from a priority-7 thread lets it block the priority-1 thread that is
 *     servicing BLE commissioning and OpenThread. That is precisely the
 *     coupling src/bridge_pump.c:22-28 exists to prevent, in the other
 *     direction, and it is why that file is a thread of its own rather than a
 *     work item. Zephyr's priority inheritance bounds the inversion; it does
 *     not remove it, and the bound is "however long a CHIP data model
 *     operation takes".
 *
 *  2. NOTHING MAY BE ALLOCATED PER SAMPLE. At 4 Hz per field with up to
 *     sixteen endpoints, a per-sample chip::Platform::New() would run at 64 Hz
 *     against CONFIG_CHIP_MALLOC_SYS_HEAP_SIZE - 10 240 bytes shared with
 *     apps/common, the ANT stack and (docs/matter-bringup.md) OpenThread.
 *     Note that Nrf::BridgedDeviceDataProvider::NotifyReachableStatusChange()
 *     does exactly that, which is why this file does not call it and posts the
 *     Reachable update through the same batched path as everything else.
 *
 * So: a STATIC SHADOW, one row per radiant endpoint, written by the pump
 * thread under an ordinary k_mutex; and a SINGLE-IN-FLIGHT flush onto the CHIP
 * thread via PlatformMgr().ScheduleWork(), armed at 1 Hz, that batches every
 * dirty path into one pass. The mutex boundary is exactly the shadow: it is
 * never held across a CHIP call, and no CHIP API is ever called from any
 * thread but CHIP's own.
 *
 * ===========================================================================
 * ENDPOINT IDENTITY - TRAP 6 AND TRAP 8
 * ===========================================================================
 *
 * TRAP 6. radiant_matter.c assigns endpoint ids from 1 upward and its header
 * is explicit that they are an OPAQUE KEY and not a CHIP endpoint number - on
 * this bridge CHIP endpoint 1 is the Aggregator. The mapping is done here, and
 * "here" is the whole of the fix: nothing in radiant/ is renumbered, its ztests
 * still pin the numbering they always did, and the CHIP side of the map is
 * whatever Nrf::BridgeManager hands out (the first dynamic endpoint above the
 * fixed ones, which is 3 in this ZAP).
 *
 * TRAP 8, AND THE PLAN IS WRONG ABOUT THE KEY. The ruling is "persist the long
 * term id, users will not want to re-add entities after every reboot", and the
 * key it names is `struct radiant_binding::uuid`. That uuid CANNOT serve:
 * radiant_binding.c:46-52 generates it as `(k_cycle_get_32() << 32) | ++seq`
 * at bind time, and radiant_binding.h says in as many words that the table is
 * RAM-backed and unpersisted. It is therefore different on every boot for the
 * same physical sensor, and keying persistence on it would allocate a fresh
 * set of endpoints at every power cycle until the sixteen ran out - the exact
 * failure trap 8 is about, arrived at by following trap 8's own instructions.
 *
 * (2026-11-26: that premise has since changed - src/binding_store.c persists
 * bindings with their uuid, and a re-pair of a known channel ID keeps it. The
 * channel-identity key below is kept anyway: it is still correct, it already
 * matches every endpoint persisted before the change, and a user eviction
 * mints a new uuid for the same sensor, which must not orphan its endpoints.)
 *
 * What IS stable across a reboot is the sensor's ANT channel identity, so the
 * key persisted here is a 64-bit FNV-1a hash of (devnum, devtype, trans_type),
 * paired with the field_id - and, for a measured field, the field type too,
 * since radiant_matter.c keys endpoints on (source, field_id, field_type)
 * (bridge_storage_codec.h's UniqueId has both forms). Unclaimed restored
 * endpoints are collected only when the bridge is full (Orphans, same
 * header). Two consequences, stated because neither is free:
 *
 *   - radiant_binding.h opens with "nothing downstream may key on an ANT
 *     device number", and this is downstream and does key on one. The rule is
 *     right for its own reason - a device number is 16 bits and re-rollable -
 *     and the consequence here is bounded and visible: if a sensor re-rolls
 *     its device number, its Matter entities are replaced by new ones, which
 *     is the same thing a user sees when they re-pair. A COLLISION between two
 *     sensors would be worse, and (devnum, devtype, trans_type) is the same
 *     triple radiant_binding_find() treats as identity, so a collision here is
 *     a collision there.
 *   - The stored key is a hash rather than the triple itself, and that is not
 *     obfuscation: it makes the persisted UniqueID a fixed-width opaque
 *     string, which is what Bridged Device Basic Information's UniqueID is
 *     supposed to be.
 *
 * ===========================================================================
 * WHAT THIS FILE DOES NOT DO
 * ===========================================================================
 *
 * BATTERY. radiant_matter.c's `RADIANT_FIELD_BATTERY_SOC` row targets Power
 * Source (0x002F) / BatPercentRemaining on the source's primary endpoint, and
 * this file DECLINES it, with a counter. It is not an oversight and it is not
 * hard-to-do; it is a cluster whose conformant attribute set (Status, Order,
 * Description, EndpointList, and with the BAT feature BatChargeLevel,
 * BatReplacementNeeded and BatReplaceability) is a design decision of its own
 * on a part with 33 KB of RAM left, it would have to be added to EVERY bridged
 * device type because the primary endpoint may be any of them, and no goal in
 * docs/radiant-bridge.md section 8.1 depends on it. The data-model half is
 * built and ztest-covered in radiant_matter.c either way; only the CHIP half
 * is absent, and `declined_cluster_writes` in the log says so.
 */

#include "ant_matter.h"
#include "bridge_app.h"
#include "ant_data_provider.h"

#include "bridged_device_types/measurement_sensor.h"
#ifdef CONFIG_ANT_DONGLE_MATTER_DISCOVERY_SWITCH
#include "discovery_switch.h"
#endif
#include "bridged_device_types/occupancy_sensor.h"
#if defined(CONFIG_RADIANT_MATTER_BIKE_LIGHT)
#include "ant_bridge.h"
#include "bridged_device_types/onoff_light.h"
#if defined(CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL)
#include "light_ctrl.h"
#endif
#include <radiant/radiant_light_adapter.h>
#include <radiant/radiant_profile_light.h>
#endif

#include "bridge_manager.h"
#include "bridge_storage_manager.h"

#include <app-common/zap-generated/ids/Attributes.h>
#include <app-common/zap-generated/ids/Clusters.h>
#include <platform/CHIPDeviceLayer.h>
#include <platform/PlatformManager.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

/* All of them carry their own `extern "C"` guards, so they are included plainly.
 * Wrapping them in one here would put <zephyr/sys/iterable_sections.h> - which
 * radiant_bridge.h pulls in - inside C linkage, which is a way to break a C++
 * build that only shows up on an unlucky include order. */
#include <radiant/radiant_binding.h>
#include <radiant/radiant_bridge.h>
#include <radiant/radiant_matter.h>
#include <radiant/radiant_naming.h>
#include <radiant/radiant_rules.h>

LOG_MODULE_DECLARE(app, CONFIG_CHIP_APP_LOG_LEVEL);

using namespace ::chip;
using namespace ::chip::app;

namespace
{

/*
 * The three device-type numbers have to agree across a language boundary:
 * radiant_matter.h states them for the data model, radiant_bridged_device.h
 * for the CHIP device types. Asserted here rather than in either header
 * because this is the only translation unit that includes both, and the same
 * reasoning bridge_core_asserts.cpp records for trap 15.
 */
static_assert(RadiantMatter::kDeviceTypeOccupancySensor == RADIANT_MATTER_DEVTYPE_OCCUPANCY_SENSOR, "");
static_assert(RadiantMatter::kDeviceTypeTemperatureSensor == RADIANT_MATTER_DEVTYPE_TEMPERATURE_SENSOR, "");
static_assert(RadiantMatter::kDeviceTypeHumiditySensor == RADIANT_MATTER_DEVTYPE_HUMIDITY_SENSOR, "");
static_assert(RadiantMatter::kDeviceTypePressureSensor == RADIANT_MATTER_DEVTYPE_PRESSURE_SENSOR, "");
static_assert(RadiantMatter::kDeviceTypeFlowSensor == RADIANT_MATTER_DEVTYPE_FLOW_SENSOR, "");
static_assert(RadiantMatter::kDeviceTypeOnOffLight == RADIANT_MATTER_DEVTYPE_ON_OFF_LIGHT, "");
/* The null reading crosses the same boundary (bridged_device_types/
 * measurement_sensor.cpp stores it as the attribute's own null). */
static_assert(RadiantMatter::kValueNull == RADIANT_MATTER_VALUE_NULL, "");

/*
 * Attribute slots per endpoint. THREE, and the number is the pressure row:
 * MeasuredValue, ScaledValue and the constant Scale, all on one endpoint from
 * one sample. Occupancy needs the same three (Occupancy plus the two
 * constants), temperature and humidity need one. Raising it costs 16 bytes per
 * endpoint per slot; a row that needs more than this loses its extra
 * attributes with a warning rather than corrupting a neighbour.
 */
constexpr uint8_t kMaxAttrsPerEndpoint = 3;

/* 1 Hz, and the pace rather than a tuning knob. See finding 7: this is an
 * efficiency measure against a controller that subscribes with
 * MinIntervalFloor = 0, and one report per second per attribute is already far
 * more than a household automation reacts to. */
constexpr uint32_t kFlushPeriodMs = 1000;

struct AttrCell {
	uint32_t cluster;
	uint32_t attribute;
	int64_t value;
	bool used;
	bool dirty;
};

struct Row {
	bool used;
	uint16_t radiantEndpoint; /* radiant_matter.c's opaque key */
	uint32_t source;
	uint8_t fieldId;
	/* The section 7 vocabulary type, carried straight from
	 * struct radiant_matter_endpoint. It used to be re-derived from
	 * deviceType inside ComposeLabel(); see that function. */
	uint8_t fieldType;
	uint16_t deviceType;
	/* A rule output (struct radiant_matter_endpoint::derived): picks the
	 * UniqueID form, see RowUniqueID(). */
	bool derived;

	/* Filled in on the CHIP thread when the device is created or adopted
	 * from storage. kInvalidEndpointId until then. */
	EndpointId chipEndpoint;
	RadiantMatter::AntDataProvider *provider;

	bool needCreate;
	bool needRemove;

	/* Which BridgeStorageManager slot this endpoint was stored in, so a
	 * renamed endpoint can be re-persisted rather than reverting to its
	 * boot-time name at the next power cycle. Only meaningful once the
	 * endpoint has been created or adopted. */
	bool storageIndexValid;
	uint8_t storageIndex;

	/* The hash of the NodeLabel that slot holds, so a rename to the same
	 * name writes nothing (bridge_storage_codec.h's LabelPersist). CHIP
	 * thread only: set at creation, at adoption and by the flush. */
	RadiantMatter::LabelPersist::Stored storedLabel;

	AttrCell attrs[kMaxAttrsPerEndpoint];
};

Row sRows[RADIANT_MATTER_MAX_ENDPOINTS];

struct SourceState {
	bool bound;
	uint64_t key; /* the persisted identity - see TRAP 8 above */
	char label[16];
	bool reachable;
	bool reachableDirty;

	/* The three naming inputs. devtype/devnum come from the binding;
	 * `subtype` is the FE-C equipment type and is LEARNED FROM TRAFFIC -
	 * see radiant_naming.h - so it is 0 until a page 16 arrives and may
	 * change afterwards, which is what labelDirty is for. One byte per
	 * source; no string is cached anywhere. */
	uint8_t devtype;
	uint16_t devnum;
	uint8_t subtype;
	bool labelDirty;

#if defined(CONFIG_RADIANT_MATTER_BIKE_LIGHT)
	/* A bike light's: the binding's uuid, which a command carries so it
	 * cannot reach a light rebound to this index after it was queued; and
	 * the last mode other than off its page 1 showed (learned from
	 * traffic like the subtype, 0 until then), which On resumes. */
	uint64_t uuid;
	uint8_t lightOnMode;
#endif
};

SourceState sSources[RADIANT_BINDING_MAX];

/*
 * Each source's persisted-rename budget for this boot (LabelPersist), and the
 * flush pass counter that lets every row of one rename share one charge. CHIP
 * thread only, and deliberately NOT in SourceState: a re-bind must not refill
 * it, or the bound is per bind rather than per boot.
 */
RadiantMatter::LabelPersist::Budget sRenameBudget[RADIANT_BINDING_MAX];
bool sRenameBudgetWarned[RADIANT_BINDING_MAX];
uint32_t sFlushPass;

/* The bytes of a NodeLabel a stored record keeps (StoreBridgedDevice()
 * needs room for the NUL), which is what LabelPersist hashes. */
constexpr size_t kStoredLabelMax = Nrf::MatterBridgedDevice::kNodeLabelSize - 1;

/*
 * Devices loaded from persistent storage at boot. They already exist as CHIP
 * endpoints by the time anything below runs - RestoreBridgedDevices() creates
 * them inside BridgeManager::Init() - and sit here unclaimed until a sample
 * from the matching sensor arrives and adopts one, or until the bridge runs
 * out of device slots and the oldest unclaimed one is collected
 * (CollectOrphanIfFull()). In stored index order, which is creation order
 * (bridge_storage_codec.h's Orphans). CHIP thread only.
 *
 * A RECORD THE BOOT COULD NOT RESTORE KEEPS ITS ENTRY (2026-12-05): `live`
 * false, no provider, its slot reserved in BridgeManager and its index still
 * in sStored. If the record was readable the entry has its UniqueID, type and
 * endpoint id, and the flush rebuilds it when its sensor is heard
 * (MaterializeRestored()); if not, the UniqueID is empty - so no adoption,
 * purge or duplicate check can match it - and the flush reads it again about
 * once a minute (RereadUnreadable()). Either way only a retirement
 * (RetireRestored()) deletes the record.
 */
struct RestoredDevice {
	bool used;
	bool claimed;
	/* The endpoint exists in BridgeManager. */
	bool live;
	/* Failed rebuilds, and when the last one failed (k_uptime_get_32()), for
	 * bridge_storage_codec.h's RebuildPolicy backoff. */
	uint8_t rebuildTries;
	uint32_t lastFailMs;
	char uniqueID[Nrf::MatterBridgedDevice::kUniqueIDSize + 1];
	uint16_t endpointId;
	uint16_t deviceType;
	uint8_t index;
	RadiantMatter::AntDataProvider *provider;
	/* LabelPersist hash of the stored NodeLabel, derived at restore time
	 * from the record - not a stored field - so adoption can seed the row
	 * and an unchanged name is not rewritten every boot. */
	uint32_t labelHash;
	/* The Reachable this entry last sent while UNCLAIMED
	 * (FlushRestoredReachable()). Built false, as the device is. */
	bool reachableSent;
};

RestoredDevice sRestored[Nrf::BridgeManager::kMaxBridgedDevices];

/*
 * What br/brd_ids holds (bridge_storage_codec.h's StoredIndexes): loaded at
 * boot, appended when a new record is stored, closed up when one is removed.
 * PersistIndexes() writes exactly this. CHIP thread only.
 */
RadiantMatter::StoredIndexes::List<Nrf::BridgeManager::kMaxBridgedDevices> sStored;

/* Unreadable skipped records still waiting (RebuildPolicy::WantsReread), so
 * the pacer arms a re-read only when there is something to read; and the
 * armed re-read, which the flush consumes. Written by the CHIP thread and the
 * pacer respectively; atomics because neither takes the other's lock. */
atomic_t sUnreadable;
atomic_t sRereadDue;

K_MUTEX_DEFINE(sShadowLock);

/*
 * Sources unbound since the last flush, by persisted key: the flush retires
 * their UNCLAIMED restored endpoints (bridge_storage_codec.h's
 * RestoredToPurgeForKey and PurgeKeys, where the overflow rule is). Under
 * sShadowLock. One slot per binding: it fills only if every binding slot
 * unbinds a different sensor within one flush period.
 */
RadiantMatter::Orphans::PurgeKeys<RADIANT_BINDING_MAX> sPurgeKeys;

/*
 * The keys of sensors the USER unbound while some skipped record's identity
 * was unknown (self_channels_on_user_unbind()), so the purge such a record
 * missed still happens when its identity fills (bridge_storage_codec.h's
 * EvictedKeys; SettleIdentity()). Under sShadowLock: the unbind and the
 * re-bind run on the self-channel thread.
 */
constexpr size_t kEvictedKeys = 8;
RadiantMatter::Orphans::EvictedKeys<kEvictedKeys> sEvicted;

/* Set when unclaimed restored endpoints may need a Reachable update: at the end
 * of the restore and on every bind or unbind (FlushRestoredReachable()). Under
 * sShadowLock. */
bool sRestoredReachDirty;

/* Single-in-flight. The flush handler clears it FIRST, so a write that lands
 * while a flush is running arms the next one rather than being swallowed. */
atomic_t sFlushPending;

/* Diagnostics. Not silent drops: every one of these has a reason and the
 * reason is invisible from a controller, so they are counted and reported on
 * the console rather than left to be inferred from a missing entity. */
uint32_t sDeclinedClusterWrites;
uint32_t sNoAttrSlot;
uint32_t sCreateFailures;

k_work_delayable sFlushTimer;
uint32_t sPacerTicks;

/* ------------------------------------------------------------------------ */
/* Identity                                                                  */
/* ------------------------------------------------------------------------ */

/* bridge_storage_codec.h's UniqueId::StableKey, moved there so that
 * tests/matter_storage pins it. Frozen at first release (ADR 0028). */
uint64_t StableKey(const struct radiant_binding *b)
{
	return RadiantMatter::UniqueId::StableKey(b->devnum, b->devtype, b->trans_type);
}

/*
 * The row's UniqueID: bridge_storage_codec.h's UniqueId, where both forms are
 * stated and tested. A derived row (a rule output) keeps the 18-character form
 * every endpoint had before 2026-11-24, so the occupancy endpoints a
 * controller already knows are adopted unchanged; a measured row adds its
 * field type, matching radiant_matter.c's (source, field_id, field_type) key.
 * Fixed width either way, so a truncated compare can never match the wrong
 * device.
 */
static_assert(RadiantMatter::UniqueId::kMeasuredLength < Nrf::MatterBridgedDevice::kUniqueIDSize,
	      "a measured UniqueID must fit a stored record with its NUL");
static_assert(Nrf::MatterBridgedDevice::kUniqueIDSize <= RadiantMatter::UniqueId::kMatterMaxLength,
	      "UniqueID is at most 32 characters in Matter");

void RowUniqueID(char *out, size_t len, uint64_t key, const Row &row)
{
	(void)RadiantMatter::UniqueId::Format(out, len, key, row.fieldId, row.fieldType, row.derived);
}

/*
 * THE NODE LABEL, and NodeLabel is the only carrier there is.
 *
 * MatterBridgedDevice serves exactly Reachable, UniqueID, NodeLabel,
 * ClusterRevision and FeatureMap - VendorName, ProductName, ProductLabel and
 * SerialNumber are not in its attribute list, and adding them means editing
 * vendored code that src/matter/README.md promises is byte-identical to
 * upstream. So the whole of an endpoint's user-visible identity is one string
 * of at most kNodeLabelSize bytes.
 *
 * radiant_naming.c composes it; this function is only the snapshot. It takes
 * the shadow lock, copies the six scalars out and releases it BEFORE
 * formatting, so no lock is held across snprintf - and it is callable from
 * either thread for the same reason.
 *
 * `out` must be RADIANT_NAMING_MAX bytes. That is not advice: SetNodeLabel()
 * memcpy()s the length it is given into a kNodeLabelSize buffer with no check
 * of its own, and it is vendored, so the bound has to come from here.
 */
void ComposeLabel(char out[RADIANT_NAMING_MAX], const Row &row)
{
	uint8_t devtype;
	uint16_t devnum;
	uint8_t subtype;
	char label[sizeof(SourceState::label)];
	uint8_t fieldId;
	uint8_t fieldType;

	k_mutex_lock(&sShadowLock, K_FOREVER);
	devtype = sSources[row.source].devtype;
	devnum = sSources[row.source].devnum;
	subtype = sSources[row.source].subtype;
	memcpy(label, sSources[row.source].label, sizeof(label));
	fieldId = row.fieldId;
	fieldType = row.fieldType;
	k_mutex_unlock(&sShadowLock);

	label[sizeof(label) - 1] = '\0';

	/*
	 * THE REAL VOCABULARY TYPE, not one re-derived from the Matter device
	 * type. This used to pass RADIANT_FIELD_OCCUPANCY when the device type
	 * was Occupancy Sensor and 0 otherwise, justified by "every other device
	 * type has no suffix anyway".
	 *
	 * That justification expired when radiant_naming.c gained a row for
	 * every series a source can carry. A 0 here would now miss "Temp",
	 * "Temp Min" and "Temp Max" and fall through to the "#<id>" backstop
	 * instead - three temperature endpoints reading "#33", "#39" and "#40".
	 * struct radiant_matter_endpoint has carried field_type all along, so
	 * Row simply keeps it and nothing is re-derived from anything.
	 */
	(void)radiant_naming_format(out, RADIANT_NAMING_MAX, devtype, devnum, subtype, label, fieldType, fieldId);
}

/* ------------------------------------------------------------------------ */
/* The shadow - pump thread side                                             */
/* ------------------------------------------------------------------------ */

/*
 * Row lookup. Caller holds sShadowLock.
 *
 * A ROW PENDING REMOVAL IS NOT A MATCH. radiant_matter.c frees an unbound
 * sensor's endpoint ids at once and hands them to the next sensor, while the
 * row here lives on until the next flush. Matching it would put the new
 * sensor's first values into the dying row, the flush would delete them with
 * it, and a change-only series (the derived occupancy outputs) would stay
 * missing until its next heartbeat. Skipping it sends the write to AllocRow(),
 * which reads the new owner from radiant_matter.c's table.
 */
Row *FindRow(uint16_t radiantEndpoint)
{
	for (Row &r : sRows) {
		if (r.used && !r.needRemove && r.radiantEndpoint == radiantEndpoint) {
			return &r;
		}
	}
	return nullptr;
}

/*
 * Allocates a shadow row for a radiant endpoint id, reading its (source,
 * field_id, device_type) out of radiant_matter.c's own table.
 *
 * THAT TABLE IS READ ONLY FROM THIS THREAD. radiant_matter.c's endpoint array
 * is written by matter_publish(), which runs on the bridge pump thread, and
 * this function is called from radiant_matter_attr_write(), which
 * matter_publish() calls - the same thread, inside the same call. Reading it
 * from the CHIP thread would be a race with no lock to take, which is why the
 * shadow copies what it needs instead of holding a pointer into it.
 */
Row *AllocRow(uint16_t radiantEndpoint)
{
	const struct radiant_matter_endpoint *e = nullptr;

	for (uint16_t i = 0; i < radiant_matter_endpoint_count(); i++) {
		const struct radiant_matter_endpoint *cand = radiant_matter_endpoint_at(i);

		if (cand != nullptr && cand->endpoint_id == radiantEndpoint) {
			e = cand;
			break;
		}
	}
	if (e == nullptr || e->source >= RADIANT_BINDING_MAX) {
		return nullptr;
	}

	/*
	 * NOT FOR AN UNBOUND SOURCE. FindRow() skips a row pending removal, so
	 * a sample of the departed sensor still queued on the bus, drained before
	 * radiant_matter.c applies the forget, would otherwise land here and
	 * build a fresh row for it - one with needRemove clear, which the next
	 * sensor to inherit that endpoint id would then write into. It also keeps
	 * a row from existing before ant_matter_binding_changed() has set the
	 * source's key, which CreateEndpointForRow() persists the endpoint under.
	 */
	if (!sSources[e->source].bound) {
		return nullptr;
	}

	for (Row &r : sRows) {
		if (r.used) {
			continue;
		}
		memset(&r, 0, sizeof(r));
		r.used = true;
		r.radiantEndpoint = radiantEndpoint;
		r.source = e->source;
		r.fieldId = e->field_id;
		r.fieldType = e->field_type;
		r.deviceType = e->device_type;
		r.derived = e->derived;
		r.chipEndpoint = kInvalidEndpointId;
		r.needCreate = true;
		return &r;
	}
	return nullptr;
}

bool ClusterIsServed(uint32_t cluster)
{
	switch (cluster) {
	case Clusters::OccupancySensing::Id:
	case Clusters::TemperatureMeasurement::Id:
	case Clusters::RelativeHumidityMeasurement::Id:
	case Clusters::PressureMeasurement::Id:
	/* Only ever written when radiant_matter_set_hr_passenger(true) is in
	 * effect - docs/radiant-bridge.md section 8.3b. */
	case Clusters::FlowMeasurement::Id:
		return true;
#if defined(CONFIG_RADIANT_MATTER_BIKE_LIGHT)
	/* A bike light's state (radiant_matter.c's light row). */
	case Clusters::OnOff::Id:
		return true;
#endif
	default:
		/* Power Source, today. See "WHAT THIS FILE DOES NOT DO". */
		return false;
	}
}

/* ------------------------------------------------------------------------ */
/* The flush - CHIP thread side                                              */
/* ------------------------------------------------------------------------ */

Nrf::MatterBridgedDevice *MakeDevice(uint16_t deviceType, const char *uniqueID, const char *label)
{
	switch (deviceType) {
	case RadiantMatter::kDeviceTypeOccupancySensor:
		return chip::Platform::New<OccupancySensorDevice>(uniqueID, label);
	case RadiantMatter::kDeviceTypeTemperatureSensor:
	case RadiantMatter::kDeviceTypeHumiditySensor:
	case RadiantMatter::kDeviceTypePressureSensor:
	case RadiantMatter::kDeviceTypeFlowSensor:
		return chip::Platform::New<MeasurementSensorDevice>(deviceType, uniqueID, label);
#if defined(CONFIG_RADIANT_MATTER_BIKE_LIGHT)
	case RadiantMatter::kDeviceTypeOnOffLight:
		return chip::Platform::New<OnOffLightDevice>(uniqueID, label);
#endif
	default:
		return nullptr;
	}
}

/* Rewrites the whole index/count pair after any add or remove: sStored, which
 * holds every stored record - including the ones this boot could not restore,
 * which BridgeManager's own list lacks - in creation order. Cheap (two
 * settings keys). The ids and the count are two writes, so a failure can leave
 * the ids written without the count. True only if both keys were written: a
 * removal deletes its record only then (ForgetStoredRecord()). The other
 * callers (a create, a rename that lists, the boot's write-back) only log a
 * failure: a record that is stored but not listed in flash is not restored,
 * which costs that endpoint at the next boot but never reserves a slot, and
 * the next successful write lists it. CHIP thread. */
bool PersistIndexes()
{
	if (!Nrf::BridgeStorageManager::Instance().StoreBridgedDevicesIndexes(sStored.idx, sStored.count) ||
	    !Nrf::BridgeStorageManager::Instance().StoreBridgedDevicesCount(sStored.count)) {
		LOG_ERR("matter: cannot persist bridged device list");
		return false;
	}
	return true;
}

/*
 * Deletes the stored record at `index` and drops it from the list.
 *
 * THE LIST NEVER NAMES A RECORD THAT IS GONE (review 2026-12-05, round 5).
 * Creation stores the record and then lists it; removal unlists it and then
 * deletes it. Deleting first left a window where a power loss kept the index
 * in the list with no record behind it. The next boot could not read that
 * record, so it reserved the slot as unreadable (RestoreFromList()), and
 * storage cannot tell a missing key from a failed read
 * (HasBridgedDevice()), so that reservation stayed for good. With the
 * bridge at its limit, the reservation counted as a device and the orphan
 * collector evicted an older, healthy endpoint to make room. In the other
 * order, a power loss leaves an unlisted record: nothing restores it, and
 * the next device created at that slot overwrites it. Only the probe, which
 * runs when the list itself is unreadable (RestoreBridgedDevices()), would
 * find it, and then it comes back as an unreachable, unclaimed endpoint
 * that the orphan collector can take.
 *
 * A FAILED LIST WRITE KEEPS THE RECORD (review 2026-12-08). The old list,
 * still naming `index`, stays in flash, so deleting the record then left the
 * same state as the power loss. The record is kept and `index` stays out of
 * sStored. The next boot restores it as an unclaimed endpoint only if flash
 * still lists it: a failed ids write leaves it listed, but if the ids landed
 * and the count failed it is not listed, and a later write this boot drops it
 * from flash too (an unlisted record, as above). Why
 * the index is not put back in sStored: bridge_storage_codec.h's
 * StoredIndexes::Forget(), which tests/matter_storage pins. CHIP thread.
 */
void ForgetStoredRecord(uint8_t index)
{
	const bool deleted = RadiantMatter::StoredIndexes::Forget(
		sStored, index, [](const decltype(sStored) &) { return PersistIndexes(); },
		[](uint8_t i) { (void)Nrf::BridgeStorageManager::Instance().RemoveBridgedDevice(i); });

	if (!deleted) {
		LOG_WRN("matter: stored record %u kept (list write failed; may restore unclaimed)", index);
	}
}

/*
 * BENCH FAULT INJECTION (src/matter/README.md, apps/dongle_thread/Kconfig's
 * CONFIG_ANT_DONGLE_MATTER_TEST_FAIL_RESTORE_*). Compiled out unless the index
 * is set; the release check refuses an image where it is. Each fault that
 * fires logs one "BENCH:" warning.
 */
#if defined(CONFIG_ANT_DONGLE_MATTER_TEST_FAIL_RESTORE_INDEX) && CONFIG_ANT_DONGLE_MATTER_TEST_FAIL_RESTORE_INDEX >= 0
#define ANT_BRIDGE_FAULT_INJECTION 1
constexpr uint8_t kFaultIndex = CONFIG_ANT_DONGLE_MATTER_TEST_FAIL_RESTORE_INDEX;
#ifdef CONFIG_ANT_DONGLE_MATTER_TEST_FAIL_RESTORE_ADD
constexpr bool kFaultAdd = true;
#else
constexpr bool kFaultAdd = false;
#endif
/* Reads of kFaultIndex failed so far this boot. */
uint32_t sFaultReads;
#endif

/* LoadBridgedDevice(), with the bench read fault. CHIP thread. */
bool LoadRecord(Nrf::BridgeStorageManager::BridgedDevice &stored, uint8_t index)
{
#ifdef ANT_BRIDGE_FAULT_INJECTION
	constexpr uint32_t kReads = CONFIG_ANT_DONGLE_MATTER_TEST_FAIL_RESTORE_READS;

	if (!kFaultAdd && index == kFaultIndex && (kReads == 0u || sFaultReads < kReads)) {
		sFaultReads++;
		if (kReads == 0u) {
			LOG_WRN("BENCH: read of stored bridged device %u failed on purpose (read %u; fails every time)",
				index, static_cast<unsigned int>(sFaultReads));
		} else {
			LOG_WRN("BENCH: read of stored bridged device %u failed on purpose (read %u of %u; then it clears)",
				index, static_cast<unsigned int>(sFaultReads), static_cast<unsigned int>(kReads));
		}
		return false;
	}
#endif
	return Nrf::BridgeStorageManager::Instance().LoadBridgedDevice(stored, index);
}

/*
 * The explicit-index AddBridgedDevices() for one device, with the bench add
 * fault. Takes ownership of both objects whatever happens, as
 * AddBridgedDevices() does. CHIP thread.
 */
CHIP_ERROR AddAtIndex(Nrf::MatterBridgedDevice *device, RadiantMatter::AntDataProvider *provider, uint8_t index,
		      uint16_t endpointId)
{
#ifdef ANT_BRIDGE_FAULT_INJECTION
	if (kFaultAdd && index == kFaultIndex) {
		LOG_WRN("BENCH: add of stored bridged device %u (endpoint %u) failed on purpose", index, endpointId);
		chip::Platform::Delete(device);
		chip::Platform::Delete(provider);
		return CHIP_ERROR_INTERNAL;
	}
#endif
	Nrf::MatterBridgedDevice *devices[] = { device };
	uint8_t pairIndexes[1] = { index };
	uint16_t endpointIds[1] = { endpointId };

	return Nrf::BridgeManager::Instance().AddBridgedDevices(devices, provider, 1, pairIndexes, endpointIds);
}

/*
 * THE ONE PATH FROM A STORED RECORD TO A LIVE ENDPOINT, shared by the boot
 * restore and the late rebuild (MaterializeRestored()): the provider and the
 * device, built UNREACHABLE, added at the record's own slot and endpoint id.
 * The provider, or nullptr (logged) with nothing left allocated. CHIP thread.
 *
 * Unreachable until its binding is confirmed: the endpoint has to come back -
 * Matter forbids reusing its id for a different device - but the binding it
 * belonged to may not have. The flush's FlushRestoredReachable() turns it
 * reachable once a bound source has its key (reachable means bound,
 * 2026-12-01), or an adopting row does.
 */
RadiantMatter::AntDataProvider *AddFromRecord(const Nrf::BridgeStorageManager::BridgedDevice &stored, uint8_t index)
{
	auto *provider = chip::Platform::New<RadiantMatter::AntDataProvider>(Nrf::BridgeManager::HandleUpdate,
									     Nrf::BridgeManager::HandleCommand);
	if (provider == nullptr) {
		LOG_ERR("matter: out of CHIP heap restoring endpoint %u", stored.mEndpointId);
		return nullptr;
	}

	Nrf::MatterBridgedDevice *device = MakeDevice(stored.mDeviceType, stored.mUniqueID, stored.mNodeLabel);
	if (device == nullptr) {
		chip::Platform::Delete(provider);
		LOG_WRN("matter: stored device type 0x%04x is not one this build serves", stored.mDeviceType);
		return nullptr;
	}

	static_cast<RadiantMatter::RadiantBridgedDevice *>(device)->SetReachable(false);

	if (AddAtIndex(device, provider, index, stored.mEndpointId) != CHIP_NO_ERROR) {
		LOG_ERR("matter: could not restore endpoint %u", stored.mEndpointId);
		return nullptr;
	}
	return provider;
}

/* Copies a readable record's identity into its entry. */
void FillIdentity(RestoredDevice &rd, const Nrf::BridgeStorageManager::BridgedDevice &stored)
{
	memset(rd.uniqueID, 0, sizeof(rd.uniqueID));
	memcpy(rd.uniqueID, stored.mUniqueID,
	       stored.mUniqueIDLength < sizeof(rd.uniqueID) ? stored.mUniqueIDLength : sizeof(rd.uniqueID) - 1);
	rd.endpointId = stored.mEndpointId;
	rd.deviceType = stored.mDeviceType;
	/* The decoder NUL-terminated mNodeLabel and capped its length below the
	 * array, so this hashes exactly the stored bytes. */
	rd.labelHash = RadiantMatter::LabelPersist::Hash(stored.mNodeLabel, stored.mNodeLabelLength);
}

/* Recounts the unreadable skipped records for the pacer (sUnreadable). CHIP
 * thread, after anything that can change the count. */
void NoteUnreadable()
{
	atomic_val_t n = 0;

	for (const RestoredDevice &rd : sRestored) {
		if (RadiantMatter::RebuildPolicy::WantsReread(rd.used, rd.live, rd.uniqueID)) {
			n++;
		}
	}
	atomic_set(&sUnreadable, n);
}

/*
 * Removes a restored, unclaimed entry and its stored record. A live one goes
 * by the removal sequence RemoveEndpointForRow() uses; BridgeManager frees
 * the device and its provider with the pair, so the entry's provider pointer
 * goes too. A skipped one (`live` false) has no endpoint: its record goes by
 * index and its slot reservation is released. Either way the index leaves
 * sStored and the list is persisted - this is the only way a stored record is
 * deleted. CHIP thread. False, with the entry left as it was, if
 * BridgeManager would not remove it; the caller then creates nothing this
 * pass and the 1 Hz retry asks again.
 */
bool RetireRestored(RestoredDevice &rd, const char *why)
{
	uint8_t pairIndex = rd.index;

	if (rd.live) {
		if (Nrf::BridgeManager::Instance().RemoveBridgedDevice(rd.endpointId, pairIndex) != CHIP_NO_ERROR) {
			LOG_ERR("matter: cannot remove stored endpoint %u (%s)", rd.endpointId, why);
			return false;
		}
	} else {
		Nrf::BridgeManager::Instance().ReleaseIndex(pairIndex);
	}
	ForgetStoredRecord(pairIndex);
	if (rd.uniqueID[0] != '\0') {
		LOG_INF("matter: removed stored endpoint %u (%s, type 0x%04x, index %u%s): %s", rd.endpointId,
			rd.uniqueID, rd.deviceType, pairIndex, rd.live ? "" : ", never restored", why);
	} else {
		LOG_INF("matter: removed unreadable stored record (index %u): %s", pairIndex, why);
	}
	rd.used = false;
	rd.live = false;
	rd.provider = nullptr;
	NoteUnreadable();
	return true;
}

/*
 * Rebuilds a skipped (not live) entry's endpoint now that a row wants it:
 * re-reads the record, checks it is still the one the entry describes, and
 * adds it at its own slot and endpoint id (AddFromRecord()). On success the
 * entry is live, its slot reservation is released, and adoption proceeds as
 * for any restored endpoint (Done). Failed (logged) if a step fails; the
 * caller counts it (RebuildPolicy).
 *
 * Changed if the record at rd.index now describes a different endpoint (id,
 * type or UniqueID): the entry takes the record's real identity, as the
 * re-read does, and goes through the same decision (SettleIdentity(): no
 * UniqueID, duplicate of a live row, disabled output, evicted key), so it may
 * be retired here; either way it is not this row's any more. Not counted as a
 * failure, so a later "rebuild failed" retirement can never delete a record
 * that is not the one the entry was made for. No writer in this tree changes
 * a reserved record, so this is a guard, not a path. CHIP thread.
 */
enum class Rebuild : uint8_t {
	Done,
	Failed,
	Changed,
};

/* Below, beside the re-read. */
void SettleIdentity(RestoredDevice &rd);

Rebuild MaterializeRestored(RestoredDevice &rd)
{
	Nrf::BridgeStorageManager::BridgedDevice stored;

	if (!LoadRecord(stored, rd.index)) {
		LOG_WRN("matter: stored endpoint %u (index %u) unreadable on rebuild", rd.endpointId, rd.index);
		return Rebuild::Failed;
	}
	if (stored.mEndpointId != rd.endpointId || stored.mDeviceType != rd.deviceType ||
	    strncmp(stored.mUniqueID, rd.uniqueID, sizeof(stored.mUniqueID)) != 0) {
		LOG_WRN("matter: stored record %u no longer holds endpoint %u (%s); now endpoint %u (%s), not rebuilt",
			rd.index, rd.endpointId, rd.uniqueID, stored.mEndpointId, stored.mUniqueID);
		FillIdentity(rd, stored);
		Nrf::BridgeManager::Instance().NoteEndpointId(rd.endpointId);
		rd.rebuildTries = 0;
		SettleIdentity(rd);
		NoteUnreadable();
		return Rebuild::Changed;
	}

	RadiantMatter::AntDataProvider *provider = AddFromRecord(stored, rd.index);

	if (provider == nullptr) {
		return Rebuild::Failed;
	}
	Nrf::BridgeManager::Instance().ReleaseIndex(rd.index);
	rd.live = true;
	rd.provider = provider;
	rd.labelHash = RadiantMatter::LabelPersist::Hash(stored.mNodeLabel, stored.mNodeLabelLength);
	rd.reachableSent = false;
	LOG_INF("matter: restored endpoint %u (%s, type 0x%04x, index %u) late: its sensor is back", rd.endpointId,
		rd.uniqueID, rd.deviceType, rd.index);
	return Rebuild::Done;
}

/*
 * True if a row that exists now has UniqueID `wanted`; with `created`, only
 * a row whose endpoint already exists counts. CHIP thread; takes the shadow
 * lock (the caller must not hold it). A row's identity fields do not change
 * while it is used.
 *
 * RowWouldAdopt(): a row that exists now - pending creation, possibly one this
 * flush pass reaches later - would adopt this restored entry. Such an entry is
 * not an orphan.
 */
bool RowHas(const char *wanted, bool created)
{
	char uniqueID[Nrf::MatterBridgedDevice::kUniqueIDSize + 1];
	bool match = false;

	k_mutex_lock(&sShadowLock, K_FOREVER);
	for (const Row &r : sRows) {
		if (!r.used || r.needRemove || (created && r.chipEndpoint == kInvalidEndpointId)) {
			continue;
		}
		RowUniqueID(uniqueID, sizeof(uniqueID), sSources[r.source].key, r);
		if (strcmp(uniqueID, wanted) == 0) {
			match = true;
			break;
		}
	}
	k_mutex_unlock(&sShadowLock);
	return match;
}

bool RowWouldAdopt(const RestoredDevice &rd)
{
	return RowHas(rd.uniqueID, false);
}

/*
 * Retires every unclaimed restored entry other than `keep` whose UniqueID is
 * `uniqueID` (bridge_storage_codec.h's Orphans::NextDuplicate: a build before
 * 2026-11-24 could store one UniqueID twice). False if one could not be
 * removed.
 */
bool RetireDuplicates(const char *uniqueID, int keep)
{
	int d;

	while ((d = RadiantMatter::Orphans::NextDuplicate(sRestored, ARRAY_SIZE(sRestored), uniqueID, keep)) !=
	       RadiantMatter::Orphans::kNone) {
		if (!RetireRestored(sRestored[d], "duplicate UniqueID")) {
			return false;
		}
	}
	return true;
}

/*
 * THE ORPHAN COLLECTOR (bridge_storage_codec.h's Orphans). Called by
 * CreateEndpointForRow() just before it creates, so it runs only when a row
 * actually needs a device. It removes the oldest unclaimed restored endpoint
 * that no current row would adopt (RowWouldAdopt()), and only when the bridge
 * has no free device slot: a sensor that is merely away keeps its endpoint
 * while there is room.
 *
 * HOW THE 1 Hz RETRY REACHES IT. A row whose creation failed keeps needCreate
 * set (FlushHandler), AnythingDirty() reports needCreate, and the pacer then
 * schedules a flush, which calls CreateEndpointForRow() and so this - every
 * second, for as long as the row waits. One orphan per attempt, and the
 * attempt that collects one creates in the slot it freed.
 *
 * A SKIPPED RECORD HOLDS A SLOT (its reservation) and counts as in use here;
 * it is collected oldest-first with the unclaimed live ones (owner ruling
 * 2026-12-05), since PickOldest sees every used, unclaimed entry.
 *
 * False if an orphan was found but could not be removed.
 */
bool CollectOrphanIfFull()
{
	uint8_t indexes[Nrf::BridgeManager::kMaxBridgedDevices];
	uint8_t inUse = 0;

	if (Nrf::BridgeManager::Instance().GetDevicesIndexes(indexes, sizeof(indexes), inUse) != CHIP_NO_ERROR ||
	    !RadiantMatter::Orphans::Needed(static_cast<size_t>(inUse) + Nrf::BridgeManager::Instance().ReservedCount(),
					    Nrf::BridgeManager::kMaxBridgedDevices)) {
		return true;
	}

	const int pick = RadiantMatter::Orphans::PickOldest(sRestored, ARRAY_SIZE(sRestored), RowWouldAdopt);

	if (pick == RadiantMatter::Orphans::kNone) {
		/* Full of live endpoints, or of restored ones a current row will
		 * adopt: nothing to collect, and the create below fails as it
		 * always did (create_failures) and retries. */
		return true;
	}
	return RetireRestored(sRestored[pick], "orphan collected, bridge full");
}

/*
 * Creates the CHIP endpoint for a shadow row, or adopts the one a previous
 * boot left behind. Runs on the CHIP thread. Returns true when it ADOPTED a
 * stored endpoint (built unreachable at boot): the flush then makes this pass
 * send Reachable and the label, before any attribute report can read the
 * device while it is still unreachable.
 */
bool CreateEndpointForRow(Row &row)
{
	char uniqueID[Nrf::MatterBridgedDevice::kUniqueIDSize + 1];
	char nodeLabel[RADIANT_NAMING_MAX];
	uint16_t deviceType;
	uint64_t key;

	k_mutex_lock(&sShadowLock, K_FOREVER);
	deviceType = row.deviceType;
	key = sSources[row.source].key;
	RowUniqueID(uniqueID, sizeof(uniqueID), key, row);
	k_mutex_unlock(&sShadowLock);

	ComposeLabel(nodeLabel, row);

	/* Adopt, if a previous boot stored this exact (sensor, field). This is
	 * the whole of trap 8's answer: the endpoint id comes back from
	 * storage, so a controller's entity survives a power cycle. */
	for (RestoredDevice &rd : sRestored) {
		if (!rd.used || rd.claimed || strcmp(rd.uniqueID, uniqueID) != 0) {
			continue;
		}
		if (rd.deviceType != deviceType) {
			/* Same sensor and field, different Matter device type.
			 * Matter forbids reusing an endpoint id for a
			 * different device, so the stored one is retired
			 * rather than repurposed - and RETIRED NOW, before the
			 * new endpoint exists. It used to be left in place, so
			 * the bridge then carried two endpoints with one
			 * UniqueID, which the spec forbids (UniqueID is unique
			 * per bridged device), until the next reboot restored
			 * both again. */
			LOG_WRN("matter: stored endpoint %u was device type 0x%04x, now 0x%04x - not reused",
				rd.endpointId, rd.deviceType, deviceType);
			if (!RetireRestored(rd, "device type changed")) {
				return false;
			}
			continue;
		}
		/*
		 * A RECORD THE BOOT SKIPPED comes back now, with its own endpoint
		 * id (owner ruling 2026-12-05). At most one attempt per call, so
		 * one per flush pass, and spaced by RebuildPolicy's backoff
		 * (2, 4, 8, 16 s after failures 1-4) so a passing CHIP-heap dip
		 * does not use them all up: a pass inside the backoff returns
		 * without trying, which leaves needCreate set. After
		 * RebuildPolicy::kMaxRebuildTries failures the original is given
		 * up: retired, and the loop goes on to create a new endpoint, so
		 * the sensor is not kept out until a reboot.
		 */
		if (!rd.live) {
			const uint32_t now = k_uptime_get_32();

			if (!RadiantMatter::RebuildPolicy::TryDue(rd.rebuildTries, rd.lastFailMs, now)) {
				return false;
			}
			switch (MaterializeRestored(rd)) {
			case Rebuild::Done:
				break;
			case Rebuild::Changed:
				/* Another endpoint's record now, kept or retired by
				 * SettleIdentity(). Kept with THIS row's UniqueID, it is
				 * this row's to adopt - RowHas() sees only rows with an
				 * endpoint, so SettleIdentity() could not tell - and
				 * creating here would give a second endpoint that
				 * UniqueID. Wait: the next pass rebuilds it (tries were
				 * reset), or retires it if the device type differs. */
				if (rd.used && strcmp(rd.uniqueID, uniqueID) == 0) {
					return false;
				}
				continue;
			case Rebuild::Failed:
				sCreateFailures++;
				rd.lastFailMs = now;
				if (!RadiantMatter::RebuildPolicy::Failed(rd.rebuildTries)) {
					LOG_WRN("matter: stored endpoint %u not rebuilt; %u tries left, next in %u s",
						rd.endpointId, RadiantMatter::RebuildPolicy::TriesLeft(rd.rebuildTries),
						static_cast<unsigned int>(
							RadiantMatter::RebuildPolicy::BackoffMs(rd.rebuildTries) / 1000u));
					return false;
				}
				LOG_WRN("matter: stored endpoint %u not rebuilt after %u tries: retired, %s gets a new "
					"endpoint",
					rd.endpointId, RadiantMatter::RebuildPolicy::kMaxRebuildTries, uniqueID);
				if (!RetireRestored(rd, "rebuild failed")) {
					return false;
				}
				continue;
			}
		}
		rd.claimed = true;
		k_mutex_lock(&sShadowLock, K_FOREVER);
		row.chipEndpoint = rd.endpointId;
		row.provider = rd.provider;
		row.storageIndex = rd.index;
		row.storageIndexValid = true;
		RadiantMatter::LabelPersist::Persisted(row.storedLabel, rd.labelHash);
		/*
		 * THE ADOPTION BRANCH RETURNS HERE, WHICH IS WHY THIS FLAG IS
		 * SET. The restored device was constructed from the NodeLabel
		 * that was in storage - the name last persisted, which need not
		 * be the one just composed: a rename over the per-boot budget
		 * (LabelPersist) or a failed write leaves the older name stored,
		 * and a store written by an image that named endpoints by their
		 * 18-character hex UniqueID holds that - and this early return
		 * discards the name just composed. Without the flag those
		 * endpoints would keep the stored name for the life of the
		 * device, since nothing else ever revisits a name. The flush
		 * pushes and re-persists the composed one instead.
		 */
		sSources[row.source].labelDirty = true;
		/* And Reachable: the restored device was built unreachable, and
		 * the bind-time reachableDirty has usually been consumed by a pass
		 * that ran before this row existed (an HR strap's derived rows
		 * appear >= 2 s after bind). The flush works from a pass-start
		 * copy; it refreshes this row's copy itself when this function reports
		 * the adoption, and leaves THESE flags set for the source's other
		 * rows, which pick them up on the next pass (AnythingDirty() sees them). */
		sSources[row.source].reachableDirty = true;
		k_mutex_unlock(&sShadowLock);
		LOG_INF("matter: adopted stored endpoint %u for %s", rd.endpointId, uniqueID);
		/* One endpoint per UniqueID: any other record a pre-2026-11-24
		 * build stored under it goes now, whatever its place in the
		 * stored order. The adoption stands either way. */
		if (!RetireDuplicates(uniqueID, static_cast<int>(&rd - sRestored))) {
			LOG_ERR("matter: duplicate of %s left in place", uniqueID);
		}
		return true;
	}

	/* No entry adopted: the loop retired every mismatched one with this
	 * UniqueID. Asked again so the invariant does not rest on the loop's
	 * shape - a new endpoint must never share a UniqueID with a record. */
	if (!RetireDuplicates(uniqueID, RadiantMatter::Orphans::kNone)) {
		return false;
	}

	/* Room first: on a full bridge the oldest unclaimed restored endpoint
	 * gives up its slot. See CollectOrphanIfFull(). */
	if (!CollectOrphanIfFull()) {
		sCreateFailures++;
		return false;
	}

	auto *provider = chip::Platform::New<RadiantMatter::AntDataProvider>(Nrf::BridgeManager::HandleUpdate,
									     Nrf::BridgeManager::HandleCommand);
	if (provider == nullptr) {
		sCreateFailures++;
		LOG_ERR("matter: out of CHIP heap creating a data provider (trap 10)");
		return false;
	}

	/* The composed name, never the UniqueID. A controller used to show
	 * "3f2a91c40e77b21205" for every endpoint of every sensor, because the
	 * only production bind site passes NULL for the label and this line
	 * fell back to the hex id. */
	Nrf::MatterBridgedDevice *device = MakeDevice(deviceType, uniqueID, nodeLabel);
	if (device == nullptr) {
		chip::Platform::Delete(provider);
		sCreateFailures++;
		LOG_ERR("matter: no bridged device type for 0x%04x", deviceType);
		return false;
	}

	Nrf::MatterBridgedDevice *devices[] = { device };
	uint8_t indexes[1] = { 0 };

	/* Takes ownership of both objects unconditionally, including on
	 * failure - see BridgeManager::AddDevices(). Nothing is deleted here. */
	CHIP_ERROR err = Nrf::BridgeManager::Instance().AddBridgedDevices(devices, provider, 1, indexes);

	if (err != CHIP_NO_ERROR) {
		sCreateFailures++;
		LOG_ERR("matter: AddBridgedDevices failed for %s: %" CHIP_ERROR_FORMAT, uniqueID, err.Format());
		return false;
	}

	EndpointId assigned = device->GetEndpointId();

	k_mutex_lock(&sShadowLock, K_FOREVER);
	row.chipEndpoint = assigned;
	row.provider = provider;
	row.storageIndex = indexes[0];
	row.storageIndexValid = true;
	k_mutex_unlock(&sShadowLock);

	Nrf::BridgeStorageManager::BridgedDevice stored;
	stored.mEndpointId = assigned;
	stored.mDeviceType = deviceType;
	/* Capped one short of each array so the record keeps a NUL and
	 * StoreBridgedDevice() accepts it (security review 2026-11-20 item 2).
	 * GetNodeLabel() is a char[32] that is not guaranteed NUL-terminated, so
	 * strnlen is also what keeps this read inside it. */
	stored.mUniqueIDLength = strnlen(uniqueID, sizeof(stored.mUniqueID) - 1);
	memcpy(stored.mUniqueID, uniqueID, stored.mUniqueIDLength);
	stored.mNodeLabelLength = strnlen(device->GetNodeLabel(), sizeof(stored.mNodeLabel) - 1);
	memcpy(stored.mNodeLabel, device->GetNodeLabel(), stored.mNodeLabelLength);
	stored.mUserData = nullptr;
	stored.mUserDataSize = 0;

	if (!Nrf::BridgeStorageManager::Instance().StoreBridgedDevice(stored, indexes[0])) {
		/* The endpoint exists and works; it just will not survive a
		 * reboot. Worth a line, not worth unwinding. */
		LOG_ERR("matter: endpoint %u created but not persisted", assigned);
	} else {
		/* Hashed from the record itself, so it covers exactly the bytes
		 * stored. Left unknown when the store failed: the first rename
		 * then writes. */
		RadiantMatter::LabelPersist::Persisted(
			row.storedLabel, RadiantMatter::LabelPersist::Hash(stored.mNodeLabel, stored.mNodeLabelLength));
		/* Listed only once its record is in storage. Cannot be full: a
		 * listed index is live or reserved, and this one was neither. */
		if (!sStored.Add(indexes[0])) {
			LOG_ERR("matter: stored device list full; endpoint %u will not be restored", assigned);
		}
		PersistIndexes();
	}

	/* The NodeLabel is in this line because it is the ONLY carrier a
	 * controller shows for a bridged device, and without a commissioned
	 * controller on the bench this log is the only place it can be read. */
	LOG_INF("matter: endpoint %u = radiant endpoint %u (source %u field %u, device type 0x%04x) \"%s\"",
		assigned, row.radiantEndpoint, static_cast<unsigned int>(row.source), row.fieldId, deviceType,
		nodeLabel);

	return false;
}

/*
 * Rewrites one stored endpoint record with a new NodeLabel. Runs on the CHIP
 * thread, from the flush.
 *
 * StoreBridgedDevice() used to run exactly once per endpoint, at creation. A
 * name that improves later - the FE-C subtype arriving after the endpoint
 * exists, or an adopted endpoint carrying a name from an older scheme - would
 * therefore be correct until the next power cycle and then revert, which is a
 * worse experience than never having improved.
 *
 * The caller decides WHETHER to write (LabelPersist: unchanged names and
 * renames past the per-boot budget are skipped). True if the record was
 * written.
 */
bool PersistRowLabel(const Row &row, const char *nodeLabel)
{
	Nrf::BridgeStorageManager::BridgedDevice stored;
	char uniqueID[Nrf::MatterBridgedDevice::kUniqueIDSize + 1];
	uint64_t key;

	if (!row.storageIndexValid) {
		return false;
	}

	k_mutex_lock(&sShadowLock, K_FOREVER);
	key = sSources[row.source].key;
	k_mutex_unlock(&sShadowLock);

	RowUniqueID(uniqueID, sizeof(uniqueID), key, row);

	stored.mEndpointId = row.chipEndpoint;
	stored.mDeviceType = row.deviceType;
	/* Capped as in the creation path above. */
	stored.mUniqueIDLength = strnlen(uniqueID, sizeof(stored.mUniqueID) - 1);
	memcpy(stored.mUniqueID, uniqueID, stored.mUniqueIDLength);
	stored.mNodeLabelLength = strnlen(nodeLabel, sizeof(stored.mNodeLabel) - 1);
	memcpy(stored.mNodeLabel, nodeLabel, stored.mNodeLabelLength);
	stored.mUserData = nullptr;
	stored.mUserDataSize = 0;

	if (!Nrf::BridgeStorageManager::Instance().StoreBridgedDevice(stored, row.storageIndex)) {
		/* The live name is already correct; only the next boot loses
		 * it. Worth a line, not worth unwinding. */
		LOG_ERR("matter: endpoint %u renamed but not re-persisted", row.chipEndpoint);
		return false;
	}
	/* The record is in storage now even if its first store failed at
	 * creation (which left it out of the list): list it, or the next boot
	 * would not restore it. The old list rebuilt from BridgeManager did this
	 * implicitly at the next add or remove.
	 *
	 * THE ONE EXCEPTION TO CREATION ORDER (review 2026-12-05, round 3): the
	 * index is appended NOW, so after a reboot this endpoint counts as newer
	 * than every endpoint created since its creation, and the orphan collector
	 * (Orphans::PickOldest) takes those before it. Accepted: it needs a failed
	 * first store, and costs only which unclaimed endpoint goes first when the
	 * bridge is full. */
	if (!sStored.Contains(row.storageIndex)) {
		if (sStored.Add(row.storageIndex)) {
			PersistIndexes();
		} else {
			LOG_ERR("matter: stored device list full; endpoint %u will not be restored", row.chipEndpoint);
		}
	}
	return true;
}

void RemoveEndpointForRow(Row &row)
{
	uint8_t pairIndex = 0;

	if (row.chipEndpoint != kInvalidEndpointId) {
		if (Nrf::BridgeManager::Instance().RemoveBridgedDevice(row.chipEndpoint, pairIndex) == CHIP_NO_ERROR) {
			ForgetStoredRecord(pairIndex);
			LOG_INF("matter: removed endpoint %u (unbind)", row.chipEndpoint);
		}
	}

	k_mutex_lock(&sShadowLock, K_FOREVER);
	memset(&row, 0, sizeof(row));
	k_mutex_unlock(&sShadowLock);
}

/*
 * THE EVICTION PURGE. An unbind removes its source's live rows (needRemove);
 * a sensor evicted after a reboot but before it was heard again has no rows,
 * only restored endpoints nobody has claimed, and those used to stay -
 * unreachable, a stale entity in the controller - until the bridge filled and
 * CollectOrphanIfFull() picked them. ant_matter_binding_changed() records the
 * source's key in sPurgeKeys (it runs on the self-channel thread and may not
 * touch CHIP); this, on the CHIP thread, retires every unclaimed restored
 * entry whose UniqueID parses to that key. A claimed entry belongs to a row,
 * which the unbind already marked.
 *
 * A re-bind before this pass takes the keys cancels the key outright
 * (binding_changed). A re-bind after it is covered only once the sensor has
 * a row (RowWouldAdopt() spares that entry); rows appear on the first
 * sample, so a sensor that comes back while this loop is blocked in a flash
 * write can still lose its remaining restored entries and get new endpoint
 * ids - the same outcome an unbind/re-bind already gives live rows. A retire that fails leaves the
 * entry to orphan collection, like an overflowed key. CHIP thread; takes the
 * shadow lock itself (the caller must not hold it).
 */
void PurgeEvictedRestored()
{
	RadiantMatter::Orphans::PurgeKeys<RADIANT_BINDING_MAX> owed;

	k_mutex_lock(&sShadowLock, K_FOREVER);
	owed = sPurgeKeys;
	sPurgeKeys.count = 0;
	sPurgeKeys.dropped = 0;
	k_mutex_unlock(&sShadowLock);

	if (owed.dropped > 0) {
		LOG_WRN("matter: %u evicted sensor(s) not purged (purge set full); their stored endpoints "
			"stay until adopted or collected as orphans",
			static_cast<unsigned int>(owed.dropped));
	}

	for (uint8_t k = 0; k < owed.count; k++) {
		size_t from = 0;
		int i;

		while ((i = RadiantMatter::Orphans::RestoredToPurgeForKey(sRestored, ARRAY_SIZE(sRestored), from,
									     owed.keys[k])) != RadiantMatter::Orphans::kNone) {
			from = static_cast<size_t>(i) + 1;
			if (!RowWouldAdopt(sRestored[i])) {
				(void)RetireRestored(sRestored[i], "sensor evicted before it was heard");
			}
		}
	}
}

/* True if `uniqueID`'s sensor was evicted while this entry's identity was
 * unknown (sEvicted). CHIP thread; takes the shadow lock itself. */
bool EvictedWhileUnknown(const char *uniqueID)
{
	k_mutex_lock(&sShadowLock, K_FOREVER);
	const bool held = sEvicted.HoldsUniqueID(uniqueID);
	k_mutex_unlock(&sShadowLock);
	return held;
}

/* Forgets the kept keys once no entry's identity is unknown: nothing is left
 * that they could still apply to. Once per flush pass, after the re-read. */
void ForgetEvictedIfSettled()
{
	if (atomic_get(&sUnreadable) > 0) {
		return;
	}
	k_mutex_lock(&sShadowLock, K_FOREVER);
	sEvicted.Clear();
	k_mutex_unlock(&sShadowLock);
}

/*
 * WHAT AN ENTRY BECOMES WHEN ITS IDENTITY FILLS (RebuildPolicy::DecideReread):
 * after the re-read below, and on the rebuild's Changed path
 * (MaterializeRestored()). Its endpoint id has been noted already
 * (BridgeManager::NoteEndpointId()), so a new device can never be handed it.
 *   - no UniqueID in the record: retired once, with a warning, rather than
 *     re-read every minute for ever;
 *   - THE KNOWN WINDOW: a sensor heard while its record was unreadable had no
 *     UniqueID to match, so it already has a new endpoint. The old record is
 *     then a second endpoint-to-be with the same UniqueID, so it is retired at
 *     once (RetireDuplicates()), never adopted;
 *   - a rule output this build no longer derives (the boot check it missed);
 *   - a sensor the user unbound while the identity was unknown (sEvicted: the
 *     eviction purge it missed). A sensor that is merely not bound NOW, or was
 *     released by a host takeover, keeps its entry.
 * CHIP thread; takes the shadow lock itself.
 */
void SettleIdentity(RestoredDevice &rd)
{
	const bool hasId = rd.uniqueID[0] != '\0';

	switch (RadiantMatter::RebuildPolicy::DecideReread(
		hasId, hasId && RowHas(rd.uniqueID, true),
		hasId && RadiantMatter::Orphans::RestoredToRetireAtBoot(&rd, 1, 0, radiant_rules_output_enabled) == 0,
		hasId && EvictedWhileUnknown(rd.uniqueID))) {
	case RadiantMatter::RebuildPolicy::Reread::Keep:
		break;
	case RadiantMatter::RebuildPolicy::Reread::NoUniqueID:
		LOG_WRN("matter: stored record %u has no UniqueID; nothing can adopt it", rd.index);
		(void)RetireRestored(rd, "record has no UniqueID");
		break;
	case RadiantMatter::RebuildPolicy::Reread::Duplicate:
		if (!RetireDuplicates(rd.uniqueID, RadiantMatter::Orphans::kNone)) {
			LOG_ERR("matter: duplicate of %s left in place", rd.uniqueID);
		}
		break;
	case RadiantMatter::RebuildPolicy::Reread::Disabled:
		(void)RetireRestored(rd, "rule output disabled in this build");
		break;
	case RadiantMatter::RebuildPolicy::Reread::Evicted:
		(void)RetireRestored(rd, "its sensor was evicted while the record was unreadable");
		break;
	}
}

/*
 * UNREADABLE RECORDS ARE READ AGAIN WHILE RUNNING (owner ruling 2026-12-05: a
 * device that comes back later is picked up without a reboot). Armed about
 * once a minute by the pacer (RebuildPolicy::RereadDue), and only while
 * sUnreadable says there is something to read; one settings read per waiting
 * record. A record that reads gets its identity, its endpoint id is noted
 * (BridgeManager::NoteEndpointId()), and SettleIdentity() decides whether it
 * stays - not live, until its sensor's row asks for it and
 * CreateEndpointForRow() rebuilds it - or is retired. CHIP thread.
 */
void RereadUnreadable()
{
	for (RestoredDevice &rd : sRestored) {
		Nrf::BridgeStorageManager::BridgedDevice stored;

		if (!RadiantMatter::RebuildPolicy::WantsReread(rd.used, rd.live, rd.uniqueID)) {
			continue;
		}
		if (!LoadRecord(stored, rd.index)) {
			LOG_DBG("matter: stored record %u still unreadable", rd.index);
			continue;
		}
		FillIdentity(rd, stored);
		Nrf::BridgeManager::Instance().NoteEndpointId(rd.endpointId);
		LOG_INF("matter: stored record %u readable again: endpoint %u (%s, type 0x%04x)", rd.index,
			rd.endpointId, rd.uniqueID, rd.deviceType);
		SettleIdentity(rd);
	}
	NoteUnreadable();
}

/*
 * REACHABLE MEANS BOUND, FOR THE ENDPOINTS NO ROW HAS CLAIMED YET (owner
 * decision 2026-12-01; bridge_storage_codec.h's RestoredReachable). A restored
 * endpoint is built unreachable, because its binding may not have come back.
 * When the binding did come back, the sensor is the user's and is only asleep,
 * so its endpoints read Reachable, with occupancy cleared and measured values
 * null (MeasurementSensorDevice starts null), until the first sample adopts
 * them. An unbind turns them unreachable again until the purge retires them.
 *
 * Armed by sRestoredReachDirty. Sends only changes, through the same batched
 * NotifyUpdateState() path the rows use. A claimed entry is skipped: its row
 * owns its Reachable. CHIP thread; takes the shadow lock itself.
 */
void FlushRestoredReachable()
{
	uint64_t bound[RADIANT_BINDING_MAX];
	size_t boundCount = 0;

	k_mutex_lock(&sShadowLock, K_FOREVER);
	if (!sRestoredReachDirty) {
		k_mutex_unlock(&sShadowLock);
		return;
	}
	sRestoredReachDirty = false;
	for (const SourceState &src : sSources) {
		if (src.bound) {
			bound[boundCount++] = src.key;
		}
	}
	k_mutex_unlock(&sShadowLock);

	for (RestoredDevice &rd : sRestored) {
		if (!rd.used || rd.claimed || rd.provider == nullptr) {
			continue;
		}
		bool r = RadiantMatter::Orphans::RestoredReachable(rd.uniqueID, bound, boundCount);

		if (r == rd.reachableSent) {
			continue;
		}
		rd.reachableSent = r;
		rd.provider->NotifyUpdateState(Clusters::BridgedDeviceBasicInformation::Id,
					       Clusters::BridgedDeviceBasicInformation::Attributes::Reachable::Id, &r,
					       sizeof(r));
		LOG_INF("matter: stored endpoint %u %s", rd.endpointId,
			r ? "reachable (its sensor is bound, not yet heard)" : "unreachable (its sensor is not bound)");
	}
}

void FlushHandler(intptr_t)
{
	/* Cleared first: a write landing during this pass must arm the next
	 * flush rather than be lost behind a flag that is still set. */
	atomic_set(&sFlushPending, 0);

	/* Never 0, which is a fresh Budget's pass (LabelPersist::Decide()). */
	if (++sFlushPass == 0u) {
		sFlushPass = 1u;
	}

	/*
	 * THE PER-SOURCE FLAGS ARE SNAPSHOTTED AND CLEARED HERE, IN ONE LOCK HOLD,
	 * and every row below reads the copy. They used to be read per row and
	 * cleared for every source at the end of the pass, so a reachability or
	 * label change (or a bind) landing while the pass was in
	 * CreateEndpointForRow() / PersistRowLabel() was erased unseen, and
	 * reachableDirty is set only on a CHANGE, so nothing repaired it. Now such
	 * a change stays dirty and the next pass sends it. Every flag consumer in
	 * the pass reads `snap`, never sSources; the producers (note_sample,
	 * binding_changed, the adoption branch of CreateEndpointForRow) only ever
	 * set flags under the lock, which is what the next pass picks up.
	 */
	struct SourceSnap {
		bool reachable;
		bool reachableDirty;
		bool labelDirty;
	};
	SourceSnap snap[RADIANT_BINDING_MAX];

	k_mutex_lock(&sShadowLock, K_FOREVER);
	for (uint32_t i = 0; i < RADIANT_BINDING_MAX; i++) {
		snap[i].reachable = sSources[i].reachable;
		snap[i].reachableDirty = sSources[i].reachableDirty;
		snap[i].labelDirty = sSources[i].labelDirty;
		sSources[i].reachableDirty = false;
		sSources[i].labelDirty = false;
	}
	k_mutex_unlock(&sShadowLock);

	/*
	 * REMOVALS FIRST, in a pass of their own. A sensor that inherits an
	 * unbound one's endpoint id gets a new row (see FindRow()), and that row
	 * can sit at a lower index than the dying one. In a single pass its CHIP
	 * endpoint would be created first, which on a same-sensor re-bind means
	 * two live endpoints with one UniqueID for the length of the pass. It
	 * also frees the row before anything wants it: sRows is sized exactly
	 * RADIANT_MATTER_MAX_ENDPOINTS. The loop below keeps its own needRemove
	 * branch, because an unbind can land between the two passes.
	 *
	 * NEEDREMOVE IS NEVER CLEARED BY HAND, here or below; only the memset at
	 * the end of RemoveEndpointForRow() clears it. Clearing it first left the
	 * row used && !needRemove for the whole removal - RemoveBridgedDevice()
	 * plus a settings write, milliseconds - and FindRow() would match it
	 * again: the next sensor's first value lands in the row and the memset
	 * wipes it, the very loss FindRow()'s skip exists to prevent.
	 */
	for (Row &row : sRows) {
		bool remove;

		k_mutex_lock(&sShadowLock, K_FOREVER);
		remove = row.used && row.needRemove;
		k_mutex_unlock(&sShadowLock);

		if (remove) {
			RemoveEndpointForRow(row);
		}
	}

	/* Then the unbound sources' restored endpoints, beside their rows'
	 * removal and before any creation below wants the slots. */
	PurgeEvictedRestored();
	FlushRestoredReachable();
	/* And the records that did not read at boot, when the pacer says so.
	 * Before the creations, so a row this pass can adopt one that reads. */
	if (atomic_cas(&sRereadDue, 1, 0)) {
		RereadUnreadable();
	}
	ForgetEvictedIfSettled();

	for (Row &row : sRows) {
		AttrCell pending[kMaxAttrsPerEndpoint];
		bool needCreate;
		bool needRemove;
		bool used;
		uint32_t source;
		bool adopted = false;

		k_mutex_lock(&sShadowLock, K_FOREVER);
		used = row.used;
		source = row.source;
		needCreate = row.needCreate;
		needRemove = row.needRemove;
		row.needCreate = false;
		for (uint8_t i = 0; i < kMaxAttrsPerEndpoint; i++) {
			pending[i] = row.attrs[i];
			row.attrs[i].dirty = false;
		}
		k_mutex_unlock(&sShadowLock);

		if (!used) {
			continue;
		}

		if (needRemove) {
			RemoveEndpointForRow(row);
			continue;
		}

		if (needCreate) {
			adopted = CreateEndpointForRow(row);
		}

		/* Re-read the pointer: CreateEndpointForRow() may have set it,
		 * or may have failed and left it null. A row with no provider
		 * keeps accumulating values and will be retried, because every
		 * write re-dirties its cell. */
		k_mutex_lock(&sShadowLock, K_FOREVER);
		RadiantMatter::AntDataProvider *provider = row.provider;
		if (adopted) {
			/* A restored device was built UNREACHABLE and carries a stored
			 * name. This row's attribute writes below would otherwise go
			 * out while it is still unreachable, and a report that fires
			 * before the next pass fails its read (bridge_manager
			 * VerifyOrReturnError(GetIsReachable())) and consumes the
			 * dirty mark: once-only values are then not re-sent. So Reachable
			 * and the label go out in THIS pass, from the live state.
			 * sSources' own flags (set by the adoption) stay set, so the
			 * source's other rows get theirs next pass. */
			snap[source].reachable = sSources[source].reachable;
			snap[source].reachableDirty = true;
			snap[source].labelDirty = true;
		}
		bool reachable = snap[source].reachable;
		bool reachableDirty = snap[source].reachableDirty;
		bool labelDirty = snap[source].labelDirty;
		if (needCreate && !adopted && provider != nullptr) {
			/* A FRESH CREATE sends Reachable too, for this row only. The
			 * device's own initial state is whatever its constructor chose,
			 * and the bind-time flag has usually been consumed by an
			 * earlier pass, so nothing else would correct a device that
			 * starts out of step with the binding (a retried create, or
			 * a bind racing the create). */
			reachable = sSources[source].reachable;
			reachableDirty = true;
		}
		k_mutex_unlock(&sShadowLock);

		if (provider == nullptr) {
			if (needCreate) {
				/* Ask again next second rather than never - and give
				 * back the values this pass took out of the shadow, or
				 * a change-only series (the derived occupancy outputs)
				 * comes up empty. A write that landed since is newer
				 * and already dirty. */
				k_mutex_lock(&sShadowLock, K_FOREVER);
				row.needCreate = true;
				for (uint8_t i = 0; i < kMaxAttrsPerEndpoint; i++) {
					if (pending[i].used && pending[i].dirty) {
						row.attrs[i].dirty = true;
					}
				}
				k_mutex_unlock(&sShadowLock);
			}
			continue;
		}

		for (const AttrCell &cell : pending) {
			if (!cell.used || !cell.dirty) {
				continue;
			}
			int64_t value = cell.value;

			/* TEMPORARY, package G items 3/4: nothing on this path
			 * logged an individual attribute write, so "the pipeline
			 * runs end to end" was not a measurement. One line per
			 * write, at the 1 Hz flush pace (post-deadband/heartbeat),
			 * not per sample - see docs/evidence/matter/hardware-bringup.md. */
			if (value == RADIANT_MATTER_VALUE_NULL) {
				LOG_INF("matter: chip endpoint %u cluster 0x%04x attr 0x%04x <- null (stale)",
					row.chipEndpoint, static_cast<unsigned int>(cell.cluster),
					static_cast<unsigned int>(cell.attribute));
			} else {
				LOG_INF("matter: chip endpoint %u cluster 0x%04x attr 0x%04x <- %lld",
					row.chipEndpoint, static_cast<unsigned int>(cell.cluster),
					static_cast<unsigned int>(cell.attribute), static_cast<long long>(value));
			}

			/* int64_t and sizeof(int64_t), always. The device
			 * narrows and refuses what does not fit - see
			 * bridged_device_types/radiant_bridged_device.h. */
			provider->NotifyUpdateState(cell.cluster, cell.attribute, &value, sizeof(value));
		}

		if (labelDirty) {
			/*
			 * THE LATE RENAME. Two things make it necessary: the
			 * FE-C equipment type is learned from traffic and may
			 * arrive after the endpoint exists, and an adopted
			 * endpoint comes back from storage with whatever name
			 * the boot that created it chose.
			 *
			 * The same batched path Reachable uses, one line above,
			 * and for the same reasons - no CHIP heap allocation
			 * and no second hop onto this thread.
			 *
			 * NOT the AttrCell shadow: that is int64_t only, and a
			 * string does not fit in it. NOT emberAfWriteAttribute()
			 * either: that path is gated on the endpoint being
			 * reachable and expects Pascal-string framing, whereas
			 * this one lands in HandleWriteDeviceBasicInformation()
			 * -> SetNodeLabel(), which takes a plain pointer and a
			 * length. The length excludes the NUL deliberately:
			 * SetNodeLabel() memsets its 32-byte buffer first, so a
			 * 31-character name is still terminated, and passing
			 * the NUL would make a full-length name one byte too
			 * long for a memcpy that does not check.
			 */
			char nodeLabel[RADIANT_NAMING_MAX];

			ComposeLabel(nodeLabel, row);
			provider->NotifyUpdateState(Clusters::BridgedDeviceBasicInformation::Id,
						    Clusters::BridgedDeviceBasicInformation::Attributes::NodeLabel::Id,
						    nodeLabel, strlen(nodeLabel));

			/*
			 * THE WRITE IS BOUNDED, the live name above is not
			 * (security review 2026-11-22). A spoofed page 16
			 * alternating the equipment type used to rewrite every
			 * row's record every second. Now a name equal to the
			 * stored one writes nothing - which also spares every
			 * adopted row a rewrite at every boot - and a source gets
			 * LabelPersist::kMaxPersistedRenamesPerSource renames per
			 * boot; past that the next boot restores the stored name.
			 */
			uint32_t h = RadiantMatter::LabelPersist::Hash(nodeLabel, kStoredLabelMax);

			switch (RadiantMatter::LabelPersist::Decide(row.storedLabel, h, sRenameBudget[source], sFlushPass)) {
			case RadiantMatter::LabelPersist::Decision::Persist:
				if (PersistRowLabel(row, nodeLabel)) {
					RadiantMatter::LabelPersist::Persisted(row.storedLabel, h);
				}
				LOG_INF("matter: endpoint %u renamed to \"%s\"", row.chipEndpoint, nodeLabel);
				break;
			case RadiantMatter::LabelPersist::Decision::Unchanged:
				LOG_INF("matter: endpoint %u named \"%s\" (stored name unchanged)", row.chipEndpoint,
					nodeLabel);
				break;
			case RadiantMatter::LabelPersist::Decision::OverBudget:
				/* Once per source per boot at WRN: past this it
				 * is the attack's own rate, one line a second. */
				if (!sRenameBudgetWarned[source]) {
					sRenameBudgetWarned[source] = true;
					LOG_WRN("matter: source %u renamed past %u persisted renames this boot; "
						"names now live-only until reboot",
						static_cast<unsigned int>(source),
						RadiantMatter::LabelPersist::kMaxPersistedRenamesPerSource);
				}
				LOG_DBG("matter: endpoint %u renamed to \"%s\", not persisted (rename budget spent)",
					row.chipEndpoint, nodeLabel);
				break;
			}
		}

		if (reachableDirty) {
			bool r = reachable;

			/* NOT NotifyReachableStatusChange(): that allocates a
			 * context out of the CHIP heap and schedules another
			 * pass onto this same thread. We are already on it. */
			provider->NotifyUpdateState(Clusters::BridgedDeviceBasicInformation::Id,
						    Clusters::BridgedDeviceBasicInformation::Attributes::Reachable::Id,
						    &r, sizeof(r));
		}
	}
	/* No end-of-pass clear: the flags were cleared with the snapshot. */
}

bool AnythingDirty()
{
	bool dirty = false;

	k_mutex_lock(&sShadowLock, K_FOREVER);
	for (const Row &row : sRows) {
		if (!row.used) {
			continue;
		}
		if (row.needCreate || row.needRemove) {
			dirty = true;
			break;
		}
		for (const AttrCell &cell : row.attrs) {
			if (cell.used && cell.dirty) {
				dirty = true;
				break;
			}
		}
		if (dirty) {
			break;
		}
	}
	if (!dirty && (sPurgeKeys.Pending() || sRestoredReachDirty || atomic_get(&sRereadDue) != 0)) {
		dirty = true;
	}
	if (!dirty) {
		for (const SourceState &s : sSources) {
			if (s.reachableDirty || s.labelDirty) {
				dirty = true;
				break;
			}
		}
	}
	k_mutex_unlock(&sShadowLock);
	return dirty;
}

/*
 * THE 1 Hz PACER, and it is a delayable work item rather than a thread or a
 * k_timer for two reasons: a k_timer handler runs in ISR context and
 * ScheduleWork()'s queue put is not something to do from there on a whim, and
 * a thread would cost a stack for something that runs for microseconds.
 *
 * It reschedules itself unconditionally rather than being armed by a write, so
 * that the LAST change before a sensor goes quiet is still flushed. A pacer
 * armed by writes would leave a final value sitting in the shadow forever.
 */
void FlushTimerHandler(struct k_work *work)
{
	ARG_UNUSED(work);

	if (AnythingDirty() && atomic_cas(&sFlushPending, 0, 1)) {
		if (DeviceLayer::PlatformMgr().ScheduleWork(FlushHandler, 0) != CHIP_NO_ERROR) {
			atomic_set(&sFlushPending, 0);
		}
	}

#ifdef CONFIG_ANT_DONGLE_MATTER_DISCOVERY_SWITCH
	/* The ANT+ Discovery switch follows the pairing window at this pace. */
	RadiantMatter::DiscoverySwitchTick();
#endif

	/* Once a minute, the stored records that did not read are read again
	 * (RereadUnreadable()): armed here, run by the next flush. */
	++sPacerTicks;
	if (RadiantMatter::RebuildPolicy::RereadDue(sPacerTicks) &&
	    atomic_get(&sUnreadable) > 0) {
		atomic_set(&sRereadDue, 1);
	}

	/* The three counters, once a minute and only when non-zero. Each one is
	 * a thing a user would otherwise experience as "an entity that never
	 * appeared" with nothing anywhere to explain it. */
	if ((sPacerTicks % 60u) == 0u && (sDeclinedClusterWrites | sNoAttrSlot | sCreateFailures) != 0u) {
		LOG_WRN("matter: declined_cluster_writes %u (battery/Power Source is not served - see "
			"ant_bridge.cpp), no_attr_slot %u, create_failures %u",
			sDeclinedClusterWrites, sNoAttrSlot, sCreateFailures);
	}

	k_work_schedule(&sFlushTimer, K_MSEC(kFlushPeriodMs));
}

/* ------------------------------------------------------------------------ */
/* Restore                                                                   */
/* ------------------------------------------------------------------------ */

/*
 * The restore proper, at boot (RestoreBridgedDevices(), inside
 * BridgeManager::Init()), from the list that loaded or the one the probe
 * rebuilt. `writeBack`: persist the list once even if Sanitize() dropped
 * nothing (a rebuilt list). CHIP thread.
 */
void RestoreFromList(const uint8_t *indexes, size_t indexesCount, bool writeBack)
{
	/*
	 * THE STORED LIST IS THE RECORD OF WHAT IS STORED (bridge_storage_codec.h's
	 * StoredIndexes), cleaned of indexes that can never restore and of
	 * repeats. Every index left in it keeps its place, restored or not.
	 */
	const bool dropped = RadiantMatter::StoredIndexes::Sanitize(indexes, indexesCount,
								     Nrf::BridgeManager::kMaxBridgedDevices, sStored);
	if (dropped) {
		/* A size or shape fault: fixed now, by keeping what can restore
		 * and writing that back below. */
		LOG_ERR("matter: stored device list had %u entries, %u usable (out of range or repeated)",
			static_cast<unsigned int>(indexesCount), sStored.count);
	}

	for (uint8_t i = 0; i < sStored.count && i < ARRAY_SIZE(sRestored); i++) {
		Nrf::BridgeStorageManager::BridgedDevice stored;
		const uint8_t index = sStored.idx[i];
		RestoredDevice &rd = sRestored[i];

		memset(&rd, 0, sizeof(rd));
		rd.used = true;
		rd.index = index;

		/*
		 * A RECORD THAT DOES NOT RESTORE IS KEPT, NOT DROPPED (2026-12-05).
		 * Its entry stays (not live, no provider), its index stays in
		 * sStored and BridgeManager reserves its slot, so no new endpoint
		 * can take the slot and overwrite the record. A later boot, or its
		 * sensor coming back this boot (CreateEndpointForRow()), restores it
		 * with its own endpoint id; only a retirement deletes it.
		 *
		 * One such record is not a reason to abandon the rest, and it is
		 * certainly not a reason to fail BridgeManager::Init() - which is
		 * what returning an error here would do, leaving the bridge with no
		 * aggregator at all.
		 */
		if (!LoadRecord(stored, index)) {
			Nrf::BridgeManager::Instance().ReserveIndex(index);
			LOG_WRN("matter: stored bridged device %u unreadable - skipped, slot kept; read again each minute",
				index);
			continue;
		}
		FillIdentity(rd, stored);
		/* The id is this record's whether or not it restores: raise the
		 * next-id counter past it first (review 2026-12-05), so a skipped
		 * record's id is covered by the mark the boot writes back - even on
		 * a store with no mark key - and never handed to a new device. */
		Nrf::BridgeManager::Instance().NoteEndpointId(rd.endpointId);

		RadiantMatter::AntDataProvider *provider = AddFromRecord(stored, index);

		if (provider == nullptr) {
			Nrf::BridgeManager::Instance().ReserveIndex(index);
			LOG_WRN("matter: stored endpoint %u (%s, index %u) skipped, slot kept until its sensor is heard",
				rd.endpointId, rd.uniqueID, index);
			continue;
		}
		rd.live = true;
		rd.provider = provider;

		LOG_INF("matter: restored endpoint %u (%s, type 0x%04x)", rd.endpointId, rd.uniqueID, rd.deviceType);
	}
	NoteUnreadable();

	/*
	 * DISABLED OUTPUTS (bridge_storage_codec.h's RestoredToRetireAtBoot). A
	 * rule output this build does not derive - a per-output Kconfig turned
	 * off since the record was stored, or the rules sink not built - can
	 * never claim its endpoint, so it is retired now rather than left
	 * unreachable until the bridge fills. RetireRestored() logs each one;
	 * a skipped record with a readable UniqueID is retired the same way.
	 * After the loop, so every entry exists when the first retirement
	 * persists sStored (which, unlike BridgeManager's list, already holds
	 * every stored index from the start).
	 */
	bool persisted = false;
	{
		size_t from = 0;
		int i;

		while ((i = RadiantMatter::Orphans::RestoredToRetireAtBoot(sRestored, ARRAY_SIZE(sRestored), from,
									      radiant_rules_output_enabled)) !=
		       RadiantMatter::Orphans::kNone) {
			from = static_cast<size_t>(i) + 1;
			persisted |= RetireRestored(sRestored[i], "rule output disabled in this build");
		}
	}

	/* An unchanged boot writes nothing. One that cleaned or rebuilt the list
	 * writes it once (unless a retirement above already did). */
	if ((dropped || writeBack) && !persisted) {
		PersistIndexes();
	}

	/* The restored bindings may already be loaded: the first flush decides
	 * which restored endpoints read reachable. */
	k_mutex_lock(&sShadowLock, K_FOREVER);
	sRestoredReachDirty = true;
	k_mutex_unlock(&sShadowLock);
}

/*
 * Reads br/brd_ids, telling a missing list from an unreadable one
 * (bridge_storage_codec.h's StoredIndexes::Classify()), into a buffer that
 * holds any list an image can write (kReadBytes): a longer list than this
 * build's slots loads and Sanitize() cuts it down. Boot only, CHIP thread.
 */
CHIP_ERROR RestoreBridgedDevices()
{
	uint8_t indexes[RadiantMatter::StoredIndexes::kReadBytes] = { 0 };
	size_t indexesCount = 0;

	switch (Nrf::BridgeStorageManager::Instance().LoadBridgedDevicesList(
		indexes, static_cast<uint8_t>(sizeof(indexes)), indexesCount)) {
	case RadiantMatter::StoredIndexes::ListLoad::Absent:
		LOG_INF("matter: no bridged devices in storage");
		return CHIP_NO_ERROR;
	case RadiantMatter::StoredIndexes::ListLoad::Unreadable: {
		/* Not "no devices": a list written over this one, or a create
		 * in a slot it names, could lose stored records. Rebuilt from the
		 * record keys that exist (StoredIndexes::Probe()), restored as
		 * usual - a record that does not load is skipped and its slot
		 * reserved - and written back once. Not a reason to fail Init(). */
		RadiantMatter::StoredIndexes::List<Nrf::BridgeManager::kMaxBridgedDevices> probed;

		(void)RadiantMatter::StoredIndexes::Probe(
			Nrf::BridgeManager::kMaxBridgedDevices,
			[](uint8_t i) { return Nrf::BridgeStorageManager::Instance().HasBridgedDevice(i); }, probed);
		LOG_ERR("matter: stored device list unreadable; rebuilt from the %u stored records found, in slot "
			"order (creation order is lost: orphan collection may take a newer endpoint first)",
			probed.count);
		RestoreFromList(probed.idx, probed.count, true);
		return CHIP_NO_ERROR;
	}
	case RadiantMatter::StoredIndexes::ListLoad::Loaded:
		break;
	}

	RestoreFromList(indexes, indexesCount, false);
	return CHIP_NO_ERROR;
}

} /* namespace */

/* ------------------------------------------------------------------------ */
/* Public entry points                                                       */
/* ------------------------------------------------------------------------ */

namespace RadiantMatter
{

/*
 * Runs on the CHIP thread, from InitData::mPostServerInitClbk, which is after
 * Server::Init() and is the ONLY legal place to create dynamic endpoints:
 * emberAfSetDynamicEndpoint() writes into tables that
 * emberAfEndpointConfigure() - called from Server::Init() - has to have set up
 * first, and the reporting engine it notifies does not exist before that.
 */
CHIP_ERROR PostServerInit()
{
	CHIP_ERROR err = Nrf::BridgeManager::Instance().Init(RestoreBridgedDevices);

	if (err != CHIP_NO_ERROR) {
		/* A refused bridge store (bridge_storage_codec.h, StoreStartup and
		 * NoFabricClear). With the flush timer never armed no bridged
		 * endpoint is created. Not returned: NCS would stop the rest of the
		 * server's start for a node that commissions and serves its fixed
		 * endpoints. */
		LOG_ERR("matter: no sensors shown, bridge store refused: %" CHIP_ERROR_FORMAT
			". Remove the bridge from its controllers or hold sw0 for 20 s", err.Format());
		return CHIP_NO_ERROR;
	}

	k_work_init_delayable(&sFlushTimer, FlushTimerHandler);
	k_work_schedule(&sFlushTimer, K_MSEC(kFlushPeriodMs));

	LOG_INF("matter: ANT bridge ready (%u endpoints max, aggregator on endpoint %u)",
		static_cast<unsigned int>(RADIANT_MATTER_MAX_ENDPOINTS),
		static_cast<unsigned int>(Nrf::BridgeManager::kAggregatorEndpointId));
	return CHIP_NO_ERROR;
}

} /* namespace RadiantMatter */

/*
 * THE SEAM. radiant_matter.c declares this __weak and calls it for every
 * attribute of every mapped field; this is the strong definition that a Matter
 * image provides. C linkage, because the declaration is in a C header.
 *
 * RUNS ON THE BRIDGE PUMP THREAD (priority 7), inside
 * radiant_bridge_drain(). It must not block for long and must not touch CHIP.
 * All it does is copy into the shadow.
 */
extern "C" void radiant_matter_attr_write(uint16_t endpoint_id, uint32_t cluster, uint32_t attribute, int64_t value)
{
	if (!ClusterIsServed(cluster)) {
		sDeclinedClusterWrites++;
		return;
	}

	k_mutex_lock(&sShadowLock, K_FOREVER);

	Row *row = FindRow(endpoint_id);

	if (row == nullptr) {
		row = AllocRow(endpoint_id);
		if (row == nullptr) {
			/* Dropped, and radiant_matter.c's deadband has already
			 * recorded it as published, so a change-only series waits for
			 * its heartbeat - and a constant (OccupancySensorType,
			 * pressure's Scale), written once at endpoint creation, is
			 * lost for the endpoint's life. Known ways in: sRows full
			 * while a dying row awaits the flush (only at table
			 * capacity), and a departed sensor's sample drained in the
			 * gap between ant_matter_binding_changed() and
			 * radiant_matter_forget_source(), which is correct to drop.
			 * self_channels.c announces a bind BEFORE attributing traffic
			 * and radiant_matter.c creates nothing for a forgotten source,
			 * which is what keeps a live sensor out of this branch. */
			k_mutex_unlock(&sShadowLock);
			return;
		}
	}

	AttrCell *cell = nullptr;

	for (AttrCell &c : row->attrs) {
		if (c.used && c.cluster == cluster && c.attribute == attribute) {
			cell = &c;
			break;
		}
		if (!c.used && cell == nullptr) {
			cell = &c;
		}
	}
	if (cell == nullptr) {
		sNoAttrSlot++;
		k_mutex_unlock(&sShadowLock);
		return;
	}

	cell->used = true;
	cell->cluster = cluster;
	cell->attribute = attribute;
	cell->value = value;
	/*
	 * DIRTY UNCONDITIONALLY, even when the value is unchanged. The
	 * deadband is radiant_matter.c's and it has already run - including
	 * the heartbeat, which exists precisely so that an unchanged value is
	 * re-reported periodically. Suppressing an identical value here would
	 * silently undo the heartbeat one layer below.
	 */
	cell->dirty = true;

	k_mutex_unlock(&sShadowLock);
}

/*
 * The FE-C equipment type's field_id, hardcoded with the citation rather than
 * by including radiant_power_adapter.h - the same way radiant_rules.c spells
 * FEC_STATE_IN_USE, and for the same reason: this file is above the profile
 * decoders and has no business pulling a page codec's header in.
 *
 * radiant_power_adapter.h: RADIANT_POWER_FIELD_FEC_TYPE = 0x0D, posted as
 * RADIANT_FIELD_ENUM_GENERIC from FE-C page 16 byte 1 (Table 8-8).
 */
constexpr uint8_t kFecTypeFieldId = 0x0Du;
constexpr uint8_t kFecDeviceType = 0x11u;

extern "C" void ant_matter_note_sample(uint32_t source, uint8_t flags, uint8_t field_type, uint8_t field_id,
				       int64_t raw)
{
	/* The STALE flag is not read here any more: see the end of this function. */
	ARG_UNUSED(flags);

	if (source >= RADIANT_BINDING_MAX) {
		return;
	}

	k_mutex_lock(&sShadowLock, K_FOREVER);

	/*
	 * THE SUBTYPE, AND IT IS GATED ON THE BINDING'S DEVICE TYPE TOO. Field
	 * ids 0x00-0x1F belong to whichever profile adapter owns the source
	 * (radiant_bridge.h's allocation block), so 0x0D means "equipment type"
	 * only on an FE-C binding; on any other device type it is some other
	 * adapter's series and must not be read as one.
	 */
	if (field_type == RADIANT_FIELD_ENUM_GENERIC && field_id == kFecTypeFieldId &&
	    sSources[source].devtype == kFecDeviceType && raw >= 0 && raw <= UINT8_MAX) {
		uint8_t subtype = static_cast<uint8_t>(raw);

		if (sSources[source].subtype != subtype) {
			sSources[source].subtype = subtype;
			/* Only when it CHANGES - a treadmill repeats this
			 * value four times a second, and a rename per message
			 * would be a report storm on every controller
			 * subscribed to NodeLabel. */
			sSources[source].labelDirty = true;
		}
	}

#if defined(CONFIG_RADIANT_MATTER_BIKE_LIGHT)
	/* A bike light's mode, gated on the device type like the subtype. Off
	 * (0) is not remembered: On resumes the mode the light was last on in. */
	if (field_type == RADIANT_FIELD_ENUM_GENERIC && field_id == RADIANT_LIGHT_FIELD_MODE &&
	    sSources[source].devtype == RADIANT_PROFILE_LIGHT_DEVICE_TYPE && raw >= 1 &&
	    raw <= RADIANT_PROFILE_LIGHT_MODE_CUSTOM_LAST) {
		sSources[source].lightOnMode = static_cast<uint8_t>(raw);
	}
#endif

	/*
	 * NO REACHABILITY HERE (owner decision 2026-12-01). Reachable means
	 * BOUND, and only ant_matter_binding_changed() writes it. A STALE sample
	 * is a sensor asleep, not a sensor gone: Apple Home shows an unreachable
	 * bridged node as "No Response", which a strap on the hook or a
	 * trainer in standby is not. Absence is carried by the values instead -
	 * the rules engine clears the occupancy outputs at the stale edge, and
	 * radiant_matter.c writes measured values null.
	 *
	 * (This also retired a bug: the rules engine's DERIVED Worn/Active=0
	 * sample at the stale edge is not itself STALE, so it used to flip
	 * Reachable straight back to true.)
	 */
	k_mutex_unlock(&sShadowLock);
}

/*
 * A USER unbind is coming (bridge_app.h): the self channels call this just
 * before binding_changed(source, NULL) for a long press or a window eviction,
 * never for a host-takeover release. While a skipped record's identity is
 * unknown its sensor's key goes into sEvicted (EvictedKeys), which is all
 * that tells the two apart here. Self-channel thread.
 */
extern "C" void self_channels_on_user_unbind(uint32_t source)
{
	bool lost = false;

	if (source >= RADIANT_BINDING_MAX) {
		return;
	}
	k_mutex_lock(&sShadowLock, K_FOREVER);
	if (sSources[source].bound && atomic_get(&sUnreadable) > 0) {
		lost = !sEvicted.Add(sSources[source].key);
	}
	k_mutex_unlock(&sShadowLock);
	if (lost) {
		LOG_WRN("matter: evicted-key ring full; the oldest evicted sensor is forgotten - its unread stored "
			"records stay until adopted or collected as orphans");
	}
}

extern "C" void ant_matter_binding_changed(uint32_t source, const struct radiant_binding *b)
{
	if (source >= RADIANT_BINDING_MAX) {
		return;
	}

	k_mutex_lock(&sShadowLock, K_FOREVER);

	if (b == nullptr) {
		/*
		 * UNBIND, AND THIS IS THE ONLY PATH THAT REMOVES A LIVE ROW'S
		 * ENDPOINT (see ant_matter.h). Restored endpoints nobody claimed
		 * have three more ways out, all on the CHIP thread: the orphan
		 * collector when the bridge is full, boot retirement of a
		 * disabled rule output (RestoreBridgedDevices()), and the purge
		 * this unbind arms below (PurgeEvictedRestored()).
		 *
		 * THE PURGE KEY IS READ HERE, BEFORE ANYTHING CAN OVERWRITE IT:
		 * sSources[source].key is rewritten by the next bind of this
		 * slot, possibly by a different sensor. Only a bound source has
		 * a key worth purging - an unbind of a slot already unbound
		 * would purge the previous sensor's key twice, or key 0.
		 *
		 * Every unbind arms it, not only a user eviction: the self
		 * channels' host-takeover release (self_channels.c act(),
		 * RADIANT_SELF_RELEASE -> release_binding() ->
		 * radiant_bridge_binding_changed(source, NULL) ->
		 * ant_matter_sink.c -> here) unbinds too, and its live rows go
		 * the same way. A sensor that pairs again later gets the same
		 * UniqueIDs (the key is its channel identity, TRAP 8), as new
		 * endpoints, as its live rows would. Only a USER unbind also
		 * reaches the evicted-key ring (self_channels_on_user_unbind()). */
		if (sSources[source].bound) {
			(void)sPurgeKeys.Add(sSources[source].key);
		}
		sSources[source].bound = false;
		sSources[source].reachable = false;
		sSources[source].reachableDirty = false;
		sRestoredReachDirty = true;
		sSources[source].labelDirty = false;
		sSources[source].subtype = 0u;
#if defined(CONFIG_RADIANT_MATTER_BIKE_LIGHT)
		sSources[source].uuid = 0u;
		sSources[source].lightOnMode = 0u;
#endif
		for (Row &r : sRows) {
			if (r.used && r.source == source) {
				r.needRemove = true;
			}
		}
	} else {
		sSources[source].bound = true;
		sSources[source].key = StableKey(b);
		/* The sensor is back before the flush purged it: its restored
		 * endpoints are about to be adopted, not retired. */
		sPurgeKeys.Cancel(sSources[source].key);
		sEvicted.Cancel(sSources[source].key);
		memset(sSources[source].label, 0, sizeof(sSources[source].label));
		strncpy(sSources[source].label, b->label, sizeof(sSources[source].label) - 1);
		sSources[source].reachable = true;
		sSources[source].reachableDirty = true;
		sRestoredReachDirty = true;

		/* The naming inputs the BINDING carries. The subtype does not
		 * come from here - it is learned from page 16 - and is cleared
		 * because this may be a different physical machine on a slot a
		 * treadmill used to hold. */
		sSources[source].devtype = b->devtype;
		sSources[source].devnum = b->devnum;
		sSources[source].subtype = 0u;
#if defined(CONFIG_RADIANT_MATTER_BIKE_LIGHT)
		if (sSources[source].uuid != b->uuid) {
			/* Another light (or the same one re-paired): its mode
			 * is learned again. */
			sSources[source].lightOnMode = 0u;
		}
		sSources[source].uuid = b->uuid;
#endif
		/* A re-bind can change the device number or the human label of
		 * a source whose endpoints already exist, so the name has to be
		 * pushed rather than only used at creation. Harmless on a fresh
		 * bind: the rows do not exist yet, and the flag is per source
		 * and cleared once per pass. */
		sSources[source].labelDirty = true;
	}

	k_mutex_unlock(&sShadowLock);
}

#if defined(CONFIG_RADIANT_MATTER_BIKE_LIGHT)
/* ant_bridge.h. CHIP thread: the row's chipEndpoint is that thread's, its
 * source and the binding's state the pump's, under sShadowLock (held only for
 * the copy). */
CHIP_ERROR RadiantMatter::LightCommand(chip::EndpointId endpoint, bool on)
{
#if defined(CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL)
	struct light_ctrl_req r;
	bool found = false;

	memset(&r, 0, sizeof(r));
	k_mutex_lock(&sShadowLock, K_FOREVER);
	for (const Row &row : sRows) {
		if (!row.used || row.needRemove || row.chipEndpoint != endpoint ||
		    row.deviceType != RadiantMatter::kDeviceTypeOnOffLight || row.source >= RADIANT_BINDING_MAX) {
			continue;
		}
		const SourceState &src = sSources[row.source];

		if (src.bound && src.devtype == RADIANT_PROFILE_LIGHT_DEVICE_TYPE && src.uuid != 0u) {
			r.source = row.source;
			r.uuid = src.uuid;
			r.mode = src.lightOnMode != 0u ? src.lightOnMode : RADIANT_PROFILE_LIGHT_MODE_STEADY_100;
			found = true;
		}
		break;
	}
	k_mutex_unlock(&sShadowLock);

	if (!found) {
		LOG_WRN("matter: on/off for endpoint %u, which has no bound light", endpoint);
		return CHIP_ERROR_INCORRECT_STATE;
	}
	r.op = on ? LIGHT_CTRL_OP_MODE : LIGHT_CTRL_OP_OFF;
	r.main_source = RADIANT_BINDING_NONE;
	LOG_INF("matter: endpoint %u -> light %u %s", endpoint, (unsigned int)r.source,
		on ? "on" : "off");
	/* k_msgq_put(K_NO_WAIT) and a semaphore: never blocks. */
	if (light_ctrl_request(&r) != 0) {
		LOG_WRN("matter: light %u busy (queue full)", (unsigned int)r.source);
		return CHIP_ERROR_BUSY;
	}
	return CHIP_NO_ERROR;
#else
	ARG_UNUSED(endpoint);
	ARG_UNUSED(on);
	return CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE;
#endif
}
#endif /* CONFIG_RADIANT_MATTER_BIKE_LIGHT */
