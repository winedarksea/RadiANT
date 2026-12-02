/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The ANT+ Discovery switch: On/Off on fixed endpoint 2. See
 * discovery_switch.cpp.
 */

#pragma once

#include <cstdint>

namespace RadiantMatter
{

/* The fixed endpoint the switch lives on (default_zap/bridge.zap). */
constexpr uint16_t kDiscoverySwitchEndpointId = 2;

/*
 * The state side, called from ant_bridge.cpp's 1 Hz pacer (system work queue,
 * NOT the CHIP thread). Compares the pairing window with the switch's
 * attribute and, on a difference, schedules one CHIP-thread pass that writes
 * the attribute. Never takes the CHIP lock.
 */
void DiscoverySwitchTick();

} /* namespace RadiantMatter */
