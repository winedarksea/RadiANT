/* SPDX-License-Identifier: Apache-2.0 */
/*
 * trainer_node.h - what main.c and trainer_shell.c say to each other.
 */

#ifndef TRAINER_NODE_H_
#define TRAINER_NODE_H_

#include <stdint.h>

struct shell;

/* The simulated rider, from the `rider` shell command. Stored and picked up
 * by the next model tick on the workqueue, so the shell thread never touches
 * the model. A negative argument leaves that part unchanged. vary: 0 steady,
 * else the varying rider from the start of its sequence. */
void trainer_node_set_rider(int32_t power_w, int32_t cadence_rpm, int32_t vary);

/* One status block: mode, road, rider, and what the model last produced. */
void trainer_node_print(const struct shell *sh);

/* Take the FE-C master off air for `ms`, then reopen it (from the system
 * workqueue). Returns 0, -EBUSY while a silence is running, or -EIO. */
int trainer_node_silence(uint32_t ms);

/* Register the ACK fault hook on the FE-C channel. Call before the channel
 * opens. Returns 0 or -EIO. Instrument build only (CONFIG_RADIANT_ACK_FAULTS,
 * instrument.conf). */
int trainer_ackfault_attach(uint8_t channel);

#endif /* TRAINER_NODE_H_ */
