# F-Zero GX Native PC Port — Architecture & Roadmap

## 1. Design Decisions

| Area | Choice | Rationale |
|---|---|---|
| **Repo Layout** | Downstream repo referencing `jacerle/fzero-gx-decomp` submodule | Keeps decomp matching commits cleanly separated from PC Vulkan/SDL3 runtime |
| **Target ABI** | 64-bit native (`x86_64`) + `mwcc_shim.h` | Enforces 32-bit `u32`/`s32` widths while bridging MWCC intrinsics & endianness |
| **Graphics** | Direct Vulkan 1.3 (`volk` + dynamic rendering) | Native `VkImage`/`VkCommandBuffer` control for GX translation, `librashader`, and ImGui |
| **Post-FX** | Internal resolution scaling + built-in CRT shader (High-Res PC/VGA & 480p EDTV/BVM) + AMD FSR 1.0 + bundled `librashader` with 4 pre-installed presets (`CRT-Hyllian`, `CRT-Lottes`, `NewPixie-CRT`, `CRTSim`) | Built-in CRT runs over full supersampled internal resolution; pre-installed `librashader` presets auto-configure internal resolution & disable conflicting FSR via `resolve_effective_shader_pipeline()` (`src/core/shader_presets.hpp`) |
| **Widescreen** | Arbitrary Hor+ (`Auto`, `4:3`, `16:9`, `16:10`, `21:9`) | Widens 3D frustum culling & camera FOV; pillarboxes 2D/FMV; configurable race HUD |
| **Framerate** | Fixed 60 Hz physics + render interpolation | Preserves retail physics, drift mechanics, and ghost replay determinism |
| **Disc & Assets** | Startup ISO/GCM/RVZ extraction to `$XDG_DATA_HOME/fzero-gx-pc/assets/` + optional F-Zero AX HD texture overlay + mod overrides (direct ISO/RVZ mount also supported) | Flatpak-friendly one-time portal extraction; `mod > arcade_hd > base` layer priority |
| **Saves** | Dolphin-compatible `.gci` folder (Slots A & B) | Portable saves/ghosts/custom machines with Dolphin without 16 MB card limits |
| **Audio / FMV** | SDL3 Audio (AX/DSP + ADX) + FFmpeg (`libavcodec`) for `.sfd` | Clean C boundary (`fzgx_av_*`) behind `include/fzgx_port/platform_api.h` |
| **Input** | `IInputProvider` (SDL3 Gamepad + Keyboard + WUP-028 stub) | Accurate stick outer-gate + dual-stage analog/digital L/R trigger calibration |
| **Dolphin SDK** | Native C11 replacement in `src/sdk/` (OS, DVD, VI, PAD, CARD) over `platform_api.h` | Retail SDK TUs program MMIO/EXI/SI and paired-single asm; upstream R4 makes this the port's layer. Public surface: `include/fzgx_port/dolphin_sdk.h` |
| **Decomp TUs** | Compiled from the submodule; blockers fixed by `patches/decomp/<path>.patch` overlays applied into `build/decomp_overlay/` | Submodule stays byte-matching upstream; overlays shrink as upstream lands R2/R4/R5 |

---

## 2. Repository Structure

```
fzero-gx-pc/
├── external/fzero-gx-decomp/   # Submodule synced with jacerle/fzero-gx-decomp
├── third_party/librashader/    # MIT librashader v0.12.0 C dynamic-loader headers
├── include/fzgx_port/          # MWCC shims, C platform boundary, native SDK header
├── patches/decomp/             # Downstream overlay patches for decomp TUs (64-bit/LE blockers)
├── shaders/                    # GLSL -> SPIR-V embedded calibration & CRT shaders
├── src/
│   ├── core/                   # XDG/AppData paths & JSON AppConfig
│   ├── disc/                   # Streaming SHA-1, GameCube ISO/GCM/RVZ + FST + mod overlay
│   ├── save/                   # Dolphin-compatible GCI virtual Memory Card manager
│   ├── input/                  # IInputProvider, stick/trigger math, SDL3 Gamepad
│   ├── platform/               # C bridge connecting the native SDK to PC services
│   ├── sdk/                    # Native Dolphin SDK (OS/DVD/VI/PAD/CARD), deferred completions
│   ├── decomp_port/            # Port-side data stand-ins + byte-order fixups for decomp TUs
│   ├── video/                  # Volk Vulkan 1.3 renderer & librashader bridge
│   └── ui/                     # Dear ImGui launcher & 5-tab settings overlay
└── tests/                      # CTest unit suite (disc, FST, GCI, config, input, shims)
```

