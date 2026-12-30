# `drakengard-nx` — Phased Milestone Roadmap

This document tracks all development milestones from Phase 1 harness bootstrapping (`M0`) through full playable Switch performance optimization (`M5`).

---

## M0: Agentic Harness Ready & Skeleton `deko3D` `.nro` Builds Cleanly
**Status**: **COMPLETE** (2026-12-28)

### Deliverables & Acceptance Criteria
- [x] Git repository initialized with legal/hygiene `.gitignore` and `.git/hooks/pre-commit`.
- [x] Read-only reference clones ingested under `refs/` (`dod3-recomp` + submodules, `demons-souls-nx`, `mgr-nx-deko`, `max_nx`).
- [x] Automated environment audit (`tools/check_env.ps1`, `tools/check_env.sh`) and read-only game-file validator (`tools/verify_game_files.py`).
- [x] Non-interactive build/test/deploy harness (`tools/build_nx.ps1`, `tools/build_nx.sh`, `tools/build_pc.ps1`, `tools/parse_switch_log.py`, `tools/deploy_sd.ps1`).
- [x] Skeleton `libnx` + `deko3D` `.nro` compiles cleanly (`build/nx-release/drakengard_nx.nro`, valid `NRO0` magic) and host PC validation binary builds & passes (`tools/build_pc.ps1`).
- [x] Deep architectural gap analysis completed (`docs/ARCHITECTURE_GAP_ANALYSIS.md`).

---

## M1: `ps3recomp` Switch Runtime & HOS Platform Layer Compiles for AArch64
**Status**: **COMPLETE** (2026-12-28)

### Scope & Deliverables
- [x] Vendored `third_party/ps3recomp/` (based on `dod3-recomp/ps3recomp` `0afae3b`) and `third_party/rpmalloc/` (from `demons-souls-nx`).
- [x] Ported forward Switch/HOS patches from `demons-souls-nx` into `third_party/ps3recomp/`:
  - `nx_sync.h` + `win32_compat.h` (Horizon kernel-native `Mutex`/`CondVar`/`RMutex` for `SRWLOCK`/`CV`/`CS`)
  - `sys_event.c` (`EVQ_ADDR_WAIT` via `svcWaitForAddress`/`svcSignalToAddress`)
  - `sys_timer.c` (`USLEEP_NX` / `USLEEP_NX_MIN=20` / `USLEEP_NX_IDLE=30`)
  - `switch_fault.S` (`__libnx_exception_entry` moved to `.text.unlikely.nx_exception_entry` — eliminates >128 MiB linker veneer `x16` clobber)
  - `switch_thread.c` (`--wrap=pthread_attr_init` forcing `PTHREAD_CREATE_JOINABLE`, `--wrap=virtmemFindStack` 2 MiB stack alignment, priority-59 round-robin default, `nx_thread_pointer_set()` setting `TPIDR_EL0`)
  - `switch_host.c` (official 1600 MHz RAM handheld profile `0x92220007`, 2 MiB default stacks, `.nro` guest VM bridge to `nx_guest` via `svcMapProcessCodeMemory`)
  - `ppu_vm_fast.h` (`PPU_VM_DIRECT=1` zero-check AArch64 loads)
- [x] Implemented `src/hos/` (`hos_compat.h`, `hos_compat.c` with `--wrap=clock_gettime` `CLOCK_THREAD_CPUTIME_ID` and `--wrap=setvbuf`) and `src/platform/` (`nx_log`, `nx_crash`, `nx_guest`, `nx_sync`, `nx_place`, `nx_system`, `nx_vfs`, `nx_settings`, `nx_thread_alloc`, `nx_tls_probe`, `nx_runtime_probe`) — zero *Demon's Souls* leftovers, clean *Drakengard 3* M2 stubs.
- [x] Enabled `-mtp=tpidr_el0` on SPU runtime units and `nx_tls_probe.c` (verified `mrs x0, tpidr_el0` in ELF disassembly) + `PPU_VM_DIRECT=1` globally.
- [x] M1 bring-up `.nro` compiles and links cleanly (`build/nx-release/drakengard_nx.nro`, **641,221 bytes / 626.19 KiB**, valid `NRO0` magic), exercising `rpmalloc`, `nx_guest` 4 GiB window, `nx_sync`, `TPIDR_EL0` TLS, `sys_timer_usleep`, and `sys_event_queue` (`EVQ_ADDR_WAIT`).

