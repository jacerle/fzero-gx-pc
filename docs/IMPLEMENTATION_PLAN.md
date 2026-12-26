# F-Zero GX Native PC Port — Approved Implementation Plan

**Status:** Approved on 2026-12-25.
- **Phase 0** complete (`2c21986` — Homebrew `cmake` + `gcc-16`, Step 1 build/test/smoke verified).
- **Phase 1** complete (`133f218` — native `ar.c`, `os_thread.c`, `ai_dsp_exi_si.c`, `rel_registry.c`, OS low-memory globals, unit tests).
- **Phase 2** complete (`3768814` — `main.dol`, `main_rel` 106 TUs, and all 13 gameplay `.rel` modules compiled statically with 7 downstream overlay patches).
- **Phase 3** complete (`9ced598` — `src/sdk/gx_host.c` + extended `GxStateProcessor` BP/CP/XF FIFO decoding, 0 missing `GX*` symbols).
- **Phase 4** complete (`d868493` — `src/decomp_port/converters/` — `.arc`, `.tpl`, `.gma`, `COLI_COURSE`, `.skl`/`.mta`/`.mal`, `.fmi`/`livecam`/`interview`/`.ltt`/`PACK`, and Dolphin-compatible `SaveData`/`GameProgress`/`MachineRecord`/`Ghost` converters + downstream overlay hooks + unit tests).
- **Phase 5** complete (`36a6611` — Boot Bring-Up — all 19 archives linked into `fzero-gx-pc`, native `game_main_port.c` + static `.rel` registration, live GX frame/texture Vulkan presentation, and verified `GFZE01` boot through Boot Picture → Logos → GCI save creation/load → Title Screen (`fze.title.rel`) → Main Menu/Cup/Machine Select (`fze.sel.rel`) → Mute City race (`main_rel`)).
- **Phase 6** complete (`7118bba` — Audio, FMV & PC Enhancements — compiled decomp `ax`/`axart`/`axfx`/`mix`/`sasnd`/`adx`/`ahx` TUs + native software AX DSP voice mixer (`src/sdk/ax_dsp_host.c`) + AI DMA 32 kHz → 48 kHz resampler in `AudioEngine`, `movie_module` → FFmpeg `SofdecPlayer` bridge (`src/decomp_port/movie_sofdec_bridge.c`), Hor+ widescreen projection & frustum culling via `prog_b.c` `get_aspect_ratio()` + live `VulkanRenderer` aspect propagation, >60 FPS render-frame interpolation in `GxStateProcessor` + `VIWaitForRetrace` sub-frame hook, unit tests & 600-frame `GFZE01` headless boot verified).
- **Phase 6 Polish** complete (fixed live audio playback end-to-end: single-threaded ADX server stepping via `patches/decomp/src/dol/adx/adx_mgc.c.patch` + `VIWaitForRetrace`, synchronous `ARQPostRequest` completion for `sasnd` spin-waits, big-endian PCM16 ARAM byte-swap in `patches/decomp/src/dol/adx/ax_rna.c.patch`, inclusive `end_addr` loop wrap + `srcSelect == 2` + per-frame delta clearing in `src/sdk/ax_dsp_host.c`, verified 201k+ non-zero PCM frames @ 0.398 peak in 900-frame `GFZE01` boot; fixed >60 FPS interpolation backwards-jump in `fzgx_vi_wait_for_retrace`; enabled native widescreen HUD anchoring in `patches/decomp/src/rel/main_rel/prog.c.patch`).
- **Phase 7** complete (Startup Asset Extraction, F-Zero AX HD Texture Overlay & Flatpak Packaging — `src/disc/asset_extractor.{hpp,cpp}` extracting GameCube `.iso`/`.gcm`/`.rvz`/`.wia` FSTs to `$XDG_DATA_HOME/fzero-gx-pc/assets/base/` and optional Triforce F-Zero AX `.tpl`/`.tpl.lz` HD textures to `assets/arcade_hd/` with atomic staging swaps and `manifest.json`; directory-backed `DiscImage::mount_extracted()` with `mod > arcade_hd > base` layering; startup asset setup screen + automatic game boot once extracted + in-game `F1` overlay re-extraction & HD toggle; unit tests in `tests/test_main.cpp`; CMake install rules + Freedesktop 26.08 Flatpak manifest/desktop/metainfo/icon under `packaging/flatpak/` + `./tools/build_flatpak.sh`, locally built, installed, and `--headless-smoke` verified inside `flatpak run --user io.github.fzerogx.FZeroGXPC`).
- **Phase 7 Interactive Bring-Up** complete (verified first-run sandboxed Flatpak RVZ extraction of 4,605 `GFZE01` files + auto-boot; fixed blank-screen & white-text rendering regressions: `VK_FRONT_FACE_CLOCKWISE` in `src/video/gx_vulkan.cpp`, 64-bit `GXCallDisplayList` routing in `patches/decomp/src/dol/av/avdisp.c.patch`, full CP `VCD`/`VAT` vertex decoding + `BP 0x94..0x97` display-list texture binds + `fifo_error_count()` telemetry in `src/video/gx_state.{hpp,cpp}`, FIFO flush before `fzgx_gx_bind_texture` in `src/platform/platform_bridge.cpp`, `GXInitTexObj*` registration in `src/sdk/gx_host.c`, raised live Vulkan draw/descriptor/VBO caps to 16384/8192/16 MiB, and fixed GameCube `GX_TF_I4`/`GX_TF_I8` `(I, I, I, I)` alpha expansion in `src/assets/gx_texture.cpp` + unit tests).
- **Phase 7 Post-FX & Input Polish** complete (added **480p EDTV/BVM look** with distinct 480-line Gaussian per-channel scanlines over supersampled high-res 3D in `shaders/present_crt.frag` + `BuiltinCrtMode` config/UI presets; added 4 pre-installed high-res/nostalgia `librashader` presets in `shaders/presets/` (`crt-hyllian-highres`, `crt-lottes-highres`, `newpixie-crt-highres`, `crtsim-composite`) with guardrailed auto-configuration via `src/core/shader_presets.{hpp,cpp}`, bundled `librashader.so` in the Flatpak, and automated `--headless-smoke` preset validation; added per-port `RumbleLimiter` in `src/input/rumble_limiter.hpp` to deduplicate/rate-limit 60 Hz `PADControlMotor` / `RUMBLE_HALF` PWM while keeping stops immediate, and wired `rumble_enabled` + bound `SDL_JoystickID` routing in `SdlInputProvider`).
- **Phase 7 GX XF Lighting** complete (implemented full 8-light GameCube GX XF hardware lighting in `src/video/gx_state.{hpp,cpp}`, `src/video/gx_vulkan.cpp`, and `shaders/gx_3d.{vert,frag}`: decodes `XF 0x0600..0x067F` 8 hardware lights, `NUMCOLORS` (`0x1009`), `AMBIENT0/1` (`0x100A..0x100B`), `MATERIAL0/1` (`0x100C..0x100D`), and independent `COLOR0/1CNTRL` + `ALPHA0/1CNTRL` (`0x100E..0x1011`) with light masks, diffuse modes `NONE`/`SIGNED`/`CLAMP`, spot/distance attenuation `GX_AF_SPOT`, and specular `GX_AF_SPEC` on `COLOR1A1`, plus TEV `ras_chan` selection and CPU reference evaluator + unit tests).
- **Phase 7 Performance Logging & Telemetry** complete (added `PerfLogger` in `src/core/perf_logger.{hpp,cpp}` with buffered CSV logging to `$XDG_DATA_HOME/fzero-gx-pc/logs/perf_*.csv`, 1%/0.1% low FPS, P50/P95/P99/max frametimes, configurable frametime spike detection, per-stage timing breakdown (`sim_ms` via `fzgx_vi_wait_for_retrace`, `input_poll_ms`, `render_wait_ms`, `render_record_ms`, `present_ms`), `input_to_present_ms` & SDL3 `event_to_present_ms` input-lag measurement, GX draw/vertex/EFB counts, `--perf-log`/`--perf-spike-ms` CLI flags for GUI and `--headless-boot`, live Video-tab telemetry & CSV recording controls, detailed HUD option, and unit tests).
- **Phase 7 GameCube GX Parity Pass 1** complete (implemented per-texture `GXTexObj` wrap/filter/LOD decoding from BP `SETMODE0`/`SETMODE1` (`0x80..0x87`, `0xA0..0xA7`) with per-slot Vulkan sampler caching and draw-coalescing/descriptor keying; expanded `GxVertex`, `shaders/gx_3d.{vert,frag}`, `GxStateProcessor`, `GxVulkanBackend`, and `GXLoadTexObjPreLoaded` to all **8 texture maps (`GX_TEXMAP0..7`)** and **8 texture coordinates (`GX_TEXCOORD0..7`)**; implemented **Indirect Texturing** (`GENMODE` `num_ind_stages`, BP `IND_MTXA0..C2` `0x06..0x0E`, `IND_CMD0..15` `0x10..0x1F`, `RAS1_SS0..1` `0x25..0x26`, `RAS1_IREF` `0x27`) in `GxStateProcessor`, `GxTevUbo`, and `shaders/gx_3d.frag`; implemented separate inverse-transpose **normal matrices (`GXLoadNrmMtxImm` / `XF 0x0400..0x0459`)**, **`GX_BM_LOGIC` (`VkLogicOp` + `GX_LO_INV` fallback)**, `GXSetZCompLoc` (`0x43`), and `GXSetLineWidth`/`GXSetPointSize` (`0x22`), plus unit tests).
- **Phase 7 GameCube GX Parity Pass 2** complete (implemented **Paletted Textures (`GX_TF_C4`/`C8`/`C14X2` + TLUT `IA8`/`RGB565`/`RGB5A3`)** across `src/assets/gx_texture.{hpp,cpp}`, `src/sdk/gx_host.c` (`GXInitTexObjCI`/`GXInitTexObjTlut`/`GXInitTlutObj`/`GXLoadTlut`), `GxStateProcessor` (BP `0x64`/`0x65`/`0x98..0x9B`/`0xB8..0xBB`), and `GxVulkanBackend`; implemented full **Texture Mipmap Chains** (`decode_gx_texture_mips`, `GXInitTexObj`/`GXInitTexObjLOD` mip-count propagation, multi-mip Vulkan image uploads, and full `minLod`/`maxLod`/`mipLodBias`/`mipmapMode`/anisotropy sampler caching); implemented **`GXSetFogRangeAdj`** cylindrical fog range table (`BP 0xE8..0xED`) and full hardware **`GXSetFog`** BP parameter decoding (`0xEE..0xF2`) in `GxStateProcessor`, `GxTevUbo`, and `shaders/gx_3d.frag`, plus unit tests).
- **Phase 7 GameCube GX Parity Pass 3 — EFB CPU Readback** complete (implemented on-demand, zero-stall asynchronous GPU-to-CPU EFB color (`RGBA8`) + depth (`D32_SFLOAT`/`D24_UNORM_S8_UINT` → 24-bit `GX_Z24`) readback in `GxVulkanBackend` and `VulkanRenderer` with nearest-neighbor downscaling to EFB dimensions at high internal resolutions, per-frame fence-synchronized publishing into `GxStateProcessor`, full `GXPokeAlphaRead` (`GX_READ_00`/`GX_READ_FF`/`GX_READ_NONE`) handling in `GXPeekARGB` and `GXPeekZ` via `src/platform/platform_bridge.cpp` and `src/sdk/gx_host.c` for sun/lens-flare depth occlusion, spotlights, and screen effects, plus unit tests).
- **Next:** Continue interactive Flatpak testing (verify dark/night/indoor tracks like Casino Palace & Lightning with the new 8-light GX XF lighting, readable menu/dialog text, Story Mode `.sfd` FMVs, Arcade HD texture extraction, Hor+ 16:9/21:9 framing, 480p EDTV/BVM look, rumble feel, >60 FPS smoothness, and capture live race performance CSV logs), tackle GameCube Hardware Parity Backlog items as needed, then push `fzero-gx-decomp` R1–R7 and bump `external/fzero-gx-decomp`.

