# Coding Standards (Review Reference)

Mechanical checks (`-Wall -Wextra -Wpedantic -Werror` on port code via `FZGX_WARNINGS_AS_ERRORS=ON`, 64-bit C hazards on decomp TUs, and verifying `/home/erlend/Projects/fzero-gx-decomp` is unmodified) are enforced by `CMakeLists.txt` and `./tools/check.sh`. This file covers judgement calls for code review.

## Downstream Overlays
- Keep each `patches/decomp/<relative-path>.patch` minimal and focused on 64-bit/host-endian portability or documented retail crash guards (`PLATFORM_BOUNDARY.md`).
- Replace hardcoded 32-bit byte-offset indexing (`((u8 *)ptr)[0x...]`) into pointer-bearing decomp structs with named struct fields so 64-bit pointer growth never silently reads the wrong member.
- Patch single-threaded busy-waits on interrupt/AX/VI callback flags with `OSGetTick()` timeouts (e.g. `sound_wait_callback()`) to invoke or pump the callback synchronously instead of spinning into timeout/restart paths.
- Keep paired display-mode queries in lockstep (e.g. `screen_is_wide()` and `screen_get_mode()` in `prog.c.patch`) so widescreen UI placement and `SPRITE_WIDE_ANCHOR` scaling agree.
- Preserve signed integer types when adding div-by-zero guards to decomp expressions (e.g. `s32 rc` for `-960 / rc` in `sasnd_voice.c.patch`) so negative numerators stay signed, and return `""` instead of `NULL` from string helpers passed to `sprintf("%s...")` to match PowerPC/MSL instead of glibc's `"(null)"`.
- Guard floating-point-to-integer array indices (such as `ord_tbl.c` depth buckets) with `!(v >= 0.0f)` and upper-bound checks before casting to `s32`, because `NaN`/`Inf` casts to `INT32_MIN` on x86-64 and bypasses upper-bound-only clamps.
- Check decomp callers of `void *` out-parameter functions (e.g. `car_get_pos(idx, &out)`) for undersized stack locals (`u32` instead of `Vec3`), which silently smash the stack under `-fstack-protector-strong`.

## Native Dolphin SDK (`src/sdk/`) & GX Bridge (`src/video/`)
- Match upstream signatures from `/home/erlend/Projects/fzero-gx-decomp/include/dolphin/` and `include/dol/` directly; add declarations to `include/fzgx_port/dolphin_sdk.h` only when upstream omits them.
- Route asynchronous completions (DMA, DVD, CARD, ARQ) through `fzgx_sdk_defer()` and pump them at wait/poll points via `fzgx_sdk_pump()` so critical sections under `OSDisableInterrupts()` match retail behavior.
- Provide a reset helper (e.g. `fzgx_ar_reset()`, `fzgx_rel_reset()`) for stateful SDK subsystems so unit tests and repeated boots start clean.
- Match GameCube GX hardware semantics rather than OpenGL defaults (CW front-face winding under Y-flipped Vulkan projection, `GX_TF_I4`/`GX_TF_I8` alpha=`I` including EFB copies, full `cmode0`/`cmode1` blend factors and `GXSetDstAlpha`, `GXSetCopyClear` propagation on both initial frame clears and `GXCopyTex`, per-draw viewport/scissor scaled by `GXSetDispCopySrc` EFB size, per-vertex `GX_VA_PNMTXIDX` transforms for stitched meshes, XF `TEXMTX`/`PTTEXMTX` and `TEXGEN` evaluation, 8-light XF `0x0600..0x067F` + independent `COLOR0/1CNTRL` and `ALPHA0/1CNTRL` (`0x100E..0x1011`) lighting with TEV `ras_chan` routing, TEV compare ops when `bias == 3`, retail `GXInit.c` register defaults such as `tevKsel` swap tables and `cmode0`/`zmode` `color_update`/`alpha_update`/`dither`, Hor+-wide perspective clear quads in `render_fill_view`, `GENMODE` (`0x00`) as sole authority for TEV stage count, flushing queued FIFO commands before sideband texture/state binds, and routing display lists through `GXCallDisplayList` instead of 32-bit `0x40` FIFO packets).
- Never dereference `image_ptr` inside `GXInitTexObj*` (buffers may be uninitialized, EFB targets, or populated later), and always pass the resolved host pointer (`s_tex_ptrs[handle_id]`, never a synthetic `GXGetTexObjData` handle) to `fzgx_gx_register_texture`.
- Key live Vulkan texture, EFB target, and descriptor-set caches by per-handle generation, pre-ensure all `EfbCopy` targets before recording draws, defer-retire replaced GPU resources per `kFramesInFlight` slot (never call `vkDeviceWaitIdle()` or `vkResetDescriptorPool()` mid-command-buffer), evict `live_mat_cache_` before `live_mat_desc_pool_` exhaustion, and coalesce contiguous identical-state GX draws so heap-reused TPLs, dynamic boost/screen EFB copies, long sessions, and dense GMA display lists never drop draws or trigger in-flight Vulkan hazards.
- Drive AuxA/AuxB FX buses (`__AXProcessAux()` + wet return mix) in `src/sdk/ax_dsp_host.c`, step batched 160-sample (5 ms @ 32 kHz) `sasnd` frames deterministically instead of via wall-clock `OSGetTick()` deltas, and maintain a jitter pre-buffer in `AudioEngine` so async SDL3 callbacks never starve between 59.94 Hz `VIWaitForRetrace()` bursts.
- Flush CPU-side writes to registered GX texture buffers via `DCStoreRange()`/`DCFlushRange()` so `fzgx_gx_invalidate_tex_ptr()` bumps the live texture generation for Vulkan re-upload.

