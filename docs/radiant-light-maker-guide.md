# From a radio module to a bike light you can sell

Checked by: nothing — treat as narrative. The builds were run on 2026-12-26 with NCS v3.4.3.

For a small maker new to RadiANT. The example is a battery light used only on bicycles, with a bought radio module, a button,
an LED driver and no Bluetooth ([`apps/bike_light`](../apps/bike_light/README.md)). A bike computer that controls ANT+ lights
can switch and group it. United States first, [Europe](#europe) last. Rules read in the eCFR as of 2026-12-22.
This is engineering advice, not legal advice. You are responsible for your product.

**Not proven:** that a BLE module's grant covers RadiANT, which sends ANT frames in BLE's modulation
([the argument](radiant-link-review.md#how-strong-the-argument-is)); that the signal meets every radio limit (step 5); and
battery life. We have not measured the current when off, or run the light on a battery.

## 1. Choose the module and save its grant

Buy a certified *module*, not a bare chip: a 2.4 GHz transmitter
[must be certified](https://www.ecfr.gov/current/title-47/section-15.201) before it is sold. **The simplest light has an
Adafruit Feather nRF52840 Express inside**, which carries a Raytac MDBT50Q module; we have run the finished firmware on it.
A board of your own also needs a 32.768 kHz crystal, an SWD programmer, a bootloader or its own Zephyr board file, and
testing. This guide does not cover that.

From the [FCC's database](https://www.fcc.gov/oet/ea/fccid), save the grant, its notes, the test reports and the
integration manual. The MDBT50Q is `SH6MDBT50Q` ([unofficial copy](https://fccid.io/SH6MDBT50Q)). Check:

- it is a modular approval, and its notes allow your use, antenna and distance from the body;
- it covers 2457 MHz, the only frequency this light uses, at your power or more, tested in BLE's 1 Mbit/s mode.

Then **ask the module's maker in writing** whether the grant covers ANT frames in BLE's modulation. You may put your
own software in it only if that [does not affect the radio emissions](https://www.ecfr.gov/current/title-47/section-2.1043).
Any other change is for the grant's holder to make. [More on this check](radiant-home-emc-testing.md#check-the-radio-before-designing-the-board).

## 2. Build the light

On Windows, install [Git](https://git-scm.com/downloads/win), and
[nRF Connect SDK](https://docs.nordicsemi.com/bundle/ncs-latest/page/nrf/installation/install_ncs.html) v3.4.3 with its
toolchain in `C:\ncs`. In PowerShell:

```powershell
Set-ExecutionPolicy -Scope CurrentUser RemoteSigned   # once: Windows blocks scripts by default
git clone https://github.com/winedarksea/RadiANT.git C:\radiant
. C:\radiant\scripts\env.ps1
cd C:\ncs\v3.4.3
west build -p always -d C:/radiant/build/light -b adafruit_feather_nrf52840/nrf52840/uf2 `
    C:/radiant/apps/bike_light -- -DRADIANT_BACKEND=nrf `
    "-Dbike_light_EXTRA_CONF_FILE=light.conf;module.conf"
C:\radiant\scripts\flash_uf2.ps1 -Uf2Path C:\radiant\build\light\bike_light\zephyr\zephyr.uf2 -TimeoutSeconds 30
```

When the last command waits, double-tap RESET (three taps if the light is off). Ignore its
last lines about a `VID_0FCF` device: the light has no USB. The red LED is now the light, and the board's other
button controls it.

- **`module.conf`** keeps the radio to what a certified BLE module may send, and the build stops if another setting breaks that.
  It does **not** read your grant.
- **One build serves every light.** Each makes its ANT+ device number from its chip's ID and keeps it for good, also after an
  update. Two can still get the same number: in a batch of 100 the chance that some two do is 10 %. That matters only when both
  are in range, where a bike computer takes them for one light.
  [To choose the numbers yourself](../apps/bike_light/README.md#the-device-number), make one build for each light.
- **Manufacturer ID:** set `CONFIG_BIKE_LIGHT_MANUFACTURER_ID` to your own ANT+ ID if you have one, never to someone else's.
  Without one, leave it at 255 and say so in your light's documents. 255 means "development", so a bike computer may show no
  maker name.

## 3. Change the pins and the power

Put your changes in two files outside the repository. `C:\mylight\my_light.overlay` moves the pins:

```dts
/* Button from P1.08 (Feather pin 5) to ground. LED driver input on P0.07 (Feather pin 6). */
&button0 { gpios = <&gpio1 8 (GPIO_PULL_UP | GPIO_ACTIVE_LOW)>; };
&light_pwm_default { group1 { psels = <NRF_PSEL(PWM_OUT0, 0, 7)>; }; };
&light_pwm_sleep { group1 { psels = <NRF_PSEL(PWM_OUT0, 0, 7)>; }; };
```

`C:\mylight\my_light.conf` sets the rest:

```
# Transmit power: 3 is 0 dBm, 4 is +4 dBm (the most allowed). Not above the grant.
CONFIG_BIKE_LIGHT_TX_POWER_LEVEL=3
# What the button steps through: steady 100 %, steady 20 %, fast flash.
CONFIG_BIKE_LIGHT_BUTTON_MODES="1,5,7"
# Only if your board has no battery divider like the Feather's: CONFIG_BIKE_LIGHT_BATTERY=n
```

In the build command, replace the `EXTRA_CONF_FILE` line with these two:

```powershell
    "-Dbike_light_EXTRA_CONF_FILE=light.conf;module.conf;C:/mylight/my_light.conf" `
    "-Dbike_light_EXTRA_DTC_OVERLAY_FILE=C:/mylight/my_light.overlay"
```

The Feather's red LED then stays dark, as it should. Pin 6 gives a 1 kHz on/off signal for an LED driver; it cannot power
a bright LED. The driver, its power and the battery wiring are yours to design. We built this example but did not run it.

**Which modes to offer.** The button steps through steady 100, 60 and 20 %, glow + blink (62), airplane-style blink (63) and
fast flash (7) unless you set another list. A bike computer can pick any mode the light has. In your manual, suggest:

| When | Mode |
|---|---|
| Day | 7 fast flash, or 63 airplane-style blink to save battery |
| Night, alone | 62 glow + blink |
| Group ride | 5 steady 20 % ([what the Edge's Peloton setting sends](evidence/bench/2026-12-25-light-press.md)) |
| Two rear lights | one steady, one flashing |

Mode 63 is dark 90 % of the time, so it should not be the only light at night. Modes 5 and 62 need a light that dims. The glow
of mode 62 is 15 % of full, [a judgement](device-profiles.md#321-bike-lights-device-types-0x23-and-0x24), not a measured optimum: `LIGHT_DUTY_WEIGHT_LOW` in
[`light_duty.h`](../apps/bike_light/src/light_duty.h) sets it. It also dims any mode of your own that uses the low level.

**Flashing in step.** The light flashes in step with other riders' RadiANT lights. That
[kept three lights in step on one desk](evidence/bench/2026-12-29-rider-sync.md). It is on by default on the nRF boards and the CH572, and on a
PB-03F built without its console, as a product is; [beside the console](../radiant/port/phy62xx/README.md#group-sync-across-riders)
it does not fit there. It costs two more radio channels, and a receiver
that is on 1.1 s in every 20 s, which your battery pays for. To leave it out, add `CONFIG_RADIANT_LIGHT_GROUP_SYNC=n` to
`my_light.conf` (on a CH572 or PB-03F, `LIGHT_GROUP_SYNC=0` in `LIGHT_DEFINES`). The light then keeps in step with
the lights of its own network only.

## 4. Check the finished light

Use the final enclosure, battery, cable and firmware.

- **Button:** each press gives the next mode. A 2 s hold turns it off, and the next press brings back the last mode.
- **With a bike computer:** it finds the light, changes its mode, and keeps it for a whole ride, with the LED off and at full
  power. A noisy LED driver shortens the radio's range.
- **Battery:** run time, current when off, heat at full brightness, and charging.
- **Emissions:** compare it on and off [at home](radiant-home-emc-testing.md#home-measurements-that-are-worth-keeping). This finds
  problems; it does not prove compliance.

## 5. Go or no-go: the radio

The rules do not name this step; we recommend it. Before you sell, have **the module maker's written yes**, and **a lab's pass
on the finished light** for the 6 dB bandwidth ([at least 500 kHz](https://www.ecfr.gov/current/title-47/section-15.247)) and the
[restricted bands](https://www.ecfr.gov/current/title-47/section-15.205). [Our bench](evidence/bench/2026-12-25-spectrum.md)
could judge neither. At +4 dBm the second harmonic could be close to its limit.

**If the answer is no, or a test fails, do not sell on the module's grant.** Change the light or the module and check again, or
get your own certification.

## 6. Choose your route for the other electronics

The module's grant covers only the radio. For the rest there are two routes:

| Route | When | What you do |
|---|---|---|
| **Exemption**, [§15.103(a)](https://www.ecfr.gov/current/title-47/section-15.103) | Used *exclusively* in a "transportation vehicle". We think a light sold only for bicycles fits, but **found no FCC ruling that says so** ([our reasoning](radiant-fcc-exemptions.md#the-vehicle-exemption-for-bicycles)). A second use, such as camping or a USB data link, can end it | Write down why it applies, and keep it with your packaging and manual text. No emissions test or declaration for these electronics. It must still cause no harmful interference |
| **Supplier's Declaration of Conformity** (SDoC), [§2.906](https://www.ecfr.gov/current/title-47/section-2.906) | Any other light, or if you want no doubt | Have it tested against [§15.109](https://www.ecfr.gov/current/title-47/section-15.109), and [§15.107](https://www.ecfr.gov/current/title-47/section-15.107) if it charges from the mains or USB. Unless you know this testing, use a test house. Nothing is filed unless the FCC asks |

- **Charging from the mains, even through a USB adapter, may end the exemption for the whole light.** We recommend the SDoC
  route for a light that charges this way, unless [the FCC tells you](https://apps.fcc.gov/kdb/) that the exemption holds
  ([why](radiant-fcc-exemptions.md#charging)).
- **The SDoC test site** needs no accreditation, but must not be owned, controlled or directed by a
  [prohibited entity](https://www.ecfr.gov/current/title-47/section-2.902). It needs a written description and, for radiated
  tests, a validated site ([§2.948](https://www.ecfr.gov/current/title-47/section-2.948)).
- **Check who made your parts, on either route.** [§2.903](https://www.ecfr.gov/current/title-47/section-2.903) bars equipment on
  the FCC's Covered List and products with a radio module from that list inside. Since 13 October 2026 it also bars a product with
  a chip or other digital part made by a listed company, if the product would be barred had that company made all of it.
- **Do not advertise or sell the light** before [this is finished](https://www.ecfr.gov/current/title-47/section-2.803).

## 7. Label it, sign, and keep records

**Both routes.** Outside: "Contains FCC ID: *the module's ID*", unless the module's own label can be seen
([§15.212](https://www.ecfr.gov/current/title-47/section-15.212)), and the two-condition statement of
[§15.19(a)(3)](https://www.ecfr.gov/current/title-47/section-15.19); (a)(5) is for lights too small for it.
In the manual: the [§15.21](https://www.ecfr.gov/current/title-47/section-15.21) warning about modifications, and what the
module's integration manual asks for. Do not use the ANT+ logo or call the light ANT+ certified: RadiANT is only ANT+
*compatible*, with [no licence or endorsement from Garmin](../README.md#licensing-and-identity).

**SDoC only:**

1. A responsible party **in the United States** takes it on: the maker, the importer, or a retailer that agrees to
   ([§2.909](https://www.ecfr.gov/current/title-47/section-2.909)).
2. The tester and that party sign the test report. The party also signs that the light is not made by a company on the Covered
   List ([§2.938(b)](https://www.ecfr.gov/current/title-47/section-2.938); a statement about the test lab will be added, no date yet).
3. Each light comes with the [§2.1077](https://www.ecfr.gov/current/title-47/section-2.1077) statement: the product, that it
   complies, and the responsible party's name, address and phone or web contact.
4. The manual has the Class B notice of [§15.105(b)](https://www.ecfr.gov/current/title-47/section-15.105).

**Keep a folder for each hardware and firmware version:** the grant, integration manual and module maker's answer; drawings,
parts list, the two `my_light` files, Git commit, firmware file and any device numbers you set; what you check on every unit, step 4's
results and lab reports; and your exemption reasoning, or everything in §2.938 until two years after you stop selling the light.
If you later change the board, driver, enclosure, antenna or radio settings, check again before you sell it.

## Europe

A US grant does not count in the EU, and neither does the exemption.

- **Radio Equipment Directive.** You declare the whole product. For the radio you can do that alone only if you apply the harmonised
  standard in full; otherwise you need a notified body ([the EU route](radiant-home-emc-testing.md#eu-internal-production-control)).
- **Cyber Resilience Act.** Since 11 September 2026 you must
  [report exploited vulnerabilities and severe incidents](eu/vulnerability-handling.md#reporting-to-authorities-article-14), also
  for lights already sold. The rest applies from 11 December 2027. [`docs/eu/`](eu/README.md) has forms and a bike light risk assessment.

**Flash rate.** The UK allows a flashing cycle lamp if it gives 60 to 240 equal flashes a minute
([guidance](https://www.gov.uk/government/publications/pedal-cycles-lighting/pedal-cycles-lighting) on the Road Vehicles Lighting
Regulations 1989, as amended). Modes 6, 62 and 63 flash 60 times a minute, and mode 7 120 times. The guidance has more
conditions than the rate; this project has not checked a light against them.

**Flashing.** Some markets forbid a flashing light on a bicycle. One example is Germany:
[StVZO §67](https://www.gesetze-im-internet.de/stvzo_2012/__67.html) says flashing headlights and tail lights are not permitted.
For such a market add this line to `my_light.conf` (on a CH572 or PB-03F, `LIGHT_STEADY_ONLY=1` in `LIGHT_DEFINES`):

```
CONFIG_BIKE_LIGHT_STEADY_ONLY=y
```

The light then offers no flash mode and no Beacon mode, and neither a bike computer nor the button can select a flashing
mode. A brake still shows, as a steady light. A controller should send off with mode 0 or a mode the light has: a command with any other mode is ignored, off included. Leave flash modes (6, 7, 62, 63) out of `CONFIG_BIKE_LIGHT_BUTTON_MODES`, or the
build stops. The option governs this light only. Another light in the network that has flash modes can still be told to flash
through it, because a main light passes a bike computer's commands on. Custom modes that you add in code are not checked, so
give them no pattern that flashes. The option is not an approval: §67 also requires lights of an approved type, which this does not give. Check
the rules of each market you sell in; we checked no other.

**If your product has Bluetooth**, unlike this light, give it a pairing button. A new phone should be able to pair only for a
short time after the button is held. The button decides who can pair, not who can connect: an app that never pairs
can still control a product that does not require encryption. Our CH572 trainer accepts new phones at any time only because its
development kit has no button to use; [its build option for a product](../radiant/port/ch572/README.md#bluetooth-beside-radiant)
names the pins of the button and its light.

**Not covered here:** battery safety and transport, rules on a light's brightness and beam, patents, and other countries.
