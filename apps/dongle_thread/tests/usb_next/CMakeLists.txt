# SPDX-License-Identifier: Apache-2.0
#
# The ANT class on Zephyr's new USB stack (apps/common/usb_ant_class_next.c),
# the real file on the real device stack, against Zephyr's virtual USB bus and
# host.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(usb_next_test)

target_sources(app PRIVATE
  src/main.c
  ../../../common/usb_ant_class_next.c
)
target_include_directories(app PRIVATE
  ../../../common
  ${ZEPHYR_BASE}/subsys/usb/host
  ${ZEPHYR_BASE}/subsys/usb/device_next
)

# Two calls of the class go through the test: queueing a buffer, to let other
# threads in at the worst moment, and its message callback, to deliver late.
set_source_files_properties(../../../common/usb_ant_class_next.c PROPERTIES
  COMPILE_DEFINITIONS
  "usbd_ep_enqueue=test_ep_enqueue;usbd_msg_register_cb=test_msg_register_cb")
