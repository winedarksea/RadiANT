# SPDX-License-Identifier: Apache-2.0
#
# Provenance: clean-room. Standard Zephyr application boilerplate.
#
# The nRF5340 DK application-core companion. Any network-core image on this
# board needs it - the shipping ANT serial endpoint
# (apps/dongle/boards/nrf5340dk_nrf5340_cpunet.conf) and the Spike B
# promiscuous sniffer (archive/spikes/promisc) alike - because the two jobs
# it does are application-core only: clearing RESET.NETWORK.FORCEOFF and
# granting uart0's pins. See src/main.c.
#
# Built and flashed separately from the network-core image on purpose: they are
# two independent programs on two independent cores, and sysbuild's "one build,
# two images" arrangement would hide which of them was last programmed - which
# is the first thing you want to know when the network core is silent.
#
#   . .\scripts\env.ps1 -NcsVersion v3.4.0
#   Push-Location C:\ncs\v3.4.0
#   west -z C:\ncs\v3.4.0\zephyr build `
#        -s <repo>\apps\dongle\nrf5340_appcore `
#        -d <repo>\build\nrf5340_appcore `
#        -b nrf5340dk/nrf5340/cpuapp -p always
#   Pop-Location

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_nrf5340_appcore)

target_sources(app PRIVATE src/main.c)
