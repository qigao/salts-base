"""Read the Slate checksum lock used by the Unicode table generators."""

from pathlib import Path
import re


def load_fixture_digests(version: str) -> dict[str, str]:
    lock = Path(__file__).resolve().parents[1] / "data" / f"fixtures-{version}.sha256"
    digests = {}
    for number, line in enumerate(lock.read_text(encoding="ascii").splitlines(), 1):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        entry = re.fullmatch(r"([0-9a-fA-F]{64})\s+\*?([A-Za-z][A-Za-z0-9-]*\.txt)", line)
        if entry is None:
            raise SystemExit(f"{lock}:{number}: invalid checksum entry")
        digest, name = entry.groups()
        if name in digests:
            raise SystemExit(f"{lock}:{number}: duplicate checksum for {name}")
        digests[name] = digest.lower()
    return digests
