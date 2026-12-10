#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# CPS through radiant_sensor_power: Measurement, Feature, Control Point (0xFD without CCC, Set Cumulative Value, offset compensation through the calibration seam).

test_name="cps" \
	bash "$(dirname "${BASH_SOURCE[0]}")/_run_test.sh"
