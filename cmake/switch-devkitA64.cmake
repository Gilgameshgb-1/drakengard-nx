# =============================================================================
# drakengard-nx — Nintendo Switch (devkitA64 + libnx + deko3D) CMake Toolchain
# =============================================================================
# Works cleanly with native Windows CMake + Ninja (avoiding devkitPro's MSYS2-
# only check in dkp-initialize-path.cmake) as well as WSL2 / Linux / MSYS2.
#
# Usage:
#   cmake -S . -B build/nx -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/switch-devkitA64.cmake
# =============================================================================

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_VERSION 1)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(NINTENDO_SWITCH TRUE)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES DEVKITPRO)

# Locate devkitPro root with Switch packages (libnx/switch.specs)
if(NOT DEFINED DEVKITPRO OR NOT EXISTS "${DEVKITPRO}/libnx/switch.specs")
    set(_dkp_candidates "")
    if(DEFINED ENV{DEVKITPRO})
        file(TO_CMAKE_PATH "$ENV{DEVKITPRO}" _env_dkp)
        list(APPEND _dkp_candidates "${_env_dkp}")
    endif()
    if(CMAKE_HOST_WIN32)
        list(APPEND _dkp_candidates
            "C:/msys64/opt/devkitpro"
            "C:/devkitPro"
            "D:/devkitPro"
        )
    else()
        list(APPEND _dkp_candidates
            "/opt/devkitpro"
            "/mnt/c/msys64/opt/devkitpro"
        )
    endif()

    set(_dkp_found "")
    foreach(_cand IN LISTS _dkp_candidates)
        if(EXISTS "${_cand}/libnx/switch.specs" AND EXISTS "${_cand}/devkitA64/bin")
            set(_dkp_found "${_cand}")
            break()
        endif()
    endforeach()

    if(NOT _dkp_found)
        message(FATAL_ERROR
            "Could not locate a devkitPro Switch installation containing libnx/switch.specs and devkitA64.\n"
            "Searched: ${_dkp_candidates}\n"
            "Set -DDEVKITPRO=<path> or export DEVKITPRO, or install switch-dev + switch-deko3d via pacman.")
    endif()
    set(DEVKITPRO "${_dkp_found}" CACHE PATH "devkitPro Switch installation root" FORCE)
else()
    file(TO_CMAKE_PATH "${DEVKITPRO}" DEVKITPRO)
    set(DEVKITPRO "${DEVKITPRO}" CACHE PATH "devkitPro Switch installation root" FORCE)
endif()

set(DEVKITA64 "${DEVKITPRO}/devkitA64")
set(NX_ROOT "${DEVKITPRO}/libnx")
set(NX_PORTLIBS "${DEVKITPRO}/portlibs/switch")
set(_DEVKITA64_BIN "${DEVKITA64}/bin")
set(_DEVKITA64_PREFIX "aarch64-none-elf-")

if(CMAKE_HOST_WIN32)
    set(_EXE_SUFFIX ".exe")
else()
    set(_EXE_SUFFIX "")
endif()

set(CMAKE_C_COMPILER   "${_DEVKITA64_BIN}/${_DEVKITA64_PREFIX}gcc${_EXE_SUFFIX}" CACHE FILEPATH "" FORCE)
set(CMAKE_CXX_COMPILER "${_DEVKITA64_BIN}/${_DEVKITA64_PREFIX}g++${_EXE_SUFFIX}" CACHE FILEPATH "" FORCE)
set(CMAKE_ASM_COMPILER "${_DEVKITA64_BIN}/${_DEVKITA64_PREFIX}gcc${_EXE_SUFFIX}" CACHE FILEPATH "" FORCE)
set(CMAKE_AR           "${_DEVKITA64_BIN}/${_DEVKITA64_PREFIX}gcc-ar${_EXE_SUFFIX}" CACHE FILEPATH "" FORCE)
set(CMAKE_RANLIB       "${_DEVKITA64_BIN}/${_DEVKITA64_PREFIX}gcc-ranlib${_EXE_SUFFIX}" CACHE FILEPATH "" FORCE)
set(CMAKE_NM           "${_DEVKITA64_BIN}/${_DEVKITA64_PREFIX}nm${_EXE_SUFFIX}" CACHE FILEPATH "" FORCE)
set(CMAKE_OBJCOPY      "${_DEVKITA64_BIN}/${_DEVKITA64_PREFIX}objcopy${_EXE_SUFFIX}" CACHE FILEPATH "" FORCE)
set(CMAKE_OBJDUMP      "${_DEVKITA64_BIN}/${_DEVKITA64_PREFIX}objdump${_EXE_SUFFIX}" CACHE FILEPATH "" FORCE)
set(CMAKE_STRIP        "${_DEVKITA64_BIN}/${_DEVKITA64_PREFIX}strip${_EXE_SUFFIX}" CACHE FILEPATH "" FORCE)
set(CMAKE_LINKER       "${_DEVKITA64_BIN}/${_DEVKITA64_PREFIX}ld${_EXE_SUFFIX}" CACHE FILEPATH "" FORCE)
set(CMAKE_C_COMPILER_AR      "${CMAKE_AR}" CACHE FILEPATH "" FORCE)
set(CMAKE_C_COMPILER_RANLIB  "${CMAKE_RANLIB}" CACHE FILEPATH "" FORCE)
set(CMAKE_CXX_COMPILER_AR    "${CMAKE_AR}" CACHE FILEPATH "" FORCE)
set(CMAKE_CXX_COMPILER_RANLIB "${CMAKE_RANLIB}" CACHE FILEPATH "" FORCE)

