# apps/dongle_thread

The same ANT+ USB dongle as [apps/dongle](../dongle), plus a second wireless
stack (Thread/BLE) that contends for the radio with radiant's arbitrated
backend (`CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL`).

This is a separate application, not a Kconfig variant of `apps/dongle`, on
purpose: `apps/dongle` is ANT+-only by design and carries none of this - not
even linked-but-idle - because every byte and every interrupt priority there
exists to answer ANT+ traffic as fast as possible.

## Building

A plain build with no extra configuration is an ordinary ANT+-only dongle
image; the second stack is opt-in through `EXTRA_CONF_FILE`:

```
west build -s apps/dongle_thread -b nrf54l15dk/nrf54l15/cpuapp -- \
    -DANT_RADIO=core -DRADIANT_BACKEND=nrf -DEXTRA_CONF_FILE=gate.conf
```

`gate.conf` is the arbiter with no second stack (the A of the A/B).
`thread.conf` (optionally with `thread_sed.conf` layered on top) is the
contended half. See each `.conf` fragment's own header for what it measures
and why the flags above are not optional.

`scripts/build_p4.ps1` drives the three P4 arms (`p4ctrl`, `p4med`, `p4sed`)
end to end, including the backend read-back that catches a silent fallback to
the null radio. `scripts/p4_bench.ps1` flashes and captures a run.

## Matter onboarding on the nRF54L15 DK

Build the Matter image with the pinned NCS workspace and both configuration
fragments:

```sh
west build --sysbuild -s apps/dongle_thread -d build/l15_matter \
    -b nrf54l15dk/nrf54l15/cpuapp -- \
    -DANT_RADIO=core -DRADIANT_BACKEND=nrf \
    '-DEXTRA_CONF_FILE=thread.conf;matter.conf' \
    -DSB_EXTRA_CONF_FILE=matter_sysbuild.conf
```

Use a disposable DK with empty settings and a fresh controller store for a
clean bench run. The image uses the SDK's development attestation credentials.
Use a test controller configured to trust the corresponding test PAA.

1. Open the DK's log VCOM at 115200 baud before booting the bridge. Look for
   `SetupQRCode` (the `MT:…` payload), the QR code URL, or
   `Manual pairing code` in the Matter startup log. The ANT transport is on
   the other VCOM.
2. With an empty fabric table, the bridge advertises over BLE for 15 minutes.
   Scan the QR code or enter the manual code in a Matter controller that can
   supply the border router's active Thread dataset. For a CHIP Tool bench
   run, use `chip-tool pairing code-thread <node-id> hex:<dataset> <setup-code>`
   with the QR payload or manual code. Add `--storage-directory <private-dir>`
   to each command to reuse the same controller store. Keep the dataset and
   controller store in private bench storage. If the window expires before
   setup finishes, power-cycle the uncommissioned bridge and use the same
   setup code. macOS CHIP Tool needs Apple's Bluetooth Central Matter Client
   Developer Mode profile for BLE writes. A Linux host on the same LAN with
   a BlueZ adapter can run CHIP Tool built from the pinned CHIP revision.
   The December 1 bench run used the `home-assistant-chip-core` Python
   controller instead. Its BlueZ adapter was an nRF52840 Dongle running
   Zephyr's `samples/bluetooth/hci_usb`.
   [CHIP Tool commissioning guide](https://project-chip.github.io/connectedhomeip-doc/development_controllers/chip-tool/chip_tool_guide.html)
   and [macOS BLE setup](https://project-chip.github.io/connectedhomeip-doc/guides/darwin.html).
3. Once commissioning completes, put on and wake the ANT+ heart-rate strap
   near the bridge. Briefly press Button 1 (`sw0`), or turn on the bridge's
   `ANT+ Discovery` switch (On/Off on endpoint 2) from the controller, to
   open the separate 60 s ANT+ pairing window. The switch turns itself off
   when the window closes. Find the `Worn` endpoint under the bridge and
   read its `Reachable` and `Occupancy` attributes from the LAN controller.
   `Reachable` stays true while the strap is paired, even when it sleeps;
   `Occupancy` goes to 0 and any measured value reads null instead.
4. After a power cycle, the bridge rejoins Thread with its saved dataset and
   serves the existing fabric. To start over, remove the bridge from its
   last Matter fabric using that fabric's administrator. With CHIP Tool,
   run `operationalcredentials read current-fabric-index <node-id> 0` and pass
   the result to `operationalcredentials remove-fabric <fabric-index> <node-id> 0`
   using the same controller store. The bridge erases its Matter and Thread
   state, reboots, and opens a new BLE window. Commission again with the
   console code and pair the sensor if its binding needs to be recreated.
   Without a controller, use the factory reset below.

## Starting over / factory reset

The Matter and MQTT bridge images have two resets. They differ in what they
keep.

- **Remove the last Matter fabric** (Matter image only, from the
  controller). This is the narrow reset. The bridge erases its Matter and
  Thread state and its bridged endpoints (`br/`), reboots, and opens a new
  BLE window. **ANT+ pairings are kept**, so the sensors come back by
  themselves after recommissioning.
- **Hold Button 1 (`sw0`) for 30 seconds.** This is the full wipe. It erases
  the whole settings partition: ANT+ pairings, heart-rate profiles, bridged
  endpoints, Matter fabrics and the Thread network. The bridge then reboots
  as if new. A Matter image has an empty fabric table again, so its BLE
  commissioning window reopens. An MQTT image rejoins the Thread network
  built into the image. The partition is overwritten, not only marked
  deleted, so the old records cannot be read back from a flash dump. Do this
  before you give the bridge away.

The hold uses the same button that opens the pairing window, so other things
happen on the way. At 3 s the long press evicts the newest ANT+ pairing. That
does no harm, because the wipe follows. The console (RTT on the DK) counts
down: `factory reset in 27 s`, then 20 s and 10 s. Releasing the button at any
point cancels the reset. Pressing it again restarts the 30 s from that press.
`CONFIG_ANT_DONGLE_FACTORY_RESET_PRESS_MS` sets the hold time, from 10 to 60 s.

## Boards

`boards/` carries the nRF54L15 DK and nRF5340 DK fragments the P4 gate runs
on - neither has a USB device peripheral this application uses, so both land
on the plain-UART transport. See `docs/testing.md` for the bench setup
(the second board, credentials, VCOM wiring).
