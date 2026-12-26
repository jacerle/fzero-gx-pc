#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
if [[ -n "${FZGX_DECOMP_DIR:-}" ]]; then
    DECOMP_DIR="$FZGX_DECOMP_DIR"
elif [[ -d "$ROOT/external/fzero-gx-decomp/src" ]]; then
    DECOMP_DIR="$ROOT/external/fzero-gx-decomp"
else
    DECOMP_DIR="/home/erlend/Projects/fzero-gx-decomp"
fi
PRESET="${FZGX_PRESET:-linux-debug}"
BUILD_DIR="$ROOT/build/$PRESET"

cd "$ROOT"

# Clear git hook env vars so sub-repo git commands target $DECOMP_DIR, not the caller's index.
unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE

# Mechanical port-boundary guardrail: upstream decomp tree must stay clean.
if [[ -d "$DECOMP_DIR/.git" ]] && [[ -n "$(git -C "$DECOMP_DIR" status --porcelain)" ]]; then
    echo "ERROR: $DECOMP_DIR has uncommitted modifications." >&2
    echo "Place port adaptations in patches/decomp/<path>.patch or src/decomp_port/." >&2
    git -C "$DECOMP_DIR" status -sb >&2
    exit 1
fi

# Fast pre-build validation: verify every downstream decomp patch applies cleanly.
if [[ -d "$DECOMP_DIR/src" ]] && [[ -d "$ROOT/patches/decomp" ]]; then
    while IFS= read -r -d '' patch_file; do
        if ! git -C "$DECOMP_DIR" apply --check --whitespace=nowarn "$patch_file"; then
            echo "ERROR: downstream patch failed dry-run apply: $patch_file" >&2
            exit 1
        fi
    done < <(find "$ROOT/patches/decomp" -name '*.patch' -type f -print0 | sort -z)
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
    cmake --preset "$PRESET" "${EXTRA_ARGS[@]}"
else
    cmake -DFZGX_WARNINGS_AS_ERRORS=ON "$BUILD_DIR" >/dev/null
fi

cmake --build --preset "$PRESET"
if [[ "$PRESET" == "linux-asan" ]]; then
    export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=0}"
    export UBSAN_OPTIONS="${UBSAN_OPTIONS:-print_stacktrace=1}"
fi
if [[ "$PRESET" == "linux-debug" || "$PRESET" == "linux-asan" ]]; then
    ctest --preset "$PRESET" --output-on-failure
else
    ctest --test-dir "$BUILD_DIR" --output-on-failure
fi
"$BUILD_DIR/fzero-gx-pc" --headless-smoke

# When local extracted retail assets exist, run a fast 60-frame headless boot to catch
# main_rel prolog, sound-bank (SndLoadBank/SndSetFx), and early GX regressions (~1.2s).
if [[ "${FZGX_SKIP_HEADLESS_BOOT:-0}" != "1" ]]; then
    BOOT_DATA_HOME=""
    if [[ -n "${XDG_DATA_HOME:-}" && -d "$XDG_DATA_HOME/fzero-gx-pc/assets/base" ]]; then
        BOOT_DATA_HOME="$XDG_DATA_HOME"
    elif [[ -d "$HOME/.var/app/io.github.fzerogx.FZeroGXPC/data/fzero-gx-pc/assets/base" ]]; then
        BOOT_DATA_HOME="$HOME/.var/app/io.github.fzerogx.FZeroGXPC/data"
    fi
    if [[ -n "$BOOT_DATA_HOME" ]]; then
        XDG_DATA_HOME="$BOOT_DATA_HOME" "$BUILD_DIR/fzero-gx-pc" --headless-boot "" "${FZGX_BOOT_FRAMES:-60}" --auto-advance
    fi
fi
