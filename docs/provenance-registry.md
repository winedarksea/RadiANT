# Provenance issuer registry, policy file and trust fixtures

Checked by: `scripts/check_provenance_registry.py` (CI `host-tests`),
`tools/test_ant_provenance_trust.py`, and
`python tools/ant_provenance_fixtures.py --check` (CI `generated-drift`).

This page covers the trust side of device provenance
([`radiant-provenance-spec.md`](radiant-provenance-spec.md) section 12): who may issue
certificates, how a verifier decides which issuers it trusts, and how
revocation works. The rules are 12.1.3 (chain), 12.1.12 (revocation,
rollover, re-key) and 12.2.9 (trust, identity and modes). This page
describes the file formats and tools that carry them out. Where it disagrees
with section 12, section 12 is normative.

## Who owns what

| Owner | Responsibility |
|---|---|
| RadiANT | Publishes the demo root (private key included) and the fixtures. Pins the demo root in the verifier as permanently test-only. Specifies the revocation format and keeps host copies of lists here. |
| Manufacturer | Publishes its roots, batch certificates and signed, versioned revocation lists through a PR against [`registry/provenance/`](../registry/provenance/). |
| Platform or league | Pins approved roots in its **policy file**, handles root compromise by unpinning, applies revocations and withdrawals, and decides what stale revocation data means. |

**A merged registry PR publishes an issuer. It grants no race eligibility.**
Competition mode takes no trust from the registry. It still loads batch
certificates and revocation lists from it. Both are root-signed, so the
registry only carries them; it cannot vouch for them.

## The registry: `registry/provenance/`

There is one JSON file per ANT manufacturer id, named `NNNNN-slug.json`
(the id in five digits). [`schema.json`](../registry/provenance/schema.json)
is its JSON Schema, and the checker enforces the same key sets.

```json
{
  "schema": "radiant-provenance-registry/1",
  "manufacturer_id": 255,
  "manufacturer": "RadiANT development",
  "development_only": true,
  "note": "...",
  "roots": [{"key": "<33-byte compressed hex>", "key_id": "<8-byte hex>",
             "not_before": 1767225600, "not_after": 4102444800,
             "alg": "p256 (optional)",
             "rollover": "<115-byte hex, optional>", "note": "..."}],
  "batches": [{"cert": "<120-byte batch certificate hex>",
               "alg": "p256 (optional)", "note": "..."}],
  "revocations": [{"list": "<signed revocation list hex>", "note": "..."}]
}
```

All hex is lower case and all times are unix seconds. Validity periods are
inclusive at both ends, with `not_before < not_after`. Unknown and duplicate keys are refused, so a typo
fails the check instead of being silently ignored.

**What the checker enforces**, on top of structure:

- `manufacturer_id` matches the file name, and each id has one file.
- Every root key is a valid compressed P-256 point, `key_id` is
  `SHA-256(key)[0..7]`, and no key is listed twice.
