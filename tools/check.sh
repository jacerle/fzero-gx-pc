#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DECOMP_DIR="${FZGX_DECOMP_DIR:-/home/erlend/Projects/fzero-gx-decomp}"
BUILD_DIR="$ROOT/build/linux-debug"

cd "$ROOT"

# Mechanical port-boundary guardrail: upstream decomp tree must stay clean.
if [[ -d "$DECOMP_DIR/.git" ]] && [[ -n "$(git -C "$DECOMP_DIR" status --porcelain)" ]]; then
    echo "ERROR: $DECOMP_DIR has uncommitted modifications." >&2
    echo "Place port adaptations in patches/decomp/<path>.patch or src/decomp_port/." >&2
    git -C "$DECOMP_DIR" status -sb >&2
    exit 1
fi

# Reconfigure if the build directory is missing or CMakeCache does not exist.
if [[ ! -f "$BUILD_DIR/CMakeCache.txt" ]]; then
    EXTRA_ARGS=(
        "-DFZGX_DECOMP_DIR=$DECOMP_DIR"
        "-DFZGX_WARNINGS_AS_ERRORS=ON"
    )
    if ! command -v g++ >/dev/null 2>&1 && [[ -x /home/linuxbrew/.linuxbrew/bin/gcc-16 ]]; then
        EXTRA_ARGS+=(
            "-DCMAKE_C_COMPILER=/home/linuxbrew/.linuxbrew/bin/gcc-16"
            "-DCMAKE_CXX_COMPILER=/home/linuxbrew/.linuxbrew/bin/g++-16"
        )
    fi
    cmake --preset linux-debug "${EXTRA_ARGS[@]}"
else
    cmake -DFZGX_WARNINGS_AS_ERRORS=ON "$BUILD_DIR" >/dev/null
fi

cmake --build --preset linux-debug
ctest --preset linux-debug --output-on-failure
"$BUILD_DIR/fzero-gx-pc" --headless-smoke
