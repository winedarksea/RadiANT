/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * An ANT+ bike light as a Matter On/Off Light (0x0100).
 * CONFIG_RADIANT_MATTER_BIKE_LIGHT only: EXPERIMENTAL, off in every default
 * image, and this file is not compiled without it.
 *
 * Written on nrf/applications/matter_bridge/src/bridged_device_types/
 * onoff_light.{h,cpp}'s pattern (the documented path for a bridged device
 * type), not copied from it: one cluster (On/Off) and no Groups, its
 * attribute follows the light rather than the command, and a write goes to
 * the radio instead of being stored.
 *
 * ---------------------------------------------------------------------------
 * THE ATTRIBUTE IS THE LIGHT, NOT THE COMMAND
 * ---------------------------------------------------------------------------
 *
 * OnOff is the light's own page 1 (mode != off), as radiant_matter.c writes it
 * through the shadow flush - HandleAttributeChange(). An On/Off/Toggle command
 * reaches HandleWrite() through CHIP's on-off-server (setOnOffValue() ->
 * OnOff::Set() -> the external-storage write -> BridgeManager::HandleWrite()),
 * which queues the request for the light (light_ctrl.c, through
 * RadiantMatter::LightCommand()) and returns without storing the value. The
 * attribute changes when the light reports the change, about a second later.
 * So it shows the light's last report, never a commanded state, and there is
 * nothing to revert after a failure: a command the light refuses, misses or
 * never receives leaves the attribute where the light is. A light no longer
 * heard (2 s) reads off (radiant_matter.c light_lost()).
 *
 * WHY THE LOST EDGE MATTERS: the on-off-server writes nothing - so nothing is
 * sent - when OnOff already reads the command's value. A stale "on" would
 * swallow every On. In the ~1 s before the light reports a command, a second
 * Toggle reads the old value too (On, On).
 *
 * A request that cannot be queued (no such light any more, the queue full,
 * light control not in the image) fails the command. One that is queued
 * succeeds at once: the radio is not waited for on the CHIP thread.
 *
 * FEATURE MAP 0, NO LIGHTING FEATURE. With it, the on-off-server's init writes
 * OnOff from StartUpOnOff at every endpoint creation (a write this class would
 * turn into a radio command nobody asked for), and its On/Off paths touch
 * OnTime/OffWaitTime/GlobalSceneControl. Without it, init writes nothing, and
 * the device is not a certifiable On/Off Light: experimental.
 */

#pragma once

#include "radiant_bridged_device.h"

class OnOffLightDevice : public RadiantMatter::RadiantBridgedDevice {
public:
	OnOffLightDevice(const char *uniqueID, const char *nodeLabel);

	uint16_t GetDeviceType() const override { return RadiantMatter::kDeviceTypeOnOffLight; }

	CHIP_ERROR HandleRead(chip::ClusterId clusterId, chip::AttributeId attributeId, uint8_t *buffer,
			      uint16_t maxReadLength) override;
	CHIP_ERROR HandleWrite(chip::ClusterId clusterId, chip::AttributeId attributeId, uint8_t *buffer,
			       size_t size) override;
	CHIP_ERROR HandleAttributeChange(chip::ClusterId clusterId, chip::AttributeId attributeId, void *data,
					 size_t dataSize) override;

	static constexpr uint16_t GetOnOffClusterRevision() { return 6; }
	static constexpr uint32_t GetOnOffFeatureMap() { return 0; }

private:
	/* The light's reported state; false until its first page 1. */
	bool mOnOff = false;
};