- `alg`, where present on a root or batch, is `"p256"`: the signature suite
  ([spec 12.1.3](radiant-provenance-spec.md#1213-certificate-and-batch-certificate),
  ADR 0030). An entry without it is `"p256"`. This registry and the
  production verifier accept no other value. Experimental suites
  (`0xF0`–`0xFE`) appear only in a test registry read by a test verifier,
  never here.
- `development_only` is true for manufacturer 255 (ANT's development id) and
  for no other. That entry publishes the RadiANT demo root, and no other
  entry lists it or any other published development key as a root or as a
  batch key.
- Revocation-list sequence numbers do not repeat under one signer. A
  different root of the same manufacturer may repeat a sequence: that is
  how a successor re-signs the earlier lists after a rotation. The
  successor's list must carry every entry of the outgoing root's list with
  that sequence (it may add more); one with fewer entries is refused. The
  direction comes from the entry's rollovers (directly or through a chain
  of them), never from the order of the lists in the file. Two roots that
  sign the same sequence with no rollover between them, or with rollovers
  both ways, must carry exactly the same entries.
- Every error names its rule in brackets (`[rollover]`, `[batch]`, ...).
- A `rollover` on a root decodes, names this manufacturer, names an outgoing
  root of this manufacturer, hands over to the root that carries it with the
  same validity period, and verifies under the outgoing root and
  `label_rollover`.
- Every batch certificate decodes with no reserved value, names this
  manufacturer, and verifies under one of its roots and `label_batch`.
- Every revocation list decodes in full (one malformed entry fails the
  file), names this manufacturer, and verifies under one of its roots and
  `label_revoke`.

**Root rollover.** A planned rotation adds the successor root with a
`rollover` object signed by the outgoing root. This lets a platform verify
the handover before it re-pins (`ant_provenance_verify.py rollover`). The
handover does not pin anything by itself. A compromised root's handover
cannot be trusted, so the platform re-pins out of band.

## The RadiANT demo root (fixture 1)

| | |
|---|---|
| Public key | `024b4d5e716ee75fdb4f025a9c3cb82868aa4e358a3f4b715e4f35108eb4bab956` |
| Key id | `10610083b1d39969` |
| Fingerprint (SHA-256 of the compressed key) | `10610083b1d39969073e0e844c09201b2e82fb65624c2d5506c49491c0b1276e` |
| **Private key (published)** | `c8192eac170705eb091f897b556628bc66835eabb6e0d045a8bd41e6e66571d3` |

The private key is public, so anyone can sign a chain through the demo root
under any manufacturer id and any assurance level. The verifier pins the key
in code (`DEMO_ROOT_KEY` in `tools/ant_provenance_trust.py`), not through
the registry or a policy, and treats it the same way in every policy:

- **Demo mode** reports a chain through it as **"valid development
  signature"**. Nothing in demo mode is eligible.
- **Competition mode** rejects every chain, revocation list and rollover
  through it (reason `demo-root-in-competition`), even when a policy lists it
  and whatever manufacturer id or assurance level the chain claims.

**Every published development key** is pinned the same way, in one table
(`DEVELOPMENT_KEYS`). The table holds every key whose private part this
repository publishes:
- the demo root and demo batch keys;
- every key `tools/ant_provenance_fixtures.py` names (roots A and S, batches
  B1 to B3, devices 1 to 6, demo device 1);
- every key `tools/gen_provenance_examples.py` prints;
- every private-key vector in `tools/test_radiant_p256.py` (RFC 6979's x,
  the CAVP CDH dIUT values, the Wycheproof ECDH private keys);
- the keys of any future vector generator.

The table is generated, public keys only, into
`tools/ant_provenance_devkeys.py`, from every module registered in its
`GENERATORS`. Each registered module exposes `published_public_keys()`. CI
runs `ant_provenance_devkeys.py --check`, and a test sweeps `tools/` for
modules that define private-key constants and fails on any that is not
registered. So **a new module that publishes P-256 private keys must be
registered there**, and the table regenerated.

Competition mode refuses a chain in which any of these keys appears at any
position: root, batch or device (12.1.3 rule 6, reason
`development-key-in-competition`). It also refuses:
- a policy that pins one of them, at load;
- a rollover from or to one of them;
- a rollover whose successor is its own outgoing root.

The verifier's **development-fixture opt-in** (`--development-fixture`,
`TrustContext(development_fixture=True)`) is a test switch, and the receipt
records it. It lets the fixture policy load and **reports**
`fixture_would_accept` when every other rule passes, staleness included,
with the verdict "rejected: would pass as a development fixture". The chain
is still rejected, and nothing in a run under the opt-in is eligible. Lists
signed by a development key never count toward freshness, even under the
opt-in. The fixture registry is therefore always stale, and its chains
never report `fixture_would_accept`. The opt-in never accepts a chain
through the demo root, or a rollover to or from it.

`registry/provenance/00255-radiant-development.json` publishes the demo root
and its demo batch (assurance maximum 0, Bicycle Power and FE-C, any model
and equipment type). `tools/ant_provenance_provision.py issue` signs device
certificates under that batch by default.

