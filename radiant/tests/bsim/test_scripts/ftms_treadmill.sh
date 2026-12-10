#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# FTMS Treadmill Data (the treadmill peripheral image).

test_name="ftms_treadmill" periph_exe="radiant_bsim_peripheral_treadmill" periph_test="periph_ftms" \
	bash "$(dirname "${BASH_SOURCE[0]}")/_run_test.sh"