### Exit Gate
- [x] `tools/build_nx.ps1` exit code `0` with valid `NRO0` `.nro` binary; `tools/build_pc.ps1` exit code `0`; `git status` & `.git/hooks/pre-commit` clean.

---

## M2: `dod3-recomp` Lifted Code + `decomp/` Native Bodies Compile & Link (Headless Boot)
**Status**: **COMPLETE (Synthetic Link Verified; Ready for Local 1.01 Lift)** (2026-12-28)

### Scope & Deliverables
- [x] **Real `ps3recomp` PPU & HLE Runtime Wiring**: Replaced M1 `host_stubs.c` / `vm_*_slow` stubs with real `third_party/ps3recomp/runtime/ppu/{ppu_loader.cpp,ppu_hle.cpp,ppu_fs.cpp,ppu_sysprx.cpp}` in an `OBJECT` library (`drk_ppu_runtime`), plus build-time `gen_hle_nids.py --all` generating **1,253 HLE NID handlers from 93 modules** (`build/nx-release/gen/ppu_hle_nids.cpp`).
- [x] **Vendored & Switch-Fixed `third_party/dod3-decomp/` (`-DDOD3_DECOMP=ON`, `DOD3_DECOMP_CHECK=0`)**:
  - Eliminated the **200+ KiB `.tbss` overflow** across `pixel_program.h` (128 KiB), `pixel_program_check.h` (64 KiB), `src/game/cpu/decomp.cpp` (8 KiB), plus `ps3recomp/runtime/spu/spu_channels.c` (`t_dcache` 24 KiB + `t_lookup_memo` 12 KiB) via lazy heap-allocated per-thread pointers -> total `.tbss` reduced to **4,952 bytes (4.84 KiB)**!
  - Stripped all 778 dead `MemOverlay` explicit instantiations (`d3_*<MemOverlay>` symbols in ELF = **0**; `d3_*<MemDirect>` = **854** across all **799** `state=done` functions in 772 files).
  - Implemented native **AArch64 NEON** (`<arm_neon.h>`) in `v4.h`, `util_counter.h`, `particle.h`, `pixel_program.h`, and `00725AB8_UpdateBoundingBox.cpp` (verified real `fmla`, `rev32`, `fsqrt`, `fcmge`, `bsl` instructions in AArch64 ELF) + bit-exact SIMD-vs-scalar parity harness (`src/game/simd_parity_*`, passing on Host PC `x86_fma` and wired for Switch `aarch64_neon`).
- [x] **Ported *Drakengard 3* Game Hooks (`src/game/`)**: `hle.cpp` (`cellFsGetFreeSize("/dev_hdd1")` -> 0 MiB cache override), `mods.cpp` (`serve_install` Switch SD mapping + mod overlay), `edgezlib.cpp`, `archive_native.cpp`, `cpu/decomp.cpp`, `apu/{mp3dec.c,mp3_native.c,msdsp_hooks.c}`, `util.{h,cpp}` — zero desktop UI/ImGui/launcher code.
- [x] **Local Lifting Pipeline (`tools/lift_dod3.py`) & Conditional Full Link**: Created `tools/lift_dod3.py` targeting strictly gitignored `build/lifted/` (with US 1.01 EBOOT validation + `ppu_loader.py` + `ppu_lifter.py` + `dod3-decomp/tools/gen.py --no-check` + SPU extraction). Since `game_files/` currently contains `BLUS31197 v01.00` (encrypted `EBOOT.BIN`), `CMakeLists.txt` automatically invokes `tools/gen_synth_lifted.py` into `build/*/gen/synth_lifted/` so all 799 `dod3-decomp` bodies + `ps3recomp` PPU/HLE + `src/game/` compile and link into `drakengard_nx.nro` (**3,401,925 bytes / 3.24 MiB**, valid `NRO0`, 0 veneers on `__libnx_exception_entry`).

