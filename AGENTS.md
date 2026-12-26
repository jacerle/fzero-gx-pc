# F-Zero GX Native PC Port (`fzero-gx-pc`)

## Verification & Tooling

- Build, test, and smoke-check (also enforces `-Werror` on port code and a clean decomp tree; set `FZGX_PRESET=linux-release` for Release builds): `./tools/check.sh`.
- Headless game boot & GX frame dump (reproduces menu/mode/race crashes and inspects live `GxCommandItem`s; `--auto-advance`, `--force-course <id>`, `--force-mode <id|name>`, `--max-frames <N>`, and `--perf-log` also work with windowed `--boot`): `XDG_DATA_HOME=~/.var/app/io.github.fzerogx.FZeroGXPC/data ./build/linux-debug/fzero-gx-pc --headless-boot "" <frames> --auto-advance [--force-course <id>] [--force-mode <id|name>] [--dump-gx-frame <N>]` (extracted retail FST assets live under `.../data/fzero-gx-pc/assets/base/` with lowercase filenames).
- Live Vulkan validation (catches descriptor/lifetime/barrier hazards and RADV GPUVM faults against `VK_LAYER_KHRONOS_validation`): `./tools/vk_validate.sh [seconds]` (windowed, fails non-zero on any `VUID-` or `radv` error).
- Flatpak crash symbolization: `coredumpctl -1 info fzero-gx-pc` (latest core only; list newest-first with `coredumpctl list -r -n 5 fzero-gx-pc`) offsets map against `build/flatpak-build/files/lib/debug/bin/fzero-gx-pc.debug` via `eu-addr2line -e <debug> -f -C -i <offsets>` (use `eu-addr2line` for DWARF5 `.debug_rnglists` line numbers; disassemble with `objdump -d` against `build/flatpak-build/files/bin/fzero-gx-pc`; verify the core's Build ID matches via `eu-unstrip -n --core=...` vs `readelf -n`).
- Flatpak bundle build (Freedesktop 26.08): `./tools/build_flatpak.sh` (logs to `build/flatpak-build.log`, auto-reinstalls an existing `--user` install unless `--no-install` is passed; pass `--user` or `--system` explicitly when invoking `flatpak run`).
- Performance log analysis (FPS, 1%/0.1% lows, input lag, top frametime spikes & stage causes): `python3 tools/analyze_perf.py [csv_path]` (defaults to the latest `perf_*.csv` under `~/.var/app/io.github.fzerogx.FZeroGXPC/data/fzero-gx-pc/logs/` or `~/.local/share/fzero-gx-pc/logs/`).
- Link-symbol burndown across all 19 `libfzgx_*.a` archives: `python3 tools/link_audit.py [--category gx|audio|other|all]`.

## Context Pointers

- **Roadmap & current phase:** read [docs/IMPLEMENTATION_PLAN.md](docs/IMPLEMENTATION_PLAN.md) before starting a phase.
- **Port architecture & subsystem layout:** read [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) when modifying renderer, audio, save, asset extraction, or SDK layers.
- **Upstream platform boundary, file-format byte order, and retail crash guards:** read `/home/erlend/Projects/fzero-gx-decomp/docs/PLATFORM_BOUNDARY.md` when implementing SDK shims, GX host calls, or asset converters.
- **Code review standards:** read [CODING_STANDARDS.md](CODING_STANDARDS.md) during review.
- **Active upstream decomp source:** `/home/erlend/Projects/fzero-gx-decomp/src` and `include/` (search this path with `gitignore: false` rather than `external/fzero-gx-decomp/`).

## Port Boundary

- Place port adaptations to decomp TUs in `patches/decomp/<path>.patch` (`diff -u` with `a/` and `b/` prefixes) or `src/decomp_port/`; `./tools/check.sh` rejects modifications inside `/home/erlend/Projects/fzero-gx-decomp`.

## Commits & Releases

- Use [Conventional Commits](https://www.conventionalcommits.org/) (`feat:`, `fix:`, `chore:`, `ci:`, `docs:`, `refactor:`, `test:`, etc.) for all commit messages.
- Always write clear, human-readable release notes for every GitHub release, including point releases (`v0.1.x`).
