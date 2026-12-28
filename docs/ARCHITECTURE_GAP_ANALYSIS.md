# `drakengard-nx` — Deep Architectural Gap Analysis

**Date**: 2026-12-28 (Phase 1 Audit)  
**Target**: *Drakengard 3* (PS3, US 1.01 `BLUS31197` / `NPUB31251`, Unreal Engine 3) -> Nintendo Switch Homebrew (`.nro`, AArch64 Cortex-A57, native `deko3D` + `uam`).

### Audited Reference Snapshots (`refs/`, read-only)
| Reference Repo | Commit | Role |
|---|---|---|
| `refs/dod3-recomp` (`soyjxck/dod3-recomp`) | `54e130152937` | Upstream Drakengard 3 PC/console static recomp + hooks + shaders |
| `refs/dod3-recomp/ps3recomp` (`soyjxck/ps3recomp`) | `0afae3bc6f2b` | Upstream `ps3recomp` runtime & PPU/SPU lifter used by `dod3-recomp` |
| `refs/dod3-recomp/decomp` (`soyjxck/dod3-decomp`) | `078d17f2ecc9` | 799 hand-written native C++ PPU function bodies (`-DDOD3_DECOMP=ON`) |
| `refs/demons-souls-nx` (`liartes/demons-souls-nx`) | `d37b08f91d54` | Primary Switch `.nro` + `ps3recomp` + `deko3D` + `uam` + `rpmalloc` + HOS reference |
| `refs/mgr-nx-deko` (`tuancapoo/mgr-nx-deko`) | `d4bc16e72f77` | Windows CMake/PowerShell Switch build runner & `switch-devkitA64.cmake` reference |
| `refs/max_nx` (`NaGaa95/max_nx_v2.1.131`) | `2292d29f0881` | Secondary reference: `.nro` packaging, syscall pre-flight checks, SaltyNX telemetry |

---

## 1. `ps3recomp` Divergence Audit (`dod3-recomp` vs. `demons-souls-nx`)

### 1.1 Structural Comparison
Both reference ports sit on heavily diverged forks of `ps3recomp`:

| Dimension | `refs/dod3-recomp/ps3recomp` (`0afae3b`) | `refs/demons-souls-nx/third_party/ps3recomp` (`d37b08f`) |
|---|---|---|
| File count / overlap | **1,453 files** (831 unique, 613 modified, 9 identical) | **1,269 files** (647 unique) |
| Switch packaging model | Installed title / Atmosphere `exefs.nsp` override + static Mesa NVK (`libvulkan.a`) | Standard **`.nro`** launched via **4-core Sphaira forwarder** + native **`deko3D`** + **`uam`** |
| Real-hardware Switch status | Booted once (2026-12-09): title 27–30 FPS, **gameplay 10–15 FPS** (3 cores, 24–33 ms GPU @ 640x360 over NVK) | Tuned over 1,100+ hardware runs on stock clocks (1020/460/1600 MHz): CPU 211.7 -> 68.9 ms (-67%), GPU 35.3 -> 16.7 ms (-53%) |
| GPU abstraction | Monolithic API backends (`rsx_vulkan_engine.c`, `rsx_d3d12_engine.c`, `rsx_metal_backend.m`) | Portable HAL (`libs/video/gpu/gpu.h`, `gpu_cmd_ops.h`, `libs/video/rsxcore/*`, `rsx_out.c`) |
| Fibers (`cellFiber`) | Full AArch64 context switch (`runtime/platform/switch/switch_fiber.S`, `host_fiber_aarch64.c`) | Stubbed (`ENOSYS` in `src/hos/hos_compat.c`) |

### 1.2 Architectural Decision: Recommended Base Strategy
- **Anchor CPU/HLE/SPU runtime on `dod3-recomp/ps3recomp`**: Preserves 100% ABI compatibility with *Drakengard 3*'s 30,134 lifted PPU functions, `dod3-decomp` (799 native bodies), MultiStream SPU hooks, `cellFiber`, `edgezlib`, `archive_native`, and `mods.cpp`.
- **Port forward `demons-souls-nx`'s Switch `.nro` platform layer + HOS runtime optimizations + `libs/video/{gpu,rsxcore}` + `src/gpu/` (`deko3D` + patched `uam 1.1.0` + `rpmalloc`)** onto that base.

### 1.3 Mandatory Switch Patches to Port Forward onto `dod3-recomp`'s `ps3recomp`

