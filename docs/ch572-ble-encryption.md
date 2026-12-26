# Encryption on the CH572 trainer's Bluetooth link

Checked by: `radiant.port_ble.security`, `radiant.port_ble.button` and `radiant.ch572_bond` on every full test
run. The board's figures of 2026-12-25 are repeated by nothing; their scripts are in
[`archive/benchmarks/2026-12-25-ch572-enc/`](../archive/benchmarks/2026-12-25-ch572-enc/).

**It works, and it is optional.** An app may pair with the CH572 trainer, by LE Secure
Connections "Just Works", and then its link is encrypted. An app that never pairs, like
Zwift on Android, controls the trainer as before. All cryptography is software. Pairing takes
about 5 s, once; commands are as fast as without, with ANT+ FE-C on the same radio.
`-DBLE_SECURITY=OFF` builds the trainer without any of it.

**What that means for safety:**

- **A stranger can still take control without pairing**, because pairing is optional. Encryption
  protects the rider who paired from listeners and from commands slipped into their link. It
  does not decide who may connect.
- **Just Works does not stop an attacker who is active during the pairing itself.** The board has no
  display or keys to compare a number with.
- **It is not a qualified Bluetooth stack**, and its random numbers are not from a certified
  generator. It remains a demonstrator.

## What it protects against

| | Not paired | Paired |
|---|---|---|
| Someone who listens reads the data, also if they heard the pairing | Yes | No |
| Someone injects commands into the running link | Yes | No |
| An attacker in the middle while pairing | | **Yes** |
| A stranger connects first and takes control | **Yes** | **Yes** |

