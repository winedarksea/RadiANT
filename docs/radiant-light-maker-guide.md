# From a radio module to a bike light you can sell

Checked by: nothing — treat as narrative. The builds were run on 2026-12-26 with NCS v3.4.3.

For a small maker who is new to RadiANT. The example is a battery bike light, used only on bicycles, with a
bought radio module, a button, an LED driver and no Bluetooth. A bike computer that controls ANT+ lights can switch it
and group it with others. The firmware is [`apps/bike_light`](../apps/bike_light/README.md).

United States first; [Europe](#europe) is at the end. The rules were read in the eCFR as of 2026-12-22.
This is engineering advice, not legal advice. You are responsible for your product.

## What is not proven

- **The radio's 6 dB bandwidth.** A module approved as a digital transmitter under
  [§15.247(a)(2)](https://www.ecfr.gov/current/title-47/section-15.247) needs at least 500 kHz. Our simulation gives
  670 kHz, but our analyser failed its own check ([bench record](evidence/bench/2026-12-25-spectrum.md)). A lab must measure it.
- **The restricted bands**, where [§15.205](https://www.ecfr.gov/current/title-47/section-15.205) and
  [§15.209](https://www.ecfr.gov/current/title-47/section-15.209) set absolute limits. We could only compare with BLE. A lab must measure them.
- **That a BLE module's grant covers RadiANT.** We send ANT frames with BLE's modulation, and found no FCC text on
  a different protocol on a certified module ([the argument](radiant-link-review.md#how-strong-the-argument-is)).
- **Battery life.** Current when off has not been measured, nor has the light run on a battery on the bench.

## 1. Choose the module and save its grant

Buy a certified *module*, not a bare chip: a 2.4 GHz transmitter
[must be certified](https://www.ecfr.gov/current/title-47/section-15.201) before it is sold. We have run the finished light
on the Adafruit Feather nRF52840, which carries a Raytac MDBT50Q. Start there. Your own board also needs a 32.768 kHz crystal.

From the [FCC's database](https://www.fcc.gov/oet/ea/fccid), save the grant, its notes, the test reports and the
integration manual. The MDBT50Q is `SH6MDBT50Q` ([unofficial copy](https://fccid.io/SH6MDBT50Q)). Check:

- it is a modular approval, and its notes allow your use, antenna and distance from the body;
- it covers 2457 MHz, the only frequency this light uses;
- its tested power is at least yours, and it was tested in BLE's 1 Mbit/s mode.

Then **ask the module's maker in writing** whether the grant covers your firmware: ANT frames in BLE's modulation. Software
changes need no filing only if they [do not affect the radio emissions](https://www.ecfr.gov/current/title-47/section-2.1043).
Keep the answer. [More on this check](radiant-home-emc-testing.md#check-the-radio-before-designing-the-board).

## 2. Build the light

Install nRF Connect SDK v3.4.3 in `C:\ncs` and clone this repository, here to `C:\radiant`. In PowerShell:

```powershell
. C:\radiant\scripts\env.ps1
cd C:\ncs\v3.4.3
west build -p always -d C:/radiant/build/light -b adafruit_feather_nrf52840/nrf52840/uf2 `
    C:/radiant/apps/bike_light -- -DRADIANT_BACKEND=nrf `
    -DCONFIG_BIKE_LIGHT_DEVICE_NUMBER=41001 `
    "-Dbike_light_EXTRA_CONF_FILE=light.conf;module.conf"
C:\radiant\scripts\flash_uf2.ps1 -Uf2Path C:\radiant\build\light\bike_light\zephyr\zephyr.uf2 -TimeoutSeconds 30
```

Double-tap RESET on the Feather when the last command waits for it. `light.conf` makes it a product: button, dimming, off,
no debug console. `module.conf` sets the radio to what a certified BLE module may send, and the build stops if
another setting breaks that. **It does not read your grant.**

**Give every light its own device number** (1 to 65535). It is built in, so each light needs its own build.

## 3. Change the pins and the power

Put your changes in two files outside the repository, here in `C:\mylight`. `my_light.overlay` moves the pins:

```dts
/* Button on P1.08, pressed = low. LED driver input on P0.07. */
&button0 {
	gpios = <&gpio1 8 (GPIO_PULL_UP | GPIO_ACTIVE_LOW)>;
};
&light_pwm_default {
	group1 { psels = <NRF_PSEL(PWM_OUT0, 0, 7)>; };
};
&light_pwm_sleep {
	group1 { psels = <NRF_PSEL(PWM_OUT0, 0, 7)>; };
};
```

`my_light.conf` sets the rest:

```
# Transmit power: 3 is 0 dBm, 4 is +4 dBm (the most allowed). Not above the grant.
CONFIG_BIKE_LIGHT_TX_POWER_LEVEL=3
# What the button steps through: steady 100 %, steady 20 %, fast flash.
CONFIG_BIKE_LIGHT_BUTTON_MODES="1,5,7"
# Only if your board has no battery divider like the Feather's.
CONFIG_BIKE_LIGHT_BATTERY=n
```

In the build command, replace the last line with these two:

```powershell
    "-Dbike_light_EXTRA_CONF_FILE=light.conf;module.conf;C:/mylight/my_light.conf" `
    "-Dbike_light_EXTRA_DTC_OVERLAY_FILE=C:/mylight/my_light.overlay"
```

The LED pin gives a 1 kHz on/off signal for your LED driver; it cannot power a bright LED itself. A board without the Feather's
bootloader needs its own Zephyr board file.

## 4. Check the finished light

Use the final enclosure, battery, cable and firmware.

- **Button:** each press gives the next mode. A 2 s hold turns it off, and the next press brings back the last mode.
- **With a bike computer:** it finds the light, changes its mode, and keeps it for a whole ride.
- **Radio range** with the LED off and at full power. A noisy LED driver shortens it.
- **Battery:** run time, current when off, heat at full brightness, and charging. Measure these yourself.
- **Emissions:** compare the light on and off [at home](radiant-home-emc-testing.md#home-measurements-that-are-worth-keeping).
  This finds problems; it does not prove compliance. The bandwidth and the restricted bands need a lab.

On our bench the button, off and wake worked on Nordic's nRF52 DK with a test build (the same light plus a console), and
off and wake worked on the Feather with the finished build, on USB power
([record](evidence/bench/2026-12-25-light-press.md)). The changed pins above were only built, not run.

## 5. Choose your route for the other electronics

The module's grant covers only the radio. For the rest of the light there are two routes.

| Route | When | What you do |
|---|---|---|
| **Exemption**, [§15.103(a)](https://www.ecfr.gov/current/title-47/section-15.103) | The light is used *exclusively* in a "transportation vehicle". We think a light sold only for bicycles fits, but **found no FCC ruling that says so** ([our reasoning](radiant-fcc-exemptions.md#the-vehicle-exemption-for-bicycles)) | Write down why it applies, and keep it with your packaging and manual text. A second use, such as a camping light or a USB data link, can end the exemption. No emissions test or declaration for these electronics. It must still cause no harmful interference |
| **Supplier's Declaration of Conformity** (SDoC), [§2.906](https://www.ecfr.gov/current/title-47/section-2.906) | Any other light, or if you want no doubt | Measure it, or have it measured, [as the rules require](radiant-home-emc-testing.md#us-measurements-and-records). No accredited lab is needed, and nothing is filed unless the FCC asks |

Ask the FCC through its [Knowledge Database](https://apps.fcc.gov/kdb/) if you are unsure. Neither route is open to equipment made by a
company on the FCC's Covered List. Do not advertise or sell the light
[before this is finished](https://www.ecfr.gov/current/title-47/section-2.803);
there are [a few exceptions](radiant-home-emc-testing.md#what-can-go-to-a-customer-before-release).

## 6. Keep records

One folder for each hardware and firmware version:

- the grant, integration manual and the module maker's answer;
- drawings, parts list, the two `my_light` files, the Git commit, the firmware file and each light's device number;
- what you check on every unit, the results of step 4, and lab reports;
- your exemption reasoning, or for an SDoC everything in [§2.938](https://www.ecfr.gov/current/title-47/section-2.938),
  kept for at least two years after you stop selling the light.

## 7. Label it, and sign the declaration

**Both routes.** Outside: "Contains FCC ID: *the module's ID*", unless the module's own label can be seen
([§15.212](https://www.ecfr.gov/current/title-47/section-15.212)), and the two-condition statement of
[§15.19(a)(3)](https://www.ecfr.gov/current/title-47/section-15.19), which also says what to do if the light is too small.
In the manual: the [§15.21](https://www.ecfr.gov/current/title-47/section-15.21) warning about modifications, and
whatever the module's integration manual asks for.

**SDoC only:**

1. A responsible party **in the United States** takes it on: the maker, the importer, or a retailer that agrees to
   ([§2.909](https://www.ecfr.gov/current/title-47/section-2.909)).
2. The tester and that party sign the test report. The party also signs a statement that the light is not made by a
   company on the FCC's Covered List. Both are in §2.938(b).
3. Each light comes with the compliance statement of [§2.1077](https://www.ecfr.gov/current/title-47/section-2.1077): the
   product, that it complies, and the responsible party's name, address and phone or web contact.
4. The manual has the Class B notice of [§15.105(b)](https://www.ecfr.gov/current/title-47/section-15.105).

If you later change the board, driver, enclosure, antenna or radio settings, check again before you sell it.

## Europe

A US grant does not count in the EU, and neither does the exemption. You declare the whole product under the Radio
Equipment Directive: see [the EU route](radiant-home-emc-testing.md#eu-internal-production-control). The forms in
[`docs/eu/`](eu/README.md) are for a second law, the Cyber Resilience Act, most of which
applies from 11 December 2027. They include a bike light risk assessment.

**Not covered here:** battery safety and transport, rules on a light's brightness and beam, patents, and other countries.
