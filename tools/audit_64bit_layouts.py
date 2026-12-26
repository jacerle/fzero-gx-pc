#!/usr/bin/env python3
"""Static 64-bit offset/layout hazard auditor for fzero-gx-decomp TUs.

Compares 32-bit PPC struct sizes from CHECK_SIZE() against 64-bit DWARF sizes
in the built debug libraries, and scans the effective decomp source tree
(preferring patched files in build/<preset>/decomp_overlay/) for common
32-vs-64-bit offset, pointer-arithmetic, file-cast, and truncation hazards.
"""

from __future__ import annotations

import argparse
import pathlib
import re
import subprocess
import sys
from collections import defaultdict

SCALAR_TYPES = {
    "u8", "s8", "u16", "s16", "u32", "s32", "u64", "s64", "f32", "f64",
    "char", "short", "int", "long", "float", "double", "void",
    "unsigned", "signed", "BOOL", "size_t", "uintptr_t", "intptr_t",
}

RE_CHECK_SIZE = re.compile(r"\bCHECK_SIZE\s*\(\s*([A-Za-z_]\w*)\s*,\s*(0x[0-9A-Fa-f]+|\d+)\s*\)")
RE_DW_TAG = re.compile(r"^\s*<\d+><[0-9a-f]+>: Abbrev Number: \d+ \((DW_TAG_\w+)\)")
RE_DW_ATTR = re.compile(r"^\s*<[0-9a-f]+>\s+(DW_AT_\w+)\s*:\s*(.+)$")

# Raw byte-offset pointer arithmetic: ((u8 *)x + 0x20), ((u8 *)x)[0x18], (char *)x + 0x10
RE_BYTE_OFFSET = re.compile(
    r"\(\s*(?:const\s+)?(?:u8|s8|char|unsigned\s+char|signed\s+char)\s*\*\s*\)\s*"
    r"([A-Za-z_][\w.>\-\[\]]*)\s*(?:\)\s*\[|\+\s*(0x[0-9A-Fa-f]+|\d+)|-\s*(0x[0-9A-Fa-f]+|\d+))"
)

# (StructType *)expr - 1  (the OSResizeAllocFileLine Cell* - 1 bug class)
RE_PTR_MINUS_ONE = re.compile(
    r"\(\s*(?:const\s+)?(?:struct\s+)?([A-Za-z_]\w*)\s*\*\s*\)\s*([A-Za-z_][\w.>\-\[\]()]*)\s*-\s*1\b"
)

# Direct 32-bit pointer truncation casts: (u32)&x, (u32)((u8 *)x), (s32)ptr
RE_PTR_TRUNC = re.compile(
    r"\(\s*(?:u32|s32|int|unsigned\s+int|unsigned)\s*\)\s*(?:&\s*[A-Za-z_]\w*|\(\s*(?:const\s+)?(?:u8|s8|char|void)\s*\*\s*\))"
)

# Binary read / archive pointer cast directly to a struct type
RE_FILE_READ_CALL = re.compile(
    r"\b(?:alloc_read|archive_try_alloc_read|archive_open_start_addr|av_file_read|DVDRead(?:Prio|Async|AsyncPrio)?)\s*\("
)

# Bitmask-named variable used as an array index (e.g. lods[profile_state.rob_lod_mask],
# where 0x80000000 * sizeof(elem) wrapped to 0 on 32-bit PPC but faults at +48 GiB on 64-bit)
RE_MASK_INDEX = re.compile(
    r"\[\s*(?:[A-Za-z_][\w.>\-]*\.)?(?:rob_lod_mask|lod_mask|color_mask)\s*\]"
)


