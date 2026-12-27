/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rm_wait.c - see rm_wait.h.
 *
 * Provenance: this project's own code.
 */
#include "rm_wait.h"

static K_SEM_DEFINE(wake, 0, 1);

void rm_wake(void)
{
	k_sem_give(&wake);
}

bool rm_wait(struct k_msgq *q, void *event, bool idle)
{
	if (k_msgq_get(q, event, K_NO_WAIT) == 0) {
		return true;
	}
	(void)k_sem_take(&wake, K_MSEC(idle ? RM_SLEEP_MS : RM_TICK_MS));
	return k_msgq_get(q, event, K_NO_WAIT) == 0;
}