### Exit Gate
- [x] `tools/build_nx.ps1` exit code `0` with valid `NRO0` `.nro`; ELF audit confirms `.tbss` = **4.84 KiB**, **0 veneers** on `__libnx_exception_entry`, **0** `MemOverlay` symbols, **854** `MemDirect` symbols, and live AArch64 NEON instructions; `tools/build_pc.ps1` exit code `0` (`simd_parity=x86_fma PASS`); `git status` & `.git/hooks/pre-commit` clean.
- [ ] *User action when ready for real EBOOT link*: Place decrypted US 1.01 `EBOOT_101.ELF` in `game_files/` and run `python tools/lift_dod3.py && .\tools\build_nx.ps1 -Reconfigure`.

---

## M3: `deko3D` RSX Backend & `uam` Shader Translation (First Frame / Title Screen)
**Status**: **COMPLETE (On-Hardware `deko3D` Probe PASS + 100% Offline Shader Validation; Real-Game Title Screen Awaits US 1.01 `EBOOT_101.ELF`)** (2026-12-28)

### Scope & Deliverables
- [x] Vendored `third_party/uam` (uam 1.1.0, 375 files, 10 Maxwell patches) and wired the pinned glslang + SPIRV-Tools + SPIRV-Cross 1.4.363.0 compiler stack (`cmake/drk_shader_compilers.cmake`) for both Switch (on-console) and host (offline validation).
- [x] Ported the `deko3D` RSX backend into `src/gpu/` (`gpu_dk.c`, `rsxc_dk.c`, `gpu_dk_sc.cpp`, `dk_store.c`, `dk_shader_list.c`, `dk_ps_memo.c`, `drk_gpu_glue.c`, `drk_m3_probe.cpp`, built-in blit/depthfar DKSH shaders) and merged `dod3-recomp`'s FP/VP decompiler upgrades into `rsxcore`.
- [x] Closed the six UE3 RSX -> `deko3D` gaps: two-sided stencil with back-face ops/masks/refs (Gap 1), NV0039 subchannel 1 + synchronous occlusion query/report drain (Gap 2), per-MRT blend enable (`0x036C`) and write masks (`0x0370`) (Gap 3), cropped depth snapshots for UE3 character shadows (Gap 4), polygon offset via `dkCmdBufSetDepthBias` + hardware depth bounds (Gap 5), and heat-haze RT self-read dirty-rect snapshot tracking (Gap 6). deko3D side consumes them via 4 per-RT `DkBlendState`s, front/back `DkStencilState`, `DkPolygonFlag` depth bias, depth bounds, and cropped/copy-rect image copies.
- [x] Integrated RSX store cards end-to-end: `g_vm_pages` epoch/card arrays defined in `runtime/spu/spu_channels.c` and `vm_card_mark*` stamping added on lifted PPU direct stores (`ppu_vm_fast.h`), HLE writes (`ppu_memory.h`, `ppu_loader.cpp`), SPU PUTs (`spu_dma.h`), OS->guest writes (`vm_watch_hooks.h`, `ppu_fs.cpp`), and the renderer write-back.
- [x] Wired the 160 MiB rpmalloc shader-compilation arena (`src/platform/nx_thread_alloc.cpp`), 3-image 720p `deko3D` swapchain (docked resize path kept), and persistent on-console DKSH cache (`sdmc:/switch/drakengard-nx/shader_cache/dk/shaders.pak` via `dk_store.c` + `rsxc_dk.c`, plus `shaders.pak` warmup check).
- [x] M3 verification `.nro`: `src/main.cpp` runs the M2 probes then `nx_run_m3_gpu_probe()` — real deko3D 1280x720 swapchain init, representative UE3 VS + MRT PS HLSL compiled through glslang/SPIRV-Cross -> `uam` DKSH, and a 22-method RSX command buffer exercising MRT, two-sided stencil, polygon offset/depth bias and depth bounds — then presents live frames until `+`.
- [x] Offline validation sweep `tools/validate_dod3_shaders.py` (DXBC -> D3DDisassemble -> HLSL 5.0 -> `drk_shader_pipe_host` glslang/SPIRV-Tools/SPIRV-Cross -> GLSL 4.60 -> `uam 1.1.0` -> Maxwell DKSH): **1,786/1,786 (100.00%)** pass — 191/191 vertex, 1,593/1,593 fragment, 2/2 override HLSL — **10.19 MiB** of DKSH in **49.4 s**.
- [x] Stability: reduced the per-thread shader-compile message buffer `t_sc_msg` from 8 KiB to 2 KiB in `rsxc_shadercache.inc` (included by two TUs), lowering `.tbss` from 21,640 B (21.13 KiB) to **9,352 B (9.13 KiB)**; removed duplicate `nx_addr_wait`/`nx_addr_wake_all` from the GPU glue.