1. **4 GiB Guest Virtual Memory for `.nro` (`nx_guest.c`) + Store Cards (`vm_cards.h`)**:
   - `dod3`'s `runtime/platform/switch/switch_host.c` uses `svcMapPhysicalMemory` (which **fails in `.nro` / `hbloader`** because `hbloader` lacks NPDM `system_resource_size`) and defaults to `PS3_SWITCH_FAULTS=0` (explicit commits via `g_ps3_switch_vm_map`, disabling texture write-watch and slowing every lifted load/store).
   - **Port from `demons-souls-nx`**: `src/platform/nx_guest.c` uses **`svcMapProcessCodeMemory` (`0x77`) + `svcSetProcessMemoryPermission` (`0x73`)** into a 4 GiB-aligned ASLR window pinned with `virtmemAddReservation()`, committing 1 MiB pieces paired into **2 MiB-aligned huge pages (`DESNX_BIGPAGES=1`)** to cut Cortex-A57 L2 TLB misses. Combine with `PPU_VM_DIRECT` + `PS3_LIFT_VM_CONST` (`visibility("hidden") uint8_t* const vm_base`) and `include/ps3emu/vm_cards.h` (`g_vm_pages` 1-byte/4 KiB store-card dirty tracking instead of 4 KiB `mprotect` traps).
2. **CRITICAL BUG FIX — >128 MiB Exception Handler Linker Veneer (`switch_fault.S`)**:
   - `dod3-recomp/ps3recomp/runtime/platform/switch/switch_fault.S:27` places `__libnx_exception_entry` in `.section .text.__libnx_exception_entry`. Because Drakengard 3's lifted `.text` exceeds **128 MiB** (ARM64 `B` branch range), the linker inserts a **veneer between `crt0` and `__libnx_exception_entry` that clobbers `x16`** on every handled data abort!
   - **Fix from `demons-souls-nx` (`src/platform/nx_guest_fault.s:23`)**: Place `__libnx_exception_entry` in **`.section .text.unlikely.nx_exception_entry, "ax", %progbits`** (placed adjacent to `crt0` by `switch.ld`) and keep `dod3`'s per-thread fault-stack adjustment (`sub x2, x2, #0x100`) so concurrent faults never collide on a single global fault stack. Add a build-time check (like `demons-souls-nx/tools/check_nro.py`) asserting zero veneers on `__libnx_exception_entry`.
3. **CRITICAL BUG FIX — newlib `PTHREAD_CREATE_DETACHED == 0` Double-Join Bug (`switch_thread.c`)**:
   - In devkitPro newlib, `PTHREAD_CREATE_DETACHED` equals `0`, and `pthread_attr_init()` zeroes the attribute struct! `dod3`'s `switch_thread.c:160-167` does **not** wrap `pthread_attr_init`, causing joinable threads created with default-initialized attributes to be mistakenly marked `detached = 1` and reaped out from under `pthread_join`.
   - **Fix from `demons-souls-nx` (`src/platform/nx_game_threads.c:348`)**: Link with `--wrap=pthread_attr_init` forcing `PTHREAD_CREATE_JOINABLE`, plus background detached-thread reaping (`__syscall_thread_detach`).
4. **Horizon Kernel-Native Synchronization & Sleep (`nx_sync.c`, `sys_event.c`, `sys_timer.c`)**:
   - `dod3` uses pthread-emulated `SRWLOCK`/`CONDITION_VARIABLE`/`CRITICAL_SECTION` in `win32_compat.h` and spin/yield loops in `sys_timer.c` (which wasted ~20% of a core via 34k yields/s on Horizon).
   - **Port from `demons-souls-nx`**:
     - `nx_sync.c` / `nx_sync.h`: Horizon kernel `Mutex`, `CondVar`, `RMutex` directly backing `SRWLOCK`/`CV`/`CS`.
     - `sys_event.c` (`EVQ_ADDR_WAIT`) & `plat_posix.c` (`PLAT_EVENT_ARB`): `svcWaitForAddress` / `svcSignalToAddress` (eliminates wake-then-contend stalls, saving ~9 ms/frame in `demons-souls-nx`).
     - `sys_timer.c`: short-circuit spin loops via `USLEEP_NX_MIN=20 us` / `USLEEP_NX_IDLE=30 us` (`svcSleepThread` is ~15 us accurate on Horizon).
