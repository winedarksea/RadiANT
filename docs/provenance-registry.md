# Provenance issuer registry, policy file and trust fixtures

Checked by: `scripts/check_provenance_registry.py` (CI `host-tests`),
`tools/test_ant_provenance_trust.py`, and
`python tools/ant_provenance_fixtures.py --check` (CI `generated-drift`).

This page covers the trust side of device provenance
([`radiant-security.md`](radiant-security.md) section 12): who may issue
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
             "rollover": "<115-byte hex, optional>", "note": "..."}],
  "batches": [{"cert": "<120-byte batch certificate hex>", "note": "..."}],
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
- `development_only` is true for manufacturer 255 (ANT's development id) and
  for no other. That entry publishes the RadiANT demo root, and no other
  entry lists it or any other published development key as a root.
- Every error names its rule in brackets (`[rollover]`, `[batch]`, ...).
- A `rollover` on a root decodes, names this manufacturer, names an outgoing
  root of this manufacturer, hands over to the root that carries it with the
  same validity period, and verifies under the outgoing root and
  `label_rollover`.
- Every batch certificate decodes with no reserved value, names this
  manufacturer, and verifies under one of its roots and `label_batch`.
- Every revocation list decodes in full (one malformed entry fails the
  file), names this manufacturer, and verifies under one of its roots and
  `label_revoke`. Sequence numbers do not repeat.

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

**Every published development key** is pinned the same way
(`DEVELOPMENT_KEYS` in `tools/ant_provenance_trust.py`): the demo root and
demo batch keys, and every key `tools/ant_provenance_fixtures.py` names
(roots A and S, batches B1 to B3, devices 1 to 6, demo device 1). Their
private keys are public, so competition mode refuses a chain in which any of
them appears at any position, root, batch or device (12.1.3 rule 6, reason
`development-key-in-competition`). It also refuses a rollover from or to one
of them, and any rollover whose successor is its outgoing root.
The one way past this is the verifier's **development-fixture opt-in**
(`--development-fixture`, `TrustContext(development_fixture=True)`). It is a
test switch: the receipt records it, an accepted chain is stamped
**"development fixture"**, and nothing under it is eligible. The demo root is
refused even with the opt-in.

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
  manufacturer 255 and rejects stale data. Every key it names is a published
  development key, so it trusts nothing in plain competition mode. It
  qualifies the fixture chains only under the development-fixture opt-in,
  and never as eligible.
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
  unpinned roots in the file. Deleting one would drop the lists it signed
  from a fresh verifier.
- `revocation_min_sequence` and `stale_revocations` define freshness
  (12.1.12 rule 5). Data for a manufacturer is fresh only when the verifier
  holds **every** sequence from 1 to the minimum, each from a list signed by
  a root that is pinned now and whose validity has begun on the verifier
  clock. Lists from unpinned or not-yet-valid roots still revoke, but they
  never count toward freshness. In competition mode a manufacturer with no
  minimum is stale. With `reject` a stale chain is rejected; with `report`
  the receipt notes it. The receipt's `freshness` block lists the sequences
  held, those not counted, and any gap.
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
  set for the list's manufacturer, and that root's validity had begun on the
  verifier's own clock. A list's entries apply only to chains under its own
  manufacturer id. The demo root's lists are ignored in competition mode.
- The set only grows. It is the union of every accepted list, whatever the
  order or time of arrival. No entry lapses and a later list cannot lift
  one; only a policy withdrawal can. The sequence number never blocks a
  list. A list's identity is SHA-256 of its signing input, so a malleated
  signature is the same list. The verifier records when it first applied
  each list (`--state`).
- In competition mode, any list the verifier is given (registry, command
  line or state) **for a manufacturer in the policy's pin history** that
  does not apply fails the run: every chain is rejected with
  `revocation-list-not-applied`, the receipt lists the list under
  `unapplied_lists` and `run_failed_reasons`, and the tool exits 1. A list
  for a manufacturer the policy has never pinned concerns no chain the
  verifier can accept. It is ignored and reported
  (`ignored_unpinned_manufacturer_lists`) and fails nothing, so a registry
  that also serves other manufacturers does not break a run. A list too
  short to name its manufacturer still fails the run.
  A state file is never dropped or rewritten away: a stored list that
  cannot be restored is a configuration error (exit 2). `--state` must name
  an existing file; `--new-state` starts one.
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
