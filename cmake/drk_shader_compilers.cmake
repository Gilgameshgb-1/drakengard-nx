# drk_shader_compilers.cmake — On-console & host-offline shader compiler stack
#
# Fetches pinned KhronosGroup shader compiler libraries (Vulkan SDK 1.4.363.0):
#   HLSL -> SPIR-V (glslang + SPIRV-Tools) -> GLSL 4.60 (SPIRV-Cross) -> DKSH (uam)
#
# Offline override:
#   -DFETCHCONTENT_SOURCE_DIR_SPIRV_HEADERS=<dir>
#   -DFETCHCONTENT_SOURCE_DIR_SPIRV_TOOLS=<dir>
#   -DFETCHCONTENT_SOURCE_DIR_GLSLANG=<dir>
#   -DFETCHCONTENT_SOURCE_DIR_SPIRV_CROSS=<dir>

include(FetchContent)

# Reuse previously fetched Khronos sources across build trees (e.g. nx-release <-> pc-release)
# so Switch and Host PC builds only clone once while keeping separate binary directories.
foreach(_dep IN ITEMS spirv_headers spirv_tools glslang spirv_cross)
    string(TOUPPER "${_dep}" _DEP_UP)
    if(NOT DEFINED FETCHCONTENT_SOURCE_DIR_${_DEP_UP} OR "${FETCHCONTENT_SOURCE_DIR_${_DEP_UP}}" STREQUAL "")
        foreach(_cand_build IN ITEMS
            "${CMAKE_SOURCE_DIR}/build/nx-release/_deps/${_dep}-src"
            "${CMAKE_SOURCE_DIR}/build/nx-debug/_deps/${_dep}-src"
            "${CMAKE_SOURCE_DIR}/build/pc-release/_deps/${_dep}-src"
            "${CMAKE_SOURCE_DIR}/build/pc-debug/_deps/${_dep}-src"
        )
            if(EXISTS "${_cand_build}/CMakeLists.txt")
                set(FETCHCONTENT_SOURCE_DIR_${_DEP_UP} "${_cand_build}")
                break()
            endif()
        endforeach()
    endif()
endforeach()

FetchContent_Declare(spirv_headers
    GIT_REPOSITORY https://github.com/KhronosGroup/SPIRV-Headers.git
    GIT_TAG 496543121ce6419f23d6fa5d7194ba66c36212d2
    GIT_SHALLOW TRUE
    EXCLUDE_FROM_ALL
)
FetchContent_Declare(spirv_tools
    GIT_REPOSITORY https://github.com/KhronosGroup/SPIRV-Tools.git
    GIT_TAG ef96ed763b43b59b33b31b362f09a02b729fa1c9
    GIT_SHALLOW TRUE
    EXCLUDE_FROM_ALL
)
FetchContent_Declare(glslang
    GIT_REPOSITORY https://github.com/KhronosGroup/glslang.git
    GIT_TAG e1b562a8bed273a02f30b59b66a5d499793cede5
    GIT_SHALLOW TRUE
    EXCLUDE_FROM_ALL
)
FetchContent_Declare(spirv_cross
    GIT_REPOSITORY https://github.com/KhronosGroup/SPIRV-Cross.git
    GIT_TAG f11ba9f0b21ba8fc15153d50a2a1ae31ab1cf8f7
    GIT_SHALLOW TRUE
    EXCLUDE_FROM_ALL
)

set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
set(CMAKE_DISABLE_PRECOMPILE_HEADERS ON)
set(_drk_saved_shared "${BUILD_SHARED_LIBS}")
set(BUILD_SHARED_LIBS OFF)

set(SPIRV_HEADERS_ENABLE_TESTS OFF)
set(SPIRV_HEADERS_ENABLE_INSTALL OFF)
FetchContent_MakeAvailable(spirv_headers)
set(SPIRV-Headers_SOURCE_DIR "${spirv_headers_SOURCE_DIR}")

set(SPIRV_SKIP_TESTS ON)
set(SPIRV_SKIP_EXECUTABLES ON)
set(SKIP_SPIRV_TOOLS_INSTALL ON)
set(SPIRV_WERROR OFF)
set(SPIRV_BUILD_FUZZER OFF)
set(SPIRV_TOOLS_BUILD_STATIC ON)
set(SPIRV_TOOLS_USE_MIMALLOC OFF)
FetchContent_MakeAvailable(spirv_tools)

set(GLSLANG_TESTS OFF)
set(GLSLANG_ENABLE_INSTALL OFF)
set(ENABLE_GLSLANG_BINARIES OFF)
set(ENABLE_GLSLANG_JS OFF)
set(ENABLE_HLSL ON)
set(ENABLE_OPT ON)
set(BUILD_EXTERNAL OFF)
FetchContent_MakeAvailable(glslang)

set(SPIRV_CROSS_SHARED OFF)
set(SPIRV_CROSS_STATIC ON)
set(SPIRV_CROSS_CLI OFF)
set(SPIRV_CROSS_ENABLE_TESTS OFF)
set(SPIRV_CROSS_ENABLE_GLSL ON)
set(SPIRV_CROSS_ENABLE_HLSL OFF)
set(SPIRV_CROSS_ENABLE_MSL OFF)
set(SPIRV_CROSS_ENABLE_CPP OFF)
set(SPIRV_CROSS_ENABLE_REFLECT OFF)
set(SPIRV_CROSS_ENABLE_C_API OFF)
set(SPIRV_CROSS_ENABLE_UTIL OFF)
set(SPIRV_CROSS_SKIP_INSTALL ON)
FetchContent_MakeAvailable(spirv_cross)

set(BUILD_SHARED_LIBS "${_drk_saved_shared}")
message(STATUS "Shader compilers: glslang + SPIRV-Tools + SPIRV-Cross (pinned 1.4.363.0) + uam 1.1.0")