**Decomp tree:** `/home/erlend/Projects/fzero-gx-decomp` (`main` at `71235fb2a`, R1–R7 host-C11 ready; `fzero-gx-pc` `CMakeLists.txt` accepts `-DFZGX_DECOMP_DIR=/home/erlend/Projects/fzero-gx-decomp`).

---

## Locked-In Architectural Decisions (Approved 2026-12-25)

1. **Toolchain:** Install `cmake` and `gcc` (`g++`) via Homebrew (`brew install cmake gcc`) on this Bazzite host.
2. **Static `.rel` Linking:** Compile all 14 gameplay `.rel` modules statically into `fzero-gx-pc`, renaming each module's `_prolog`/`_epilog`/`_unresolved` via CMake compile definitions (`-D_prolog=fzgx_rel_<mod>_prolog`, etc.) and replacing `rel_load_module`/`RelDest` (`src/rel/main_rel/relocation.c`) with a static module registry (`src/sdk/rel_registry.c`).
3. **Downstream Overlays Only:** Never edit `/home/erlend/Projects/fzero-gx-decomp` directly for port-specific work; keep all port adaptations in `patches/decomp/<path>.patch` or `src/decomp_port/`.
4. **Audio Strategy:** Compile the decomp's `sasnd` + `adx` + `ahx` + `ax`/`mix` C code and bridge at the `AI`/`DSP` DMA output boundary (`AIInitDMA` → 32 kHz stereo PCM resampled into `AudioEngine`/SDL3).
5. **FMV (`.sfd`) Strategy:** Route `movie`/`movie_module` playback through `fzero-gx-pc`'s existing FFmpeg `SofdecPlayer` (`fzgx_av_sofdec_*`).

