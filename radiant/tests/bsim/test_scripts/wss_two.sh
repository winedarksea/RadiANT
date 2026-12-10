#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# WSS, two collectors: A takes the held reading, B subscribes later while A
# stays subscribed and must get it within a second, with no new measurement.

test_name="wss2" periph_exe="radiant_bsim_peripheral_two_links" \
	central_test="central_wss2_a" \
	dev2_exe="radiant_bsim_central" dev2_test="central_wss2_b" \
	bash "$(dirname "${BASH_SOURCE[0]}")/_run_test.sh"
