# SPDX-License-Identifier: Apache-2.0

"""Write the release's software bill of materials as SPDX 2.3 JSON.

What it lists: this repository at the released commit, every project in the
frozen west manifest the release lane builds from
(.github/west-release-frozen.yml, each pinned by commit), the Zephyr SDK the
images are compiled and linked with, and the third-party code vendored inside
this repository.

What it is not: a per-image link map. The west workspace holds more than any
one image links (Wi-Fi, Matter and TF-M sit beside the kernel whether or not a
build uses them), so this is the set a release image CAN contain, not the set
one DOES. A manufacturer's own SBOM is of their product and their build;
docs/eu/sbom.md says how to make one with `west spdx` and how to use this file
as the input to it.

Licences of the west projects are recorded as NOASSERTION. Each project
carries its own licence files at the pinned commit, and docs/third-party.md is
where this project states its posture toward them; guessing 50 licences here
would be an assertion nobody checked.

The output is a pure function of its inputs: the same manifest, VERSION,
commit and --created give the same bytes, so a release's SBOM can be
regenerated and compared.

Usage:
    python scripts/gen_sbom.py --commit <sha> --created 2026-12-18T00:00:00Z \
        --out dist/radiant_sbom.spdx.json
    python scripts/gen_sbom.py --check dist/radiant_sbom.spdx.json

Standard library only, like the other release scripts.
"""

from __future__ import annotations

import argparse
import datetime
import json
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
FROZEN = REPO / ".github" / "west-release-frozen.yml"
WORKFLOW = REPO / ".github" / "workflows" / "release.yml"
VERSION_FILE = REPO / "VERSION"

HOME = "https://github.com/winedarksea/RadiANT"
SHA40 = re.compile(r"^[0-9a-f]{40}$")
SHA64 = re.compile(r"^[0-9a-f]{64}$")
CREATED = re.compile(r"^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ$")
GITHUB = re.compile(r"^https://github\.com/([^/]+)/([^/]+?)(?:\.git)?$")

# Third-party code kept inside this repository, so it ships with the RadiANT
# package and no west project accounts for it. docs/third-party.md is the
# prose inventory; tools/test_gen_sbom.py fails if a path here stops existing.
VENDORED = [
    {
        "name": "ncs-matter-bridge-core",
        "path": "apps/dongle_thread/src/matter/core",
        "licence": "LicenseRef-Nordic-5-Clause",
        "origin": "https://github.com/nrfconnect/sdk-nrf",
        "comment": "Vendored verbatim from the nRF Connect SDK Matter bridge "
                   "application.",
    },
    {
        "name": "ncs-matter-bridge-zap-generated",
        "path": "apps/dongle_thread/src/matter/default_zap",
        "licence": "Apache-2.0",
        "origin": "https://github.com/nrfconnect/sdk-nrf",
        "comment": "ZAP source and generated output vendored from the nRF "
                   "Connect SDK Matter bridge application. bridge.zap and "
                   "bridge.matter carry no licence line upstream; see "
                   "docs/third-party.md.",
    },
    {
        "name": "zephyr-board-xiao-nrf54lm20a",
        "path": "boards/seeed/xiao_nrf54lm20a",
        "licence": "Apache-2.0",
        "origin": "https://github.com/zephyrproject-rtos/zephyr",
        "comment": "Board definition backported from upstream Zephyr, some "
                   "files changed.",
    },
]

NORDIC_5_CLAUSE_NOTE = (
    "Nordic Semiconductor 5-Clause licence. The full text heads each file "
    "under apps/dongle_thread/src/matter/core in this repository and is "
    "published as LICENSE in https://github.com/nrfconnect/sdk-nrf."
)


class SbomError(Exception):
    pass


