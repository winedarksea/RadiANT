# SPDX-License-Identifier: Apache-2.0
"""Check the shipping images handed to release.yml's `publish` job, and stage
exactly those files for the release.

The expected names come from the shipping jobs in .github/workflows/release.yml.
Each ship-* job names one image in its env as ARTIFACT, and may name more as
ARTIFACT_<SUFFIX> (the Matter job ships a hex and an .ota). Each name is its
own upload. The publisher downloads the exact uploads by ID. This script
requires that:

  - the downloads directory holds exactly one `release-<artifact>` directory
    per shipping image, and no other entry;
  - each of those holds exactly `<artifact>` and `<artifact>.sha256`, as
    regular files, and nothing else;
  - the sidecar is one sha256sum line naming `<artifact>` by its bare name,
    and the image matches it.

Then it copies those files, and only those, into the output directory and
(with --github-output) publishes the list of paths for the release action.

The publish job runs with only the standard library, so this script reads
the shipping jobs' literal ARTIFACT settings with a narrow line parser.
"""

import argparse
import hashlib
import os
import re
import secrets
import shutil
import sys
from pathlib import Path

PREFIX = "release-"
NAME_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]*$")
SUM_RE = re.compile(r"^([0-9a-f]{64}) [ *](.+)$")


class CheckError(Exception):
    pass


def _value(raw):
    v = raw.strip()
    if len(v) >= 2 and v[0] == v[-1] and v[0] in "\"'":
        v = v[1:-1]
    return v


def shipping_jobs(workflow_text):
    """Return {job: [artifact names]} for each ship-* job, in file order: its
    ARTIFACT first, then any ARTIFACT_<SUFFIX> in the order written."""
    jobs = re.split(r"^  ([A-Za-z0-9_-]+):[ \t]*$", workflow_text, flags=re.M)
    names = {}
    seen = set()
    for job, body in zip(jobs[1::2], jobs[2::2]):
        if not job.startswith("ship-"):
            continue
        env = re.search(r"^    env:[ \t]*\n((?:^ {6}[^\n]*\n)*)", body, re.M)
        keys = re.findall(r"^      (ARTIFACT(?:_[A-Z0-9]+)?):[ \t]*(.*)$", env[1], re.M) if env else []
        main = [v for k, v in keys if k == "ARTIFACT"]
        if len(main) != 1 or not _value(main[0]):
            raise CheckError(f"{job}: expected exactly one ARTIFACT setting")
        seen_keys = [k for k, _ in keys]
        if len(set(seen_keys)) != len(seen_keys):
            raise CheckError(f"{job}: an ARTIFACT_<SUFFIX> setting appears twice")
        job_names = [_value(main[0])] + [_value(v) for k, v in keys if k != "ARTIFACT"]
        for name in job_names:
            if not name or not NAME_RE.fullmatch(name) or name.endswith(".sha256"):
                raise CheckError(f"release artifact name {name!r} is not a plain file name")
            if name in seen or job_names.count(name) > 1:
                raise CheckError(f"release artifact {name!r} appears twice")
            seen.add(name)
        names[job] = job_names
    if not names:
        raise CheckError("no shipping jobs found")
    return names


def release_artifacts(workflow_text):
    return [n for job in shipping_jobs(workflow_text).values() for n in job]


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
    ap.add_argument("--workflow", required=True, help="release.yml to read the shipping jobs from")
    ap.add_argument("--downloads", required=True,
                    help="directory download-artifact wrote the release-* artifacts into, "
                         "one subdirectory each (merge-multiple off)")
    ap.add_argument("--out", required=True, help="empty directory to stage the files in")
    ap.add_argument("--github-output", help="append `files=<list>` here (GITHUB_OUTPUT)")
    args = ap.parse_args(argv)
    try:
        names = release_artifacts(Path(args.workflow).read_text(encoding="utf-8"))
        print(f"shipping jobs: {len(names)}: {' '.join(names)}")
        staged = stage(verify(names, args.downloads), args.out)
    except (CheckError, OSError) as e:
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
