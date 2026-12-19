#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Equipment Component Service: advertising service data, Feature by Read Long, an unencrypted Control Point write refused, LESC bond in the app window, Control Point flow with Status, RACP, then Remove Controller of its own slot deleting the bond (the stale key no longer encrypts).

test_name="ecomp" periph_exe="radiant_bsim_peripheral_ecomp" \
	bash "$(dirname "${BASH_SOURCE[0]}")/_run_test.sh"
