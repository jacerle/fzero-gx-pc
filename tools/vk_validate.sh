#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BIN="${FZGX_BIN:-$ROOT/build/linux-debug/fzero-gx-pc}"
SECONDS_TO_RUN="${1:-18}"

if [[ ! -x "$BIN" ]]; then
    echo "ERROR: binary not found or not executable: $BIN" >&2
    echo "Run ./tools/check.sh first to build build/linux-debug/fzero-gx-pc." >&2
    exit 1
fi

TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/fzgx_vk_validate.XXXXXX")"
trap 'rm -rf "$TMP_DIR"' EXIT

# Locate Khronos Vulkan validation layer (system manifest or Steam runtime fallback).
LAYER_ENV=()
if ! vulkaninfo --summary 2>/dev/null | grep -q "VK_LAYER_KHRONOS_validation"; then
    VAL_SO=""
    for cand in \
        "$HOME/.local/share/Steam/steamrt64/libVkLayer_khronos_validation.so" \
        "/var/home/$USER/.local/share/Steam/steamrt64/libVkLayer_khronos_validation.so" \
        "/usr/lib64/libVkLayer_khronos_validation.so" \
        "/usr/lib/x86_64-linux-gnu/libVkLayer_khronos_validation.so"; do
        if [[ -f "$cand" ]]; then
            VAL_SO="$cand"
            break
        fi
    done
    if [[ -z "$VAL_SO" ]]; then
        echo "ERROR: VK_LAYER_KHRONOS_validation not found on system." >&2
        exit 1
    fi
    mkdir -p "$TMP_DIR/vk_layers"
    cat > "$TMP_DIR/vk_layers/VkLayer_khronos_validation.json" <<EOF
{
    "file_format_version" : "1.2.0",
    "layer" : {
        "name": "VK_LAYER_KHRONOS_validation",
        "type": "GLOBAL",
        "library_path": "$VAL_SO",
        "api_version": "1.3.280",
        "implementation_version": "1",
        "description": "Khronos Validation Layer"
    }
}
EOF
    LAYER_ENV+=("VK_ADD_LAYER_PATH=$TMP_DIR/vk_layers")
fi

# Resolve extracted retail assets and copy user config with fullscreen disabled.
DATA_HOME="${XDG_DATA_HOME:-}"
if [[ -z "$DATA_HOME" || ! -d "$DATA_HOME/fzero-gx-pc/assets/base" ]]; then
    if [[ -d "$HOME/.var/app/io.github.fzerogx.FZeroGXPC/data/fzero-gx-pc/assets/base" ]]; then
        DATA_HOME="$HOME/.var/app/io.github.fzerogx.FZeroGXPC/data"
    elif [[ -d "$HOME/.local/share/fzero-gx-pc/assets/base" ]]; then
        DATA_HOME="$HOME/.local/share"
    else
        echo "ERROR: extracted retail assets not found under XDG_DATA_HOME or Flatpak data dir." >&2
        exit 1
    fi
fi

mkdir -p "$TMP_DIR/config/fzero-gx-pc"
SRC_CFG=""
for cand in \
    "$HOME/.var/app/io.github.fzerogx.FZeroGXPC/config/fzero-gx-pc/config.json" \
    "$HOME/.config/fzero-gx-pc/config.json"; do
    if [[ -f "$cand" ]]; then
        SRC_CFG="$cand"
        break
    fi
done
if [[ -n "$SRC_CFG" ]]; then
    sed 's/"fullscreen": true/"fullscreen": false/' "$SRC_CFG" > "$TMP_DIR/config/fzero-gx-pc/config.json"
fi

LOG_FILE="$TMP_DIR/vk_validate.log"
echo "[vk-validate] Running $BIN --boot for ${SECONDS_TO_RUN}s with VK_LAYER_KHRONOS_validation..."
timeout "$SECONDS_TO_RUN" env \
    "${LAYER_ENV[@]}" \
    VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
    XDG_CONFIG_HOME="$TMP_DIR/config" \
    XDG_DATA_HOME="$DATA_HOME" \
    "$BIN" --boot > "$LOG_FILE" 2>&1 || true

if grep -qE "VUID-|Validation Error|radv.*fault|radv/amdgpu:" "$LOG_FILE"; then
    echo "[vk-validate] FAILED — Vulkan validation / driver errors detected:" >&2
    grep -E "VUID-|Validation Error|radv.*fault|radv/amdgpu:" "$LOG_FILE" \
        | sed -E 's/0x[0-9a-f]+/0xHEX/g' | sort | uniq -c | head -n 30 >&2
    exit 1
fi

echo "[vk-validate] PASSED (0 Vulkan validation errors in ${SECONDS_TO_RUN}s)."
