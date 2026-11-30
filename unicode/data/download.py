#!/usr/bin/env python3
"""Download, verify, and extract pinned Unicode 17.0.0 data files."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import pathlib
import sys
import tempfile
import urllib.request
import zipfile

LOCK_FILE = pathlib.Path(__file__).resolve().with_name("sources.lock.json")


def sha256_file(path: pathlib.Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def load_manifest() -> dict:
    return json.loads(LOCK_FILE.read_text(encoding="utf-8"))


def touch_stamp(stamp: pathlib.Path) -> None:
    stamp.parent.mkdir(parents=True, exist_ok=True)
    stamp.write_text("ok\n", encoding="utf-8")


def ensure_file(name: str, data_dir: pathlib.Path, manifest: dict, offline_only: bool) -> None:
    entry = manifest["files"].get(name)
    if entry is None:
        raise SystemExit(f"Unknown Unicode fixture in sources.lock.json: {name}")
    expected = entry["sha256"].lower()
    url = entry["url"]

    data_dir.mkdir(parents=True, exist_ok=True)
    dest = data_dir / name
    if dest.exists():
        actual = sha256_file(dest)
        if actual != expected:
            raise SystemExit(
                f"Unicode cache hash mismatch: {dest}; expected {expected}, got {actual}. "
                "Remove the invalid file and restore it again."
            )
        return

    if offline_only or os.environ.get("QIGAO_PREPARED_INPUTS", "").strip():
        raise SystemExit(f"Unicode input was not supplied by the CI preparation job: {name}")

    print(f"Downloading Unicode {manifest['version']} {name}", flush=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{name}.", suffix=".download", dir=str(data_dir))
    tmp_path = pathlib.Path(tmp_name)
    try:
        with os.fdopen(fd, "wb") as out:
            req = urllib.request.Request(url, headers={"User-Agent": "salts-base-unicode-fetch/1.0"})
            with urllib.request.urlopen(req, timeout=180) as resp:
                while True:
                    chunk = resp.read(65536)
                    if not chunk:
                        break
                    out.write(chunk)
        actual = sha256_file(tmp_path)
        if actual != expected:
            raise SystemExit(
                f"Unicode download hash mismatch: {url}; expected {expected}, got {actual}"
            )
        os.replace(tmp_path, dest)
    except BaseException:
        tmp_path.unlink(missing_ok=True)
        raise


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data-dir", type=pathlib.Path)
    parser.add_argument("--download-all", action="store_true")
    parser.add_argument("--verify-archive", type=pathlib.Path)
    parser.add_argument("--verify-fixture")
    parser.add_argument("--extract-ucd", type=pathlib.Path)
    parser.add_argument("--out-dir", type=pathlib.Path)
    parser.add_argument("--files", nargs="*")
    parser.add_argument("--stamp", type=pathlib.Path)
    args = parser.parse_args()

    manifest = load_manifest()

    if args.verify_archive is not None:
        if args.stamp is None:
            raise SystemExit("--stamp is required with --verify-archive")
        expected = manifest["archives"]["UCD.zip"]["sha256"].lower()
        actual = sha256_file(args.verify_archive)
        if actual != expected:
            raise SystemExit(
                f"Unicode archive hash mismatch: {args.verify_archive}; "
                f"expected {expected}, got {actual}"
            )
        touch_stamp(args.stamp)
        return 0

    if args.extract_ucd is not None:
        if args.out_dir is None or not args.files:
            raise SystemExit("--out-dir and --files are required with --extract-ucd")
        args.out_dir.mkdir(parents=True, exist_ok=True)
        with zipfile.ZipFile(args.extract_ucd, "r") as zf:
            for member in args.files:
                dest = args.out_dir / pathlib.Path(member).name
                dest.write_bytes(zf.read(member))
        return 0

    if args.verify_fixture is not None:
        if args.data_dir is None or args.stamp is None:
            raise SystemExit("--data-dir and --stamp are required with --verify-fixture")
        ensure_file(args.verify_fixture, args.data_dir, manifest, offline_only=True)
        touch_stamp(args.stamp)
        return 0

    if args.download_all:
        if args.data_dir is None:
            raise SystemExit("--data-dir is required with --download-all")
        for name in manifest["files"]:
            ensure_file(name, args.data_dir, manifest, offline_only=False)
        return 0

    parser.print_help(sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main())
