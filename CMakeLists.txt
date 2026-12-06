cmake_minimum_required(VERSION 3.28)

project(vrc_rtt
    VERSION 0.1.0
    DESCRIPTION "Real-time multi-language VRChat voice translator on Strata"
    LANGUAGES C CXX
)

if(NOT WIN32)
    message(FATAL_ERROR "vrc-rtt currently targets Windows 10/11 x64")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "vrc-rtt requires x64 builds")
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
list(PREPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

set(VRCRTT_STRATA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../x/DxStrataFramework" CACHE PATH "Local DxStrataFramework checkout")
set(VRCRTT_STRATA_GIT_TAG "main" CACHE STRING "strata git branch/tag when fetched via FetchContent")

include(vrc_rtt_options)

if(NOT TARGET strata::strata)
    set(STRATA_BUILD_SANDBOX  OFF CACHE BOOL "" FORCE)
    set(STRATA_BUILD_WEB_DEMO OFF CACHE BOOL "" FORCE)
    set(STRATA_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
    set(STRATA_BUILD_OVERLAY  OFF CACHE BOOL "" FORCE)
    set(STRATA_BUILD_DX11     ON  CACHE BOOL "" FORCE)
    set(STRATA_BUILD_DX12     OFF CACHE BOOL "" FORCE)
    set(STRATA_BUILD_OPENGL   OFF CACHE BOOL "" FORCE)
    set(STRATA_BUILD_VULKAN   OFF CACHE BOOL "" FORCE)
    set(STRATA_BUILD_WEBGPU   OFF CACHE BOOL "" FORCE)
    set(STRATA_BUILD_METAL    OFF CACHE BOOL "" FORCE)
    set(STRATA_BUILD_OPENXR   OFF CACHE BOOL "" FORCE)
    set(STRATA_BUILD_OPENVR   OFF CACHE BOOL "" FORCE)
    set(STRATA_BUILD_FUZZERS  OFF CACHE BOOL "" FORCE)
    set(STRATA_INSTALL        OFF CACHE BOOL "" FORCE)
    set(STRATA_ASAN           OFF CACHE BOOL "" FORCE)
    set(STRATA_AVX2           OFF CACHE BOOL "" FORCE)
    set(STRATA_STATIC_CRT ${VRCRTT_STATIC_CRT} CACHE BOOL "" FORCE)
    set(STRATA_FAST_MATH  OFF                  CACHE BOOL "" FORCE)
    set(STRATA_LTO        ${VRCRTT_LTO}        CACHE BOOL "" FORCE)

    if(EXISTS "${VRCRTT_STRATA_DIR}/strata/CMakeLists.txt")
        message(STATUS "vrc-rtt: using local strata checkout at ${VRCRTT_STRATA_DIR}")
        add_subdirectory("${VRCRTT_STRATA_DIR}" strata EXCLUDE_FROM_ALL)
    else()
        message(STATUS "vrc-rtt: local strata not found, fetching ${VRCRTT_STRATA_GIT_TAG}")
        include(FetchContent)
        FetchContent_Declare(
            strata
            GIT_REPOSITORY https://github.com/root-skaii/strata-ui-framework.git
            GIT_TAG        ${VRCRTT_STRATA_GIT_TAG}
            GIT_SHALLOW    TRUE
        )
        FetchContent_MakeAvailable(strata)
    endif()
endif()

if(VRCRTT_BUILD_WHISPER)
    include(deps_whisper)
endif()

enable_testing()
add_subdirectory(src)