def iter_effective_files(decomp_dir: pathlib.Path, overlay_dir: pathlib.Path, subdir: str):
    """Yield (rel_path, effective_path, is_patched) for every .c/.h under subdir."""
    base = decomp_dir / subdir
    if not base.is_dir():
        return
    for src_path in sorted(base.rglob("*")):
        if src_path.suffix not in (".c", ".h"):
            continue
        rel = src_path.relative_to(decomp_dir)
        patched = overlay_dir / rel
        if patched.is_file():
            yield rel, patched, True
        else:
            yield rel, src_path, False


def collect_check_sizes(decomp_dir: pathlib.Path, overlay_dir: pathlib.Path) -> dict[str, tuple[int, str]]:
    """Parse CHECK_SIZE(Type, ppc_bytes) across decomp include/ and src/."""
    sizes: dict[str, tuple[int, str]] = {}
    for sub in ("include", "src"):
        for rel, path, _ in iter_effective_files(decomp_dir, overlay_dir, sub):
            text = path.read_text(errors="replace")
            for m in RE_CHECK_SIZE.finditer(text):
                tname = m.group(1)
                val = int(m.group(2), 0)
                sizes[tname] = (val, str(rel))
    return sizes


def collect_dwarf_struct_sizes(binary: pathlib.Path) -> dict[str, int]:
    """Extract DW_TAG_structure_type byte sizes from a debug ELF via readelf."""
    if not binary.is_file():
        return {}
    proc = subprocess.run(
        ["readelf", "--debug-dump=info", str(binary)],
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        return {}

    sizes: dict[str, int] = {}
    in_struct = False
    cur_name: str | None = None
    cur_size: int | None = None

    def flush():
        if cur_name and cur_size is not None:
            sizes[cur_name] = cur_size

    for line in proc.stdout.splitlines():
        tm = RE_DW_TAG.match(line)
        if tm:
            if in_struct:
                flush()
            in_struct = tm.group(1) == "DW_TAG_structure_type"
            cur_name = None
            cur_size = None
            continue
        if not in_struct:
            continue
        am = RE_DW_ATTR.match(line)
        if not am:
            continue
        attr, val = am.group(1), am.group(2).strip()
        if attr == "DW_AT_name":
            # Format: "(indirect string, offset: 0x...): StructName" or "StructName"
            cur_name = val.split(":")[-1].strip()
        elif attr == "DW_AT_byte_size":
            try:
                cur_size = int(val.split()[0], 0)
            except ValueError:
                pass
    if in_struct:
        flush()
    return sizes


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--decomp-dir", default="/home/erlend/Projects/fzero-gx-decomp")
    ap.add_argument("--build-dir", default="build/linux-debug")
    ap.add_argument("--category", choices=["all", "grown", "byte-offset", "ptr-minus-1", "file-cast", "ptr-trunc", "mask-index"],
                    default="all")
    ap.add_argument("--limit", type=int, default=40, help="Max items printed per category (0 = unlimited)")
    args = ap.parse_args()

    decomp_dir = pathlib.Path(args.decomp_dir)
    build_dir = pathlib.Path(args.build_dir)
    overlay_dir = build_dir / "decomp_overlay"
    binary = build_dir / "fzero-gx-pc"

    if not decomp_dir.is_dir():
        print(f"ERROR: decomp dir not found: {decomp_dir}", file=sys.stderr)
        return 1

    check_sizes = collect_check_sizes(decomp_dir, overlay_dir)
    dwarf_sizes = collect_dwarf_struct_sizes(binary)

    grown: dict[str, tuple[int, int, str]] = {}
    for tname, (ppc_sz, rel) in check_sizes.items():
        host_sz = dwarf_sizes.get(tname)
        if host_sz is not None and host_sz != ppc_sz:
            grown[tname] = (ppc_sz, host_sz, rel)

    grown_re = (
        re.compile(r"\(\s*(?:const\s+)?(?:struct\s+)?(" + "|".join(re.escape(k) for k in sorted(grown, key=len, reverse=True)) + r")\s*\*\*?\s*\)")
        if grown
        else None
    )

    byte_offsets: list[tuple[str, int, str, bool]] = []
    ptr_minus_ones: list[tuple[str, int, str, bool]] = []
    ptr_truncs: list[tuple[str, int, str, bool]] = []
    file_casts: list[tuple[str, int, str, str, bool]] = []
    mask_indices: list[tuple[str, int, str, bool]] = []

    for rel, path, patched in iter_effective_files(decomp_dir, overlay_dir, "src"):
        if path.suffix != ".c":
            continue
        lines = path.read_text(errors="replace").splitlines()
        for idx, line in enumerate(lines, start=1):
            stripped = line.strip()
            if stripped.startswith(("//", "/*", "*")):
                continue
            if RE_BYTE_OFFSET.search(line):
                byte_offsets.append((str(rel), idx, stripped, patched))
            m_pm1 = RE_PTR_MINUS_ONE.search(line)
            if m_pm1 and m_pm1.group(1) not in SCALAR_TYPES:
                ptr_minus_ones.append((str(rel), idx, stripped, patched))
            if RE_PTR_TRUNC.search(line):
                ptr_truncs.append((str(rel), idx, stripped, patched))
            if RE_MASK_INDEX.search(line):
                mask_indices.append((str(rel), idx, stripped, patched))
            if grown_re and RE_FILE_READ_CALL.search(line):
                # Check this line and the next 2 lines for a cast to a grown struct type
                window = "\n".join(lines[max(0, idx - 2):min(len(lines), idx + 2)])
                gm = grown_re.search(window)
                if gm:
                    file_casts.append((str(rel), idx, gm.group(1), stripped, patched))

    def show_list(title: str, items: list, fmt):
        print(f"\n=== {title} ({len(items)}) ===")
        shown = items if args.limit == 0 else items[:args.limit]
        for item in shown:
            print(" ", fmt(item))
        if args.limit and len(items) > args.limit:
            print(f"  ... ({len(items) - args.limit} more; pass --limit 0 to show all)")

    if args.category in ("all", "grown"):
        grown_items = sorted(grown.items(), key=lambda kv: (kv[1][1] - kv[1][0]), reverse=True)
        show_list(
            "CHECK_SIZE structs that grew on 64-bit (PPC -> x86_64)",
            grown_items,
            lambda kv: f"{kv[0]}: 0x{kv[1][0]:X} ({kv[1][0]}) -> 0x{kv[1][1]:X} ({kv[1][1]}) [+{kv[1][1] - kv[1][0]} B] ({kv[1][2]})",
        )

    if args.category in ("all", "ptr-minus-1"):
        show_list(
            "(Struct *)ptr - 1 pointer arithmetic",
            ptr_minus_ones,
            lambda x: f"{x[0]}:{x[1]}{' [patched]' if x[3] else ''}: {x[2]}",
        )

    if args.category in ("all", "byte-offset"):
        show_list(
            "Raw byte-offset pointer arithmetic ((u8|s8|char *)expr +/- const or [const])",
            byte_offsets,
            lambda x: f"{x[0]}:{x[1]}{' [patched]' if x[3] else ''}: {x[2]}",
        )

    if args.category in ("all", "file-cast"):
        show_list(
            "Binary file/archive reads cast to a grown 64-bit struct",
            file_casts,
            lambda x: f"{x[0]}:{x[1]}{' [patched]' if x[4] else ''} [{x[2]}]: {x[3]}",
        )

    if args.category in ("all", "ptr-trunc"):
        show_list(
            "Explicit 32-bit casts of pointer expressions",
            ptr_truncs,
            lambda x: f"{x[0]}:{x[1]}{' [patched]' if x[3] else ''}: {x[2]}",
        )

    if args.category in ("all", "mask-index"):
        show_list(
            "Bitmask variables used as array subscripts (32-bit wraparound hazard)",
            mask_indices,
            lambda x: f"{x[0]}:{x[1]}{' [patched]' if x[3] else ''}: {x[2]}",
        )

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
