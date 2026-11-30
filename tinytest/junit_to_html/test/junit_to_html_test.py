#!/usr/bin/env python3
"""Verify junit_to_html CLI HTML dashboard generation."""

from __future__ import annotations

import argparse
import pathlib
import subprocess
import sys

EXPECTED_SNIPPETS = (
    "Suite &amp;amp; One",
    ">2</div>",
    ">1</div>",
    "test-item passed",
    "test-item failed",
    "reports &amp;lt;failure&amp;gt;",
    "expected &amp;lt;actual&amp;gt;",
    "stack &amp;amp; detail",
)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", required=True, type=pathlib.Path)
    parser.add_argument("--input", required=True, type=pathlib.Path)
    parser.add_argument("--template", required=True, type=pathlib.Path)
    parser.add_argument("--output", required=True, type=pathlib.Path)
    args = parser.parse_args()

    if not args.exe.is_file():
        raise SystemExit(f"junit_to_html executable does not exist: {args.exe}")

    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.unlink(missing_ok=True)

    proc = subprocess.run(
        [
            str(args.exe),
            "--input",
            str(args.input),
            "--output",
            str(args.output),
            "--template",
            str(args.template),
            "--no-color",
        ],
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        raise SystemExit(
            f"junit_to_html failed with {proc.returncode}\n"
            f"stdout:\n{proc.stdout}\nstderr:\n{proc.stderr}"
        )

    dashboard = args.output.read_text(encoding="utf-8")
    for expected in EXPECTED_SNIPPETS:
        if expected not in dashboard:
            raise SystemExit(f"Dashboard is missing expected content: {expected}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
