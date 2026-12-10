#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# One radiant BabbleSim GATT loop test: the peripheral image, the test
# central image and the 2.4 GHz phy, as one simulation. Called by the
# per-test scripts beside it with:
#   test_name      the test's suffix (periph_<x> / central_<x>)
#   periph_exe     radiant_bsim_peripheral or radiant_bsim_peripheral_treadmill
#   central_test   the central's test id when it differs from central_<test_name>
#   periph_test    the peripheral's, when it differs from periph_<test_name>
#   central_exe    radiant_bsim_central (default) or radiant_bsim_central_rc
#   dev2_exe       optional: a third device's image, run as device 2 ...
#   dev2_test      ... with this test id
# Needs BSIM_OUT_PATH (and the images built into ${BSIM_OUT_PATH}/bin by
# twister's bsim harness: scripts/bsim_run.sh does both).
set -eu

source "${ZEPHYR_BASE}/tests/bsim/sh_common.source"

: "${test_name:?}"
periph_exe="${periph_exe:-radiant_bsim_peripheral}"
central_test="${central_test:-central_${test_name}}"
periph_test="${periph_test:-periph_${test_name}}"
central_exe="${central_exe:-radiant_bsim_central}"
dev2_exe="${dev2_exe:-}"
dev2_test="${dev2_test:-}"
devices=2
# Unique per run: several agents and runs share one host's phy FIFOs.
simulation_id="${RADIANT_BSIM_TAG:-radiant}_${central_test}_$$"
verbosity_level=2
# Simulated seconds; each device also fails itself at LOOP_WAIT_S (60).
sim_length=70e6
EXECUTE_TIMEOUT="${EXECUTE_TIMEOUT:-120}"

cd "${BSIM_OUT_PATH}/bin"

Execute "./bs_${BOARD_TS}_${central_exe}" \
	-v=${verbosity_level} -s="${simulation_id}" -d=0 -testid="${central_test}" \
	-RealEncryption=1

Execute "./bs_${BOARD_TS}_${periph_exe}" \
	-v=${verbosity_level} -s="${simulation_id}" -d=1 -testid="${periph_test}" \
	-RealEncryption=1

if [ -n "${dev2_exe}" ]; then
	Execute "./bs_${BOARD_TS}_${dev2_exe}" \
		-v=${verbosity_level} -s="${simulation_id}" -d=2 -testid="${dev2_test:?}" \
		-RealEncryption=1
	devices=3
fi

Execute ./bs_2G4_phy_v1 -v=${verbosity_level} -s="${simulation_id}" -D=${devices} \
	-sim_length=${sim_length} "$@"

wait_for_background_jobs
