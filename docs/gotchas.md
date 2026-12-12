# Gotchas worth knowing

Checked by: nothing — treat as narrative.

Each entry keeps its specifics, because each one cost real time to find and
the value is in the detail. Add new entries at the end. Superseded wording is
in [evidence/gotchas/history.md](evidence/gotchas/history.md).

---

These are the non-obvious constraints the code is shaped around. Each one cost
real time to find, and several look like a generic "USB doesn't work" failure
from the outside.

- **`west build` needs its cwd inside the workspace.** It is an extension
  command discovered through the workspace manifest, so `-s`/`-d`/`-z` pointing
  elsewhere is not enough — `Push-Location` into the NCS topdir first.
- **Quote `-D` arguments.** PowerShell splits `-DEXTRA_CONF_FILE=stub.conf` at
  the dot and CMake receives two mangled arguments. Always
  `"-DEXTRA_CONF_FILE=stub.conf"`.
- **Don't use `west flash`.** The `uf2` runner fails with
  `ValueError: uf2 doesn't support --dev-id option`. Use `scripts/flash_uf2.ps1`.
- **PowerShell 5.1 reads `.ps1` as ANSI** unless the file has a BOM, so the
  scripts here are deliberately ASCII-only. A stray em-dash is a parse error.
- **Windows caches USB descriptor verdicts, permanently.** The result of its
  first MS OS descriptor query is stored under
  `HKLM\SYSTEM\CurrentControlSet\Control\usbflags\0fcf1009<bcdDevice>`, and per
  Microsoft's documentation a failed first query is *never retried* — so one bad
  build poisons the VID/PID and every later correct build looks equally broken.
  Between iterations either bump `CONFIG_ANT_DONGLE_BCD_DEVICE` (no elevation
  needed) or run `scripts/reset_usb_cache.ps1` from an elevated shell.
- **Endpoint descriptors must say `AUTO_EP_IN`/`AUTO_EP_OUT`, not `0x81`/`0x01`.**
  `usb_fix_descriptor()` pairs each endpoint descriptor with its
  `usb_ep_cfg_data` entry by matching `bEndpointAddress` against `ep_addr`, and
  only then rewrites both with the address it allocates. Writing the final
  ANTUSB-2 addresses straight into the descriptor matches nothing, so
  `usb_get_device_descriptor()` returns NULL and `usb_enable()` fails with -1
  before anything reaches the bus. Allocation starts at endpoint 1 in each
  direction, so `AUTO_EP_*` still yields 0x01 and 0x81.
- **Partition Manager decides the link address, not `zephyr,code-partition`.**
  sdk-ant is an NCS module, so sysbuild turns Partition Manager on, and left
  alone it hands the whole 1 MB to `app` at `0x0`. `CONFIG_FLASH_LOAD_OFFSET`
  stays at `0x26000` from the devicetree, and that is what the UF2 converter
  stamps into the file — so the image is linked for `0x0`, written to
  `0x26000`, and boots into whatever the vector table happens to point at. It
  never enumerates and looks exactly like a USB fault.
  [`pm_static_nrf52840_uf2_sdv6.yml`](../apps/dongle/pm_static_nrf52840_uf2_sdv6.yml)
  restates the board's layout in the form PM reads; `sysbuild.cmake` selects it
  by board. Check `build/<d>/partitions.yml` says `app: address: 0x26000`, or
  that `zephyr.hex` opens with an extended-address record rather than
  `:10000000`.
- **Reserving a region Partition Manager already knows about moves your app
  instead of protecting it.** Adding a new board means writing a static map, and
  the obvious first draft reserves the regions the bootloader owns. But PM may
  already define one of them — on the nRF52840 Dongle, `nrf5_mbr`
  (`nrf/subsys/partition_manager/pm.yml.nrf5_mbr`), added whenever
  `CONFIG_BOARD_HAS_NRF5_BOOTLOADER` is set and placed `{after: [start]}`. A
  static entry covering the same bytes wins the address, PM slides its own copy
  along to sit after it, and `app` gets pushed a page further than
  `CONFIG_FLASH_LOAD_OFFSET` says. There is no warning; a static partition being
  honoured is exactly what you asked for. `app` cannot be pinned against this,
  since it is the one that absorbs whatever space the others leave. The fix is
  to delete a partition, not add one. Check `build/<d>/partitions.yml` and
  `.config` agree on the app address.
