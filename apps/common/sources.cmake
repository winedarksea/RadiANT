# SPDX-License-Identifier: Apache-2.0
#
# ant_app_common: the radiant_ant_* seam and everything downstream of it that every
# ANT-serial RadiANT application needs, unchanged, once the radio backend
# question (radiant module vs. sdk-ant vs. stub) is settled.
#
# include()d - NOT add_subdirectory()'d - from each consuming application's
# own CMakeLists.txt (apps/dongle, apps/dongle_thread, apps/hrm_ble), and
# every source below is added straight onto that application's own `app`
# target via target_sources_ifdef(), not collected into a library of its own.
#
# THAT IS NOT INCIDENTAL. zephyr_library()/zephyr_library_named() only
# register a library with the rest of the Zephyr build during Zephyr's own
# "kernel CMake mode" - the phase in which modules named in
# ZEPHYR_EXTRA_MODULES are processed, before an application's CMakeLists.txt
# ever runs. An application's own CMakeLists.txt runs in "application CMake
# mode" instead, and calling zephyr_library_named() from there (whether
# directly or via add_subdirectory()) prints a CMake warning - "will not be
# treated as a Zephyr library" - and silently produces a plain static archive
# that never gets the syscall linkage Zephyr gives its own libraries. The
# first casualty was usb_ant_class.c: it uses k_msgq_get()/_put()/_purge(),
# and the resulting image failed to link with "undefined reference to
# z_impl_k_msgq_get" - a syscall wrapper that exists in every ordinary Zephyr
# build and only goes missing when the calling library was built this way.
# include()ing this file into the caller's own scope and building straight
# into `app` sidesteps the whole distinction: `app` is always in application
# mode already, by definition.
#
# There is no single build gluing the applications together to link against:
# each is its own `west build`, its own project(), so "shared" here means
# "one file admins one list", not "one binary artifact reused across images".
#
# WHY THIS IS NOT PART OF THE radiant MODULE: what is left here is the dongle
# product - the serial bridge, its transports, LEDs and boot sequence. The
# module does not know any of it exists.

# PUBLIC (via target_include_directories(app ...)) so a consuming
# application's own sources can include this directory's headers. The
# radiant_ant_* contract and the wire constants are the module's own
# <radiant/radiant_ant.h> and <radiant/radiant_wire.h>; the forwarding
# headers that used to live in ant/ were removed on 2026-11-22.
target_include_directories(app PUBLIC
  "${CMAKE_CURRENT_LIST_DIR}"
)

# The radiant_ant_* adapter onto radiant is compiled by the radiant module itself,
# under CONFIG_RADIANT_ANT_API. apps/common/Kconfig.ant_api turns it on for
# the applications in this repository.

# The other two radiant_ant_* implementations. Neither reaches the radiant module at
# all; CONFIG_ANT_DONGLE_RADIO_* is what CMake's ANT_RADIO axis
# (apps/common/ant_radio_backend.cmake) writes into the generated fragment,
# so these two and CONFIG_RADIANT_ANT_API are mutually exclusive by
# construction, not by convention.
target_sources_ifdef(CONFIG_ANT_DONGLE_RADIO_SDK_ANT app PRIVATE
  "${CMAKE_CURRENT_LIST_DIR}/ant_radio_sdk_ant.c")
target_sources_ifdef(CONFIG_ANT_DONGLE_RADIO_STUB app PRIVATE
  "${CMAKE_CURRENT_LIST_DIR}/ant_radio_stub.c")

# ── The serial bridge and its transports ─────────────────────────────────
#
# apps/hrm_ble never sets any CONFIG_ANT_DONGLE_TRANSPORT_* symbol - its
# Kconfig tree never sources the choice that defines them - so all four of
# these lines are silently inert there, and ant_serial_bridge.c along with
# every transport stays out of that image entirely, the same way it always
# has. The choice itself guarantees at most one of the three fires for any
# application that does select it.
target_sources_ifdef(CONFIG_ANT_DONGLE_TRANSPORT_USB_LEGACY app PRIVATE
  "${CMAKE_CURRENT_LIST_DIR}/ant_serial_bridge.c" "${CMAKE_CURRENT_LIST_DIR}/usb_ant_class.c")
target_sources_ifdef(CONFIG_ANT_DONGLE_TRANSPORT_USB_NEXT app PRIVATE
  "${CMAKE_CURRENT_LIST_DIR}/ant_serial_bridge.c" "${CMAKE_CURRENT_LIST_DIR}/usb_ant_class_next.c")
target_sources_ifdef(CONFIG_ANT_DONGLE_TRANSPORT_UART app PRIVATE
  "${CMAKE_CURRENT_LIST_DIR}/ant_serial_bridge.c" "${CMAKE_CURRENT_LIST_DIR}/ant_uart_transport.c")

