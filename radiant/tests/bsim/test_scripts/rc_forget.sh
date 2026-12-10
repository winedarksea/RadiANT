#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# radiant_ble_central with two sensors: the second takes the first one's
# detached source slots, the first one's bond is deleted, and the second
# keeps streaming.

test_name="rc_forget" central_exe="radiant_bsim_central_rc" \
	periph_test="periph_rc_first" \
	dev2_exe="radiant_bsim_peripheral" dev2_test="periph_rc_second" \
	bash "$(dirname "${BASH_SOURCE[0]}")/_run_test.sh"
