#!/usr/bin/env python3
"""Normalize Unicode release inputs and check the selected re2c executable."""

from __future__ import annotations

import argparse
import pathlib
import re
import subprocess
import sys

def normalize_inputs(re2c_root: pathlib.Path, output: pathlib.Path) -> None:
    stdlib = re2c_root / "share/re2c/stdlib"
    casefold = pathlib.Path(__file__).resolve().parents[1] / "src/unicode_casefold_data.h"
    output.mkdir(parents=True, exist_ok=True)
    for source in (stdlib / "unicode_properties.re", stdlib / "unicode_categories.re", casefold):
        (output / source.name).write_bytes(source.read_bytes().replace(b"\r\n", b"\n"))


def verify_re2c(re2c_root: pathlib.Path, executable: pathlib.Path) -> int:
    if not executable.resolve().is_relative_to(re2c_root.resolve()):
        raise SystemExit(f"re2c executable does not belong to RE2C_ROOT: {executable}")
    proc = subprocess.run(
        [str(executable), "--version"],
        stdout=subprocess.PIPE,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        return proc.returncode
    output = proc.stdout.strip()
    match = re.search(r"re2c ([0-9]+\.[0-9]+(?:\.[0-9]+)?)", output)
    if not match:
        raise SystemExit(f"Cannot determine re2c version for Salts::Unicode: {output!r}")

    version = match.group(1)
    if tuple(map(int, version.split("."))) < (4, 6):
        raise SystemExit(f"Salts::Unicode requires re2c 4.6 or newer (found {version})")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--re2c-root", required=True, type=pathlib.Path)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--normalize-to", type=pathlib.Path)
    mode.add_argument("--re2c-exe", type=pathlib.Path)
    args = parser.parse_args()

    if args.re2c_exe is not None:
        return verify_re2c(args.re2c_root, args.re2c_exe)
    normalize_inputs(args.re2c_root, args.normalize_to)
    return 0


if __name__ == "__main__":
    sys.exit(main())
