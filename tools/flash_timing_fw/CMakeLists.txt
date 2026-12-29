# SPDX-License-Identifier: Apache-2.0
#
# Flash-timing capture for the lights bench: see src/main.c and
# docs/evidence/bench/2026-12-29-lights-runbook.md. Application core only.

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(flash_timing)

target_sources(app PRIVATE src/main.c)
