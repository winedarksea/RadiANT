# SPDX-License-Identifier: Apache-2.0
#
# radiant/tests/sensor_settings_glue - radiant_sensor_settings.c, the Zephyr
# half of the persisted sensor settings (the core is in ../sensor), over the
# real settings subsystem with a custom backend whose save can be held open.
# It exists for one race: a flush must not return while a write pass that
# already took the dirty entries is still saving them.

cmake_minimum_required(VERSION 3.20.0)

list(APPEND ZEPHYR_EXTRA_MODULES "${CMAKE_CURRENT_SOURCE_DIR}/../../..")

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_sensor_settings_glue_tests)

target_sources(app PRIVATE src/test_settings_glue.c)
