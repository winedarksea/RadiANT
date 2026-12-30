# SPDX-License-Identifier: Apache-2.0
#
# Include after find_package(Zephyr): the build fails when the image's system
# work queue stack is smaller than its deepest work item needs
# (scripts/check_workq_stack.py). Cortex-M only: the script reads Arm code.
# The linker's map tells it which code comes from a closed library; it does not
# read that code (docs/decisions.md, ADR 0002).
#
# A target of its own and not Zephyr's extra_post_build_commands: that property
# is read inside find_package(Zephyr), so set here it would do nothing.

if(CONFIG_ARM)
  set(radiant_workq_elf "${ZEPHYR_BINARY_DIR}/${KERNEL_ELF_NAME}")
  set(radiant_workq_map "${ZEPHYR_BINARY_DIR}/${KERNEL_MAP_NAME}")
  set(radiant_workq_script "${CMAKE_CURRENT_LIST_DIR}/../scripts/check_workq_stack.py")
  set(radiant_workq_stamp "${CMAKE_CURRENT_BINARY_DIR}/workq_stack.checked")
  add_custom_command(OUTPUT "${radiant_workq_stamp}"
    COMMAND ${PYTHON_EXECUTABLE} "${radiant_workq_script}"
      --elf "${radiant_workq_elf}" --map "${radiant_workq_map}"
      --build-dir "${CMAKE_BINARY_DIR}" --config "${DOTCONFIG}"
      --objdump "${CMAKE_OBJDUMP}"
    COMMAND ${CMAKE_COMMAND} -E touch "${radiant_workq_stamp}"
    DEPENDS ${logical_target_for_zephyr_elf} "${radiant_workq_elf}" "${radiant_workq_script}"
    COMMENT "Checking the system work queue's stack"
    VERBATIM)
  add_custom_target(radiant_workq_stack ALL DEPENDS "${radiant_workq_stamp}")
endif()