### Build & ELF Audit
- `tools/build_nx.ps1`: **PASS** (exit 0) — `build/nx-release/drakengard_nx.nro`, **14,768,325 bytes (14,422.19 KiB / 14.08 MiB)**, `NRO0` magic VALID, SHA-256 `34D747864DD97CA2BD011918494E99EAEEF5C4CFB80E032CB1131276D3BC7640` (rev 2: first-frame present fix + on-screen diagnostics).
- Sections: `.text` 0xac18d8, `.rodata` 0x1dd800 (1.87 MiB), `.data` 0x2aad0 (170.7 KiB), `.tdata` 0x40, `.tbss` 0x2488 (9.13 KiB), `.bss` 0x3412ff8 (52.07 MiB).
- Veneer audit: `_start+0x8c: b 1fcc <__libnx_exception_entry>` — direct branch, 0 veneers.
- `tools/build_pc.ps1`: **PASS** (exit 0) — `simd_parity=x86_fma PASS`.
- Probe HLSL pair validated offline through the host mirror pipe + uam: VS 768 B DKSH, PS 1,024 B DKSH, both valid `DKSH` magic.
- `git status` / `.git/hooks/pre-commit`: clean (no game assets, lifted C++, `.dksh`/`.spv`/`.dxbc`, or build artifacts tracked).

### Exit Gate
- [x] **On-hardware first frame (probe)**: rev 4 `drakengard_nx.nro` (14,768,325 B, SHA-256 `7C51995E49FF720D838B8D7CD280DF241E4EB908842F86DEA8460D208862D3DF`) installed on the SD; hardware log 2026-12-28 19:40:41: `probe[m2_summary]: ALL PASS` (incl. `probe[neon_parity]: PASS`), `probe[deko3d_rsx_init]: PASS`, `probe[uam:ue3_test_vs/ps]: PASS` (768 B DKSH each), `probe[rsx_ue3_cmdbuf]: PASS`, `m2=PASS m3=PASS`, teal frame presented and `exiting M3 bring-up cleanly`. No crash dump.
- [ ] **Real-game frame (splash -> Title Screen)**: requires the decrypted US 1.01 `EBOOT_101.ELF` (26,872,424 B, SHA-256 starts `ed89e80f2336a948…`) in `game_files/`; then `python tools\lift_dod3.py` + `.\tools\build_nx.ps1 -Reconfigure`, install the resulting NRO (the `game/` disc tree is already on the SD) and verify on hardware.

