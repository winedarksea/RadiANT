#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Equipment Component Service, contention: two centrals bonded in the app and remote windows send command bursts at one instant while a RadiANT controller's sealed commands (injected in-process: no RadiANT radio in bsim) reach the same core; every write answered, nothing dropped; then bt_unpair on the component removes both BLE slots and keeps the RadiANT one.

test_name="ecomp2" periph_exe="radiant_bsim_peripheral_ecomp" \
	central_test="central_ecomp2_a" \
	dev2_exe="radiant_bsim_central" dev2_test="central_ecomp2_b" \
	bash "$(dirname "${BASH_SOURCE[0]}")/_run_test.sh"
