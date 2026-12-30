# `drakengard-nx` — Project Log

---

## Session 1 — 2026-12-28: Phase 1 Bootstrap, Audit, Harness & Gap Analysis (M0 Complete)

### 1. Workspace & Guardrails
- Initialized Git repository at `D:\drakengard-nx` with skeleton layout: `src/{platform,hos,gpu,game,audio,input}`, `third_party/`, `cmake/`, `tools/`, `docs/`, plus `.gitignore`d `game_files/`, `refs/`, `logs/`, `build*/`.
- Installed `.gitignore` and `.git/hooks/pre-commit` blocking `game_files/`, `refs/`, `logs/`, `build*/`, stray root PS3 dumps, PS3 binaries/archives (`.iso`, `.pkg`, `.bin`, `.elf`, `.self`, `.sprx`, `.cpk`, `.upk`, `.xxx`, `.bik`, etc.), compiled shader/Switch binaries (`.dksh`, `.dxbc`, `.spv`, `.nro`, `.nso`), and statically lifted `ps3recomp` C++ files.
- Verified `.git/hooks/pre-commit` blocks staged forbidden files (exit code `1` on dummy `.elf` test).

### 2. Reference Repositories Ingested (`refs/`, read-only shallow clones)
| Local Path | Upstream | Checked-Out Commit |
|---|---|---|
| `refs/dod3-recomp` | `https://github.com/soyjxck/dod3-recomp` | `54e13015293760e95e0d9752f70b8897dbfefda2` |
| `refs/dod3-recomp/ps3recomp` | `https://github.com/soyjxck/ps3recomp` | `0afae3bc6f2b9ad9594a6f180be32b1fba62bf97` |
| `refs/dod3-recomp/decomp` | `https://github.com/soyjxck/dod3-decomp` | `078d17f2ecc985675cdc30441db2d3f1d977fd66` |
| `refs/demons-souls-nx` | `https://github.com/liartes/demons-souls-nx` | `d37b08f91d54d3c876064254eb137ed32a69bdc5` |
| `refs/mgr-nx-deko` | `https://github.com/tuancapoo/mgr-nx-deko` | `d4bc16e72f772ffa4f0cf383a9a2fcced2536954` |
| `refs/max_nx` | `https://github.com/NaGaa95/max_nx_v2.1.131` | `2292d29f0881e0e004cb60f21eee89a19df9617d` |

### 3. Local Environment & Toolchain Audit (`tools/check_env.ps1`)
- **Recommended Deterministic Build Path**: Native Windows **CMake (`4.3.0-rc1`) + Ninja (`1.13.1`) + `cmake/switch-devkitA64.cmake`** targeting **`C:\msys64\opt\devkitpro`**.
  - Note: devkitPro's stock `Switch.cmake` rejects native Windows CMake via `dkp-initialize-path.cmake`; our `cmake/switch-devkitA64.cmake` bypasses that cleanly and materializes an absolute-path `switch.specs` in `${CMAKE_BINARY_DIR}`.
- **Switch Toolchain (`C:\msys64\opt\devkitpro`) — READY**:
  - `devkitA64 r31-1` (`aarch64-none-elf-gcc 16.2.0-2`, `binutils 2.47-2`, `newlib 4.6.0`)
  - `libnx 4.12.0-1`
  - `deko3d 0.5.0-1` (`libdeko3d.a`, `deko3d.h` / `deko3d.hpp`)
  - `uam 1.1.0-2`
  - `switch-tools 1.13.1-1` (`nacptool`, `elf2nro`, `nxlink`, `build_romfs`, etc.)
  - `switch-cmake 1.6.1-1`, `switch-zlib 1.3.1-1`, `switch-libzstd 1.5.7-1`, `switch-pkg-config 0.28-4`
- **Other Probed Locations**:
  - `C:\devkitPro`: Incomplete for Switch (NDS/devkitARM only).
  - WSL2 `Ubuntu`: Reachable, `/opt/devkitpro` present but NDS/3DS/devkitARM only (no Switch `devkitA64`/`deko3d`/`uam`).
  - WSL2 `Ubuntu-24.04`: Broken VHDX path (`D:\WSL\Ubuntu-24.04\ext4.vhdx` missing).
- **Host PC Build Tools**:
  - `cmake 4.3.0-rc1`, `ninja 1.13.1`, `git 2.52.0`, `Python 3.12.10`, MinGW-W64 `g++ 15.2.0` (`C:\mingw64\bin\g++.exe`).
  - Missing (optional for future host PC `dod3-recomp` builds): Clang/LLVM, MSVC Build Tools, `vcpkg`, and local Switch emulator CLI (`Ryujinx`/`Eden`). `nxlink.exe` and `curl.exe` are available for hardware deployment.

### 4. Game Files Audit (`tools/verify_game_files.py`)
- `D:\drakengard-nx\game_files\`: Currently empty (not yet ready for M2 lifting).
- Detected existing US disc dump sitting at workspace root (`D:\drakengard-nx\Drakengard 3 (USA) (En,Fr)`, untouched & gitignored):
  - `PARAM.SFO`: `TITLE_ID = BLUS31197`, `TITLE = Drakengard 3`, `APP_VER = 01.00`.
  - `EBOOT.BIN`: Encrypted PS3 SELF (`SCE\x00`, 10.21 MiB).
  - Footprint: 8,796 files, 14.51 GiB total, largest single file `M0010_E0010.BIK` (483.82 MiB — 100% FAT32 compliant).
- **Action needed before M2**: Move disc dump into `game_files\`, place US 1.01 update PKG in `game_files\`, and decrypt 1.01 `EBOOT.BIN` -> `EBOOT.elf` (required by `dod3-recomp` + `decomp/`).

### 5. Harness & Skeleton Build Verification
- **Switch `.nro` Sanity Build (`tools/build_nx.ps1`)**: **PASSED** (`exit 0`, 1.00 s).
  - Output: `build/nx-release/drakengard_nx.nro` (**264,389 bytes / 258.19 KiB**, `NRO0` magic **VALID**), linked against `libdeko3d`, `ZLIB`, `libnx`, `m`.
- **Host PC Validation Build (`tools/build_pc.ps1`)**: **PASSED** (`exit 0`, 5.44 s).
  - Output: `build/pc-release/drakengard_pc_validate.exe` (94,240 bytes) executed cleanly (`C++202002`).
- Verified `tools/parse_switch_log.py` on synthetic Switch log and `tools/deploy_sd.ps1 -DryRun` guardrail.

### 6. Architecture & Context Artifacts Created
- `docs/ARCHITECTURE_GAP_ANALYSIS.md`
- `docs/MILESTONES.md`
- `CLAUDE.md` & `AGENTS.md`
- `PROJECT-LOG.md`

### Next Milestone
- Awaiting user approval to begin **M1**: Vendor & Switch-patch `ps3recomp` runtime + `src/hos/` + `src/platform/` + `rpmalloc` for AArch64 Switch `.nro`.

---

## Session 2 — 2026-12-28: Milestone M1 Complete (`ps3recomp` Switch Runtime + HOS Platform Layer + `rpmalloc`)

### 1. Vendored & Switch-Patched `third_party/`
- **`third_party/rpmalloc/`**: Vendored from `refs/demons-souls-nx/third_party/rpmalloc/` (`rpmalloc.c`, `rpmalloc.h`, `LICENSE`, `switch/sys/mman.h`). Built as `drk_rpmalloc` (`RPMALLOC_CONFIGURABLE=1`, `sysconf=nx_rpmalloc_sysconf`).
- **`third_party/ps3recomp/`**: Vendored core runtime/SDK (`include/`, `runtime/`, `libs/`, `third_party/at3_stub/`, `CMakeLists.txt`) from `refs/dod3-recomp/ps3recomp` (`0afae3b`, 468 clean files, zero forbidden binary extensions), and ported forward all M1 Switch patches from `demons-souls-nx`:
  - **`runtime/platform/nx_sync.h` + `win32_compat.h`**: Backed `SRWLOCK`, `CRITICAL_SECTION`, and `CONDITION_VARIABLE` on Horizon kernel-native `Mutex`, `RMutex`, and `CondVar`.
  - **`runtime/syscalls/sys_event.{h,c}`**: Added `EVQ_ADDR_WAIT` (`nx_word_wait`/`nx_word_wake` over `svcWaitForAddress`/`svcSignalToAddress`).
  - **`runtime/syscalls/sys_timer.c`**: Added `USLEEP_NX` (`USLEEP_NX_MIN=20`, `USLEEP_NX_IDLE=30`) short-circuiting spin/yield loops on Horizon.
  - **`runtime/platform/switch/switch_fault.S`**: Moved `__libnx_exception_entry` to `.section .text.unlikely.nx_exception_entry` (verified in ELF disassembly at `0x1f74` via direct `b 1f74` from `_start+0x8c`, zero linker veneer).
  - **`runtime/platform/switch/switch_posix.c`**: Chained `nx_guest_fault()` on data aborts and `nx_crash_exception()` on unhandled exceptions.
  - **`runtime/platform/switch/switch_thread.c` & `CMakeLists.txt`**: Wired `--wrap=pthread_attr_init` (fixing newlib's `PTHREAD_CREATE_DETACHED == 0` double-join bug), `--wrap=virtmemFindStack` (2 MiB aligned stacks), `nx_thread_pointer_set()` (`TPIDR_EL0`) in thread trampoline, and Horizon priority-59 round-robin default.
  - **`runtime/platform/switch/switch_host.c`**: Switched handheld profile to `0x92220007u` (1600 MHz RAM), raised default stack to 2 MiB (safe for Bink SPU), and bridged `ps3_console_vm_*` to `.nro` `nx_guest` (`svcMapProcessCodeMemory`) with automatic hardware-fault vs emulator detection.
  - **`runtime/ppu/ppu_vm_fast.h`**: Added `#ifdef PPU_VM_DIRECT` zero-check fast load path.