- **The USB driver's work queue needs more than its 1 KB default.** The nrfx
  driver dispatches `SET_CONFIGURATION` on its own work queue, and the
  `ant_status_cb()` → `arm_rx()` → `usb_transfer()` chain runs there. At the
  default it overflows the moment the host configures the device; the fatal
  error halts everything at once, so the board goes dark on the bus, the LED
  stops and nothing more is logged. See the stack sizes in `prj.conf`.
- **"The LED stopped" takes longer to establish than a 1 Hz blink would.** The
  heartbeat is a 30 ms flash every 4 s, and with the activity mode on (the
  default) the gap moves with the traffic. Watch for at least five seconds
  before calling a board dead — a two-second dark stretch is the healthy idle
  state, not a symptom. See `apps/common/Kconfig.heartbeat_led`; the previous
  1 Hz square wave is `_ON_MS=500` / `_OFF_MS=500` / `_ACTIVITY=n`, which is
  what `apps/dongle_ti/ti_bringup.conf` sets and why.
- **`MESG_SYSTEM_RESET` resets the ANT stack, not the MCU.** Every host library
  opens the device, resets it, then keeps using the same handle. Rebooting
  makes that handle stale and the next transfer fails with a pipe error — at
  the exact point every session begins.
- **UF2 cannot chip-erase.** It only rewrites `0x26000`–`0xEC000`, so anything
  outside that window survives a reflash.
- **The frame checksum covers the `0xA4` SYNC byte, and a test suite cannot tell
  you otherwise.** The parser seeded `running_xor = 0` instead of the SYNC byte
  it had just consumed, so every checksum it computed was off by exactly `0xA4`
  and every frame a real host sent was dropped without a word. Nothing else
  looked wrong: the dongle enumerated, bound its driver, and Zwift listed it as
  present - it simply never executed a single command, so it never replied,
  Zwift timed out after five seconds and fell into its stop path, writing 70,000
  identical `Stopping ANT search` lines and showing no ANT+ sensors at all. It
  hid for as long as it did because `ant_probe.py` made the *same* mistake in
  `frame()`. Firmware and tools agreed perfectly with each other and with
  nothing else in the world, so the whole suite passed - probe, scan, all eight
  channels, real sensors, ack and burst. Every green test was two wrong
  implementations shaking hands. If you change the framing on one side, change
  it on the other in the same commit, and check the result against an
  implementation neither of you wrote: `ANT_DLL.dll` exports
  `ANT_SetDebugLogDirectory`, and the `Device0.txt` it writes gives you Garmin's
  own `Tx`/`Rx` bytes to XOR by hand.
- **A host gives up on one unanswered message, and says nothing useful about
  which.** Zwift calls `ANT_SetTransmitPower`, the device-wide `0x47`, while
  setting a search up, and an `INVALID_MESSAGE` reply to it stalls the search
  as surely as a framing error does. The bridge answers both the device-wide
  `0x47` and the per-channel `0x60`. What the host
  actually calls is discoverable without guessing: `ANT_DLL.dll` is loaded by
  name, so the ANT functions Zwift resolves are plain strings in `ZwiftApp.exe`
  (`ANT_SetTransmitPower`, `ANT_OpenRxScanMode`, `ANT_EnableLED`, ...).
- **Capabilities are the stack's, coverage is the bridge's, and nothing checks
  they agree.** `ant_capabilities_get()` reports what the ANT stack can do,
  which is a superset of the serial messages `dispatch()` implements - the
  advertisement is what tells a host the feature is safe to use. Two bits
  already carry their weight: scan mode and LED are both reported off, which is
  why Zwift never sends `0x5B`/`0x68` even though it has the calls. Anything
  advertised *and* unimplemented is a trap of the kind above.
- **A USB 3.0 port can deafen the dongle by 10-20 dB, and it looks exactly like
  a flat sensor battery.** USB 3.0 SuperSpeed signalling puts broadband noise
  right across 2.4 GHz, and a dongle plugged directly into such a port - or into
  a hub sitting next to one - sits in it. The receiver is not broken and the
  sensor is not broken; the noise floor has come up under both, and every
  symptom is "it stopped pairing". A USB 2.0 port, or six inches of extension
  cable, is often the entire fix.

  It is measurable without any equipment. A `core` build logs a `noise rf=...
  floor=... busy=...` line once a minute, sampled from receive windows that
  heard nothing, which is exactly the population whose level IS the noise floor.
  **The number to compare is `floor`**, the 10th percentile; `busy` is the 90th
  and says how bursty the band is rather than how deaf the receiver is. Read it
  over the log VCOM - **which needs DTR asserted** - or with
  `scripts/read_flash_log.ps1`.

  The comparison is the measurement, not the absolute value: note the floor in
  one port, move the dongle, wait a minute, note it again. A quiet bench sits
  near the part's stated floor; a bad port moves it visibly and immediately.
