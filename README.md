# F-Zero GX PC (`fzero-gx-pc`)

A cross-platform (Linux & Windows) native PC port project built downstream of [`fzero-gx-decomp`](https://github.com/karamzov123/fzero-gx-decomp), powered by **SDL3**, **Vulkan 1.3**, **Dear ImGui**, and **`librashader`**.

> [!IMPORTANT]
> **No copyrighted game assets, binaries, or ROMs are included in this repository.**
> You must provide your own legally dumped GameCube **F-Zero GX USA (`GFZE01`)** disc image (`.iso` / `.gcm`).

## Features

- **Native GameCube Boot & Asset Extraction:** Extracts your legally dumped F-Zero GX `.iso`/`.gcm`/`.rvz`/`.wia` once on startup (or mounts directly) with optional F-Zero AX (Triforce) HD texture overlay (`mod > arcade_hd > base` layering) and Dolphin-compatible `.gci` memory card folders (Slots A & B).
- **GX-to-Vulkan 1.3 Renderer:** Live GX FIFO decoding, 16-stage TEV ubershader, full 8-light GX XF hardware lighting, mid-frame EFB copies, internal resolution scaling (`1x`–`8x`), Hor+ widescreen (`4:3`, `16:9`, `16:10`, `21:9`), >60 FPS render interpolation, AMD FSR 1.0, built-in CRT modes (High-Res PC/VGA & 480p EDTV/BVM), and bundled `librashader` presets.
- **Native Audio & FMV:** Software AX DSP voice mixer with Aux FX, CRI ADX music & SFX banks on **SDL3 Audio** (`48 kHz`), and **FFmpeg** Sofdec `.sfd` FMV playback.
- **Input & Overlay (`F1` / `Guide` / `Back + Start`):** 4-port SDL3 Gamepad + keyboard support, custom button remapping, stick sensitivity/deadzone/outer-gate calibration, rate-limited rumble, cheats tab, and live performance telemetry.

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/IMPLEMENTATION_PLAN.md](docs/IMPLEMENTATION_PLAN.md) for architecture and roadmap details.

---

## Building

### Linux (Fedora / Bazzite / Ubuntu)

On immutable distros like **Bazzite**, install `sdl3`, `glslang`, `zstd`, and `ffmpeg` via Homebrew:
```bash
brew install sdl3 glslang zstd ffmpeg
```

On **Ubuntu / Debian**:
```bash
sudo apt install cmake ninja-build pkg-config glslang-tools libzstd-dev \
  libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libswresample-dev \
  libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxfixes-dev \
  libxi-dev libxss-dev libwayland-dev libxkbcommon-dev \
  libasound2-dev libpulse-dev libdbus-1-dev libudev-dev
```

Configure, build, and test:
```bash
git clone --recursive <repo-url> fzero-gx-pc
cd fzero-gx-pc
cmake --preset linux-debug
cmake --build --preset linux-debug
ctest --preset linux-debug --output-on-failure
./build/linux-debug/fzero-gx-pc
```

### Windows (MSVC + Ninja)

Ensure `glslangValidator` (from the Vulkan SDK or `choco install glslang`) is on `PATH`:
```powershell
cmake --preset windows-msvc-release
cmake --build --preset windows-msvc-release
ctest --preset windows-msvc-debug --output-on-failure
```

---

## Using `librashader` CRT Shaders (Optional)

`fzero-gx-pc` includes a built-in Vulkan CRT shader out of the box and also supports full RetroArch `.slangp` shader presets via `librashader` without requiring Rust at build time:

1. Obtain `librashader.so` (Linux) or `librashader.dll` (Windows) from [SnowflakePowered/librashader](https://github.com/SnowflakePowered/librashader/releases) (or build the C API crate).
2. Place `librashader.so` / `librashader.dll` beside the `fzero-gx-pc` executable (or browse to it under **Shaders & Post-FX**).
3. Select a `.slangp` preset (e.g., `crt-royale.slangp` or `crt-lottes.slangp` from `libretro/slang-shaders`), toggle **Feed 480p Resolution to CRT Shader**, and tune any exposed shader parameters live in the overlay.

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
      --dump-gx-frame <N>                      Dump GX commands on frame N
      --card-dir <dir>                         Override memory card directory
      --perf-log [csv_path]                    Log headless frame metrics to CSV
      --perf-spike-ms <ms>                     Override frametime spike threshold (ms)
  --inspect-asset <rom> <fst_path>             Inspect a disc FST asset
```

### Capturing & Analyzing Performance Logs

You can record per-frame performance logs (FPS, 1%/0.1% lows, frametime spikes, game CPU simulation time, GPU/VSync wait, Vulkan record/submit/present times, `Input->Present` & `Event->Present` latency, and GX draw/EFB counts) in any of three ways:

1. **In-game Overlay (`F1` / `Guide` → Video & Aspect → Performance & Telemetry):** click **Start Performance CSV Logging** (or check **Auto-start Performance CSV Logging on Launch**).
2. **Native CLI:** `./build/linux-debug/fzero-gx-pc --perf-log`
3. **Flatpak CLI:** `flatpak run --user io.github.fzerogx.FZeroGXPC --perf-log`

Logs are saved automatically to:
- **Flatpak:** `~/.var/app/io.github.fzerogx.FZeroGXPC/data/fzero-gx-pc/logs/perf_YYYYMMDD_HHMMSS.csv`
- **Native Linux:** `~/.local/share/fzero-gx-pc/logs/perf_YYYYMMDD_HHMMSS.csv`

Analyze the latest log (or a specific file) with:
```bash
python3 tools/analyze_perf.py [path/to/perf.csv] [--top 10] [--spike-ms 20.0]
```
