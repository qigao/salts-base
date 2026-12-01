"""Generate the compact name trie from pinned Unicode 17 data."""
import argparse
import hashlib
import json
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
UNICODE_VERSION = "17.0.0"
SOURCES = ("DerivedName.txt", "NameAliases.txt")
MAX_SCALAR = 0x10FFFF
UINT16_MAX = 0xFFFF
UINT32_MAX = 0xFFFFFFFF
OFFSET_BLOCK_SIZE = 128
SCALAR_BITS = 21
SUFFIX_BITS = 3
NO_SCALAR = (1 << SCALAR_BITS) - 1
LONG_SUFFIX = (1 << SUFFIX_BITS) - 1
HEAD_SHIFT = SCALAR_BITS + SUFFIX_BITS


def records(path, digest):
    data = path.read_bytes()
    if hashlib.sha256(data).hexdigest() != digest:
        raise SystemExit(f"Unicode source hash mismatch: {path}")
    for line in data.decode("utf-8").splitlines():
        line = line.partition("#")[0].strip()
        if line:
            yield [field.strip() for field in line.split(";")]


def name_records(data_dir):
    manifest = json.loads((ROOT / "data/sources.lock.json").read_text(encoding="utf-8"))
    if manifest["version"] != UNICODE_VERSION:
        raise SystemExit(f"Expected the Unicode {UNICODE_VERSION} source lock")

    names, ranges = {}, []
    for filename in SOURCES:
        digest = manifest["files"][filename]["sha256"]
        for fields in records(data_dir / filename, digest):
            points, name = fields[:2]
            if not re.fullmatch(r"[A-Z0-9 -]+\*?", name):
                raise ValueError(f"Unexpected name alphabet: {name}")
            bounds = [int(value, 16) for value in points.split("..")]
            first, last = bounds[0], bounds[-1]
            if (len(bounds) > 2 or not (0 <= first <= last <= MAX_SCALAR)
                    or first <= 0xDFFF and last >= 0xD800):
                raise ValueError(f"Invalid scalar range for {name}: {points}")
            if name.endswith("*"):
                ranges.append((name[:-1], first, last))
            else:
                if len(bounds) != 1 or names.get(name, first) != first:
                    raise ValueError(f"Conflicting name: {name}")
                names[name] = first
    return names, ranges


def name_trie_arrays(names):
    children = [{}]
    scalars = [NO_SCALAR]
    for name, scalar in sorted(names.items()):
        node = 0
        for byte in name.encode("ascii"):
            child = children[node].get(byte)
            if child is None:
                child = len(children)
                children[node][byte] = child
                children.append({})
                scalars.append(NO_SCALAR)
            node = child
        scalars[node] = scalar

    # Breadth-first order gives each parent a contiguous, sorted child range.
    # Stop compressing an edge at any name that is a prefix of another name.
    nodes = [(0, 0, b"")]
    root_children = [0] * 128
    child_offsets, suffix_offsets, node_values = [], [], []
    suffixes = bytearray()
    for index, (node, head, suffix) in enumerate(nodes):
        child_offsets.append(len(nodes))
        suffix_offsets.append(len(suffixes))
        if len(suffixes) + len(suffix) > UINT32_MAX:
            raise ValueError("Unicode name trie suffix offsets exceed uint32_t")
        suffixes.extend(suffix)
        node_values.append((head << HEAD_SHIFT) |
                           (min(len(suffix), LONG_SUFFIX) << SCALAR_BITS) |
                           scalars[node])
        for byte, child in sorted(children[node].items()):
            if len(nodes) == UINT16_MAX:
                raise ValueError("Unicode name trie child offsets exceed uint16_t")
            tail = bytearray()
            while scalars[child] == NO_SCALAR and len(children[child]) == 1:
                tail_byte, child = next(iter(children[child].items()))
                tail.append(tail_byte)
            if index == 0:
                root_children[byte] = len(nodes)
            nodes.append((child, byte, bytes(tail)))
    child_offsets.append(len(nodes))
    suffix_offsets.append(len(suffixes))

    # One absolute suffix offset per block keeps the per-node offsets at 16 bits.
    suffix_bases = suffix_offsets[::OFFSET_BLOCK_SIZE]
    suffix_deltas = []
    for index, offset in enumerate(suffix_offsets):
        delta = offset - suffix_bases[index // OFFSET_BLOCK_SIZE]
        if delta > UINT16_MAX:
            raise ValueError("Unicode name trie suffix offset delta exceeds uint16_t")
        suffix_deltas.append(delta)

    return [
        ("uint16_t", "unicode_name_child_offsets", child_offsets),
        ("uint16_t", "unicode_name_root_children", root_children),
        ("uint32_t", "unicode_name_node_values", node_values),
        ("uint32_t", "unicode_name_suffix_bases", suffix_bases),
        ("uint16_t", "unicode_name_suffix_deltas", suffix_deltas),
        ("uint8_t", "unicode_name_suffixes", suffixes),
    ]


def c_array(c_type, name, values):
    yield f"static const {c_type} {name}[] = {{"
    columns = {"uint8_t": 16, "uint16_t": 12, "uint32_t": 8}[c_type]
    for start in range(0, len(values), columns):
        yield "  " + ", ".join(f"{value}u" for value in values[start:start + columns]) + ","
    yield "};"
    yield ""


def generate(data_dir):
    names, ranges = name_records(data_dir)
    lines = [
        "/* Generated by unicode/tools/generate_names.py. Do not edit.",
        " * Unicode 17.0.0. Data license is in unicode/data/LICENSE.txt. */",
        "",
        "enum {",
        f"  SALTS_UNICODE_MAX_NAME_BYTES = {max(map(len, names))},",
        f"  NAME_TRIE_OFFSET_BLOCK_SIZE = {OFFSET_BLOCK_SIZE}u,",
        f"  NAME_TRIE_SCALAR_MASK = 0x{NO_SCALAR:x}u,",
        f"  NAME_TRIE_SUFFIX_SHIFT = {SCALAR_BITS}u,",
        f"  NAME_TRIE_LONG_SUFFIX = {LONG_SUFFIX}u,",
        f"  NAME_TRIE_HEAD_SHIFT = {HEAD_SHIFT}u",
        "};",
        "",
    ]
    for c_type, name, values in name_trie_arrays(names):
        lines.extend(c_array(c_type, name, values))
    lines.append("static const unicode_name_range unicode_name_ranges[] = {")
    lines.extend(f'  {{"{prefix}", 0x{first:x}u, 0x{last:x}u}},'
                 for prefix, first, last in sorted(ranges))
    lines.extend(["};", ""])
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data-dir", type=Path, default=ROOT.parent / "build/unicode-data" / UNICODE_VERSION)
    parser.add_argument("--check", action="store_true", help="fail if generated data is stale")
    parser.add_argument("--stamp", type=Path, help="write a stamp after a successful check")
    args = parser.parse_args()
    if args.stamp is not None and not args.check:
        parser.error("--stamp requires --check")
    target = ROOT / "src" / "unicode_names_data.h"
    result = generate(args.data_dir)
    if args.check:
        if target.read_text(encoding="ascii") != result:
            raise SystemExit("Unicode name table is stale; run unicode/tools/generate_names.py")
        if args.stamp is not None:
            args.stamp.parent.mkdir(parents=True, exist_ok=True)
            args.stamp.write_text("ok\n", encoding="ascii")
    else:
        target.write_text(result, encoding="ascii", newline="\n")


if __name__ == "__main__":
    main()
