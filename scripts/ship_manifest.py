# SPDX-License-Identifier: Apache-2.0
"""Read release/shipping.toml, the one list of the files a release ships.

    python scripts/ship_manifest.py --row ship-feather --github-env "$GITHUB_ENV"
        in a ship-* job of release.yml: the row's settings become environment
        variables for the job's later steps
    python scripts/ship_manifest.py --json
        every row, for scripts/build_all.ps1 (PowerShell 5.1 reads no TOML)

scripts/check_release_artifacts.py imports load() and artifacts().

Every field is checked before anything is written: a misspelled or missing
field is an error, because release.yml skips a check whose setting is empty,
and a value with a line break in it would set other variables. Standard
library only: the publish job installs nothing.
"""

import argparse
import json
import re
import secrets
import sys
import tomllib
from pathlib import Path

MANIFEST = Path(__file__).resolve().parent.parent / "release" / "shipping.toml"

NAME = r"[A-Za-z0-9][A-Za-z0-9._-]*"
FILES = r"[A-Za-z0-9_./-]+(;[A-Za-z0-9_./-]+)*"
# field: (environment variable in release.yml or None, what it must look like)
FIELDS = {
    "dir": (None, r"[a-z0-9_]+"),
    "app": ("APP", r"apps/[a-z0-9_]+"),
    "board": ("BOARD", r"[a-z0-9_]+(/[a-z0-9_]+)*"),
    "radio": ("RADIO", r"core"),
    "conf": ("EXTRA_CONF", FILES),
    "overlay": ("EXTRA_OVERLAY", FILES),
    "sysbuild_conf": ("SYSBUILD_CONF", FILES),
    "transport": ("TRANSPORT", r"USB_LEGACY|USB_NEXT|UART"),
    "artifact": ("ARTIFACT", NAME),
    "artifact_ota": ("ARTIFACT_OTA", NAME),
    "package": ("PACKAGE", r"uf2|hex|dfu"),
    "offset": ("OFFSET", None),
    "assert_config": ("ASSERT_CONFIG", None),
    "assert_sysbuild": ("ASSERT_SYSBUILD", None),
}
# kind: (fields a row must have, fields it may have)
KINDS = {
    "dongle": ({"dir", "board", "radio", "transport", "artifact", "package",
                "offset", "assert_config"}, {"conf", "overlay"}),
    "matter": ({"dir", "app", "board", "conf", "overlay", "sysbuild_conf",
                "artifact", "artifact_ota", "assert_config",
                "assert_sysbuild"}, set()),
    "file": ({"artifact"}, set()),
}


class ManifestError(Exception):
    pass


def _check_asserts(where, lines, prefix):
    line_re = re.compile(rf"{prefix}[A-Za-z0-9_]+=[!-~]+|"
                         rf"# {prefix}[A-Za-z0-9_]+ is not set")
    if not isinstance(lines, list) or not lines:
        raise ManifestError(f"{where}: want a list with at least one line")
    for ln in lines:
        if not isinstance(ln, str) or not line_re.fullmatch(ln):
            raise ManifestError(f"{where}: {ln!r} is neither '{prefix}X=value' "
                                f"nor '# {prefix}X is not set'")
    symbols = [re.search(rf"{prefix}\w+", ln)[0] for ln in lines]
    for s in symbols:
        if symbols.count(s) > 1:
            raise ManifestError(f"{where}: {s} appears twice")


def _check_row(name, row):
    kind = row.get("kind")
    if kind not in KINDS:
        raise ManifestError(f"{name}: kind is {kind!r}, not one of {sorted(KINDS)}")
    must, may = KINDS[kind]
    have = set(row) - {"kind"}
    if must - have or have - must - may:
        raise ManifestError(f"{name}: missing {sorted(must - have)}, "
                            f"unknown {sorted(have - must - may)}")
    for key in have:
        value, where = row[key], f"{name}.{key}"
        if key == "offset":
            if type(value) is not int or value < 0:
                raise ManifestError(f"{where}: {value!r} is not an address")
        elif key == "assert_config":
            _check_asserts(where, value, "CONFIG_")
        elif key == "assert_sysbuild":
            _check_asserts(where, value, "SB_CONFIG_")
        elif not isinstance(value, str) or not re.fullmatch(FIELDS[key][1], value):
            raise ManifestError(f"{where}: {value!r} is not a valid value")


