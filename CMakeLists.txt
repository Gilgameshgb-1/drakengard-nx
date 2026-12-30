cmake_minimum_required(VERSION 3.24)

project(drakengard-nx
    VERSION 0.3.0
    LANGUAGES C CXX ASM
    DESCRIPTION "Drakengard 3 (PS3) static recompilation port to Nintendo Switch (deko3D)"
)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Python3 COMPONENTS Interpreter REQUIRED)

option(DOD3_DECOMP "Compile dod3-decomp native C++ bodies" ON)
set(DRK_LIFTED_DIR "${CMAKE_SOURCE_DIR}/build/lifted" CACHE PATH
    "Directory populated by tools/lift_dod3.py (gitignored)")

# =============================================================================
# Target: Nintendo Switch (.elf -> .nacp -> .nro)
# =============================================================================
if(NINTENDO_SWITCH)
    message(STATUS "Configuring drakengard-nx for Nintendo Switch (DEVKITPRO=${DEVKITPRO})")

    find_library(NX_LIBNX nx REQUIRED)
    find_library(NX_DEKO3D deko3d REQUIRED)
    find_path(NX_DEKO3D_INCLUDE deko3d.h REQUIRED)
    find_package(ZLIB REQUIRED)

    if(NOT NX_NACPTOOL_EXE)
        message(FATAL_ERROR "nacptool not found in ${DEVKITPRO}/tools/bin (install switch-tools)")
    endif()
    if(NOT NX_ELF2NRO_EXE)
        message(FATAL_ERROR "elf2nro not found in ${DEVKITPRO}/tools/bin (install switch-tools)")
    endif()
    if(NOT NX_UAM_EXE)
        message(FATAL_ERROR "uam not found in ${DEVKITPRO}/tools/bin (install switch-tools / uam)")
    endif()

    # -------------------------------------------------------------------------
    # 0. Conditional Lifted Game Sources vs M2 Synthetic Bring-Up Stubs
    # -------------------------------------------------------------------------
    set(_SYNTH_DIR "${CMAKE_BINARY_DIR}/gen/synth_lifted")
    set(_DECOMP_DONE_CMAKE "${CMAKE_BINARY_DIR}/gen/decomp_done.cmake")

    # Always generate the filtered list of state=done dod3-decomp files (excludes wip files),
    # and generate synthetic lifted stubs when build/lifted/ is absent.
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" -X utf8
            "${CMAKE_SOURCE_DIR}/tools/gen_synth_lifted.py"
            --out "${_SYNTH_DIR}"
            --cmake-list "${_DECOMP_DONE_CMAKE}"
        RESULT_VARIABLE _SYNTH_RC
    )
    if(NOT _SYNTH_RC EQUAL 0)
        message(FATAL_ERROR "tools/gen_synth_lifted.py failed (${_SYNTH_RC})")
    endif()
    include("${_DECOMP_DONE_CMAKE}")

    if(EXISTS "${DRK_LIFTED_DIR}/ppu_hooked/ppu_recomp.h" AND EXISTS "${DRK_LIFTED_DIR}/decomp_gen/hooks.cpp")
        set(DRK_HAVE_LIFTED ON)
        set(DRK_RECOMP_INC "${DRK_LIFTED_DIR}/ppu_hooked")
        file(GLOB DRK_LIFTED_SOURCES CONFIGURE_DEPENDS "${DRK_LIFTED_DIR}/ppu_hooked/ppu_recomp_*.cpp")
        set(DRK_DECOMP_HOOKS_SRC "${DRK_LIFTED_DIR}/decomp_gen/hooks.cpp")
        list(LENGTH DRK_LIFTED_SOURCES _LIFTED_COUNT)
        message(STATUS "Lifted PPU mode: REAL US 1.01 (${_LIFTED_COUNT} chunks from ${DRK_LIFTED_DIR})")
    else()
        set(DRK_HAVE_LIFTED OFF)
        set(DRK_RECOMP_INC "${_SYNTH_DIR}")
        set(DRK_LIFTED_SOURCES "${_SYNTH_DIR}/synth_lifted.cpp")
        set(DRK_DECOMP_HOOKS_SRC "${_SYNTH_DIR}/hooks.cpp")
        message(STATUS "Lifted PPU mode: SYNTHETIC M2 BRING-UP (run 'python tools/lift_dod3.py' once 1.01 EBOOT.elf is in game_files/)")
    endif()

    # -------------------------------------------------------------------------
    # 1. Vendored rpmalloc (lock-free per-thread allocator for Switch)
    # -------------------------------------------------------------------------
    add_library(drk_rpmalloc STATIC
        third_party/rpmalloc/rpmalloc.c
    )
    target_include_directories(drk_rpmalloc PUBLIC
        ${CMAKE_SOURCE_DIR}/third_party/rpmalloc
    )
    target_include_directories(drk_rpmalloc BEFORE PRIVATE
        ${CMAKE_SOURCE_DIR}/third_party/rpmalloc/switch
    )
    target_compile_definitions(drk_rpmalloc PRIVATE
        RPMALLOC_CONFIGURABLE=1
        ENABLE_OVERRIDE=0
        ENABLE_PRELOAD=0
        sysconf=nx_rpmalloc_sysconf
    )
    target_compile_options(drk_rpmalloc PRIVATE
        -O2 -Wno-unused-function -Wno-unused-parameter
    )

    # -------------------------------------------------------------------------
    # 2. Switch-patched ps3recomp runtime + on-console shader compiler stack
    #    (M3: real deko3D RSX backend + glslang/SPIRV-Tools/SPIRV-Cross + uam)
    # -------------------------------------------------------------------------
    set(PS3RECOMP_CONSOLE        "switch" CACHE STRING "" FORCE)
    set(PS3RECOMP_CONSOLE_VULKAN OFF      CACHE BOOL   "" FORCE)
    set(PS3RECOMP_RSX_VULKAN     OFF      CACHE BOOL   "" FORCE)
    set(PS3RECOMP_MSL            OFF      CACHE BOOL   "" FORCE)
    set(PS3RECOMP_VK_FSR3        OFF      CACHE BOOL   "" FORCE)
    set(PS3RECOMP_BUILD_TESTS    OFF      CACHE BOOL   "" FORCE)

    include(cmake/drk_shader_compilers.cmake)
    add_subdirectory(third_party/ps3recomp EXCLUDE_FROM_ALL)

    target_include_directories(ps3recomp_runtime PRIVATE
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/libs/video/gpu
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/libs/video/rsxcore
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/third_party/smaa
    )
    target_sources(ps3recomp_runtime PRIVATE
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/libs/video/gpu/gpu_shader_spv.cpp
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/libs/video/gpu/gpu_shader_spv_edit.cpp
    )
    target_compile_options(ps3recomp_runtime PRIVATE
        "SHELL:-include ${CMAKE_SOURCE_DIR}/src/hos/hos_compat.h"
        -fmacro-prefix-map=${CMAKE_SOURCE_DIR}/=
        -fno-math-errno
        -fno-trapping-math
    )
    target_compile_definitions(ps3recomp_runtime PRIVATE
        CLOCK_THREAD_CPUTIME_ID=3
        PS3RECOMP_RSX_HAL=1
        PS3RECOMP_RSX_HAL_SPV=1
    )
    # Direct zero-check PPU guest loads (backed by 4 GiB nx_guest window + fault handler)
    target_compile_definitions(ps3recomp_runtime PUBLIC
        PPU_VM_DIRECT=1
    )
    target_link_libraries(ps3recomp_runtime PRIVATE
        glslang
        glslang-default-resource-limits
        SPIRV-Tools-opt
        SPIRV-Tools-static
    )

    # Enable -mtp=tpidr_el0 on SPU runtime units whose worker threads initialize TPIDR_EL0
    # (global -mtp=soft stays on libnx/platform init units per CLAUDE.md).
    file(GLOB DRK_SPU_RT_SOURCES "${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/spu/*.c")
    if(DRK_SPU_RT_SOURCES)
        set_source_files_properties(${DRK_SPU_RT_SOURCES}
            TARGET_DIRECTORY ps3recomp_runtime
            PROPERTIES COMPILE_OPTIONS "-mtp=tpidr_el0"
        )
    endif()

    # -------------------------------------------------------------------------
    # 3. Build-time HLE NID table + real ps3recomp PPU/HLE/FS/sysPrx scaffold
    # -------------------------------------------------------------------------
    set(HLE_NID_TABLE "${CMAKE_BINARY_DIR}/gen/ppu_hle_nids.cpp")
    file(GLOB HLE_NID_LIB_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_SOURCE_DIR}/third_party/ps3recomp/libs/*/*.c"
    )
    add_custom_command(
        OUTPUT "${HLE_NID_TABLE}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/gen"
        COMMAND "${Python3_EXECUTABLE}" -X utf8
            "${CMAKE_SOURCE_DIR}/third_party/ps3recomp/tools/gen_hle_nids.py"
            --all --out "${HLE_NID_TABLE}"
        DEPENDS
            "${CMAKE_SOURCE_DIR}/third_party/ps3recomp/tools/gen_hle_nids.py"
            "${CMAKE_SOURCE_DIR}/third_party/ps3recomp/tools/nid_database.py"
            ${HLE_NID_LIB_SOURCES}
        COMMENT "Generating ps3recomp HLE NID dispatch table (ppu_hle_nids.cpp)"
        VERBATIM
    )

    # OBJECT library (not STATIC) so strong ppu_hle_register_all overrides ppu_hle.cpp's weak stub
    add_library(drk_ppu_runtime OBJECT
        "${HLE_NID_TABLE}"
        third_party/ps3recomp/runtime/ppu/ppu_loader.cpp
        third_party/ps3recomp/runtime/ppu/ppu_hle.cpp
        third_party/ps3recomp/runtime/ppu/ppu_fs.cpp
        third_party/ps3recomp/runtime/ppu/ppu_sysprx.cpp
    )
    target_include_directories(drk_ppu_runtime BEFORE PRIVATE
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/platform/switch/include
    )
    target_include_directories(drk_ppu_runtime PRIVATE
        "${DRK_RECOMP_INC}"
        ${CMAKE_SOURCE_DIR}/src/hos
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/include
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/ppu
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/memory
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/syscalls
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/platform
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/spu
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/libs/filesystem
    )
    target_compile_definitions(drk_ppu_runtime PRIVATE
        CLOCK_THREAD_CPUTIME_ID=3
        PS3RECOMP_HOST_CONSOLE=1
        PS3RECOMP_CTX_TRAMPOLINE=1
        PS3RECOMP_RSX_HAL=1
        PPU_VM_DIRECT=1
    )
    target_compile_options(drk_ppu_runtime PRIVATE
        "SHELL:-include ${CMAKE_SOURCE_DIR}/src/hos/hos_compat.h"
        "SHELL:-include ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/platform/console_threads.h"
        -fmacro-prefix-map=${CMAKE_SOURCE_DIR}/=
        -O2 -g0 -fno-math-errno -fno-trapping-math
        -Wno-unused-function -Wno-unused-parameter -Wno-unused-variable -Wno-sign-compare
    )

    # -------------------------------------------------------------------------
    # 4. Vendored dod3-decomp native C++ bodies (AArch64 NEON, MemDirect only)
    # -------------------------------------------------------------------------
    if(DOD3_DECOMP)
        message(STATUS "dod3-decomp:     ${DRK_DECOMP_DONE_FN_COUNT} native functions (AArch64 NEON, MemOverlay stripped)")
        add_library(drk_dod3_decomp STATIC
            ${DRK_DECOMP_DONE_SOURCES}
        )
        target_include_directories(drk_dod3_decomp PRIVATE
            "${DRK_RECOMP_INC}"
            ${CMAKE_SOURCE_DIR}/src/game
            ${CMAKE_SOURCE_DIR}/third_party/dod3-decomp/src
            ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/include
            ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/ppu
        )
        target_compile_definitions(drk_dod3_decomp PRIVATE
            DOD3_DECOMP=1
            DOD3_DECOMP_CHECK=0
            DOD3_SCRIPT_POST_DEC=1
            PS3RECOMP_HOST_CONSOLE=1
            PS3RECOMP_CTX_TRAMPOLINE=1
            PPU_VM_DIRECT=1
            PPU_INLINE_VM=1
        )
        target_compile_options(drk_dod3_decomp PRIVATE
            -O2 -g0 -ffp-contract=off -fno-math-errno
            -Wno-unused-function -Wno-unused-parameter -Wno-unused-variable
            -Wno-sign-compare -Wno-missing-field-initializers -Wno-unused-but-set-variable
        )
    endif()

    # -------------------------------------------------------------------------
    # 5. Drakengard 3 Game Hooks, Native APU/Zlib/Archive, and Lifted Glue
    # -------------------------------------------------------------------------
    set(DRK_GAME_SOURCES
        ${DRK_LIFTED_SOURCES}
        src/game/util.cpp
        src/game/hle.cpp
src/game/mods.cpp
src/game/edgezlib.cpp
src/game/spurs_lfqueue.cpp
src/game/spurs_queue.cpp
src/game/archive_native.cpp
        src/game/cpu/decomp.cpp
        src/game/apu/mp3dec.c
        src/game/apu/mp3_native.c
        src/game/apu/msdsp_hooks.c
        src/game/patches/spu_hooks.c
        src/game/patches/collision_native.cpp
        src/game/patches/gc_native.cpp
        src/game/simd_parity_simd.cpp
        src/game/simd_parity_scalar.cpp
    )
    if(DOD3_DECOMP)
        list(APPEND DRK_GAME_SOURCES "${DRK_DECOMP_HOOKS_SRC}")
    endif()
    # The lifter hooks out three hot PPU functions; until the native
    # reimplementations are ported (M5) thin wrappers run the lifted bodies.
    if(DRK_HAVE_LIFTED)
        list(APPEND DRK_GAME_SOURCES src/game/cpu/dod3_hook_wrappers.cpp)
        # Lifted SPU images (spu_*/spu_recomp.c, spurs_job_*/spu_recomp.c) and the
        # workload registry that fingerprints/registers them. Without these the
        # runtime's SPU task dispatch MISSes and drops every SPURs job.
        file(GLOB DRK_SPU_LIFTED_SOURCES CONFIGURE_DEPENDS
            "${DRK_LIFTED_DIR}/spu/*/spu_recomp.c"
        )
        file(GLOB DRK_SPU_REGIONS_SOURCES CONFIGURE_DEPENDS
            "${DRK_LIFTED_DIR}/spu/*/spu_regions.c"
        )
        list(APPEND DRK_GAME_SOURCES ${DRK_SPU_LIFTED_SOURCES} ${DRK_SPU_REGIONS_SOURCES}
            "${DRK_LIFTED_DIR}/spu/spu_workloads.c"
            "${DRK_LIFTED_DIR}/spu/spu_overlays.c")
    endif()

    add_library(drk_game OBJECT
        ${DRK_GAME_SOURCES}
    )
    target_include_directories(drk_game BEFORE PRIVATE
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/platform/switch/include
    )
    target_include_directories(drk_game PRIVATE
        "${DRK_RECOMP_INC}"
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/hos
        ${CMAKE_SOURCE_DIR}/src/game
        ${CMAKE_SOURCE_DIR}/third_party/dod3-decomp/src
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/include
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/ppu
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/spu
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/memory
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/platform
    )
    target_compile_definitions(drk_game PRIVATE
        CLOCK_THREAD_CPUTIME_ID=3
        DOD3_EBOOT=101
        DOD3_DECOMP=$<BOOL:${DOD3_DECOMP}>
        DOD3_DECOMP_CHECK=0
        DOD3_SCRIPT_POST_DEC=1
        PS3RECOMP_HOST_CONSOLE=1
        PS3RECOMP_CTX_TRAMPOLINE=1
        PPU_VM_DIRECT=1
        PPU_INLINE_VM=1
    )
    target_compile_options(drk_game PRIVATE
        "SHELL:-include ${CMAKE_SOURCE_DIR}/src/hos/hos_compat.h"
        -fmacro-prefix-map=${CMAKE_SOURCE_DIR}/=
        -O2 -g0 -ffp-contract=off -fno-math-errno
        -Wno-unused-function -Wno-unused-parameter -Wno-unused-variable -Wno-sign-compare
    )
    # Extra flags for the lifted PPU and SPU code alone, after its -O2 (to try: -DDRK_LIFT_OPT=-O3)
    set(DRK_LIFT_OPT "" CACHE STRING "extra compiler flags for the lifted code")
    if(DRK_HAVE_LIFTED)
        set_source_files_properties(${DRK_LIFTED_SOURCES} PROPERTIES
            COMPILE_OPTIONS "-w;-g0;-ffp-contract=off;-fno-math-errno;${DRK_LIFT_OPT}"
        )
        if(DRK_SPU_REGIONS_SOURCES)
            set_source_files_properties(${DRK_SPU_REGIONS_SOURCES} PROPERTIES
                COMPILE_OPTIONS "-O2;-frounding-math;-ffp-contract=off;-w;-g0;${DRK_LIFT_OPT}"
                COMPILE_DEFINITIONS "SPU_REGIONS_NEON"
            )
        endif()
    endif()
    set_property(SOURCE src/game/apu/msdsp_hooks.c APPEND PROPERTY COMPILE_OPTIONS "-frounding-math")

    # -------------------------------------------------------------------------
    # 6. Switch HOS & Platform Layer (src/hos + src/platform)
    # -------------------------------------------------------------------------
    add_library(drk_platform STATIC
        src/hos/hos_compat.c
        src/platform/nx_log.c
        src/platform/nx_system.c
        src/platform/nx_guest.c
        src/platform/nx_sync.c
        src/platform/nx_place.c
        src/platform/nx_crash.c
        src/platform/nx_vfs.c
        src/platform/nx_install.c
        src/platform/nx_settings.c
        src/platform/nx_thread_alloc.cpp
        src/platform/nx_tls_probe.c
    )
    set_source_files_properties(src/platform/nx_tls_probe.c PROPERTIES
        COMPILE_OPTIONS "-mtp=tpidr_el0"
    )
    target_include_directories(drk_platform PUBLIC
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/hos
        ${CMAKE_SOURCE_DIR}/src/platform
    )
    target_compile_options(drk_platform PRIVATE
        -Wall -Wextra -fno-math-errno -fno-trapping-math
    )
    target_link_libraries(drk_platform PUBLIC
        drk_rpmalloc
        ZLIB::ZLIB
        ${NX_LIBNX}
    )
    target_link_options(drk_platform INTERFACE
        "LINKER:--wrap=clock_gettime"
        "LINKER:--wrap=setvbuf"
        "LINKER:--wrap=abort"
        "LINKER:--wrap=__assert_func"
    )

    # -------------------------------------------------------------------------
    # 6b. On-Console uam (GLSL -> DKSH) + Built-in DKSH Shaders + deko3D RSX GPU
    # -------------------------------------------------------------------------
    add_subdirectory(third_party/uam EXCLUDE_FROM_ALL)

    set(_GEN_SHADERS_DIR "${CMAKE_BINARY_DIR}/gen/shaders")
    set(_DRK_EMBED_DKSH_SRCS "")
    set(_DRK_EMBED_DKSH_HDRS "")
    foreach(_sh_spec IN ITEMS "blit_vsh:vert" "blit_fsh:frag" "depthfar_fsh:frag")
        string(REPLACE ":" ";" _sh_parts "${_sh_spec}")
        list(GET _sh_parts 0 _sh_name)
        list(GET _sh_parts 1 _sh_stage)
        set(_sh_in  "${CMAKE_SOURCE_DIR}/src/gpu/shaders/${_sh_name}.glsl")
        set(_sh_h   "${_GEN_SHADERS_DIR}/${_sh_name}_dksh.h")
        set(_sh_c   "${_GEN_SHADERS_DIR}/${_sh_name}_dksh.c")
        add_custom_command(
            OUTPUT "${_sh_h}" "${_sh_c}"
            COMMAND "${Python3_EXECUTABLE}" -X utf8
                "${CMAKE_SOURCE_DIR}/tools/embed_dksh.py"
                "${NX_UAM_EXE}" "${_sh_stage}" "${_sh_in}" "${_GEN_SHADERS_DIR}" "${_sh_name}"
            DEPENDS "${_sh_in}" "${CMAKE_SOURCE_DIR}/tools/embed_dksh.py"
            COMMENT "Compiling built-in Switch DKSH shader: ${_sh_name}.glsl (${_sh_stage})"
            VERBATIM
        )
        list(APPEND _DRK_EMBED_DKSH_HDRS "${_sh_h}")
        list(APPEND _DRK_EMBED_DKSH_SRCS "${_sh_c}")
    endforeach()

    add_library(drk_gpu OBJECT
        src/gpu/gpu_dk.c
        src/gpu/rsxc_dk.c
        src/gpu/rsx_deko3d_backend.c
        third_party/ps3recomp/libs/video/rsx_draw_engine.c
        third_party/ps3recomp/libs/video/rsx_dispatch.c
        third_party/ps3recomp/libs/video/rsx_vertex_compact.c
        src/gpu/gpu_dk_sc.cpp
        src/gpu/dk_store.c
        src/gpu/dk_ps_memo.c
        src/gpu/dk_shader_list.c
        src/gpu/drk_gpu_glue.c
        src/gpu/drk_dk_diag.c
        src/gpu/drk_m3_probe.cpp
        ${_DRK_EMBED_DKSH_SRCS}
        ${_DRK_EMBED_DKSH_HDRS}
    )
    target_include_directories(drk_gpu BEFORE PRIVATE
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/platform/switch/include
    )
    target_include_directories(drk_gpu PRIVATE
        "${_GEN_SHADERS_DIR}"
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/gpu
        ${CMAKE_SOURCE_DIR}/src/hos
        ${CMAKE_SOURCE_DIR}/src/platform
        ${CMAKE_SOURCE_DIR}/third_party/rpmalloc
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/include
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/libs/video
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/libs/video/gpu
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/libs/video/rsxcore
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/platform
        ${NX_DEKO3D_INCLUDE}
    )
    target_compile_definitions(drk_gpu PRIVATE
        _GNU_SOURCE
        CLOCK_THREAD_CPUTIME_ID=3
        PS3RECOMP_HOST_CONSOLE=1
        PS3RECOMP_RSX_HAL=1
        PS3RECOMP_RSX_HAL_SPV=1
    )
    target_compile_options(drk_gpu PRIVATE
        "SHELL:-include ${CMAKE_SOURCE_DIR}/src/hos/hos_compat.h"
        -fmacro-prefix-map=${CMAKE_SOURCE_DIR}/=
        -O2 -g0 -fno-strict-aliasing -ffp-contract=off -fno-math-errno
        -Wno-unused-parameter -Wno-unused-variable -Wno-unused-function
        -Wno-unused-but-set-variable -Wno-sign-compare
    )
    target_link_libraries(drk_gpu PRIVATE
        spirv-cross-glsl
        spirv-cross-core
        uam_lib
    )

    # -------------------------------------------------------------------------
    # 7. M3 deko3D RSX Switch NRO Executable
    # -------------------------------------------------------------------------
    set_source_files_properties("${UAM_OBJECT}" PROPERTIES
        EXTERNAL_OBJECT ON
        GENERATED ON
    )
    add_executable(drakengard_nx
        src/main.cpp
        src/game_boot.cpp
        src/platform/nx_runtime_probe.cpp
        $<TARGET_OBJECTS:drk_ppu_runtime>
        $<TARGET_OBJECTS:drk_game>
        $<TARGET_OBJECTS:drk_gpu>
        "${UAM_OBJECT}"
    )
    add_dependencies(drakengard_nx uam_link)
    set_property(TARGET drakengard_nx APPEND PROPERTY LINK_DEPENDS "${CMAKE_BINARY_DIR}/switch.specs")   # names the linker script
    if(DRK_ORDER)
        set_property(TARGET drakengard_nx APPEND PROPERTY LINK_DEPENDS "${DRK_ORDER}")   # (cmake/switch-devkitA64.cmake)
    endif()
    set_target_properties(drakengard_nx PROPERTIES
        OUTPUT_NAME "drakengard_nx"
        SUFFIX ".elf"
        LINKER_LANGUAGE CXX
    )
    target_compile_options(drakengard_nx PRIVATE
        -Wall -Wextra -fno-math-errno -fno-trapping-math
    )
    target_include_directories(drakengard_nx PRIVATE
        "${DRK_RECOMP_INC}"
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/game
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/include
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/memory
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/ppu
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/syscalls
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/platform
        ${NX_DEKO3D_INCLUDE}
    )
    target_compile_definitions(drakengard_nx PRIVATE
        DOD3_DECOMP=$<BOOL:${DOD3_DECOMP}>
        DRK_HAVE_LIFTED=$<BOOL:${DRK_HAVE_LIFTED}>
        PS3RECOMP_RSX_HAL=1
    )
    target_link_options(drakengard_nx PRIVATE
        "LINKER:--wrap=nvGpuChannelKickoff"
        "LINKER:--wrap=nvGpuChannelAppendEntry"
        "LINKER:--wrap=diagAbortWithResult"
        "LINKER:--wrap=_ZN2dk6detail10RaiseErrorE8DkResult"
        "LINKER:--wrap=dkMemBlockCreate"
        "LINKER:--wrap=nvMapCreate"
        "LINKER:--wrap=nvAddressSpaceMap"
        "LINKER:--wrap=nvAddressSpaceMapFixed"
    )
    # Link libraries in a group so circular Switch platform / ps3recomp / decomp / shader compiler hooks resolve cleanly.
    set(_DRK_LINK_GROUP
        drk_platform
        ps3recomp_runtime
        drk_rpmalloc
        spirv-cross-glsl
        spirv-cross-core
        glslang
        glslang-default-resource-limits
        SPIRV-Tools-opt
        SPIRV-Tools-static
    )
    if(DOD3_DECOMP)
        list(APPEND _DRK_LINK_GROUP drk_dod3_decomp)
    endif()
    target_link_libraries(drakengard_nx PRIVATE
        -Wl,--start-group
        ${_DRK_LINK_GROUP}
        -Wl,--end-group
        ${NX_DEKO3D}
        ZLIB::ZLIB
        ${NX_LIBNX}
        m
    )

    # Package NACP + NRO
    set(NACP_FILE "${CMAKE_BINARY_DIR}/drakengard_nx.nacp")
    set(NRO_FILE  "${CMAKE_BINARY_DIR}/drakengard_nx.nro")

    add_custom_command(
        OUTPUT "${NACP_FILE}"
        COMMAND "${NX_NACPTOOL_EXE}" --create
            "Drakengard 3 NX"
            "drakengard-nx"
            "${PROJECT_VERSION}"
            "${NACP_FILE}"
        COMMENT "Generating NACP metadata"
        VERBATIM
    )

    set(_ELF2NRO_ARGS
        "$<TARGET_FILE:drakengard_nx>"
        "${NRO_FILE}"
        "--nacp=${NACP_FILE}"
    )
    # A local icon (256x256 baseline JPEG) if there is one, else libnx's. out/ is git-ignored: artwork stays out of the repo.
    set(NRO_ICON "${CMAKE_SOURCE_DIR}/out/icon/icon.jpg")
    if(NOT EXISTS "${NRO_ICON}")
        set(NRO_ICON "${NX_DEFAULT_ICON}")
    endif()
    if(NRO_ICON AND EXISTS "${NRO_ICON}")
        list(APPEND _ELF2NRO_ARGS "--icon=${NRO_ICON}")
        set(_NRO_ICON_DEP "${NRO_ICON}")
    endif()

    add_custom_command(
        OUTPUT "${NRO_FILE}"
        COMMAND "${NX_ELF2NRO_EXE}" ${_ELF2NRO_ARGS}
        DEPENDS drakengard_nx "${NACP_FILE}" ${_NRO_ICON_DEP}
        COMMENT "Packaging Nintendo Switch homebrew NRO: drakengard_nx.nro"
        VERBATIM
    )

    add_custom_target(drakengard_nx_nro ALL
        DEPENDS "${NRO_FILE}"
    )

