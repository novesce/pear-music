#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Regenerate the notices after reviewing a change to the locked decoder graph."""

from collections import defaultdict
from hashlib import sha256
import json
from pathlib import Path
import re
import subprocess
import sys


ROOT = Path(__file__).resolve().parent
TARGET = "x86_64-unknown-linux-gnu"
MIT_OPTIONS = {
    "MIT", "MIT OR Apache-2.0", "Apache-2.0 OR MIT", "Unlicense OR MIT",
    "Apache-2.0 WITH LLVM-exception OR Apache-2.0 OR MIT",
}


def read(path):
    if path.is_symlink() or not path.is_file() or not 0 < path.stat().st_size <= 131072:
        raise SystemExit(f"Check the license file {path.name}")
    return "\n".join(line.rstrip() for line in path.read_text(encoding="utf-8").splitlines()).strip("\n")


def notices(package):
    """Select MIT where offered and retain additional copyright notices."""
    folder = Path(package["manifest_path"]).parent
    name, source, license_id = package["name"], package["source"], package["license"]
    git = re.fullmatch(r"git\+https://github\.com/blast1see/oadec\?rev=([a-f0-9]{40})#\1", source)
    if git and name.startswith("oadec-") and license_id == "GPL-3.0-only":
        return (
            "GPL-3.0-only", f"oadec by blast1see\nhttps://github.com/blast1see/oadec/tree/{git[1]}",
            read(folder.parent.parent / "LICENSE"),
        )
    if source == "registry+https://github.com/rust-lang/crates.io-index":
        if name == "hound" and license_id == "Apache-2.0":
            return "Apache-2.0", "Copyright (C) 2015 Ruud van Asseldonk", read(folder / "license")
        if name == "unicode-ident" and license_id == "(MIT OR Apache-2.0) AND Unicode-3.0":
            return "MIT AND Unicode-3.0", read(folder / "LICENSE-MIT"), read(folder / "LICENSE-UNICODE")
        if license_id in MIT_OPTIONS and not package["license_file"]:
            extra = [read(folder / file) for file in ("COPYRIGHT", "COPYING", "NOTICE")
                     if (folder / file).exists()]
            return "MIT", *extra, read(folder / "LICENSE-MIT")
    raise SystemExit(f"Review the license for {name} {package['version']}")


def main():
    metadata = json.loads(subprocess.check_output([
        "cargo", "metadata", "--locked", "--offline", "--format-version=1",
        "--filter-platform", TARGET,
    ], cwd=ROOT))
    sections = defaultdict(list)
    for package in metadata["packages"]:
        if package["id"] == metadata["resolve"]["root"]:
            continue
        sections[notices(package)].append(f"{package['name']} {package['version']}")

    digest = sha256((ROOT / "Cargo.lock").read_bytes()).hexdigest()
    output = [
        f"Pear Atmos third-party notices for {TARGET}",
        f"Cargo.lock SHA-256  {digest}",
        "The following notices cover the Rust dependencies for this target, including\n"
        "build dependencies. Where a dependency offers MIT as an alternative, this\n"
        "distribution uses MIT. See MIT-KEMAR-data.txt for the ear response data.",
    ]
    for (license_id, *texts), packages in sorted(sections.items(), key=lambda item: min(item[1])):
        output.extend(["=" * 72, "\n".join(sorted(packages)), license_id, *texts])
    sys.stdout.buffer.write(("\n\n".join(output) + "\n").encode("utf-8"))


if __name__ == "__main__":
    main()