## Host-Order Asset Converters (`src/decomp_port/converters/`)
- Verify binary table header widths (`u8` vs `u32`), inclusive `0..last_index` bounds (`last_index + 1` entries, as in `SndBank` wave/track/seq/fx tables), enum values, and record layouts against upstream headers and retail assets, and deduplicate shared record offsets so in-place byte-swaps are never applied twice.

## Host Subsystems (Input & Shaders)
- Route all host gamepad rumble through `RumbleLimiter` (`src/input/rumble_limiter.hpp`) so `PADControlMotor` 60 Hz repeats and `RUMBLE_HALF` PWM stay rate-limited and deduplicated while stops go out immediately; honour `ControllerPortConfig::rumble_enabled` and resolve the port's bound `SDL_JoystickID`.
- Keep `ControllerPortConfig::button_map` sentinels distinct (`kButtonMapDefault = -1` vs `kButtonMapUnbound = -2`, since `SDL_GAMEPAD_BUTTON_INVALID == -1`) and resolve gamepad mappings through `resolve_mapped_sdl_button()`.
- Route all shader/internal-resolution/FSR interactions through `resolve_effective_shader_pipeline()` (`src/core/shader_presets.hpp`) so pre-installed presets auto-configure internal resolution and suppress conflicting post-FX without mutating the user's saved `internal_resolution_scale`.
- Keep GLSL `layout(push_constant)` blocks (`shaders/*.frag`) and `GxCameraUbo`/`GxTevUbo` std140 blocks (`shaders/gx_3d.{vert,frag}`) in strict field-order lockstep with their matching C++ structs (`src/video/vulkan_renderer.cpp`, `src/video/gx_vulkan.cpp`).
- When hiding the host mouse cursor in fullscreen gameplay, call `ImGui::SetMouseCursor(ImGuiMouseCursor_None)` before `ImGui::Render()` alongside `SDL_HideCursor()` so `ImGui_ImplSDL3_NewFrame()` does not re-show the cursor on the next frame.

## Testing
- Add unit tests in `tests/` for every new SDK subsystem, GX decoder path, input limiter/calibration helper, asset extractor/mount behavior, or asset converter.
