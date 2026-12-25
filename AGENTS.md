# F-Zero GX Native PC Port (`fzero-gx-pc`)

## Verification & Tooling

- Build, test, and smoke-check (also enforces `-Werror` on port code and a clean decomp tree): `./tools/check.sh`.
- Flatpak bundle build (Freedesktop 26.08): `./tools/build_flatpak.sh` (logs to `build/flatpak-build.log`, auto-reinstalls an existing `--user` install unless `--no-install` is passed; pass `--user` or `--system` explicitly when invoking `flatpak run`).
- Link-symbol burndown across all 19 `libfzgx_*.a` archives: `python3 tools/link_audit.py [--category gx|audio|other|all]`.

## Context Pointers

- **Roadmap & current phase:** read [docs/IMPLEMENTATION_PLAN.md](docs/IMPLEMENTATION_PLAN.md) before starting a phase.
- **Port architecture & subsystem layout:** read [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) when modifying renderer, audio, save, asset extraction, or SDK layers.
- **Upstream platform boundary, file-format byte order, and retail crash guards:** read `/home/erlend/Projects/fzero-gx-decomp/docs/PLATFORM_BOUNDARY.md` when implementing SDK shims, GX host calls, or asset converters.
- **Code review standards:** read [CODING_STANDARDS.md](CODING_STANDARDS.md) during review.

## Port Boundary

- Place port adaptations to decomp TUs in `patches/decomp/<path>.patch` (`diff -u` with `a/` and `b/` prefixes) or `src/decomp_port/`; `./tools/check.sh` rejects modifications inside `/home/erlend/Projects/fzero-gx-decomp`.