---

## Phase 0 — Toolchain Restoration & Step 1 Verification

- Run `brew install cmake gcc`.
- Configure, build, and test `fzero-gx-pc` against `/home/erlend/Projects/fzero-gx-decomp`:
  ```bash
  cmake --preset linux-debug -DFZGX_DECOMP_DIR=/home/erlend/Projects/fzero-gx-decomp
  cmake --build --preset linux-debug
  ctest --preset linux-debug --output-on-failure
  ./build/linux-debug/fzero-gx-pc --headless-smoke
  ```
- Commit the Step 1 reconciliation changes once green.

## Phase 1 — Native Dolphin SDK Completion (`fzgx_sdk`)

Complete the missing Dolphin SDK subsystems required to link `main.dol` + `main_rel` + all `.rel` modules (see `/home/erlend/Projects/fzero-gx-decomp/docs/PLATFORM_BOUNDARY.md` and `tools/consolidate/hostlink.py --undefined`):

- `src/sdk/ar.c`: 16 MiB host-allocated ARAM (`ARInit`, `ARAlloc`, `ARFree`, `ARGetBaseAddress`, `ARGetSize`, `ARStartDMA`) and `ARQ` (`ARQInit`, `ARQPostRequest`, `ARQFlushQueue`, `ARQSetChunkSize`) backed by `memcpy` + `fzgx_sdk_defer()`.
- `src/sdk/os_thread.c`: Cooperative `OSThread`, `OSMutex`, `OSCond`, `OSMessageQueue`, `OSAlarm`, `OSFont`, `OSCache` no-ops (`DCFlushRange`, `DCInvalidateRange`, `DCStoreRange`, `ICInvalidateRange`, `LCEnable`, `LCDisable`, `LCQueueWait`), `OSMemory`/`OSReset`/`OSRtc` stubs, plus OS low-memory globals and `password_get_console_hash()` in `src/sdk/ppc_state.c`.
- `src/sdk/ai_dsp_exi_si.c`: `AI`, `DSP`, `EXI`, `SI`, and `LG` (Logitech steering wheel returning no wheel connected, avoiding `lg.c`'s 32-bit pointer handle).
- `src/sdk/rel_registry.c`: Static `.rel` module registry replacing `OSLink`/`OSLinkFixed`/`OSUnlink` and `rel_load_module`/`RelDest`.

## Phase 2 — Compile & Link `main.dol` + `main_rel` + All 14 Gameplay `.rel` Modules

- Add CMake helper `fzgx_add_decomp_module(<target> <rel_dir>)` compiling each `.rel` with `-fno-strict-aliasing -fno-common` and `-D_prolog=fzgx_rel_<mod>_prolog -D_epilog=fzgx_rel_<mod>_epilog -D_unresolved=fzgx_rel_<mod>_unresolved`.
- Expand `fzgx_decomp` (`main.dol` game & middleware TUs): `src/dol/av/` (omitting `game_main.c`/`game_main_disc.c`/`mmu.c`), `src/dol/mtx/`, `src/dol/render/`, `src/dol/perf/`, `src/dol/os/heap.c`, `src/dol/arc.c`, `src/dol/pad/Padclamp.c`, and pure-C GX state TUs from `src/dol/gx/`.
- Expand `fzgx_main_rel` to all 106 TUs of `src/rel/main_rel/` and wire `fzgx_main_module_entry = fzgx_rel_main_rel_prolog` in `src/boot/boot.c`.
- Add the remaining 13 gameplay `.rel` libraries (`title`, `sel`, `customize`, `option`, `story`, `replay`, `profile`, `pilotpoint`, `interview`, `winning`, `car_colchg`, `movie`, `movie_module`).
- Add downstream overlay patches under `patches/decomp/src/rel/main_rel/` for the 4 remaining 64-bit/hardware TUs (`relocation.c`, `_prolog.c`, `load.c`, `bg_lig.c`) plus retail crash guards documented in `PLATFORM_BOUNDARY.md`.

## Phase 3 — 64-bit GX-to-Vulkan Bridge (`src/sdk/gx_host.c` + `src/video/gx_state.cpp`)

- Implement `src/sdk/gx_host.c` for hardware-register & 64-bit-address GX APIs:
  - `GXInit`, `GXSetViewport*`, `GXSetScissor*`, `GXSetCopyClear`, `GXCopyDisp`, `GXCopyTex`, `GXDrawDone`, `GXFlush`, `GXSetDrawDoneCallback`.
  - `GXCallDisplayList`, `GXBeginDisplayList`/`GXEndDisplayList`, `GXSetArray`, `GXInitTexObj*`/`GXLoadTexObj`, `GXInitTlutObj`/`GXLoadTlut`, `GXPeekARGB`/`GXPeekZ`.
- Extend `GxStateProcessor` in `src/video/gx_state.cpp` to decode all BP (`0x61`), CP (`0x08`), and XF (`0x10`) FIFO commands emitted by `src/dol/gx/*.c`.

## Phase 4 — Host-Endian & 64-bit Asset Converters (`src/decomp_port/converters/`)

Guided by `/home/erlend/Projects/fzero-gx-decomp/tools/consolidate/hostconv.py` and `hostmodel_convert.py`:
- `.arc` (`ARCInitHandle` + `load.c` ARAM reader)
- `.gma` (`av_disp_init_model_archive` / `av_disp_init_model`)
- `.tpl` (`av_load_texture_list*`, `bitmap_load_common`, `face_load`, `rob.c`)
- `stage/COLI_COURSE*.lz` (`stcoli_load`)
- `.skl`, `.mta`, `.mal` (`skl_init`, `offset_table_relocate`, `motasglist_create`)
- `.fmi`, `livecam_*.bin`, `*_int*.bin`, `.ltt`
- `snd/normal_se/PACK*` (`SndLoad*`)
- `SaveData`, `MachineRecord`, `Ghost` (keep `.gci` files big-endian on disk for Dolphin compatibility; swap after CRC on load and before CRC on save)

## Phase 5 — Boot Bring-Up

Boot `fzero-gx-pc --boot` against a `GFZE01` `.rvz`/`.iso`: Boot Picture → Sega/AV logos → Title Screen (`fz.title.rel`) → Main Menu (`fz.sel.rel`) → Machine Select → Mute City race (`main_rel`), verifying GCI saves and gamepad/keyboard input.

## Phase 6 — Audio, FMV & PC Enhancements

- Wire `AI`/`DSP` DMA 32 kHz PCM output into `AudioEngine` (SDL3 Audio).
- Wire `movie`/`movie_module` to `SofdecPlayer` (`FFmpeg` → Vulkan + CRT).
- Hook Hor+ widescreen projection/culling, >60 FPS render-frame interpolation, and bump `external/fzero-gx-decomp` submodule once `jacerle/fzero-gx-decomp` is synced.

## Phase 7 — Startup Asset Extraction, Arcade HD Textures & Flatpak Packaging

- Extract GameCube `.iso`/`.gcm`/`.rvz`/`.wia` FST assets into `$XDG_DATA_HOME/fzero-gx-pc/assets/base/` and optional F-Zero AX (Triforce) `.tpl`/`.tpl.lz` HD textures into `assets/arcade_hd/` (`src/disc/asset_extractor.{hpp,cpp}`), using atomic staging directories and `manifest.json`.
- Support directory-backed mounting in `DiscImage::mount_extracted()` with `mod_override > arcade_hd > base` layering.
- Show a startup extraction screen when assets are missing; auto-boot straight into F-Zero GX once extracted, while keeping re-extraction, Arcade HD toggle, and mod-folder controls accessible from the `F1` / Guide overlay.
- Ship CMake install rules, desktop/AppStream/icon metadata, Freedesktop 26.08 Flatpak manifest (`packaging/flatpak/io.github.fzerogx.FZeroGXPC.yml`), and `./tools/build_flatpak.sh`.

---

## GameCube Hardware Parity Backlog (Not Yet Implemented on PC)

Audit of upstream `/home/erlend/Projects/fzero-gx-decomp/src/` features that are still simplified or stubbed in `fzero-gx-pc`:

- **Misc GX Hardware States:** GPU enforcement of `GXSetZCompLoc` (early-Z vs post-alpha-test Z) and `GXSetLineWidth`/`GXSetPointSize` rasterization (`perfdraw.c`).
- **Non-Graphics Hardware / Modes:** Logitech Speed Force Steering Wheel (`LG` SDK, currently stubbed as disconnected in `src/sdk/ai_dsp_exi_si.c`), Dolby Pro Logic II / surround audio (`AXSetMode`, currently stereo downmix), and interactive verification of 2–4P split-screen viewport/scissor/EFB-copy edge cases.
