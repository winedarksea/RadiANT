#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# HRS through radiant_sensor_hr: rate, contact status and RR-Intervals, Body Sensor Location.

test_name="hrs" \
	bash "$(dirname "${BASH_SOURCE[0]}")/_run_test.sh"
