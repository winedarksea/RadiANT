# SPDX-License-Identifier: Apache-2.0
"""Check the shipping images handed to release.yml's `publish` job, and stage
exactly those files for the release.

The expected names come from release/shipping.toml, one row per ship-* job of
release.yml. A row names its file as artifact, and may name a second one as
artifact_ota (the Matter job ships a hex and an .ota). Each name is its own
upload. The publisher downloads the exact uploads by ID. This script requires
that:

  - release.yml's ship-* jobs and the manifest's rows are the same set, and
    each job loads the row of its own name (SHIP_ROW);
  - the downloads directory holds exactly one `release-<artifact>` directory
    per shipping image, and no other entry;
  - each of those holds exactly `<artifact>` and `<artifact>.sha256`, as
    regular files, and nothing else;
  - the sidecar is one sha256sum line naming `<artifact>` by its bare name,
    and the image matches it.

Then it copies those files, and only those, into the output directory and
(with --github-output) publishes the list of paths for the release action.

The publish job runs with only the standard library. The manifest is TOML, which
that reads; release.yml is YAML, which it does not, so the job names and their
SHIP_ROW lines are found by a narrow line match.
"""

import argparse
import hashlib
import os
import re
import secrets
import shutil
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import ship_manifest  # noqa: E402

PREFIX = "release-"
SUM_RE = re.compile(r"^([0-9a-f]{64}) [ *](.+)$")


class CheckError(Exception):
    pass


def check_jobs(workflow_text, rows):
    """Raise CheckError unless the workflow's ship-* jobs are exactly the
    manifest's rows and each one loads its own."""
    jobs = re.split(r"^  ([A-Za-z0-9_-]+):[ \t]*$", workflow_text, flags=re.M)
    loads = {job: re.findall(r"^ +SHIP_ROW:[ \t]*(.*?)[ \t]*$", body, re.M)
             for job, body in zip(jobs[1::2], jobs[2::2], strict=True) if job.startswith("ship-")}
    errors = []
    for job in sorted(set(loads) - set(rows)):
        errors.append(f"{job} has no row in the shipping manifest")
    for job in sorted(set(rows) - set(loads)):
        errors.append(f"the shipping manifest's {job} has no job")
    for job in sorted(set(loads) & set(rows)):
        if loads[job] != [job]:
            errors.append(f"{job}: SHIP_ROW is {loads[job]}, not its own name")
    if errors:
        raise CheckError("; ".join(errors))


def _sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


def verify(names, downloads):
    """Check the downloads directory against the expected names. Returns the
    (image, sidecar) paths in the order of `names`."""
    downloads = Path(downloads)
    want = {PREFIX + n: n for n in names}
    have = {e.name: e for e in os.scandir(downloads)}
    errors = []
    for d in sorted(set(have) - set(want)):
        errors.append(f"unexpected entry in the downloads: {d}")
    for d in sorted(set(want) - set(have)):
        errors.append(f"missing artifact: {d}")
    out = []
    for d, n in want.items():
        e = have.get(d)
        if e is None:
            continue
        if e.is_symlink() or not e.is_dir():
            errors.append(f"{d} is not a directory")
            continue
        files = {f.name: f for f in os.scandir(e.path)}
        expect = {n, n + ".sha256"}
        if set(files) != expect:
            extra = sorted(set(files) - expect)
            missing = sorted(expect - set(files))
            errors.append(f"{d} must hold exactly {sorted(expect)}; "
                          f"extra {extra}, missing {missing}")
            continue
        bad = [f.name for f in files.values()
               if f.is_symlink() or not f.is_file(follow_symlinks=False)]
        if bad:
            errors.append(f"{d}: not regular files: {sorted(bad)}")
            continue
        img = Path(files[n].path)
        side = Path(files[n + ".sha256"].path)
        text = side.read_bytes().decode("ascii", "replace")
        lines = text.split("\n")
        if lines and lines[-1] == "":
            lines.pop()
        if len(lines) != 1:
            errors.append(f"{side.name}: want one line, got {len(lines)}")
            continue
        m = SUM_RE.match(lines[0])
        if not m:
            errors.append(f"{side.name}: not a sha256sum line: {lines[0]!r}")
            continue
        if m.group(2) != n:
            errors.append(f"{side.name}: names {m.group(2)!r}, not {n!r}")
            continue
        got = _sha256(img)
        if got != m.group(1):
            errors.append(f"{n}: sha256 {got} does not match its sidecar {m.group(1)}")
            continue
        print(f"OK {n} {got}")
        out.append((img, side))
    if errors:
        raise CheckError("; ".join(errors))
    return out


def stage(pairs, out_dir):
    out_dir = Path(out_dir)
    if out_dir.exists() and any(out_dir.iterdir()):
        raise CheckError(f"{out_dir} is not empty")
    out_dir.mkdir(parents=True, exist_ok=True)
    staged = []
    for img, side in pairs:
        for src in (img, side):
            dst = out_dir / src.name
            shutil.copyfile(src, dst)
            staged.append(dst)
    return staged


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--manifest", required=True, help="release/shipping.toml, the files a release ships")
    ap.add_argument("--workflow", required=True, help="release.yml, whose ship-* jobs must match it")
    ap.add_argument("--downloads", required=True,
                    help="directory download-artifact wrote the release-* artifacts into, "
                         "one subdirectory each (merge-multiple off)")
    ap.add_argument("--out", required=True, help="empty directory to stage the files in")
    ap.add_argument("--github-output", help="append `files=<list>` here (GITHUB_OUTPUT)")
    args = ap.parse_args(argv)
    try:
        rows = ship_manifest.load(args.manifest)
        check_jobs(Path(args.workflow).read_text(encoding="utf-8"), rows)
        names = ship_manifest.artifacts(rows)
        print(f"shipping files: {len(names)}: {' '.join(names)}")
        staged = stage(verify(names, args.downloads), args.out)
    except (CheckError, ship_manifest.ManifestError, OSError) as e:
        print(f"::error::{e}")
        return 1
    if args.github_output:
        delim = "EOF_" + secrets.token_hex(8)
        with open(args.github_output, "a", encoding="utf-8", newline="\n") as f:
            f.write(f"files<<{delim}\n")
            for p in staged:
                f.write(p.as_posix() + "\n")
            f.write(f"{delim}\n")
    for p in staged:
        print(f"stage {p.as_posix()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
