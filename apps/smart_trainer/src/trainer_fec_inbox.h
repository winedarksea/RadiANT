/* SPDX-License-Identifier: Apache-2.0 */
#ifndef TRAINER_FEC_INBOX_H_
#define TRAINER_FEC_INBOX_H_

#include <stdbool.h>
#include <stdint.h>

#define TRAINER_FEC_INBOX_CONTROL_SLOTS 4u
#define TRAINER_FEC_INBOX_REQUEST_SLOTS 3u

struct trainer_fec_entry {
	uint8_t body[8];
	uint8_t sequence;
	uint32_t epoch;
};

/* Receive order across all retained pages. Callers serialize push and pop. */
struct trainer_fec_inbox {
	struct trainer_fec_entry entries[TRAINER_FEC_INBOX_CONTROL_SLOTS +
					 TRAINER_FEC_INBOX_REQUEST_SLOTS];
	uint8_t count;
	uint8_t request_count;
	uint8_t sequence;
};

void trainer_fec_inbox_init(struct trainer_fec_inbox *inbox);

/* Replace a waiting control page of the same kind, or append a page 55/70.
 * Returns 0 if queued, -ENOTSUP if ignored, or -ENOMEM if the 55/70 slots are full.
 */
int trainer_fec_inbox_push(struct trainer_fec_inbox *inbox, const uint8_t *body, uint32_t epoch);
bool trainer_fec_inbox_pop(struct trainer_fec_inbox *inbox, struct trainer_fec_entry *entry);

#endif /* TRAINER_FEC_INBOX_H_ */