5. **Horizon Scheduler Priority-59 Rule & 4-Core Thread Placement (`nx_place.c`)**:
   - On Horizon, priorities 28–58 are **strict preemptive FIFO** (no time-slicing); **only priority 59 is round-robin time-sliced (10 ms quanta)**. `dod3`'s `switch_thread.c` leaves all threads at libnx default priority `0x2C` (44, FIFO!) across cores 0–2.
   - **Port from `demons-souls-nx`**: Place general threads at priority `59`, critical-path frame/RSX threads at `58`, audio at `40`, and exploit a **4-core Sphaira forwarder (`cores 0xF`)** to pin heavy game/RSX threads to cores `0–2` (`@7`) while allowing MultiStream audio / background shader prep to use core `3` (`@15`).
6. **`rpmalloc` Per-Thread Allocator (`third_party/rpmalloc/`, `nx_thread_alloc.cpp`)**:
   - Multi-threaded on-console shader compilation (`glslang` + `SPIRV-Cross` + `uam`) contends severely on newlib's global malloc lock. `demons-souls-nx`'s 160 MiB `rpmalloc` zone sped up compiling 75 shaders **9.2x (98.9 s -> 10.7 s)**.
7. **AArch64 Codegen, TLS & SPU Optimizations**:
   - Port `nx_thread_pointer_set()` (`TPIDR_EL0`) + `-mtp=tpidr_el0` on lifted PPU/SPU + `runtime/spu/*.c` units (replaces `__aarch64_read_tp` calls with single `mrs`).
   - Port `DESNX_HIDDEN` (`#pragma GCC visibility push(hidden)`), `-fPIE -fno-math-errno -fno-trapping-math`, `-mpc-relative-literal-loads` on SPU chunks, `SPU_LS_TYPED=1`, and offline PPU/SPU lifter passes (`ppu_locals.py`, `ppu_flow.py`, `spu_dead.py` — **avoid** `DESNX_SPU_LOCALS` which regressed Cortex-A57 from 98.5 -> 146.9 ms/frame due to 128 SPU regs spilling on 32 NEON regs).
   - Keep `dod3`'s `--wrap=chmod`/`--wrap=fchmod` (prevents `std::filesystem::copy_file` `ENOSYS` failures on SD) and `--wrap=svcBreak` + `demons-souls-nx`'s lock-free `nx_crash.c` + `--wrap=setvbuf` (prevents newlib `_IONBF` concurrent log corruption).
   - **Note on `FCVTXN` (`spu_helpers.h:1003`)**: `vcvtx_f32_f64` works on real Cortex-A57 Switch hardware, but crashes Ryujinx; keep an optional `DRK_SWITCH_EMULATOR` toggle mapping to scalar fallback when smoke-testing in an emulator.
   - **2–4 MiB Pooled Stacks (`__wrap_virtmemFindStack`)**: Keep SPU/worker stacks at **2–4 MiB** (not `dod3`'s default 512 KiB) because Bink's SPU decoder overruns 1 MiB stacks (`demons-souls-nx/src/platform/nx_game_main.c:97`).

---

## 2. Native `decomp/` Integration Audit (`-DDOD3_DECOMP=ON`)

`refs/dod3-recomp/decomp` (`soyjxck/dod3-decomp`, `078d17f`) contains **921 files (97,029 lines)**:
- `decomp/src/fn/`: **778 `.cpp` files** (**805 `D3FN` functions**: 799 `done`, 6 `wip` excluded).
- `decomp/src/d3/`: **97 shared headers** (game structures, math, collision, particles, shader patching).
- `decomp/src/simde/`: **24 vendored SIMDe 0.8.2 headers** (`sse`..`avx2` + `fma`).
- Requires **EBOOT 1.01** (`DOD3_EBOOT=101`) and `decomp/tools/gen.py --no-check` (sets `DOD3_DECOMP_CHECK=OFF` for consoles).

### 2.1 Portability Scan Results (876 C/C++ files excl. `src/simde`)
- **Zero unguarded x86 headers**, **zero inline assembly**, **zero Windows API calls in `src/`** (3 Windows hits are strictly in offline `tools/replay/replay.cpp`), **zero VLAs/`alloca`**, **zero misaligned raw pointer casts** (guest loads go through `M::rN`/`wN` + `__builtin_bswap*`).
- **405 GNU/Clang builtins** (`__builtin_expect`, `__builtin_fmaf`, `__builtin_sqrtf`, `__builtin_shufflevector`) — all supported by our installed **devkitA64 GCC 16.2.0**.

### 2.2 CRITICAL Switch Blockers in `decomp/` (Must Fix Before M2)

1. **200 KiB Per-Thread `.tbss` Explosion (FATAL on libnx!)**:
   - `decomp/src/d3/pixel_program.h:103`: `static thread_local uint8_t in[0x10000], out[0x10000];` (**128 KiB**)
   - `decomp/src/d3/pixel_program_check.h:22`: `static thread_local uint8_t want[0x10000];` (**64 KiB**)
   - `dod3-recomp/src/cpu/decomp.cpp:588`: `static thread_local int depth[2048];` (**8 KiB**)
   - **Why fatal**: libnx carves TLS directly out of each thread's stack buffer! Any thread with a <=128 KiB stack (libnx internal threads, telemetry/log threads) will immediately overflow/crash, and every 512 KiB–2 MiB thread wastes 200 KiB of RAM.
   - **Fix**: Convert all three static `thread_local` buffers to lazy heap pointers (`thread_local uint8_t*`) allocated only if diagnostic check/timing modes are active -> shrinks `.tbss` from ~200 KiB to **<256 bytes**.
2. **Dead `MemOverlay` Template Instantiations Bloat `.text`**:
   - Even when `DOD3_DECOMP_CHECK=OFF`, all 778 `src/fn/*.cpp` files explicitly instantiate `d3_<name><MemOverlay>(ppu_context*)` and `hooks.cpp` references them in `g_decomp_fns[]`, defeating `-Wl,--gc-sections`.
   - **Fix**: Guard `MemOverlay` explicit instantiations and `hooks.cpp` table entries behind `#if DOD3_DECOMP_CHECK` -> cuts `decomp/` `.text` footprint and Cortex-A57 I-cache/TLB pressure nearly in half.
3. **Missing `-fno-math-errno` and `-g0` on ARM64**:
   - `dod3-recomp/CMakeLists.txt:1500-1510` omits `-fno-math-errno` on ARM64 (only sets `-ffp-contract=off`), causing `sqrtf`/`fmaf` in `v4.h`, `vec3_exact.h`, `body_boxes.h`, and `shadow_fit.h` to emit `libm` errno branches instead of single `fsqrt` instructions; and omits `-g0` on `DOD3_DECOMP_SOURCES` (risking huge GCC link/RAM usage).

### 2.3 SIMD Architecture Gaps on Cortex-A57 (Where `decomp/` Silently Drops to Scalar)

| Tier | Scope | Behavior on AArch64 Today | Action Required for Switch |
|---|---|---|---|
| **Tier 1: `D3_AVX2` via SIMDe** | **16 files** (10 headers incl. `body_boxes.h`, `kdop*.h`, `octree*.h`, `shadow_fit.h`, `vec3_exact.h`; 6 collision/skinning `.cpp`s) | Active on `__aarch64__` via `src/d3/simd.h` (SIMDe 0.8.2 + custom single-rounding NEON `vfmaq_f32`/`vfmaq_f64` FMA overrides). | Compiles under GCC 16.2; profile emulated 256-bit `_mm256_*` register spills on Cortex-A57 in M5 (32 NEON regs) and replace hottest loops with native 128-bit NEON if needed. |
| **Tier 2: x86-Only Guards (Silent Scalar Fallback!)** | **15 files** NOT including `d3/simd.h` | **Silently drop to scalar C++** because they check `__FMA__`, `__SSE2__`, `__SSSE3__`, or `__x86_64__` only! | **High-ROI NEON ports:**<br>1. `src/d3/v4.h` (**37 callers!**): add `#elif defined(__aarch64__)` for `v4_madd` (`vfmaq_f32`), `v4_madd2` (`vfmaq_f64`), `v4_sqrt` (`vsqrtq_f32`), `v4_bits` (NEON movemask).<br>2. `src/d3/particle.h` (**16 callers!** + `mesh_emitter.h`, `007079E0`, `00725AB8`, `00726540`, `0079C860`): add `D3P_NEON` (`float32x4_t`, `vrev32q_u8`, `vfmaq_f32`, `vbslq_f32`).<br>3. `src/d3/pixel_program.h:146`: replace `__SSSE3__` shuffle with single-instruction `vrev32q_u16`.<br>4. `src/d3/kconvex.h`, `body_boxes.h:139`, `00630CC0`: NEON `vminq_f32`/`vmaxq_f32`.<br>5. `src/d3/util_counter.h:14`: enable `v4_bits` path on `__aarch64__`.<br>6. `src/d3/canvas.h`: optional ARMv8 `+crypto` `vmull_p64` for `appMemCrc` (portable lookup table works now). |
| **Tier 3: `V8` GNU Vectors** | `light_env.h`, `shadow_fit.h`, `007684F0_ShadowView.cpp` | `float __attribute__((vector_size(32)))` + `__builtin_shufflevector` compile cleanly on GCC 16.2 (split to 2x NEON regs). | Verify zero ABI/perf regressions in M2/M5. |

---

## 3. RSX -> `deko3D` & Shader Pipeline Audit (UE3 on PS3 vs. `demons-souls-nx`)

### 3.1 *Drakengard 3* (UE3) Shader & RSX Profile
- **Shader count**: **191 vertex programs** + **1,593 fragment programs** = **1,784 programs** across **2,012–2,130 pipelines** (`refs/dod3-recomp/shaders/known_pipelines.inc`).
- **UE3 runtime shader patching**: UE3 executes an SPU `ShaderPatching` job ~200x/frame to LZF-decompress & patch fragment programs into an RSX ring buffer (`rsx_fp_program_known()` avoids redundant decompilation).
- **Title-specific GCM/RSX quirks** (`refs/dod3-recomp/src/main.cpp`):
  - `ppu_hle_inject_base = 0x8F000000u` (UE3 maps 10 MiB of main memory at default `0x20000000`).
  - `GCM_SUBCH1_2D=1` (NV0039 memory-to-memory copy on subchannel 1 for ZPASS occlusion query readback).
  - `RSX_FP_SAT_ALPHA=1a9b74dc1afc2a84` (clamps RT0 alpha on point-light shaft mask).
  - `RSX_SCALE_MIN=200` (protects UE3's 256x16 color-grading LUT from resolution scaling).
  - `shaders/override/a3e8d0b0476b7c09.hlsl` (`UberPostProcessEffect` — optional on SDR <=720p Switch since `hi = k > 1.01` is false at 720p).

### 3.2 `demons-souls-nx` `deko3D` + `uam` Pipeline Strengths to Retain
- **`gpu_dk.c` (4,159 lines)**: Single `DkDevice` (D3D12 depth `[0,1]` / upper-left conventions), 3-image `DkSwapchain`, first-fit `DkMemBlock` allocators, `--wrap=nvGpuChannelKickoff` / `nvGpuChannelAppendEntry` (splits command lists every 512 entries + retries `LibnxNvidiaError_Timeout` for 5s to prevent `svcBreak`), `nx_system_room()` pre-allocation OOM guard, zero-clearing new RT/DS targets (prevents Maxwell framebuffer compression garbage), and 1M image descriptors.
- **On-console shader compiler (`gpu_dk_sc.cpp` + `third_party/uam/`)**: `HLSL -> SPIR-V (glslang + SPIRV-Tools + E1..E5 edits) -> GLSL 4.60 (SPIRV-Cross) -> DKSH (uam 1.1.0 with 10 mandatory patches, incl. Patch 6 deterministic sched `0x7e0`, Patch 7 disable broken Maxwell dual-issue, Patch 8 stall 2 before BB, Patch 9 `SetMulZeroWins` for RSX `0*x=0`, Patch 10 thread-safe + `rpmalloc` + `CompileBest()`)`.
- **`rsxc_dk.c` vertex fetch rewrites**: Used-only `vf_fetch`, 512-byte vertex descriptors in UBO `b3`, exact integer `vf_udiv()` (works around `uam`'s imprecise float-reciprocal `udiv`/`umod` that breaks RSX frequency dividers), and single-file persistent `shader_cache/dk/shaders.pak` (`dk_store.c`) + async `dka_worker`.

### 3.3 Gap Matrix: UE3 / *Drakengard 3* RSX Features Missing in `demons-souls-nx` (`rsxcore` + `gpu_dk`)

| Priority | RSX / UE3 Feature | Gap in `demons-souls-nx` (`rsxcore` + `gpu_dk.c`) | Required Porting Work (M3) |
|---|---|---|---|
| **P0 Blocker** | **Two-sided stencil test, ops, masks & ref** | `gpu_dk.c:1658-1670` already implements full deko3D stencil, **but `rsxc_pipeline.inc:7-84` never populates `pd->stencil_*`** and `rsxc_record2.inc:715` drops stencil ops/masks/ref! Breaks UE3 foggy-stage character shadows & light volumes. | Capture full front/back stencil state + masks + ref in `D3D12DrawRecord`, hash into PSO key, populate `gpu_pipeline_desc`, call `gpu_cmd_set_stencil_ref`. |
| **P0 Blocker** | **NV0039 on subchannel 1 + synchronous occlusion queries** | `desnx` `cellGcmSys.c:1322` has no NV0039 (`/* not implemented yet */`), and `rsxc_zpass.inc` resolves ZPASS queries 1 frame late. UE3 copies reports via `cellGcmSetTransferReportData` (NV0039) + semaphore wait -> causes vanishing/flickering meshes. | Port `nv0039_copy()` / `nv0039_report_bytes()` from `dod3` `cellGcmSys.c` and add synchronous query fence/drain before semaphore release using `gpu_dk.c`'s `DkCounter_SamplesPassed`. |
| **P0 High** | **Per-MRT blend enable (`0x036C`) & color write mask (`0x0370`)** | `gpu.h:580` has only one shared `gpu_blend_state` across all 4 RTs. UE3's 4-target deferred/MRT passes require per-target masks/blends. | Extend `gpu_pipeline_desc` to 4-element mask/blend arrays and wire to deko3D's native `dkColorStateSetBlendEnable(t)` / `dkColorWriteStateSetMask(t)`. |
| **P0 High** | **Cropped depth snapshots (`eng_zdepth_snapshot`)** | UE3 renders 512x512 character shadow maps into the top-left of a larger depth buffer; without cropping to sampler `tw x th`, **no character casts a shadow**. | Port cropped depth copy (`cw = min(z->w, tw)`, `ch = min(z->h, th)`) + RGBA8 depth readback into `rsxc_targets.inc` / `gpu_dk_cmd_copy_texture`. |
| **P0 High** | **Polygon offset / depth bias (`NV4097` `0x0A60-0x0A7C`)** | Missing in `rsxcore` & `gpu_dk.c` -> causes shadow acne & decal z-fighting in UE3. | Wire `M_POLY_OFFSET_*` through `rsxcore` -> `gpu_cmd_ops` -> `dkCmdBufSetDepthBias()` + `rast.depthBiasEnable`. |
| **P0 High** | **Depth-bounds test (`NV4097` `0x0380-0x0388`)** | Missing in `rsxcore` & `gpu_dk.c`; UE3 light volumes use it. | Port `dod3`'s `rsx_fp_apply_depth_bounds()` shader-emulation path (binds `fp_dbounds` + float depth snapshot). |
| **P0 High** | **FP/VP decompiler & texture layout upgrades** | `desnx` lacks `rsx_fp_set_texel_ops` (sRGB gamma + `UNSIGNED_REMAP_BIASED` normal-map expansion), `rsx_fp_set_saturate_alpha`, `rsx_fp_program_known`, `rsx_texture_layout.c` `X16`/`Y16_X16`/crossbar fixes, `rsx_vp_set_branch_bits`, `rsx_vp_apply_user_clip`, `rsx_vertex_freq_plain` (`freq==1 && modulo` tracer ribbons), and non-triangle PSO topologies. | Merge `dod3`'s FP/VP decompiler & texture layout upgrades into `rsxcore` while preserving `desnx`'s `vf_fetch`/`b3`/`vf_udiv` and `dk_lean_ps`. |
| **P1 High** | **UE3 Shader Precompiler & `shaders.pak` Sizing** | `dk_shader_list.c` is hardcoded to scan Demon's Souls `.shaderbnd` files. UE3 stores shaders compressed inside `.XXX`/`.UPK` packages (and LZF-patched at runtime). | Replace scanner with UE3 shader recipe/extractor feeding `dk_store.c` (`shaders.pak`). **Pre-validate all 1,784 DOD3 HLSL shaders offline** through `glslang -> SPIRV-Cross -> uam` on PC before M3 hardware testing; verify `CODE_SIZE` (16 MiB -> bump to 24–32 MiB if needed). |
| **P1 Perf** | **Heat-haze RT self-read snapshots (~95x/frame)** | `rsxc_frame.inc:569` copies the whole RT (`off_rt_snapshot`), which can stall Tegra X1 UMA bandwidth at 95x/frame. | Benchmark full-RT copy vs porting `dod3`'s dirty-region/copy-draw snapshot optimization. |
| **P2 Medium** | **3D Volume textures (`GPU_DIM_3D`)** | `gpu.h` omits `GPU_DIM_3D`; deko3D supports `DkImageType_3D` natively. | Add `GPU_DIM_3D` + 3D Morton/VTC deswizzle if triggered by UE3 passes. |

---

## 4. Switch Hardware Constraints & Subsystem Audit

### 4.1 Memory Budget (~3.2 GiB Usable; Applet Mode Impossible)
- **Launch Mode**: Standard `.nro` launched via **Title Takeover or 4-Core Sphaira Forwarder** (`appletGetAppletType() == AppletType_Application`, ~3,285 MiB usable RAM). Applet mode (~440 MiB) is **strictly unsupported** and must display a clean on-screen error (`nx_screen.c` / `max_nx`'s `fatal_error()`).
- **Estimated *Drakengard 3* Switch RAM Budget**:
  - Stripped AArch64 `.nro` code image: **~220–300 MiB** (30,134 PPU funcs; must apply `ppu_locals.py`, `ppu_flow.py`, strip `MemOverlay`, `-g0`)
  - Committed guest RAM (incl. 256 MiB RSX local): **~750–900 MiB** (measured 700–800 MiB on `dod3` `hosttest`)
  - `deko3D` GPU/image/upload/code/descriptor pools (`IMAGE_DESCS` 32 MiB, `CODE_SIZE` 16–32 MiB): **~400–600 MiB**
  - Host thread stacks (~36 threads x 2–4 MiB): **~90–144 MiB**
  - `shaders.pak` RAM index + `rpmalloc` shader compile arena (160 MiB during warmup, releasable): **~80–160 MiB**
  - `/dev_hdd1` cache: **0 MiB** (thanks to `dod3`'s `fs_get_free_size` hook telling UE3 `/dev_hdd1` is full — saves 512 MiB vs `demons-souls-nx`!)
  - **Total steady-state**: **~1.6–2.1 GiB** (~1.1–1.6 GiB headroom on 3.2 GiB budget).
- **CRITICAL CAUTION on `nx_image.c` 2 MiB NRO Self-Relocation**: `demons-souls-nx`'s `nx_image.c` duplicates its ~160 MiB NRO in heap RAM to gain 2 MiB TLB pages. If *Drakengard 3*'s NRO is 250–300 MiB, doubling it consumes **500–600 MiB** of physical RAM. Keep `nx_image.c` **opt-in / gated on measured NRO size and RAM headroom**!

### 4.2 FAT32 4 GiB File-Size Limit & SD Card I/O Footprint
- **Audited against actual US Disc Dump (`BLUS31197` v01.00)**:
  - **8,796 files**, **14.51 GiB total** (~16 GiB with 1.01 update; ~31 GiB with all 20 DLCs).
  - **Largest single file**: `M0010_E0010.BIK` (**483.82 MiB**), followed by `TEXTURES.TFC` (**439.43 MiB**), `M5040_E0900.BIK` (**408.69 MiB**), `CHARTEXTURES.TFC` (**347.28 MiB**).
  - **Zero FAT32 4 GiB violations** — every asset fits comfortably on FAT32 SD cards!
- **SD I/O & Virtual Install Mitigations**:
  - Port `dod3`'s `serve_install` (`src/kernel/mods.cpp`, `ps3_vfs_title_hook` + `cellGame_set_host_path_hook`) so UE3's 5 GiB `/dev_hdd0/game/BLES00000DATA` install redirects directly to `game/disc/` without copying 5 GiB or needing FAT32-unsupported symlinks.
  - Port `dod3`'s `fs_get_free_size` (`/dev_hdd1` = 0 free blocks) so UE3 never builds a slow SD disc cache.
  - Port `demons-souls-nx`'s **async ring-buffered `nx_log.c`** (1 MiB RAM ring flushed 4x/sec on a background thread) to avoid 5–13 ms synchronous SD stalls on the render thread.
  - Port `dod3`'s `edgezlib.cpp` (native zlib inflate for SPURS) and `archive_native.cpp` (`FArchiveAsync::Serialize`) to eliminate SPU decompression bottlenecks during UE3 streaming.

### 4.3 Audio, Video (Bink), Input & Clocks
- **Audio (No FFmpeg/AT3/Wwise needed!)**:
  - *Drakengard 3* uses **Sony MultiStream on SPU** + MP3 (`flashMP3.pic`) — zero `cellAdec`/`cellAtrac`/`cellVdec`/`cellSail`.
  - Port `dod3`'s clean-room native MP3 decoder (`src/apu/mp3dec.c`, `mp3_native.c`, `mp3_standin.h`) and native MultiStream DSP hooks (`src/apu/msdsp_hooks.c` — **verify GCC AArch64 enables the RTZ fast path, not just `#if defined(__clang__)`!**).
  - Use **libnx `audout` directly** (no SDL2/SDL3 library needed) following `demons-souls-nx/src/platform/nx_sdl3.c` — **including `armDCacheFlush()`** before `audoutAppendAudioOutBuffer()` (missing in `dod3`'s `switch_io.c`!).
  - **CPU budget note**: MultiStream's SPU mixer took nearly 1 full Cortex-A57 core in `dod3`'s 3-core Switch test; offloading it to **Core 3** via 4-core Sphaira forwarder (`nx_place.c`) directly recovers ~1 core for UE3 game/render threads.
- **Video (Bink `.bik`)**:
  - Decoded inside UE3's statically linked PS3 Bink SDK (lifted PPU/SPU) — no external video library required, but requires **>=2–4 MiB SPU stacks** and early Cortex-A57 frame-pacing profiling.
- **Input & Telemetry**:
  - Adopt `demons-souls-nx/src/platform/nx_sdl3.c`'s multi-controller merge (Handheld + No1..No8) and `100 ms` tap-hold ring sampling, plus `dod3`'s `prompts.cpp` Switch button icon overrides.
  - Combine `demons-souls-nx/src/platform/nx_salty.c` (retry on `0x10801`, resolution handshake) with `max_nx/source/saltynx.cpp` (`SaltySD`+`InjectServ` fallback, background 50 ms UEvent thread, `--wrap=__libnx_exit`, `check_syscalls()` pre-flight).
- **Handheld Clocks (Official APM Boost-RAM)**:
  - Use `apmSetPerformanceConfiguration(ApmPerformanceMode_Normal, 0x92220007)` (CPU 1020 MHz, GPU 460.8 MHz, **RAM 1600 MHz**) instead of `dod3`'s `0x92220008` (RAM 1331.2 MHz) for **+20% Switch UMA memory bandwidth** with zero overclocking required.

---

## 5. Top 5 Technical Risks Ranked by Impact

1. **RSX -> `deko3D` UE3 Feature Gaps & Shader Translation Coverage (`M3`)**: `demons-souls-nx`'s `rsxcore` is missing two-sided stencil wiring, `NV0039` subchannel 1 + synchronous occlusion query readback, per-MRT masks/blends, cropped depth snapshots, polygon offset, depth-bounds test, and `dod3`'s FP/VP decompiler upgrades; plus all ~1,784 UE3 shaders must survive `glslang -> SPIRV-Cross -> uam 1.1.0` without codegen regressions or register spills.
2. **Switch AArch64 Stability Traps in `dod3`'s Current Runtime & `decomp/` (`M1`–`M2`)**: Three verified crash-inducing bugs must be fixed upfront: (a) 200 KiB per-thread `.tbss` overflow in `decomp/` (`pixel_program*.h`, `decomp.cpp`), (b) >128 MiB linker veneer `x16` clobber in `switch_fault.S`, and (c) newlib `PTHREAD_CREATE_DETACHED == 0` double-join race in `switch_thread.c`.
3. **Cortex-A57 CPU Bottleneck & MultiStream SPU Contention (`M4`–`M5`)**: `dod3`'s initial 3-core Switch test hit only 10–15 FPS in gameplay with MultiStream consuming ~1 full core. Reaching locked 30 FPS on stock Switch clocks requires combining 4-core Sphaira thread placement, Horizon kernel-native `nx_sync`/`EVQ_ADDR_WAIT`/`USLEEP_NX_MIN`, priority-59 scheduling, `-mtp=tpidr_el0` + `PPU_VM_DIRECT`, `decomp/` AArch64 NEON ports (`v4.h` + `particle.h`), and PGO.
4. **3.2 GiB Unified RAM Ceiling vs. Large `.nro` Footprint (`M2`–`M5`)**: With 30,134 lifted PPU functions, the stripped `.nro` could reach 220–300 MiB (doubling to 500–600 MiB if `nx_image.c` 2 MiB self-relocation is enabled blindly), competing with ~800 MiB guest RAM + ~500 MiB `deko3D` pools + `shaders.pak` + 160 MiB `rpmalloc` zone. Stripping dead `MemOverlay` instantiations, keeping `/dev_hdd1` cache at 0 MiB, and measuring exact `.nro` size early are critical.
5. **Tegra X1 UMA Bandwidth & Heat-Haze RT Self-Reads (`M3`–`M5`)**: *Drakengard 3* reads back its active scene render target ~95 times/frame for heat-haze distortion. Whole-target `dkCmdBufCopyImage` at 95x/frame will saturate Switch's memory bus; enabling official 1600 MHz RAM mode (`0x92220007`), 3-image swapchain, and dirty-region snapshot optimization (plus 720p/dynamic scale) will be essential for GPU frame time <= 33 ms.
