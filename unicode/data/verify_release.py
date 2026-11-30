#!/usr/bin/env python3
"""Verify pinned Unicode 17.0.0 re2c stdlib tables, casefold fixture, and re2c version."""

from __future__ import annotations

import argparse
import hashlib
import os
import pathlib
import re
import subprocess
import sys

EXPECTED_PROPERTIES_SHA256 = "56b5f16e4e516a598125760ee7f4fae60a5db6727b8cf3dfb5f020152ef2aa21"
EXPECTED_CATEGORIES_SHA256 = "3d0a319806e42a7b476f9d474c104f7e734c42eeab8fb36b2b82591cd55b0689"
EXPECTED_CASEFOLD_SHA256 = "370670365c3d9ab9ab852cc9f97b5bfde666909f0eab3fc599af7ce5d4a8d19d"


def sha256_lf_normalized(path: pathlib.Path) -> str:
    data = path.read_bytes().replace(b"\r\n", b"\n")
    return hashlib.sha256(data).hexdigest()


def parse_version(text: str) -> tuple[int, ...]:
    return tuple(int(part) for part in text.split("."))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--re2c-root", required=True, type=pathlib.Path)
    parser.add_argument("--re2c-exe", required=True, type=pathlib.Path)
    parser.add_argument("--stamp", required=True, type=pathlib.Path)
    args = parser.parse_args()

    props = args.re2c_root / "share/re2c/stdlib/unicode_properties.re"
    cats = args.re2c_root / "share/re2c/stdlib/unicode_categories.re"
    for table in (props, cats):
        if not table.is_file():
            raise SystemExit(f"Required Unicode 17 re2c table is missing: {table}")

    if sha256_lf_normalized(props) != EXPECTED_PROPERTIES_SHA256:
        raise SystemExit(
            "re2c Unicode property database differs from canonical Unicode 17.0.0; "
            "explicit data/API/conformance upgrade required"
        )
    if sha256_lf_normalized(cats) != EXPECTED_CATEGORIES_SHA256:
        raise SystemExit(
            "re2c Unicode category database differs from canonical Unicode 17.0.0; "
            "explicit data/API/conformance upgrade required"
        )

    casefold_header = pathlib.Path(__file__).resolve().parent.parent / "src/unicode_casefold_data.h"
    if not casefold_header.is_file():
        raise SystemExit(f"Required Unicode 17 casefold release fixture is missing: {casefold_header}")
    if sha256_lf_normalized(casefold_header) != EXPECTED_CASEFOLD_SHA256:
        raise SystemExit(
            "Generated Unicode 17 Default Full Case Folding table differs from "
            "its qualified immutable fixture; rerun generator and qualify changes"
        )

    proc = subprocess.run(
        [str(args.re2c_exe), "--version"],
        capture_output=True,
        text=True,
        check=False,
    )
    output = (proc.stdout or "").strip()
    match = re.search(r"re2c ([0-9]+\.[0-9]+(?:\.[0-9]+)?)", output)
    if proc.returncode != 0 or not match:
        raise SystemExit(f"Cannot determine re2c version for Salts::Unicode: {output!r}")

    version = match.group(1)
    if parse_version(version) < (4, 6):
        raise SystemExit(f"Salts::Unicode requires re2c 4.6 or newer (found {version})")

    actual_exe = os.path.realpath(args.re2c_exe)
    actual_root = os.path.realpath(args.re2c_root)
    if os.path.commonpath([actual_root, actual_exe]) != actual_root:
        raise SystemExit(f"re2c executable does not belong to RE2C_ROOT: {args.re2c_exe}")

    args.stamp.parent.mkdir(parents=True, exist_ok=True)
    args.stamp.write_text("ok\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