def read_version(path=VERSION_FILE):
    """VERSION's MAJOR.MINOR.PATCH, read the way scripts/version_int.py does."""
    fields = {}
    for line in Path(path).read_text(encoding="utf-8").splitlines():
        m = re.match(r"^\s*(\w+)\s*=\s*(\d*)\s*$", line)
        if m:
            fields[m.group(1)] = m.group(2)
    try:
        return "{}.{}.{}".format(int(fields["VERSION_MAJOR"]),
                                 int(fields["VERSION_MINOR"]),
                                 int(fields["PATCHLEVEL"]))
    except (KeyError, ValueError) as e:
        raise SbomError(
            f"{path}: no MAJOR/MINOR/PATCHLEVEL version: {e}") from e


def frozen_projects(text):
    """[{name, url, revision, path}] for the top-level `projects:` list of a
    frozen west manifest, in file order. No yaml: `west manifest --freeze`
    writes one regular shape, and a project's nested keys (userdata, groups,
    submodules) sit deeper than the keys read here."""
    projects = []
    indent = None
    in_projects = False
    current = None
    for line in text.splitlines():
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        depth = len(line) - len(line.lstrip())
        if line.strip() == "projects:":
            in_projects, indent, current = True, None, None
            continue
        if not in_projects:
            continue
        m = re.match(r"^(\s*)- name:\s*(\S+)\s*$", line)
        if m and (indent is None or len(m.group(1)) == indent):
            indent = len(m.group(1))
            current = {"name": m.group(2)}
            projects.append(current)
            continue
        if indent is not None and depth <= indent:
            in_projects = False
            continue
        if current is not None and depth == indent + 2:
            m = re.match(r"^\s*(url|revision|path):\s*(\S+)\s*$", line)
            if m:
                current[m.group(1)] = m.group(2)
    if not projects:
        raise SbomError("the manifest has no projects")
    seen = set()
    for p in projects:
        if p["name"] in seen:
            raise SbomError(f"project {p['name']!r} appears twice")
        seen.add(p["name"])
        if "url" not in p:
            raise SbomError(f"project {p['name']!r} has no url; is the "
                            "manifest frozen?")
        if not SHA40.fullmatch(p.get("revision", "")):
            raise SbomError(f"project {p['name']!r} is not pinned by commit")
    return projects


def toolchain_pins(workflow_text):
    """The Zephyr SDK version and the two archive URLs and digests that
    release.yml's "Install the pinned Zephyr SDK" step checks."""
    pins = {}
    for key in ("ZEPHYR_SDK_VERSION", "ZEPHYR_SDK_URL", "ZEPHYR_SDK_SHA256",
                "ARM_TOOLCHAIN_URL", "ARM_TOOLCHAIN_SHA256"):
        found = set(re.findall(rf"^\s+{key}:\s*(\S+)\s*$", workflow_text, re.M))
        if len(found) != 1:
            raise SbomError(f"release.yml: expected one value of {key}, "
                            f"found {sorted(found)}")
        pins[key] = found.pop().strip("\"'")
    for key in ("ZEPHYR_SDK_SHA256", "ARM_TOOLCHAIN_SHA256"):
        if not SHA64.fullmatch(pins[key]):
            raise SbomError(f"release.yml: {key} is not a sha256")
    return pins


def _spdx_id(name):
    return "SPDXRef-Package-" + re.sub(r"[^A-Za-z0-9.-]", "-", name)


def _purl(url, revision):
    m = GITHUB.match(url)
    if not m:
        return None
    return f"pkg:github/{m.group(1).lower()}/{m.group(2).lower()}@{revision}"


def _git_location(url, revision):
    return f"git+{url}@{revision}"


def _package(name, version, location, *, licence="NOASSERTION", purl=None,
             supplier="NOASSERTION", comment=None, checksum=None):
    pkg = {
        "SPDXID": _spdx_id(name),
        "name": name,
        "versionInfo": version,
        "downloadLocation": location,
        "filesAnalyzed": False,
        "supplier": supplier,
        "licenseConcluded": "NOASSERTION",
        "licenseDeclared": licence,
        "copyrightText": "NOASSERTION",
    }
    if checksum:
        pkg["checksums"] = [{"algorithm": "SHA256", "checksumValue": checksum}]
    if purl:
        pkg["externalRefs"] = [{
            "referenceCategory": "PACKAGE-MANAGER",
            "referenceType": "purl",
            "referenceLocator": purl,
        }]
    if comment:
        pkg["comment"] = comment
    return pkg


