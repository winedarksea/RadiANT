#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# FTMS Indoor Bike Data, encoded by radiant_ble_ftms_data, decoded by radiant_ble_decode.

test_name="ftms_bike" periph_test="periph_ftms" \
	bash "$(dirname "${BASH_SOURCE[0]}")/_run_test.sh"
