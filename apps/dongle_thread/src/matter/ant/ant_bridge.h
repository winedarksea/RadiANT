/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The one C++ entry point ant_bridge.cpp exposes. Everything else it does is
 * reached either through the C shim (ant_matter.h) or through
 * radiant_matter.c's own __weak seam.
 */

#pragma once

#include <lib/core/CHIPError.h>
#include <lib/core/DataModelTypes.h>

namespace RadiantMatter
{

/*
 * Creates the bridge, restores persisted endpoints and starts the 1 Hz flush
 * pacer.
 *
 * MUST be called from Nrf::Matter::InitData::mPostServerInitClbk and from
 * nowhere else. That callback runs on the CHIP thread after Server::Init(),
 * which is the only point at which emberAfSetDynamicEndpoint() has tables to
 * write into and a reporting engine to notify.
 */
CHIP_ERROR PostServerInit();

#if defined(CONFIG_RADIANT_MATTER_BIKE_LIGHT)
/*
 * An On/Off command for the bike light behind `endpoint`
 * (bridged_device_types/onoff_light.h). CHIP thread. Resolves the endpoint to
 * its bound source under the shadow lock and queues a request for the light
 * (light_ctrl.c), never waiting for the radio: on resumes the last mode the
 * light was seen in (mode 1 if none), off turns it off. The request carries
 * the binding's uuid, so it is answered "no_light" if the index is rebound
 * before it runs.
 *
 * CHIP_NO_ERROR once queued; CHIP_ERROR_INCORRECT_STATE when the endpoint has
 * no bound light; CHIP_ERROR_BUSY when the queue is full;
 * CHIP_ERROR_UNSUPPORTED_CHIP_FEATURE without
 * CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL (the state is then read-only).
 */
CHIP_ERROR LightCommand(chip::EndpointId endpoint, bool on);
#endif

} /* namespace RadiantMatter */
