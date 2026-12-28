# `third_party/`

Placeholder for Switch-patched third-party dependencies to be vendored/integrated starting in Milestone M1:

1. **`ps3recomp/`** — Switch-patched fork/overlay of `dod3-recomp`'s `ps3recomp` runtime (porting forward `demons-souls-nx`'s HOS/Switch fixes: 4 GiB guest virtual memory reservation, HOS threading/SPURS, AArch64 NEON helpers, `rsxcore` HAL).
2. **`dod3-decomp/`** — Hand-written native C++ replacements from `dod3-recomp`'s `decomp/` submodule (with AArch64 NEON / portable C++ fallbacks for any x86-specific paths).
3. **`uam/`** — On-console GLSL/SPIR-V -> Tegra Maxwell DKSH shader compiler library (plus `glslang` / `SPIRV-Tools` as needed for runtime shader translation).
4. **`rpmalloc/`** — Lock-free low-fragmentation allocator for Switch's 4 GiB unified memory budget.

See [`docs/ARCHITECTURE_GAP_ANALYSIS.md`](../docs/ARCHITECTURE_GAP_ANALYSIS.md) and [`docs/MILESTONES.md`](../docs/MILESTONES.md) before populating this directory.
