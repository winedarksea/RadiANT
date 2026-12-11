# Running dynamics from a Garmin HRM-Pro, on air (2026-12-11)

Checked by: nothing automated. These are receive-only captures, taken with a
host script on the Pro Micro (`EE6986854FD72803`, v1.3.0 promicro image) as
an ANT dongle. Every channel was opened as a receive-only slave (channel type
0x40), so the sniffer sent nothing to the strap.

**Setup.** A Garmin watch in run mode was paired to a Garmin HRM-Pro and was
the RD session leader. Nobody was running, so every metric reads 0. The
captures ran for 90 s and 60 s, about 1 m from the strap.

## What the strap transmits

| Channel | Device type | Device # | Trans type | RF | Period | Pages heard |
|---|---|---|---|---|---|---|
| Heart rate | 0x78 | 42347 | 0xD1 | 57 | 8070 | 0x0A (main), 0x01, 0x02, 0x03, 0x04 (capture 2 only), 0x06, 0x07, 0x09, 0x71, 0x72, 0x79 |
| Running dynamics | 0x1E | 42347 | 0xD1 | **3** | 8070 | 0x00, 0x01, 0x50 |
| Stride (SDM) | 0x7C | 42347 | 0xD5 | 57 | 4096 | 0x01, 0x02, 0x59 |

All three channels share one 20-bit device number: the 0xD high nibble of
the transmission type extends #42347. The low nibbles are what each profile
specifies: 1 for heart rate and HR-RD, 5 for SDM.

## Capture 1: the watch leading in run mode (90 s and 60 s)

- **No HR page 0x04 at all.** The main page is 0x0A, which has page 4's
  layout (byte [1], the previous and current beat times, the count and the
  HR). Byte [1] read **0xFF** throughout.
- HR page **0x72** was heard 12 times: `72 01 49 20 | fb 96 0f 52`, with
  bytes [4..7] the HR shared tail. It carries the page toggle (0xF2 heard).
- RD on RF 3. **RD page 1's session-leader field read 8265 (0x2049)**, where
  the profile says an HR-RD strap reports 0xFFFF. 0x2049 is also bytes
  [2..3] of page 0x72.
- **RD page 0's bidirectional bit read 1**, where the profile says the field
  is unused on HR-RD.
- The RD channel serves common page 80 in its rotation.

## Capture 2: the owner exits run mode (120 s)

The owner was asked to exit run mode about 30 s in. The first change shows at
18 s, so the exit may have come early.

| t (s) | HR page 0x04 byte [1] | RD frames on RF 3 |
|---|---|---|
| 0-19 | (no page 0x04) | yes, leader 8265 |
| 19.4 | 0x03 (2475 MHz) | stop at 20 s |
| 42.8 | 0x02 (2439 MHz) | none |
| 52.9 | 0x01 (2403 MHz) | back from 52 s |
| 98.2 | 0x01 | stop at 98.7 s |
| 102.9-118.7 | 0x04 (2461 MHz) | none |

- From 18 s on, **page 0x04 appears about every 10 s** (1-3 copies), each
  time just after a burst of HR page **0x71** (`71 01 00 ff ..`). Byte [1] is
  the RD frequency enum, as 6.9.2 says.
- **The RD channel moves between the four frequencies**, and page 4 byte [1]
  tracks the move. RF 3 carried RD exactly while byte [1] read 1.
- **Byte [1] never read 0**, so the session did not close in 120 s.
- Page 0x0A byte [1] read 0xFE in this capture (0xFF in capture 1).
- Page 0x72 at 22.9 s still read byte [1] = 0x01 while page 4 said 0x03 and
  RF 3 was silent. **Page 0x72 is not the frequency.** What 0x72 and 0x71
  mean is not established.

## Consequences

- A receiver following an HR-RD strap has to keep reading page 4 byte [1]
  while the RD channel is open, and reopen when the value changes. It must
  not treat a quiet RD channel as the end of the session. On this strap page
  4 can be absent for long stretches (all of capture 1), so a receiver that
  only reaches the RD channel through byte [1] may wait a long time. A
  receiver that already knows the strap's device number can search the four
  frequencies instead.
- **HR pages 0x71 and 0x72 collide with the RadiANT compat allocation.**
  `radiant_profile_compat.h` registers 0x70..0x72 in the HR page space (0x71
  Tier I identity, 0x72 Tier II data attestation). A Garmin strap puts other
  pages on both numbers. Anything that reads them on a 0x78 channel as compat
  has to reject these pages as not authenticated, and nothing should treat
  them as an attestation failure.
- Searching for the RD channel with the strap's device number and
  transmission type 0 works. So does a wildcard search. Both matched within
  6 s.

Still open: what the watch sends, and why the channel moved. That needs the
promiscuous sniffer: the watch's page 0x4A (layout, leader id width, whether
it is re-sent with a new frequency), whether its page 0x10 pings are
broadcast or acknowledged, and whether it requests page 0x4A with page 70.