def build(version, commit, created, projects, pins):
    """The SPDX document as a dict."""
    if not SHA40.fullmatch(commit):
        raise SbomError(f"--commit {commit!r} is not a 40-hex commit")
    if not CREATED.fullmatch(created):
        raise SbomError(f"--created {created!r} is not YYYY-MM-DDThh:mm:ssZ")
    datetime.datetime.strptime(created, "%Y-%m-%dT%H:%M:%SZ")

    root = _package(
        "RadiANT", version, _git_location(HOME, commit),
        licence="Apache-2.0", purl=_purl(HOME, commit),
        supplier="Organization: RadiANT project",
        comment="This repository at the released commit: the RadiANT module, "
                "the reference applications and the host tools.")
    root["homepage"] = HOME
    packages = [root]
    relationships = [{
        "spdxElementId": "SPDXRef-DOCUMENT",
        "relationshipType": "DESCRIBES",
        "relatedSpdxElement": root["SPDXID"],
    }]

    for v in VENDORED:
        pkg = _package(
            v["name"], "NOASSERTION", "NOASSERTION", licence=v["licence"],
            comment=f"{v['comment']} Path in this repository: {v['path']}. "
                    f"Origin: {v['origin']}.")
        packages.append(pkg)
        relationships.append({
            "spdxElementId": root["SPDXID"],
            "relationshipType": "CONTAINS",
            "relatedSpdxElement": pkg["SPDXID"],
        })

    for p in projects:
        pkg = _package(
            p["name"], p["revision"], _git_location(p["url"], p["revision"]),
            purl=_purl(p["url"], p["revision"]),
            comment="West workspace path: {}.".format(p.get("path", p["name"])))
        packages.append(pkg)
        relationships.append({
            "spdxElementId": root["SPDXID"],
            "relationshipType": "DEPENDS_ON",
            "relatedSpdxElement": pkg["SPDXID"],
        })

    sdk = pins["ZEPHYR_SDK_VERSION"]
    for name, url, digest, comment in (
        ("zephyr-sdk-arm-zephyr-eabi", pins["ARM_TOOLCHAIN_URL"],
         pins["ARM_TOOLCHAIN_SHA256"],
         "The GNU Arm toolchain the release images are built with. Its "
         "compiler runtime (libgcc) and C library are linked into the "
         "images."),
        ("zephyr-sdk-minimal", pins["ZEPHYR_SDK_URL"],
         pins["ZEPHYR_SDK_SHA256"],
         "The Zephyr SDK bundle: CMake package and host tools. A build tool; "
         "nothing from it is linked into an image."),
    ):
        pkg = _package(name, sdk, url, checksum=digest, comment=comment,
                       purl=f"pkg:github/zephyrproject-rtos/sdk-ng@v{sdk}")
        packages.append(pkg)
        relationships.append({
            "spdxElementId": pkg["SPDXID"],
            "relationshipType": "BUILD_TOOL_OF",
            "relatedSpdxElement": root["SPDXID"],
        })

    ids = [p["SPDXID"] for p in packages]
    if len(set(ids)) != len(ids):
        raise SbomError("two packages share an SPDX identifier")

    return {
        "spdxVersion": "SPDX-2.3",
        "dataLicense": "CC0-1.0",
        "SPDXID": "SPDXRef-DOCUMENT",
        "name": f"RadiANT-{version}",
        "documentNamespace": f"{HOME}/sbom/{version}/{commit}",
        "creationInfo": {
            "created": created,
            "creators": ["Tool: RadiANT-gen_sbom.py"],
        },
        "comment": (
            "Source-level bill of materials for a RadiANT release: this "
            "repository, every project of the commit-pinned west workspace "
            "the release images are built from, the toolchain, and the "
            "third-party code vendored in this repository. The workspace "
            "holds more than any one image links, so this is the set an "
            "image can contain. Licences of the west projects are not "
            "asserted here; each carries its own at the pinned commit."),
        "hasExtractedLicensingInfos": [{
            "licenseId": "LicenseRef-Nordic-5-Clause",
            "name": "Nordic Semiconductor 5-Clause licence",
            "extractedText": NORDIC_5_CLAUSE_NOTE,
        }],
        "packages": packages,
        "relationships": relationships,
    }