# =============================================================================
# Target: Host PC Validation Harness (fast logic + v4/particle SIMD vs scalar)
# =============================================================================
else()
    message(STATUS "Configuring drakengard-nx Host PC validation target")

    set(_HOST_SYNTH_DIR "${CMAKE_BINARY_DIR}/gen/synth_lifted")
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" -X utf8
            "${CMAKE_SOURCE_DIR}/tools/gen_synth_lifted.py"
            --out "${_HOST_SYNTH_DIR}"
        RESULT_VARIABLE _HOST_SYNTH_RC
    )
    if(NOT _HOST_SYNTH_RC EQUAL 0)
        message(FATAL_ERROR "tools/gen_synth_lifted.py failed for Host PC (${_HOST_SYNTH_RC})")
    endif()

    add_executable(drakengard_pc_validate
        src/main.cpp
        src/game/simd_parity_simd.cpp
        src/game/simd_parity_scalar.cpp
    )
    target_include_directories(drakengard_pc_validate PRIVATE
        "${_HOST_SYNTH_DIR}"
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/game
        ${CMAKE_SOURCE_DIR}/third_party/dod3-decomp/src
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/include
        ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/ppu
    )
    if(MSVC)
        target_compile_options(drakengard_pc_validate PRIVATE /W4)
    else()
        target_compile_options(drakengard_pc_validate PRIVATE -Wall -Wextra -ffp-contract=off)
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "AMD64|x86_64")
            set_source_files_properties(src/game/simd_parity_simd.cpp PROPERTIES
                COMPILE_OPTIONS "-mavx2;-mfma;-ffp-contract=off"
            )
        endif()
    endif()

    # Optional host offline HLSL -> SPIR-V (glslang + SPIRV-Tools + E1..E5) -> GLSL 4.60 (SPIRV-Cross)
    # pipe used by tools/validate_dod3_shaders.py to sweep all ~1,784 UE3 shaders through uam 1.1.0.
    option(DRK_BUILD_HOST_SHADER_PIPE "Build host HLSL->SPIR-V->GLSL validator tool" OFF)
    if(DRK_BUILD_HOST_SHADER_PIPE)
        include(cmake/drk_shader_compilers.cmake)
        file(GLOB_RECURSE DRK_HOST_UAM_MESA CONFIGURE_DEPENDS
            ${CMAKE_SOURCE_DIR}/third_party/uam/mesa-imported/*.c
            ${CMAKE_SOURCE_DIR}/third_party/uam/mesa-imported/*.cpp
        )
        add_library(drk_uam_host STATIC
            ${DRK_HOST_UAM_MESA}
            third_party/uam/source/compiler_iface.cpp
            third_party/uam/source/glsl_frontend.cpp
            third_party/uam/source/mini-os.c
            third_party/uam/source/tgsi_support.cpp
        )
        set_target_properties(drk_uam_host PROPERTIES
            C_STANDARD 99 C_EXTENSIONS ON
            CXX_STANDARD 11 CXX_EXTENSIONS ON
        )
        target_include_directories(drk_uam_host PRIVATE
            ${CMAKE_SOURCE_DIR}/third_party/uam/source
            ${CMAKE_SOURCE_DIR}/third_party/uam/mesa-imported
        )
        target_compile_definitions(drk_uam_host PRIVATE
            DESKTOP _USE_MATH_DEFINES "PACKAGE_STRING=\"uam 1.1.0\"" _GNU_SOURCE DESNX_UAM_LIBRARY
        )
        target_compile_options(drk_uam_host PRIVATE -w -fno-strict-aliasing)

        add_executable(drk_shader_pipe_host
            tools/host_shader_pipe.cpp
            third_party/ps3recomp/libs/video/gpu/gpu_shader.c
            third_party/ps3recomp/libs/video/gpu/gpu_shader_spv.cpp
            third_party/ps3recomp/libs/video/gpu/gpu_shader_spv_edit.cpp
            third_party/ps3recomp/libs/video/rsx_fp_decompiler.c
            third_party/ps3recomp/libs/video/rsx_vp_decompiler.c
            third_party/ps3recomp/libs/video/rsxcore/rsxc_shader.c
        )
        target_include_directories(drk_shader_pipe_host PRIVATE
            ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/include
            ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/libs
            ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/libs/video
            ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/libs/video/gpu
            ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/libs/video/rsxcore
            ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime
            ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/platform
            ${CMAKE_SOURCE_DIR}/third_party/uam/source
            ${CMAKE_SOURCE_DIR}/third_party/uam/mesa-imported
        )
        target_compile_definitions(drk_shader_pipe_host PRIVATE
            PS3RECOMP_RSX_HAL=1
            PS3RECOMP_RSX_HAL_SPV=1
            DRK_HOST_HAS_UAM=1
            DESKTOP
            _USE_MATH_DEFINES
            _CRT_SECURE_NO_WARNINGS
        )
        target_link_libraries(drk_shader_pipe_host PRIVATE
            drk_uam_host
            glslang
            glslang-default-resource-limits
            SPIRV-Tools-opt
            SPIRV-Tools-static
            spirv-cross-glsl
            spirv-cross-core
        )
        # gpu_shader.c compiles its HLSL fallback through the system D3D compiler.
        if(MSVC)
            target_link_libraries(drk_shader_pipe_host PRIVATE d3dcompiler)
        elseif(WIN32)
            target_link_libraries(drk_shader_pipe_host PRIVATE d3dcompiler_47)
        endif()

        # Self-verifying PC test harness for dod3-recomp's rsx_draw_engine.c +
        # our Switch src/gpu/rsx_deko3d_backend.c + real glslang/SPIRV-Cross/uam DKSH.
        add_executable(drk_deko3d_pc_test
            tools/pc_deko3d_test.cpp
            src/gpu/rsx_deko3d_backend.c
            src/gpu/dk_store.c
            third_party/ps3recomp/libs/video/rsx_draw_engine.c
            third_party/ps3recomp/libs/video/rsx_dispatch.c
            third_party/ps3recomp/libs/video/rsx_vertex_compact.c
            third_party/ps3recomp/libs/video/rsx_texture_layout.c
            third_party/ps3recomp/libs/video/rsx_tiling.c
            third_party/ps3recomp/libs/video/rsx_capture.c
            third_party/ps3recomp/runtime/platform/env_cache.c
            third_party/ps3recomp/libs/video/rsx_fp_decompiler.c
            third_party/ps3recomp/libs/video/rsx_vp_decompiler.c
            third_party/ps3recomp/libs/video/gpu/gpu_shader.c
            third_party/ps3recomp/libs/video/gpu/gpu_shader_spv.cpp
            third_party/ps3recomp/libs/video/gpu/gpu_shader_spv_edit.cpp
        )
        target_include_directories(drk_deko3d_pc_test PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/gpu
            ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/include
            ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/libs
            ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/libs/video
            ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/libs/video/gpu
            ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/libs/video/rsxcore
            ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime
            ${CMAKE_SOURCE_DIR}/third_party/ps3recomp/runtime/platform
            ${CMAKE_SOURCE_DIR}/third_party/uam/source
            ${CMAKE_SOURCE_DIR}/third_party/uam/mesa-imported
        )
        target_compile_definitions(drk_deko3d_pc_test PRIVATE
            DRK_PC_DEKO3D_TEST=1
            PS3RECOMP_RSX_HAL=1
            PS3RECOMP_RSX_HAL_SPV=1
            DRK_HOST_HAS_UAM=1
            DESKTOP
            _USE_MATH_DEFINES
            _CRT_SECURE_NO_WARNINGS
        )
        target_link_libraries(drk_deko3d_pc_test PRIVATE
            drk_uam_host
            glslang
            glslang-default-resource-limits
            SPIRV-Tools-opt
            SPIRV-Tools-static
            spirv-cross-glsl
            spirv-cross-core
        )
        if(MSVC)
            target_link_libraries(drk_deko3d_pc_test PRIVATE d3dcompiler)
        elseif(WIN32)
            target_link_libraries(drk_deko3d_pc_test PRIVATE d3dcompiler_47 pthread)
        endif()
    endif()
endif()
