#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MANIFEST="$ROOT_DIR/packaging/flatpak/io.github.fzerogx.FZeroGXPC.yml"
STATE_DIR="$ROOT_DIR/build/flatpak-state"
BUILD_DIR="$ROOT_DIR/build/flatpak-build"
REPO_DIR="$ROOT_DIR/build/flatpak-repo"
BUNDLE_PATH="$ROOT_DIR/build/fzero-gx-pc.flatpak"
LOG_PATH="$ROOT_DIR/build/flatpak-build.log"
APP_ID="io.github.fzerogx.FZeroGXPC"

INSTALL_MODE="auto"
BUILDER_ARGS=()
for arg in "$@"; do
    case "$arg" in
        --install) INSTALL_MODE="yes" ;;
        --no-install) INSTALL_MODE="no" ;;
        *) BUILDER_ARGS+=("$arg") ;;
    esac
done

mkdir -p "$ROOT_DIR/build"

echo "[flatpak] Building $APP_ID (full log: $LOG_PATH)..."
if ! flatpak-builder \
    --force-clean \
    --disable-rofiles-fuse \
    --state-dir="$STATE_DIR" \
    --repo="$REPO_DIR" \
    "$BUILD_DIR" \
    "$MANIFEST" \
    "${BUILDER_ARGS[@]}" >"$LOG_PATH" 2>&1; then
    echo "[flatpak] Build failed! Last 60 lines of $LOG_PATH:" >&2
    tail -n 60 "$LOG_PATH" >&2
    exit 1
fi

flatpak build-bundle \
    "$REPO_DIR" \
    "$BUNDLE_PATH" \
    "$APP_ID" >>"$LOG_PATH" 2>&1

echo "[flatpak] Built bundle: $BUNDLE_PATH"

if [[ "$INSTALL_MODE" == "yes" ]] || { [[ "$INSTALL_MODE" == "auto" ]] && flatpak info --user "$APP_ID" >/dev/null 2>&1; }; then
    echo "[flatpak] Reinstalling --user $APP_ID..."
    flatpak install --user --reinstall -y "$BUNDLE_PATH" >>"$LOG_PATH" 2>&1
    echo "[flatpak] Installed --user $APP_ID."
    echo "[flatpak] Running --headless-smoke check (including librashader preset validation)..."
    flatpak run --user "$APP_ID" --headless-smoke
else
    echo "[flatpak] Install: flatpak install --user --reinstall -y \"$BUNDLE_PATH\""
fi
echo "[flatpak] Run:     flatpak run --user $APP_ID"
