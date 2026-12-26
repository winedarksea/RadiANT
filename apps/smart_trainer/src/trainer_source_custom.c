/* SPDX-License-Identifier: Apache-2.0 */
/*
 * trainer_source_custom.c - CONFIG_SMART_TRAINER_SOURCE_CUSTOM.
 *
 * NOTHING HERE IMPLEMENTS THE SEAM, deliberately. Your driver fills in a
 * struct trainer_source_ops (src/trainer_source.h) and calls
 * trainer_source_register() from a SYS_INIT at APPLICATION level, then calls
 * trainer_source_report() with each reading. Use src/trainer_sim.c as the
 * worked example.
 *
 * REPORT THE POWER YOU MEASURE, NEVER THE TARGET, in ERG too: "A target is not
 * a measurement" in trainer_source.h. To hold a target, call
 * trainer_erg_step() (apps/trainer/src/trainer_erg.h, already in this build)
 * from your brake's own loop and set the force it returns.
 *
 * If nothing registers, the trainer transmits FE-C with every measurement
 * invalid and declares no control mode: correct, visible, and never a
 * simulated rider on a real machine. main() logs the missing driver as an
 * error at boot.
 */
