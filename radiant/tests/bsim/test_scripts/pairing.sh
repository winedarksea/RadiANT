#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Pairing window: a new bond refused while closed, accepted while open; the bonded central reconnects with bt_conn_le_create_auto and encrypts while the window is closed.

test_name="pairing" \
	bash "$(dirname "${BASH_SOURCE[0]}")/_run_test.sh"