# The cached boot reset cause - read by the boot sequence (UF2 settle, boot
# log) and the bridge (boot STARTUP on UART builds), so it goes wherever the
# bridge does. See ant_reset_cause.h.
if(CONFIG_ANT_DONGLE_TRANSPORT_USB_LEGACY OR CONFIG_ANT_DONGLE_TRANSPORT_USB_NEXT
   OR CONFIG_ANT_DONGLE_TRANSPORT_UART OR CONFIG_APP_RESTART)
  target_sources(app PRIVATE "${CMAKE_CURRENT_LIST_DIR}/ant_reset_cause.c")
endif()

# Restart after a crash or a hang (Kconfig.restart: apps/equipment,
# apps/remote, apps/bike_light, and the record alone in apps/dongle_thread).
target_sources_ifdef(CONFIG_APP_RESTART app PRIVATE
  "${CMAKE_CURRENT_LIST_DIR}/app_restart.c"
  "${CMAKE_CURRENT_LIST_DIR}/restart_record.c")

target_sources_ifdef(CONFIG_ANT_DONGLE_FLASH_LOG app PRIVATE
  "${CMAKE_CURRENT_LIST_DIR}/diag_flash_log.c")

# ── The shared boot sequence ─────────────────────────────────────────────
#
# apps/dongle and apps/dongle_thread ship the same main(), so they share one
# file rather than two copies that must not diverge - see ant_dongle_main.h.
# CONFIG_ANT_DONGLE_MAIN comes from apps/common/Kconfig.dongle_main, which
# only those two applications rsource, so this line is inert in apps/hrm_ble
# and apps/dongle_ti exactly the way the transport lines above are.
target_sources_ifdef(CONFIG_ANT_DONGLE_MAIN app PRIVATE
  "${CMAKE_CURRENT_LIST_DIR}/ant_dongle_main.c")

# ── The mono led0 heartbeat ──────────────────────────────────────────────
#
# NOT gated on CONFIG_ANT_DONGLE_MAIN: apps/dongle_ti has its own hand-written
# main() and ends it with the same call, so this is the one shared file all
# three applications reach whether or not they share the boot sequence.
#
# On by default, unlike the two features below it - the heartbeat is existing
# shipping behaviour and only its pattern changed. CONFIG_ANT_DONGLE_HEARTBEAT_
# LED=n is the whole off-switch: the file is not compiled, and
# ant_heartbeat_led.h's else-branch gives the caller an inline that sleeps, so
# no GPIO is configured and no pin is driven.
target_sources_ifdef(CONFIG_ANT_DONGLE_HEARTBEAT_LED app PRIVATE
  "${CMAKE_CURRENT_LIST_DIR}/ant_heartbeat_led.c")

# ── The shared receive-activity counter ──────────────────────────────────
#
# Selected by whichever indicator wants it - the heartbeat's activity mode, the
# RGB indicator, or both - and user-selectable by neither; see
# apps/common/Kconfig.activity. With it off, ant_activity_note_msg() at its one
# call site in ant_serial_bridge.c is a macro expanding to nothing, so no
# argument is evaluated either.
target_sources_ifdef(CONFIG_ANT_DONGLE_ACTIVITY_COUNT app PRIVATE
  "${CMAKE_CURRENT_LIST_DIR}/ant_activity.c"
  "${CMAKE_CURRENT_LIST_DIR}/ant_rgb_led_curve.c")

# ── The 0xF6 health counters ─────────────────────────────────────────────
#
# Off by default so the `zero-cost` CI job stays a real check - see
# apps/common/Kconfig.health. With the symbol off this file is not compiled
# and every ant_health_note() in the tree is a macro expanding to nothing, so
# there is no empty function to call and no argument to evaluate.
target_sources_ifdef(CONFIG_ANT_DONGLE_HEALTH_COUNTERS app PRIVATE
  "${CMAKE_CURRENT_LIST_DIR}/ant_health.c")

# ── The activity-rate RGB indicator ──────────────────────────────────────
#
# Off by default for the same mechanical reason as the counters above - see
# apps/common/Kconfig.rgb_led. Only apps/dongle rsources the symbol, so this
# line is inert everywhere else exactly the way the CONFIG_ANT_DONGLE_MAIN line
# above is.
#
# The render side only. ant_rgb_led_curve.c is the pure arithmetic, in its own
# translation unit so radiant/tests can link it without a fake LED driver - see
# its header - and it is gated on CONFIG_ANT_DONGLE_ACTIVITY_COUNT above rather
# than here, because the mono heartbeat's activity mode reads the same curve.
# The split is for testability, not for configurability.
target_sources_ifdef(CONFIG_ANT_DONGLE_RGB_LED app PRIVATE
  "${CMAKE_CURRENT_LIST_DIR}/ant_rgb_led.c")
