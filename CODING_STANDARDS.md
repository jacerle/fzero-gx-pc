# Coding Standards (Review Reference)

Mechanical compiler checks (`-Wall -Wextra -Wpedantic`, `-Werror=pointer-to-int-cast`, `-Werror=int-to-pointer-cast`, `-Werror=implicit-function-declaration`, `-Werror=incompatible-pointer-types`, `-Werror=int-conversion`) are enforced by `CMakeLists.txt` and `./tools/check.sh`. This file covers judgement calls for code review.

## Downstream Overlays
- Keep `/home/erlend/Projects/fzero-gx-decomp` untouched. Every port-specific change to a decomp TU lives in `patches/decomp/<relative-path>.patch` or `src/decomp_port/`.
- Keep each `.patch` minimal and focused on 64-bit/host-endian portability or documented retail crash guards (`PLATFORM_BOUNDARY.md`).

## Native Dolphin SDK (`src/sdk/`)
- Match upstream signatures from `/home/erlend/Projects/fzero-gx-decomp/include/dolphin/` and `include/dol/` directly; add declarations to `include/fzgx_port/dolphin_sdk.h` only when upstream omits them.
- Route asynchronous completions (DMA, DVD, CARD, ARQ) through `fzgx_sdk_defer()` and pump them at wait/poll points via `fzgx_sdk_pump()` so critical sections under `OSDisableInterrupts()` match retail behavior.
- Provide a reset helper (e.g. `fzgx_ar_reset()`, `fzgx_rel_reset()`) for stateful SDK subsystems so unit tests and repeated boots start clean.

## Testing & Commits
- Add unit tests in `tests/` for every new SDK subsystem, GX decoder path, or asset converter.
- Commit each completed phase only after `./tools/check.sh` passes cleanly with zero warnings in port-owned code.