- **Under `-Backend core -RadiantBackend nrf`, read the first build error, not
  the cascade.** A board with no `chosen { radiant,radio-timer }` overlay and no
  usable default TIMER (its family's default is enabled by someone else, or the
  part lacks it) dies in one of `radiant_radio_nrf.c`'s timer `#error` guards;
  what follows is a wall of `DT_..._undeclared` plus unrelated
  `log_msg.h`/`cbprintf_internal.h` errors that look like a broken toolchain
  and are neither.
- **The ORDER endpoints are declared in is protocol, and the whole bench was
  blind to it.** A host has two ways to pick the pipes out of an interface: by
  address (test bit 7 of `bEndpointAddress`) or by position (`endpoints[0]` is
  IN, `endpoints[1]` is OUT). Everything in `tools/` takes the first route -
  `ant_probe.py` hardcodes `EP_OUT = 0x01` / `EP_IN = 0x81` and every other tool
  imports those - and so does `openant`, which matches on
  `usb.util.endpoint_direction`. So no tool here could see the descriptor order
  at all. node `ant-plus`, which most third-party ANT applications are built on,
  takes the second (`inEp = iface.endpoints[0]; outEp = iface.endpoints[1]`), as
  does Android's `UsbInterface.getEndpoint(0)` idiom. That library works against
  retail sticks, which is the evidence that a real ANT USB-m declares IN first.
  Declared OUT first, a positional host writes its commands into the IN pipe
  and polls the OUT pipe: it enumerates, claims the interface, and then reads
  nothing, forever. **That is indistinguishable from a dead dongle from the
  outside**, and it is what an ANT stick looks like on Android when the ANT+
  USB service grants permission and then surfaces no sensors. The order is IN,
  then OUT, in both transports -
  `usb_ant_class.c`'s `struct usb_ant_descriptor` (the legacy stack walks the
  struct in memory order) and `usb_ant_class_next.c`'s `ant_fs_desc[]` /
  `ant_hs_desc[]` (USBD walks the pointer arrays; its struct order is only
  storage). Addresses are unaffected: `usb_validate_ep_cfg_data()` pairs
  descriptor to `usb_ep_cfg_data` by value, not position, and the two directions
  draw from separate pools, so `AUTO_EP_*` still lands on 0x01/0x81.
  `tools/ant_ep_order.py` runs both idioms against one device and reports a
  split verdict, which reproduces the Android symptom on the Windows bench with
  no phone involved.

- **An ELF hash is the wrong instrument for "did this change any shipping
  board", and it will accuse you of a regression you did not commit.** Adding
  the nRF5340 network-core branch to `radiant/src/radiant_radio_nrf.c` was
  meant to be unreachable on nRF52840 and nRF54L15. Hashing `zephyr.elf`
  before and after said **DIFFERS on both**. It was not a regression: the edit
  added ~60 lines of comment near the top of the file, every `__LINE__` below
  it moved, and the DWARF line tables moved with them. The machine code was
  untouched - `arm-zephyr-eabi-size` reported identical text/data/bss
  (83344/1098/54565) and a full `objdump -d` diff came back with **zero**
  differing instructions, the only differing lines being the filename header
  objdump prints itself. **Hash `zephyr.hex` or `zephyr.bin` instead**: those
  are the loadable image with no debug metadata in them, they were byte-identical
  on both families, and they are what actually reaches the board. Check
  reproducibility first, though - rebuild one arm into the *same* build
  directory and confirm the hash repeats, because the build directory path
  itself lands in the image on some configurations, so an A/B across two
  different `-d` paths can differ for that reason alone.

- **The nRF5340 DK is a full ANT+ endpoint on the network core.**
  `RADIANT_BACKEND_NRF`'s `depends on` admits `SOC_COMPATIBLE_NRF53X`; the
  endpoint layer is gated on `DPPIC_PRESENT`, fast ramp-up on
  `RADIO_MODECNF0_RU_Msk` and the PHY on `RADIO_MODE_MODE_Nrf_1Mbit`, all MDK
  feature tests satisfied on this core, so only the per-series timing constants
  have an nRF53 branch. The catch is the split: **RADIO is a `cpunet` peripheral
  and USB device is a `cpuapp` peripheral**, so one image cannot hold both, and
  the two board files say which half you are getting -
  `nrf5340dk_nrf5340_cpuapp.conf` is USB with no radio,
  `nrf5340dk_nrf5340_cpunet.conf` is radio with ANT serial on a UART. The cpunet
  image needs `apps/dongle/nrf5340_appcore` programmed beside it or it runs
  perfectly and prints nowhere: clearing `RESET.NETWORK.FORCEOFF` and granting
  uart0's pins via `PIN_CNF[n].MCUSEL` are both application-core-only jobs.
  **And it transmits up to 8 dB weaker** than an nRF52840 - this core's RADIO
  has no positive TXPOWER setting at all - so a loss figure from it is not
  comparable with a Feather's.
