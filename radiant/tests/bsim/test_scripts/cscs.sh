#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# CSCS through radiant_sensor_csc: Measurement, Feature, Location, SC Control Point (0x81 without CCC, Op Code Not Supported, Set Cumulative Value).

test_name="cscs" \
	bash "$(dirname "${BASH_SOURCE[0]}")/_run_test.sh"
