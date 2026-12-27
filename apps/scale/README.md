# ANT+ scale simulator

## Optional Bluetooth Weight Scale Service

The optional BLE build adds the SIG Weight Scale Service (WSS, `0x181D`) and
the Device Information Service alongside ANT+, on the shared RadiANT BLE layer
(`radiant_ble_wss`, advertising lifecycle, connection policy, DIS from
`CONFIG_RADIANT_PRODUCT_*`). It advertises `0x181D` with appearance 3200
(Generic Weight Scale) every second; the Feature characteristic reports the
configured weight resolution and no optional fields, and each completed
stable reading is sent once to each bonded, subscribed central as an encrypted
Weight Measurement indication
(`0x2A9D`) in SI units. The field's wire unit is 0.005 kg; the Feature value
reflects the configured scale resolution (0.1 kg by default). The reading is
unchanged by BLE; an indication is sent only when a bonded/encrypted central
has enabled indications, and a reading without a time stamp is held for five
minutes for a late subscriber.

**An idle scale does not advertise.** It advertises while it is awake, while a
pairing window is open, and until the held reading expires, so a phone that
connects within five minutes of the weigh-in still gets it. Then it stops until
the next weigh-in, or until `scale pair`, and a phone cannot find it in between.
The Weight Scale Profile (section 5.1) allows this: a scale may stop advertising
when nobody connects, and starts again when it has new data. A collector that is
still connected keeps its link and gets the next reading over it. The current
saved, and how long phones take to reconnect, have not been measured.

Build with the optional overlay:

```text
west build -b nrf54l15dk/nrf54l15/cpuapp -s <repo>/apps/scale --no-sysbuild -- -DEXTRA_CONF_FILE=ble.conf
```

New bonds are accepted only inside a pairing window: two minutes after
power-on, or after `scale pair` on the shell (`CONFIG_RADIANT_BLE_PAIRING_WINDOW`
in `ble.conf`; two bonds, the least recently used replaced). Bonds and CCCD
state persist in settings. Multi-central operation has not been characterized.

The encoders (`radiant_ble_wss_encode.c`, and the encoder-only Body Composition
record behind `CONFIG_RADIANT_BLE_BCS`) are tested on native_sim by
`apps/scale/tests/wss`.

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
unloads the platform; a completed reading keeps broadcasting and stays
signable, with its stable duration ended at the step-off (stepping off before
a reading completed broadcasts "measurement failed"). `scale stable no` makes
the reading unstable. `scale zero` records a zero or a loaded tare, depending
on the load. `scale calibrate factory|manual|automatic` records a calibration
and advances the settings epoch. A zero or a calibration ends the held
reading. Calibration lives in RAM, so after a reboot the age is unavailable
and a verifier refuses the reading until the scale is calibrated again.

`tools/ant_scale_bench.py` runs the relay and the race server against the
scale on the air (see its docstring).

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
statement while the scale is awake. [Weigh-in and W/kg receipts](../../docs/radiant-provenance-spec.md#1246-weigh-in-and-wkg-receipts)
