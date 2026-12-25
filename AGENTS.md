# F-Zero GX Native PC Port (`fzero-gx-pc`)

## Verification & Tooling

- Build, test, and smoke-check: `./tools/check.sh` (auto-configures `linux-debug` against `/home/erlend/Projects/fzero-gx-decomp`, handles Homebrew `gcc-16`/`g++-16`).
- Link-symbol burndown across all 19 `libfzgx_*.a` archives: `python3 tools/link_audit.py [--category gx|audio|other|all]`.

## Context Pointers

- **Roadmap & current phase:** read [docs/IMPLEMENTATION_PLAN.md](docs/IMPLEMENTATION_PLAN.md) before starting a phase.
- **Port architecture & subsystem layout:** read [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) when modifying renderer, audio, save, or SDK layers.
- **Upstream platform boundary, file-format byte order, and retail crash guards:** read `/home/erlend/Projects/fzero-gx-decomp/docs/PLATFORM_BOUNDARY.md` when implementing SDK shims, GX host calls, or asset converters.
- **Code review standards:** read [CODING_STANDARDS.md](CODING_STANDARDS.md) during review.

## Port Boundary

- Keep `/home/erlend/Projects/fzero-gx-decomp` unmodified; place port adaptations in `patches/decomp/<path>.patch` (generated via `diff -u` with `a/` and `b/` prefixes) or `src/decomp_port/`.
