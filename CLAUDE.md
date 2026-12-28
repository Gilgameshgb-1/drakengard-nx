# `drakengard-nx` — Agent Operating Manual (`CLAUDE.md` / `AGENTS.md`)

> **Scope**: Porting *Drakengard 3* (PS3, US 1.01 `BLUS31197` / `NPUB31251`, Unreal Engine 3) to Nintendo Switch homebrew (`.nro`) via `ps3recomp` static recompilation + Switch native `deko3D` graphics.

---

## 1. Non-Negotiable Legal & Repository Hygiene Guardrails

1. **NEVER commit proprietary PS3 game assets or lifted code.**
   - `.gitignore` and `.git/hooks/pre-commit` strictly block:
     - `game_files/`, `refs/`, `logs/`, `build*/`, `SD_LOG/`, `gamedata/`, root `Drakengard 3*/` dumps
     - PS3 binaries/archives: `.iso`, `.pkg`, `.bin`, `.elf`, `.self`, `.sprx`, `.cpk`, `.upk`, `.xxx`, `.bik`, `.at3`, `.mp3`, `.pam`, `.sdat`, `.edat`, `.rap`
     - Compiled Switch/shader binaries: `.nro`, `.nso`, `.nsp`, `.xci`, `.dksh`, `.dxbc`, `.spv`
     - Statically lifted/recompiled game C++ files (`*_recomp_*.cpp`, `ppc_recomp_*.cpp`, `generated/`, `lifted/`, `recomp_out/`, or any file containing `ps3recomp` generated headers/markers).
2. **NEVER bypass `.git/hooks/pre-commit`** (`--no-verify` is forbidden).
3. **NEVER modify or overwrite `gamedata/`** on a Switch SD card — user saves are sacred.
4. **NEVER modify files outside `D:\drakengard-nx`** (if system/devkitPro packages are missing, report the exact `pacman` / install command for the user instead of altering global host state).
5. **`refs/` is strictly read-only.** Copy/adapt code intentionally into `src/` or `third_party/` with clean attribution; never edit inside `refs/`.

---

## 2. Standard Build, Audit & Verification Commands

All commands run from `D:\drakengard-nx` (PowerShell on Windows; native Windows CMake + Ninja + `cmake/switch-devkitA64.cmake` targeting `C:\msys64\opt\devkitpro`):

| Task | Command | Primary Output / Log |
|---|---|---|
| **Environment audit** | `.\tools\check_env.ps1` (or `-Json`) | Console report of devkitPro, host compilers, tools |
| **Game files check (read-only)** | `python tools\verify_game_files.py` | Verifies `BLUS31197`/`NPUB31251`, 1.01 patch, decrypted `EBOOT.elf` |
| **Build Switch `.nro`** | `.\tools\build_nx.ps1 [-Config Release\|Debug] [-Reconfigure] [-Clean]` | `build\nx-release\drakengard_nx.nro`, `logs\build_nx.log`, `logs\build_nx_status.json` |
| **Build Switch `.nro` (POSIX/WSL2)** | `./tools/build_nx.sh` | `build/nx-release/drakengard_nx.nro`, `logs/build_nx.log` |
| **Build & run Host PC validation** | `.\tools\build_pc.ps1 [-Config Release\|Debug] [-Clean]` | `build\pc-release\drakengard_pc_validate.exe`, `logs\build_pc.log` |
| **Parse Switch runtime/crash logs** | `python tools\parse_switch_log.py logs\SD_LOG [--json]` | Markdown/JSON triage of NIDs, stubs, shaders, FS fails, crashes |
| **Deploy to SD or `nxlink`** | `.\tools\deploy_sd.ps1 -SdDest "E:\switch\drakengard-nx"` or `-NxLinkIp <ip>` | Copies `.nro`, `settings.txt`, assets (never touches `gamedata/`) |

> **Log discipline**: Never dump raw thousands of compiler lines into chat context. `build_nx.ps1` and `build_pc.ps1` write full logs to `logs/build_*.log` and print a concise summary (exit code, first 30 errors, binary size, `NRO0` magic check). Inspect `logs/build_nx.log` selectively when triaging errors.

---

## 3. Mandatory "Compile + Verify Before Reporting Done" Loop

Before declaring ANY code or build change complete, every agent session MUST:
1. Run `.\tools\build_pc.ps1` (when portable/host-testable code or `decomp/` was touched) and confirm exit code `0`.
2. Run `.\tools\build_nx.ps1` and confirm exit code `0` with a valid `NRO0` `.nro` artifact.
3. Run `git status` to verify no proprietary/ignored/generated files are untracked or staged.
4. Update `PROJECT-LOG.md` with meaningful milestone progress, build results, and newly discovered technical findings.