- <a id="mpsl-session-count"></a>**An MPSL timeslot session count one short fails the first flash write, not
  the radio.** MPSL flash sync takes its timeslot session from the same pool as
  the radio gate. With `CONFIG_MPSL_TIMESLOT_SESSION_COUNT` one short, the
  gate's sessions open fine and the first settings or NVS write fails
  `-ENOMEM`, which reads as a storage bug. The booking gate
  (`CONFIG_RADIANT_GATE_MPSL_D2`, [ADR 0021](decisions.md#adr-0021)) needs one
  session more than the single-session gate; `radiant_radio_nrf_gate_mpsl.c`
  `BUILD_ASSERT`s it.
- <a id="mpsl-assert-69-108"></a>**MPSL ASSERT 69:108 can be our own RADIO interrupt, taken late.** A RADIO
  END latched just as a timeslot closes is taken after MPSL owns the radio
  again, and MPSL asserts. Every high-priority `ACTION_END` path clears the
  RADIO vector's pending bit when the timeslot took the radio; a new path out of
  a timeslot has to do the same. Evidence:
  `archive/benchmarks/2026-11-15-assert-69108/`.
- <a id="grtc-capture-stale"></a>**A GRTC CAPTURE taken while the CPU sleeps returns a stale SYSCOUNTER** on
  nRF54L. The low-power timebase anchors the radio TIMER only on LF compare
  events for that reason ([backends.md](backends.md#low-power-timebase-and-the-power-proxy),
  [spike B1](evidence/spike-lp-clock-results.md)).
- <a id="xiao-nrf54lm20a"></a>**The Seeed XIAO nRF54LM20A cannot be a USB dongle.** The nRF54LM20A's
  own USB is not wired to the connector. The USB-C port belongs to a SAMD11
  that runs a CMSIS-DAP debugger plus a CDC bridge (`2886:0068`, rev 0x0100).
  So the board runs the UART transport only: `uart20` at 57600 through the
  SAMD11's CDC port (build_all row `xiao`, not a release row). The gate for
  replacing the SAMD11 firmware (2026-12-12 desk research) failed: there is no
  USB-only update path. Every published recovery needs an SWD probe on the
  `SWDIO2`/`SWCLK2` back pads (Seeed forum "How to unbrick a dead XIAO
  nRF54L15/LM20A"; github darkfader/xiao-nrf54l15-samd11-fix), and Seeed
  publishes no stock image. The candidate board for an nRF54LM20 Zwift stick is
  Nordic's nRF54LM20 Dongle, which has native USB and is in NCS v3.4.0. Other
  traps on this board:
  - The SAMD11 CDC sends nothing until the host asserts **DTR**.
    `run_ztest_hw.ps1 -Board xiao_nrf54lm20a/...` sets it by default.
  - The toolchain has no OpenOCD, and pyOCD has no nRF54LM20A target.
    `scripts/flash_xiao.py` writes RRAM through the AHB-AP (RRAMC `CONFIG`
    0x101, `READY` at +0x400, not the event at +0x104). It must open with
    pyOCD's `nrf54l` target: AP0's ROM table BASE reads "not present", and the
    generic target finds no core.
  - The factory demo is APPROTECT-locked (CTRL-AP readback impossible; the AHB-AP
    `CSW` DeviceEn bit is the lock flag, not CTRL-AP offset 0x0C).
    `flash_xiao.py recover` erases it.
  - The RGB LED is three PWM channels on `pwm20` (P1.22 red, P1.24 green,
    P1.23 blue, active low), not a strip. `led0` is the blue pin, so an RGB
    build has to delete the `led0` alias or the heartbeat fights the PWM.
  - A devicetree child with no `status` counts as enabled even when its parent
    bus is disabled. The board's nPM1300 hangs off a disabled `gpio-i2c`, and
    `mfd_npm13xx` still compiled and failed to link until each child got
    `status = "disabled"`.
