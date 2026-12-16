# Open and private RadiANT fitness sensors in the EU

Checked by: nothing — treat as narrative.

Product design review, 2026-12-16, against `333246fd`. These proposals leave
[ADR 0006](decisions.md#adr-0006), [ADR 0008](decisions.md#adr-0008) and
[ADR 0030](decisions.md#adr-0030) intact. A manufacturer must assess its
finished product, intended use and software versions. This review cannot
establish conformity or rights to third-party technology or brands.

**Keep open reception universal. Make open transmission a deliberate choice
on an EU heart-rate strap.** Give the rider a physical way to choose it once,
recognise it later and turn it off without a phone. A rider using only an
older head unit should never have to create an account or manage a key.
A rider choosing privacy should never discover that a battery change put
their heart rate back on the public channel.

## What the rider gets

| Choice | Who can read the measurements | What a receiver can conclude |
|---|---|---|
| Open ANT+ | Any compatible listener in range | Standard profile data. Device matching alone gives no cryptographic assurance. |
| Open with optional RadiANT attestation | Same audience | Tier I checks possession of a group key at intervals. Tier II also covers groups of messages. Neither hides the readings. |
| Private RadiANT | Enrolled keyholders | One encrypted broadcast. A verified reading can come from any holder of the group secret. A legacy display loses the sensor. |

A strap sends once regardless of audience size. A head unit tracks several
sources concurrently with bounded state per source. Private reception adds
a key and freshness state per source. Enrolment is occasional. There is no
per-display session, acknowledgement or recipient list in the measurement
path. Keep the [existing profile timings and reverse channel](radiant-link-review.md#compatibility-in-both-directions)
in open mode, including HR on RF 57. Leave receiving other people's legacy
sensors independent of the local transmit setting.

**Proposed first use.** Start the wearable with public readings off. The
library still defaults to open broadcast. Allow local setup and a direct
choice of open mode without keys. For example, mark a button gesture and
distinct LED patterns on the strap and quick-start card. Explain the choice
before activation and on the receiver where possible.

> Open ANT+ lets nearby receivers read and record your heart rate, beat
> timing and sensor ID. They may recognise this strap on later rides.
> Choose Open for older displays. Turning it off stops public sharing.

Remember an explicit choice across normal sleeps and battery changes, show
it on wake and give a clear way to change it. A factory reset returns to
setup. Test whether users can do this with a legacy display alone. For an
open-only model, document why that disclosure is necessary and what limits
it. Get that configuration assessed separately.

[Garmin's HRM 600 manual](https://www8.garmin.com/manuals/webhelp/GUID-B0181685-1501-4D08-AA9E-759D07CF5FB6/EN-GB/GUID-F3038D0B-4C93-4D16-A964-4247C2338F4D.html)
shows a button and distinct indications for open and secure connections.
That is a useful usability precedent. It provides no regulatory exemption.
[Garmin's program notice](https://developer.garmin.com/ant-program/downloads/)
confirms the end of ANT+ membership, certification and associated engineering
support on 30 June 2025. It does not establish patent expiry or EU law as the
cause, or settle licensing for a new implementation.

## What to put in the EU assessment

**Radio Equipment Directive (RED).** From 1 August 2025 through 10 December
2027, assess [Delegated Regulation 2022/30, Articles 1–2](https://eur-lex.europa.eu/eli/reg_del/2022/30/oj/eng)
with the [amended start date](https://eur-lex.europa.eu/eli/reg_del/2023/2444/oj/eng)
and [repeal and transition](https://eur-lex.europa.eu/eli/reg_del/2026/339/oj/eng).
Surveillance of units placed on the market in that period continues.

- For Article 3(3)(e), treat a worn strap capable of processing linkable
  heart-rate readings as likely in scope even offline. The test includes
  personal data and specified traffic or location data. It does not require
  biometric identification. Check exclusions such as regulated medical devices.
- For 3(3)(d), trace whether the equipment itself can communicate over the
  internet, directly or through another device. Document what a phone or
  gateway actually relays. Assess an offline crank sensor, handlebar display,
  watch and USB receiver separately. Record the intended uses of each.
- Map (e) to EN 18031-2:2024 and (d), where applicable, to EN 18031-1:2024.
  Read the [Official Journal restrictions](https://eur-lex.europa.eu/eli/dec_impl/2025/138/oj/eng)
  alongside the standards. The password notice concerns specific clauses
  allowing users to skip passwords. It offers no general rule for open radio.
  The cited instruments give neither a general exemption for warnings nor
  a blanket requirement to encrypt every frame. Document which information
  may be public, why, who controls disclosure and how the rest is protected.
- Check coverage with an assessor before freezing the product. Under
  [RED Articles 16–17 and Annex V](https://eur-lex.europa.eu/eli/dir/2014/53/oj/eng),
  missing, unused or partly applied harmonised standards for the relevant
  Article 3(3) requirements call for a notified body via Annex III
  (EU-type examination followed by conformity to type) or IV (full quality
  assurance). Record any limitation on presumption of conformity.

**Personal data.** Under the [GDPR, recitals 26 and 35 and Articles 4, 9, 25 and 32](https://eur-lex.europa.eu/eli/reg/2016/679/oj/eng),
consider reasonably likely identification using a device number, repeated
sightings, account or event roster. Transmission counts as processing.
Assess separately whether readings reveal health status and whether specific
processing enables unique biometric identification. A fitness label settles
neither. Identify who determines purposes and means for the app, cloud or
event service. Where applicable, document lawful basis, any Article 9
condition, minimisation, access by default, retention and security. The
rider's switch alone cannot settle downstream processing.

The [laser example](https://dsiac.dtic.mil/articles/dod-builds-jetson-laser-vibrometry-system-to-id-remote-subjects-by-heartbeat/)
and [radar study](https://pubmed.ncbi.nlm.nih.gov/40919325/) concern sensing
cardiac motion and identifying people. A radio listener gets decoded beat
timing alongside an identifier and can collect many sources at once.
The relevant comparison is the additional exposure created by the product.
A stable random device number still allows correlation.

**Cyber Resilience Act (CRA).** [Regulation 2024/2847, Articles 2, 7, 13–14, 32, 69 and 71 and Annexes I and III](https://eur-lex.europa.eu/eli/reg/2024/2847/oj/eng)
covers many commercial products with direct or indirect data connections.
Article 14 reporting for actively exploited vulnerabilities and severe
security incidents has applied since **11 September 2026**, including to
earlier in-scope products. General application starts **11 December 2027**.
For new products, design for secure defaults, access control, confidentiality
and integrity of relevant data, updates and vulnerability handling. Annex I
is risk-based and includes data beyond personal data.

Check **important product, class I, item 19** early. The
[implementing description](https://eur-lex.europa.eu/eli/reg_impl/2025/2392/oj/eng)
includes wearables regularly sensing and further processing health-relevant
metrics, including fitness trackers. Compare a strap's core functionality to
that description. For a class I device, budget for third-party assessment
under Article 32(2) when the qualifying standards, specifications or
certification routes do not fully cover the requirements. Open-source
components alone do not exempt a commercial device.

## Can the existing encryption support this?

**Keep the group broadcast design. Treat the current settings as building
blocks.** The [v1 design](radiant-security.md) separates AES-128-CTR and
CMAC keys, authenticates ciphertext and provides a slot counter, epoch
reservation and authenticated schema. Those choices fit passive fan-out.
For a private product, require both `X_CONF` and `X_AUTH`. CTR alone permits
undetected changes. Pin the expected protections, minimum tag strength and
schema at the receiver. Reject weaker configurations and treat lost sync as
a gap. Never substitute a public sensor with a matching device number.

### What still needs to be built

1. **Enforce the choice on both radios.** [Layer C, sections 11.5–11.6](radiant-security-compat.md#115-layer-c--the-private-mode-switch)
   is library-only. The default policy is `never`. Temporary private sessions
   can revert to open, and a failed [entry callback](../radiant/src/profiles/radiant_profile_private.c)
   can leave the state in COMPAT. The `always` policy boots privately but
   cannot be toggled by button. Prototype a persistent product setting above
   this API. On a private request, gate clear output first, flush pending
   public packets, then start protected output. If keys, storage or channel
   setup fail, stay silent and signal the fault. A timeout or reset must
   never grant permission to go public. Require a fresh local action to
   return from private to open. Prefer silent switching when limiting
   correlation matters. Announcements explicitly associate the two identities.
2. **Audit identifiers and secondary copies.** [The HR sample](../apps/hrm_ble/src/main.c)
   populates page `0x02` with the upper serial bits, uses the lower bits as
   the device number and supplies the serial to page `0x51`. Masking page 81
   alone misses the first path. Check operating time, requested pages and
   running dynamics too. Use omissions or sentinels only where the profile
   allows. For native pages follow [ADR 0006](decisions.md#adr-0006).
   [BLE setup](../apps/hrm_ble/src/hrm_ble.c) passes the serial to Device
   Information and can suffix the advertised name with the device number.
   The [Heart Rate Service](../radiant/src/ble/radiant_ble_hrs.c) allows
   subscription without an encryption permission. In private mode restrict
   notifications to authorised encrypted peers or disable them, including
   for existing subscribers. Check reconnection, bridges and exported logs.
   Promise measurement confidentiality only. Timing and descriptors remain visible.
3. **Make enrolment work across brands.** Use a unique random secret per
   sensor, protected out-of-band provisioning and closed radio enrolment in
   the first reference build. Publish a vendor-independent import format,
   test vectors and an offline transfer path for a second display. A covered
   QR code or NFC transfer needs physical access controls. Anyone copying a
   permanent root can read old and new traffic under it. A one-time setup
   credential with authenticated key delivery would need its own design.
   A button limits the enrolment window. It cannot authenticate the peer in
   [the six-frame X25519 exchange](radiant-security-compat.md#117-layer-d--adding-a-receiver-to-an-existing-network).
4. **Separate listeners from owners.** A group member can forge readings
   and derive any command key under the same root. Keep changing privacy,
   adding members, configuration and actuation outside that authority.
   Use local controls or separately authorised, replay-protected commands
   ([dual-radio design, section 4](radiant-dual-radio.md#4-security-model-default)).
   To remove a lost receiver, replace the root and re-enrol the rest. An
   epoch change alone cannot revoke it. Provide owner transfer and erase.
   Race evidence needs [independent provenance](radiant-provenance-spec.md).
5. **Prove restart safety.** Exercise the [epoch reservations and join rules](radiant-security.md)
   through battery loss during a write, same-slot retries, 16-bit wrap,
   receiver restart, stale recordings and long gaps. Require unique key/nonce
   pairs for distinct plaintexts, durable sender state and a trusted receiver
   freshness reference. Reject uncertain state or rekey after rollback.
   A valid old tag alone cannot establish that a reading is current.

### Measure verified freshness

The ordinary receive path delivers data before verification. Use
`DROP_UNVER` where the product promises verified outputs, including any
downstream automation. Do not feed provisional readings into control.
The following estimates use [security sections 3.2 and 7.5](radiant-security.md#75-what-a-spread-mac-costs-in-numbers)
and continuous secured slots at 4 Hz. Each window needs the following
window's tag bytes. With independent 5% packet loss, the fraction of sent
samples delivered verified is `0.95^(2W)`.

| Window W | Tag | Delay to verdict without loss | Verified at 5% loss |
|---|---|---|---|
| 2 | 16 bits | 0.50–0.75 s | 81.5% |
| 4 | 32 bits | 1.00–1.75 s | 66.3% |
| 8 | 64 bits | 2.00–3.75 s | 44.0% |

The default 16-bit tag gives a random guess a 1 in 65,536 chance per
attempt. [NIST SP 800-38B, Appendix A](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-38b.pdf)
calls for careful analysis below 64 bits. Count attempts across receivers
sharing a key. Assess the 48-bit descriptor tag and any shorter setup or
command tags separately. Choosing W=8 strengthens one check while leaving
a long delay and a final window that cannot verify when transmission ends.

Note users care more about battery life, connection ease, and data quality than encryption. Most users are not expecting a determined attack to collect their data (indeed, most users openly share all their data on Strava, so really, they see it as open). 16 bit is likely fine, but we can assess.

**Next experiment for private HR.** Compare W=8 with a self-contained
[AES-CCM](https://www.rfc-editor.org/info/rfc3610/) record over two native
frames. Two eight-byte payloads could budget two bytes each for framing
and sequence, four bytes total for bpm, beat count and event time, and
eight bytes for the tag. This omits previous-beat time. Check missed beats
and interval fidelity separately. This is a size estimate with no wire
allocation. A prototype needs a unique full nonce per record, authenticated
source, schema, epoch, sequence and fragment context, a replay check and
bounded reassembly. Specify recovery of the full sequence after gaps before
adopting a short on-air counter.

At four frames per second that gives **two snapshots per second**, 250 ms
from first fragment to second and `0.95² = 90.25%` complete records under
the same idealised loss. These percentages have different denominators.
At equal frame rate that is about 1.81 complete snapshots/s versus 1.76
verified samples/s in delayed groups for W=8. Repeat at equal sample rate
(eight frames/s for the pair), include descriptor slots and burst losses,
and compare charge, age of the newest verified beat and longest gap.
Leave the public HR profile unchanged.

## Post-quantum priorities

Keep [ADR 0030](decisions.md#adr-0030). The exposure depends on which key
the system uses and how long the information matters.

- **Live telemetry.** Keep symmetric protection on the broadcast. A securely
  transferred random root avoids an on-air public-key exchange. Revisit
  symmetric key sizes with the security target and hardware budget. Large
  public-key operations on each beat do nothing for public copies, weak tags
  or loss of a receiver.
- **Enrolment.** A recorded X25519 exchange wrapping the group root creates
  a future decryption risk for everything retained under it. For long-lived
  secrets, prototype authenticated hybrid key establishment off the sample
  path. Bind identities, suite choice and transcript, enforce a minimum
  version and test downgrade refusal. [ML-KEM](https://csrc.nist.gov/pubs/fips/203/final)
  establishes a secret. Peer authentication still needs a trusted credential.
- **Race and update trust.** Inventory signing roots and update verification
  first. Rehearse root replacement and mixed fleets. For race provenance
  follow the ADR's root and batch priorities and test a future
  [signature suite](https://csrc.nist.gov/pubs/fips/204/final) separately.
  The [provenance session](radiant-provenance-spec.md) still uses P-256
  ECDH independently of certificate suite. Changing signatures alone leaves
  that exchange classical.

The [test images](evidence/adr/0030.md) measured ML-DSA-44 signing at about
124 ms deterministic on nRF54L15 and a 2,420-byte signature. The combined
PQ test build added 24,720 bytes of RAM, much of it key slots. Production
still uses P-256 and ANT large-object carriage is incomplete. A defensible
claim today is **versioned provenance suites and PQ experiments on two
microcontrollers**. There is no deployed PQ link or demonstrated lead over
BLE. The [Bluetooth Heart Rate Service](https://www.bluetooth.com/wp-content/uploads/Files/Specification/HTML/HRS_v1.0/out/en/index-en.html)
does not itself require encryption, and Bluetooth also supports
[encrypted advertising](https://www.bluetooth.com/wp-content/uploads/2023/02/2301_5.4_Tech_Overview_FINAL.pdf).
Compare actual products and modes.

## Evidence a manufacturer can reuse

Publish versioned configurations, reproducible tests and results with the
[link bench plan](radiant-link-review.md#bench-plan-and-decision-criteria).
For each model and firmware revision, retain the following with the assessment.

| Question | Evidence and acceptance check |
|---|---|
| Can a rider use old equipment? | Stock strap to RadiANT and open RadiANT strap to stock display. Record setup steps, discovery time, standby recovery, profile fidelity and battery charge. |
| Does private mean private across the product? | Simultaneous ANT and BLE captures plus bridge output during first use, switching, failed transitions, timeout, reset and update. No public readings after privacy takes effect. No clear fallback. Record remaining identifiers. |
| Can multiple vendors interoperate? | Two independently implemented receivers, late joins, multiple active sensors, a lost display and a fresh root. Verify surviving receivers after re-enrolment, rejection of the old key and no extra transmissions per passive listener. |
| What does protection cost? | Same hardware, placement and workload with security off, open attestation, private W=8 and the two-frame prototype. Report charge per hour and per fresh verified sample, RAM, flash, P95/P99 age, outages and setup time. Separate scheduler denials from RF loss. |
| Can the product be supported? | Model-specific data-flow diagram, risk decisions, applicable standard clauses and deviations, user instructions, component inventory, update and rollback tests, support period, vulnerability contact and reporting procedure. Include independent protocol review before making security claims. |
