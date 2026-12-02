/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * THE ANT+ DISCOVERY SWITCH (owner decision 2026-12-01). A dongle on a wall
 * charger has nobody to press sw0, so the bridge carries a permanent switch,
 * On/Off on fixed endpoint 2 labelled "ANT+ Discovery", that does exactly
 * what a short press does: self_channels_open_pairing_window(), with the same
 * window length, opt-in rule, proximity search, binding path and eviction.
 *
 * WHY ENDPOINT 2. It is a fixed endpoint, so its id is stable and below the
 * dynamic range (last fixed + 1 = 3); it never goes through
 * AddBridgedDevices(), so it is outside the 16-endpoint bridged quota; and the
 * ZAP already had an On/Off server there as upstream's disabled placeholder.
 * bridge.zap now gives it On/Off Plug-in Unit (0x010A) plus Bridged Node
 * (0x0013) under the Aggregator, so controllers list it as a switch or outlet
 * named by its NodeLabel. core/bridge_manager.cpp no longer disables it
 * (README "patched for the ANT+ Discovery switch").
 *
 * THE SWITCH MIRRORS THE WINDOW, both ways:
 *
 *   command side  MatterPostAttributeChangeCallback(), on the CHIP thread, for
 *                 endpoint 2 OnOff/OnOff. On while the window is closed opens
 *                 it; Off while it is open closes it early. Anything else is
 *                 already in step (the echo of our own write below).
 *   state side    DiscoverySwitchTick(), from the 1 Hz pacer. A window that
 *                 opened from sw0 or closed by expiry differs from the
 *                 attribute; one ScheduleWork() pass writes it. So the switch
 *                 turns itself off within about a second of the window
 *                 closing, and turns on when sw0 is pressed.
 *
 * PRIVILEGE. None configured: On/Off commands need the spec-default Operate
 * privilege, on any fabric. An administrator on any fabric that may operate
 * this bridge may open a 60 s window, which is the same reach a hand on the
 * button has.
 *
 * THREADS. The pacer thread reads the window (one atomic) and the last value
 * written (one atomic) and never takes the CHIP lock: the write is on CHIP's
 * own thread, as ant_bridge.cpp's concurrency rule requires.
 */

#include "discovery_switch.h"

#include "bridge_app.h"

#include <app-common/zap-generated/attributes/Accessors.h>
#include <app-common/zap-generated/ids/Attributes.h>
#include <app-common/zap-generated/ids/Clusters.h>
#include <app/ConcreteAttributePath.h>
#include <platform/CHIPDeviceLayer.h>
#include <platform/PlatformManager.h>

#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

LOG_MODULE_DECLARE(app, CONFIG_CHIP_APP_LOG_LEVEL);

using namespace ::chip;
using namespace ::chip::app;

namespace
{

/* The OnOff value last written or accepted, 0 or 1. Written on the CHIP thread
 * only; read by the pacer. Starts at the ZAP default (false). */
atomic_t sAttr;

/* Single-in-flight, as ant_bridge.cpp's flush. */
atomic_t sSyncPending;

void SyncHandler(intptr_t)
{
	atomic_set(&sSyncPending, 0);

	/* Re-read here, not carried from the tick: the window may have moved
	 * since, and the newest state is the one to show. */
	const bool open = self_channels_pairing_window_open();

	if (open == (atomic_get(&sAttr) != 0)) {
		return;
	}
	atomic_set(&sAttr, open ? 1 : 0);

	const auto status =
		Clusters::OnOff::Attributes::OnOff::Set(RadiantMatter::kDiscoverySwitchEndpointId, open);

	if (status != Protocols::InteractionModel::Status::Success) {
		/* Leaves sAttr claiming the new value; the next tick that sees
		 * the window move again retries. Logged, not retried every
		 * second, so a broken endpoint is one line, not sixty. */
		LOG_WRN("matter: ANT+ Discovery switch not updated (status 0x%02x)",
			static_cast<unsigned int>(status));
	}
}

} /* namespace */

namespace RadiantMatter
{

void DiscoverySwitchTick()
{
	const bool open = self_channels_pairing_window_open();

	if (open == (atomic_get(&sAttr) != 0)) {
		return;
	}
	if (atomic_cas(&sSyncPending, 0, 1)) {
		if (DeviceLayer::PlatformMgr().ScheduleWork(SyncHandler, 0) != CHIP_NO_ERROR) {
			atomic_set(&sSyncPending, 0);
		}
	}
}

} /* namespace RadiantMatter */

/*
 * The command side. CHIP's default is weak and nothing else in this image
 * defines it (upstream matter_bridge's zcl_callbacks.cpp is not built). CHIP
 * thread, called after every attribute change, including the one SyncHandler()
 * makes, which then finds the window already in step and does nothing.
 */
void MatterPostAttributeChangeCallback(const chip::app::ConcreteAttributePath &attributePath, uint8_t type,
				       uint16_t size, uint8_t *value)
{
	ARG_UNUSED(type);

	if (attributePath.mEndpointId != RadiantMatter::kDiscoverySwitchEndpointId ||
	    attributePath.mClusterId != Clusters::OnOff::Id ||
	    attributePath.mAttributeId != Clusters::OnOff::Attributes::OnOff::Id || value == nullptr || size < 1) {
		return;
	}

	const bool on = *value != 0;
	const bool open = self_channels_pairing_window_open();

	atomic_set(&sAttr, on ? 1 : 0);

	if (on && !open) {
		LOG_INF("matter: ANT+ Discovery switched on");
		self_channels_open_pairing_window();
	} else if (!on && open) {
		LOG_INF("matter: ANT+ Discovery switched off, closing the pairing window");
		self_channels_close_pairing_window();
	}
}