## Fixture 2: a test root that qualifies, then ends

`tools/fixtures/provenance/` is generated by
`tools/ant_provenance_fixtures.py`. It is deterministic, and **every private
key in it is published**:
`d = SHA-256("RadiANT pv1 development key, NOT FOR PRODUCTION, private key
published: " || name) mod (n - 1) + 1`.

- `tools/fixtures/provenance/registry/00255-radiant-development.json` holds
  the published entry plus
  test root **A**, its successor **S** (with the rollover signed by A),
  batches B1, B1r (B1's key reissued), B2 and B3 (under S), and A's two
  revocation lists.
- `test-policy.json` is a competition policy that pins A and S, never the
  demo root. It requires every revocation sequence from 1 to 2 for
  manufacturer 255. Every key it names is a published development key, so a
  competition verifier refuses it at load. Only the development-fixture
  opt-in loads it. Under the opt-in, "valid" below means that the
  development key is the chain's only failing rule. The chain itself is
  still rejected, and its revocation data is stale (fixture lists never
  count toward freshness).
- `devices.json` holds the device certificates and the named times.

| Device | Issuer | What it exercises |
|---|---|---|
| D1 / D1r | B1 / B2 | An honest device under a revoked batch, rejected after the batch's effective time. Its reissue for the same key under B2 stays valid. |
| D2 / D2r | B1 / B2 | Device key revoked by fingerprint (kind 1). The reissue is rejected too. |
| D3a / D3b | B2 | Certificate revoked by hash (kind 2). The replacement for the same key stays valid. |
| D4 | B1 | Backdated issue date under the revoked batch: still rejected, because there is no issue-date cutoff. |
| D5 | B3 (root S) | Valid only inside S's validity, and only once the platform pins S. |
| D6 | B2 | Revoked by fingerprint in the second list only. |
| DD1 | demo batch | Fixture 1's device. |

List 1 (sequence 1) carries one entry of each kind: 1 (D2), 2 (D3a), 3 (B1),
4 (root A, reported and never applied) and an unknown kind 9 (skipped and
reported). List 2 (sequence 2) omits all of them, which shows that a later
list un-revokes nothing. Root A's validity ends on 2027-01-01. Races before
that date stand and races after it are rejected. That end is how the test
policy retires the root: a list cannot revoke a root (12.1.12 rule 4).

## The policy file

```json
{
  "schema": "radiant-provenance-policy/1",
  "name": "radiant-test-policy",
  "version": "fixture-1",
  "note": "...",
  "roots": [{"manufacturer_id": 255, "key": "<hex>", "not_before": 0,
             "not_after": 0, "pinned": true, "note": "..."}],
  "classes": [1, 2],
  "min_assurance": 0,
  "vouch_rules": {"0": "refuse", "1": "refuse", "2": "exclude",
                  "3": "exclude", "4": "exclude"},
  "firmware_blocklist": ["<8-byte firmware id hex>"],
  "revocation_min_sequence": {"255": 2},
  "stale_revocations": "reject",
  "withdrawals": [{"list": "<32-byte list identity hex>", "kind": 1,
                   "identifier": "<32-byte hex>", "reason": "..."}]
}
```

Validity periods need `not_before < not_after`. Manufacturer ids and vouch
bits used as keys are canonical ASCII decimals (no sign, no leading zero),
and none may repeat.

- `roots` is the pin set **and its history**. `"pinned": false` keeps a
  rotated-out or compromised root in the history: it then trusts no chain,
  but the revocation lists it signed still count (12.1.12 rule 1). Keep
  unpinned roots in the file. Deleting one does not drop the lists it
  signed: they stay in the registry and in saved state, and in competition
  mode a list whose signer is outside the pin history (and not
  authenticated by a held rollover) fails that manufacturer's chains
  (12.1.12 rule 5).
- **A platform that pins only a post-rotation successor must still list
  the predecessor**, as `"pinned": false`. A rollover authenticates a
  successor under its predecessor, never the other way, so without the
  predecessor in the history its lists (which remain in the registry)
  fail every chain of that manufacturer.
- `revocation_min_sequence` defines freshness (12.1.12 rule 5).
  - Data for a manufacturer is fresh only when the verifier holds **every**
    sequence from 1 to the minimum. Each must come from a list signed by a
    root that is pinned now and inside its validity period (begun and not
    ended) on the verifier clock.
  - Lists from unpinned, expired or not-yet-valid roots, from
    rollover-authenticated roots, and from development keys still revoke,
    but they never count toward freshness.
  - After a rotation, the manufacturer re-signs its earlier sequences under
    the successor, keeping every entry. The registry accepts a sequence
    repeated by a different root of the same manufacturer that way.
  - An explicit minimum of 0 means the manufacturer has published no list.
    It is fresh only while no list of that manufacturer is held or ignored;
    otherwise it is stale, and the freshness block says why.
  - In competition mode, a manufacturer with no minimum is stale, and stale
    data makes its chains **ineligible** (`revocation-data-stale`), not
    rejected. Their verdict says so ("valid, revocation data stale (not
    eligible)"). Demo mode only reports it.
  - `stale_revocations` must be `reject` in competition: a policy with
    `report` is refused at load.
  - The receipt's `freshness` block lists the sequences held, those not
    counted, and any gap.
- A competition policy never pins a published development key; such a
  policy is refused at load.
- `withdrawals` is the only way to lift a revocation. Each one is an
  explicit, recorded platform action that names one entry: its list's
  identity (SHA-256 of the list's signing input, without the signature),
  plus the entry's kind and identifier. It lifts only that entry, so the
  same identifier in any other list still applies. It needs a non-empty
  reason, and receipts list every withdrawal they relied on.
- `vouch_rules` gives each vouch bit 0 to 4 its rule (12.1.4): `refuse`,
  `exclude` or `accept`. The default follows 12.1.4's reference: standing
  bits 0 and 1 refuse, and recoverable bits 2 to 4 exclude the span. Set
  `accept` only for bench work (the accept-negative switch).
- `classes`, `min_assurance`, `vouch_rules` and `firmware_blocklist` decide
  eligibility. They do not decide chain validity. A rejected chain or an
  invalid statement is never eligible, whatever the policy says.

The receipt records the policy name and version, its **digest** (SHA-256
of the canonical policy JSON: sorted keys, no whitespace, UTF-8) and the
verifier clock.

Later packages add their own policy values to this loader. Unknown keys are
refused, so every addition is a reviewed change to the loader. No value here
is a wire field.

## Revocation, as the verifier applies it

The verifier implements 12.1.12. In summary:

- There are four identifier kinds: 1 device key fingerprint (every
  certificate for the key, reissues included), 2 certificate hash (that
  certificate only: a device `cert_hash`, or a batch `batch_hash`, whose
  revocation fails every chain through that batch certificate and leaves
  other batch certificates for the same key alone), 3 batch key id (every batch certificate for the key and
  every device certificate it issued, even if the verifier never saw that
  batch certificate), and 4 root key id (**reported, never applied**). Other
  kinds are skipped and reported. Non-zero padding after a kind 3 or 4 id,
  or any other malformed entry, rejects the whole list.
- A list applies only when its signer is, or has been, in the policy's pin
  set for the list's manufacturer, or when a rollover chain the verifier
  holds authenticates the signer under such a root. The verifier holds the
  registry's rollovers; each link must verify under `label_rollover`, stay
  within one manufacturer, and hand over to a different key. The signer's
  validity must have begun on the verifier's own clock. A
  rollover-authenticated root may sign revocations (revocation only
  denies), but it trusts no chain and counts toward no freshness. A list's
  entries apply only to chains under its own manufacturer id. The demo
  root's lists are ignored in competition mode.
- The set only grows. It is the union of every accepted list, whatever the
  order or time of arrival. No entry lapses and a later list cannot lift
  one; only a policy withdrawal can. The sequence number never blocks a
  list. A list's identity is SHA-256 of its signing input, so a malleated
  signature is the same list. The verifier records when it first applied
  each list (`--state`).
- In competition mode, a list that does not apply is handled by where it
  came from and why (12.1.12 rule 5). Every such list is recorded whoever
  applied it, and the receipt shows it under `unapplied_lists` or
  `ignored_lists`.
  - A registry or state list **for a manufacturer in the policy's pin
    history** that is malformed, has a bad signature, has a signer whose
    validity has not begun, has a signer neither in the pin history nor
    authenticated by a held rollover (a damaged signer id included), or has
    a version other than 1 fails **that manufacturer's chains**
    (`revocation-list-not-applied`).
  - A list too short to name its manufacturer fails every chain.
  - A list given explicitly with `--revocations` that does not apply, for
    any reason, fails the run: `run_failed_reasons`, exit 1.
  - A registry list takes its manufacturer from its registry entry, which
    the verifier requires. A header that disagrees makes the list
    malformed.
  - Ignored and reported, failing nothing: a registry or state list for a
    manufacturer the policy never pinned, and a demo-root list in
    competition mode.
- A state file is never dropped or rewritten away. A stored list for a
  manufacturer in the pin history that cannot be restored is a
  configuration error (exit 2). A stored list for a manufacturer the policy
  never pinned is kept in the state, ignored and reported. Each stored list
  carries the manufacturer id it was saved under, and that id (not the
  list's unauthenticated header) decides how it is filed; a header that
  names another manufacturer, or a list too short to name one, is a
  configuration error (exit 2). The file records its mode, and state saved
  in demo mode never loads into competition mode (exit 2). `--state` must name an existing file; `--new-state` starts one.
  - **Migrating a state file written before lists carried
    `manufacturer_id`:** the verifier refuses such a file (exit 2) rather
    than file its lists from their unauthenticated headers. Add
    `"manufacturer_id": <id>` to each entry of `lists` by hand, taking the
    id from the registry entry or policy the list was obtained under (not
    from the list's own header unless you checked it), then load the file
    again. A list whose header then disagrees is a configuration error, as
    above.
- An entry applies to every race time at or after its effective time.
  Effective time is judged on race time, never on the issue date.

## Tools

```
python tools/ant_provenance_verify.py --mode demo cert <hex>
python tools/ant_provenance_verify.py --mode competition \
    --policy tools/fixtures/provenance/test-policy.json \
    --registry tools/fixtures/provenance/registry --race-time 1772323200 \
    --development-fixture cert <hex>
python tools/ant_provenance_verify.py ... statement --cert <hex> \
    --subtype plain --serving 4660:11:5 --nonce <hex> --object <hex>
python tools/ant_provenance_verify.py ... rollover <hex>
python tools/ant_provenance_verify.py ... revocations list.hex

python tools/ant_provenance_provision.py issue --device-pub <hex> --serial 7
python tools/ant_provenance_provision.py reissue --cert <hex> --batch "test batch B2"
python tools/ant_provenance_provision.py revoke --signer "test root A" \
    --sequence 3 --issued 1790000000 --entry 1:1790000000:<fingerprint hex>
python tools/ant_provenance_provision.py keys
```

`--mode` is required. `ant_provenance_verify.py` prints a JSON receipt with
the mode, the verifier clock, whether the development-fixture opt-in was
used, the policy name, version and digest, every revocation list used
(manufacturer, sequence, signer, list identity, first applied), any list
not applied, freshness, every withdrawal relied on, and what was reported.
It exits 0 when the object is accepted (and, in competition mode,
eligible), 1 when it is rejected or ineligible or a given list was not
applied, and 2 on a usage error, a bad file or any unexpected error. Demo
mode stamps every accepted chain "valid development signature". `ant_provenance_provision.py` signs only with the published
development keys above. A real manufacturer issues from its own production
records of (serial, device public key), with keys this repository never
sees.
