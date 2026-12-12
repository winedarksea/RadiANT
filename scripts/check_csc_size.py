#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check radiant/samples/csc_sensor's preset sizes against size_budget.toml.

Usage: check_csc_size.py <budget.toml> <size-tool> <preset>=<elf> [...]

Flash is text + data and RAM is data + bss, from `size` (Berkeley format), as
the other size gates in release.yml read them. Prints a Markdown table (with
the "cost of adding ANT+" row, dual minus BLE-only) and exits 1 when any preset
is over its budget.
"""
import subprocess
import sys
import tomllib


def measure(size_tool: str, elf: str) -> tuple[int, int]:
    out = subprocess.run([size_tool, elf], check=True, capture_output=True,
                         text=True).stdout.splitlines()
    text, data, bss = (int(x) for x in out[1].split()[:3])
    return text + data, data + bss


def main() -> int:
    budget_path, size_tool, *pairs = sys.argv[1:]
    with open(budget_path, "rb") as f:
        budget = tomllib.load(f)
    got = {}
    for pair in pairs:
        preset, elf = pair.split("=", 1)
        got[preset] = measure(size_tool, elf)

    over = []
    rows = ["| Preset | Flash (B) | Budget | RAM (B) | Budget |",
            "|---|---:|---:|---:|---:|"]
    for preset, (flash, ram) in got.items():
        b = budget[preset]
        rows.append(f"| {preset} | {flash} | {b['flash']} | {ram} | {b['ram']} |")
        if flash > b["flash"]:
            over.append(f"{preset}: flash {flash} > {b['flash']}")
        if ram > b["ram"]:
            over.append(f"{preset}: RAM {ram} > {b['ram']}")
    if "dual" in got and "ble" in got:
        df = got["dual"][0] - got["ble"][0]
        dr = got["dual"][1] - got["ble"][1]
        rows.append(f"| cost of adding ANT+ (dual - ble) | +{df} | | +{dr} | |")
    print("\n".join(rows))
    for line in over:
        print(f"::error::csc_sensor over its size budget: {line}")
    return 1 if over else 0


if __name__ == "__main__":
    sys.exit(main())
