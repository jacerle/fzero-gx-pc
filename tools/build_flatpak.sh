#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MANIFEST="$ROOT_DIR/packaging/flatpak/io.github.fzerogx.FZeroGXPC.yml"
STATE_DIR="$ROOT_DIR/build/flatpak-state"
BUILD_DIR="$ROOT_DIR/build/flatpak-build"
REPO_DIR="$ROOT_DIR/build/flatpak-repo"
BUNDLE_PATH="$ROOT_DIR/build/fzero-gx-pc.flatpak"
LOG_PATH="$ROOT_DIR/build/flatpak-build.log"

mkdir -p "$ROOT_DIR/build"

echo "[flatpak] Building io.github.fzerogx.FZeroGXPC (full log: $LOG_PATH)..."
if ! flatpak-builder \
    --force-clean \
    --disable-rofiles-fuse \
    --state-dir="$STATE_DIR" \
    --repo="$REPO_DIR" \
    "$BUILD_DIR" \
    "$MANIFEST" \
    "$@" >"$LOG_PATH" 2>&1; then
    echo "[flatpak] Build failed! Last 60 lines of $LOG_PATH:" >&2
    tail -n 60 "$LOG_PATH" >&2
    exit 1
fi

flatpak build-bundle \
    "$REPO_DIR" \
    "$BUNDLE_PATH" \
    io.github.fzerogx.FZeroGXPC >>"$LOG_PATH" 2>&1

echo "[flatpak] Built bundle: $BUNDLE_PATH"
echo "[flatpak] Install: flatpak install --user --reinstall -y \"$BUNDLE_PATH\""
echo "[flatpak] Run:     flatpak run --user io.github.fzerogx.FZeroGXPC"