def load(path=MANIFEST):
    """{row name: row} in file order, each dongle row with the shared [dongle]
    settings merged in. Raises ManifestError on anything unexpected."""
    try:
        data = tomllib.loads(Path(path).read_text(encoding="utf-8"))
    except (tomllib.TOMLDecodeError, UnicodeDecodeError) as e:
        raise ManifestError(f"{path}: {e}") from e
    if set(data) != {"dongle", "image"} or not data["image"]:
        raise ManifestError(f"{path}: want a [dongle] table and [image.*] rows, "
                            f"got {sorted(data)}")
    shared = data["dongle"]
    if set(shared) != {"radio", "assert_config"}:
        raise ManifestError("[dongle]: want radio and assert_config, "
                            f"got {sorted(shared)}")
    rows = {}
    for name, row in data["image"].items():
        if not re.fullmatch(r"ship-[a-z0-9-]+", name):
            raise ManifestError(f"{name}: a row is named after its ship-* job")
        row = dict(row)
        if row.get("kind") == "dongle":
            if "radio" in row:
                raise ManifestError(f"{name}: radio belongs in [dongle]")
            row["radio"] = shared["radio"]
            row["assert_config"] = row.get("assert_config", []) + shared["assert_config"]
        _check_row(name, row)
        rows[name] = row
    names = artifacts(rows)
    for n in names:
        if n.endswith(".sha256"):
            raise ManifestError(f"{n}: that name is a checksum file's")
        if names.count(n) > 1:
            raise ManifestError(f"the file name {n} appears twice")
    dirs = [r["dir"] for r in rows.values() if "dir" in r]
    for d in dirs:
        if dirs.count(d) > 1:
            raise ManifestError(f"the build folder {d} appears twice")
    return rows


def artifacts(rows):
    """The release's file names (without the .sha256 files), in file order."""
    return [r[k] for r in rows.values() for k in ("artifact", "artifact_ota") if k in r]


def environment(row):
    """The row as release.yml's environment variables."""
    env = {}
    for key, (var, _) in FIELDS.items():
        if var is None or key not in row:
            continue
        value = row[key]
        if isinstance(value, list):
            value = "\n".join(value)
        elif isinstance(value, int):
            value = f"0x{value:x}"
        env[var] = value
    return env


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    what = ap.add_mutually_exclusive_group(required=True)
    what.add_argument("--row", help="write this row to --github-env")
    what.add_argument("--json", action="store_true", help="print every row as JSON")
    ap.add_argument("--github-env", help="the file to append to ($GITHUB_ENV)")
    ap.add_argument("--manifest", default=MANIFEST, type=Path)
    args = ap.parse_args(argv)
    if (args.row is None) != (args.github_env is None):
        ap.error("--row and --github-env go together")
    try:
        rows = load(args.manifest)
        if args.json:
            print(json.dumps([{"name": n, **r} for n, r in rows.items()], indent=1))
            return 0
        if args.row not in rows:
            raise ManifestError(f"no row {args.row!r} in {args.manifest}")
        env = environment(rows[args.row])
        delim = "EOF_" + secrets.token_hex(8)
        with open(args.github_env, "a", encoding="utf-8", newline="\n") as f:
            for var, value in env.items():
                f.write(f"{var}<<{delim}\n{value}\n{delim}\n")
    except (ManifestError, OSError) as e:
        # stdout is the JSON's; an annotation goes where the runner reads it.
        if args.row:
            print(f"::error::{e}")
        else:
            print(f"error: {e}", file=sys.stderr)
        return 1
    for var, value in env.items():
        print(f"{var}={value}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
