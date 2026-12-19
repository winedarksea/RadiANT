#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# Build and run radiant's BabbleSim GATT loop tests (radiant/tests/bsim).
#
#   scripts/bsim_run.sh [-O <twister outdir>] [-n] [test ...]
#
#   -O  twister output directory (default: ./twister-bsim). Each run should
#       get its own; the logs of the two-device runs go to <outdir>/runs/.
#   -n  no build: run the images already in ${BSIM_OUT_PATH}/bin.
#   test  names from radiant/tests/bsim/test_scripts (hrs cps cscs rscs wss
#       wss_two ftms_bike ftms_treadmill pairing rc rc_forget ecomp ecomp_two);
#       default all.
#
# Needs a Linux host with a built BabbleSim and, in the environment,
# ZEPHYR_BASE, BSIM_OUT_PATH and BSIM_COMPONENTS_PATH, with the Zephyr Python
# requirements on PATH and ZEPHYR_TOOLCHAIN_VARIANT=host. On Bluefin that is
# `. /ws/bsim/env.sh` inside the radiant-twister container (docs/testing.md,
# "BabbleSim GATT loop tests").
#
# Step 1 is twister on platform nrf52_bsim/native over radiant/tests/bsim:
# build-only scenarios whose bsim harness copies each image to
# ${BSIM_OUT_PATH}/bin as bs_nrf52_bsim_native_radiant_bsim_<image>. Step 2
# runs each test script (peripheral + central + bs_2G4_phy_v1) in parallel
# and prints one PASS/FAIL line per test. Exit status: 0 only if the build
# and every test passed.

set -uo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
outdir="$PWD/twister-bsim"
build=1
while getopts "O:n" opt; do
	case "$opt" in
	O) outdir="$OPTARG" ;;
	n) build=0 ;;
	*) echo "usage: $0 [-O outdir] [-n] [test ...]" >&2; exit 2 ;;
	esac
done
shift $((OPTIND - 1))

: "${ZEPHYR_BASE:?ZEPHYR_BASE must be set}"
: "${BSIM_OUT_PATH:?BSIM_OUT_PATH must be set (a built BabbleSim)}"
: "${BSIM_COMPONENTS_PATH:?BSIM_COMPONENTS_PATH must be set}"
export ZEPHYR_TOOLCHAIN_VARIANT="${ZEPHYR_TOOLCHAIN_VARIANT:-host}"

scripts="$repo/radiant/tests/bsim/test_scripts"
if [ $# -eq 0 ]; then
	set -- $(cd "$scripts" && ls [a-z]*.sh | sed 's/\.sh$//')
fi

# The build log sits beside the outdir; twister makes the outdir, not its parent.
mkdir -p "$(dirname "$outdir")"

if [ "$build" -eq 1 ]; then
	echo "== build: twister -T radiant/tests/bsim -p nrf52_bsim/native -O $outdir"
	"$ZEPHYR_BASE/scripts/twister" -T "$repo/radiant/tests/bsim" -p nrf52_bsim/native \
		-O "$outdir" --inline-logs -v > "$outdir.build.log" 2>&1
	rc=$?
	tail -5 "$outdir.build.log"
	if [ $rc -ne 0 ]; then
		echo "BUILD FAILED (twister rc=$rc); log: $outdir.build.log"
		exit 1
	fi
fi

runs="$outdir/runs"
mkdir -p "$runs"
export RADIANT_BSIM_TAG="radiant$$"
declare -A pid
for t in "$@"; do
	if [ ! -f "$scripts/$t.sh" ]; then
		echo "no such test: $t" >&2
		exit 2
	fi
	bash "$scripts/$t.sh" > "$runs/$t.log" 2>&1 &
	pid[$t]=$!
done

fail=0
for t in "$@"; do
	if wait "${pid[$t]}"; then
		echo "PASS  $t"
	else
		echo "FAIL  $t  (log: $runs/$t.log)"
		grep -E "ERROR|error|FAIL" "$runs/$t.log" | head -5 | sed 's/^/      /'
		fail=$((fail + 1))
	fi
done
echo "RESULT bsim tests=$# failed=$fail"
[ $fail -eq 0 ]
