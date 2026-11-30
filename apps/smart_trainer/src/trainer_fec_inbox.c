/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <string.h>

#include <radiant/radiant_profile_fec_tx.h>

#include "trainer_cmd.h"
#include "trainer_fec_inbox.h"

void trainer_fec_inbox_init(struct trainer_fec_inbox *inbox)
{
	*inbox = (struct trainer_fec_inbox){ .sequence = RADIANT_PROFILE_FEC_CMD_NO_SEQ };
}

static void remove_entry(struct trainer_fec_inbox *inbox, uint8_t index)
{
	inbox->count--;
	memmove(&inbox->entries[index], &inbox->entries[index + 1u],
		(inbox->count - index) * sizeof(inbox->entries[0]));
}

int trainer_fec_inbox_push(struct trainer_fec_inbox *inbox, const uint8_t *body, uint32_t epoch)
{
	uint8_t sequence = RADIANT_PROFILE_FEC_CMD_NO_SEQ;
	struct trainer_fec_entry *entry;

	if (trainer_cmd_fec_page_supported(body[0])) {
		/* FE-C 8.12.3.2 counts every supported command, even if superseded. */
		inbox->sequence = (inbox->sequence >= 254u) ? 0u : (uint8_t)(inbox->sequence + 1u);
		sequence = inbox->sequence;
		for (uint8_t i = 0u; i < inbox->count; i++) {
			if (inbox->entries[i].body[0] == body[0]) {
				remove_entry(inbox, i);
				break;
			}
		}
	} else if (body[0] == RADIANT_PROFILE_FEC_PAGE_USER_CONFIG ||
		   body[0] == RADIANT_PROFILE_FEC_PAGE_REQUEST) {
		if (inbox->request_count == TRAINER_FEC_INBOX_REQUEST_SLOTS) {
			return -ENOMEM;
		}
		inbox->request_count++;
	} else {
		return -ENOTSUP;
	}

	/* At most four distinct control pages and three configuration/requests. */
	entry = &inbox->entries[inbox->count++];
	memcpy(entry->body, body, sizeof(entry->body));
	entry->sequence = sequence;
	entry->epoch = epoch;
	return 0;
}

bool trainer_fec_inbox_pop(struct trainer_fec_inbox *inbox, struct trainer_fec_entry *entry)
{
	if (inbox->count == 0u) {
		return false;
	}

	*entry = inbox->entries[0];
	remove_entry(inbox, 0u);
	if (entry->sequence == RADIANT_PROFILE_FEC_CMD_NO_SEQ) {
		inbox->request_count--;
	}
	return true;
}
