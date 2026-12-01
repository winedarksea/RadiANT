# ANT+ scale simulator

The simulator broadcasts the ANT+ Weight Scale profile on device type `0x77`
at 4 Hz. Its default device number is 4250. Provenance is enabled in the
default build. The simulator marks its statements with the simulated-source
vouch bit so a verifier can authenticate the device and reading during a bench
test without accepting the reading for competition.

Build for the nRF54L15 DK from the Zephyr workspace using the repository's
absolute path in place of `<repo>`.

```text
west build -b nrf54l15dk/nrf54l15/cpuapp -s <repo>/apps/scale --no-sysbuild
```

For a legacy-only build, append `-- -DCONFIG_RADIANT_SEC_PROVENANCE=n`.

On the device shell, `scale` reports the simulator state. Set the load in
kilograms, step on, and start the two-second stability check. `scale step off`
unloads the platform. `scale stable no` makes the reading unstable. `scale zero`
records a zero or a loaded tare, depending on the load. `scale calibrate
manual` records a settings change and advances the calibration epoch.

```text
scale load=75.00
scale step on
scale stable yes
```

To provision a bench certificate, read the device's compressed public key
with `prov pubkey`. Issue a demo class-4 certificate using the host tool and
paste its `device_shell` command into the scale's shell.

```text
python tools/ant_provenance_provision.py issue --device-pub <public-key> --serial 4250 --equipment 4 --profiles 0x04
```

Open the relay channel with `--chan 0x77:4250:5`. The relay exchanges an
empty display profile with the scale and forwards provenance frames to the
race server. The race server can fetch the certificate and a nonce-bound
statement while the scale is awake. [Weigh-in and W/kg receipts](../../docs/radiant-security.md#1246-weigh-in-and-wkg-receipts)