# Tegra X1 (Cortex-A57) + libnx ABI.
# -mtp=soft keeps libnx TLS compatibility; -ftls-model=local-exec prevents AArch64
# TLS linker relaxation corruption on large static PIE NROs.
set(_SWITCH_ARCH_FLAGS "-march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -ftls-model=local-exec -fPIE -D__SWITCH__ -DNX -D_GNU_SOURCE")
set(CMAKE_C_FLAGS_INIT   "-ffunction-sections -fdata-sections -fno-omit-frame-pointer ${_SWITCH_ARCH_FLAGS} -Wno-psabi")
set(CMAKE_CXX_FLAGS_INIT "-ffunction-sections -fdata-sections -fno-omit-frame-pointer ${_SWITCH_ARCH_FLAGS} -Wno-psabi")
set(CMAKE_ASM_FLAGS_INIT "${_SWITCH_ARCH_FLAGS}")

# Materialize a build-local switch.specs with absolute switch.ld path so native
# Windows shells without DEVKITPRO exported still link deterministically.
set(_SWITCH_SPECS_SRC "${NX_ROOT}/switch.specs")
file(READ "${_SWITCH_SPECS_SRC}" _SWITCH_SPECS_CONTENT)
# DRK_ORDER=<file>: a linker script of tools/order_functions.py in place of libnx's own (the hot functions together).
set(DRK_ORDER "" CACHE FILEPATH "Linker script made by tools/order_functions.py; empty: libnx's switch.ld")
set(_SWITCH_LD "${NX_ROOT}/switch.ld")
if(DRK_ORDER)
    if(NOT EXISTS "${DRK_ORDER}")
        message(FATAL_ERROR "DRK_ORDER: ${DRK_ORDER} does not exist")
    endif()
    file(TO_CMAKE_PATH "${DRK_ORDER}" _SWITCH_LD)
endif()
string(REPLACE
    "%:getenv(DEVKITPRO /libnx/switch.ld)"
    "${_SWITCH_LD}"
    _SWITCH_SPECS_CONTENT
    "${_SWITCH_SPECS_CONTENT}"
)
set(_SWITCH_SPECS_DST "${CMAKE_BINARY_DIR}/switch.specs")
set(_SWITCH_SPECS_NOW "")
if(EXISTS "${_SWITCH_SPECS_DST}")
    file(READ "${_SWITCH_SPECS_DST}" _SWITCH_SPECS_NOW)
endif()
if(NOT _SWITCH_SPECS_NOW STREQUAL _SWITCH_SPECS_CONTENT)   # (the link depends on it: written only when it changes)
    file(WRITE "${_SWITCH_SPECS_DST}" "${_SWITCH_SPECS_CONTENT}")
endif()

set(CMAKE_EXE_LINKER_FLAGS_INIT "\"-specs=${_SWITCH_SPECS_DST}\" -Wl,--gc-sections -Wl,--no-relax")
set(CMAKE_DL_LIBS "")

# Switch host tools
find_program(NX_ELF2NRO_EXE  NAMES elf2nro  HINTS "${DEVKITPRO}/tools/bin" NO_CMAKE_FIND_ROOT_PATH)
find_program(NX_NACPTOOL_EXE NAMES nacptool HINTS "${DEVKITPRO}/tools/bin" NO_CMAKE_FIND_ROOT_PATH)
find_program(NX_UAM_EXE      NAMES uam      HINTS "${DEVKITPRO}/tools/bin" NO_CMAKE_FIND_ROOT_PATH)
find_program(NX_NXLINK_EXE   NAMES nxlink   HINTS "${DEVKITPRO}/tools/bin" NO_CMAKE_FIND_ROOT_PATH)
find_file(NX_DEFAULT_ICON    NAMES default_icon.jpg HINTS "${NX_ROOT}" NO_CMAKE_FIND_ROOT_PATH)

include_directories(SYSTEM
    "${DEVKITA64}/include"
    "${NX_ROOT}/include"
    "${NX_PORTLIBS}/include"
)
link_directories(
    "${DEVKITA64}/lib"
    "${NX_ROOT}/lib"
    "${NX_PORTLIBS}/lib"
)

set(CMAKE_FIND_ROOT_PATH "${DEVKITA64}" "${NX_ROOT}" "${NX_PORTLIBS}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
