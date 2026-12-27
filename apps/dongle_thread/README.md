# apps/dongle_thread

The same ANT+ USB dongle as [apps/dongle](../dongle), plus a second wireless
stack (Thread/BLE) that contends for the radio with radiant's arbitrated
backend (`CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL`).

This is a separate application, not a Kconfig variant of `apps/dongle`, on
purpose: `apps/dongle` is ANT+-only by design and carries none of this - not
even linked-but-idle - because every byte and every interrupt priority there
exists to answer ANT+ traffic as fast as possible.

## Which build do you want?

Both put ANT+ sensors on your network over Thread, so both need a Thread border
router.

| | Matter | MQTT |
|---|---|---|
| Also needs | a Matter controller | an MQTT broker |
| A heart-rate strap gives | on/off sensors: worn, at rest, zone 2 or above, zone 3 or above. **No beats per minute**, because Matter has no heart-rate sensor | the same, and beats per minute |
| Where to get it | [build it](#matter-onboarding-on-the-nrf54l15-dk) for the nRF54L15 DK. The first release after v1.3.0 has a ready image for the Seeed XIAO nRF54LM20A ([flashing](../../boards/seeed/xiao_nrf54lm20a/README.md#flashing-and-the-debugger)) | [build it](#building-the-mqtt-bridge-for-your-network): your network's key goes into the image |
| Tested with | the Python controller that Home Assistant's is built on | an MQTT broker (Mosquitto) |
| **Not tested** | an ordinary Home Assistant install, Apple Home, Google Home | Home Assistant |

## Setup, once

1. Install [nRF Util](https://www.nordicsemi.com/Products/Development-tools/nRF-Util)
   and [SEGGER J-Link](https://www.segger.com/downloads/jlink/), which flashes the DK.
2. Install the toolchain of nRF Connect SDK v3.4.3 and open a terminal with it. On
   Linux and macOS, write `--shell` in place of `--terminal`.

   ```sh
   nrfutil install sdk-manager
   nrfutil sdk-manager toolchain install --ncs-version v3.4.3
   nrfutil sdk-manager toolchain launch --ncs-version v3.4.3 --terminal
   ```

3. In that terminal, fetch this repository and the SDK (several gigabytes). On
   Windows do this in `C:\`: the build fails in a deep folder.

   ```sh
   west init -m https://github.com/winedarksea/RadiANT --mr master radiant-ws
   cd radiant-ws
   west update
   cd ant_dongle
   ```

Run the commands below from that `ant_dongle` folder. In PowerShell, write a
backtick in place of each `\` at the end of a line. Go on to
[Matter](#matter-onboarding-on-the-nrf54l15-dk) or
[MQTT](#building-the-mqtt-bridge-for-your-network); the next section is for
bench work.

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

## When it crashes

It reboots, and the next start says why, once, as a warning in the log
(`CONFIG_APP_RESTART`): the kind of error, the thread and the address
(`addr2line` with the build's `zephyr.elf` gives the source line), or the file
and line of an MPSL or SoftDevice Controller assert. A thread is given as an
address too; `zephyr.map` names it. The record is in RAM: a loss of power
clears it, and it says nothing about a hang.

A Matter bridge also reports it on endpoint 0, so no serial console is needed:
the *SoftwareFault* event of the Software Diagnostics cluster holds the same
text, and *BootReason* (General Diagnostics) reads *software reset*:

```
chip-tool softwarediagnostics read-event software-fault <node> 0
```

The MQTT bridge has no topic for it: read its log. Builds with `thread.conf`
alone halt on the error instead, for the bench. `bench_crash.conf` crashes an
image on purpose.

> **The bridge's values are not authenticated.** Every Matter value
> (occupancy, temperature, humidity, pressure) and every MQTT value comes from
> ANT+ broadcast, which anyone nearby can transmit. A paired sensor's channel
> keeps searching for it while it is off and accepts the first transmitter
> that presents its ID. Do not base locks, alarms or other security
> automations on these values. See `docs/radiant-bridge.md` §10.1c.

## Building the MQTT bridge for your network

The MQTT bridge (`bridge.conf`) is **source-only**: no binary is published,
because the image has your Thread network key and broker address compiled in.
Build it with your own:

1. Copy `network.conf.example` to `network.conf` in this directory. Git ignores
   `network.conf`, because the network key it holds is a secret.
2. Fill in your network's dataset. On your OpenThread Border Router run
   `ot-ctl dataset active` and copy the channel, PAN ID, extended PAN ID,
   network name and network key. The file's comments say how to format each
   one. `ot-ctl dataset active -x` prints the same dataset as one hex blob;
   this build takes the fields, not the blob.
3. Set the broker's numeric IPv6 address and a bridge ID that is unique on that
   broker.
4. Build with `network.conf` last:

```
west build -s apps/dongle_thread -d build/l15_mqtt -b nrf54l15dk/nrf54l15/cpuapp -- \
    -DANT_RADIO=core -DRADIANT_BACKEND=nrf \
    "-DEXTRA_CONF_FILE=thread.conf;bridge.conf;network.conf"
```

5. Flash it: `west flash -d build/l15_mqtt`.

Without `network.conf`, or with the example's placeholder key left in, the
build stops at configure time with an error that says so. That is deliberate.
`thread.conf` carries a fixed bench network with a well-known key, and
otherwise a bridge built without your dataset would quietly try to join a
network anyone can join. For that bench network only, put
`bench_thread.conf` last instead. Such an image warns at boot ("fixed bench
Thread network, do not deploy"), and the release check refuses it.

### Pairing sensors

A short press of Button 1 (`sw0`) opens a 60 s pairing window. The MQTT
bridge searches with four self channels (ANT channels 7 to 4), so a host on
the same dongle keeps channels 0-3, the ones Zwift uses. The window searches
the sensor rows first, then the Equipment Components (`ecomp.conf`), each
channel taking the next row. If your sensor was not found, press again
within 60 s of the window closing: the search carries on from where it
stopped instead of starting over at heart rate. A press after that starts
at heart rate again. With `CONFIG_ANT_DONGLE_MQTT_PAIRING`, `open <profile>`
on `radiant/<bridge>/pairing/set` searches one profile only and does not
change where the next full window carries on from. See
`docs/radiant-bridge.md` §10.1b.

What it can pair is chosen at build time:

| Sensor (`<profile>`) | Option |
|---|---|
| Heart rate (`heart_rate`) | always |
| Power, fitness equipment, environment, running dynamics (`power`, `fitness_equipment`, `environment`, `running_dynamics`) | `CONFIG_ANT_DONGLE_PROFILES_EXTRA` |
| Bike radar (`radar`) | `CONFIG_ANT_DONGLE_RADAR` |
| Bike light (`bike_light`) | `CONFIG_ANT_DONGLE_BIKE_LIGHTS` |
| Bike speed, device type `0x7B` (`bike_speed`; MQTT only) | `CONFIG_ANT_DONGLE_BIKE_SPEED`, wheel circumference `CONFIG_ANT_DONGLE_BIKE_SPEED_WHEEL_MM` |

The last three also need `CONFIG_ANT_DONGLE_PROFILES_EXTRA`.

### Equipment Component control and host security

`ecomp.conf`, layered after `bridge.conf`, makes the bridge the controller of
the RadiANT Equipment Components it binds (`src/act_ctrl.c`). Pairing with a
component uses the X25519 and AES primitives alone
(`CONFIG_RADIANT_SEC_X25519`), **not** `CONFIG_RADIANT_SEC` (owner ruling 25,
2026-12-19). So an `ecomp.conf` image does not answer the host security
messages `0xF1`-`0xF5` (the per-channel transforms and the host's RadiANT
pairing). Host security is opt-in: layer `apps/dongle`'s `security.conf` too,
by its path relative to this directory:

```
west build -s apps/dongle_thread -b nrf54l15dk/nrf54l15/cpuapp -- \
    -DANT_RADIO=core -DRADIANT_BACKEND=nrf \
    "-DEXTRA_CONF_FILE=thread.conf;bridge.conf;network.conf;ecomp.conf;../dongle/security.conf"
```

## Matter onboarding on the nRF54L15 DK

You get worn, at-rest and zone sensors, not beats per minute
([which build](#which-build-do-you-want)). After the [setup](#setup-once), build
the Matter image with both configuration fragments:

```sh
west build --sysbuild -s apps/dongle_thread -d build/l15_matter \
    -b nrf54l15dk/nrf54l15/cpuapp -- \
    -DANT_RADIO=core -DRADIANT_BACKEND=nrf \
    '-DEXTRA_CONF_FILE=thread.conf;matter.conf' \
    '-DSB_EXTRA_CONF_FILE=matter_sysbuild.conf'
```

Flash it. `--erase` wipes the whole chip, so leave it out later to keep your
pairings:

```sh
west flash -d build/l15_matter --erase
```

Use a disposable DK with empty settings and a fresh controller store for a
clean bench run.

**Test credentials, on purpose.** The image commissions with CHIP's test
Device Attestation Certificate and the default setup passcode **20202021**,
so every unit has the same pairing code, and the boot log says so ("test DAC
and default passcode"). Controllers treat it as an uncertified test device:
CHIP Tool and Home Assistant's CHIP controller need to trust the test PAA, and
a phone ecosystem may warn or refuse. The passcode works only while the bridge
advertises: for 15 minutes, and only while it belongs to no Matter fabric (on
first boot, or after it has been removed from its last fabric). So commission
it soon after first power-up, somewhere nobody else is commissioning, and if
your own commissioning fails because someone got there first, start over with the
factory reset ("Starting over / factory reset" below). Why this was accepted, and what would change it:
`docs/decisions.md#adr-0027`.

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
  controller). This is the narrow reset. CHIP erases its Matter and Thread
  state, the bridge clears its bridged endpoints (`br/`), and the bridge
  reboots and opens a new BLE window. Any boot that finds no Matter fabric
  clears `br/` again, so the old endpoints stay gone. If a clear fails, the
  bridge records `br_refuse`, and every boot retries the clear and restores no
  bridged endpoints until one succeeds. **ANT+ pairings are kept**, so the
  sensors come back by themselves after recommissioning.
- **Hold Button 1 (`sw0`) for 20 seconds.** This is the full wipe. It erases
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
down: `factory reset in 17 s`, then 10 s. The LED changes state when the
wipe starts: that is the sign to let go. Releasing the button earlier cancels
the reset. Pressing it again restarts the 20 s from that press.
`CONFIG_ANT_DONGLE_FACTORY_RESET_PRESS_MS` sets the hold time, from 10 to 60 s.

## Boards

`boards/` carries the nRF54L15 DK and nRF5340 DK fragments the P4 gate runs
on - neither has a USB device peripheral this application uses, so both land
on the plain-UART transport. See `docs/testing.md` for the bench setup
(the second board, credentials, VCOM wiring).