The FTMS [profile](https://files.bluetooth.com/download/ftmp_v1-0-1/), section 6.1, wants an
encrypted link for the Control Point, for which Just Works is enough. We do not insist,
because an app that never pairs would be shut out. Two open-source trainers,
[FortiusANT](https://github.com/WouterJD/FortiusANT) and
[SmartSpin2k](https://github.com/doudar/SmartSpin2k), do not either. Legacy pairing is refused: it gives a
listener the key.

## Who is known: the bonds

| Case | What happens |
|---|---|
| A new client pairs | It gets one of 8 places |
| All 8 are taken | New clients are refused ("pairing not supported") and can go on without encryption. Nobody is pushed out. The console's `K 0` forgets all bonds, and so does a product's button |
| A known client lost its key and pairs again | Its bond is replaced, if it sends the same secret identity key (IRK) as before. Phones and Windows do |
| Someone else claims a known client's address | Refused; the old bond stays. The exception is another device that this client has paired with: it was given the same identity key. The client's next encryption then fails, and the link ends |
| The board lost the key (after `K 0` or the button) | It refuses to encrypt and the link stays open. The client must forget the trainer and pair again; Windows does not connect until then |
| A client without an identity key | It is remembered by its address if that is a lasting one, but cannot renew its bond. With a changing address it gets encryption for this connection and no bond |

A stranger can still fill the free places, or take a place under an address that a
later client will use. Both end with `K 0` or the button.

**Pairing that is always open is for the development kit only**, which has no button to use. A
product is expected to have a pairing button and a light. Built with `-DBLE_PAIR_BUTTON=<pin>` and
`-DBLE_PAIR_LIGHT=<pin>`, the trainer takes a new
pairing only if it starts within 60 s of a 3 s hold, and one for each hold. A pairing begun in time may finish later. Bonded clients reconnect without it. That stops
strangers from filling the places at other times. It does not stop one from taking control without
pairing ([details](../radiant/port/ch572/README.md#bluetooth-beside-radiant)). It has not been tried on a board.

**Holding that button for 15 s erases every bond.** The light warns from 7 s, and letting go before 15 s
erases nothing.

- **An encrypted link ends first, and so does a pairing under way**, or its new key would be stored after
  the erase. A client that is connected in the clear stays.
- **The erase is one record of 64 bytes.** If the power goes before it is complete, all the bonds are still
  there and the light has not confirmed: hold again. Once it is complete no key comes back,
  whatever happens at the next start, and clients can pair (if one is refused, restart the device: after some 30 pairings
  without a restart it takes no more). A test cuts the power at every write and erase, and again in the
  start after it.
- **The keys stay readable in the flash until the next start**, which wipes them. Before giving the
  trainer away, erase and then restart it.

**Storage.** Two flash sectors take turns, as a log of 64-byte records with a check sum. A bond is one write
of 0.3 ms with interrupts off, in a gap between radio slots. Erasing and moving happen only at
a start, before the radio is on. A power cut at any write or erase leaves the old bonds or the
new ones, never fewer; a test cuts the power at each. Between two starts about 30
pairings fit, then new ones are refused until the next start. The light's stored mode is in another sector, and the
trainer's image is linked so that it cannot reach either. **The keys are readable** by anyone with the board and a
flash tool, as we do not set the chip's read protection.

## How it works

- **The answer after 150 us needs no cryptography.** A packet is encrypted once, when it enters the
  queue, and decrypted when it leaves. One sent again is the same bytes, so a missed event never uses
  a nonce twice. Each start of encryption takes fresh random numbers of ours.
- **Work waits for a gap.** Every step first asks how long both radios leave the
  processor alone. P-256 is cut into 10,343 steps of at most 0.2 ms.
- **Order is strict.** From the request for encryption on, a packet in the clear, out of its
  turn or with a wrong check ends the connection. In pairing, a message that is wrong, repeated
  or early ends the pairing. So does 30 s of silence, and then there is no pairing before the next
  connection.
- **Keys are checked.** A public key beside the curve, or with our own x, is refused.
- **A bond is stored only once the link is encrypted with its key.**
- **Pairing borrows the console's output buffer**, 512 bytes, which is wiped before it goes
  back. The console is mute for those 5 s.
- **A pause for a new key** (`LL_PAUSE_ENC_REQ`) is supported; only tests have used it. Without a
  stored bond the key is gone once pairing is over, so such a pause ends the link.
- **Encryption can delay a change of timing.** Packets wait for a gap of 4.5 ms and are opened one by one. If the
  radios are so busy that a change of the interval or the channels is opened after its time, the link ends. We
  have not seen it.

## Random numbers

**Good enough by a wide margin in our measurement, on one board, and not certified.** The datasheet names no random
number generator. A sample is the time between two edges of the chip's slow RC oscillator,
in cycles of the crystal's clock, lowest byte.

| 1000 starts of 7000 samples each, chip otherwise idle | Bits of min-entropy in a sample |
|---|---|
| Most common value, NIST SP 800-90B 6.3.1 | 2.3 |
| Lowest of all NIST's estimates for one sequence, bit by bit | **1.85** |
| Restart test, rows and columns | 2.27; NIST's check of the restarts passed |
| **What the code counts on** | **0.5** |

NIST's own [tool](https://github.com/usnistgov/SP800-90B_EntropyAssessment) made these figures, on the PC.

- A start takes 1024 samples (at 0.5 bit, 512 bits; about 60 ms by calculation) and each pairing 512 more. CMAC
  condenses them to a 128-bit state, keyed by the old one. AES draws numbers from it, and the state
  moves on at each draw.
- **Two health tests see every sample**: 61 equal ones in a row, or 422 of 512 like the first. The
  most seen were 11 and 151. If one fails there is no pairing and no encryption until
  the next start.
- An earlier figure of 4.6 bits was too high: most of that spread came from USB
  interrupts, which someone could predict. The figures above were measured with interrupts off;
  the trainer samples with them on, which was not measured by itself.
- Not tried: other boards, cold, heat, or an attacker who disturbs the supply.

## What it costs

| In the trainer image | Without | With | How known |
|---|---|---|---|
| Flash | 81.5 KB | 92.3 KB | Map |
| Static SRAM | 10,608 B | 10,544 B | Map |
| Stack never used, commands from both sides | 460 B, in an earlier image with 32 B less static SRAM | 492 B in the run paired and in the one not; 444 B was the lowest, with ANT+ commands during pairings | Measured |

**It needs less SRAM than the build without.** The description of the machine moved to flash, and the
advertisements use the connection's packet queue, which is idle then. The limit is 400 bytes of stack never used.

**Encryption is not the deepest part of the stack.** By the compiler's figures its main loop needs up to
464 bytes, and RadiANT's planning of a message up to 1104. A copy of the stack at its deepest, after seven
pairings with ANT+ commands, showed that planning with a radio interrupt on top, and nothing of the
encryption. So the figure depends on where an interrupt happens to land: 492, 460 and 444 bytes came from the
same code. That most likely explains the 48 bytes that the prototype used beyond its calculation. It also means that
a measurement is no upper limit.

At 100 MHz, measured with [`enc_bench`](../radiant/port/ch572/enc_bench/):

| | Time |
|---|---|
| AES-128, one block, from flash | 0.43 ms |
| Encrypt or decrypt a full packet, 27 bytes | 3.1 ms |
| Encrypt 9 bytes, a typical answer | 2.2 ms |
| CMAC over 65 bytes | 3.0 ms |
| P-256, key pair or shared secret | 1.00 s |

AES reads its table by secret values, so its time can depend on the key. Nobody has assessed
whether that can be used from outside. P-256 took the same number of cycles for four different keys.

## What was tested

**On the air**, with this PC's Bluetooth, and a RadiANT nRF5340 as the ANT+ controller:

| Test | Result |
|---|---|
| Pairing, a new key pair each time | 34 of 34 in the counted loops, 5.0 to 5.3 s each, 17 of them with ANT+ commands at the same time |
| ANT+ commands during 10 of those pairings | 35 of 45 acknowledged at the first try, all 35 answered right; no late answer |
| Reconnect with the stored key, also after a reset of the board | Encrypted each time |
| Key deleted on the PC only | It pairs again, and its bond is replaced |
| Key deleted on the board only | Refused, and Windows does not connect until it forgets the trainer |
| The board drops the link in the middle of a pairing, 6 moments | The next connection and the next pairing work, the old bond is kept |
| FTMS conformance (`ble_central.ps1`) | Not paired: 20 pass, 0 fail. Paired: 21 pass, 0 fail. The check that an unencrypted command is refused fails, as intended |
| Commands from both sides, 4.8 minutes each | Both links held. All 40 Control Point commands worked, each way every target arrived. ANT+ commands acknowledged at the first try: 136 of 147 encrypted, 117 of 145 not |
| Commands from both sides for an hour, encrypted | Link held for 3601 s, longest gap 1.16 s. All 496 Control Point commands worked and 1731 of 1799 ANT+ commands were acknowledged at the first try. 460 B of stack never used. In 16 of 372 checks the power was not yet near its target 5 s after a large step; it was 2 to 3 s later |
| Bluetooth commands back to back at 15 ms, 3 x 25 s each | 1196 encrypted and 1202 not, none wrong, median 60 ms both |

The longest pass of the main loop was 2.5 to 5.0 ms, paired or not. RadiANT lost no slot in any of these runs.

**After an independent review** three faults were fixed: a rare carry lost in the P-256 arithmetic, an answer
sent between the pieces of our public key, which a phone that reads while it pairs would have met as a
30 s hang, and a pairing message accepted although it claimed to be longer. The table above is
from before that. Repeated with the fixes, on 2026-12-26:

| Test | Result |
|---|---|
| Pairing while the PC reads a value again and again | 8 of 8, 6.1 to 6.4 s; 697 reads during pairings, none wrong |
| Pairing with ANT+ commands | 8 of 8; 31 of 34 acknowledged at the first try, all 31 answered right |
| FTMS conformance, not paired | 20 pass, 0 fail |
| Commands from both sides, encrypted, 4.8 minutes | Link held, all 40 Control Point commands worked, 141 of 149 ANT+ commands acknowledged at the first try, 492 B of stack never used |
| The same for an hour | Link held for 3600 s, longest gap 1.13 s. All 496 Control Point commands worked, 1729 of 1804 ANT+ commands were acknowledged at the first try, 492 B of stack never used. 13 of 372 checks found the power still far from a target set 5 s earlier, each after a large step down |

One link was once lost right after a pairing, with the prototype. We did not find out why, and have not seen it
again. The review found faults in the prototype that could do it: it took a request for encryption in any state, and could
start a long calculation just before a radio event.

**On the test server**, with a client that the test plays: published vectors for AES, CCM, CMAC, P-256 and
the pairing functions; each pairing message missing, repeated, cut, too long, changed and
out of order; a disconnect at every event; lost packets both ways; the start and the pause of encryption
out of order; random packets at any point. All run with address and undefined-behaviour checks.

**Not tested:** Zwift or the Garmin Edge with this image, a phone or tablet that pairs, range, attacks by anyone but us, and the bonds
over years of use.

## Alternatives

- **WCH's own Bluetooth library** has pairing and an AES call. Its peripheral example took about 85 KB of
  flash and 8.6 KB of static SRAM, so RadiANT and the trainer would not fit beside it. We found no
  public description of the AES unit's registers.
- **Another chip.** The [nRF52805](https://www.nordicsemi.com/Products/nRF52805) has documented AES, a random
  number generator and 24 KB of SRAM. RadiANT builds for it, but it was only emulated.
- **p256-m** by Manuel Pégourié-Gonnard, whose formulas and constants we use under Apache-2.0
  ([third-party.md](third-party.md)), does the same in one piece of 1.7 s with 536 to 584 bytes of stack.
