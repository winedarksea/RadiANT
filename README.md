<p align="center">
  <img src="docs/assets/radiant-logo.png" alt="RadiANT logo" width="240">
</p>

# Radiant: ANT+ Spec Compatible RF Protocol Library

- **An ANT+ stick for Zwift and other apps:** put a file from the [latest release](https://github.com/winedarksea/RadiANT/releases/latest) on a small USB board. Start at [Getting started](#getting-started).
- **ANT+ sensors in Home Assistant, Matter or MQTT:** see [the bridge](apps/dongle_thread/README.md). For the nRF54L15 DK you build it yourself. A ready Matter image for the Seeed XIAO nRF54LM20A comes with the first release after v1.3.0.
- **ANT+ in your own firmware or sensor:** see [Use RadiANT in your firmware](radiant/README.md#use-radiant-in-your-firmware).

The goal of this project is to implement an open source radio library that is compatible with the subset of the ANT+ spec that is commonly used (ie by Zwift-compatible smart trainer setups). It also aims to provide a small superset of new items such as improved encryption support.

The main advantages of an ANT+ compatible spec are: simplicity (compare against the 3000+ page bluetooth specs), low battery usage, minimal airtime usage in congested environements, reliable "one to many" broadcasts, and standardized protocols for common fitness devices. While fitness devices are the main focus, other uses include sensor networks, asset tracking, and beacons.

The main ANT+ patents have expired, and in mid-2025 Garmin published many of the ANT+ specification documents. Some parts are still closed, `libant.a` for example. RadiANT is a clean-room design: we have never had access to that source code, and worked from the published documents and from sniffing the unencrypted packets of real devices.

RadiANT is ANT+ *compatible*. It is not ANT+ certified and has no official link to ANT+, Garmin or Dynastream. See [Licensing and identity](#licensing-and-identity).

**What is ready, and what is only a preview or demo:** [status table](docs/status.md).

The rest of this page is about the USB dongle.

# ANT+ Compatible USB Dongle

Turns an **Adafruit Feather nRF52840 Express**, a **Nordic nRF52840 Dongle** and
some other Nordic boards into an ANT+ compatible USB stick. Put one file on the
board (drag and drop on the Feather, one command for the Nordic dongle) and
Zwift, TrainerRoad, Garmin Express, openant and anything else that looks for an
ANT stick will find it. No soldering, no wiring.

The firmware enumerates as `VID 0x0FCF / PID 0x1009` and speaks the ANT serial protocol over a bulk
vendor interface. Eight channels, acknowledged data and burst all work, so a
fitness app can run heart rate, power, cadence and trainer control at once.

> **Windows users:** this needs the same libusb-win32 driver a retail ANT stick
> needs, and Windows will not offer it on its own. Flash the board, then follow
> [Windows drivers](#windows-drivers).

## Getting started

### 1. Get the right board

**[Adafruit Feather nRF52840 Express](https://www.adafruit.com/product/4062)**
(product 4062, about $25, or the ItsyBitsy version, product 4481), or the
**[Nordic nRF52840 Dongle](https://www.nordicsemi.com/Products/Development-hardware/nRF52840-Dongle)**
(PCA10059, about $10), which also has the 32.768 kHz crystal ANT needs. The
cheaper Pro Micro clones work too: see [Other boards](#other-boards).

> **Not the Feather Sense (4516).** The Sense has no 32.768 kHz crystal and
> falls back to an internal RC oscillator at ±500 ppm. ANT requires ±50 ppm, so
> the Sense is 10× outside tolerance and cannot hold a channel synchronised.

With a Feather, check your cable too. Plenty of USB cables are charge-only, and with one of
those the board never appears at all.

### 2. Flash it

Go to your board: [Feather](#flash-the-feather),
[Nordic nRF52840 Dongle](#flash-the-nordic-nrf52840-dongle) or
[Pro Micro](#other-boards). The files are in the
[latest release](https://github.com/winedarksea/RadiANT/releases/latest); you can also
[build them yourself](#building-from-source).

#### Flash the Feather

1. Plug the Feather in.
2. **Double-tap the RESET button.** A USB drive named `FTHR840BOOT` appears.
3. Drag `radiant_dongle.uf2` onto that drive. If you would rather have no
   blinking light, use `radiant_dongle_feather_quiet.uf2` instead: it is the
   same firmware with every LED off.

The drive ejects itself and the board reboots as an ANT+ compatible dongle.
There is nothing to configure. Go on to [step 3](#3-set-up-your-platform).

#### Flash the Nordic nRF52840 Dongle

Download `radiant_dongle_nrf52840dongle.zip` and do not unpack it. It is written
with nRF Util, Nordic's command-line tool:

1. Install [nRF Util](https://www.nordicsemi.com/Products/Development-tools/nRF-Util)
   and the [nrf-device-lib driver](https://docs.nordicsemi.com/r/bundle/nrfutil/page/guides/installing.html/prerequisites),
   then run `nrfutil install device`.
2. Plug in the dongle and press its small side RESET button. The red LED pulses
   slowly when the bootloader is ready.
3. Run `nrfutil device list --traits nordicDfu` and copy the dongle's serial number.
4. From the folder containing the ZIP, run the command below with your dongle's
   serial number in place of `YOUR_DONGLE_SERIAL`.

   ```sh
   nrfutil device program --firmware radiant_dongle_nrf52840dongle.zip --serial-number YOUR_DONGLE_SERIAL
   ```

The dongle restarts as an ANT+ compatible stick. Go on to
[step 3](#3-set-up-your-platform).

### 3. Set up your platform

| Platform | What you need to do |
|---|---|
| **Windows** | Install a libusb-win32 driver — see [Windows drivers](#windows-drivers). Same requirement as a retail ANT stick. |
| **macOS** | Nothing for apps such as Zwift. It is a vendor-class device, so libusb claims it directly. To run this repository's Python tools, `brew install libusb` first. |
| **Linux** | From a copy of this repository, install the udev rule so you don't need root: `sudo cp host/linux/70-radiant-ant.rules /etc/udev/rules.d/ && sudo udevadm control --reload-rules`, then replug. Over SSH or headless, also `sudo usermod -aG dialout $USER`. The rule releases the kernel's `/dev/ttyUSBn` binding so libusb apps can claim the stick. |
| **Android** | Needs USB host/OTG. Apps should include [`host/android/device_filter.xml`](host/android/device_filter.xml) so the dongle is recognised on attach. |

### 4. Check it works

Open your app of choice and pair a sensor as you would with any ANT+ stick.

Optional: test the stick without an app. This needs [Python](https://www.python.org/downloads/)
and a copy of this repository (**Code → Download ZIP** on GitHub, or `git clone`).
In its folder, run:

```sh
pip install pyusb
python tools/ant_probe.py
```

Expected output: `PASS: reset -> startup -> capabilities -> version -> serial`.
To confirm the radio itself is hearing sensors, see
[Testing the radio](docs/testing.md).

### Other boards

The **Pro Micro nRF52840** footprint (nice!nano and the unbranded "SuperMini"
clones, a few dollars on AliExpress) works too. It takes
`radiant_dongle_promicro.uf2` by the same double-tap-and-drag as the Feather,
but its drive is named `NICENANO` (some clones: `NRF52BOOT`). Most of these
boards have no RESET button: bridge the `RST` pad to `GND` twice in quick
succession. On macOS or Linux,
`scripts/flash_uf2.sh path/to/radiant_dongle_promicro.uf2` finds any of these
drives; on Windows run
`scripts\flash_uf2.ps1 -Uf2Path path\to\radiant_dongle_promicro.uf2 -VolumeLabel NICENANO`.

Once a release image is on the board, later reflashes need no shorting:
`python tools/ant_probe.py --reboot-to-bootloader` reboots it into the same
drive over USB. Any software on the host that can open the device can send that
request, so a Pro Micro running these images can be reflashed by whatever it is
plugged into.

These clones share a schematic, but sellers leave different parts off, and the
**32.768 kHz crystal is the part most likely to be missing**. If the board
flashes but then never enumerates (no ANT+ device, no COM port, nothing), that
is the missing crystal, not a bad cable: the firmware waits for that clock
before it starts USB. Flash `radiant_dongle_promicro_synth.uf2` instead. It
synthesizes the 32.768 kHz clock from the 32 MHz crystal, which every nRF52840
board has because the radio needs it.

`radiant_dongle_promicro_security.uf2` is the crystal image plus RadiANT's
payload security ([docs/radiant-security.md](docs/radiant-security.md)) and
its `0xF1`–`0xF4` host messages, for hosts that secure RadiANT channels. It
does nothing until a host configures a channel; ANT+ traffic is unchanged.

Once flashed, every board behaves the same. Any other nRF52840 board needs a
partition map of its own — see [Building from source](#building-from-source).

---

## Windows drivers

A retail ANT+ stick does not work on Windows out of the box either, and this
one is deliberately no different. The release build ships **no MS OS
descriptors**, so Windows does not bind `winusb.sys` and the device arrives
with no driver, showing problem code 28 — exactly like a retail stick.

Bind libusb-win32 by whichever route suits you:

- **Windows Update** *(easiest, nothing to download)*. Dynastream still
  publishes WHQL drivers for both PIDs; they appear as *ANT USB-m* and
  *ANT USB Stick 2* under **Settings → Windows Update → Advanced options →
  Optional updates → Driver updates**.
- **Garmin's ANT+ driver package**, which matches on the hardware ID:
  `pnputil /add-driver ANT_LibUsb.inf /install` from an elevated shell. Zwift
  bundles the same package at
  `C:\Program Files (x86)\Zwift\Windows ANT Dongle Driver\`.
- **[Zadig](https://zadig.akeo.ie)**: *Options → List All Devices*, select the
  ANT stick, choose **libusb-win32** — not WinUSB, not libusbK, because
  `ANT_DLL` calls the libusb0 API specifically.

After installing, **replug the dongle**.

If Windows does not offer the driver, no optional updates show, or the driver
installs but still does not work, see
[`archive/drivers/install-notes.md`](archive/drivers/install-notes.md). It
covers each case with the exact log lines and registry keys, and explains why
WinUSB is not an option.

---

## Troubleshooting

| Symptom | Likely cause |
|---|---|
| Board never appears at all | Charge-only USB cable, or the UF2 was never copied. Double-tap RESET: if the bootloader drive appears, the board is fine. On a Pro Micro clone that flashes but never enumerates, suspect a missing 32.768 kHz crystal and flash the `_synth` build. |
| Enumerates, but the app can't see it | On Windows, no libusb-win32 driver bound. See [Windows drivers](#windows-drivers). |
| `ant_probe.py` reports a version starting with `STUB` | You flashed a radio-stub build. It enumerates correctly but has no radio — flash a release image. |
| Two dongles attached, tools refuse to run | Both are `0FCF:1009`. Pass `--serial` to pick one; the tools list the serials they found. |
| `ant_scan.py` hears nothing | Sensors are only audible while transmitting. A strap has to be worn, cranks have to turn. |
| Channels won't open after a crashed session | The stack keeps its channel state. Every host should open with a system reset; `ant_probe.py` does. |
| App sees the dongle but lists no ANT+ sensors, only Bluetooth ones | Something the app sends is going unanswered, so its search never starts. Check the app's log for a stuck retry loop (Zwift: `Stopping ANT search` repeating in `%LOCALAPPDATA%\Zwift\Logs\Log.txt`). If *nothing* the app sends is answered, suspect framing: the checksum must include the `0xA4` SYNC byte. If only some messages are answered, check that every message the app uses gets response code `0`, not `0x28`. |

---

## Why?

This firmware runs on a newer radio chip than a retail ANT stick and defaults to a higher transmit power than the ANT USB-m's chip can reach. In a same-window bench against a Garmin ANT USB-m it loses fewer packets with four or eight sensors on air at once, tracks 16 sensors where the Garmin stops at 8, hears more sensors in a background scan and has a shorter USB round trip. With one sensor, loss and time to acquire are equal. Receive sensitivity has not been measured finely enough to rank the receivers.

![Packet loss against the number of sensors tracked at once: with 4 sensors the Garmin ANT USB-m loses 3.4 % and the RadiANT sticks 0.7 %; with 8, the Garmin loses 11 % and RadiANT 4.0–4.2 %; the Garmin cannot track 16](archive/benchmarks/2026-12-06-garmin-compare/charts/loss_vs_count.svg)

*Same windows, one placement, 2026-12-06. The 8-sensor figures include frames the transmitter skipped, a defect since fixed ([ADR 0024](docs/decisions.md#adr-0024)), which every receiver lost alike.*

| Measurement | RadiANT (nRF52840 Dongle, Pro Micro) | Garmin ANT USB-m |
|---|---|---|
| Loss, 4 sensors | 0.74 % | 3.41 % |
| Loss, 8 sensors | 4.00 %, 4.16 % | 10.65 % |
| Loss, 16 sensors | 2.6 % | cannot open 16 channels |
| Loss, 1 sensor | equal, at the room's floor | equal |
| Acknowledged messages failed | 1.19 %, 0.12 % | 2.98 % |
| Background scan, sightings per second | 31.6–31.7 | 23.4 |
| Time to acquire a sensor, median | 0.12 s | 0.13 s |
| USB round trip, median | 0.35 ms | 0.62 ms |

- **Newer chip:** the ANT USB2 stick uses an nRF24AP2 and the ANT USB-m an nRF51422, both older Nordic ANT chips. The release images run on the nRF52840, and the firmware also builds for the nRF54L15 DK. It is built on the Zephyr RTOS and its USB stack.
- **Transmit power:** the default is the part's maximum, +8 dBm on the nRF52840 and nRF54L15, against the nRF51422's +4 dBm ceiling ([`CONFIG_ANT_DONGLE_TX_POWER_BOOST`](apps/dongle/Kconfig)). That helps in the host-to-sensor direction: trainer control in ERG mode, and acknowledged data. An app that sets a lower level after its reset, including the standard 0 dBm, gets what it asked for.
- **Limits:** each sitting used one fixed placement, and the transmitters were development kits driven by a host simulator, not real sensors. The Dongle's acknowledged-data gap is within the confidence intervals. The attenuation steps were too coarse to rank receive sensitivity.

The method and the full figures are in the [2026-12-06 results](archive/benchmarks/2026-12-06-garmin-compare/README.md) and the [2026-12-07 follow-up](archive/benchmarks/2026-12-07-l15-check/README.md).

---

## For developers

### Layout

One row per directory. [Architecture](docs/architecture.md) traces a host
command and a sensor sample through the individual source files, and
[Testing](docs/testing.md) has a table of the tools.

| Path | Purpose |
|---|---|
| `apps/dongle/` | The dongle application: build config (`CMakeLists.txt`, `Kconfig`, `prj.conf`, conf fragments) and `src/main.c`. Each conf fragment explains itself at the top of the file |
| `apps/common/` | The firmware shared by all three dongle applications: the serial bridge, the USB and UART transports, the USB class |
| `apps/sim/` | Standalone ANT+ sensor firmware for the nRF54L15 DK. Not a dongle build — it is the reference transmitter every bench measurement is made against |
| `apps/` (the rest) | The Thread and TI dongle variants, and the sensor and trainer applications |
| `radiant/` | The clean-room ANT-compatible link layer, as a Zephyr module. `include/radiant/` is its public surface, and `tests/` runs under ztest in CI as a standalone application that consumes the module the way a third party would |
| `radiant/port/` | RadiANT without Zephyr: a bare-metal build of the core, and ports to the PHY6222/PHY6252 (Ai-Thinker PB-03F module) and to WCH's CH572, each with a complete bike light. See [`radiant/port/README.md`](radiant/port/README.md) |
| `protocol/` | `ant_wire.yaml`, the single source of truth for protocol constants. `scripts/gen_ant_wire.py` generates `radiant/include/radiant/radiant_wire.h`, `tools/ant_wire.py` and a marked region of the protocol doc from it |
| `tools/` | Host-side Python: probe, scan, session, bench, features, sim, verify, and the `test_*.py` that run in CI |
| `boards/` | One `.conf` and one `.overlay` per board: output format, code partition, and moving the console off the USB device the dongle needs |
| `scripts/` | Windows helpers: environment, flashing, DFU packaging, USB cache reset, and `build_all.ps1` |
| `release/` | `shipping.toml`, the one list of what a release ships: board, files, flash address and the settings each image must have. `release.yml` and `build_all.ps1` both read it |
| `host/` | Linux udev rule, Android device filter |
| `docs/` | Everything this file links to. Start at [`docs/README.md`](docs/README.md) |
| `archive/` | Preserved artefacts that would otherwise be lost: driver provenance and our own `.inf`, spec pointers with hashes, the `ANT_DLL` export tables, golden wire captures, benchmark baselines and bootloader readbacks. See [`docs/preservation.md`](docs/preservation.md) |
| `dist/` | Build outputs, gitignored |
| `.github/` | CI: `workflows/ci.yml` on every PR, `workflows/release.yml` on `v*` tags, and the composite `actions/` they share |

### Building from source

**Nothing private is needed.** The shipping radio is `radiant`, the clean-room
stack in this repository, so a fresh clone builds every released image with no
token or secret. On Windows, install the
[nRF Connect SDK](https://docs.nordicsemi.com/bundle/ncs-latest/page/nrf/installation/install_ncs.html)
(NCS) **v3.4.3** with its toolchain in `C:\ncs`. Then build the Feather's image
and flash it, from this repository's folder:

```powershell
. .\scripts\env.ps1 -NcsVersion v3.4.3
.\scripts\build_all.ps1 -Only radiant_dongle.uf2   # writes dist\radiant_dongle.uf2
.\scripts\flash_uf2.ps1 -Uf2Path dist\radiant_dongle.uf2 -TimeoutSeconds 30   # double-tap RESET when prompted
```

For the Nordic dongle, use `-Only radiant_dongle_nrf52840dongle.zip` and
[flash the ZIP](#flash-the-nordic-nrf52840-dongle) from `dist\`. Always name the
file: without `-Uf2Path`, `flash_uf2.ps1` takes the newest `zephyr.uf2` of any
build. The PowerShell scripts are for Windows. On Linux and macOS, run
`west build` from the SDK's folder with the board and conf file below, then
`scripts/flash_uf2.sh path/to/zephyr.uf2`.

Without `-Only`, `build_all.ps1` builds every target in one pass. To build one
by hand, pass the board argument and conf file below; the commands and the reasoning behind each board
are in [Build targets](docs/backends.md#build-targets).

| Target | Board argument | Extra conf |
|---|---|---|
| Feather, Pro Micro | `adafruit_feather_nrf52840/nrf52840/uf2`, `promicro_nrf52840/nrf52840/uf2` | — |
| Pro Micro with no 32.768 kHz crystal | `promicro_nrf52840/nrf52840/uf2` | `synth.conf` |
| nRF52840 Dongle (DFU package) | `nrf52840dongle/nrf52840` | then `scripts\package_dfu.ps1` |
| New USB stack, on a Feather | `adafruit_feather_nrf52840/nrf52840/uf2` | `next.conf` |
| nRF54L15 DK — UART transport, no USB in silicon | `nrf54l15dk/nrf54l15/cpuapp` | — |
| nRF54LM20A DK | `nrf54lm20dk/nrf54lm20a/cpuapp` | — |
| Seeed XIAO nRF54LM20A — UART at 57600 through the on-board debugger's serial port | `xiao_nrf54lm20a/nrf54lm20a/cpuapp`, plus `-DBOARD_ROOT=<repo>` | `rgb.conf`, overlay `rgb_xiao_nrf54lm20a.overlay` |
| No radio, USB half only | any | `stub.conf` |
| Flash-backed logging with no debugger | any | `diag.conf` |
| Encryption writes compiled in | any | `encryption.conf` |

**The LED.** Every board with a `led0` alias flashes it for 30 ms every
4 seconds, so it is dark 99 % of the time. The gap shortens as the dongle hears
more sensor traffic, down to a 150 ms floor, so one LED shows both that the
board booted and that it is hearing something. On the Feather the NeoPixel
shows activity instead: `radiant_dongle.uf2` applies `rgb.conf` and
`rgb_feather.overlay` together, and `radiant_dongle_feather_quiet.uf2` applies
`quiet.conf` and drives no LED. `CONFIG_ANT_DONGLE_HEARTBEAT_LED=n` turns the
mono LED off; the other options are in
[`Kconfig.heartbeat_led`](apps/common/Kconfig.heartbeat_led).

**Comparison builds against sdk-ant** are not needed to build or ship. Nordic's
prebuilt `libant.a` is the A/B reference the gates in `tools/ab_gates.toml` are
phrased against. It is not built by CI and is in no released image
([ADR 0001](docs/decisions.md#adr-0001)). The build is
`.\scripts\build_all.ps1 -Backend sdk_ant -NcsVersion v3.2.4`, and it writes
nothing to `dist\`. Why it is pinned to v3.2.4 is in
[Stub build](docs/backends.md#stub-build).

### Release checklist

**Cutting the `v*` tag is what runs the firmware matrix and publishes the
artifacts** — nothing on `master` builds them. Dispatch
[`release.yml`](.github/workflows/release.yml) by hand and confirm it is green
*before* tagging.

[`scripts/build_all.ps1`](scripts/build_all.ps1) covers the first three checks
below in one step, with the same link-address and transport assertions as
`release.yml`. A few rows are built only by CI, and stub rows need
`-Backend stub`. Always rebuild `dist\` first: nothing warns when an artifact is
older than its source.

| Check | How |
|---|---|
| Builds clean | `scripts\build_all.ps1` exits 0 — every dongle target, all three transports |
| Linked where it is written | Asserted per target by `build_all.ps1`: `0x26000` Feather and Pro Micro, `0x1000` dongle, `0x0` nRF54 DKs |
| Right transport compiled | Asserted per target by `build_all.ps1`; the choice is defaulted from devicetree, so it can drift silently |
| UF2 loads | Copies to `FTHR840BOOT`; drive auto-ejects, board re-enumerates |
| DFU package loads | `scripts\package_dfu.ps1` exits 0; `nrfutil device program` writes the ZIP and the dongle re-enumerates |
| Correct identity | `Get-PnpDevice` shows `USB\VID_0FCF&PID_1009`, and the compatible IDs contain no `MS_COMP_WINUSB` |
| Driver binds | After installing libusb-win32, `DEVPKEY_Device_Service` reads `libusb0` and problem code is 0 |
| Protocol handshake | `tools/ant_probe.py` — reset → startup → capabilities → version |
| Radio live | `tools/ant_scan.py` hears broadcasts from a real ANT+ sensor |
| Full session | `tools/ant_session.py` — eight channels at once, ack and burst paths reach the radio |
| Consumer app | Zwift or TrainerRoad detects the dongle and pairs a sensor |

### CI

PRs and pushes to `master` run a cheap correctness gate. The firmware matrix
and every published artifact run only on `v*` tags and manual dispatch, so **most
board-specific build breaks are invisible until a tag or a manual run.**

| Lane | File | Runs on | Jobs |
|---|---|---|---|
| Fast | [`ci.yml`](.github/workflows/ci.yml) | PR, push to `master`, dispatch | `host-tests`, `ztest`, `generated-drift`, `readme-cap`, `import-smoke`, `upstream-zephyr`, `bike-light`, `equipment-lever`, `ch572` |
| Release | [`release.yml`](.github/workflows/release.yml) | `v*` tags, dispatch | The firmware matrix, then `verify-tag` and `publish` (tags only) |
| Links | [`linkcheck.yml`](.github/workflows/linkcheck.yml) | weekly, dispatch | external URLs, `archive/` budget |

**No job in either lane needs a secret**, including the one that publishes, so
a fork gets the whole release matrix. `ztest` is the only job that runs the C
tests on every change; the last four only build; [`docs/testing.md`](docs/testing.md) covers running it
yourself.

The release lane attaches these eight images to a `v*` release, and a software
bill of materials (`radiant_sbom.spdx.json`), each with its `.sha256`. Release
v1.3.0 has only the six `radiant_dongle` images: the two `radiant_matter` files
and the bill of materials start with 1.4.0.

| Artifact | Board |
|---|---|
| `radiant_dongle.uf2` | Adafruit Feather nRF52840 Express, RGB activity LED |
| `radiant_dongle_feather_quiet.uf2` | Adafruit Feather nRF52840 Express, no LED |
| `radiant_dongle_nrf52840dongle.zip` | Nordic nRF52840 Dongle (DFU package) |
| `radiant_dongle_promicro.uf2` | Pro Micro nRF52840, with a 32.768 kHz crystal |
| `radiant_dongle_promicro_synth.uf2` | Pro Micro nRF52840, clock synthesized for boards without one |
| `radiant_dongle_promicro_security.uf2` | Pro Micro nRF52840 with a crystal, plus RadiANT payload security (`security.conf`) |
| `radiant_matter_xiao_nrf54lm20a.hex` | Seeed XIAO nRF54LM20A as a Matter-over-Thread bridge: MCUboot and the signed image, for a first flash with `scripts/flash_xiao.ps1` |
| `radiant_matter_xiao_nrf54lm20a.ota` | The same image as a Matter OTA update, for a controller's OTA provider |

Four more are built to keep them compiling but are not uploaded:
`radiant_dongle_feather_usbd.uf2` (new USB stack), `radiant_dongle_nrf54l15dk.hex`
(UART, because the part has no USB), `radiant_dongle_nrf54lm20dk.hex` and
`radiant_dongle_xiao_nrf54lm20a.hex` (UART: the XIAO's USB port belongs to its
debugger, see [gotchas](docs/gotchas.md#xiao-nrf54lm20a)). Before
packaging, each entry asserts that `CONFIG_FLASH_LOAD_OFFSET` agrees with
Partition Manager's `app` address and that the expected transport was compiled.
A mismatched address builds without complaint and produces an image that
installs cleanly and never boots.

---

## Documentation

The reasoning, the measurements and the decisions live in [`docs/`](docs/).
This file only links to them, and CI keeps it under 450 lines.

| Document | What it covers |
|---|---|
| [Architecture](docs/architecture.md) | How the pieces fit together: a host command and a sensor sample traced through the code, the backends, identity and storage, the shipping images |
| [Gotchas](docs/gotchas.md) | The non-obvious constraints the code is shaped around. Read it before debugging anything |
| [Testing](docs/testing.md) | Every tool, the four verification tiers, and how to read a bench result |
| [Backends, transports and build targets](docs/backends.md) | The radio seam, the USB/UART transports, the per-board builds, the optional ANT features |
| [sdk-ant contract](docs/sdk-ant-contract.md) | The ~50 functions the bridge calls — the specification the rebuild must satisfy |
| [ANT serial protocol](docs/ant-serial-protocol.md) | Framing, the SYNC-in-checksum rule, the message tables, the capabilities reply decoded |
| [ANT radio link](docs/ant-radio-link.md) | The clean-room on-air reference, every fact carrying its provenance |
| [Device profiles](docs/device-profiles.md) | ANT+ page layouts, accumulators, common pages and rates, plus the RadiANT profile device types and `0x60` schema recipes |
| [Profile registry](docs/profile-registry.md) | Device types and pages claimed, and how a third party claims one |
| [RadiANT telemetry](docs/radiant-telemetry.md) | The generic telemetry envelope and its MQTT mapping |
| [RadiANT security](docs/radiant-security.md) | Threat model, the two independent payload switches, the identity rule and the limits. Compat mode is in [radiant-security-compat.md](docs/radiant-security-compat.md) and device provenance in [radiant-provenance-spec.md](docs/radiant-provenance-spec.md) |
| [Preservation](docs/preservation.md) | What `archive/` holds, and why each item is or is not redistributable |
| [Battery builds](docs/battery-builds.md) | The coin-cell preset for the power meter and heart-rate node: what it turns off, idle sleep and off-body standby, estimating current without a meter |
| [Light maker guide](docs/radiant-light-maker-guide.md) | For a small maker: from a certified radio module to a bike light you can sell, in seven steps, and what is not proven yet |
| [Third-party dependencies](docs/third-party.md) | What this project uses that it does not own, and the licence position of each |
| [Decisions](docs/decisions.md) | Every architecture decision record (ADR 0001 onward), with its status, its constraints on code and its evidence |

The full index is in [`docs/README.md`](docs/README.md).

---

## Licensing and identity

RadiANT is an open-source, clean-room implementation compatible with the
published ANT+ specifications. It is not an ANT+ certified product, and is not
licensed by, endorsed by or affiliated with Garmin or Dynastream. "ANT" and
"ANT+" are trademarks of Garmin, used here only to describe compatibility.
