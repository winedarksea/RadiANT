#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# radiant_ble_central end to end: scan, bond, HRS/CPS/CSCS subscriptions
# through radiant_ble_source onto the bridge, and the bonded reconnect after
# the peripheral drops the link with both windows closed.

test_name="rc" central_exe="radiant_bsim_central_rc" \
	bash "$(dirname "${BASH_SOURCE[0]}")/_run_test.sh"
