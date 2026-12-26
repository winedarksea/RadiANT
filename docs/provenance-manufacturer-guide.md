# Device provenance: a manufacturer's guide

What a manufacturer does to ship a power device (trainer, power meter) or a
treadmill with device provenance (verified race power), Milestone 1. The
normative text is [`radiant-provenance-spec.md`](radiant-provenance-spec.md) section 12;
the decision record is [ADR 0026](decisions.md#adr-0026);
the trust side (registry, roots, revocation, the policy file) is
[`provenance-registry.md`](provenance-registry.md). What a race platform does
with the result is [`provenance-platform-note.md`](provenance-platform-note.md).

**Everything this repository builds is development grade.** The demo root's
private key is published, nothing enables APPROTECT, secure boot or a debug
lock, and the example devices are simulators that sign vouch bit 0
("simulated source"), so a competition-mode verifier refuses their sessions.
This guide says what changes for a real product; it does not make a
repository image a production one.

Values marked **provisional** are Kconfig defaults or verifier policy values
that the phase C bench settles; none is a wire field.

## 1. What the device does, in one paragraph

The device holds a P-256 key generated on the device at its first boot, and a
120-byte certificate the manufacturer signs for that key. A remote verifier
(a race server) reaches it through the rider's untrusted relay. The device
signs statements of what it measured (energy in joules, or distance in
centimetres, plus the measurement settings), opens MACed sessions that send a
checkpoint every T seconds (16 s by default), and signs a close at the
finish. With no verifier present it transmits exactly what it transmits with
provenance compiled out: no extra page, no extra wake-up (12.1.8, 12.3.11,
12.3.12).

## 2. Which images have it

| Image | Provenance | Serving channel | Notes |
|---|---|---|---|
| `apps/trainer` | **on by default** | `0x0B` (FE-C stays byte-identical) | `no_provenance.conf` turns it off; `instrument.conf` keeps it off |
| `apps/power_meter` | **on by default** | `0x0B` | `no_provenance.conf` turns it off |
| `apps/smart_trainer` | **on by default**, every preset, BLE included | FE-C slot 3 | `no_provenance.conf` turns it off; provenance needs the simulated source until a product driver supplies its policy (section 4) |
| `apps/treadmill` | opt-in, `provision.conf` | FE-C slot 3 | FE-C only: SDM is refused with provenance (R149); BLE allowed |

All of these fit on nRF54L15 and nRF52840. Section 6 gives the costs.

## 3. Provisioning, one step at the factory

1. **First boot.** The device generates its key and increments its boot
   counter before any channel opens (no flash write ever happens under an
   open channel, 12.1.8). It has no certificate yet: it is **unprovisioned**,
   serves no provenance, and transmits exactly as a provenance-off build.
2. **Read the key** on the factory console (the shell on the DK's first VCOM
   in the examples):

   ```
   uart:~$ provenance pubkey
   ```

   It prints the 33-byte compressed device public key.
3. **Issue the certificate** from your production records of (serial, device
   public key), with your batch key. The certificate's equipment type is the
   device's class (1 trainer, 2 power meter, 3 treadmill) and its
   permitted-profile set names the device types it may serve on (bit 0
   `0x0B`, bit 1 `0x11`). For development only,
   `tools/ant_provenance_provision.py issue --device-pub <hex> --serial N
   --equipment 1 --profiles 0x03` issues one under the published demo batch.
4. **Write it:**

   ```
   uart:~$ prov cert <240 hex digits>
   ```

   (`prov` is `provenance` under a short name, so the line fits the 256-byte
   shell buffer.) The device checks the certificate against its own key
   first, refusing a malformed one or another device's with every channel
   still running; then it closes every channel, writes the record, and
   reboots.
5. **Check:** `provenance status` reports `active`. At every boot the device
   checks that the stored certificate's key equals its device key; "certificate
   present, key absent" and a mismatch disable provenance (reported on the
   console), and the device again behaves on air exactly as with provenance
   compiled out.

`provenance counters` and `provenance settings` show the core's counters and
the settings record in effect, for the production test.

## 4. The measurement source and vouch policy a product driver supplies

The examples sign fixed metadata for a simulator. A product replaces that with
its own, through `struct prov_glue_cfg` (`apps/common/prov_glue.h`) and the
change hooks. `apps/smart_trainer` refuses to build provenance with anything
but the simulated source (`SMART_TRAINER_SOURCE_SIMULATED`) until you do this,
because a custom source has no metadata the code could sign honestly.

- **Class and source** (12.1.4): class 1 trainer with source 1 (internal,
  measured), 2 (internal, modelled) or 8 (external meter relayed); class 2
  power meter with sources 3 to 7 (crank, pedal, hub); class 3 treadmill with
  9 (belt measured) or 10 (modelled from the motor command). A source outside
  its class's row is malformed. Set `source_fixed` when nothing at run time can
  change it.
