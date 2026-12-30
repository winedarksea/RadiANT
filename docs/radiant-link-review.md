# Improving RadiANT links while preserving ANT+ interoperability

Checked by: nothing — treat as narrative.

Engineering review, 2026-12-16, against revision `2aa3ea7c`. The experiments
below are proposals. This report makes no wire allocations or changes to
[existing decisions](decisions.md).

**Follow-up review, 2026-12-17** (against `7efba7d2`). Keep the eight-byte
1 M frame. For [larger messages](#larger-messages), choose the transport by
who needs the data and how soon. Test [one fixed fast frequency per component](#channel-selection-for-native-links)
first. A sleeping lever can find it on the first press without keeping time.
Both recommendations leave standard fitness profiles alone.

**Brought up to date, 2026-12-26** (against `ffb205ee`): what has been built and
measured since. Fast frequencies are not planned for now (owner, 2026-12-25). Their
sections stay as proposals.

## The goal

**A small maker can sell a low-risk product, such as a bike light, with no licence
or certification fees**. The product:

1. uses RadiANT for all communication between devices, with no Bluetooth;
2. uses an NFC tap if it needs a phone at all;
3. runs on a pre-certified BLE module, inside what that module was tested for;
4. is checked carefully by its maker, who then signs the declaration for the
   electronics other than the radio.

This is the US goal. The radio relies on the module's approval, because a maker
cannot sign for a radio there. We still suggest
[one paid lab session](#testing-and-declaring-it-yourself) for most makers, but the
design should not be what makes it necessary.

| Needed for the goal | State on 2026-12-25 | Next step |
|---|---|---|
| No licence fees, no Bluetooth | Ready. The library builds without BLE | None |
| A light in an ANT+ compatible network | Works with a Garmin Edge and a Varia, on the PB-03F and on the nRF52. The three form one network, a press on our light is noticed by the Edge, and its Peloton override works ([bench](evidence/bench/2026-12-25-light-press.md)). A PB-03F and an nRF52 light ran as a network for 45 minutes ([bench](evidence/bench/2026-12-25-phy62xx-bench.md#the-light)). The CH572's light works with an Edge 1040 and an nRF52 light too ([bench](evidence/bench/2026-12-25-ch572.md#with-a-garmin-edge-1040)) | None |
| ANT frames with BLE's modulation | The nRF default ([ADR 0032](decisions.md#adr-0032), which lists what is untested). Stock receivers decode it: two ANT sticks in one room needed 2.1 to 3.7 dB less power than for `Nrf_1Mbit` (benches of [12-16](evidence/bench/2026-12-16-ble-modulation.md) and [12-24](evidence/bench/2026-12-24-ble-default.md)). The bandwidth is still open: our analyser cannot judge it | A bandwidth figure from a lab or a better analyser |
| Proof on a certified module | Measured on both modules ([bench](evidence/bench/2026-12-25-spectrum.md)): outside the band 47 to 60 dB below the signal, and the second harmonic the same as BLE's. The PB-03F at its lower power missed our own "within 2 dB of BLE" limit, which is finer than the set-up repeats. The restricted bands' absolute limits are not measured, and the harmonic could be close to them | The bandwidth and the restricted bands, from a lab |
| A product to start from | `apps/bike_light` with `light.conf`: a button, a real off, the last mode, dimming, a watchdog and a battery level, run on the nRF52 and built for the nRF54L15. The battery level is on the Feather nRF52840 only. The PB-03F light has the same but for the battery level | A short [maker guide](radiant-light-maker-guide.md) is written. On the PB-03F kit, and on a CH572 with a wire as the button, off and wake [worked on one board each](evidence/bench/2026-12-30-hands-on.md) (12-30). Current in off mode is not measured on either |
| Phone setup by NFC | Design only. The basic light does not need it | [NFC setup](#phone-setup-by-nfc-tap) |

The change of modulation should also help very cheap BLE chips work in an ANT+
compatible way. Details are in the [low-cost route](#the-low-cost-route-for-small-makers).

**Link quality comes next: fix the timing of fast beacons.** The strongest link
evidence is a pair of gear changers that repeatedly collided on one frequency. A
small timing offset, different in each device, ended those long collisions
[on the bench](evidence/bench/2026-12-18-fast-beacon-offset.md), with no pairing step, no
clock and no page change. Moving the fast beacons off 2457 MHz, where every sensor is,
waits for a need.

## Suggested priorities

Each item must earn its place: it fixes something the bench or the
specification shows, or it opens a use that is not possible today. Everything
else waits for a product that needs it.

| Priority | Work | What it gives | State on 2026-12-27 |
|---:|---|---|---|
| 1 | Send ANT frames with BLE's 1 Mbit/s modulation | Two results from one test: perhaps a US product on a pre-certified BLE module without a radio approval of its own, if the module's grant covers these frames ([not proven](radiant-light-maker-guide.md)), and a way onto [very cheap BLE chips](#the-same-change-opens-very-cheap-ble-chips) | **Done**, the nRF default since 2026-12-24. The bandwidth needs a lab |
| 2 | A starter light with recommended module settings | A small maker has a product to copy | **Built and benched** (`light.conf;module.conf`, and on the PB-03F and CH572). The [maker guide](radiant-light-maker-guide.md) is written |
| 3 | Timing offset on fast beacons | Ends long collisions between two drivetrains. On the test rig (2026-12-18, `CONFIG_RADIANT_FAST_SLOT_OFFSET`): 0 of 1529 presses lost against 26 of 1530, P99 22 ms against 180 ms. One pre-set limit failed, on a single observer event | **Adopted**, on in `apps/equipment` and `apps/remote`. Tested [on real gear changers and a lever](evidence/bench/2026-12-26-timing-offset-runbook.md#9-the-counted-run-evening-of-2026-12-26): 0 of 448 presses lost beside another gear changer, against 37. It **failed** its limit on the delay of the slowest 5 % (8.8 ms more beside Bluetooth, 3 allowed); the owner keeps it on (2026-12-27) |
| 4 | Retry and confirmation for two remotes pressing together | Reliable chords, and no press lost without a sign | **Decided 2026-12-25, built** in `apps/remote`. [Bench 2026-12-26](evidence/bench/2026-12-26-two-levers.md): every lost press is shown, none runs twice; that fewer are lost was not shown |
| 5 | Home beacon on RF 57, one computed fast frequency per component | Moves 29 of 30 awake slots off RF 57. No channel choice for the rider | Waits for a need. Medium effort |
| 6 | Phone setup by NFC tap | Set up a RadiANT-only part from a phone, with no BLE in it and so no Bluetooth fee | Waits for a need. Medium effort |
| 7 | One comparison with BLE periodic advertising | Shows where the broadcast design is better and where it is not | Waits for a need. Medium effort |

**Also waiting for a need:** [a second fast frequency or hopping](#channel-selection-for-native-links),
[longer 1 M frames, parity and bursts beside BLE](#larger-messages), a
[Wi-Fi home bridge](#a-home-bridge-over-wi-fi), and asking a
module maker to add ANT to its own approval. That would be the cleanest answer,
but RadiANT is too small today to be worth a module maker's time.

**Dropped:**

| Idea | Why |
|---|---|
| Mixed 120 and 104 Hz rates | Both ends must agree on the rate, and two bikes with the same rate still collide. The timing offset does more for less |
| Choosing or moving to a quiet frequency | Needs measurement, an authenticated announcement and recovery. The bench found no better part of the band |
| Separate reply slots for each remote | The component would listen through empty slots for a case that retries can solve |
| A 2 Mbit/s format | Costs about 3 dB of sensitivity to save about 2 µA ([earlier finding](evidence/backends/history.md)), and no profile needs the data rate |
| IEEE 802.15.4 in place of BLE's modulation | It [cannot form an ANT frame](#ieee-802154-cannot-take-bles-place), so no ANT+ device would hear it |
| ANT Advanced Burst as a general way to enlarge pages | It serves a peer transfer. [Interoperability with a peer that needs it](#larger-messages) remains open in [TODO](../TODO.md#bursts-and-acknowledged-transfers) |

## The low-cost route for small makers

**The example:** a small company makes a cheap bike light and wants it to join
an ANT+ compatible light network. Large companies can pay for their own tests
and licences, so this route is not designed around them.

| Cost | How this route handles it | What is left to pay |
|---|---|---|
| RadiANT | A clean-room design under Apache-2.0, with no membership, certification or per-unit fee. The product is a RadiANT device that is ANT+ *compatible*. It is not an ANT+ device, and it uses no Garmin stack or ANT+ logo ([ADR 0003](decisions.md#adr-0003)) | Nothing |
| Bluetooth | No BLE in the firmware, and no Bluetooth name or logo. Use [NFC](#phone-setup-by-nfc-tap) if a phone is needed | Nothing. With BLE, [12,000 USD](radiant-dual-radio.md#11-cost-radiant-only-is-the-cheaper-build) |
| US radio approval | A certified module whose grant covers the actual radio configuration. Confirm the [firmware and integration conditions](radiant-home-emc-testing.md#check-the-radio-before-designing-the-board) | The module and any evidence missing for the finished product |
| US test of the other electronics (Part 15 Subpart B) | [Self-declared](#testing-and-declaring-it-yourself), with no FCC ID | One emissions test. The party that signs must be [in the US](https://www.law.cornell.edu/cfr/text/47/2.1077). A product used only on a bicycle or e-bike, such as this light, may be [exempt from this test](radiant-fcc-exemptions.md). The radio module's grant is still needed |

### The light needs no phone

A head unit that supports light networks forms the network, and
[group sync](device-profiles.md#321-bike-lights-device-types-0x23-and-0x24)
between riders runs without any setup. So the cheapest light has a button, a
module and an LED driver. It needs neither NFC nor BLE. Add NFC only when there
is something to set from a phone, such as a custom flash pattern.

`apps/bike_light` is the starting point. Built with `light.conf` it is
[the starter light](../apps/bike_light/README.md#the-starter-light), and has run on
the Feather nRF52840, which carries a Raytac MDBT50Q module, and on Nordic's nRF52 DK
with the cheaper nRF52832 ([bench](evidence/bench/2026-12-25-light-press.md)). It
also builds for the nRF54L15 DK. A module with one of these chips needs a board
file rather than a port.

**The starter light has no shell and no console.** A button steps through the modes and
switches the light off, and it starts again in its last mode. It dims one PWM LED, by the
pattern's level, the intensity a controller sets and the steady 80/60/40/20 % modes,
and a brake is always full bright. The default build is still a bench fixture, with a
debug shell and LEDs that are fully on or off. The [maker guide](radiant-light-maker-guide.md)
takes a maker from the module to the signed declaration. **Still missing:** the current
in off mode, which is not measured.

### Use the module inside what was tested

For modules using the digital modulation route under
[FCC 15.247(a)(2)](https://www.law.cornell.edu/cfr/text/47/15.247), the
minimum 6 dB bandwidth is 500 kHz. The simulation puts the nRF's own mode
below that figure and BLE's 1 Mbit/s mode comfortably above it.

| Radio mode | Frequency deviation | 6 dB bandwidth, simulated for an ANT heart-rate frame |
|---|---:|---:|
| `Nrf_1Mbit`, the only mode in earlier releases | ±160-170 kHz | 460-480 kHz |
| `Ble_1Mbit`, the default | ±250 kHz | 670 kHz |

A lab result agrees: one nRF52832 in the proprietary mode
[measured just over 480 kHz and failed](https://devzone.nordicsemi.com/f/nordic-q-a/93664/nrf52832-6db-bandwidth-test-failed).
It is also why 1 Mbit/s ANT products are commonly approved under 15.249 instead.

**The proposal: keep every bit of the ANT frame and send it with BLE's
modulation.** The address, CRC and lack of whitening stay as they are, because
an ANT+ display needs them. The result is an ANT frame in a BLE-shaped signal,
not a BLE packet.

**Keep this choice inside the radio backend.** Try changing transmit mode
alone first. A receiver can keep the demodulator that hears stock sensors
best, provided it can switch in time for a reply. Neither end should need
to know the other's chip or negotiate a mode. A single broadcast must still
serve old and new displays together.

There is good reason to expect ANT+ receivers to accept it. Our TI build already
uses a ±250 kHz setting, and a Garmin stick
[lost 0-0.68% of its frames](../archive/benchmarks/2026-11-13-ti-todo/README.md)
in four short runs. That was one receiver at short range, so weak signals are
the open question.

**The bench answered it on 2026-12-16** ([record](evidence/bench/2026-12-16-ble-modulation.md)). Sending with
`Ble_1Mbit`, a Garmin stick needed 3.35 to 3.65 dB *less* power for the same
loss, and two nRF receivers 2.5 to 2.9 dB less. Received power was the same in
both modes. Acknowledged data, bursts and arrival time did not change, and a
heart-rate display stayed steady near and far. Runs on 2026-12-24 gave 2.12 to
3.50 dB less for the Garmin stick and 2.99 to 3.52 dB less for a second stock stick,
also beside a Bluetooth connection and from an nRF52832
([record](evidence/bench/2026-12-24-ble-default.md)). The option is
`CONFIG_RADIANT_NRF_TX_BLE_1MBIT`, default y ([ADR 0032](decisions.md#adr-0032)): a build
that is meant to send the narrow mode must say `=n`. Receiving stays in
`Nrf_1Mbit`.

**Recommended settings for this route:**

- stay on RF 2-80, the 2402-2480 MHz band on the module's grant;
- stay at or below the transmit power on that grant;
- leave out the long-range coded mode, unless the module was tested with it.

The starter light's [`module.conf`](../apps/bike_light/module.conf) sets them, and **that
build fails** if it leaves BLE's modulation, includes the coded mode, moves off 2457 MHz or
asks for more than +4 dBm. It does not know the module's grant: a maker whose
grant is for less power must set less. The PB-03F and CH572 lights have a check like it as a
build setting, `LIGHT_CERTIFIED_MODULE`. It looks at the power the chip really sends: the
PB-03F has no +4 dBm step and would send +5, so its level 4 is refused too
([PB-03F](../radiant/port/phy62xx/README.md), [CH572](../radiant/port/ch572/README.md));
passing it does not show that a module's grant covers these frames.
**The RadiANT library itself enforces nothing.**

The proposed fast beacons use BLE channel centres. RF 57 is inside the
band, halfway between two of them. Keep it there for compatibility and
include it explicitly in the [module comparison](#how-strong-the-argument-is).

### The same change opens very cheap BLE chips

**Both routes start with the same question.** Do stock ANT+ devices hear an
ANT frame sent with BLE's modulation, even near the limit of reception?
**If they do, one result opens both:** a certified module can stay inside what
was tested, and a chip whose radio is built for BLE can talk to ANT+ devices.
An nRF board can test that now, before any cheap chip is on the bench.

Modulation is only half of what a cheap chip needs. It must also send a packet
that is not a BLE packet. The ANT frame is well suited to that:

| BLE radios usually expect | The ANT frame | How to fit it |
|---|---|---|
| A 4-byte sync word | Two network bytes, then the device number | Use those four as the sync word. The device type becomes the first data byte |
| A length byte in the header | None. Every frame is the same length | Use a fixed-length mode |
| A 3-byte CRC | A 2-byte CRC that also covers the address | Turn the hardware CRC off and compute it in software |
| Whitening | None | Turn it off. If the chip cannot, apply the same pattern to the data first so that the two cancel |
| Lowest bit first | Highest bit first | Reverse the bits of each byte |
| Even frequencies | 2457 MHz | Needs 1 MHz steps |

Two chips look promising. This comes from public datasheets, headers and
examples read on 2026-12-16. **The PB-03F has since sent ANT frames on the bench**
([record](evidence/bench/2026-12-16-ble-modulation.md#pb-03f)): a Garmin stick tracked it for 10 minutes and lost 0.16 %.
Its chip reports itself as a PHY6222. **The CH572 runs RadiANT too** (2026-12-25, [record](evidence/bench/2026-12-25-ch572.md),
[`port/ch572`](../radiant/port/ch572/README.md)), with a Garmin Edge 1040 and with our own dongle firmware.
A Garmin stick or watch has not been tried.

| | PHY6252 (PB-03F module) | CH572 |
|---|---|---|
| Needs BLE's modulation | Yes, sent in its BLE 1 Mbit/s mode. No deviation setting was found | No. It also [documents narrower settings](https://github.com/openwch/ch570/blob/main/EVT/EXAM/RF/LIB/CH572rf.h), so BLE's shape is a choice |
| Packet that is not BLE | **Tested:** 4-byte sync, fixed length, no header and no CRC, bits reversed, CRC in software. From [example code](https://github.com/SoCXin/PHY6222/tree/master/src/PHY62XX_SDK_3.1.1/example/PhyPlusPhy/smart_rf/source) | **Tested:** a "2.4G" mode with a 4 or 5-byte address, no whitening, the CRC turned off and done in software. Its 3-byte address heard nothing |
| 2457 MHz | Yes, tested | Yes, tested: the library takes the frequency in kHz |
| Whitening off | Yes, tested: seed register 0 | Yes |
| Receive | **Both modulations, with one register bit** (bench, 2026-12-17). In its BLE mode it reads only frames sent with BLE's modulation: a stock Garmin stick gave sync on every frame and 0 good payloads, about 8 % of bits wrong. Clearing bit 8 of register 0x40030008, which the vendor's nRF24-compatible mode does with the comment "diff demod" ([PB-03 SDK](https://github.com/Ai-Thinker-AIoT/AiThinker-Open-BlueTooth-PB-03/tree/HEAD/components/profiles/phy_plus_phy)), fixed it: 81 of 82 Garmin frames good at every Garmin power level, against 0 of 82 without. The same setting still reads BLE-modulated frames from another PB-03F (66 of 67). No other receiver setting helped, in 3 hours of shuffled comparison. 93 % of a steady sender's messages arrive, against a Garmin stick's 99 % ([bench](evidence/bench/2026-12-25-phy62xx-bench.md)) | **ANT's own modulation, as an nRF5340 sends it** (bench, 2026-12-25): 193 of about 195 frames good at close range. Range not measured |
| Reply at 2190 µs | **Yes, timed in software**, with a stock Garmin at both ends of the exchange (bench, 2026-12-17, 30 s each). As slave: broadcast replies taken 117 of 118; acknowledged data taken 118 of 120, acks heard 117. As master: the Garmin's acknowledged data was read 61 times and acknowledged, and the Garmin reported 60 of 61 complete. PB-03F to PB-03F acknowledged data: 121 of 121. The reply is accepted over about 300 µs of reply time; no absolute calibration yet. The acks must use the measured pairs (A2→F2, B2→E2); a guessed rule that two PB-03Fs accepted, the Garmin refused | **Yes, timed in software.** The nRF5340's acknowledged data: 427 of 440 complete. An Edge 1040's commands arrive and are applied; its acknowledgements were not counted |
| Memory | 64 KB RAM, 256 KB flash | 12 KB RAM, 240 KB flash. The light uses 9.5 KB and 71 KB |
| Certified module | [FCC ID 2ATPO-PB03](https://fccid.io/2ATPO-PB03), 2402-2480 MHz | None found |
| NFC tag | None in the datasheet | None in the datasheet |
| Vendor code | Marked confidential. Public copies are community mirrors | Radio library is a closed binary, for WCH chips only |

**The PB-03F is the one to try first**, because it serves both goals: a cheap
chip, in a module that already has an FCC grant. The argument and limits below
apply to it as they do to any other module. The CH572 may cost less, but a
product would need its own radio approval.

**Add capability in this order**, and stop where the product is served:

1. **Send only.** Enough for a sensor, or for a light that reports its state.
2. **Follow a known device and reply on time.** Needed to take commands and to
   join a light network.
3. **Search for unknown devices.** The hardest, because a 4-byte sync word
   already contains part of the device number. Leave it to displays and dongles.

### Four products for a BLE-modulated chip

**Direction** (owner, 2026-12-17): aim the PB-03F, and later the CH572, at four
products. The second is probably the easiest and the fourth may not be possible.
Reading on 2026-12-17 of the vendor SDK, public sources and our own code gives:

| Product | What the chip must do | PB-03F | CH572 | Verdict |
|---|---|---|---|---|
| 1. A RadiANT-only bike light that receives and keeps flash sync | Send (done), follow its own reply window and acknowledge commands from a head unit | Receives, replies and acknowledges on the bench, both with another PB-03F and with a stock Garmin stick, as master and as slave. **With a Garmin Edge (12-17)** it is found and connected as a taillight, and it heard and acknowledged every command in an 8.7-minute session (48 of 48, no CRC errors); its red LED follows the modes. The Edge, which also knew a Varia, asked it to be main light with one secondary. That needs a second, shared channel, which the single-channel test firmware lacked. **RadiANT's own light on the PB-03F (12-17)** has both channels: it is main or secondary, and moved into the Varia's network on the Edge's command. **With a Zephyr light (12-18)** the two form one network in either role ([bench](evidence/bench/2026-12-18-mixed-light-network.md)) | **The same light runs on it** (12-25): commands, and a network as main or secondary, against an nRF5340. An Edge 1040 paired it and changed its modes, and its LED followed. It ran in a network with a Zephyr light in either role. The button (a wire so far), off and wake [worked on one board](evidence/bench/2026-12-30-hands-on.md) (12-30) | **Works on the bench.** Either chip's light works with an Edge, and in a network with a Zephyr light in either role. Flash sync timing not yet measured |
| 2. A BLE-only shifting lever | BLE peripheral that advertises, plus GATT client, as the [pairing design](radiant-dual-radio.md#55-pairing-a-controller-with-a-component) gives the remote. No RadiANT radio work | Peripheral and GATT built in the vendor stack; client use not yet tried | BLE library is peripheral or broadcaster only, which is the role a lever needs | **Easiest.** It stays inside the module's own BLE approval |
| 3. A BLE sensor that also sends a RadiANT frame at about 1 Hz | BLE advertising or a connection, plus one ANT frame per period at an exact time, in the gaps | No API lends the radio between BLE events. The stack can notify the app after each event, but gives no time to the next | **Runs on the bench** (12-25), at 4 Hz: a heart-rate sensor beside a BLE connection to a PC, seven runs of 10 minutes, 99.6 % of RadiANT frames received and no BLE value lost. The BLE link is our own small one, not WCH's | **Shown on the CH572**, as a demonstrator without Bluetooth qualification. Still research on the PB-03F |
| 4. A fitness machine on RadiANT or BLE, taking commands and reading an ANT+ heart-rate strap | A master with reply windows, a slave following a strap, and a BLE connection, all at once for the dual-radio form | RadiANT-only is products 1 and 3's work combined. Simultaneous BLE has the gap of product 3, more often. **Reads a real ANT+ strap (12-17): about 85 % of messages clean** (82-88 % over runs of 25-60 s; the Garmin stick reaches 95 %), about 10 % fail CRC, the rest unheard. The errors are single 1-to-0 flips in long runs of ones, so they come from the demodulator, not the signal level. No receiver setting helped. On a worn strap it got 84 % where the Garmin got 89 % (12-25), with no wrong heart rate. Heart rate repeats in every message, so a display loses little | **A simulated trainer takes commands over ANT+ FE-C and Bluetooth FTMS at once** (12-25): an hour with a PC and an nRF5340, no lost link and no unanswered Bluetooth command. An Edge 1040 and Zwift on Android were connected together. [Encryption is optional](ch572-ble-encryption.md), and ran for an hour too. It receives ANT's own modulation, but no strap was tried | **Both radios at once fit on the CH572, without the strap.** Reading a strap as well is not tried. On the PB-03F, RadiANT-only or BLE-only, chosen at start, is plausible |

**Both ports are built**, for the [PHY6222](../radiant/port/phy62xx/README.md) and the
[CH572](../radiant/port/ch572/README.md). The scheduler, channel, frame, burst,
acknowledgement and search code has no Zephyr includes, only `CONFIG_` macros. So a port is
a radio backend and a bare-metal build of that core, and the two share
[their lights and sensors](../radiant/port/README.md). The CH572 still links WCH's closed
radio library. The PB-03F has no BLE beside RadiANT.

**Keep the code clean.** Do not copy vendor SDK code into RadiANT, and do not
disassemble the closed libraries ([ADR 0002](decisions.md#adr-0002)). An
independent [Rust project for the PHY6222](https://github.com/kralonur/phy6222-rs)
may be a better reference, once its origins are checked.

Neither chip needs a change to the ANT frame. Keep it that way. **By default, a
new RadiANT 1 Mbit/s format also fits a 4-byte sync word and a fixed length**
(owner, 2026-12-16). A later decision can override this for a recorded reason.

### IEEE 802.15.4 cannot take BLE's place

The Raytac module's grant covers
[both BLE and IEEE 802.15.4](https://fccid.io/SH6MDBT50Q), with a test report for
each. 802.15.4 is the radio layer under Thread and Zigbee. **It still cannot carry
an ANT+ compatible signal:**

- **It cannot spell an ANT frame.** It sends 4 bits as one of 16 fixed patterns,
  each 16 µs long. An ANT frame needs any of 65,536 patterns in that time.
- **The signal is a different shape.** It switches at 2 Mbit/s with about ±500 kHz
  deviation. ANT uses 1 Mbit/s and about ±170 kHz.

A stock ANT+ device would hear noise. Sending an ANT frame from the same chip means
leaving 802.15.4 mode, so its test report would no longer describe the signal. BLE's
1 Mbit/s mode is the closest tested match.

**It could carry a RadiANT-only link**, with its own frame format, between two of our
own devices:

| Mode on the nRF52840 | Sensitivity, Nordic's figures | Airtime for an eight-byte reading, calculated | Heard by ANT+ displays |
|---|---:|---:|---|
| BLE 1 Mbit/s modulation | -95 dBm | 144 µs | Yes, [tested](evidence/bench/2026-12-16-ble-modulation.md) |
| 802.15.4 | -100 dBm | About 740 µs | No |
| [Long-range coded mode](backends.md#the-long-range-coded-phy), already built | -103 dBm | 1296 µs | No |

Its one advantage is that a maker could have more range on a module tested for
802.15.4 but not for the coded mode. No product needs that today, so it waits.

### How strong the argument is

[47 CFR 2.1043(a)](https://www.law.cornell.edu/cfr/text/47/2.1043) permits
software changes by someone other than the grantee without further filing
when the change does not affect RF emissions. RadiANT's use of BLE's modulation
still has different packet contents, whitening and timing. Compare emissions
and confirm that the shipping configuration remains covered before relying
on the grant. Three points matter here.

- We found no FCC text that addresses a different protocol on a certified module.
- Raytac [filed a change](https://fccid.io/SH6MDBT42Q) when it added BT 5.0 by
  firmware, so a new radio mode can need one.
- The maker is responsible for the finished product. RadiANT cannot take that on.

**What RadiANT can do is make the evidence once, for everyone.** Publish
one repeatable build per tested module with its radio settings, power limit
and allowed frequencies. Compare bandwidth, power density and band edges with
BLE on the same module. Include several payloads, since the data is not
whitened and different bit patterns can produce different spectra. A maker
can use these results in the radio integration file.

1. Save the module's FCC ID, grant and integration instructions.
2. Match our published plots to the firmware version and actual configuration.
3. Record the [recommended composite investigation](radiant-home-emc-testing.md#how-far-to-scan)
   with the radio running. It can share a session with any Subpart B test.
4. Verify the applicable module label, antenna and body separation conditions.

#### Measure it with a low-cost analyser

**Direction** (owner, 2026-12-16): measure both modules we have, the Raytac
module on the Feather nRF52840 and the PB-03F, and look for major concerns. Use a
[tinySA Ultra](https://www.tinysa.org/wiki/), so that a hobbyist can repeat the
check. Publish the method and scripts with the plots. The original tinySA
[stops at 960 MHz](https://www.tinysa.org/wiki/pmwiki.php?n=TinySA4.Comparison)
and cannot do this.

**Compare, and do not rely on absolute levels.** Send BLE and then RadiANT from the
same module, at the same power, in the same position. An error in the analyser or
antenna then affects both. Each step needs a test build that sends
frames back to back, because the analyser can miss short bursts.

| Check | tinySA Ultra setting | Looking for |
|---|---|---|
| 6 dB bandwidth | 100 kHz filter, max hold | RadiANT above 500 kHz and close to BLE |
| Power density | 3 kHz filter, max hold | RadiANT no higher than BLE, for every payload |
| Band edges | 100 kHz filter, at RF 2 and RF 80 | No more energy outside the band than BLE |
| Second harmonic, about 4.9 GHz | Ultra mode | No stronger than BLE. The third, about 7.4 GHz, is above its calibrated range |

**First check that the analyser can be trusted here.** Its makers warn that
[signals wider than about 600 kHz can read wrongly](https://www.tinysa.org/wiki/pmwiki.php?n=TinySA4.Limitations)
in Ultra mode, and BLE should measure about 670 kHz. Measure BLE and the narrow
`Nrf_1Mbit` mode first. If they do not come out near 670 and 470 kHz, do not use its
bandwidth figure. Keep the input well below its +6 dBm limit.

**Done on 2026-12-25** ([bench](evidence/bench/2026-12-25-spectrum.md)): the band
edges, the second harmonic and the power density of both modules were close to BLE's. The
restricted bands' absolute limits were not measured; a lab must. **The tinySA failed the
trust check above,** because its widths did not repeat within 5 %. So it gives no 6 dB
bandwidth, which is the figure the rule needs. Take that from a lab.

To repeat it, use [`spectrum_tx`](../radiant/samples/spectrum_tx/README.md), which has the
method, on an nRF board or
[on the PB-03F](../radiant/port/phy62xx/spectrum_tx/), with NCS's `radio_test` as the BLE
reference and the script [`tools/tinysa_compare.py`](../tools/tinysa_compare.py).

**What this gives a maker:** an inexpensive way to find a problem early, and plots
for the file. It does not certify a radio, and the finished product still needs its
integration review and any applicable Subpart B test.

#### If it does not work

If the plots or the reception test fail, this route closes. The maker would then
need an approval of its own, probably under
[15.249](https://www.law.cornell.edu/cfr/text/47/15.249).

**One module may offer a second chance.** The
[u-blox NINA-B31 grant](https://fccid.io/XPYNINAB31) lists BLE, 802.15.4 and "a
2.4 GHz proprietary mode as documented", with a separate test report for that mode.
We could not open the report. If the mode is `Nrf_1Mbit`, a build with
`CONFIG_RADIANT_NRF_TX_BLE_1MBIT=n` may already be covered on that module. Read the report before buying one.

**A hobbyist building for personal use** has an easier rule.
[47 CFR 15.23](https://www.law.cornell.edu/cfr/text/47/15.23) needs no
authorization for up to five home-built devices that are not sold or made from
a kit.

**This covers the US only.** Europe has no module approval to inherit: the maker
declares the whole product, as the [EU review](radiant-eu-review.md) describes.
None of this is legal advice.

### Testing and declaring it yourself

**Start with the [small-batch guide](radiant-home-emc-testing.md).** Check
whether the digital portion qualifies for an exemption. For a non-exempt
host, a maker may use a suitable shared facility for SDoC and pay only for
any missing capabilities. A home comparison helps identify those gaps.

| Part of the product | May the maker test and declare it? (US) |
|---|---|
| The electronics other than the radio (Part 15 Subpart B) | Yes. Under a [Supplier's Declaration of Conformity](https://www.law.cornell.edu/cfr/text/47/2.906) the responsible party makes the measurements. No accredited lab is required, and nothing is filed unless the FCC asks |
| The 2.4 GHz radio | No. It [must be certified](https://www.law.cornell.edu/cfr/text/47/15.201), with tests from an [accredited lab](https://www.law.cornell.edu/cfr/text/47/2.948). A certified module already has this |

For a small batch, [screen the design at home](radiant-home-emc-testing.md#home-measurements-that-are-worth-keeping)
before finalising the enclosure. Compare the product on and off, then with
the driver, cables and charger in each supported state. For SDoC, obtain
the [measurements and records](radiant-home-emc-testing.md#us-measurements-and-records)
for the shipping configuration and supply the required compliance information.
A paid lab is one option when equipment or a validated site is unavailable.

In the EU, check [RED Module A eligibility](radiant-home-emc-testing.md#eu-internal-production-control)
separately for EMC, safety, spectrum and applicable cybersecurity requirements.
Keep the reports that justify reuse in the finished product.

### A home bridge over Wi-Fi

**The idea:** a bridge that puts ANT+ readings into a smart home over Wi-Fi, to avoid
Thread's licence. Today's [bridge](radiant-bridge.md) uses Thread.

**Wi-Fi avoids the fees, with MQTT or with uncertified Matter.** The product still
needs its [regulatory approvals](#testing-and-declaring-it-yourself), which a
pre-certified Wi-Fi module helps with. Wi-Fi Alliance and Matter certification are
industry programmes, not legal conditions of sale (owner, 2026-12-16). Without them,
leave their logos and "certified" claims off the product.

| Route | Programme fees | What the user sees |
|---|---|---|
| MQTT over Wi-Fi | None | Needs an MQTT broker. Suits Home Assistant and similar systems |
| Matter over Wi-Fi, uncertified | None, if setup does not use Bluetooth | A warning in most systems. Home Assistant refuses it today unless a setting is changed |
| Matter over Wi-Fi, certified | Matter, [7,500 USD a year plus 3,000 per product](https://csa-iot.org/become-member/), and Wi-Fi Alliance, [6,000 a year, or 2,575 introductory for a small business](https://www.wi-fi.org/node/34835) | No warning, and the Matter logo |

**Three things to check before choosing uncertified Matter:**

- **Which systems accept it.** Home Assistant, the likeliest first user, refuses by
  default today. Since Matter Server 9.0, beside Home Assistant 2026.7, a device with
  test credentials fails to join unless the user turns on the server-wide
  ["Test-Net DCL" option](https://github.com/home-assistant/addons/blob/master/matter_server/MIGRATION_FAQ.md).
  An [open proposal](https://github.com/OpenHomeFoundation/roadmap/issues/177) would
  ask the user about each device instead. On 2026-12-16 it had no linked code and no
  date. The same issue says Apple Home, Google Home, Alexa and SmartThings warn and let
  the user continue. We have not tested any of them.
- **Which credentials it carries.** The proposal treats the CSA's shared test
  credentials as the easy case. A maker's own self-made certificate is harder, and may
  stay refused. So use the test credentials, as our hobby Matter build
  [already does](decisions.md#adr-0027). They are public, so they do not prove who made
  the device.
- **Setup without Bluetooth.** Matter devices usually join Wi-Fi through BLE, which
  brings back the [Bluetooth fee](radiant-dual-radio.md#11-cost-radiant-only-is-the-cheaper-build).
  [Matter 1.4.2](https://csa-iot.org/newsroom/matter-1-4-2-enhancing-security-and-scalability-for-smart-homes/)
  added setup over Wi-Fi alone, but phones and hubs must support it. Otherwise, let
  the user enter the Wi-Fi details on a page the bridge serves, then add it over the
  home network.

**Start with MQTT, because it fits the data better.** Matter
[has no place for heart rate](radiant-bridge.md), so our bridge design already
sends it by MQTT. The bridge needs Matter mainly
[to get onto a Thread network](radiant-bridge.md#so-matter-commissioning-is-mandatory-not-an-optimisation),
and on Wi-Fi that reason goes away. The cost is reach: MQTT suits Home Assistant and
similar systems, and its user must run a broker. Apple Home and Google Home need Matter,
so it is the second step.

**Use two chips.** A Wi-Fi chip talks over a serial port to a separate radio running
our dongle firmware, which already has a UART build for the nRF54L15.

| Hardware | ANT+ radio | Verdict |
|---|---|---|
| ESP32 plus an nRF54L15 board | Our UART build, as it is. An nRF52840 module needs a board configuration first | **Try first.** Espressif also has a [Matter bridge example](https://github.com/espressif/esp-matter/tree/main/examples) |
| Pico W plus the same radio | The same | Works for MQTT in principle. We found no Matter port |
| nRF54LM20 plus nRF7002 | Our firmware, beside Matter | [Supported by Nordic](https://nrfconnectdocs.nordicsemi.com/addons/ncs-matter/latest/matter/overview/integration.html) for Matter over Wi-Fi. Memory with RadiANT added is not measured |
| ESP32 alone | Its own BLE radio | Shown to work, but closed to us. See below |
| Pico W alone | Its own BLE radio | No. The radio runs closed firmware, and we found no raw mode |

**An ESP32 alone can do it, but not by a route we can use.** Researchers
[received and sent ANT+ frames](https://s3.eurecom.fr/docs/woot23_cayre.pdf) on the
ESP32, ESP32-S3 and ESP32-C3. They did it by reverse engineering and patching
Espressif's closed Bluetooth library. [ADR 0002](decisions.md#adr-0002) rules out
building on that, and a library update could break it. We found no supported interface
for such packets. Revisit this if Espressif publishes one.

**This does not depend on the BLE modulation test.** A bridge that only listens sends
no ANT frames, so an nRF module can keep today's receive mode. The test matters only
if the bridge also sends commands, to a trainer or lights, or if a
[cheaper radio chip](#the-same-change-opens-very-cheap-ble-chips) replaces the nRF. A
cheaper chip would also have to search for unknown sensors, its hardest job, unless
the user enters their device numbers.

**Not built:** the ESP32 side, which must drive the radio over serial, decode the
profiles and publish to MQTT. Our [MQTT code](../apps/dongle_thread/src/mqtt_sink.c) is
written for the Thread build and would need a port. **First test:** an ESP32 board wired
to a board running the UART dongle, with one heart rate strap showing in Home Assistant.

## Compatibility in both directions

A RadiANT receiver must continue to hear existing sensors. A conventional
ANT+ head unit must still receive the standard output from a RadiANT sensor
in open mode with no pairing app, capability exchange or secondary channel.
Preserve each [profile's](device-profiles.md) frequency rules, bit rate, frame,
period, page rotation, counters and reverse-channel behaviour. Keep ordinary heart
rate on RF 57 (2457 MHz). Give optional traffic a separate airtime budget
and shed it first when the radio is busy.

There is a useful precedent in the [HRM-Pro capture](evidence/device-profiles/rd-hrm-pro-onair-2026-12-11.md).
Heart rate continued on RF 57 while running dynamics moved among frequencies.
The strap also sent HR pages `0x71` and `0x72`, which overlap RadiANT's
compatibility allocation. A page number alone is poor evidence of native support.

For a new feature, publish a versioned native profile, its discovery path,
an unambiguous association with the source sensor, fallback behaviour and
test vectors in the [public registry](profile-registry.md) and linked spec.
Observers should be able to join midstream. For an open sensor with an
optional native stream, the receiver uses the features it understands.

| Stream | Stock ANT+ display | Basic RadiANT display | RadiANT display with the extension |
|---|---|---|---|
| Standard HR, power, speed or cadence | Read | Read | Read |
| Native eight-byte pages | Ignore | Read known profiles | Read known profiles |
| Fast beacons for a paired remote | Never hears them | Never hears them | Uses them if paired, falls back to RF 57 |

### Connectionless by default

**One to many.** Adding a passive listener costs the sensor no extra airtime,
memory or change in schedule. For new telemetry, favour a current value or
cumulative counter that is useful after a gap. Prefer a fixed layout. If a
stream needs a descriptor, repeat it often enough for a late listener to
join without asking for it.
Keep acknowledgements and controller state confined to features that need
them, such as light commands.

**Many to one.** Share [discovery](decisions.md#adr-0022), then track each
selected source locally by network and full channel ID (device number,
device type and transmission type). No session with the sensor is needed.
Bound memory per source and the total number of incomplete samples. If a
source disappears, mark its readings stale and reacquire it without silently
switching to a stronger neighbour.

**Across manufacturers.** Include a short stream in each profile's test
vectors. Give the expected readings when a listener starts halfway through,
misses a packet and, where applicable, sees a counter wrap. Run the same
vectors on every backend. Keep standard profiles usable with all extensions
absent.

Keep the basic build small enough for inexpensive sensors. Measure flash,
RAM and charge with each option disabled and enabled. Maintain an openly
implementable baseline under the [clean-room policy](decisions.md#adr-0002).

### Private groups and open receivers

Keep legacy reception independent of transmit policy. For a wearable, test a
physical choice to broadcast openly and a private mode that sends one encrypted
stream to all enrolled displays. Stop every public copy of the reading before
indicating privacy. A stock ANT+ display then loses the stream. No extra
connection or acknowledgement is needed per display in either mode.

Measure **age at verification** as well as age at reception. At 4 Hz the
existing 64-bit spread tag adds 2–3.75 s even on a perfect link. Compare it
with an independently authenticated two-frame heart-rate sample. The
[EU product review](radiant-eu-review.md) covers the proposed experiment,
what the current firmware lacks and how to test transitions across both radios.

## What the bench establishes

**Nearby transmitters.** With six simulated sensors and two 120 Hz drivetrains
on one frequency, the wired pair lost 2 of 200 presses and its 99th percentile
latency (P99) reached 775.4 ms. Moving the second pair to RF 66 gave 0 of
200 lost and 15.5 ms P99.
The [two-pair experiment](evidence/bench/2026-12-14-act-0b-transport.md#several-pairs-and-sensors-on-air)
supports separating nearby fast transmitters. It cannot predict performance
among 200 cyclists or establish RF 66 as a suitable default.

The [repeat with 36 random alignments per case](evidence/bench/2026-12-16-two-pairs.md)
found 14 missed actions in 1,440 presses for wired pair A at 120 Hz on
one frequency. P95 was 21.7 ms but P99 reached 699 ms. The lever gave up
38 times, so a missing acknowledgement often hid a successful action.
Mixed rates lost none in 2,880 presses, but two bikes can still pick the
same rate. Use these runs as the baseline for the offset experiment.

**The fast-beacon offset** ([2026-12-18](evidence/bench/2026-12-18-fast-beacon-offset.md)),
36 random alignments per arm. With two 120 Hz gear changers on one
frequency, offset off on both lost 26 of 1530 presses, P99 180 ms. With the
offset on both, 0 of 1529 were lost, P99 22.4 ms, and none took over 50 ms.
The offset on only one of the two also lost none. With the other gear
changer silent, the offset changed P50 and P95 by under 0.2 ms. The MPSL
build with BLE advertising placed the uneven slots with no denials or late
slots. The stick's receive timestamps match the published pattern to 19 µs.
Four of the five limits set before the run passed. The fifth failed: a 4 Hz
display stand-in lost track once with the offset on and never without, while
the other lost track 7 times without it and never with it.

**Indoor interference.** The [four-frequency comparison](evidence/adr/0012.md)
found similar loss across the band in one sitting. There was no clear gain
from leaving RF 57 there. A controlled test needs measured Wi-Fi traffic
and a repeatable sensor signal level. Counting visible access points says
little about how much airtime they occupy.

**Sharing the local radio.** The [lever test](evidence/bench/2026-12-15-act-link.md#quiet)
favours a held BLE link for quiet command latency and component radio time.
The RadiANT lever consumed no idle radio time between presses. The
[forwarding test](evidence/bench/2026-12-16-act-forward.md#connection-event-length)
found that shortening BLE event reservations helped both links and corrected
the earlier busy-link estimate. Forwarding timed the answer, whereas the
lever test timed execution. The PC stood in for a phone. Radio-on time alone
does not establish battery life. Keep the [dual-radio default](radiant-dual-radio.md#55-pairing-a-controller-with-a-component)
and report local scheduling losses separately from missed packets using
[ADR 0024](decisions.md#adr-0024).

BLE has three primary advertising channels and 37 general-purpose channels.
Channel Selection Algorithm #2 selects from a channel map. The central's
policy for updating that map varies by implementation. A connected device
need not use all 37 channels. BLE also supports connectionless periodic
advertising with scheduled responses. See the [Bluetooth Link Layer specification](https://www.bluetooth.com/wp-content/uploads/Files/Specification/HTML/Core-62/out/en/low-energy-controller/link-layer-specification.html)
and [Bluetooth LE primer, sections 7.8.3–7.8.4](https://www.bluetooth.com/bluetooth-le-primer/).
Compare connected delivery, reconnect time and passive broadcast reception
separately. Neither a BLE nor a RadiANT advantage at a race start has been
established here.

### Compare with BLE periodic advertising

The fair BLE rival to a RadiANT broadcast is periodic advertising. It also
serves any number of listeners without a connection, and it already changes
frequency at every event. Calculated airtime for one eight-byte reading at
1 Mbit/s:

| Broadcast | Airtime per reading | Airtime per second at 4 Hz |
|---|---:|---:|
| RadiANT | 144 µs | 576 µs |
| BLE periodic advertising | 184 µs | 736 µs, plus about 712 µs if it can be found once a second |
| BLE legacy advertising, three channels | 744 µs | 2976 µs |

The BLE figures assume a 16-bit service UUID, and the legacy row includes the
flags field. The 712 µs is one extended advertising event that points a new
listener to the periodic one. Once a listener is synchronized, the two are
close. **The difference to measure is the cost of being found**: every RadiANT
frame can be joined directly, whereas BLE pays for separate discovery events
or makes late listeners wait.

Run both once, on the same board, at the same transmit power, payload and rate.
Measure charge per usable reading, loss, and how long a late listener needs to
find the source.

## Fast beacons that do not collide for long

Two 120 Hz gear changers on one frequency can stay aligned across many
retries. **Try delaying each fast beacon by 0 to 1 ms** from its nominal
slot. Derive the delay from the device number and slot (1–29) between
home beacons. Two devices then have different patterns, so they separate within
a few beacons. Keep slot 0 fixed so offsets never accumulate. **Adopted**; the
bench with real gear changers and a lever is in the [table above](#suggested-priorities). The model
uses independent random patterns. Test the actual function with adjacent
device numbers and with two devices that generate the same pattern.

- **A remote needs nothing for its first answer.** It is closed between presses, listens
  until it hears a beacon and answers 2190 µs later, as now. **A lever that keeps
  the channel open does need the pattern**, or later beacons can fall outside its
  window. Ours stays open while a control is held or an answer is out, and for
  `CONFIG_REMOTE_LINGER_MS` (3 s) after. It must compute the pattern as a member does.
- **A member that follows its primary computes the pattern** from the device
  number it already has.
- **Displays see no change.** The 4 Hz beacon keeps its exact period.
- Nothing is agreed at pairing, and no page carries anything new.

The [model below](#timing-model) times a press through acknowledgement.
It treats every overlap as a loss and keeps trying on the fast frequency.
It omits the return to RF 57 described below. Compare its estimates with
lever acknowledgements, and measure actual execution separately.

| Other awake gear changers | Offset | P50 | P95 | P99 | Lost after 1 s |
|---|---|---:|---:|---:|---:|
| None | None | 8.1 ms | 12.1 ms | 17.7 ms | 0 |
| | 0-1 ms | 8.2 ms | 12.3 ms | 17.8 ms | 0 |
| 1 on the same frequency | None | 8.7 ms | 119.5 ms | 229.6 ms | 0.35% |
| | 0-1 ms | 8.7 ms | **18.5 ms** | **26.8 ms** | 0 |
| 5 on the same frequency | None | 10.4 ms | 224.8 ms | 253.5 ms | 8.2% |
| | 0-1 ms | 11.1 ms | **38.4 ms** | **58.1 ms** | 0 |
| 100 spread over 38 frequencies | None | 9.3 ms | 200.5 ms | 245.9 ms | 3.6% |
| | 0-1 ms | 9.6 ms | **27.4 ms** | **48.0 ms** | 0 |

**On the bench (2026-12-18):** built as `CONFIG_RADIANT_FAST_SLOT_OFFSET`
(default n, per channel, under the standby option), the
[record](evidence/bench/2026-12-18-fast-beacon-offset.md) gives 0 lost
presses in 1529 with both gear changers on one frequency, against 26 in 1530
without, P99 22.4 ms against 180 ms, and no cost with the channel to itself.
The MPSL build places the uneven slots. A following member was not tested.
In the same run a master without the offset kept a grid about 251 ppm
short of its period (about 2 µs early each slot), seen on the stick's
receive clock: it set each slot from the time its last transmit reported.
Since 2026-12-26 it steps its own grid, as a master with the offset does.
That is tested in simulation, not yet on the air.

Check on the bench that a following member keeps its lock. This changes the
[shifting draft](radiant-shifting.md#51-channel) only. Leave ANT+ timing alone.

**Timing does not create airtime.** With the [144 µs standard frame](../radiant/tests/src/test_lr.c),
200 riders each sending six 4 Hz streams offer 0.69 seconds of transmission
per second on one frequency. At 120 Hz, 200 awake gear changers alone offer
3.46. That is why fast beacons should leave RF 57, and why they stay off when
no paired device needs them.

### A home beacon on RF 57, and a computed frequency for the rest

**Not planned for now** (owner, 2026-12-25). Every drivetrain stays on
[one RF channel](radiant-actuator.md#111-owner-rulings-at-the-phase-1-checkpoint-2026-12-18),
and the timing offset separates them. If that fails, the ruled fallback is a
channel move that the component announces. What follows stays a proposal.

**Direction** (owner, 2026-12-16): compute the frequency from the device
number and keep adding a controller easy. In practice only controllers with a
pairing are expected to leave the default. Most sensors stay on RF 57.

**Scope** (owner, 2026-12-16): a separate frequency for a fast mode generally makes
sense between controllers and components. Standard sensors, such as a heart rate
monitor, keep the stock frequency that displays expect. Other RadiANT products may
use the pattern, but we do not expect it in traditional fitness profiles.

[ADR 0012](decisions.md#adr-0012) says that a node moves once, announces it and
stays, so this pattern needs an amendment. **Write it only after the bench shows
that the pattern is useful.**

A gear changer sends every 30th beacon in standby and all 30 while awake.
Split those two jobs by frequency:

| Beacon | Frequency | Who uses it |
|---|---|---|
| **Home**: every 30th slot, 4 Hz, awake or in standby | RF 57, always | Displays, discovery, the first press after standby, and any remote that has lost its place |
| **Fast**: the other 29 slots, only while awake | Computed from the device number | Paired RadiANT remotes, and a member that takes forwarded shifts |

This solves several problems at once:

- **Nothing changes for a display or a sensor.** The home beacon looks like
  any other 4 Hz channel on RF 57, so a receiver still finds every component
  there and can still [merge its windows](decisions.md#adr-0005).
- **An observer cannot lock on to the wrong slot.** Home beacons are the only
  ones it can hear, and they continue through standby. That should remove the
  2.3 s search on entry to standby.
- **No display has to search for the fast frequency**, so the list can be long.
  RF 2-80 in steps of 2 MHz, without the two next to RF 57, gives 38.
- **A remote can still try RF 57** if it loses the fast frequency. Both can
  be busy. Keep the original press expiry across all attempts.

**What a remote does.** On a press it listens on the fast frequency for
the longest gap. Skipping the home slot gives two 273-tick periods
(16.66 ms), plus up to 1 ms between the earliest and latest offsets.
Allow 17.67 ms plus radio startup, drift and frame reception. If it hears
nothing, it returns to RF 57. Missing a home beacon during that first listen
can cost nearly a full 250 ms in standby. Measure that case separately.
Awake, before offsets and losses, skipping one fast slot in 30 raises
the mean wait from 4.17 to **4.44 ms**.

**Adding another controller stays a two-button job.** The
[pairing steps](radiant-dual-radio.md#55-pairing-a-controller-with-a-component)
do not change. The component already hands over its operating channel there.
The frequency does not depend on who is paired, so a second remote, or the
removal of one, never disturbs the first. The rider sees no channel number,
no scan and no setting.

**Two bikes can still compute the same frequency.** Derive the timing pattern
from the full device number, independently of the frequency index. Otherwise
every pair that shares a frequency could also share a pattern. Publish test
vectors for two numbers that select the same frequency but different offsets.

### Channel selection for native links

**Direction** (owner, 2026-12-16): aim for channel selection that any
RadiANT device can use, ideally as good as BLE's Channel Selection
Algorithm #2. Existing testing suggests this may be lower value than we though
so we should only proceed if this is a significant improvement.

There are three different jobs here.

| Job | First experiment | What it leaves unsolved |
|---|---|---|
| Spread nearby bikes across the band | One stable fast frequency A per component, with independent timing offsets | One bike can land on a persistently busy frequency |
| Give one bike more than one way through | A second predictable frequency B for sleeping remotes, or a hopping schedule for synchronized receivers | Both still spend time on busy frequencies |
| Avoid measured interference | Agree on a revised list of usable frequencies | Needs evidence, authenticated updates and recovery for absent remotes |

[BLE CSA #2](https://www.bluetooth.com/wp-content/uploads/Files/Specification/HTML/Core_v6.3/out/en/low-energy-controller/link-layer-specification.html)
§4.5.8.3 selects from a shared map using a channel identifier and event
counter. How a central judges the channels is a separate policy. [ANT frequency
agility](https://www.thisisant.com/assets/resources/ANT%20Protocol/D00000652_ANT_Message_Protocol_and_Usage_Rev_5.1.pdf#page=15)
§5.2.1.4.1 switches on degradation among three agreed frequencies.
Neither tells a lever that just woke up which event is next.

**Start with A.** Use a versioned, ordered list shared by both ends. For the
bench use RF 2, 4, …, 80 excluding 56 and 58 (38 choices). Check support on
both radios before enabling the mode. Mix the component's device number
before mapping it to a list index, separately from the timing calculation.
Test sequential numbers, duplicates and collisions. With uniform independent
choices, a bike among 100 neighbours has a `1 − (37/38)^100 ≈ 93%` chance of
sharing A with at least one. Sharing a frequency only becomes a collision
when transmissions overlap. Keep the timing offset.

Make the split a versioned native profile option. Only peers that know
the plan use the fast slots. Check that a home-only peer can tolerate
4 Hz before migrating an existing installation. Keep each beacon, reply
and acknowledgement on one frequency. The [channel setter](../radiant/src/radiant_channel.c)
requires a closed channel, so select RF on each [scheduled operation](../radiant/src/radiant_sched.c)
and its follow-ons without closing the channel or resetting its slot grid.

**If A suffers persistent interference, test B before hopping on a lever.**
Derive B separately from the same identity among candidates at least 20 MHz
from A for this test. That spacing is a test parameter, with no guarantee
of independent interference. Put B in slots 2, 7, 12, 17, 22 and 27.
Keep slot 0 on RF 57 and the other 23 slots on A. No extra transmissions.

| Awake schedule | Mean wait on A | P95 wait on A | Longest gap on A | Longest gap on B |
|---|---:|---:|---:|---:|
| All 29 fast slots on A | 4.44 ms | 8.19 ms | 16.66 ms | — |
| 23 on A, 6 on B | 6.11 ms | 14.88 ms | 16.66 ms | 41.66 ms |

These are calculated waits to the **start** of a beacon for a random press
without offsets, losses or radio overhead. In units of `P = 273/32768 s`,
the gaps on A are 28 singles and one double, or 16 singles and seven
doubles. For gaps `g`, mean wait is `P × sum(g²)/60` and the fraction
waiting at most `xP` is `sum(min(x,g))/30`. Offsets add at most 1 ms to
each maximum gap.

A lever can try A for 17.67 ms, then B for 42.66 ms, then RF 57, allowing
extra time for tuning, drift and reception at each step. No phase estimate
is needed. A blocked A could then cost about 60 ms to find a clear B
while awake. In standby that same search delays the return to RF 57 and
can miss a home beacon. Compare against going straight from A to home.
Keep B only if it reduces expired inputs or long delays under interference
enough to justify the higher clean-link P95 and receiver charge.

**For receivers that stay synchronized**, test a deterministic shuffle of
the allowed list seeded by the component identity. Slot 0 on RF 57 anchors
the cycle. Use the first 29 distinct entries for slots 1–29, advancing by
elapsed slots even after a miss or scheduler denial. On restart or uncertain
phase, reacquire home. A repeating cycle covers only 29 of 38 choices per
link. Rotating through all 38 would need shared cycle state or a different
schedule. A sleeping lever waiting for home first can spend nearly 250 ms
just acquiring phase. The [model](#timing-model) assumes perfect phase and
random picks with replacement. With 100 neighbours and timing offsets
in both cases, P95 through acknowledgement falls from 27.4 ms on fixed RF
to 24.2 ms with hopping. That comparison excludes acquisition.

Keep the list fixed until measurements justify changing it. Count missed
scheduled receptions by frequency, excluding local radio denials and
intentional silence. A quiet lever gives no feedback between presses.
An adaptive plan needs an authenticated map, version and activation time,
plus a way to recover the current map on RF 57 after sleeping through an
update. Page
`0x13` announces a single unauthenticated move. Leave it alone. Publish
independent test vectors under [ADR 0002](decisions.md#adr-0002) and amend
[ADR 0012](decisions.md#adr-0012) only after the bench supports a change.

### Two remotes pressing together

The [chord](radiant-shifting.md#35-the-input-map) of two one-button levers makes this an
ordinary case, and it has not been tested on air. Reading the specification
and the lever's code of 2026-12-25 ([`rm_link.c`](../apps/remote/src/rm_link.c)) showed two faults:

- **They collide in step.** Each lever answers the first beacon it hears, at
  the same 2190 µs. If neither gets through, both answer the next one too.
  The specification does not say when to retry.
- **A lever can take the other's acknowledgement for its own.** When one frame
  is captured, the acknowledgement names the channel and not the lever. The
  lever then waits for the component's tagged answer. If none comes it only asks for
  the component's session, and an answer to an earlier input ends the wait too. So
  the second press can be lost without a sign to the rider.

**Built and benched 2026-12-26, final since 2026-12-27**
([result](evidence/bench/2026-12-26-two-levers.md)). Neither change adds a pairing step:

1. **Retry by controller slot.** Send the first try at once. After a failure,
   the remote in slot *n* leaves out *n* beacons before it tries again. A
   lone press loses nothing. In a table of eight the longest extra wait is
   58 ms, so give paired remotes the lowest free slots.
2. **Confirm the press, not the frame.** The component's
   [tagged answer](radiant-actuator.md#144-page-35-input-one-frame) already names the
   input. The lever waits for the answer to its own input, and shows the press as
   unconfirmed if none comes. It does not send it again (owner, 2026-12-25): a lost
   shift is better than a double one.

Keep rider input in one authenticated frame with replay protection, and prefer
BLE when both parts support it. Count missed and duplicate actions, and chords
recognised.

### What other open protocols offer

| Protocol | Taken from it | Why not the protocol itself |
|---|---|---|
| [ExpressLRS](https://github.com/ExpressLRS/ExpressLRS) | Radio settings that follow from the pairing, with nothing for the user to choose | One transmitter for one receiver, on Semtech radios. GPL-3.0, so use its ideas and not its code |
| [6TiSCH](https://www.rfc-editor.org/rfc/rfc9030.html) | Timing that each node [works out from an identity](https://www.rfc-editor.org/rfc/rfc9033.html), with no schedule message | Nodes join a network and keep time with a parent. An eight-byte reading takes about 800 µs on its radio, in slots of typically 10-15 ms |
| [DASH7](https://www.dash7-alliance.org/) | Nothing | Sub-GHz, so it needs a second radio |

## Phone setup by NFC tap

Most phones can read and write NFC tags. A part with a tag interface can
therefore be set up from a phone **with no BLE in it**, which keeps the part
on the [cheaper RadiANT-only build](radiant-dual-radio.md#11-cost-radiant-only-is-the-cheaper-build).
It also fills a gap: the [app route](radiant-dual-radio.md#56-a-second-route-adding-a-remote-with-an-app)
needs BLE in the remote today.

This is the setup method for the [low-cost route](#the-low-cost-route-for-small-makers).
Use it only where a product needs a phone at all.

**Adding a remote takes two taps.** The rider opens an app, touches the phone to
the component, then to the remote. The app gives both the same new random slot key,
and tells the remote the component's operating channel. Neither part opens a pairing
window on the air. That is the existing app route with NFC in place of BLE, so
the slot, role, limits and removal stay as they are.

**Rules:**

- **Optional on both sides.** The button steps remain the route every part
  has. No rider needs a phone, and no maker has to fit NFC.
- **A tap counts as pressing the pairing button, and no more.** Reading changes
  nothing. To write, the app pairs first and gets its own slot. Its later
  commands carry the usual tag. Anyone who can touch a parked bike could do this,
  but they could press the button too (owner ruling, 2026-12-16).
- **Use the messages that exist.** The tag carries the same commands and
  the same X25519 exchange as the other routes, so a listener nearby does
  not learn the key. There is no NFC-only setting or command.
- **Setup only.** Pairing, settings and enrolling a
  [private sensor](#private-groups-and-open-receivers). No live data, rider input or
  firmware update.

**What phones allow:**

| | Read with no app | Write |
|---|---|---|
| iPhone | [XS and later](https://developer.apple.com/documentation/corenfc/adding-support-for-background-tag-reading) offer to open a web link | Needs an app |
| Android | Opens a web link | An app, or a [web page in Chrome](https://developer.chrome.com/docs/capabilities/nfc) |

So put one ordinary web link on the tag as well. A phone without the app then
opens the maker's setup page.

**RadiANT provides one open setup page for Chrome on Android** (owner ruling,
2026-12-16), so a small maker needs no app of its own there. iPhone setup needs a
maker's app, or the button steps.

**What the part needs.** The nRF52832, nRF52833, nRF52840, nRF5340 and nRF54L
have the tag interface. The nRF52810 and our TI parts do not, and the PHY6252 and
CH572 datasheets mention none. Those would need a separate tag chip. The board needs an
antenna loop and its tuning capacitors. The phone's field can
[wake a part that is fully off](https://github.com/nrfconnect/sdk-nrf/tree/main/samples/nfc/system_off),
so waiting for a tap needs no polling. Metal close to the loop is the main
risk: a lever or a strap is easier than a metal derailleur body.

NFC has no equivalent of the Bluetooth qualification fee that we could find.
NFC Forum certification is [offered to any company](https://nfc-forum.org/build/certification).
The whole product still needs its radio approvals, and advice on how a tag is
classed varies, so ask the test lab.

**First test:** Nordic's writable-tag sample on a development kit, with an iPhone and
an Android phone. Find out whether an app, and a web page in Chrome, can read,
pair and write in one hold, and whether it works from fully off. Then try a loop inside a
lever-sized housing beside metal. Specify the records only after that.

## Larger messages

**Keep the eight-byte 1 M frame for now.** RadiANT can already send a larger
object. The reason to design a larger native packet would be a record that
has to arrive whole in one radio event, such as a measurement and its tag.

| Need | Recommended approach |
|---|---|
| Live fitness data for any number of listeners | Keep the standard pages and frequency. For native data prefer cumulative counters or independently useful snapshots |
| A setting or key exchange with one peer | Use the existing burst where supported. For infrequent requests that must yield between pages, use individually acknowledged fragments |
| A large file with interrupted transfers | Reuse the pattern in [provenance §12.3.16](radiant-provenance-spec.md#12316-large-object-carriage-adr-0030). Identify the object and retry missing segments separately |
| A rider input | Keep one authenticated eight-byte frame with replay protection. Never wait for a second fragment to decide a shift |
| An indivisible native sample for many listeners | Compare short fragments against one fixed longer frame on an optional native stream |

### What ANT Advanced Burst buys

[ANT Message Protocol and Usage Rev 5.1](https://www.thisisant.com/assets/resources/ANT%20Protocol/D00000652_ANT_Message_Protocol_and_Usage_Rev_5.1.pdf#page=83)
§§5.4.4, 9.5.2.27 and 9.5.5.4 describe a transfer between two peers.
The first packet carries eight bytes. Subsequent packets can carry up to
8, 16 or 24 bytes depending on both ends, with an acknowledgement per
packet and up to 60 kbit/s. Its optional frequency hopping applies to
the transfer. Optional features can fall back. An unsupported
required feature fails the transfer. A 24-byte object still takes at least
two packets. A passive listener cannot negotiate a bigger broadcast page.

In [Spike B](evidence/spike-b-results.md#advanced-burst-again-and-why-it-still-proves-nothing-about-length)
only one end enabled Advanced Burst. Each 24-byte host block produced
three eight-byte radio packets. That run shows fallback. The [control
byte](ant-radio-link.md) gives us no length field to repurpose.
Keep reporting the [eight-byte maximum](../radiant/src/ant_api/radiant_ant.c).
If a stock peer needs Advanced Burst, enable it on **two capable stock
devices**. Capture negotiation, packet boundaries, acknowledgements and
retries, then disable it on one end to check fallback. Record CRC-valid
examples in the clean-room link reference before implementing compatibility.

**The first reliability issue is scheduling.** The [transfer engine](../radiant/include/radiant/radiant_transfer.h)
gets about 20.6 kbit/s from the [measured packet spacing](ant-radio-link.md#timing--all-three-numbers-measured-and-two-more)
before startup and retries. On the [command bench](evidence/bench/2026-12-14-act-0b-transport.md#results)
the direct radio completed 200/200 two- and three-packet attempts. Nordic's
multiprotocol scheduler (MPSL) completed 0/80. The next packet can fall
outside the [radio grant](../TODO.md#mpsl). Grant extension is built since. With it, and no
BLE running, inbound three-packet bursts completed 433 of 500 against 429 of 500 on the
direct radio, [in a noisy room](evidence/bench/2026-12-20-mpsl-120hz-master.md#the-inbound-burst-arm).
Measure both directions beside BLE before relying on it there.
Keep using BLE for these commands on dual-radio products in the meantime.

### When a larger native packet would help

**Test freshness first.** In the [private HR example](radiant-eu-review.md#measure-verified-freshness),
two eight-byte pages at four frames per second give two records per second,
250 ms apart within each pair. At 5% independent loss, 90.25% of pairs
arrive complete. A single 16-byte transmission could remove that wait.
Measure its loss separately. Longer packets spend longer on air.

For fragments, budget space for sample identity and index. Bound reassembly
by source, sample and time, discard stale partial samples and verify the
whole record before use. Three data fragments plus their XOR tolerate one
loss. At 5% independent loss this raises completion from 85.7% to 98.6%,
but at a fixed frame rate it delivers **fewer** complete samples per second
(`0.986/4` versus `0.857/3` per frame). Try parity only when a particular
sample matters. Compare with sending fresh data under clustered losses.

**If fragments miss the deadline, test one fixed native size at 1 M.**
Start with 16 bytes for that example. With the [same framing overhead](../radiant/tests/src/test_lr.c),
it would take 208 µs versus 288 µs for two short frames, before replies
or gaps. A fixed size known from the stream description keeps the receiver
simple. The existing [36-byte maximum](../radiant/include/radiant/radiant_frame.h)
belongs to the optional coded S=8 format. [ADR 0007](decisions.md#adr-0007)
confines length extension to that PHY today.

Repeat the [long-frame experiment](evidence/adr/0007.md) with a RadiANT
receiver decoding known payloads alongside a stock dongle. The earlier
dongle reported the short control and trainer throughout and zero long
frames. No independent receiver verified the long frames. Keep discovery
and the standard stream at eight bytes. Test a separate native type and
receive window, including a stock receiver explicitly tracking that type.
Compare at equal useful sample rates and weak signals. Require better
verified sample age or charge per complete sample, with no regression in
legacy reception, before proposing a separate 1 M decision record.

## Bench plan and decision criteria

1. **BLE modulation. Done**, on [2026-12-16](evidence/bench/2026-12-16-ble-modulation.md)
   and [2026-12-24](evidence/bench/2026-12-24-ble-default.md): stock devices lost no range,
   and acknowledged messages and bursts did not change. The PB-03F sends, receives a stock
   strap and replies on time. The [spectrum](evidence/bench/2026-12-25-spectrum.md) of both
   modules is measured but for the bandwidth and the restricted bands. The module route
   works if a lab finds the bandwidth clear of 500 kHz with margin.
2. **Timing offset.** The randomised two-pair test on one frequency
   [is done](evidence/bench/2026-12-18-fast-beacon-offset.md), also with the first gear
   changer on MPSL and BLE advertising. The real
   rear, front and lever [ran on 2026-12-26](evidence/bench/2026-12-26-timing-offset-runbook.md#9-the-counted-run-evening-of-2026-12-26).
   Still open: six sensors and a busy BLE link. Report press-to-execution P50/P95/P99, lost, expired and duplicate
   actions, and missing acknowledgements separately.
3. **Two remotes. Done** on [2026-12-26](evidence/bench/2026-12-26-two-levers.md) at the levels
   that rig had. The plan was: press both together, at equal and at very different signal
   levels, with and without the retry and confirmation changes.
4. **Home beacon and fast frequencies, if they are needed.** Compare RF 57 alone with fixed A,
   both with the same offsets. Test awake, standby and restart, then
   interference on A alone and on RF 57 alone. If A fails selectively,
   repeat with B. Measure first-press execution, expiry, charge, retune
   time and missed reply windows alongside scheduler denials. Confirm
   that an observer keeps the component through standby. Add a second
   remote while the first is in use.
5. **Legacy, in both directions, after each change.** Run stock sensors into
   RadiANT and RadiANT sensors into a stock receiver at the same time. Alternate
   the change off/on/off in one placement. Check values, page cadence, discovery
   and FE-C commands. Reject a change that degrades the baseline beyond
   repeat-run variation. Add and restart a passive listener midstream and
   check that the sensor sends no extra frames. On one receiver, track HR,
   power and cadence while discovering a second HR strap. Drop and restore
   the selected strap. Report time to first usable value, longest gap and
   recovery per source, with no readings attributed to the wrong sensor.
6. **NFC and BLE comparison, if they are needed**, as described in their sections.

Count local scheduling losses apart from missed packets. Publish results
with sample counts, run order and firmware revisions in
[bench evidence](evidence/README.md) before changing defaults.

## Timing model

This standalone Python calculation produces the table above. A press starts at
a random time and takes the first fast beacon whose whole exchange is clear.
Neighbours only send beacons. The [nominal timings](../radiant/include/radiant/radiant_transfer.h)
place the beacon, reply and acknowledgement at 0, 2190 and 3750 µs.

```python
from random import Random

P, AIR, FREQS = 273e6 / 32768, 144, 38   # us, us, count
EXCHANGE = (0, 2190, 3750)               # beacon, reply, acknowledgement

def presses(neighbours, offset_us=0, hop=False, one_freq=False, n=4000):
    r, waits, lost = Random(3), [], 0
    def device():                        # phase, period, offsets, frequencies
        f = r.randrange(1 if one_freq else FREQS)
        return (r.random() * 30 * P, P * (1 + r.uniform(-40e-6, 40e-6)),
                [r.random() * offset_us for _ in range(30)],
                [r.randrange(FREQS) if hop else f for _ in range(30)])
    for _ in range(n):
        _, _, mine, freq = device()
        others = [device() for _ in range(neighbours)]
        start, s = r.random() * 30 * P, 0
        while True:
            i, beacon = s % 30, s * P + mine[s % 30]
            s += 1
            if i == 0 or beacon < start:       # slot 0 is the home beacon
                continue
            if beacon - start > 1e6:
                lost += 1
                break
            def hit(o):
                for e in EXCHANGE:
                    c = int((beacon + e - o[0]) // o[1])
                    for j in (c - 1, c, c + 1):
                        if j % 30 and o[3][j % 30] == freq[i] and abs(
                                o[0] + j * o[1] + o[2][j % 30] - beacon - e) < AIR:
                            return True
            if not any(map(hit, others)):
                waits.append((beacon + 3894 - start) / 1000)
                break
    waits.sort()
    return [round(waits[int(q * len(waits))], 1) for q in (.5, .95, .99)], lost / n

for label, args in {"alone": (0,), "1, same frequency": (1, 0, False, True),
                    "5, same frequency": (5, 0, False, True), "100 over 38": (100,)}.items():
    for offset, hop in ((0, False), (1000, False), (0, True), (1000, True)):
        if not (hop and args[-1] is True):
            a = (args[0], offset, hop, *args[3:])
            print(label, "offset", offset, "hop", hop, *presses(*a))
```

The model omits signal capture, distance, scheduler denials, sensors and
neighbours' own presses. With one neighbour and six sensors the bench lost 1%
of presses and had a P99 of 775 ms, worse than the model gives for one
neighbour. Hardware tests must confirm the gain.
