# SPDX-License-Identifier: Apache-2.0

"""Which ANT serial messages carry key material, and how much of each may be shown.

The one host-side copy of the rule that ``key_msg_keep()`` in
``apps/common/ant_serial_bridge.c`` (the firmware's host trace and
parser-buffer wipe) and ``key_keep()`` in ``tools/zwift_shim/dsi_siusbxp.c``
(the shim's log) apply. ``test_decode_pcap.py`` parses both C switch
statements and fails when this table drifts from either.

It lives here, not in ``ant_wire.py``, because that module is generated from
``protocol/ant_wire.yaml``.
"""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import ant_wire  # noqa: E402

# msg id -> (leading body bytes that are not key, required first body byte or
# None). A message whose first body byte differs from the required one carries
# no key: only an ENCRYPTION_INFO that sets the RNG seed is secret.
KEY_MSGS: dict[int, tuple[int, int | None]] = {
    ant_wire.MESG_NETWORK_KEY_ID: (1, None),             # network number
    ant_wire.MESG_SET_128BIT_NETWORK_KEY_ID: (1, None),  # network number
    ant_wire.MESG_SET_ENCRYPT_KEY_ID: (1, None),         # key number
    ant_wire.MESG_SET_ENCRYPT_INFO_ID: (1, ant_wire.ENCRYPTION_INFO_SET_RNG_SEED),
    ant_wire.MESG_CRYPTO_KEY_NVM_OP_ID: (2, None),       # operation, NVM index
    ant_wire.MESG_RADIANT_SET_KEY_ID: (2, None),         # channel, key length
    # Judged by id alone: sub-command 0x02 carries the host's private X25519
    # scalar, so no sub-command can leak by being classified wrongly.
    ant_wire.MESG_RADIANT_PAIRING_ID: (0, None),
}

# Every id that can carry a key, whatever its body says. For bytes whose
# framing is in doubt (a candidate that failed its checksum), where the body
# byte that would clear an ENCRYPTION_INFO is itself untrustworthy.
KEY_MSG_IDS = frozenset(KEY_MSGS)


def key_msg_keep(msg_id: int, body: bytes) -> int | None:
    """None for a message that carries no key material. For one that does, how
    many leading body bytes are not key and may be shown (never more than the
    body holds). `body` is the message body, channel or type byte first."""
    rule = KEY_MSGS.get(msg_id)
    if rule is None:
        return None
    keep, first = rule
    if first is not None and (not body or body[0] != first):
        return None
    return min(keep, len(body))