If a build fails, inspect `logs/build_nx.log`, fix the root cause, and re-run until green (or report the exact blocker clearly).

---

## 4. Architecture & Coding Conventions

### Language & Toolchain
- **Standards**: C17 (`CMAKE_C_STANDARD 17`), C++20 (`CMAKE_CXX_STANDARD 20`).
- **Target CPU**: Nintendo Switch Tegra X1 — quad-core ARM Cortex-A57 (`-march=armv8-a+crc+crypto -mtune=cortex-a57`), 3 cores available to standard applications (4 cores via Sphaira forwarder / title takeover).
- **Graphics API**: Switch native **`deko3D`** (`libdeko3d.a`, `deko3d.h` / `deko3d.hpp`) + on-console **`uam`** GLSL/SPIR-V -> Maxwell `.dksh` compilation. Do **NOT** pull in Mesa/NVK/Vulkan unless explicitly approved.

### AArch64, Alignment & Endianness Rules
1. **PS3 Guest = Big-Endian (PPC64/SPU), Switch Host = Little-Endian (AArch64)**:
   - All reads/writes to guest memory (`vm::base + ea`) MUST use explicit byte-swapping helpers (`be16/be32/be64`, `__builtin_bswap*`, or `ps3recomp`'s endian wrappers). Never cast a guest pointer directly to a host struct without endian-safe wrappers.
2. **Strict Alignment & Unaligned Access**:
   - Use `std::memcpy` (which GCC lowers to single unaligned `ldr`/`str` on AArch64) instead of misaligned pointer casts (`*(uint32_t*)ptr`) to avoid UB and strict-aliasing bugs.
   - Respect `deko3D` alignment requirements (`DK_MEMBLOCK_ALIGNMENT` = 4 KiB, `DK_UNIFORM_BUF_ALIGNMENT` = 256 B, `DK_SHADER_CODE_ALIGNMENT` = 256 B, `DK_IMAGE_LINEAR_STRIDE_ALIGNMENT`).
3. **AArch64 TLS & PIE Rules (Critical on Large Static `.nro`s)**:
   - Keep `-fPIE -fno-omit-frame-pointer -ftls-model=local-exec -Wl,--no-relax` for Switch targets to prevent AArch64 TLS linker relaxation corruption on secondary threads and preserve readable crash backtraces.
   - Keep `-mtp=soft` globally for libnx thread compatibility; only enable `-mtp=tpidr_el0` on dedicated guest PPU/SPU worker compilation units whose threads explicitly initialize `TPIDR_EL0` (per `demons-souls-nx`).
4. **No x86/AVX2 Assumptions**:
   - Guard any SSE/AVX2 intrinsics (`<immintrin.h>`) with `#if defined(__x86_64__) || defined(_M_X64)` and provide AArch64 NEON (`<arm_neon.h>`) or clean auto-vectorizable C++20 fallbacks.
5. **Memory Budget & Applet Mode**:
   - Switch has **4 GiB total RAM (~3.2 GiB usable in title-takeover / forwarder mode; applet mode is ~400 MiB and UNSUPPORTED)**.
   - Always check `appletGetAppletType()` at startup and refuse/warn clearly in applet mode.
   - Guard against FAT32 SD I/O stalls (avoid repeated `stat()` / open-close storms across Drakengard 3's ~8,800 UE3 loose files; prefer TOC/directory caching).

---

## 5. Reference Map (`refs/`, read-only)

- **`refs/dod3-recomp/`**: Upstream *Drakengard 3* PC/console static recompilation + `ps3recomp/` + `decomp/` (`-DDOD3_DECOMP=ON`, requires 1.01 EBOOT) + `shaders/`.
- **`refs/demons-souls-nx/`**: Primary Switch `ps3recomp` + `deko3D` + `uam` + `src/hos/` + `src/platform/` + `src/gpu/` reference.
- **`refs/mgr-nx-deko/`**: Reference for Windows PowerShell build runners, `switch-devkitA64.cmake`, and deko3D shader tooling.
- **`refs/max_nx/`**: Secondary reference for `.nro` packaging, `switchvars.sh`, and SaltyNX telemetry patterns.

See [`docs/ARCHITECTURE_GAP_ANALYSIS.md`](docs/ARCHITECTURE_GAP_ANALYSIS.md) and [`docs/MILESTONES.md`](docs/MILESTONES.md) for the full technical plan.
