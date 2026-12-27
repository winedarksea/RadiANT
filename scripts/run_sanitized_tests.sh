#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# Run the native_sim suites with the address and undefined-behaviour
# sanitizers (ASan, UBSan).
#
#   scripts/run_sanitized_tests.sh -O <new outdir> [suite root ...]
#
#   -O          output directory, inside the west workspace; must not exist yet.
#   suite root  e.g. radiant/tests; default: every root the CI's ztest job runs.
#
# Tests the committed HEAD, exported to <outdir>/src, because a few suites need
# a build change that belongs in no normal build. Needs Linux, the workspace of
# docs/testing.md ("The full twister run on a Linux machine") and ZEPHYR_BASE.
#
# Not in CI: it takes about twice the time of a plain run. Run it before a
# release and after a change to a receive path. Exit status 0 only if every
# test passed; a finding fails its suite and is listed at the end.

set -uo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
out=""
while getopts "O:" o; do
	case $o in
	O) out="$OPTARG" ;;
	*) exit 2 ;;
	esac
done
shift $((OPTIND - 1))

: "${ZEPHYR_BASE:?set ZEPHYR_BASE}"
[ -n "$out" ] || { echo "usage: $0 -O <new outdir> [suite root ...]" >&2; exit 2; }
[ ! -e "$out" ] || { echo "$out exists already" >&2; exit 2; }
mkdir -p "$out/src" && out="$(cd "$out" && pwd)" || exit 2
src="$out/src"
git -C "$repo" archive HEAD | tar -xf - -C "$src" || exit 2

if [ $# -eq 0 ]; then
	set -- radiant/tests apps/{hrm_ble,treadmill,trainer,dongle_thread,smart_trainer,power_meter,scale,bike_light,equipment,remote}/tests
fi
roots=()
for s in "$@"; do
	[ -d "$src/$s" ] || { echo "no such suite root: $s" >&2; exit 2; }
	roots+=(-T "$src/$s")
done

# ASan's table of globals keeps functions that --gc-sections drops from a plain
# build, and with them calls to functions these suites do not have.
for f in backend backend_cc26xx gate ble_build sensor_settings_glue; do
	echo 'target_link_options(native_simulator INTERFACE -Wl,--unresolved-symbols=ignore-all)' \
		>>"$src/radiant/tests/$f/CMakeLists.txt"
done
# GCC 13 takes the size of `(c ? A : B)[i]` wrongly; ASan and the bounds check
# still cover the access.
echo 'zephyr_compile_options(-fno-sanitize=object-size)' \
	>>"$src/radiant/tests/act_strength/CMakeLists.txt"
# Mbed TLS's 32-bit assembly needs the register ASan's frame pointer takes.
printf 'if(CONFIG_RADIANT_SEC_PROVENANCE_PSA)\n  zephyr_compile_options(-fomit-frame-pointer)\nendif()\n' \
	>>"$src/radiant/tests/CMakeLists.txt"

# The colon at the end: twister appends its own options without one.
export ASAN_OPTIONS=detect_stack_use_after_return=0:
export UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1
"$ZEPHYR_BASE/scripts/twister" "${roots[@]}" -p native_sim --inline-logs -v \
	--enable-asan --enable-ubsan --disable-warnings-as-errors \
	--timeout-multiplier 12 --outdir "$out/twister"
rc=$?

echo "Sanitizer findings (count, text):"
find "$out/twister" -name 'handler*.log' -exec \
	grep -ahE 'runtime error:|SUMMARY: |ERROR: AddressSanitizer' {} + |
	sed 's/0x[0-9a-f]*/0xN/g' | sort | uniq -c | sort -rn
exit $rc
