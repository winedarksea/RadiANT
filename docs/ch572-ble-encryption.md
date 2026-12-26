# Can the CH572 trainer encrypt its Bluetooth link?

Checked by: nothing re-runs this record. The measurements of 2026-12-25 build from
[`radiant/port/ch572/enc_bench/`](../radiant/port/ch572/enc_bench/) and from the
trainer with `-DBLE_SECURITY=ON`; they need the board and a PC.

**Go, with conditions.** The trainer paired with a Windows PC by the current method, LE
Secure Connections, in about 5 s. It then took commands over the encrypted link
as fast as without encryption, while it sent ANT+ FE-C on the same radio. All
cryptography is software, from flash. It costs 8 KB of flash and 144 bytes of
SRAM; a smaller console input buffer gives 64 of those back.

The conditions:

1. **About 70 bytes of SRAM must be found.** With commands from both sides, 364
   bytes of stack were never used, against the limit of 400. The more realistic
   simulated rider, added since, takes 32 more. [Savings](#where-more-sram-could-come-from) exist.
2. **Random numbers need a decision.** The datasheet names no random number generator. The
   spike uses the jitter of the chip's slow oscillator, which looks good but has not been
   assessed properly.
3. **Someone must decide who may pair.** Without a button or a display, any phone
   nearby can pair with the trainer and control it.
4. The code is a spike. It has had no review and has no unit tests of its own.

## What it protects against

| | No encryption (today) | Legacy "Just Works" | Secure Connections "Just Works" | A bond, and new pairings only when allowed |
|---|---|---|---|---|
| Someone who listens reads the data | Yes | Yes, if they heard the pairing | No | No |
| Someone injects commands into a running link | Yes | Yes, if they heard the pairing | No | No |
| An attacker in the middle while pairing | Yes | Yes | **Yes** | Only in the allowed moment |
| A stranger connects and takes control | Yes | **Yes** | **Yes** | No |

Encryption alone does not stop the stranger. That takes a rule such as "pair only in the
first minutes after power-up". The first three columns follow from the
[Core specification](https://www.bluetooth.com/wp-content/uploads/Files/Specification/HTML/Core-61/out/en/host/security-manager-specification.html)
and [NIST SP 800-121](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-121r2-upd1.pdf),
which says legacy pairing "should be considered broken" against a listener.

**What the FTMS specifications ask.** The
[profile](https://files.bluetooth.com/download/ftmp_v1-0-1/), section 6.1, wants the Control
Point at security mode 1, level 2 or higher: encrypted, where Just Works is
enough. The other characteristics need nothing. Machines in public places
"should not request bonding"; private ones may.

**What is done in practice.** Zwift on Android controlled this trainer without encryption
([bench record](evidence/bench/2026-12-25-ch572.md)). Two open-source trainers,
[FortiusANT](https://github.com/WouterJD/FortiusANT) and
[SmartSpin2k](https://github.com/doudar/SmartSpin2k), declare no encryption for the
Control Point either. We found no source on what commercial trainers do. An
app that never pairs would be shut out by a trainer that insists.

## What it costs

At 100 MHz. "Stack" is the depth of the operation itself.

| | Time | Stack | How known |
|---|---|---|---|
| AES-128, one block, from flash | 0.43 ms | 80 B | Measured |
| The same with the code in SRAM (328 B) | 0.20 ms | 80 B | Measured |
| The same with its table in SRAM too (256 B more) | 0.06 ms | 80 B | Measured |
| Our provenance code's AES, from flash | 0.70 ms, and 176 B of static SRAM | 136 B | Measured; SRAM from its source |
| Encrypt a full packet, 27 bytes | 3.1 ms | 224 B | Measured |
| Decrypt and check one | 3.1 ms | 240 B | Measured |
| Encrypt 9 bytes, a typical answer | 2.2 ms | 224 B | Measured |
| CMAC over 65 bytes (pairing) | 3.0 ms | 176 B | Measured |
| P-256, key pair or shared secret | 1.00 s, in 10,343 steps of at most 0.2 ms | 100 B, and 296 B lent | Measured |
| The same with p256-m, in one piece | 1.70 and 1.69 s | 536 and 584 B | Measured |

- **P-256 fits because it is cut into single field operations.** Its numbers live in the console's
  output buffer, lent for the pairing. The console is mute meanwhile. Four
  different private keys took exactly the same number of cycles.
- **AES reads its table by secret values**, so its time can depend on the key. Nobody
  has assessed whether that can be used from outside.

| In the trainer image | Without | With | How known |
|---|---|---|---|
| Flash | 80.4 KB | 88.5 KB | Map |
| Static SRAM | 10,576 B | 10,720 B; 10,656 B with a 64-byte console input | Map |
| Main loop's depth while planning an ANT message | up to 788 B | the same | Measured, includes the probe |
| Main loop's depth in AES, and in P-256 | | 496 B, 240 B | Measured |

**Why the stack hardly suffers:** the cryptography runs in the main loop, at less depth than
RadiANT's planning already needs. So the worst case stays where it was, and only the
static SRAM counts: 492 - 80 = 412 bytes. **Measured later with ANT+ commands
arriving, it was 364.** So the encrypted link does go deeper, by about 48 bytes; where was
not looked into.

## What was tested on the air

The trainer image, the PC's Bluetooth, and FE-C sent on ANT+ with nobody
listening.

| Test | Result |
|---|---|
| Known answers from FIPS-197, RFC 4493 and the Core specification, on the chip | All right; a changed bit and a point beside the curve are refused |
| Pairing | 30 of 30 in two test loops, 4.8 to 5.1 s each, a new key pair every time. ANT+ sent all of its messages on time. Before those loops the link was once lost right after a pairing; the cause is not known |
| Reconnect with the stored key, also after a reset of the board | Encrypted each time, 1 of 1 each |
| Key erased on the board only | The board refuses, and Windows does not connect until it forgets the board |

Commands back to back, 60 or 90 s each but for one:

| Connection interval | | Commands, all answered right | Median | Events missed | Bike data, one a second |
|---|---|---|---|---|---|
| 15 ms | Not encrypted | 1392 and 953 | 60 ms | 8 of 6016, 1 of 4014 | all, longest gap 1.05 s |
| 15 ms | Encrypted | 1433 and 1436 | 60 ms | 3 of 6016, 6 of 6015 | all, longest gap 1.04 s |
| 15 ms, 5 minutes | Encrypted | 4765 | 60 ms | 8 of 20,017 | all 300, longest gap 1.05 s |
| 40 ms | Not encrypted | 543 | 160 ms | 2 of 2260 | all, longest gap 1.08 s |
| 48.75 ms, as Windows chose with a bond | Encrypted | 440 | 195 ms | 1 of 1852 | all, longest gap 1.12 s |

In the last two rows the difference is the interval, four of which make a command. One command on
the unencrypted link took 1.9 s; the rest at 15 ms took at most 0.12 s.

The longest pass of the main loop grew from 2.4 to 4.2 ms, and to 5.1 ms while pairing. Encryption waits until neither
radio needs the processor for 3.5 ms, so nothing collided. Lost packets were sent again and the
packet counters stayed in step.

**Another client.** During the first test loop some client held the link without encryption for
over 80 s, and two of the twelve rounds found no trainer. We do not know which device that
was: the tablet with Zwift, or Windows. Everything here depends on who gets the
single connection.

**With commands from both sides**, four minutes on the encrypted link, the 5340 as the
ANT+ controller: the link held, 24 of 24 Bluetooth targets showed over ANT+ and 4 of 4 the
other way, all 32 Control Point commands succeeded, no ANT+ reply was late, and 96 of 114 ANT+
commands were acknowledged at the first try (84 %; 108 of 116 on the open link just
before, and one run each does not separate them).

**Not tested:** ANT+ commands during the pairing itself; a phone, a tablet or
Zwift; a Control Point that refuses unencrypted writes; a range where packets
get lost; an hour's run; attacks; a full key store.

## How it works

- **Packet counters** follow the queue. A packet is encrypted once, when it enters the queue. Sent
  again it is the same bytes, and a missed event changes nothing. Empty packets are not
  encrypted. The answer after 150 us therefore needs no cryptography.
- **Encryption start** needs three exchanges, and a pause for a new key is written but
  untested. Reconnecting takes a few milliseconds of calculation, not a new pairing.
- **Pairing** brings one packet longer than 27 bytes, the public key. It is put
  together from its pieces in the lent buffer. The specification allows 30 s.
- **One bond** is a 24-byte record in the last flash sector. Writing it takes 0.24 ms with
  interrupts off. The sector holds 128 records and is erased only at a start, before the
  radio is on. The light keeps its last mode in the same sector; the trainer keeps nothing there.
- **The random seed** adds up 512 edges of the slow oscillator. Its period of 30.6 us varied with
  a standard deviation of 0.51 us, about 4.6 bits an edge by simple counting over 2048
  edges. We count on far less. That is no proper entropy test.

## Where more SRAM could come from

| Saving | Bytes | Risk |
|---|---|---|
| Console input 128 to 64 | 64 | Done in the spike. Long pasted input waits |
| A product without the USB console | about 340 | 850 bytes go, but pairing needs 512 of them. No console, and no flashing over USB |
| ANT's encryption and burst settings, which a trainer never uses | 126 | A build switch in shared code |
| ANT's search state, which a master never uses | 232 | The same, with more places to change |
| FTMS description in flash | about 90 | Small; its limits are filled in at the start today |
| Scan answer in flash | 34 | Small; the name holds the device number |
| Radio counters | about 100 | Less to see on the bench |
| Sharing the 264-byte Bluetooth receive buffer | none safely | The radio may write to it at any event |
| Moving more radio code out of SRAM | none | Tried before: Bluetooth's answer comes too late |

The sizes are from the map, "about" where they are sums or estimates. Only the first was tried.

## Alternatives

- **Legacy pairing** needs no P-256. It would save about 2 KB of flash and 5 s once, and
  no SRAM that lasts. It gives a listener the key, so there is no reason to choose it. The spike
  refuses a client that knows nothing newer.
- **WCH's own Bluetooth library.** It offers pairing and an AES call (`LL_Encrypt()` in
  `CH572BLEPeri_LIB.h`). WCH's peripheral example took about 85 KB of flash and 8.6 KB of
  static SRAM in our own test link, which lacked a few small functions. That includes the library's 3.5 KB heap. RadiANT and
  the trainer would not fit beside it, and it would have to share the radio with
  RadiANT. We found no public description of the AES unit's registers in the
  datasheet, the headers or the 2.4G guide.
- **Another chip.** The [nRF52805](https://www.nordicsemi.com/Products/nRF52805) has documented AES and
  24 KB of SRAM, at about $1.30 in quantity. RadiANT already builds for it, but it was only emulated.
- **Protection above Bluetooth** would need our own app. FTMS apps know nothing of it.
- **Staying without** works with the apps tried so far and does not follow the FTMS profile.

## Recommendation

Go on with Secure Connections, **optional for the client**: an app that pairs gets
encryption, and one that does not works as today. In this order:

1. Take savings of at least 70 bytes, then run an hour with commands from both sides,
   encrypted. Stop if fewer than 400 bytes of stack stay unused.
2. Decide on the random numbers and on who may pair.
3. Unit tests and a review of the pairing and link code, then a phone and Zwift.

It remains a demonstrator: encryption does not make this a qualified Bluetooth stack.

## Sources

p256-m by Manuel Pégourié-Gonnard (Apache-2.0 or GPL-2.0-or-later) was read, and its
formulas and constants are used under Apache-2.0; it was linked only for the comparison.
The pairing's key functions f5 and f6 have no test of
their own: Windows accepted their results. micro-ecc (BSD-2-Clause) was not measured; its documents
give 772 to 924 bytes of SRAM. No closed library was
disassembled, and no undocumented register was tried.
