# `drakengard-nx`

A static recompilation port of ***Drakengard 3*** (PS3) to **Nintendo Switch homebrew (`.nro`)**, built on [`ps3recomp`](https://github.com/soyjxck/dod3-recomp), native AArch64 NEON `dod3-decomp` bodies, Horizon OS (`libnx`) platform shims, and Switch's native **`deko3D`** graphics API with on-console **`uam`** GLSL-to-Maxwell (`.dksh`) shader compilation.

---

## Legal & Copyright Disclaimer

> **IMPORTANT — READ BEFORE USING OR CONTRIBUTING**
>
> - This repository contains **NO** proprietary game assets, **NO** PlayStation 3 binaries or firmware files, **NO** statically lifted/recompiled game C++ code, **NO** compiled proprietary shaders, and **NO** cryptographic keys.
> - To build and run `drakengard-nx`, you **must** supply your own legally obtained copy of *Drakengard 3* for PlayStation 3 (US disc `BLUS31197` or US PSN `NPUB31251`) along with the official **1.01 title update** and its locally decrypted `EBOOT.elf`.
> - All static recompilation ("lifting") of game code happens **locally on your own machine** into `.gitignore`d build directories (`build/lifted/`), which are strictly blocked from version control by `.gitignore` and `.git/hooks/pre-commit`.
> - This project is an independent, non-commercial, clean-room technical preservation and homebrew engineering effort. It is **not** affiliated with, endorsed by, or sponsored by Square Enix, Access Games, Sony Interactive Entertainment, or Nintendo. All trademarks and copyrights belong to their respective owners.

---

## Architecture Overview

| Subsystem | Implementation |
|---|---|
| **PPU / SPU Static Recompilation** | `third_party/ps3recomp` (based on `dod3-recomp` + Switch HOS/AArch64 patches) with full PPU↔SPU lock-line coherency (`GETLLAR`/`PUTLLC` + `lwarx`/`stwcx.`) and 12 AArch64 NEON SPU region modules |
| **Native Game Bodies (`-DDOD3_DECOMP=ON`)** | `third_party/dod3-decomp` with AArch64 NEON vector/particle math (`v4.h`, `particle.h`) and heap-backed TLS (eliminating libnx `.tbss` stack overflow) |
| **Game-Specific Native Hooks** | `src/game/` — UE3 GC (`gc_native.cpp`), collision (`collision_native.cpp`), MultiStream DSP (`msdsp_hooks.c`), MP3 (`mp3_native.c`), EdgeZlib (`edgezlib.cpp`), ShaderPatching SPU LZF hooks (`spu_hooks.c`), SPURS queues |
| **Graphics (RSX → `deko3D`)** | `rsx_draw_engine.c` directly over Switch native `deko3D` (`src/gpu/rsx_deko3d_backend.c` + `src/gpu/gpu_dk.c`) with async fenced present, persistent on-SD shader cache (`shaders.pak`), and `glslang` → `SPIRV-Cross` → `uam` on-console Maxwell shader compiler (`third_party/uam`) |
| **Horizon OS Platform Layer** | `src/platform/` & `src/hos/` — 4 GiB guest VM reservation (`2 MiB` huge pages), `rpmalloc` per-thread allocator, `clkrst` CPU/GPU/RAM clock profiles (`0x92220007` 460 MHz GPU / 1600 MHz RAM + 1581 MHz CPU), kernel-native `EVQ_ADDR_WAIT` & `USLEEP_NX`, `SD_LOG/` crash & telemetry logging |

---

## Current Status

- **Boots to the title screen and plays the Bink movies** (audio and video).
- **Playable**: The first two missions have been played to the end on a console, and the game writes its save without errors (that it loads again after a restart is still to be confirmed). Battles run at about 26 FPS on average on a handheld Switch (1581 MHz CPU / 460 MHz GPU / 1600 MHz RAM), with short drops below 18 FPS in the heaviest moments.
- **Known shaders load before the game starts**, behind a progress bar (B skips it). The console adds every shader it meets to its own list, so a first run still compiles while you play, and later runs hardly do.
- **Known work in progress**:
  - Reaching a steady 30 FPS. The drops in heavy fights come mostly from the processor, and some scenes of the second mission also keep the GPU busy for more than a 30 FPS frame allows.
  - Nothing after the second mission has been tested on a console yet.

---

## Prerequisites

### 1. Host Toolchain (Windows 10/11 PowerShell or POSIX/WSL2)
- **devkitPro** (`C:\msys64\opt\devkitpro` on Windows or `/opt/devkitpro` on Linux/WSL2) with:
  - `devkitA64` (`aarch64-none-elf-gcc/g++`)
  - `libnx`, `deko3d`, `uam`, `switch-portlibs`, `nacptool`, `elf2nro`
- **CMake** (≥ 3.24) and **Ninja**
- **Python 3** (≥ 3.10)
- **Host C++20 compiler** (LLVM/Clang or MSVC Build Tools) for host-side validation tests

### 2. Legally Obtained Game Files (Local Only — Never Committed)
Place your own dumped US *Drakengard 3* files in `game_files/`:
- US Base Game (`BLUS31197` disc dump or `NPUB31251` PSN dump)
- US 1.01 Update (`PATCH` files + decrypted 1.01 `EBOOT_101.ELF`)

Verify your environment and game files (read-only):
```powershell
.\tools\check_env.ps1
python tools\verify_game_files.py
```

---

## Building From Source

All commands run from the repository root (`D:\drakengard-nx`):

### 1. Lift PPU & SPU Game Code Locally
Generates recompiled C++ translation units into the strictly `.gitignore`d `build/lifted/` directory from your local decrypted 1.01 `EBOOT.elf`:
```powershell
python tools\lift_dod3.py
```

### 2. Build & Run Host PC Validation (Optional Sanity Check)
Verifies portable runtime logic and NEON/SIMD parity tests on your host PC:
```powershell
.\tools\build_pc.ps1
```

### 3. Build Nintendo Switch `.nro`
```powershell
.\tools\build_nx.ps1 -Jobs 8
```
- Output: `build\nx-release\drakengard_nx.nro`
- Full build log: `logs\build_nx.log`
- *(Note: The first build compiling all 14 lifted `ppu_recomp_*.cpp` translation units takes significant time; subsequent incremental builds of `src/` take ~20 seconds. Avoid `-Reconfigure` unless CMake options change.)*

Optional: `-Order <file>` places the listed functions next to each other in the binary, which is meant to save instruction cache misses (its gain has not been measured by itself). Make the list from a profile of your own run with `python tools\order_functions.py`. It holds names from the game's lifted code, so keep it in a git-ignored folder such as `out/`.

---

## Switch SD Card Layout & Deployment

> **Title Takeover / Forwarder Required**: *Drakengard 3* requires ~3.2 GiB RAM. **Applet mode (~400 MiB) is unsupported** and will refuse to launch. Launch via Title Takeover (hold `R` while opening a game) or a Sphaira 4-core forwarder.

Copy `drakengard_nx.nro` and your legally dumped game files onto your Switch SD card:

```text
sdmc:/switch/drakengard-nx/
├── drakengard_nx.nro
├── EBOOT_101.ELF              # Your decrypted US 1.01 EBOOT
├── settings.txt               # Optional runtime tuning overrides
├── game/                      # Your US BLUS31197 / NPUB31251 + 1.01 PATCH files
├── gamedata/                  # User save data (NEVER overwritten by deploy scripts)
├── shader_cache/              # Persistent on-console DKSH cache (shaders.pak)
└── SD_LOG/                    # Runtime telemetry & crash logs
```

Deploy updated `.nro` builds directly to an SD card, via `nxlink`, or over USB MTP:
```powershell
# Deploy to mounted SD card (never touches gamedata/)
.\tools\deploy_sd.ps1 -SdDest "E:\switch\drakengard-nx"

# Or deploy via USB MTP (e.g. DBI / Hekate / Sphaira MTP)
.\tools\deploy_mtp.ps1 -NroOnly
```

### Key `settings.txt` Options
```ini
DRK_CPU_MHZ=1581          # Horizon clkrst CPU target (1020, 1224, 1581, 1785, or 0)
DRK_GPU_MHZ=460           # Official handheld profile 0x92220007 (460 MHz GPU / 1600 MHz RAM)
DRK_BIGPAGES=1            # 2 MiB huge pages for 4 GiB guest VM
EVQ_ADDR_WAIT=1           # Horizon kernel address arbitration for LV2 event queues
USLEEP_NX=1               # Horizon usleep fast-path
DRK_THREAD_ALLOC=1        # Per-thread rpmalloc allocator
DRK_THREAD_ALLOC_MB=64    # Shader-compiler arena budget (MiB)
```

The options below are on by default, so a `settings.txt` is not needed. Set one to `0` to turn it off, for example to find out whether it causes a problem:
```ini
DRK_PRELOAD=0             # Load the known shaders behind a progress bar before the game starts
DRK_SPLIT_DRAWS=0         # Send a frame's work to the GPU in parts (default: every 96 draws)
DRK_PLACES=0              # Thread priorities for the busy game, render and sound threads
DRK_FLIP_SOON=0           # Show a finished frame at once instead of at the next 60 Hz beat
DRK_FULL_RATE=0           # Aim the game's own frame limiter at a steady 30 FPS
DRK_POLLS=0               # Let the render thread sleep while it waits for the GPU
DRK_PHYS=0                # At most two longer physics steps in a slow frame instead of many short ones
```

For measuring, `DRK_PERF_AB=<frames>` lets several setups take turns while the game runs and writes one timing line for each to the log. `src/gpu/rsx_deko3d_backend.c` lists the setups.

---

## Documentation

- [`docs/ARCHITECTURE_GAP_ANALYSIS.md`](docs/ARCHITECTURE_GAP_ANALYSIS.md) — Deep dive into `ps3recomp`, `dod3-decomp`, RSX → `deko3D` UE3 gaps, and Switch hardware constraints.
- [`docs/MILESTONES.md`](docs/MILESTONES.md) — Phased bring-up roadmap (M0–M5).
- [`PROJECT-LOG.md`](PROJECT-LOG.md) — Chronological engineering log of milestones, benchmarks, and bug fixes.

---

## Credits & Upstream Projects

- **[`soyjxck/dod3-recomp`](https://github.com/soyjxck/dod3-recomp)** — Upstream *Drakengard 3* static recompilation, `ps3recomp`, `dod3-decomp`, and `rsx_draw_engine`.
- **[`liartes/demons-souls-nx`](https://github.com/liartes/demons-souls-nx)** — Primary Nintendo Switch `ps3recomp` + `deko3D` + `uam` + Horizon OS platform architecture reference.
- **[devkitPro](https://devkitpro.org/)** — `devkitA64`, `libnx`, `deko3d`, and `uam`.
- **[rpmalloc](https://github.com/mjansson/rpmalloc)**, **[glslang](https://github.com/KhronosGroup/glslang)**, **[SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross)**, and **SPIRV-Tools**.
- **[AMD FidelityFX FSR 1](https://github.com/GPUOpen-Effects/FidelityFX-FSR)** (MIT).
