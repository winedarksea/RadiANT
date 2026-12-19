/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The fixture of radiant/tests/act_tire: one tire (radiant_act_tire.c, a
 * reference device of future-components section 6) on radiant_act_core,
 * wrapped by radiant_ble_ecomp_core.c, and helpers that play a BLE
 * controller: a bonded link that holds control, Control Point writes, and
 * the procedure each write started.
 */
#ifndef TIRE_FIXTURE_H_
#define TIRE_FIXTURE_H_

#include <radiant/radiant_act_tire.h>
#include <radiant/radiant_ble_ecomp.h>

#define TF_MSGS 256

struct tf {
	struct radiant_act_core core;
	struct radiant_ble_ecomp e;
	struct radiant_act_tire tire;
	struct radiant_act_tire_config tc;
	struct radiant_act_config cfg;
	int64_t now;
	uint32_t rng;
	struct radiant_ble_ecomp_msg out[TF_MSGS];
	int n;
};

extern struct tf tf;

/* Reference device `device` (5-7) with the installation limits 1500-6000
 * hPa set (tools/ec_reference.py); `tweak` may change the tire's
 * configuration first. */
void tf_init(uint8_t device,
	     void (*tweak)(struct radiant_act_tire_config *tc));
/* As tf_init, the installation limits left unset. */
void tf_init_unset(uint8_t device);
void tf_advance(int64_t ms);
int tf_drain(void);
/* Link 0 bonded to a slot, holding control. */
void tf_control(void);
/* A Control Point write on link 0: the ATT result. */
uint8_t tf_write(const uint8_t *v, size_t n);
/* The procedure the last write started (the newest in the pool). */
struct radiant_act_proc *tf_last(void);
/* SET_PRESSURE `target` (reason 0xFF: none): the procedure. */
struct radiant_act_proc *tf_set_pressure(uint16_t target, uint8_t reason);
struct radiant_act_proc *tf_cmd1(uint8_t opcode);
struct radiant_act_proc *tf_step(int8_t steps);
struct radiant_act_proc *tf_mode(uint8_t mode);
struct radiant_act_proc *tf_preset(uint8_t index);
/* Set Parameter `pid` (2 bytes) over the Control Point: the procedure. */
struct radiant_act_proc *tf_param(uint8_t pid, uint16_t value);
struct radiant_act_proc *tf_list(uint8_t pid, uint8_t index, uint16_t value);
/* A kind page now. */
void tf_page(uint8_t page, uint8_t out[8]);
/* Whether an event `code` is in the log (newest first search). */
bool tf_has_event(uint16_t code);

#endif /* TIRE_FIXTURE_H_ */
