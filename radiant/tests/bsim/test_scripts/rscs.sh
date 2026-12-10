#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# RSCS through radiant_sensor_rsc: Measurement, Feature, SC Control Point (0x81 without CCC, Set Cumulative Value).

test_name="rscs" \
	bash "$(dirname "${BASH_SOURCE[0]}")/_run_test.sh"