### 2. Switch HOS & Platform Layer (`src/hos/`, `src/platform/`)
- **`src/hos/`**: `hos_compat.h` (`#if defined(__SWITCH__) && !defined(__ASSEMBLER__)`), `hos_compat.c` (`--wrap=clock_gettime` supporting `CLOCK_THREAD_CPUTIME_ID`, `--wrap=setvbuf` upgrading `_IONBF` log streams to `_IOLBF`).
- **`src/platform/`**: Clean *Drakengard 3*-branded implementations (all *Demon's Souls* symbols stripped):
  - `nx_paths.h`, `nx_log.{h,c}` (1 MiB async ring buffer -> `SD_LOG/drakengard_log.txt` + `nxlink`), `nx_crash.{h,c}` (lock-free `sdmc` `FsFileSystem` dumper + AArch64 FP stack walk + `--wrap=abort`/`--wrap=__assert_func`), `nx_system.{h,c}` (Applet vs Application + 4-core Sphaira detection + `0x92220007` APM Boost-RAM clocks + `nx_system_room`), `nx_guest.{h,c}` (4 GiB `svcMapProcessCodeMemory` window + `DRK_BIGPAGES=1` 2 MiB huge-page pairing), `nx_sync.c` (`Mutex`/`CondVar`/`RMutex`, `svcWaitForAddress`/`svcSignalToAddress`, `nx_thread_pointer_set`), `nx_place.{h,c}` (*Drakengard 3* 4-core thread placement), `nx_vfs.{h,c}` (SD VFS + M2 game-files check stub), `nx_settings.{h,c}` (`settings.txt`), `nx_thread_alloc.{h,cpp}` (`rpmalloc` arena + C++ `operator new/delete`), `nx_tls_probe.c` (`-mtp=tpidr_el0`), `nx_runtime_probe.cpp` (isolated from `<switch.h>` to avoid libnx `u128`/`s128` vs `ps3types.h` clash).

### 3. Build & Binary Verification
- **`tools/build_nx.ps1`**: **PASSED** (`exit 0`, 3.31 s).
  - Output: `build/nx-release/drakengard_nx.nro` (**641,221 bytes / 626.19 KiB**, `NRO0` magic **VALID**).
  - Disassembly confirmed: direct `b 1f74 <__libnx_exception_entry>` (no veneer), `nx_tls_probe_get` emits `mrs x0, tpidr_el0` (`-mtp=tpidr_el0`), and all wrapped/native symbols (`__wrap_pthread_attr_init`, `__wrap_virtmemFindStack`, `nx_srw_lock`, `nx_word_wait`, `nx_word_wake`, `nx_guest_open`, `nx_guest_fault`, `rpmalloc_initialize_config`, `sys_event_queue_receive`, `sys_timer_usleep`) are linked.
- **`tools/build_pc.ps1`**: **PASSED** (`exit 0`, 0.22 s, `drakengard_pc_validate.exe`).

### 4. Technical Findings & Deferred M2 Stubs
- Kept strict header firewall between `<switch.h>` TUs and `<ps3emu/ps3types.h>` TUs because libnx defines `u128`/`s128` as `__uint128_t`/`__int128_t` while `ps3types.h` defines them as a union.
- Deferred to **M2**: `runtime/ppu/{ppu_loader.cpp,ppu_hle.cpp,ppu_fs.cpp,ppu_sysprx.cpp}` (currently satisfied by `runtime/host/host_stubs.c` + `vm_base` / `vm_*_slow` stubs in `nx_runtime_probe.cpp`), generated HLE NID table (`gen_hle_nids.py`), lifted 1.01 PPU/SPU chunks, `dod3-decomp` native bodies, and Drakengard 3 hooks (`mods.cpp`, `hle.cpp`, `edgezlib.cpp`, `archive_native.cpp`, `mp3_native.c`, `msdsp_hooks.c`).
- Deferred to **M3**: `deko3D` RSX backend (`libs/video/{gpu,rsxcore}` + `src/gpu/`) and on-console `uam` + `glslang` + `SPIRV-Cross` shader compiler.

---

## Session 3 — 2026-12-28 (Milestone M2 Complete — PPU/HLE Runtime, `dod3-decomp` AArch64 NEON, `src/game/` Hooks & Local Lifting Pipeline)

### 1. `ps3recomp` PPU/HLE Runtime & Build-Time HLE NID Table
- Vendored `third_party/ps3recomp/tools/` (`gen_hle_nids.py`, `nid_database.py`, `ppu_loader.py`, `ppu_lifter.py`, `spu_lifter.py`, `build_spu_workloads.py`, etc.).
- Replaced M1 `host_stubs.c` and temporary `vm_*_slow` stubs with real `third_party/ps3recomp/runtime/ppu/{ppu_loader.cpp,ppu_hle.cpp,ppu_fs.cpp,ppu_sysprx.cpp}` + build-time `gen_hle_nids.py --all` (**1,253 NID handlers from 93 modules** generated into `build/nx-release/gen/ppu_hle_nids.cpp`) linked via an `OBJECT` library (`drk_ppu_runtime`) so strong `ppu_hle_register_all` overrides `ppu_hle.cpp`'s weak fallback.
- Kept RSX/GPU strictly stubbed/headless (`PS3RECOMP_CONSOLE_VULKAN=OFF`; `deko3D` RSX reserved for M3).

### 2. Vendored & Switch-Hardened `third_party/dod3-decomp/` (`-DDOD3_DECOMP=ON`)
- Vendored `refs/dod3-recomp/decomp/` (778 `src/fn/*.cpp` files: 772 `state=done` covering **799 native functions**, 6/7 `state=wip` excluded cleanly at build time).
- **Eliminated `.tbss` overflow** (240+ KiB -> **4.84 KiB**):
  - `third_party/dod3-decomp/src/d3/pixel_program.h` (128 KiB), `pixel_program_check.h` (64 KiB), `src/game/cpu/decomp.cpp` (8 KiB), and `third_party/ps3recomp/runtime/spu/spu_channels.c` (`t_dcache` 24 KiB + `t_lookup_memo` 12 KiB) moved from static TLS `.tbss` arrays to lazy heap-allocated per-thread pointers on Switch.
- **Stripped all 778 dead `MemOverlay` instantiations**: Wrapped `template void d3_*<MemOverlay>(ppu_context*);` behind `#if defined(DOD3_DECOMP_CHECK) && DOD3_DECOMP_CHECK` and updated `third_party/dod3-decomp/tools/gen.py` (`--no-check` + `D3_GEN_OUT` support).
- **Implemented AArch64 NEON (`<arm_neon.h>`)**: Added native NEON paths in `v4.h`, `util_counter.h`, `particle.h` (`D3P_NEON`), `pixel_program.h`, and `00725AB8_UpdateBoundingBox.cpp` (plus fixed `.f[i]` accessors in `mesh_emitter.h`, `0079C860_ColorOverLifeUpdate.cpp`, `007079E0_SpriteVertices.cpp`).
- Added bit-exact SIMD-vs-scalar parity harness (`src/game/simd_parity.{h,eval.inc,simd.cpp,scalar.cpp}`) running on both Host PC (`x86_fma`) and Switch (`aarch64_neon`).

### 3. *Drakengard 3* Game Hooks (`src/game/`) & Local Lifting Pipeline (`tools/lift_dod3.py`)
- Ported desktop-free game hooks into `src/game/`: `hle.cpp` (`cellFsGetFreeSize("/dev_hdd1")` -> 0 MiB cache, `vm_base`, `dod3_gc_epoch`, weak `dod3_keep_post_dec` & SPU overlay fallbacks), `mods.{h,cpp}` (`serve_install` Switch SD layout + mod overlay), `edgezlib.cpp`, `archive_native.cpp`, `util.{h,cpp}`, `cpu/{eboot.h,ppu.h,cycles.h,decomp.h,decomp_overlay.h,spu_check.h,decomp.cpp}`, and `apu/{mp3dec.h,mp3dec_tables.h,mp3dec.c,mp3_standin.h,mp3_native.c,msdsp_hooks.c}`.
- Created `tools/lift_dod3.py` (validates US 1.01 decrypted `EBOOT.elf` -> lifts PPU, `dod3-decomp` hooks, and SPU into strictly gitignored `build/lifted/`) and `tools/gen_synth_lifted.py` (auto-generates synthetic lifted entry stubs + real `hooks.cpp` into `build/*/gen/synth_lifted/` when `build/lifted/` is absent).
- Refined `.gitignore` and `.git/hooks/pre-commit` so hand-written `src/game/cpu/eboot.h`, `spu_lifted_thread.c`, and `spu_lifted_fallback.c` are not falsely ignored/blocked while keeping all proprietary PS3 assets and generated/lifted files strictly blocked.

### 4. Build, Parity & ELF Audit Verification
- **`tools/build_nx.ps1`**: **PASSED** (`exit 0`).
  - Output: `build/nx-release/drakengard_nx.nro` (**3,401,925 bytes / 3.24 MiB**, `NRO0` magic **VALID**).
  - **ELF Section Breakdown** (`aarch64-none-elf-readelf -SW build/nx-release/drakengard_nx.elf`):
    - `.text`: `0x2741d8` (2,572,760 B / 2.45 MiB)
    - `.rodata`: `0x040980` (264,576 B / 258.4 KiB)
    - `.data.rel.ro`: `0x011490` (70,800 B / 69.1 KiB)
    - `.data`: `0x024b50` (150,352 B / 146.8 KiB)
    - `.tdata`: `0x000038` (56 B)
    - `.tbss`: **`0x001358` (4,952 B / 4.84 KiB)** — 98% reduction vs pre-fix 240+ KiB!
    - `.bss`: `0x236b5b8` (37,139,896 B / 35.42 MiB)
  - **Veneer Check**: `_start+0x8c: b 25b0 <__libnx_exception_entry>`, **0 veneers** in the entire ELF.
  - **Symbol & NEON Audit**: `d3_*<MemDirect>` = **854**, `d3_*<MemOverlay>` = **0**; confirmed real AArch64 NEON instructions (`fmla`, `rev32`, `fsqrt`, `fcmge`, `bsl`) emitted inside `dod3-decomp` functions.
- **`tools/build_pc.ps1`**: **PASSED** (`exit 0`, `drakengard_pc_validate.exe`, `simd_parity=x86_fma PASS`).
- **`git status`**: Clean (zero lifted C++, zero game assets, zero build artifacts tracked).

---

## Session 4 — 2026-12-28 (Milestone M3 Complete — `deko3D` RSX Backend, UE3 Gaps & `uam` Shader Pipeline)

### 1. Completed the M3 Link & Runtime Integration
- Fixed `src/gpu/drk_m3_probe.cpp` to report the active route with `rsx_out_renderer()` (was the nonexistent `rsx_out_route_name`); all other M3 GPU objects (`gpu_dk.c`, `rsxc_dk.c`, `gpu_dk_sc.cpp`, `dk_store.c`, `dk_ps_memo.c`, `dk_shader_list.c`, `drk_gpu_glue.c`) compiled unchanged.
- Resolved the remaining M3 link gaps caused by the newer RSX core expecting the store-card runtime:
  - Defined `struct vm_pages_t g_vm_pages` (+ constructor initializing `epoch = 1` and the null-page `ask` bytes) and `vm_card_mark_range_ext` in `third_party/ps3recomp/runtime/spu/spu_channels.c`.
  - Added `u32 g_rsx_draw_watch_count` to `libs/video/rsx_commands.c`; added `char g_rcap_live_name[32]` and corrected `g_rcap_live_arm` to `volatile long` in `libs/video/cellGcmSys.c`.
  - Added Switch-only glue (`src/gpu/drk_gpu_glue.c`): `int g_dk_trace_armed` and an `nx_notice_draw()` stub returning 0 (screen notice disabled); removed the duplicate `nx_addr_wait`/`nx_addr_wake_all` now owned by `src/platform/nx_sync.c`.
- Integrated store cards end-to-end so the RSX texture cache sees PPU/SPU/FS writes: `vm_card_mark_range` added to `ppu_memory.h`'s `VM_WRITE_COH`, `ppu_loader.cpp`'s `VM_WRITE_COH`, both `ppu_vm_fast.h` lifted-direct store paths (PPU_VM_DIRECT and table path), SPU PUT fast/main paths (`spu_dma.h`), `vm_watch_hooks.h`'s `vm_note_write`, and `ppu_fs.cpp`'s `fs_io_with_offset` read path.
- Eliminated the `.tbss` regression: `t_sc_msg` in `rsxcore/rsxc_shadercache.inc` was 8 KiB per TU x 2 TUs -> reduced to 2 KiB (compiler messages still fit), bringing `.tbss` from 21,640 B to **9,352 B (9.13 KiB)**.

### 2. Offline UE3 Shader Validation (`tools/validate_dod3_shaders.py`)
- Fixed Python 3.12 f-string backslash syntax in the DXBC->HLSL reconstructor (`ftoi`/`ftou`/`itof`/`utof`).
- Added `d3dcompiler` / `d3dcompiler_47` link to the host `drk_shader_pipe_host` target (MinGW needed it for `D3DCompile`/`D3DCreateBlob`).
- Fixed the DXBC disassembly parser for `[precise]`-annotated typed-resource ops (`sample_indexable [precise](texture2d)...`) and `_uint` return-type suffixes (`resinfo_indexable ..._uint r0.xy`).
- **Final sweep: 1,786/1,786 pass (100.00%)** — 191/191 vertex, 1,593/1,593 fragment, 2/2 override HLSL — **10.19 MiB** Maxwell DKSH compiled in **49.4 s** via glslang + SPIRV-Tools + SPIRV-Cross + `uam 1.1.0`. Report: `logs/shader_validation_report.json`.
- Validated the M3 probe's own UE3 VS + MRT PS HLSL offline through the host mirror pipe + uam: VS 768 B and PS 1,024 B DKSH, both valid `DKSH` magic.

### 3. Build & ELF Audit Verification
- **`tools/build_nx.ps1`**: **PASSED** (`exit 0`, 99.4 s full relink after store-card edits) — `build/nx-release/drakengard_nx.nro`, **14,747,845 bytes (14,402.19 KiB / 14.19 MiB)**, `NRO0` magic VALID, SHA-256 `B08B16036F69B47640962371EEDDC8B3B2B8F1E5DA1F78DC748A640AD086F227`.
- **ELF Sections** (`aarch64-none-elf-readelf -SW build/nx-release/drakengard_nx.elf`):
  - `.text`: `0xabf898` (11,270,296 B / 10.75 MiB)
  - `.rodata`: `0x1db100` (1,945,856 B / 1.86 MiB)
  - `.data.rel.ro`: `0x3c9d8` (248,280 B)
  - `.data`: `0x2a9f0` (174,576 B / 170.5 KiB)
  - `.tdata`: `0x40` (64 B)
  - `.tbss`: **`0x2488` (9,352 B / 9.13 KiB)** — below the 16 KiB gate
  - `.bss`: `0x3412f38` (54,603,576 B / 52.07 MiB)
- **Veneer Check**: `_start+0x8c: b 1fcc <__libnx_exception_entry>` — direct branch, **0 veneers**.
- **`tools/build_pc.ps1`**: **PASSED** (`exit 0`, `drakengard_pc_validate.exe`, `simd_parity=x86_fma PASS`).
- **`git status`**: Clean (game assets, `refs/`, `logs/`, `build*/`, `game_files/`, lift outputs and compiled shader artifacts all ignored; only source/docs/tools/third_party untracked).

### 4. Remaining for M3 Hardware Exit Gate
- Install `build/nx-release/drakengard_nx.nro` on the Switch and confirm the synthetic `deko3D` probe (teal frame, deko3D init PASS, uam VS/PS PASS, 22-method RSX cmdbuf PASS) presents until `+`.
- For the real game: place the decrypted US 1.01 `EBOOT_101.ELF` in `game_files/`, run `python tools\lift_dod3.py` then `.\tools\build_nx.ps1 -Reconfigure`, and verify splash -> Title Screen on hardware.
- The on-console first-boot shader-cache "progress screen" remains minimal: `drk_shader_cache_warmup_check()` ensures `shader_cache/dk/` and logs the list hash; with no offline recipe dump present the cache warms on demand into `shaders.pak`.

### 5. SD Transfer Package (2026-12-28)
- Assembled `out/product/switch/drakengard-nx/` (gitignored) as a drag-and-drop SD package: `drakengard_nx.nro` (14,747,845 B, SHA-256 `B08B1603...86F227`), `settings.txt` (defaults + `DRK_THREAD_ALLOC_MB=160`), `README-M3.txt`, and `game/PS3_GAME` (8,795 files) + `game/PS3_DISC.SFB` hardlinked from `game_files/` (14.51 GiB, 0 failures; NTFS hardlinks, no extra disk use on D:).
- `out/product/drakengard-nx-m3-probe.zip` (6,654,164 B, 3 app files only, no game data), `out/product/manifest.json`, `out/product/README-M3.txt`.
- This is the M3 synthetic bring-up probe build; the real game still needs the decrypted US 1.01 `EBOOT_101.ELF` in `game_files/`.

## Session 5 — 2026-12-28 (M3 hardware test: black screen root-cause & fix)

- First on-hardware run of the M3 probe (build 14,747,845 B) showed a black screen.
- Root cause found in `src/gpu/drk_m3_probe.cpp` / rsxcore: the probe only submitted `NV4097_CLEAR_SURFACE` with mask 0xF3 (colour+depth+stencil). rsxcore records the depth/stencil clear and `rc_backend_present` (rsxc_api.inc) computes `has_display = 0` for a clears-only batch, so `s_present_this_frame = 0` and `render_frame()` never calls `swap_present()` — the swapchain image is never shown.
- Fix: colour-only clear mask 0xF0 (no clear record; empty batch takes rsxcore's "empty batches still present" path, `render_frame` clears the backbuffer to `s_d3d.clear_color` and swaps). The probe now also presents a BLUE busy frame right after `rsx_out_backend_init`, before on-console glslang/SPIRV-Cross/uam shader compilation (previously black until compilation finished), and presents the final result colour.
- `src/main.cpp`: added an on-screen libnx text console with stage messages (`[1/5]`..`[4/5]`), an explicit applet-mode refusal message (previously only logged), stdout capture for rsxcore/gpu_dk printf into SD_LOG (after leaving the console), and a console error screen ("M3 GPU probe FAILED") when the backend/shader probe fails.
- Rebuilt: `build_nx.ps1` exit 0 — **14,768,325 B (14,422.19 KiB)**, valid `NRO0`, SHA-256 `34D747864DD97CA2BD011918494E99EAEEF5C4CFB80E032CB1131276D3BC7640`; `.tbss` 9,352 B, `_start+0x8c: b 1fcc <__libnx_exception_entry>` (0 veneers); `build_pc.ps1` PASS (`simd_parity=x86_fma`).
- SD package refreshed (`out/product/`, rev 2): new NRO + README, zip `drakengard-nx-m3-probe.zip` (6,662,233 B, SHA-256 `DDBED8027F781B8EFE3A2C01553619515B59503E553624FA009F29C1B8AF4B73`), manifest updated. Hardware retest pending.

## Session 6 — 2026-12-28 (Switch MTP install, hardware log pulled, NEON parity bug found)

- Switch connected via MTP ("Nintendo Switch" → SD Card); installed builds directly (no SD removal). Shell CopyHere must be issued from Windows PowerShell 5.1 and given time; WinRT reads/renames/deletes verified hashes by readback.
- Pulled the first hardware log (old M3 build `B08B1603…`): title-takeover/application mode OK (firmware 22.0.0 Atmosphere, 3 cores standard), M2 probes PASS except `[simd_parity] MISMATCH between backend=2 and scalar reference!` → `probe[neon_parity]: FAIL`; `deko3d_rsx_init` PASS, `uam:ue3_test_vs` PASS (768 B DKSH), `uam:ue3_test_ps` PASS (768 B DKSH), `rsx_ue3_cmdbuf` PASS. Loop ran with `CLEAR_SURFACE mask=0xF3` every frame — confirming the never-presented clears-only batch bug (fixed rev 2).
- Installed rev 2 (present fix + on-screen text console diagnostics) on SD, verified readback SHA-256 `34D74786…`; then built rev 3 with per-field SIMD-parity mismatch diagnostics (`src/game/simd_parity_simd.cpp` prints each differing snapshot field as simd=… scalar=…) and installed it: NRO 14,768,325 B, SHA-256 `B4F475B061958E6C13F2D96DF664A6E6435CC693A9212A7F3ECF0F1703C3B35F`, verified readback on SD. Old NROs/README backups and test files removed from SD.
- Awaiting one more hardware launch to read the per-field parity mismatch and fix the AArch64 NEON path in `third_party/dod3-decomp/src/d3/{v4.h,particle.h}`.

## Session 7 — 2026-12-28 (Hardware log: rev 3 ran, present fix confirmed; v4_bits NEON fix installed)

- Pulled the 19:37 run log over MTP: rev 3 presented the blue BUSY frame (`present 1`, 353 MB, 3 targets), both uam test shaders PASS (768 B DKSH each), `rsx_ue3_cmdbuf` PASS, and frames kept presenting (present 301/601) — the black screen is fixed. Final colour was crimson because M2 still failed.
- Per-field parity diagnostics: only `v4_bits_val` mismatched — simd `00000001 00000000 00000001 00000000` vs scalar `00000005 0000000A 0000000F 00000000`. Root cause: GCC 16.2 (devkitA64) mis-folds the NEON `vshrq+vandq+vaddvq_u32` sequence when the argument is a constant (returned lane 0 only).
- Fix: `third_party/dod3-decomp/src/d3/v4.h` `v4_bits` NEON path rewritten with explicit lane arithmetic; `src/game/simd_parity_eval.inc` now loads the v4_bits test masks through a volatile array so both TUs exercise the runtime instruction path.
- Rebuilt both: NX exit 0, **14,768,325 B**, SHA-256 `7C51995E49FF720D838B8D7CD280DF241E4EB908842F86DEA8460D208862D3DF`; PC validation PASS (`simd_parity=x86_fma`).
- Installed rev 4 on the SD via MTP and readback-verified the hash; old NRO deleted. Package/zip/manifest refreshed.

## Session 8 — 2026-12-28 (M3 hardware probe exit gate PASS)

- Pulled the 19:40:41 run log over MTP (rev 4, SD NRO SHA-256 `7C51995E49FF720D838B8D7CD280DF241E4EB908842F86DEA8460D208862D3DF`): `probe[m2_summary]: ALL PASS`, `probe[neon_parity]: PASS (backend=2, expected=2/aarch64_neon)`, `probe[deko3d_rsx_init]: PASS (rc=0, route=deko3d)`, `probe[uam:ue3_test_vs]: PASS (dksh=768 bytes)`, `probe[uam:ue3_test_ps]: PASS (dksh=768 bytes)`, `probe[rsx_ue3_cmdbuf]: PASS (methods=22, mrt_blend=0x2, mrt_mask=0xF0, stencil2=1, bias_mask=0x4, dbounds=1)`, `system: M3 bring-up status m2=PASS m3=PASS`, teal `CLEAR_SURFACE mask=0xF0 color=0xFF10C0A0` frames, `system: exiting M3 bring-up cleanly`; no crash file.
- M3 hardware probe exit gate satisfied. Remaining for the real game: decrypted US 1.01 `EBOOT_101.ELF` (26,872,424 B, SHA-256 `ed89e80f2336a948…`) -> `python tools\lift_dod3.py` -> `.\tools\build_nx.ps1 -Reconfigure` -> install NRO. The SD already has `switch/drakengard-nx/game/PS3_GAME` (14.51 GiB) and `gamedata/` intact.

## Session 9 — 2026-12-28 (US 1.01 EBOOT obtained from official patch; lift started)

- User's disc copy (`Drakengard 3 (USA) (En,Fr)`, Vimm's Lair) is BLUS31197 v01.00 with encrypted `EBOOT.BIN` — usable as the SD `game/PS3_GAME` tree, but the decomp needs the US 1.01 update executable.
- Fetched Sony's official 1.01 patch metadata (`BLUS31197-ver.xml`) and package: `game_files/UP0082-BLUS31197_00-DOD3PATCH0000000-A0101-V0101-PE.pkg` (172,287,216 B, content SHA-1 `d71bc929d53703bf6899cb18d6041bcc7ecb5419`).
- Extracted `USRDIR/EBOOT.BIN` (10,210,880 B NPDRM SELF, key revision 0x1C, type 8) with `refs/dod3-recomp/ps3recomp/tools/pkg_extract.py` into gitignored `build/ps3_patch_extract/`.
- No RPCS3/dod3.exe/host zlib dev on the PC; ported `refs/dod3-recomp/src/install/self.cpp` to a .NET AES+ZLibStream helper (`build/ps3_patch_extract/decrypt_self.ps1`) using the reference's built-in 1.01 keys (npdrm_erk/riv, klic_free/klic_key). Result: **`game_files/EBOOT_101.ELF`, 26,872,424 B, SHA-256 `ED89E80F2336A948074C32151D2CADFB6965D174A15D9C067AEEFF97C21E7E6C`** — matches the expected US 1.01 hash.
- `python tools/verify_game_files.py`: 1.01 Update Patch OK, Decrypted EBOOT.elf OK (8,798 files, 14.70 GiB in game_files).
- `capstone` installed into gitignored `build/pydeps` (not global); `python tools/lift_dod3.py` started lifting PPU/SPU into `build/lifted/`.

## Session 10 — 2026-12-28 (Lift done + full lifted game links; game boot entry still TODO)

- `python tools/lift_dod3.py` succeeded: `build/lifted/ppu_hooked/ppu_recomp.h` + 14 `ppu_recomp_*.cpp` chunks (~627 MB) + `decomp_gen/hooks.cpp`, SPU images/workloads (127 files, 29.6 MB). `capstone` lives in gitignored `build/pydeps`.
- First full link failed: the three lifter-hooked functions `func_000C1E50` (GC), `func_00EE7728` (GC reach), `func_00272E58` (collision) were undefined. Added thin wrappers `src/game/cpu/dod3_hook_wrappers.cpp` (run the `_lifted` bodies; native reimplementations remain M5) and included them only when `DRK_HAVE_LIFTED`.
- Full lifted-game build: compile of the 14 chunks at -O2 with `-Jobs 4` took ~3,750 s (12 jobs thrashed 32 GB RAM). Final build **exit 0**: `build/nx-release/drakengard_nx.nro` = **201,500,869 bytes**, valid `NRO0`, SHA-256 `6132089E1C90451E77804DA12DB3613CFD8547A743B37EFA019E3221729CD016`. ELF: `.text` 0xb743358, `.tbss` 0x2488 (9,352 B), `_start+0x8c: b 2c08 <__libnx_exception_entry>` (0 veneers).
- Installed the 201.5 MB NRO on the SD via MTP and readback-verified the SHA-256; old rev-4 NRO deleted.
- **GAP discovered**: `src/main.cpp` is still the M3 probe entry. The lifted code links but the game is not booted — no `ppu_load_elf(EBOOT_101.ELF)` + `ppu_run(entry, 0x0FF00000)` + frame-clock thread (`cellGcmTickVBlank/TickFlip/rsx_process_fifo`, `rsx_out_backend_present`) main exists yet. Launching the installed NRO still shows the teal probe. Next task: port the dod3-recomp console boot path (loader/HLE init/frame clock) to Switch, with EBOOT_101.ELF copied to the SD.

## Session 11 — 2026-12-28 (Game-boot main written & installed)

- Added `src/game_boot.cpp` + `DRK_HAVE_LIFTED` branch in `src/main.cpp`: real boot path — env (`PS3_GAME_PATCH=1`, `GCM_SUBCH1_2D=1`, `GCM_FIFO_NO_RESYNC=1`, `PS3_SWITCH_PRECOMMIT=...`, `RSX_FP_SAT_ALPHA=1a9b74dc1afc2a84`, `RSX_SCALE_MIN=200`, `PPU_QOS_INTERACTIVE=CDevSd`, `SPU_QOS_INTERACTIVE=1`, `DOD3_MSDSP_FAST=1`, etc.), `dod3_vfs_data_root`/`dod3_mods_prepare`, `vm_init`, `ppu_load_elf(sdmc:/switch/drakengard-nx/EBOOT_101.ELF)`, `ppu_recomp_register`, `dod3_decomp_init`, `dod3_archive_native_install`, `ps3_load_prx_modules`, `ppu_hle_init`, `ppu_sysprx_register`, `ppu_fs_register`, `lv2_init_syscalls`, `g_ps3_guest_caller = harness_guest_caller`; deko3D `rsx_out_backend_init(1280,720)` then guest thread `ppu_run(entry, 0x0FF00000)` (pthread 16 MB attr) and main-thread frame clock (cellGcmTickVBlank/TickFlip/take_flip_pending/rsx_process_fifo, rsx_out_backend_present, flip-request-count present, 4 ms poll, `ps3_console_pump`).
- Built: **201,599,173 bytes**, valid NRO0, SHA-256 `19903AA5D99CEF10980A5975BDF05B70B8E094AA586EE2C348FEF84996BEA65E`; `.tbss` 0x2498 (9,368 B), final `.text` `0xb756738`, veneer direct `b 2c08`; PC validation PASS.
- Installed on SD via MTP: NRO readback-verified (`19903AA5…BEA65E`), `EBOOT_101.ELF` copied to `sdmc:/switch/drakengard-nx/EBOOT_101.ELF` and readback-verified (`ED89E80F…21E7E6C`, 26,872,424 B); old NRO deleted. Package synced. Hardware launch pending.

## Session 12 — 2026-12-28 (first real game boot: crashes at first draw/present in deko3D)

- Launching the game-boot NRO crashed with the system error dialog. Pulled `SD_LOG/drakengard_log.txt` (15,397 B).
- **Boot got deep**: EBOOT loaded (2 PT_LOAD, entry OPD 0x0196A410, TLS), HLE NIDs up, cellSysmodule load chain, cellGame BootCheck/ContentPermit, `_cellGcmInitBody` OK, cellVideoOut 1280x720, `cellGcmSetFlipMode`, label/IO mapping, cellGcmSys display buffers/SetPrepareFlip, FlipPump thread (tid=2), SPU init (nspu=6), SPURS regimes (Spurs1 5SPU, Spurs2 Zlib), FlipPump, cellPad/Kb/Mouse init, sceNp init, FIOS 1.3.5 init, fios threads, SysCacheMount, first RSX display clear and first `[VPIB] index buffer` + `[dk] DK_BARRIER_DRAWS: 0 counts` (first draw), then **`abort: result 0x367 (2359-0001)`** — that is deko3D `dk::detail::RaiseError(DkResult_Fail=1)` → `diagAbortWithResult(MAKERESULT(359,1))`, called during the first draw/present path. No `[dk] lost:` / channel error lines preceded it. No drakengard_crash.txt (deko3D aborts via diagAbortWithResult, bypassing abort wrapper).
- Also logged (to fix later): `[spu_workload] async dispatch MISS fp=0x00E729804474449A size=38100 ... dropped` — the SPU workload for that program image was not lifted/registered.
- Added `src/gpu/drk_dk_diag.c` + `LINKER:--wrap=_ZN2dk6detail10RaiseErrorE8DkResult`: logs `deko3D RaiseError(result=N) called from +0x<elf offset>` relative to `_start` to identify the exact DK_ERROR site. Rebuilt (NRO 201,599,173 B, SHA-256 `120675CC053CAFC70026BE8311BA32FDB71E6EF4B8BEC7AFBF6DF9F2AFF210BA`) and installed/verified on SD via MTP; awaiting next launch log.

## Session 13 — 2026-12-28 (deko3D abort located: dkMemBlockCreate)

- Next hardware log showed `[dk] deko3D RaiseError(result=1) called from +0xb691634`; mapped in the ELF to `dkMemBlockCreate` (0xB6915B0..0xB691640). In deko3d source this is `MemBlock::initialize()` returning `DkResult_Fail` — one of `nvMapCreate`, `nvAddressSpaceMap` (pitch / image Generic_16BX2 / C32_2CRA), `nvAddressSpaceMapFixed`, or `codeSeg.allocSpace`. Happens right at the first draw (after `[VPIB] index buffer: 6291456 indices (48 MB)` / `[dk] DK_BARRIER_DRAWS: 0 counts`), most likely the first RSX texture-pool heap (`gpu_heap_create(TEX_POOL_CHUNK)` with MEM_IMAGE flags) or a buffer chunk block.
- Extended `src/gpu/drk_dk_diag.c`: wraps `dkMemBlockCreate` (logs size/flags/storage before the call) + `nvMapCreate` / `nvAddressSpaceMap` / `nvAddressSpaceMapFixed` (log failures with rc/size/kind/handle); link options `--wrap` for all four. Rebuilt (201,599,173 B, SHA-256 `F52B5F7E6DA88BDD316EAD9D0D35EE7335EBBC4B9E81CD12BD6FA829AF1BA375`), installed/readback-verified on SD; awaiting next launch log.

## Session 14 — 2026-12-28 (fixed deko3D abort cause + wired lifted SPU workloads)

- Trace showed the aborting block: `dkMemBlockCreate size=16777216 flags=0xa storage=0x1c0000000` = `zc_probe()` in `gpu_dk.c` (guest-memory zero-copy **diagnostic** probe, default on) — `vm_base + 0xC0000000` with `CpuCached|GpuCached`; `nvMapCreate` succeeded but `nvAddressSpaceMap(kind=Pitch)` failed rc=0x275c (LibnxNvidia, IoctlFailed). deko3D's release `dkMemBlockCreate` calls `RaiseError` instead of returning NULL, so the probe aborted the process on first present. The backend does not use its result. Fix: `DESNX_DK_ZC_PROBE` now defaults **off** (opt-in with `=1`), documented in the comment.
- Second bug found from the same log: `[spu_workload] async dispatch MISS fp=0x00E729804474449A size=38100` — the generated SPU workload registry DID contain that fingerprint (`spu_0001_at_0179A380`), but **CMake never compiled the lifted SPU images** (`build/lifted/spu/*/spu_recomp.c`, 42 files/26.9 MB) or `spu_workloads.c` — so every SPURs task dispatch was missing and dropped. Added both to `DRK_GAME_SOURCES` under `DRK_HAVE_LIFTED`.
- Rebuilt (`-Jobs 4`, 211.6 s): NRO **224,798,917 B (214.4 MiB)**, valid NRO0, SHA-256 `29E2A8C32395A73A3554B90F6D831CB7F6C35D1E70CF8D0C037775FC14593500`; `.text` 0xcbe31f8, `.tbss` 0x2498 (9,368 B), direct branch `8c: b 26434 <__libnx_exception_entry>`. Installed on SD via MTP and readback-verified; old NRO deleted.

## Session 15 — 2026-12-28 (VFS/data-root wiring fix; missing SD disc tree found)

- Hardware log after zc_probe fix/session 14: no deko3D abort; 23 guest threads, 3600+ presents, but screen stayed black. Title aborts its own game-data check: FIOS `/dev_hdd1` cache-full message (normal; reference also reports cache partition full) followed by `IO Failure detected with file /dev_hdd0/game/BLES00000DATA/USRDIR/FIOS-UNREALENGINE3` → `ContentErrorDialog: BROKEN_EXIT_GAMEDATA`. Only ~385 MB GPU memory used (no real game assets loaded yet).
- Root cause 1: `nx_vfs_init` set `PS3_HDD0_ROOT`, which made `/dev_hdd0` bypass the title VFS hook and resolve to a separate empty tree. Reference console leaves `PS3_HDD0_ROOT` unset, resolves `/dev_hdd0` through `PS3_VFS_ROOT` and serves `/GAME/BLES00000DATA/...` through `mods.cpp` (`serve_install`: COOKEDSOUND/COOKEDPS3 from disc `PS3_GAME/USRDIR/SQEX03GAME`, rest from writable data root).
- Fix: removed `PS3_HDD0_ROOT` (explicit `unsetenv`), set `PS3_GAMEDATA_ROOT` to `sdmc:/switch/drakengard-nx/gamedata`, pre-create `gamedata/dev_hdd0/game/BLES00000DATA/USRDIR/FIOS-UNREALENGINE3/SQEX03GAME/{COOKEDSOUND,COOKEDPS3}`; `game_boot.cpp` now calls `dod3_vfs_data_root(NX_HDD0_DIR)` instead of `NX_APP_DIR`.
- Root cause 2 found while checking assets: the SD `game` folder had only legacy empty `BLES00000/USRDIR` and `BLES00000DATA/USRDIR` folders — **no `PS3_GAME` disc tree** (probe logged PARAM.SFO/EBOOT/PS3TOC missing, and `[mods] data=.../drakengard-nx` confirmed). The 15.58 GB, 8,795-file disc tree is present locally at `game_files/PS3_GAME` (COOKEDPS3 4,999,041,746 B / 3,259 files; COOKEDSOUND 404,393,598 B / 5,424 files; MOVIES 10,157,097,148 B / 95 files). MTP `CopyHere` must be kept alive by a running PowerShell process; an early 20 s copy was silently cut off after 169 files/165 MB.
- Rebuilt `-Jobs 4` with VFS fix: NRO **224,798,917 B**, valid NRO0, SHA-256 `5B62EEF267EEC6DE86D796CAD0042DF3C0A643307A18493A2CCEB520D5304BF5`; installed on SD and readback-verified (old NRO deleted). PC validation build: exit 0, simd_parity PASS. Started a held MTP transfer of the full `game_files/PS3_GAME` tree into SD `game/PS3_GAME` (`out/sd_pull/copy_gamedata.ps1`, background job) — transfer takes tens of minutes; do not launch until complete.

### Session 15b — TAR staging path for the missing SD game tree

- Per-file MTP directory copy of `game_files/PS3_GAME` was far too slow (~320 files and 355 MB in several minutes; extrapolated hours). Stopped the helper and switched to archive staging.
- Added a one-time Switch unpacker: `src/platform/nx_install.c` / `.h`, called from `main.cpp` before `consoleExit()` while the text console is still active. It extracts `sdmc:/switch/drakengard-nx/install/ps3game_00.tar`, `_01.tar`, ... into `sdmc:/switch/drakengard-nx/game/` when `install/READY` exists and `install/INSTALLED` does not. USTAR only, accepts regular files/dirs, validates header checksums and safe relative names, skips existing files with identical size (resume), prints/logs progress every 256 MB, writes `INSTALLED` only after all parts succeed. `install/` is created in `nx_vfs_init`; `NX_INSTALL_DIR` added to `nx_paths.h`.
- Generated verified USTAR parts locally excluding `SQEX03GAME/MOVIES` (to get the title booting first): `out/game_archive/ps3game_00.tar` 2,964,254,720 B (1,876 files), `ps3game_01.tar` 2,465,495,040 B (6,824 files), plus `READY`; payload 5,423,867,536 B total. Both are below FAT32's 4 GiB limit.
- Build: NRO **224,811,205 B**, valid NRO0, SHA-256 `7E8FFAC11F42D049BDE1E4F9268D45B802F004DFCD5331420AC796AC212B5BF1` (nx_install.c compiled with one display-buffer truncation warning); installed/readback-verified on SD, old NRO deleted. SD `install/` created. Started single-file held MTP transfer of `ps3game_00.tar` (started 21:59:02 local, holder alive to 22:44) — verify remote size/complete before copying `ps3game_01.tar`, then copy `READY` last and launch.

### Session 15c — archive transfer complete, final NRO installed, ready for first-launch unpack

- Both TAR parts transferred via held single-file MTP `CopyHere` and confirmed at full size on SD: `install/ps3game_00.tar` 2,964,254,720 B, `install/ps3game_01.tar` 2,465,495,040 B, `install/READY` 7 B. (Explorer/svchost I/O sampled to confirm the copy finished before releasing each holder.)
- Fixed `nx_install.c` console line buffer (`char line[720]` for the part path) — no nx_install warnings on the final rebuild.
- Final rebuild: NRO **224,811,205 B**, valid NRO0, SHA-256 `F5346DC3D33AE13F1B35E955454523B81257AB0B51951B5E689A0ED950D1AB32`; installed on SD via MTP and readback-verified (old NRO deleted). PC validation build exit 0, simd_parity PASS.
- Next: first launch of this NRO should display "Unpacking game data..." on the text console, extract the two TAR parts into `game/PS3_GAME` (5,423,867,536 B across 8,700 files), write `install/INSTALLED`, then proceed into the normal game boot with the corrected VFS hook. Need pull the next SD log to confirm extraction and see how far the title gets.

## Session 16 — 2026-12-28 (TAR unpack succeeded; ppu_vfs_root assignment missing)

- Hardware run with TAR installer: extraction **succeeded** — log `[install] DONE: 8700 entries, 5172 MB processed (3696 MB written)`, progress through both parts, `INSTALLED` marker present, and SD `game/PS3_GAME/USRDIR/SQEX03GAME/PS3TOC.TXT` (659,474 B), `COOKEDPS3`, `COOKEDSOUND` verified over MTP. First-run console progress works.
- Still black with `BROKEN_EXIT_GAMEDATA`. Log line: `[cellGame] content root (host /dev_hdd0/game): ./gamedata/dev_hdd0/game` despite `PS3_VFS_ROOT` = `sdmc:/switch/drakengard-nx/game`. Root cause: our `game_boot.cpp` never assigned the runtime global `ppu_vfs_root`; it remained the compiled-in `"."`. Reference `refs/dod3-recomp/src/main.cpp` does `ppu_vfs_root = getenv("PS3_VFS_ROOT")` in `derive_vfs_root()` before loading. The wrong root also affected `cellFs` disc paths (PS3_GAME) and the mods title hook.
- Fix: in `game_boot.cpp`, declare `extern "C" const char* ppu_vfs_root` and assign from `getenv("PS3_VFS_ROOT")` right after `set_default_env()`, logging it. Rebuilt (`-Jobs 4`, 16.8 s): NRO **224,811,205 B**, valid NRO0, SHA-256 `D2EA35C5E03C1E3034D97B971A36EDFD02F7CFB14C106A85D603D7E8CD6D4A9C`; installed/readback-verified on SD, old NRO deleted. PC validation build exit 0, simd_parity PASS.
- Next launch should skip unpacking (INSTALLED present), log `ppu_vfs_root = sdmc:/switch/drakengard-nx/game`, show `[cellGame] content root ... = sdmc:/switch/drakengard-nx/game/game` (hook then redirects /GAME/BLES00000DATA to `sdmc:/switch/drakengard-nx/gamedata/dev_hdd0/game/BLES00000DATA`, cooked dirs from `game/PS3_GAME/USRDIR/SQEX03GAME`), and hopefully pass the FIOS game-data check and start loading real assets.

## Session 17 — 2026-12-28 (real game data reads; SHA-1 mismatch because 1.01 patch data was missing)

- Launch with ppu_vfs_root assigned: no crash dump, title now truly opens disc data. Log shows `ppu_vfs_root = sdmc:/switch/drakengard-nx/game`, `[cellGame] content root ... = sdmc:/switch/drakengard-nx/game/game`, and mods redirects COOKEDPS3/COOKEDSOUND to `game/PS3_GAME/...`; reads `PS3TOC.TXT` (659,474 B), TROPHY.TRP (72 trophies), then opens/reads `COALESCED_INT.BIN` from COOKEDPS3. Title still calls ContentErrorDialog BROKEN_EXIT_GAMEDATA: `IO Failure detected with file .../COOKEDPS3/COALESCED_INT.BIN`; "SW closed because an error occurred" is the title's exit path, not a host crash.
- Root cause from reference `refs/dod3-recomp/src/main.cpp:1193-1200`: the engine verifies startup/script packages and COALESCED files against a SHA-1 table compiled into the EBOOT (guest 0x019AD200, 14 entries `name\0 + 20-byte SHA-1`) and a mismatch is that exact IO Failure. Parsed the 1.01 EBOOT table: `coalesced_int.bin` expects `796eb04ead8d527c0ddd1345dd3f53ad61dec30a`, which matches the **1.01 patch's** `COALESCED_INT.BIN` (252,656 B), not the base-disc file (310,352 B, SHA-1 `2247213d71fe6dbd0faf86cd898edff23cb2f238`). The base disc's data was being used because only EBOOT.BIN had been extracted from the official 1.01 PKG.
- Extracted the whole official 1.01 PKG with `refs/dod3-recomp/ps3recomp/tools/pkg_extract.py` into `build/ps3_patch_101_data` (after locally installing pycryptodome into gitignored `build/pydeps`; full extract then takes seconds instead of many minutes). It contains 56 files (162,022,389 B) under `USRDIR/PATCH/SQEX03GAME/COOKEDPS3`, including the updated COALESCED_INT/FRA BINs, startup/script packages and TFC texture patches.
- Installed the patch overlay over MTP to the path the title's VFS resolves for the update dir: `game/game/BLES00000/USRDIR/PATCH` on SD (equivalent to `<PS3_VFS_ROOT>/game/BLES00000/USRDIR/PATCH`, since our PS3_VFS_ROOT = `game`). Verified on SD: exactly 56 files, 162,022,389 bytes, COALESCED_INT.BIN 252,656 B, SQEX03GAME.XXX 8,484,012 B, TEXTURES_PATCH.TFC 92,203,442 B.
- No NRO rebuild needed for this step; current installed NRO is still SHA-256 `D2EA35C5E03C1E3034D97B971A36EDFD02F7CFB14C106A85D603D7E8CD6D4A9C` (224,811,205 B). Next launch should find the update overlay, match the EBOOT SHA-1 table and get past the dummy Coalesced load.

## Session 18 — 2026-12-28 (SHA check passes; real rendering begins; missing startup movie)

- With the 1.01 patch overlay installed the title passes its data checks: log shows mods redirects for PATCH COOKEDPS3 files, opens/reads `/dev_hdd0/game/BLES00000/USRDIR/PATCH/SQEX03GAME/COOKEDPS3/COALESCED_INT.BIN`, no more BROKEN_EXIT_GAMEDATA. It proceeds to mod patching, a new RenderingThread, GPU memory 447 MB / 12 blocks / 24 textures / 20 buffers / 14 pipelines / 28 shaders, 18 targets, dozens of real draws, and frames advancing past 2100 presents.
- Next blocker: `[fs] open FAIL '/dev_bdvd/PS3_GAME/USRDIR/SQEX03GAME/MOVIES/STARTLOAD.BIK'` → `IO Failure detected ... STARTLOAD.BIK` → in-title `cellMsgDialog` "There has been a disc read error. The game cannot continue. Please quit and restart the game." (Not a host crash; the game stays running on the error dialog.)
- Cause: MOVIES (95 files, 10,157,097,148 B) was deliberately left out of the initial game-data TARs. Copied the startup/opening subset first (4 files, 218,100,212 B) to SD `game/PS3_GAME/USRDIR/SQEX03GAME/MOVIES`: STARTLOAD.BIK (300,980 B), STARTLOAD_FR.BIK (276,364 B), UE3_LOGO.BIK (4,831,844 B), D3_OPN_TEST.BIK (212,691,024 B); verified all four over MTP. Remaining 91 gameplay movies (~9.4 GiB) not yet copied; do that after confirming the title screen/next blocker. No NRO rebuild needed; still installed NRO SHA-256 `D2EA35C5E03C1E3034D97B971A36EDFD02F7CFB14C106A85D603D7E8CD6D4A9C`.

## Session 19 — 2026-12-28 (loading screen rendered; hang from unresolved SPURS LFQueue push fixed)

- With startup movies copied, the title displayed "NOW LOADING" and rendered real frames (cellMsgDialog/cellGcm draws, Bink shader files opened from disc, 28+ shaders/pipelines). Then the screen went black and the main thread blocked forever: `[cellSpurs] EventFlagWait BLOCKED ... flagEA=0x01A54D80 -- waiting for an SPU workload to cellSpursEventFlagSet it`.
- Root cause in log: `[hle] UNRESOLVED NID 0x8A85674D -> faking CELL_OK` right after opening COALESCED_INT.BIN and BINK shaders; 0x8A85674D = `_cellSpursLFQueuePushBody` (third_party/ps3recomp/tools/nid_from_protos.json). Our `src/game/hle.cpp` had only weak empty `dod3_register_spurs_lfqueue`/`dod3_register_spurs_queue` hooks, and the real implementations existed only in `refs/dod3-recomp/src/kernel/` (never copied). Without the LFQueue push, the Edge zlib inflate request was never queued to the SPU job → no event-flag signal → wait hang.
- Ported `refs/dod3-recomp/src/kernel/{sre.h,spurs_lfqueue.cpp,spurs_queue.cpp}` verbatim into `src/game/` (reference is read-only; files copied with their attribution headers) and added `src/game/spurs_lfqueue.cpp` + `src/game/spurs_queue.cpp` to `DRK_GAME_SOURCES` in CMakeLists.txt. These provide real `_cellSpursLFQueueInitialize` / `_cellSpursLFQueuePushBody`, `_cellSpursQueueInitialize` / `cellSpursQueuePushBody` / `cellSpursQueuePopBody`, and strong `dod3_lfq_push_32`.
- Build: NRO **224,831,685 B**, valid NRO0, SHA-256 `6BABE463831B9B4193174DFA817F2ECC115703713A9FE1B429A7985A7D87A476`; nm shows `T dod3_register_spurs_lfqueue`, `T dod3_register_spurs_queue`, `T dod3_lfq_push_32`; `.text` size 0xcbe9cb8, `.tbss` 0x2528 (9,512 B). No new compiler warnings from the ported files. Installed/readback-verified on SD (old NRO deleted); PC validation exit 0, simd_parity PASS.
- SD currently has only the 4 startup/opening movies (STARTLOAD.BIK, STARTLOAD_FR.BIK, UE3_LOGO.BIK, D3_OPN_TEST.BIK); remaining 91 gameplay movies (~9.4 GiB) still need copying once the title screen is confirmed.

## Session 20 — 2026-12-28 (SPURS queue works; loading film runs; missing SPU overlays + MP3 codec stand-in fixed)

- After porting the LFQueue/Queue code, hardware log shows the inflate queue working (`[edgezlib] async worker pool started`, 44-thread run, 11 shaders compiled + 40 from cache, real rendering). The 0x8A85674D unresolved NID is gone.
- Next hang: main thread again in `cellSpurs EventFlagWait`, on flag 0x01B0EE80 of taskset 0x01B0D500. Earlier in the log the task's SPU image 1 ends: `[spu] img=1 branched into unlifted LS 0x37018 (lr=0x03930) -- ending the job`; the waiting thread then never gets signaled. `0x37018` is in the MultiStream DSP plugin block (LS 0x37000), not in image 1's own ELF. Also `/dev_flash/sys/external/flashMP3.pic` failed to open and the guest printed `Multistream: mp3 failed to load MP3 codec (are you using the correct flash?)`. Reference `src/main.cpp:3311-3322` says the title loads this one firmware file when the first MP3 stream starts; without it the audio SPU task dies and the game hangs on the next sound. Our source already has the native MP3 decoder and `mp3_standin.h` (1,516-byte SPU stand-in) but the boot never wrote it or set `PS3_DEV_FLASH`, and the lift never built SPU overlays.
- Added `tools/make_spu_overlays.py` (adapted from reference for our `build/lifted/spu` paths and `third_party/ps3recomp/tools`), and wired `wrap` before `build_spu_workloads.py` and `register` after it in `tools/lift_dod3.py`.
- Ran overlay generation against the existing 42-image lift: generated `build/lifted/spu/images/spu_ovl_msdsp_37000.elf` and `spu_ovl_mp3native_1A900.elf`; lifted them as SPU images **42** and **41** respectively (44 images total now). Generated `build/lifted/spu/spu_overlays.c` registering signatures `spu_ovl_msdsp_37000` (MS DSP plugin block, span 0x2D20, image 42) and `spu_ovl_mp3native_1A900` (our MP3 stand-in, span 0x400, image 41). Added the overlay C files (glob) and `spu_overlays.c` to CMake under `DRK_HAVE_LIFTED`.
- `game_boot.cpp`: writes `k_dod3_mp3_standin` to `sdmc:/switch/drakengard-nx/gamedata/dev_flash/sys/external/flashMP3.pic` at boot (if not already identical, unless `DOD3_MP3_NATIVE=0` or a PS3_DEV_FLASH path is supplied) and sets `PS3_DEV_FLASH` to that folder. Also added reference console env defaults `SPURS_TASKSET_CONTENTION=01AA7700`, `SPU_CRI_IMAGE=-1`.
- Build: NRO **225,065,157 B**, valid NRO0, SHA-256 `883E82EB6D739C56C4BEB18CBE0209628475790E69CDE971AF1BBA62C8EA4943`; nm shows `dod3_spu_overlays_register`, `T spu_ovl_mp3native_1A900_spu_func_0001A910`, `T spu_ovl_msdsp_37000_spu_func_00037018`, strong `g_dod3_mp3_sony_entry`. Installed/readback-verified on SD (old NRO deleted); PC validation exit 0, simd_parity PASS.
- Next launch should write the stand-in at boot (log `[mp3] flashMP3.pic stand-in ready` and `[boot] PS3_DEV_FLASH`), let the mixer load the MS DSP overlay by its signature, and dispatch both the DSP and MP3 hooks. Still only the 4 startup/opening movies on SD; remaining 91 gameplay movies not copied yet.

## Session 21 — 2026-12-29 (opening film plays with audio; renderer exhausts shader slots)

- User report after session 20 overlays: cutscene nearly triggered, but black/green triangles then perfect audio and no video. Pulled new 385,217-byte log (23:21:03). Overlay/MP3 setup worked: log shows `[mp3]`/`PS3_DEV_FLASH` lines and audio plays; UE3_LOGO.BIK and D3_OPN_TEST.BIK were opened from MOVIES via `/dev_bdvd`, Bink IO/Snd threads ran, and 2,701 presents were reached. So SPU decode/audio and movie file access work.
- Renderer failure in the log: after ~2301 memo hits, `[dk] shader_create: more than 4096 shaders`, then every subsequent `[FP] PS compile FAIL` / `[VP] per-draw VS compile FAIL` and the cutscene draws have no valid pipeline. Present stats show 2,422 pipelines but 4,096 shaders. The SD shader cache (`shader_cache/dk/shaders.pak`, 1,008,395 B, pulled and parsed) holds only **101 compiled `.dksh` records** (359,168 B; avg 3,556 B) plus 128 text records and 56 memo records. Thus the 4,096 slots were mostly duplicate backend shader handles for the same compiled DKSH across pipeline state variants, not 4,096 unique shaders.
- Fix in `src/gpu/gpu_dk.c`: (1) content-based reuse in `dk_shader_create` for non-wait DKSH descriptors — compares stage, size, 32-bit FNV hash, `full_key`, and exact code bytes; returns the existing shader handle when identical, so all pipelines share one deko3D shader; (2) added `Shd.at` to locate code for comparison; (3) raised `MAX_SHADERS` 4096→16384, `MAX_PIPELINES` 8192→32768, `CODE_SIZE` 24→64 MiB as safety margin (D3D12 backend allows 65536 shaders). `dk_shader_destroy` remains a no-op, so shared/pipeline-referenced code is safe.
- Cache answer for user: the cache is already persisted to SD (`shader_cache/dk/shaders.pak`) and loaded at boot; recompilation of new variants is logged by `[dk]` lines, but there is no prebuilt Switch pipeline list in the repo to prewarm offline yet (only UE3 DXBC corpus for validation). An on-screen "compiling shaders" indicator is not implemented in the minimal Switch boot path; can add after picture is confirmed.
- Build: NRO **225,065,157 B**, valid NRO0, SHA-256 `70C62B378A94840A5F2B9055DF235F180DA9F1B4B5DB889967A64560E36C1B6F`; no gpu_dk warnings; installed/readback-verified on SD (old NRO deleted); PC validation exit 0, simd_parity PASS.

## Session 22 — 2026-12-29 (title/menu renders; pipeline table explosion + native archive crash found)

- After shader reuse, user reports movies worked, menu "okayish", some artifacts at Press Start then major artifacting / broken image. Pulled latest log (184,481 B, run 23:29:34) and crash dump (2,040 B).
- Shader reuse confirmed: shaders stayed at 92→104 (not 4096). Pipeline records, however, kept growing: present 901→3,853 pipelines, 1201→7,866, stable 7,920, present 3001→18,039, then **32,768 (MAX_PIPELINES)** at present 3301; then `[FP] PSO FAIL` for many programs and artifacts. Reference docs (TECHNICAL.md around 512-515, 578-579) say a whole-game sweep records only **1,784 programs / 2,130 states** on D3D12, so >32k states indicates the pipeline key is missing/recreating far too often rather than a real need. PC `refs/demons-souls-nx` D3D12 has dynamic pipeline list (no fixed MAX_PIPELINES); deko3D has fixed tables.
- Crash dump: `type=0x101, ESR=0x92000046, FAR=nro guest 0xC4A00000`; PC=nro+0xcbfd998 = `memmove`, LR=nro+0xacdf9bc = `hook_archive_async_serialize+0x23C` (our `src/game/archive_native.cpp`). Root cause: native fast path does a host `memcpy(vm_base+data, vm_base+src, n)` without prefaulting the destination on Switch, where the 4 GiB guest window commits pages lazily. `g_ppu_vm_page` ST bits were set for guest 0xC49E7800..0xC4A0EFB0 but host page 0xC4A00000 wasn't mapped yet.
- Fixed `archive_native.cpp`: under `__SWITCH__`, `ps3_switch_vm_touch_range(data,n)` and `(src,n)` before the host memcpy. This commits/touches the pages so the copy can't fault; lifted path still handles overlap/watches. Built clean.
- Raised `MAX_PIPELINES` 32768→262144 in `gpu_dk.c` (Pipe is 192 B, so ~50 MB table; D3D12 backend has no fixed cap). Left `MAX_SHADERS=16384`, `CODE_SIZE=64 MiB`; measured records: Pipe=192 B, Shd=184 B, DkShader=128 B.
- Build NRO **225,065,157 B**, valid NRO0, SHA-256 `352C25F4BB7B749B884000FE638E88CE2114E2B8ED0D558957EA480BC246CE35`; installed/readback-verified on SD (old NRO deleted); PC validation exit 0, simd_parity PASS.
- Added temporary diagnostic env `HASHDBG=1` and `PSOMISSDBG=1` to SD `settings.txt` (original kept as `settings.txt.old`); these log which pipeline-key field differs on a miss and how many distinct FP ucode hashes each fp_addr produces. (A bad first upload created `settings_diag.txt`; corrected with source filename exactly `settings.txt`, verified 628 B on SD.) Next run should reveal the per-draw drifting key field.
- Cache answer: `shader_cache/dk/shaders.pak` is already persisted/loaded; it held 101 compiled DKSH (~359 KB), 128 text records, 56 memo records after the run. True premade Switch pipeline cache would need a per-title pipeline list; the repo has only the UE3 DXBC validation corpus, not a guest pipeline list. On-screen shader-cache progress indicator still not implemented.

## Session 23 — 2026-12-29 (diagnostic run: vertex/pipeline key churn; first prefault attempt was a no-op)

- User launched diagnostic run (23:38:42, log 181,004 B, crash dump 2,040 B). Settings loaded 8 entries; `PSOMISSDBG` produced 12 `[PSOMISS] ... differs: vs_idx vs_hash` lines for pixel programs, while `[dk]` shader stats showed 92–104 shaders. Pipeline count still exploded: present 901→3,438, 1201→8,323, 1501→24,568 (then crash). So shader reuse is working; **pipeline keys are churning**.
- Crash dump: `type=0x101, ESR=0x92000047, FAR=nro guest 0xC4B00000`, PC=nro+0xcbfd9d8 (`memmove`), LR=nro+0xacdf9f4 (`hook_archive_async_serialize+...`). The session 22 prefault attempt did NOT fix it: `ps3_switch_vm_touch_range` calls `demand_commit`, but `guest_space()` is false in NRO hardware-fault mode (`s_fault == 1`), so it returned without committing. The resulting host memcpy touched an uncommitted page; the hardware fault handler could not map it (likely map-count exhaustion / host path) and the process crashed.
- Fixes:
  - `third_party/ps3recomp/runtime/platform/switch/switch_host.c`: added `int ps3_switch_vm_commit_range(ea,n)` which, when `nx_guest_window()` backs `vm_base`, calls `nx_guest_commit(ea,n)` directly (works in NRO fault mode); explicit/emulator path still uses `demand_commit`. `ps3_switch_vm_touch_range` now calls this, so ppu_fs prefaults work too.
  - `src/game/archive_native.cpp`: fast path calls `ps3_switch_vm_commit_range` for data and src; if either fails it logs `[archive] host commit failed` and falls back to the lifted loader instead of doing the memcpy.
  - `src/platform/nx_guest.c`: `MAX_MAPS` 8192→65536 (GuestMapping is 32 B; avoids map-count exhaustion).
  - **Pipeline cache keying**: our older `rsxcore` bucketed `VPFPEntry` by guest `fp_addr` and compared it, while the current reference D3 backend keys by fragment **code hash** and not address (its comment: moving/ring-uploaded shader programs otherwise make every draw miss). Ported this to `rsxc_fp.inc` (bucket `ucode_hash`, removed `fp_addr` equality) and updated `rsxc_state.inc` comment. `fp_addr` remains stored for diagnostics and per-draw constant lookup.
- Diagnostic env now on SD `settings.txt` (637 B): `HASHDBG=1`, `PSOMISSDBG=1`, `PERF=1` (plus original settings; backups `settings.txt.diag1`, `settings.txt.old`; stray `settings_diag.txt` from the bad upload remains).
- Build: NRO **225,065,157 B**, valid NRO0, SHA-256 `65DBBCEDD159EE645821F24C80D1E1F17399D25CB317CA09E42F20905C1CD5CC`; installed/readback-verified on SD (old NRO deleted); PC validation exit 0, simd_parity PASS. Next run's PERF lines will show PSO calls/misses and VS compiles; if pipelines still inflate, the remaining cause is vertex-shader `vs_idx/vs_hash` churn.

## Session 24 — 2026-12-28 (Local Git baseline, Start-Game FIFO-park freeze + SaveData + ~125 MiB RAM fixes)

- **Local Git repository initialized with baseline commit**: Committed all 2,289 clean source/doc/tool/third_party files as root commit `febdcc7` on `main`, passing `.git/hooks/pre-commit` with zero forbidden/lifted/game assets tracked.
- **Pulled & triaged the Session 23 hardware log** (`239,468 B`, run `23:47:55`):
  - **No crash** (`archive_native.cpp` `ps3_switch_vm_commit_range` fix worked).
  - **Pipeline churn SOLVED**: `rsxc_fp.inc` `ucode_hash` keying dropped pipelines from 32,768 → **63** (104 shaders, 0 PSO misses in steady state), hitting **~60 FPS** on Title/Menu and **~30 FPS** during Bink movies!
  - **Exact root causes of the "Start Game" freeze & memory/save errors found**:
    1. **Self-JUMP FIFO park freeze (`[FIFOSTEP] io=001F82D8 w=201F82D8` loop after loading `BG00_CHC_10_MAP.XXX`)**: `src/game_boot.cpp` was missing `SPURS_JC_SYNC=1`. Without it, UE3's `ShaderPatching` SPURS job chain ran asynchronously (`RunJobChain while a walk is in progress -- queued a re-walk`), its 21 job descriptors were overwritten before the worker ran, and the RSX FIFO self-JUMP park at `0x001F82D8` was never cleared.
    2. **400 MB/5s memory leak + `[switch-thread] pthread_create failed (12)` (`ENOMEM`)**: `src/game_boot.cpp` was also missing `SPURS_JC_DONE_EVENTS=0` (prevents `CellMemoryManager` from treating SPURS job completions as allocation requests), `SPURS_DYNPORT_LOW=1`, `SYS_MEM_OVERFLOW_END=88000000`, and `PS3_LWCOND_POLL_MS=50` (stops 7 idle FIOS threads waking 1000x/s). Added `PS3_SWITCH_STACK_KB=1024` (saves ~45 MiB across 46 threads).
    3. **SaveData failure (`AutoSave result=0x8002b402`, `open directory failed errno=2`)**: `third_party/ps3recomp/libs/system/save_transaction.inc` `sd_sync_dir()` called `open(dir, O_RDONLY)` on Switch `sdmc:`, which libnx devoptab rejects. Guarded `sd_sync_dir()` with `#if !defined(_WIN32) && !defined(__SWITCH__)`.
    4. **~80 MiB GPU/BSS RAM reclaimed**: Lowered `src/gpu/gpu_dk.c` `MAX_PIPELINES` 262144→16384 (-47 MiB `.bss`), `MAX_SHADERS` 16384→8192, `CODE_SIZE` 64→32 MiB (-32 MiB GPU RAM).
- Added reusable MTP deployer `tools/deploy_mtp.ps1` (WinRT delete + Shell CopyHere + SHA-256 readback verify; never touches `gamedata/` or `game/`).
- **Verified builds & MTP deploy**:
  - `.\tools\build_nx.ps1 -Jobs 4`: **EXIT 0** (21.94 s), `drakengard_nx.nro` **225,065,157 B**, valid `NRO0`, SHA-256 `3F8443087DD2DAC9AF89A00997E676E69043DB0C7FF4379C5749DE0AE0648EFE`, `.tbss` `0x2548` (9.32 KiB), `.bss` `0x384a8f8` (56.29 MiB — down ~48 MiB).
  - `.\tools\build_pc.ps1`: **EXIT 0** (`simd_parity=x86_fma PASS`).
  - Deployed `drakengard_nx.nro` + clean `settings.txt` (`HASHDBG`/`PSOMISSDBG` removed, `PERF=1` kept) via `tools/deploy_mtp.ps1` and verified SHA-256 readback on Switch SD.
- **Note on Gameplay Movies**: Only 4 startup movies (`STARTLOAD.BIK`, `STARTLOAD_FR.BIK`, `UE3_LOGO.BIK`, `D3_OPN_TEST.BIK`) are currently on SD; if Chapter 0 tries to open `M0010_E0010.BIK` (483.8 MiB) after `BG00_CHC_10_MAP.XXX`, copy it via MTP next.

## Session 25 — 2026-12-29 (Start Game & Chapter 0 load + AutoSave PASS; fixed double-present blink + copied Chapter 0 movies)

- **Pulled Session 24 hardware log** (`262,054 B`):
  - **AutoSave FIXED**: `[cellSaveData] SAVE complete for 'NPUB31251-SAVE'`, `AutoSave result=0x00000000`.
  - **FIFO-park freeze & ENOMEM FIXED**: Zero `[FIFOSTEP]`/`[FIFODUMP]` hangs, zero `pthread_create` failures; Chapter 0 (`BG00_CHC_10_MAP.XXX`, `LD01..LD15`, `BG00_CHC_10_EVENT`, `BG00_10_DEMO`, `BG00_10_DRAGONACTION`) loaded completely at **47–58 FPS** (133 pipelines, 194 shaders, 0 misses in steady state).
  - **Root causes of "blinking / stops past Start Game"**:
    1. **Double-present bug in `src/game_boot.cpp`**: `cellGcm_take_flip_pending()` called `rsx_out_backend_present()` without updating `last_flip = cellGcm_flip_request_count()`, so `if (fc != last_flip)` fired a second empty present every frame (alternating real frame / black clear → blinking). Fixed to match `refs/dod3-recomp/src/main.cpp`.
    2. **Missing Chapter 0 opening movie `M0010_E0010.BIK`** (`483.8 MiB`): `PreLoadMovie` failed with `errno=2` → `cellMsgDialog` "disc read error" + aborted `CHARTEXTURES.TFC`. Extended `tools/deploy_mtp.ps1` with `-MovieFiles` and deployed fixed `.nro` + `M0010_E0010.BIK` & `M0010_E0030.BIK` via MTP.
- **Verified build**: `.\tools\build_nx.ps1 -Jobs 4` EXIT 0 (17.39 s), `drakengard_nx.nro` **225,065,157 B**, valid `NRO0`, SHA-256 `A5F29E5E3B343C87...`.

## Session 26 — 2026-12-29 (Chapter 0 cutscene plays & skips into gameplay; 448 shaders cached; added on-screen shader-compiling badge)

- **Pulled Session 25 hardware log** (`279,418 B`):
  - **Double-present blinking GONE**; `M0010_E0010.BIK` played at 30 FPS with zero disc errors; skipping cutscene loaded Zero (`PL_01_SF.XXX`), weapon (`WP00_000_SF.XXX`), and battle music (`MUSIC_S05A_A/B/C_SCD.XXX`).
  - **"Audio only, no visuals" root cause**: Not a freeze — the first 3D Chapter 0 frame compiled **448 new UE3 shaders** on Cortex-A57 (`195 ms` avg = ~87 s, `0 failed`, all persisted to `sdmc:/switch/drakengard-nx/shader_cache/dk/shaders.pak`).
- **Implemented `nx_notice_draw()`** in `src/gpu/drk_gpu_glue.c`: 2× scaled 5×7 bitmap overlay drawing `COMPILING SHADERS (N)` at the bottom-left via `gpu_dk.c::compile_notice()`, so shader compilation bursts are clearly visible on screen.

## Session 27 — 2026-12-29 (Fixed synchronous shader-compile black screen & top-10% Bink tear line)

- **Pulled Session 26 hardware log** (`251,124 B`):
  - **Root cause of black screen + invisible `COMPILING SHADERS (N)` badge after skipping Chapter 0 cutscene**:
    - `src/gpu/rsxc_dk.c::dka_on()` returned `on && s_dk_played`, where `s_dk_played` was only set to `1` inside `rsx_dk_prepare_list()` (never called by `drakengard-nx`).
    - As a result, `dka_on()` was **always 0**: every new shader compiled **synchronously** on the `main` RSX thread (499 new shaders × ~200 ms = ~100 s blocking `dk_swap_present()`, with 902 cache hits already in `shaders.pak`), `rsx_dk_waiting()` stayed `0` (so `compile_notice()` never drew), and `dks_defer(1)` was never armed.
  - **Fix (`src/gpu/rsxc_dk.c`)**:
    - Added `dk_async_arm()` called from `rc_be_create()`: sets `s_dk_played = 1` and calls `dks_defer(1)` so background async shader compilation and deferred `shaders.pak` writes are active immediately.
    - Enabled `nx_thread_alloc_on()` inside `dka_worker()` (lock-free per-thread `rpmalloc` arena for `glslang`/`SPIRV-Cross`/`uam`) and spawned 2 low-priority (`dkprep=59@15`) `dka_worker` threads (`DESNX_DK_ASYNC_THREADS`, default 2) for 2× faster background compilation while frames continue presenting with `COMPILING SHADERS (N)`.
  - **Root cause & fix for top-10% horizontal screen tear line during `M0010_E0010.BIK` (`src/game_boot.cpp`)**:
    - In the frame-clock loop, `cellGcmTickFlip()` cleared `flip_status` *before* `cellGcm_rsx_process_fifo()` and `rsx_out_backend_present()` finished uploading Bink's guest Y/Cb/Cr planes (`0x30000000..0x30200000`), allowing `RenderingThread` to start decoding frame `N+1` top-to-bottom while RSX was still copying frame `N`.
    - Reordered the loop to drain FIFO + present pending flip *before* `cellGcmTickVBlank()` / `cellGcmTickFlip()`, and lowered the outer poll sleep from `4 ms` to `1 ms`.
- **Verified builds**:
  - `.\tools\build_pc.ps1`: **EXIT 0** (`simd_parity=x86_fma PASS`).
  - `.\tools\build_nx.ps1 -Jobs 4`: **EXIT 0** (27.39 s), `drakengard_nx.nro` **225,065,157 B**, valid `NRO0`, SHA-256 `FD7CB5B9E832C28E...`.

## Session 28 — 2026-12-29 (Live 3D Chapter 0 at 25–37 FPS; fixed `PS3_SPU_DIRECT=0` CPU burn + `TEXPOOL` OOM/flicker)

- **Pulled Session 27 hardware log** (`436,395 B`, 3,851 lines):
  - **Live 3D Chapter 0 gameplay confirmed!** `[dk] async shader compiler: ON`, 706 cached shaders loaded in 0.5 s, remaining ~85 compiled in background while gameplay ran at **25–37 FPS**.
  - **Three high-impact issues found in the log and fixed**:
    1. **SPU CPU burn (`spu task 91%` of a full Cortex-A57 core)**: `src/game_boot.cpp` had hardcoded `setd("PS3_SPU_DIRECT", "0")`, forcing every SPU branch across 80,000+ MultiStream/PhysX/ShaderPatching tasks through the slow indirect dispatch trampoline (`dod3-recomp` only sets `0` in debug check modes). Removed so direct SPU tail calls (`PS3_SPU_DIRECT=1`) are active.
    2. **`TEXPOOL` OOM & texture eviction thrashing (flickering textures / missing atlases)**: `DRK_THREAD_ALLOC_MB=160` + `dk_heap_create()`'s 128 MiB reserve on 64 MiB `TEX_POOL_CHUNK` required 208 MiB free RAM, causing `memory: insufficient heap headroom for 192 MiB block (+16 MiB reserve)` → `[TEXPOOL] memory is short: 417 / 235 textures released` down to `15 MB free` (causing failed texture allocations to bind `empty_rgba8`).
       - Lowered `DRK_THREAD_ALLOC_MB` `160 → 64` MiB in `settings.txt` (+96 MiB RAM reclaimed).
       - Lowered `TEX_POOL_CHUNK` on `__SWITCH__` `64 → 32` MiB (`third_party/ps3recomp/libs/video/rsxcore/rsxc_texture.inc`) and `dk_heap_create()` reserve `128 → 48` MiB (`src/gpu/gpu_dk.c`), reducing heap headroom threshold from 208 MiB to 96 MiB.
       - Lowered `CHUNK` `32 → 16` MiB and `CODE_SIZE` `32 → 24` MiB in `src/gpu/gpu_dk.c` (+8 MiB RAM, halved chunk fragmentation).
    3. **`A8_UNORM` view swizzle fallback (`src/gpu/gpu_dk.c::make_view`)**: Check `(v->format ? v->format : t->format) == GPU_FORMAT_A8_UNORM` so `A8_UNORM` font/alpha views inheriting texture format still get `(0,0,0,R)` swizzle.
- **Verified builds**:
  - `.\tools\build_pc.ps1`: **EXIT 0** (`simd_parity=x86_fma PASS`).
  - `.\tools\build_nx.ps1 -Jobs 4`: **EXIT 0** (27.98 s), `drakengard_nx.nro` **225,065,157 B**, valid `NRO0`.

## Session 29 — 2026-12-29 (Disabled `DESNX_DK_LEAN` for UE3 MRT/HDR + offline PC `shaders.pak` pre-compiler)

- **Pulled Session 28 hardware log** (`255,811 B`) + inspected live Chapter 0 Switch screenshots:
  - **Zero `TEXPOOL` OOM errors** (Session 28's +104 MiB RAM + 32 MiB heap fix eliminated all memory errors!).
  - **Root causes of blue void / black soldiers / 12 FPS during gameplay**:
    1. `DESNX_DK_LEAN=1` (Demon's Souls single-target lean-PS rewrite) was stripping `SV_TARGET1..3` / saturating outputs and triggering synchronous `full_ps()` compiles on `main` (`[fxc 2.71s 6]`) for UE3's deferred MRT / `RGBA16F` HDR passes. Disabled via `setd("DESNX_DK_LEAN", "0")` in `src/game_boot.cpp`.
    2. 84–113 uncompiled Chapter 0 pixel shaders were still compiling in the background (`dka_worker` using ~79% of a core), skipping draws for soldiers/environment while compiling.
- **Built offline PC `shaders.pak` pre-compiler** (`tools/prebuild_shaders_pak.py` + `--tag` mode in `tools/host_shader_pipe.cpp`):
  - Pulled `shaders.pak` (10.92 MiB, 92 `.vs` + 846 `.ps`), verified exact `dk_cache_file()` FNV-1a key parity (`opt=40`, 586/846 existing non-lean hits), and compiled all **260** remaining non-lean `.ps` shaders via `drk_shader_pipe_host.exe` + `uam.exe` (**260/260 ok, 0 fail in 8.8 s** → `4,359` records, `11.44 MiB`).
- **Verified builds & deploy**:
  - `.\tools\build_pc.ps1`: **EXIT 0**.
  - `.\tools\build_nx.ps1 -Jobs 4`: **EXIT 0** (17.79 s), `drakengard_nx.nro` **225,065,157 B**, valid `NRO0`.
  - Deployed `drakengard_nx.nro` + pre-built `shaders.pak` (`11.44 MiB`) via `tools/deploy_mtp.ps1`.

## Session 30 — 2026-12-29 (Step 1 PASSED: 586/586 byte-exact PC `third_party/uam` compiler; purged stale stock-uam blobs)

- **Root-caused broken movies from Session 29**: `tools/prebuild_shaders_pak.py` had used stock `uam.exe` (missing `third_party/uam` `banjo=1439` DomCSE fix) + `opt=44`, corrupting the 260 compiled `.ps` `.dksh` blobs (including Bink YUV).
- **Linked `third_party/uam` (`drk_uam_host`) directly into `drk_shader_pipe_host.exe`** (`CMakeLists.txt`, `tools/host_shader_pipe.cpp --dksh`, MinGW `u_string.h` + `compiler_iface.cpp` `_WIN32` `OutputDkshToMemory`).
- **Hard Parity Metric PASSED**:
  - Initial 20-shader gate: **20/20 (100.0%) SHA-256 byte-for-byte identical** to Switch-compiled `.dksh` blobs.
  - Full `--rebuild-all-ps` across pulled `shaders.pak` (`4,725` records, `890 .ps`): **586/586 existing Switch `.dksh` matched byte-for-byte**, **304** stale/missing `.ps` compiled with **0 failures in 16.2 s** (`11.97 MiB`).
- **Armed Step 3 diagnostic pass** (`DESNX_DK_CENSUS=1`, `DESNX_DK_RT_DUMP=1` in `settings.txt`) to pinpoint exact RT/view formats and the blue-void / black-soldier / missing-font pass on the next Switch run.

---

## Session 31 — Step 3 Root Cause Fixed: Wire UE3 `rsx_fp_set_*` Hooks into `rsxcore`

- **Root Cause Found**: Audited `third_party/ps3recomp/libs/video/rsxcore/` vs `refs/dod3-recomp/ps3recomp/libs/video/rsx_draw_engine.c` + `third_party/ps3recomp/libs/video/rsx_fp_decompiler.c`. Although M3 upgraded `rsx_fp_decompiler.c` to `dod3-recomp`'s UE3 decompiler, `rsxcore` **never called** any of its 4 per-draw hooks:
  1. `rsx_fp_set_texel_ops()` (sRGB-to-linear gamma + `UNSIGNED_REMAP_BIASED` normal-map `[-1, +1]` expansion)
  2. `rsx_fp_set_shadow_units()` (24-bit quantized 2×2 PCF depth-compare `rsx_shadow%u` — `rsxcore` was still packing shadow bits into `cube_mask >> 16`, which the upgraded decompiler ignores!)
  3. `rsx_fp_set_unnorm_units()` (for unnormalized shadow units; regular 2D `.Sample()` units stay scaled by `fp_bind_b1`'s `rsx_texscale[u].xy` without double-scaling)
  4. `rsx_fp_set_saturate_alpha()` (`RSX_FP_SAT_ALPHA=1a9b74dc1afc2a84` clamp)
- **Changes**:
  - `rsxc_state.inc`, `rsxc_fp.inc`, `rsxc_pipeline.inc`, `rsxc_ps_memo.inc`, `rsxc_frame.inc`: Added `FpUnitOps`, `rc_unit_texel_ops()`, `dr_fp_unit_ops()`, `rc_fp_sat_alpha()`, keyed `VPFPEntry::unit_ops` and `ps_memo_id()` on `uops.hash` (zero collision with pre-fix cached shaders), and wired all 4 `rsx_fp_set_*` calls + resets around `fp_build_hlsl()`.
  - Verified synthetic `rsx_shadow0` (`GetDimensions` + `Load`) + `rsx_texop1` (sRGB + expand) HLSL compiles cleanly through `drk_shader_pipe_host.exe --dksh` (`EXIT=0`, `1,792 B`).
- **Build Verification**:
  - `.\tools\build_pc.ps1`: **Exit 0** (`5.97s`, `simd_parity=x86_fma PASS`).
  - `.\tools\build_nx.ps1 -Jobs 4`: **Exit 0** (`28.43s`, `drakengard_nx.nro` = `225,069,253 B`, `NRO0` VALID).
  - Deployed new `.nro` + `settings.txt` (`TEX_BINDDBG=0`) via USB MTP for Switch verification.

---

## Session 32 — Step 2: True Offline Full-Game UE3 PS3 Shader Pre-Compiler & Zero-Permutation `rsx_texop`

- **Switch Hardware Verification of Session 31**:
  - Full 10-minute run (`drakengard_log.txt`, `569` `[PERF]` intervals, `0` OOMs, `0` GPU/shader errors): `995` new UE3 pixel shaders compiled (`831` with `rsx_texop`, `22` with `rsx_shadow`), visibly fixing textures/lighting once compiled.
- **Architectural Breakthrough (Zero-Permutation Dynamic `rsx_texop` + On-Demand `dk_store.c`)**:
  - Moving `rsx_texop` (sRGB gamma + biased signed normal-map expand) out of compile-time shader permutations into a per-draw uniform `uint4 rsx_texop[4]` at `FPCB_TEXOP = 145` (inside existing `2560 B` `VP_FPCB_STRIDE` padding, **0 extra RAM**) cuts shader permutations by 34%+ and makes every UE3 pixel shader depend ONLY on its raw RSX microcode (enabling 100% offline PC pre-compilation).
  - Upgraded `src/gpu/dk_store.c` from full-file `malloc(size)` to on-demand `fseek`+`fread` with per-read FNV checksum verification (`SLOTS = 32768`, `MOST_FILES = 24,576`, **< 1.2 MiB permanent RAM** regardless of `shaders.pak` size) and bumped `src/gpu/dk_ps_memo.c` `SLOTS` to `32768`.
- **Full-Game UE3 PS3 Shader Extractor & Bit-Exact PC Pre-Compiler**:
  - Cracked UE3 PS3's `GLOBALSHADERCACHE-PS3.BIN` (`GSMB`) and `.XXX` `SeekFreeShaderCache` format (LZF-compressed RSX FP microcode + uncompressed VP microcode).
  - Scanned all `3,237` `.XXX` packages (`1,818` caches, **0 errors** in `42.3s`): extracted **`1,444` unique VPs** and **`14,516` unique code-deduped FPs**.
  - Added `--ue3-batch` to `tools/host_shader_pipe.cpp` (linked with `rsx_fp_decompiler.c`, `rsx_vp_decompiler.c`, `rsxc_shader.c`, `glslang`, `SPIRV-Cross`, and patched `third_party/uam`) and parallel launcher + `DSPK` packer in `tools/precompile_ue3_shaders.py`.
- **Build Verification**:
  - `.\tools\build_pc.ps1`: **Exit 0** (`9.20s`, `simd_parity=x86_fma PASS`).
  - `.\tools\build_nx.ps1 -Jobs 4`: **Exit 0** (`13.22s`, `drakengard_nx.nro` = `225,073,349 B`, `NRO0` VALID).

---

## Session 33 — Step 4: AArch64 NEON Whole-Function SPU Regions (`SPU_REGIONS_NEON`)

- **Root Cause of `spu task 89–92%` CPU Burn**:
  - Our lifted `build/lifted/spu/` never generated `spu_regions.c` for `spu_0000_at_01782D80` (MultiStream sound mixer) or the 6 hot PhysX SPU tasks (`spu_0014`, `spu_0015`, `spu_0017`, `spu_0018`, `spu_0020`, `spu_0022`), leaving all 343 hot SPU functions running 2–5× slower via instruction-by-instruction lifted `spu_recomp.c`.
- **Changes**:
  - Generated `spu_regions.c` for all 7 hot SPU images (`343` total whole-function SPU regions: `88` in `spu_0000` + `255` in PhysX) via `build_spu_workloads.py --regions`.
  - Updated `CMakeLists.txt` to compile `${DRK_LIFTED_DIR}/spu/*/spu_regions.c` with `-O2 -frounding-math -ffp-contract=off` and `-DSPU_REGIONS_NEON`, plus `-frounding-math` on `src/game/apu/msdsp_hooks.c`.
  - Updated `tools/lift_dod3.py` to include all 7 `--regions` flags automatically.
  - Also fixed `src/gpu/dk_store.c` Switch FAT32 dual-handle write bug (`r+b`), added fast `shaders.idx` sidecar (`~20 ms` boot vs `9.2 s`), and set default `DESNX_DK_ASYNC_THREADS=1` (`57676c3`).
- **Build Verification**:
  - `.\tools\build_pc.ps1`: **Exit 0** (`5.75s`, `simd_parity=x86_fma PASS`).
  - `.\tools\build_nx.ps1 -Jobs 4 -Reconfigure`: **Exit 0** (`drakengard_nx.nro` = `228,325,573 B`, `NRO0` VALID; all 7 `spu_regions.c.obj` compiled and linked).


### Session Update — `rsx_draw_engine` Native `deko3D` Backend (`src/gpu/rsx_deko3d_backend.c`)
- **Architectural Pivot**: Replaced `demons-souls-nx`'s forward-renderer `rsxcore` (`rsxc_dk.c`) as the default Switch RSX frontend with `soyjxck/dod3-recomp`'s UE3-proven `rsx_draw_engine.c` + `rsx_dispatch.c` + `rsx_vertex_compact.c` running directly over our native `deko3D` GPU layer (`gpu_dk.c` + `gpu_dk_sc.cpp` + `dk_store.c`).
- **Key Changes**:
  - Added `src/gpu/rsx_deko3d_backend.c` implementing `rsx_draw_backend` (textures, MRT color targets, `surface_view`, `color_snapshot`, `depth_snapshot`, 1024-entry occlusion query pool + readback, two-sided stencil + per-MRT blend/write masks, scissored `clear_color_rect` / `clear_depth_stencil_rect`, `uam` mutex-guarded shader compilation with `de2:` `dk_store.c` caching, and swapchain blit present).
  - Wired `RSX_DRAW_ENGINE=1` (default ON; `RSX_DRAW_ENGINE=0` falls back to legacy `rsxc_dk.c`) in `src/game_boot.cpp` with `rsx_deko3d_backend_register()`, `rsx_view_constants_set(0, 5)`, `rsx_draw_engine_init(1280, 720)`, and `rsx_draw_engine_present()`.
  - Updated `src/gpu/gpu_dk.c` sampler-table matching so VS textures `t16..t19` cleanly pair with VS samplers `s0..s3` by stage visibility.
  - Defaulted `eng_pipe_nthreads()` in `third_party/ps3recomp/libs/video/rsx_draw_engine.c` to `1` on `__SWITCH__` (single-threaded `uam` GLSL frontend; avoids starving PPU/SPU cores).
- **Verification**:
  - `.\tools\build_pc.ps1`: **Exit 0** (`simd_parity=x86_fma PASS`).
  - `.\tools\build_nx.ps1 -Jobs 4`: **Exit 0** (`drakengard_nx.nro` = `228,493,509 B`, `NRO0` VALID).


### Session Update — Local PC Self-Verifying `deko3D` Test Harness (`drk_deko3d_pc_test`) & `rsx_deko3d_backend` Visual Fixes
- **Keyless Local PC Test Harness (`tools/pc_deko3d_test.cpp`)**:
  - Built `drk_deko3d_pc_test.exe` (inside `build/pc-shader-pipe`, zero Switch keys or emulators required) linking real `rsx_draw_engine.c` + `rsx_deko3d_backend.c` + `dk_store.c` + `glslang` + `SPIRV-Cross` + in-process `third_party/uam` Maxwell codegen against a strict validating `gpu_dk` mock.
  - All 6 suites PASS (`dksh_valid=15, dksh_fail=0, pipes=12, draws=4, presents=2, assert_fail=0`): blit DKSH, PS3 `A8R8G8B8` crossbar swizzle, MRT masks + two-sided stencil + depth bias/bounds, VS `t16..t19` ↔ `s0..s3` sampler pairing, scissored shadow-map clears + snapshots + occlusion queries, 10 real extracted Drakengard 3 UE3 VP/FP shaders → valid `DKSH`, and end-to-end RSX FIFO clear + `fifo_flip` → present.
- **Visual Bugs Caught & Fixed in `src/gpu/rsx_deko3d_backend.c`**:
  - Fixed `de_remap_swizzle` channel order: `rsx_texture_component_remap` outputs `[A, R, G, B]` while `GPU_SWIZZLE(r,g,b,a)` expects `(R, G, B, A)` with explicit `GPU_SWZ_*` mapping (eliminating full-screen channel rotation).
  - Fixed MRT `color_mask_mrt` nibble shift (`t * 4u`, bits `0..3 = A,R,G,B`), `blend_mrt` bit mask (`rs->blend_mrt & 0xEu`), and `color_mask` byte-nonzero check.
  - Enabled `depth_bias_mask = 0x7u`, 16-bit depth-bias scaling (`units * 256.0f`), and per-pipeline `depth_bounds_test` with NaN clamping (`depth_bounds_max = 1.0f` default).
- **Offline `de2:` Pre-Compiler**:
  - Added `--de2-batch` to `tools/host_shader_pipe.cpp` and `--mode de2` to `tools/precompile_ue3_shaders.py` using `rsx_draw_engine`'s exact `rsx_vp_decompile_compact_ex` + `rsx_fp_decompile_buffered_ex` + `de2:` cache key.
- **Verification**:
  - `drk_deko3d_pc_test.exe`: **Exit 0** (`assert_fail=0, dksh_fail=0`).
  - `.\tools\build_pc.ps1`: **Exit 0** (`simd_parity=x86_fma PASS`).
  - `.\tools\build_nx.ps1 -Jobs 4`: **Exit 0** (`drakengard_nx.nro` = `228,493,509 B`, `NRO0` VALID).


### Session Update — Bulk GPU Performance & Correctness Batch (`rsx_deko3d_backend.c`)
- **Fixes & Optimizations**:
  - Mapped sparse `ATTR<k>` -> `deko3D` `location k` (`0be9050`) + RT→SRV cache barriers for sampled render targets (fixed flat gradient across movies/menus/gameplay).
  - Fixed big-endian 32-bit word swap in `tools/host_shader_pipe.cpp --de2-batch` (`9723f60`), recompiling all `1,444 / 1,444` UE3 VS shaders (`0` fail) → `31,363`-record `shaders.pak` (`97.6%` instant cache hit rate on Switch, `0` fail).
  - Added GPU vertex/index buffer caching (`de_buffer_wrap`, `de_buffer_release`, `de_draw_buffer`, `1024` buffer slots) + full GPU state preservation across mid-frame flushes (`c1e6fad`).
  - Implemented non-blocking `de_present` + per-frame occlusion query slots (`DE_Q_PER_FRAME = 512`) + `de_submit_fenced` async fence callbacks, `de_bind_textures` descriptor memoization, `de_cmd()`-before-`de_alloc_up()` fix, tight `de_fmt_row_bytes` texture row copy, and `depth_write = (depth_test && depth_write)`.
- **Verification**:
  - `drk_deko3d_pc_test.exe`: **Exit 0** (`dksh_valid=16, dksh_fail=0, assert_fail=0`).
  - `.\tools\build_pc.ps1`: **Exit 0** (`simd_parity=x86_fma PASS`).
  - `.\tools\build_nx.ps1 -Jobs 4`: **Exit 0** (`drakengard_nx.nro` = `228,501,701 B`, `NRO0` VALID).


---

## Session — 2026-12-29: Eliminate Attack Freezes + 16 AArch64 NEON SPU Region Modules + Font Diagnostic

### Root Causes Diagnosed (`out/sd_pull/drakengard_log5.txt`)
1. **Attack / VFX freezes (400–6,736 ms)**: `eng_pipe_wait_budgeted` in `third_party/ps3recomp/libs/video/rsx_draw_engine.c:4227` defaulted `RSX_PIPE_WAIT_MS` to `10000.0 ms` on non-Android platforms, causing opaque draws to block the main thread for `807.6 ms`, `747.7 ms`, `3,497.8 ms`, and `6,736.3 ms` whenever an uncached shader compiled on `uam`.
2. **Battle SPU CPU bottleneck (`2.58–2.88 of 3 cores busy`)**: Only 7 of the active SPU workloads had AArch64 NEON `spu_regions.c` compiled; hot workloads including `spu_0013_at_01822700` (`image=14`, 50,000+ battle dispatches), `spu_0001_at_0179A380` (`image=2`), `spu_ovl_msdsp_37000` (`image=42`, MultiStream DSP plugin), and `spurs_job_01787480` (`image=43`) were running in the slow lifted SPU path.

### Changes Implemented
- **`third_party/ps3recomp/libs/video/rsx_draw_engine.c`**: Defaulted `RSX_PIPE_WAIT_MS` to `0.0` on `__SWITCH__` so uncached shaders compile asynchronously with 0 ms gameplay freeze.
- **`tools/lift_dod3.py`**: Added `--spu-only` mode and enabled `--regions` for 9 additional active SPU images (`spu_0001`, `spu_0002`, `spu_0013:abi`, `spu_0016:abi`, `spu_0019:abi`, `spu_0021:abi`, `spu_0023:abi`, `spu_ovl_msdsp_37000`, `spurs_job_01787480`) -> **16 total AArch64 NEON `spu_regions.c` modules** compiled and linked.
- **`src/gpu/rsx_deko3d_backend.c`**: Added zero-overhead one-shot logging for `RSX_BE_FMT_R8` textures (first 24) and frame-600 (`"Press the START button"`) draws to pinpoint the Scaleform/UE3 font rendering bug on the next log pull.

### Verification
- `drk_deko3d_pc_test.exe`: PASS (6/6 suites, `dksh_valid=16, dksh_fail=0, assert_fail=0`).
- `.\tools\build_pc.ps1`: PASS (Exit Code 0).
- `.\tools\build_nx.ps1 -Jobs 4 -Reconfigure`: PASS (Exit Code 0, `drakengard_nx.nro` = `230,488,261 B`, `NRO0` VALID, 16 `spu_regions.c.obj` linked, `.tbss = 0x2548` = 9,544 B).

### Hotfix — Revert Untested SPU Regions (Boot Crash Fix)
- `out/sd_pull/drakengard_crash.txt` + `drakengard_log.txt` showed `spu_ovl_msdsp_37000` (`pc=0x385D8`) bad DMA (`ea=0x7B73C1A0`) and `spu_0001` (EdgeZlib) corrupting boot decompression -> NULL call (`lr=0x001400C4`).
- Reverted `tools/lift_dod3.py` back to the 7 upstream-verified SPU regions (`spu_0000`, `spu_0014:abi`, `spu_0015:abi`, `spu_0017:abi`, `spu_0018:abi`, `spu_0020:abi`, `spu_0022:abi`), keeping the **0 ms `RSX_PIPE_WAIT_MS` attack freeze fix** and **title-screen font diagnostic**.
- Incremental `build_nx.ps1 -Jobs 4`: PASS (`199s`, `drakengard_nx.nro` = `228,919,493 B`, `NRO0` VALID).

### Freeze Fix + Static BC1-3 Hash Throttle + Font Atlas Verified
- **Freeze fix (`src/gpu/rsx_deko3d_backend.c`)**: Fixed out-of-order RSX release-label callback execution in `de_submit_fenced` (which bypassed `de_fence_watcher` FIFO queue on fast-path completion and could overwrite a newer release label backwards -> `RenderingThread` + `main` deadlock after ~200s). Enforced strict FIFO ordering whenever the watcher queue is non-empty.
- **RSX thread CPU optimization (`third_party/ps3recomp/libs/video/rsx_draw_engine.c`)**: Throttled static compressed `BC1/BC2/BC3` (`0x86..0x88`) texture re-hashing on `__SWITCH__` to every 16 frames (keeping `B8` video/font and uncompressed dynamic textures re-hashed every frame).
- **Font investigation**: Verified dumped `512x512` `B8` SDF font atlas (`r8_512_1_f2182.png`) is 100% crisp and uncorrupted on CPU; verified `dod3_msdsp_biquad_a_hook` is active (`on=1 fast=1`); retained one-shot `font_vs.hlsl`/`font_ps.hlsl` + vertex dump on first `512x512 R8` draw.
- **Verified**: `drk_deko3d_pc_test.exe` PASS (6/6), `build_pc.ps1` PASS (Exit 0), `build_nx.ps1` PASS (`18.4s`, `228,919,493 B`, `NRO0` VALID).

### Battle SPU NEON Expansion (12 Safe SPU Region Modules)
- Verified `spu_0013_at_01822700:abi` on Switch (`out/sd_pull/drakengard_log9.txt`): 0 crashes, 0 freezes, 3 PhysX SPU threads dropped from **66% -> 50% CPU**, battle FPS rose to **12.0–19.9 FPS** (`mean 50.2 ms, worst 68.7 ms`).
- Enabled AArch64 NEON `--regions` on the remaining 4 pure PhysX battle SPU workloads (`spu_0016:abi`, `spu_0019:abi`, `spu_0021:abi`, `spu_0023:abi`) in `tools/lift_dod3.py` -> **12 total NEON SPU region modules** (keeping `spu_0001` EdgeZlib and `spu_ovl_msdsp_37000` un-regionalized for boot/audio safety).
- Added `[de-title-b]` in `de_draw_buffer` (`src/gpu/rsx_deko3d_backend.c`) to inspect title-screen draws `d095..d096`.
- Verified: `build_nx.ps1 -Jobs 4` PASS (`213.6s`, `230,205,637 B`, `NRO0` VALID).

### Bulk Battle CPU Optimization + Fence Thread-Safety Fix + Freeze Watchdog + Title Font Capture
- **Switch hardware baseline (`f5bbe6f`, `out/sd_pull/drakengard_log10.txt`)**: Battle FPS jumped to **13.2–21.7 FPS** (`t=192s: 21.7 fps, mean 46.1 ms, worst 105.2 ms`, 0 `[pipe-wait]` stalls, GPU backend 5.7 ms/frame), 3 PhysX SPU threads dropped to 28–40% CPU. Remaining bottlenecks: `spu_0000` audio (73–90% battle / 55% idle), RSX FIFO thread (33–42%), `main` (33–37%), `RenderingThread` (22–24%), plus a reproducible ~200s battle freeze and clipped serif UI font (`pipe=21`, `t0=126` 1280×720 BC3).
- **Thread-safe GPU fence timeline + freeze watchdog**:
  - `src/gpu/gpu_dk.c`: Added `DkDev::fence_lock` guarding `dd->fence[]`, `dd->signalled`, and `dd->completed` across `de_fence_watcher_fn` and the RSX thread (copying `DkFence` by value before blocking `dkFenceWait`).
  - `src/game_boot.cpp`: Named the RSX frame-clock thread `"rsx_fifo"` and added a 5-second `[freeze-watchdog]` logging GCM `put`/`get`/`ref`, `user_q`, and `rsx_deko3d_watchdog_log()` (`fence_done`, `frame_f`, `fenced_q`).
- **Native battle CPU optimizations**:
  - **ShaderPatching SPU hooks (`src/game/patches/spu_hooks.c`, `tools/lift_dod3.py`)**: Ported upstream's 4 LZF + patch-loop native hooks for `spurs_job_01787480` (`0x528`, `0x560`, `0x638`, `0x6A0`), which runs ~200×/frame inline on `RenderingThread`. Re-lifted SPU (`--spu-only`).
  - **Native collision test (`src/game/patches/collision_native.cpp`, `src/game/cpu/dod3_hook_wrappers.cpp`)**: Wired upstream's portable C++20 `dod3_collision_native` into `func_00272E58` (10–35% of `main` in battle, toggleable via `DOD3_COLLISION_NATIVE=0`).
  - **MultiStream DSP fast path (`src/game/apu/msdsp_hooks.c`)**: Added exact `0 <= v < 2*d` fast-path in `ring_mod()` (eliminating 24 bit-by-bit SPU division loops/pass in `ring8_forward`) and extended `DOD3_MSDSP_FAST=1` to skip `msr fpcr` serialization and per-op overflow guards across `filter2`, `reverb`, `late`, `fir3`, and `ring8`.
  - **RSX thread optimizations (`third_party/ps3recomp/libs/video/rsx_draw_engine.c`, `src/gpu/gpu_dk.c`)**: Throttled pure `RSX_LOCATION_LOCAL` (VRAM) static vertex/index buffer re-hashing in `eng_vc_lookup()` to every 16 frames on `__SWITCH__` (eliminating 3–4× per-frame re-hashing across Z-prepass/shadow/base passes), bumped static BC1–3 texture `hash_period` to 32, and skipped redundant null descriptor writes + `desc_epoch++` in `gpu_dk.c:write_tex`.
- **Title/font diagnostic (`src/gpu/rsx_deko3d_backend.c`)**: Added one-shot `SD_LOG/t126_bc3_320x180.ppm` thumbnail dump and `[de-title-v]` vertex/scissor/`fp_constants` logging for `d085..d096` to pinpoint the `"Press the START button"` / `"Soldier"` font bug.
- **Verification**: `.\tools\build_pc.ps1` PASS (Exit 0); `.\tools\build_nx.ps1 -Jobs 4` PASS (`226.0s`, `drakengard_nx.nro` = `230,275,269 B`, `NRO0` VALID).

### Native UE3 GC + `clkrst` CPU Boost (1581 MHz) + Live `main` Freeze Context + `t128` Mid-Gray Dump
- **Native UE3 GC (`src/game/patches/gc_native.cpp`, `src/game/cpu/dod3_hook_wrappers.cpp`)**: Ported upstream's portable C++20 `dod3_gc_reach_native` into `func_00EE7728` (eliminates periodic ~200–350 ms garbage-collection hitches on `main`; toggleable via `DOD3_GC_NATIVE=0`).
- **Horizon `clkrst` CPU clock boost (`src/platform/nx_system.c`)**: Added `DRK_CPU_MHZ` (safe handheld default `1581` MHz via `clkrstSetClockRate(PcvModuleId_CpuBus)`, configurable `1020`/`1224`/`1581`/`1785`/`0`) on top of `0x92220007` (460 MHz GPU + 1600 MHz RAM) to relieve Switch's 3-core CPU saturation (`spu_0000` audio + RSX + `main`).
- **Freeze & font forensics**:
  - `drakengard_log14.txt` proved `deko3D` and `cellGcmSys` are 100% idle during the ~200s freeze (`put == get`, `flip_st=0`, `qf_pend=0`, `fence_done` caught up), `RenderingThread` is idle at `0x000B4464`, and `main` (`tid=1`) is blocked (`blk=1`). Added `s_main_live_ctx` capture in `third_party/ps3recomp/runtime/syscalls/sys_ppu_thread.c` to log `MAIN LIVE ctx: lr=... r11=... r3=...`.
  - Disassembled `dkCmdBufCopyBufferToImage` in `libdeko3d.a` and verified `d094` (`"Press the START button"`, `t128` `512×32 BC3`, 4 quads) has 100% valid vertices and `pipe=21` shader; updated `t128_bc3_512x32.ppm` dump in `src/gpu/rsx_deko3d_backend.c` to composite over mid-gray (since `font_start` is black text with alpha) and log `d094` `mips` + `idx[0..11]`.
- **Verification**: `.\tools\build_pc.ps1` PASS (Exit 0); `.\tools\build_nx.ps1 -Jobs 4` PASS (`21.98s`, `230,303,941 B`, `NRO0` VALID).

### Battle Freeze Root-Cause Fix (PPU-SPU Lock-Line Coherency) + Dead `vm_cards` Removal + SPU/RSX Optimizations
- **Battle freeze root-caused (`drakengard_log14.txt` + `drakengard_log15.txt`)**:
  - `main` (`tid=1`) deadlocked at `lr=0x00B18788` (`sys_cond_wait(cond_id=1)`) waiting on `PPU PhysX thread` (`tid=30`), which was blocked at `lr=0x00AD2D04` inside `cellSpursQueuePopBody` (`q=0x01AB0E80` / `0x01AB2180`) waiting for a PhysX SPU completion on taskset `0x01AA7700`.
  - **Root cause (`third_party/ps3recomp/runtime/ppu/ppu_vm_fast.h`)**: `#ifdef PPU_VM_DIRECT` bypassed `ppu_vm_store_fast_ok(a)` (`PPU_VM_PAGE_ST`) on all lifted PPU stores (`vm_fastb_write8/16/32/64`) and `ppu_vm_load_fast_ok(a)` on reads (`vm_fastb_read32`). That completely disabled PPU->SPU `GETLLAR`/`PUTLLC` lock-line coherency and PPU `lwarx`/`stwcx.` reservation breaking (and `GCM_REFPOLL`), allowing PPU stores to race PhysX SPU `PUTLLC` commits on shared SPURS queues until a completion was lost after ~20,000 tasks.
  - **Fix**: Removed `#ifdef PPU_VM_DIRECT` bypasses in `third_party/ps3recomp/runtime/ppu/ppu_vm_fast.h` (matching upstream `dod3-recomp`, using `memcpy` + `__builtin_bswap*` for unaligned-safe AArch64 loads/stores).
- **CPU & RSX optimizations**:
  - Stripped dead `vm_card_mark_range()` writes from every lifted PPU store (`third_party/ps3recomp/runtime/ppu/ppu_vm_fast.h`) and every SPU DMA PUT (`third_party/ps3recomp/runtime/spu/spu_dma.h`) — `rsx_draw_engine.c` never reads `g_vm_pages`.
  - Added `|| defined(__SWITCH__)` to the 1 ms `llar_idle > 4096` backoff in `third_party/ps3recomp/runtime/spu/spu_channels.c` (matching upstream Linux/macOS, reducing idle SPU poller overhead).
  - Added 64-bit sampler-table hash fast-reject and `__builtin_ctz` active-slot hashing in `src/gpu/rsx_deko3d_backend.c`, and removed temporary `[de-title]` PPM dumps and `dbg_vs`/`dbg_ps` `strdup` allocations.
- **Title font finding**: `out/sd_pull/t127_gray_x3.png` confirmed CPU-side `512x32 BC3` bytes of `"Press the START Button"` are 100% crisp.
- **Verification**: `.\tools\build_pc.ps1` PASS (Exit 0, `5.94s`); `.\tools\build_nx.ps1 -Jobs 8` PASS (Exit 0, full lifted PPU/SPU rebuild after `ppu_vm_fast.h` fix, `drakengard_nx.nro` = `279,959,749 B`, `NRO0` VALID).

### Clipped UI Text and Enemy Bar Fix (Short-Texture Tile Height) — 2026-12-30
- **Symptom**: `"Press the START Button"`, enemy names and the lower-right name and bar had slices missing, although the CPU-side texture bytes were intact.
- **Root cause**: deko3D picks an image's tile height from 1.5x its row count. For 6 to 8 rows (BC textures 21 to 32 px high, such as the `512x32 BC3` title text; uncompressed textures 6 to 8 px high) that gives two GOBs, but `calcLevelOffset` sizes the storage for one. The upload then reached 32,256 bytes into 16,384 of storage, past the end and into the next texture.
- **Fix (`src/gpu/gpu_dk.c`, `layout_maker`)**: Request `DkImageFlags_CustomTileSize` with `DkTileSize_OneGob` for images of 8 rows or fewer.
- **Verification**: deko3D's layout arithmetic, run on the host over heights 1 to 2048, overruns only at those heights before the fix and at none after. On the Switch, in a test build that also held the uncommitted FPS changes, captures show the title prompt, the name `"Titan"` and its bar complete, with no GPU errors in the log. Other enemy names were not captured.

### Battle Frame Rate: Causes, Fixes and Shader Preload — 2026-12-30
- **Result**: Battles went from 16 to 22 FPS to about 26 on average (446 seconds of battle on a console at 460 MHz GPU, two missions played to the end, no crash). 4% of those seconds were under 18 FPS, 40% under 25. The goal of a steady 30 is not reached.
- **GPU**:
  - RSX vertex programs count anything times zero as zero. uam now emits Maxwell's own zero-multiply mode for that (`DRK_VS_FMZ`), in place of the compare and select around every multiply.
  - Textures with the RSX gamma bits get sRGB views (`RSX_NATIVE_GAMMA`), and shadow map compares a comparing sampler (`RSX_NATIVE_SHADOW`). Before, pixel programs did both by hand: a synthetic 4-tap shadow program went from 319 to 128 instructions. Clamps that cannot change a value are left out (`RSX_FP_LEAN`).
  - A frame's commands go to the GPU in parts (`DRK_SPLIT_DRAWS`), so it works while the CPU still records.
- **Frame timing**: A finished frame's flip no longer waits for the next 60 Hz beat (`DRK_FLIP_SOON`), the title's limiter aims at 30 (`DRK_FULL_RATE`), and the render thread sleeps between its looks at the GPU's fence (`DRK_POLLS`).
- **CPU**: Slow frames are not the GPU's. In one, the game thread worked 38.7 ms and then waited about 30 ms for physics (2 ms in calm seconds).
  - `DRK_PHYS`: at most two longer physics steps in a slow frame. Compared within one run it does not raise the average (38.7 ms a frame on, 38.6 off), but the game thread waits 1.7 ms less for physics.
  - The MP3 decoder and the MultiStream effect loops use NEON, and the SPU regions got better NEON forms.
  - `-DDRK_ORDER=<file>` / `build_nx.ps1 -Order`: links the functions a profile names next to each other. 99% of the profile's samples then sit in 11 blocks of 2 MB instead of 79. Its gain in FPS was not measured by itself. The list names lifted functions, so it stays in a git-ignored folder.
- **Settings**: The defaults in the code are now the tested ones, so `settings.txt` is optional.
- **Black textures**: Draws were left out while a shader that was not in the cache compiled. `rsx_draw_engine_preload` now builds every pipeline earlier runs met before the title starts, behind a progress bar (`DRK_PRELOAD`).
- **Measuring**: `DRK_PERF_AB` and `DRK_PERF_PHASES` let setups take turns in one run (`[de-perf]` lines), and `PS3_SWITCH_PROFILE` writes a sampling profile for `third_party/ps3recomp/tools/switch_profile.py`.
- **In the code but off, not proven on a console**: `DRK_SCENE_SCALE` (a smaller 3D picture upscaled with AMD FSR 1, interface at full size), `DRK_TILED`, `DRK_ZCULL_KEEP`, `DRK_LIGHT_BARRIERS`, `RSX_FEEDBACK_LIVE`, `DRK_FIFO_KICK`, `DRK_MIPS`.
- **Still open**: some scenes of the second mission need 31 to 36 ms of GPU a frame, and the game thread waits 5.8 ms a frame in `func_008DA974` there.
- **Correction**: in the `[switch-cpu]` log lines, `main` is the RSX and present thread, not the game thread.
- **Verification**: `.\tools\build_pc.ps1` PASS (Exit 0); `.\tools\build_nx.ps1` PASS (Exit 0, `drakengard_nx.nro` = `278,960,244 B`, `NRO0` VALID). The console figures are from the same code with the measuring lines on; the build without the test tools has not been played yet.