- **Reported kind** (12.1.4, R104/R153): a fixed configuration value at boot,
  never toggled by a control mode. A trainer that in any mode can report its
  setpoint in place of a measurement signs kind 2 at all times; one that
  measures power in every mode, ERG included
  ([how](smart-trainer-reference-design.md#2a-holding-a-target-power)), signs
  kind 0. A treadmill follows its source:
  source 10 signs kind 2, source 9 kind 0.
- **Vouch.** A device that physically measures sets no vouch floor; bit 0
  ("simulated source") is for simulators only, and a simulator's floor can
  never be cleared (R107). Bit 1 marks a source neither measured by the device
  nor declared relayed. Raise the recoverable bits when their condition holds:
  bit 2 `dev_norm` outside your limit, bit 3 a calibration result out of
  range, bit 4 a sensor fault that can clear.
- **Settings** (12.1.5): left and right gains (unity 10000), crank length in
  the Bicycle Power profile's unit, per-field status (factory default,
  user-adjusted, unavailable), calibration state, calibration age, `dev_norm`
  and its movement threshold. Unavailable is a sentinel, never zero.
- **The nominal update period `U`** (12.1.8): the longest interval between
  measurement updates while measuring; at most 2 s on an event-driven meter.
- **Energy** (12.1.8): one accumulator, credited at each measurement update
  with `P x dt` over the measured interval (never a nominal constant), feeding
  both the signed stream and the legacy profile accumulators.
- **Changes go through the hooks**, so the latch and the epoch follow them:
  `prov_glue_change()` for a settings, vouch or source change (a change to how
  the device derives its reported power counts, even when no field changes,
  R105), `prov_glue_calibrate()` for a triggered calibration (with whether it
  came over the air; over-the-air requests within 10 s of the last
  calibration are answered from the stored result), `prov_glue_dev_norm()` for
  each `dev_norm` sample.
- **Firmware id** (12.1.5, R108): version from your product record, a variant
  from the central registry (`RADIANT_PROFILE_PROV_VARIANT_*`; add yours
  there), and `CONFIG_PROV_GLUE_BUILD_ID`.
- **Sibling** (12.1.5): the device's other channel, only if it is `0x0B` or
  `0x11` and differs from the serving channel's type.

Nothing that alters signed state may be reachable from a shell in a shipping
image: the examples' `provenance set`, `cal` and `devnorm` commands exist only
under `CONFIG_PROV_GLUE_SHELL_TEST_HOOKS`, which defaults to n and must never be
set in a shipping configuration.

## 5. Shells refused in a provenance image

A shell that can write memory or reach the key's storage defeats the vouch
floor and the key (R107, R152). Every provenance image in this repository:

- sets `CONFIG_DEVMEM_SHELL=n` (it writes any address), and turns
  `DATE_SHELL`, `DEVICE_SHELL` and `KERNEL_SHELL` off unless the image needs
  one and says why;
- **refuses at build time** the flash, flash map, settings and file system
  shells, which read (and the flash shell writes) the storage that holds the
  device key;
- keeps the factory console (`provenance pubkey`, `prov cert`) with the log
  routed through the shell, colours off, a 256-byte command buffer and a
  3072-byte shell stack.

`release.yml` asserts these in every provenance row. A product that ships
with no console at all needs another provisioning path; this repository
provides only the shell.

## 6. Cost of default-on

Flash is text + data and RAM is data + bss from `size`, measured against the
same preset with `no_provenance.conf` (NCS v3.4.0). Nothing changes on air
without a verifier; the bench (phase C, step 4c) confirms the page rate and
loss on air.

| Image | nRF54L15 flash / RAM | nRF52840 flash / RAM | Ceiling |
|---|---|---|---|
| `apps/smart_trainer`, ANT-only | +71,032 B / +13,081 B (+71 KB / +13 KB) | +72,212 B / +14,954 B | release.yml, +5 % |
| `apps/smart_trainer`, `dual.conf` (FE-C + FTMS) | +56,360 B / +13,429 B (about +57 KB / +13 to 14 KB) | +57,848 B / +13,757 B | release.yml, +5 % |
| `apps/trainer` | about +52 KB / +10 KB | inside its ceiling | gated: 54,168 / 10,112 B (nRF54L15), 54,952 / 9,216 B (nRF52840) |
| `apps/power_meter` | +62,036 B / +17,362 B | +60,304 B / +16,316 B | reported, no ceiling |
| `apps/treadmill`, `dual.conf;provision.conf` | +55,392 B / +13,036 B | +56,856 B / +13,236 B | opt-in, no ceiling |

The power meter's figure is against the meter with no `radiant_sec` and no
settings backend at all, so it includes both. The dual presets cost less
flash because BLE already links PSA and SHA-256.
The treadmill delta also drops SDM, so it is slightly under provenance's own
cost.

## 7. Key store sizing with BLE

Provenance and BLE SMP share the PSA key store. Provenance needs four slots.
Zephyr's generic PSA core default is 16 (it takes precedence over
nrf_security's 32), and a BLE build keeps all of it:

- `CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT` defaults to **20 with `BT_SMP`** (the
  generic 16 plus provenance's 4) and to 4 without BLE;
- the build refuses provenance with `BT_SMP` and fewer than 20 slots;
- SMP itself holds one or two transient keys at its peak (its P-256 key pair
  and an AES-CMAC key), so the 16 are a margin, not an SMP requirement; bonds
  are kept in settings, outside PSA's transient slots.

The sizing is from the code. Pairing and a provenance session together have
not yet run on hardware (no BT host in native_sim): phase C step 4b-BLE bonds
phones over FTMS during a provenance session, pairs a second phone, and loops
pairing. **[PLACEHOLDER: 4b-BLE result, phase C.]**

## 8. What a manufacturer still owns

- A production root and batch keys, published through the registry
  ([`provenance-registry.md`](provenance-registry.md)), and a revocation list.
- Key protection: a device key that can be extracted makes every statement
  worthless (12.6). This repository enables no read-out protection.
- A real measurement source, its calibration, and the policy of section 4.
- The radio regression gate for any serving channel or topology not listed
  in ADR 0026, before a T below 16 s is offered.
