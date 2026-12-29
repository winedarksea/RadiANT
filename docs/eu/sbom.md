# Software bill of materials

Checked by: `tools/test_gen_sbom.py` for the release SBOM's generator
([`scripts/gen_sbom.py`](../../scripts/gen_sbom.py)): every project of the
frozen west manifest is listed, each at a commit, and the same inputs give
the same bytes. The per-build steps below were run by hand on 2026-12-18 and
are not in CI.

The [CRA](https://eur-lex.europa.eu/eli/reg/2024/2847/oj/eng), Annex I
Part II(1), asks a manufacturer to identify and document the components in
its product, "including by drawing up a software bill of materials in a
commonly used and machine-readable format covering at the very least the
top-level dependencies". The SBOM goes in the technical file. It does not
have to be published. A market surveillance authority can ask for it.

There are two SBOMs to keep apart.

| | RadiANT release SBOM | Your product's SBOM |
|---|---|---|
| Describes | The sources a RadiANT release is built from | The firmware image you ship |
| Made by | The RadiANT release workflow | You, from your build |
| Use | Input to yours. Tells you what to watch for advisories | The one the CRA asks you for |

## The RadiANT release SBOM

The release SBOM starts with 1.4.0: `radiant_sbom.spdx.json`, an
[SPDX 2.3](https://spdx.github.io/spdx-spec/v2.3/) JSON document beside the
firmware images. No earlier release has one: for v1.3.0 or older, make it from
the tag with the commands below. It has the same `.sha256` file and build attestation as the
images ([`SECURITY.md`](../../SECURITY.md) has the check).

It lists:

- RadiANT itself, at the released version and commit.
- Every project in the west workspace the release is built from: Zephyr, the
  nRF Connect SDK, MCUboot, the HALs, the crypto libraries, Matter and the
  rest. Each is pinned to a commit and has a package URL.
- The Zephyr SDK toolchain, with the checksum of the archive used. Its C
  library and compiler runtime are linked into every image.
- Third-party code kept inside the RadiANT repository.

It has two limits.

- **It lists sources, not what an image links.** The workspace holds about
  50 projects. A sensor image links perhaps ten of them. The release SBOM is
  the set a build can draw on.
- **It asserts no licence for the west projects.** Each project carries its
  own licence files at the pinned commit. [`third-party.md`](../third-party.md)
  states the project's position on each.

To make it for any commit:

```sh
python scripts/gen_sbom.py --commit "$(git rev-parse HEAD)" \
    --created "$(TZ=UTC git log -1 --date=format-local:%Y-%m-%dT%H:%M:%SZ --format=%cd)" \
    --out radiant_sbom.spdx.json
python scripts/gen_sbom.py --check radiant_sbom.spdx.json
```

## The SBOM of your product

Zephyr can write an SBOM for one build, from the files that build compiled
and linked. That is the accurate one for your image.

```sh
west spdx --init -d build/hrm_ble
west build -d build -b <board> apps/hrm_ble -- \
    -Dhrm_ble_EXTRA_CONF_FILE="dual.conf;product.conf" \
    -Dhrm_ble_CONFIG_BUILD_OUTPUT_META=y
west spdx -d build/hrm_ble
```

`--init` comes first, because it asks CMake to record what the build does.
With sysbuild the directory is the image's own, `build/<application>`, and
the Kconfig option carries the image prefix. Run from the west workspace.

The result is four SPDX 2.3 tag-value documents in `build/hrm_ble/spdx/`:

| File | Holds |
|---|---|
| `build.spdx` | The libraries and files that were compiled and linked into the image. This is the record of what the product contains |
| `zephyr.spdx` | The source package each of those came from: Zephyr, each module, and `radiant-sources` |
| `modules-deps.spdx` | Each workspace module's upstream name and version, with a package URL and, where one exists, a CPE name. Vulnerability scanners match on these. It covers every module in the workspace, used or not |
| `app.spdx` | The application's own sources |

This was run on the `apps/hrm_ble` dual preset for the nRF52840 DK on
2026-12-18 with nRF Connect SDK v3.4.3. `build.spdx` listed 87 packages. Two
things to expect: `app.spdx` came out empty for an application that lives
outside the west workspace, and a version ends in `-dirty` when that
project's checkout has local changes. Build releases from a clean checkout.

Then complete it. The generated documents know nothing about your product.

1. Add your product as the top-level package: name, model, firmware version,
   your company as supplier.
2. Record the RadiANT version and commit. The release SBOM has the package
   entry to copy.
3. Add anything that ships with the product and is not in the firmware
   build: a bootloader built separately, a radio module's own firmware, a
   companion app's dependencies if you supply the app.
4. Keep it with the firmware release it describes, under the same version.

## Using the SBOM

The CRA's point is that the manufacturer knows what is in the product and
notices when a component has a vulnerability.

- At each firmware release, and on the schedule in your
  [handling procedure](vulnerability-handling.md#2-handling-and-reporting-procedure),
  compare the SBOM with published advisories. The package URLs let a scanner
  do the matching. Zephyr and Nordic publish advisories for their own
  components.
- Record the date and result of each check. That record is the evidence for
  Annex I Part I(2)(a), no known exploitable vulnerabilities at release.
- A match is a finding to assess, not an automatic defect. Most advisories
  for a 50-project workspace concern code a sensor image does not link. Say
  so in the record, with the reason.