def render(doc):
    return json.dumps(doc, indent=2, ensure_ascii=True) + "\n"


def check(doc):
    """Structural checks on a document this script wrote: the fields SPDX 2.3
    requires, every relationship resolving, every west project pinned."""
    errors = []
    for key in ("spdxVersion", "dataLicense", "SPDXID", "name",
                "documentNamespace", "creationInfo", "packages",
                "relationships"):
        if key not in doc:
            errors.append(f"missing {key}")
    if errors:
        raise SbomError("; ".join(errors))
    if doc["spdxVersion"] != "SPDX-2.3" or doc["dataLicense"] != "CC0-1.0":
        errors.append("not an SPDX-2.3 / CC0-1.0 document")
    ids = set()
    for p in doc["packages"]:
        for key in ("SPDXID", "name", "downloadLocation", "filesAnalyzed"):
            if key not in p:
                errors.append(f"package {p.get('name', '?')}: missing {key}")
        if p.get("SPDXID") in ids:
            errors.append(f"duplicate {p.get('SPDXID')}")
        ids.add(p.get("SPDXID"))
        if not re.fullmatch(r"SPDXRef-[A-Za-z0-9.-]+", p.get("SPDXID", "")):
            errors.append(f"bad identifier {p.get('SPDXID')!r}")
        loc = p.get("downloadLocation", "")
        if loc.startswith("git+") and not SHA40.fullmatch(loc.rsplit("@", 1)[-1]):
            errors.append(f"package {p['name']}: git location not at a commit")
    ids.add("SPDXRef-DOCUMENT")
    described = 0
    for r in doc["relationships"]:
        for end in ("spdxElementId", "relatedSpdxElement"):
            if r.get(end) not in ids:
                errors.append(f"relationship names unknown {r.get(end)!r}")
        described += r.get("relationshipType") == "DESCRIBES"
    if described != 1:
        errors.append(f"want one DESCRIBES relationship, found {described}")
    if errors:
        raise SbomError("; ".join(errors))
    return len(doc["packages"])


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--manifest", type=Path, default=FROZEN)
    ap.add_argument("--workflow", type=Path, default=WORKFLOW)
    ap.add_argument("--version-file", type=Path, default=VERSION_FILE)
    ap.add_argument("--commit", help="the released commit, 40 hex digits")
    ap.add_argument("--created", help="creation time, YYYY-MM-DDThh:mm:ssZ; "
                    "use the commit's time so a rebuild gives the same bytes")
    ap.add_argument("--out", type=Path, help="output file (default: stdout)")
    ap.add_argument("--check", type=Path, metavar="FILE",
                    help="check an existing SBOM's structure and exit")
    args = ap.parse_args(argv)
    try:
        if args.check:
            n = check(json.loads(args.check.read_text(encoding="utf-8")))
            print(f"OK {args.check.name}: {n} packages")
            return 0
        if not args.commit or not args.created:
            ap.error("--commit and --created are required")
        doc = build(
            read_version(args.version_file), args.commit, args.created,
            frozen_projects(args.manifest.read_text(encoding="utf-8")),
            toolchain_pins(args.workflow.read_text(encoding="utf-8")))
        check(doc)
        text = render(doc)
        if args.out:
            args.out.parent.mkdir(parents=True, exist_ok=True)
            with open(args.out, "w", encoding="ascii", newline="\n") as f:
                f.write(text)
            print(f"wrote {args.out}: {len(doc['packages'])} packages")
        else:
            sys.stdout.write(text)
        return 0
    except (SbomError, OSError, json.JSONDecodeError) as e:
        print(f"gen_sbom: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
