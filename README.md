# F-Zero GX PC (`fzero-gx-pc`)

[![CI](https://github.com/jacerle/fzero-gx-pc/actions/workflows/ci.yml/badge.svg)](https://github.com/jacerle/fzero-gx-pc/actions/workflows/ci.yml)

A native 64-bit PC port of **F-Zero GX** (currently **Linux `x86_64` only**), powered by **Vulkan 1.3**, **SDL3**, **Dear ImGui**, **FFmpeg**, and **`librashader`**.

> [!IMPORTANT]
> **No copyrighted game assets, binaries, or ROMs are included in this repository.**
> You must supply your own legally dumped GameCube **F-Zero GX USA (`GFZE01`)** disc image (`.iso`, `.gcm`, `.rvz`, or `.wia`). On first launch, the port extracts the disc's assets into your local user data directory.

---

## Features

- **Native 64-bit Execution:** Compiles `main.dol`, `main_rel`, and all 13 gameplay `.rel` modules natively with a custom Dolphin SDK replacement (`OS`, `DVD`, `VI`, `PAD`, `CARD`, `AR`/`ARQ`, `AI`/`DSP`/`AX`, `GX`).
- **One-Time Asset Extraction & Layering:** Startup extractor for GameCube `.iso`/`.gcm`/`.rvz`/`.wia` images, optional **F-Zero AX (Triforce)** HD texture overlay extraction, and mod directory support (`mod > arcade_hd > base` priority).
- **Dolphin-Compatible Saves:** Folder-backed `.gci` virtual Memory Cards (Slots A & B) compatible with Dolphin saves, ghosts, and custom machines.
- **GX-to-Vulkan 1.3 Renderer:**
  - Live GX FIFO BP/CP/XF decoding, 16-stage TEV ubershader, full 8-light GX XF hardware lighting, indirect texturing, paletted textures (TLUT), mipmap chains, cylindrical fog, mid-frame EFB copies, and async EFB CPU readback (`GXPeekZ` / `GXPeekARGB`).
  - Internal resolution scaling (`1x`–`8x`), **Hor+ widescreen** (`Auto`, `4:3`, `16:9`, `16:10`, `21:9`) with widescreen HUD anchoring, and **>60 FPS render interpolation** over fixed 60 Hz physics.
  - **Post-FX & CRT Shaders:** AMD FSR 1.0 (EASU + RCAS), built-in Vulkan CRT modes (High-Res PC/VGA and 480p EDTV/BVM), and bundled **`librashader`** support with 4 pre-installed `.slangp` presets (`CRT-Hyllian`, `CRT-Lottes`, `NewPixie-CRT`, `CRTSim`).
- **Native Audio & FMV:** Software AX DSP voice mixer with Aux FX, CRI ADX music & SFX banks resampled to `48 kHz` via **SDL3 Audio**, and **FFmpeg** Sofdec (`.sfd`) FMV playback.
- **Input, Overlay & Telemetry (`F1` / `Guide` / `Back + Start`):**
  - 4-port SDL3 Gamepad + keyboard input with custom button remapping, stick deadzone/sensitivity/outer-gate calibration, dual-stage L/R trigger calibration, and rate-limited rumble.
  - Built-in Cheats tab, Disc/Asset inspector, and live performance telemetry with CSV logging (`FPS`, 1%/0.1% lows, frametime spikes, stage timings, and input-to-present latency).
- **Flatpak Packaging:** Freedesktop `26.08` Flatpak bundle (`io.github.fzerogx.FZeroGXPC`) with `librashader.so` bundled.

---

## Current Limitations

- **Linux `x86_64` only (for now):** Windows and macOS are currently untested and unsupported. A **Vulkan 1.3**-capable GPU and driver are required.
- **Region support:** Only the **USA (`GFZE01`)** release has been tested. PAL (`GFZP01`) and NTSC-J (`GFZJ01`) disc images are unverified.
- **Input hardware:**
  - Logitech Speed Force steering wheel (`LG` SDK) is stubbed as disconnected.
  - Direct `WUP-028` GameCube USB adapter support (`libusb`) is not yet implemented (adapters exposed as standard SDL gamepads still work).
- **Audio:** Stereo `48 kHz` output only; Dolby Pro Logic II / surround (`AXSetMode`) is downmixed to stereo.
- **Split-screen & minor GX hardware edge cases:**
  - 2–4P split-screen viewport/scissor/EFB-copy edge cases need additional interactive testing.
  - `GXSetZCompLoc` (early-Z vs. post-alpha-test Z) and `GXSetLineWidth`/`GXSetPointSize` are not yet GPU-enforced.
- **Early release:** Expect occasional graphical or stability bugs. Back up your `.gci` saves before updating.

---

## Building & Running (Linux)

### Option 1: Flatpak (Recommended)

Requires `flatpak` and `flatpak-builder` with Flathub (`org.freedesktop.Platform//26.08`, `org.freedesktop.Sdk//26.08`, `org.freedesktop.Sdk.Extension.rust-stable//26.08`):

```bash
git clone --recursive https://github.com/jacerle/fzero-gx-pc.git
cd fzero-gx-pc
./tools/build_flatpak.sh --install
flatpak run --user io.github.fzerogx.FZeroGXPC
```

Prebuilt `.flatpak` bundles are also attached to [GitHub Releases](https://github.com/jacerle/fzero-gx-pc/releases).

### Option 2: Native Build

#### Dependencies

**Ubuntu / Debian:**
```bash
sudo apt install cmake ninja-build pkg-config glslang-tools libzstd-dev \
  libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libswresample-dev \
  libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxfixes-dev \
  libxi-dev libxss-dev libxtst-dev libwayland-dev libxkbcommon-dev \
  libasound2-dev libpulse-dev libdbus-1-dev libudev-dev
```

**Immutable Linux (e.g. Bazzite / Fedora Atomic via Homebrew):**
```bash
brew install cmake gcc sdl3 glslang zstd ffmpeg
```

#### Configure, Build & Test

```bash
git clone --recursive https://github.com/jacerle/fzero-gx-pc.git
cd fzero-gx-pc
cmake --preset linux-release
cmake --build --preset linux-release
ctest --test-dir build/linux-release --output-on-failure
./build/linux-release/fzero-gx-pc
```

For development builds with `-Werror`, unit tests, and smoke checks, run `./tools/check.sh` (supports `FZGX_PRESET=linux-debug|linux-asan|linux-release`).

---

## Using `librashader` CRT Shaders (Optional on Native Builds)

The Flatpak bundle ships `librashader.so` automatically. For native builds, `fzero-gx-pc` includes a built-in Vulkan CRT shader out of the box and can also load RetroArch `.slangp` presets via `librashader`:

1. Obtain `librashader.so` from [SnowflakePowered/librashader](https://github.com/SnowflakePowered/librashader/releases) (or build `librashader-capi`).
2. Place `librashader.so` beside `fzero-gx-pc` (or select it under **Shaders & Post-FX** in the overlay).
3. Pick one of the bundled presets in `shaders/presets/` or any `.slangp` preset from `libretro/slang-shaders`.

---

## Command-Line Options & Performance Logging

```text
fzero-gx-pc [options]
  -h, --help                                   Show help and exit
  --boot                                       Auto-boot immediately on GUI start
  --no-auto-boot                               Disable auto-boot on GUI start
  --perf-log [csv_path]                        Start performance CSV logging on launch
  --perf-spike-ms <ms>                         Override frametime spike threshold (default: 25.0 ms)
  --headless-smoke                             Run headless subsystem smoke check
  --headless-boot [rom] [frames] [flags...]    Boot game headlessly
      --auto-advance                           Inject menu/race auto-advance inputs
      --force-course <id>                      Force a specific course ID
      --force-mode <mode>                      Force a specific game mode
      --dump-gx-frame <N>                      Dump GX commands on frame N
      --card-dir <dir>                         Override memory card directory
      --perf-log [csv_path]                    Log headless frame metrics to CSV
      --perf-spike-ms <ms>                     Override frametime spike threshold (ms)
  --inspect-asset <rom> <fst_path>             Inspect a disc FST asset
```

Record performance logs via the in-game overlay (**Video & Aspect → Performance & Telemetry**) or `--perf-log`, then analyze the CSV with:

```bash
python3 tools/analyze_perf.py [path/to/perf.csv] [--top 10] [--spike-ms 20.0]
```

---

## Contributing

Contributions are very welcome — whether it's bug reports, Linux/Windows/macOS portability work, GX rendering parity, PAL/NTSC-J testing, `WUP-028` adapter support, or performance improvements.

- Read [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md), [docs/IMPLEMENTATION_PLAN.md](docs/IMPLEMENTATION_PLAN.md), and [CODING_STANDARDS.md](CODING_STANDARDS.md) before making larger changes.
- **Port boundary:** Keep port-specific adaptations to decomp code in `patches/decomp/<path>.patch` or `src/decomp_port/` rather than modifying `external/fzero-gx-decomp` directly.
- Run `./tools/check.sh` (and `./tools/vk_validate.sh` for Vulkan changes) before opening a pull request.
- When filing a bug report, please include your GPU/driver, Flatpak vs. native build, course/mode, and any relevant backtrace or `perf_*.csv` log.

---

## Acknowledgments

- Huge thanks to the upstream **[`karamzov123/fzero-gx-decomp`](https://github.com/karamzov123/fzero-gx-decomp)** project and all its contributors — this port would not exist without their decompilation work on F-Zero GX.
- Built with [SDL3](https://github.com/libsdl-org/SDL), [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers), [volk](https://github.com/zeux/volk), [Dear ImGui](https://github.com/ocornut/imgui), [librashader](https://github.com/SnowflakePowered/librashader), [FFmpeg](https://ffmpeg.org/), [Zstandard](https://github.com/facebook/zstd), and [nlohmann/json](https://github.com/nlohmann/json).

## License

Port code in this repository is licensed under the [MIT License](LICENSE). Third-party libraries retain their respective licenses.