---

## 3. Milestone Roadmap

1. **Milestone 1 (Complete):** Repo/submodule setup, build & CI, config/disc/GCI/input core, `mwcc_shim.h` + `platform_api.h`, Vulkan 1.3 renderer, synthetic 480p/HD Hor+ calibration scene, `librashader` dynamic loader + built-in CRT shader, Dear ImGui launcher & overlay, unit tests.
2. **Milestone 2 (Complete):**
   - Full GameCube `.rvz`/`.wia` streaming backend (`RvzDiscBackend`: Zstandard chunk decompression, Lagged Fibonacci PRNG RVZ packing, 32-chunk LRU cache, logical ISO SHA-1).
   - `main.dol` and `.rel` executable header/section parsers + Disc & Asset Browser overlay tab.
   - Real SDL3 Audio mixer + built-in CRI ADX v3/v4 decoder + FFmpeg Sofdec (`.sfd`) FMV decoder feeding the Vulkan 1.3 + CRT shader pipeline.
3. **Milestone 3 — GX-to-Vulkan Backend (Complete):**
   - Amusement Vision `.lz` (AV-LZSS) decompressor, U8 `.arc` parser, GameCube tiled texture decoders (`I4`, `I8`, `IA4`, `IA8`, `RGB565`, `RGB5A3`, `RGBA8`, `CMPR`), Amusement Vision / Nintendo `.tpl` loaders, and `.gma` / `GCMF` + GX display-list / stitched-mesh parsers.
   - Core **GX-to-Vulkan 1.3** 3D renderer (`GxVulkanBackend` + `GxStateProcessor`) with depth buffer, pipeline cache, 16-stage TEV ubershader, alpha compare, fog, live GX FIFO command decoding, mid-frame EFB copy-to-texture, Hor+ widescreen projection, internal resolution scaling, AMD FSR 1.0 (EASU + RCAS), and CRT/`librashader` post-FX integration.
   - Interactive **3D GX Viewer** & **U8 Archive Explorer** / **TPL Inspector** integrated into the Dear ImGui overlay.
4. **Phases 1–6 — Native `main.dol` + All 14 `.rel` Modules, Audio, FMV & PC Enhancements (Complete):**
   - Native Dolphin SDK (`src/sdk/`: OS, threads, AR/ARQ, AI/DSP/AX software voice mixer, EXI/SI/LG, DVD, VI, PAD, CARD, static `.rel` registry, 64-bit GX host bridge).
   - All 19 static archives (`main.dol`, `main_rel` 106 TUs, and all 13 gameplay `.rel` modules) linked natively into `fzero-gx-pc`, with host-endian asset converters (`src/decomp_port/converters/`), FFmpeg Sofdec FMV bridge, Hor+ widescreen & HUD anchoring, and monotonic >60 FPS render interpolation.
5. **Phase 7 — Startup Asset Extraction, F-Zero AX HD Textures & Flatpak Packaging (Complete):**
   - One-time startup extraction of GameCube `.iso`/`.gcm`/`.rvz`/`.wia` FST assets into `$XDG_DATA_HOME/fzero-gx-pc/assets/base/`, optional Triforce F-Zero AX `.tpl`/`.tpl.lz` HD texture extraction into `assets/arcade_hd/`, directory-backed `DiscImage::mount_extracted()` with `mod > arcade_hd > base` layering, auto-boot into F-Zero GX once installed, and in-game overlay re-extraction controls.
   - Freedesktop 26.08 Flatpak manifest, `.desktop`, AppStream metainfo, SVG icon (`packaging/flatpak/`), CMake install rules, and `./tools/build_flatpak.sh`.
6. **Future Polish:**
   - Direct `WUP-028` GameCube USB adapter support via `libusb`, PAL/NTSC-J multi-region verification, and bumping `external/fzero-gx-decomp` once upstream R1–R7 is pushed.