### Hardware Test Log
- First run (14,747,845 B build): **black screen**. Root cause: the probe submitted only `CLEAR_SURFACE` mask 0xF3 (colour+depth+stencil); rsxcore records the depth/stencil clear, sees a clears-only batch with no display draw, sets `s_present_this_frame = 0` and never calls `swap_present()`. Fixed by clearing colour-only (`0xF0`) so the empty batch takes the "empty batches still present" path and `render_frame` clears the backbuffer to `s_d3d.clear_color`.
- Rev 2 (14,768,325 B) additionally presents a BLUE busy frame right after deko3D init (before on-console shader compilation), shows a TEAL (pass) / CRIMSON (fail) pulsing frame, and brings up a libnx text console with `[1/5]`..`[4/5]` stages plus an explicit applet-mode refusal / "M3 GPU probe FAILED" screen.
- Rev 3 run (19:37:37): present fix confirmed on hardware (blue BUSY frame, `present 301/601`), M3 all PASS; per-field parity diagnostics showed only `v4_bits_val` differing (simd `1,0,1,0` vs scalar `5,10,15,0`) — GCC 16.2 mis-folds the NEON `vaddvq_u32` form on constant input. Fixed in `v4.h` (explicit lane arithmetic) and the parity test now uses runtime mask values.
- Rev 4 run (19:40:41, installed over MTP and readback-verified): **all M2 + M3 probes PASS, teal frame, clean exit**. M3 hardware probe exit gate satisfied.

---

## M4: Input, Audio, Video, Saves (`gamedata/`) & Full In-Game Boot
**Status**: In progress. Title screen, movies, controls, sound and saving work on a console, and the first two missions have been played to the end (2026-12-30).

### Scope
- **`src/input/`**: Map `libnx` `PadState` (Pro Controller / Joy-Con) to `cellPad` DualShock 3 layout (including Sixaxis motion fallback if required by UE3/dod3).
- **`src/audio/`**: Bridge `cellAudio` / UE3 audio / `cellAdec` (AT3/MP3/PCM) to Switch `audren` (avoiding heavy SDL2 overhead where direct `audren` is cleaner).
- **FMV / Cutscenes**: Implement Bink (`.bik`) video/audio playback on Switch (leveraging `dod3-recomp`'s Bink/FFmpeg or lightweight Switch-compiled decoder path within RAM budget).
- **Saves & System**: Map `cellSaveData` / `cellGame` to SD `gamedata/` (strictly isolated from `.nro` updates); enforce 4-core Sphaira forwarder / title-takeover check and on-screen diagnostic error if launched in applet mode.

### Exit Gate
- Playable boot from Title Screen into New Game / Prologue gameplay with working controls, audio, cutscenes, and save/load round-trip in `gamedata/`.

---

## M5: Performance Profiling, UE3/Switch Memory Tuning & Stability
**Status**: In progress. Battles run at about 26 FPS on average on a stock-GPU handheld (2026-12-30); `PROJECT-LOG.md` has the measurements.

### Scope
- Profile CPU hotspots (PPU lifted hot functions, SPU jobs, UE3 render thread vs game thread across 3 vs 4 Cortex-A57 cores, `-mtp=tpidr_el0` on worker threads, LTO / PGO / native `decomp/` expansion).
- Tune Tegra X1 GPU performance (dynamic resolution / 720p render scale, shader pre-warming cache, `deko3D` descriptor/command-buffer ring sizing, texture pool / streaming budget within ~3.2 GiB usable RAM).
- Long-soak memory leak & stability testing across chapters, boss fights, and cutscene transitions.

### Exit Gate
- Stable, sustained playable frame pacing (targeting locked 30 FPS with optional headroom on OC / 4-core forwarder), zero OOM crashes across extended gameplay sessions, clean exit back to hbmenu/HOME.
