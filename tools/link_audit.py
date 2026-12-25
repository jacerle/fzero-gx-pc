#!/usr/bin/env python3
"""Audit remaining undefined symbols across all built fzgx_* static libraries."""

import argparse
import glob
import pathlib
import subprocess
import sys

IGNORED_PREFIXES = ("_Z", "SDL_", "ZSTD_", "vk", "dl", "pthread", "__", "std", "av_", "avcodec_", "avformat_", "sws_", "swr_")
LIBC_IGNORE = {
    "_GLOBAL_OFFSET_TABLE_", "_Unwind_Resume", "abort", "acos", "acosf", "asin", "asinf",
    "atan", "atan2", "atan2f", "atanf", "atof", "atoi", "calloc", "ceil", "ceilf", "cos", "cosf",
    "exp", "expf", "fabs", "fabsf", "fclose", "fflush", "fmod", "fmodf", "fopen", "fprintf",
    "fputc", "fread", "free", "fseek", "ftell", "fwrite", "ldexp", "ldexpf", "log", "log10",
    "log10f", "logf", "malloc", "memcmp", "memcpy", "memmove", "memset", "pow", "powf", "printf",
    "putchar", "puts", "qsort", "rand", "realloc", "sin", "sinf", "snprintf", "sprintf", "sqrt",
    "sqrtf", "srand", "sscanf", "stderr", "stdin", "stdout", "strcat", "strchr", "strcmp",
    "strcpy", "strlen", "strncat", "strncmp", "strncpy", "strrchr", "strstr", "strtod", "strtol",
    "tan", "tanf", "tolower", "toupper", "vfprintf", "vsnprintf", "vsprintf",
}


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--build-dir", default="build/linux-debug")
    ap.add_argument("--category", choices=["gx", "audio", "other", "all"], default=None,
                    help="Print all symbols in a category")
    args = ap.parse_args()

    libs = sorted(glob.glob(str(pathlib.Path(args.build_dir) / "libfzgx_*.a")))
    if not libs:
        print(f"No libfzgx_*.a found in {args.build_dir}; run tools/check.sh first.", file=sys.stderr)
        return 1

    defined: set[str] = set()
    undef: set[str] = set()
    for lib in libs:
        for line in subprocess.run(["nm", "--defined-only", lib], capture_output=True, text=True, check=True).stdout.splitlines():
            parts = line.split()
            if len(parts) >= 3 and parts[1] in ("T", "D", "B", "R", "W", "V", "C"):
                defined.add(parts[2])
        for line in subprocess.run(["nm", "-u", lib], capture_output=True, text=True, check=True).stdout.splitlines():
            parts = line.split()
            if len(parts) >= 2:
                undef.add(parts[-1])

    missing = sorted(
        s for s in (undef - defined)
        if s not in LIBC_IGNORE and not s.startswith(IGNORED_PREFIXES)
    )
    gx = [s for s in missing if s.startswith("GX")]
    audio = [s for s in missing if s.startswith(("Snd", "ADX", "AHX", "AX", "MIX", "SND", "LSC_", "SJ", "SVM_", "SFA_", "JpegDec"))]
    other = [s for s in missing if s not in gx and s not in audio]

    print(f"Libraries: {len(libs)} | Defined: {len(defined)} | Missing game/SDK symbols: {len(missing)}")
    print(f"  gx:    {len(gx)}")
    print(f"  audio: {len(audio)}")
    print(f"  other: {len(other)}")

    groups = {"gx": gx, "audio": audio, "other": other}
    if args.category == "all":
        for name, syms in groups.items():
            print(f"\n[{name}] ({len(syms)}):")
            for s in syms:
                print(f"  {s}")
    elif args.category:
        syms = groups[args.category]
        print(f"\n[{args.category}] ({len(syms)}):")
        for s in syms:
            print(f"  {s}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
