# SPDX-License-Identifier: Apache-2.0
# BENCH ONLY: the Bluetooth advertiser of apps/dongle_thread, for apps/dongle, which has the
# USB reboot that a Feather or a Pro Micro needs. scripts/build_side_bench.ps1 uses it.
if(CONFIG_ANT_DONGLE_BLE_LOAD)
  zephyr_library()
  zephyr_library_sources(${APPLICATION_SOURCE_DIR}/../dongle_thread/src/ble_load.c)
endif()
