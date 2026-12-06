include_guard(GLOBAL)

option(VRCRTT_STATIC_CRT     "Link the static MSVC runtime (/MT)" ON)
option(VRCRTT_LTO            "Enable ThinLTO / /GL outside Debug builds" ON)
option(VRCRTT_WERROR         "Treat warnings as errors" OFF)
option(VRCRTT_PCH            "Precompile standard headers" ON)
option(VRCRTT_BUILD_WHISPER  "Build whisper.cpp shared runtime (whisper.dll + ggml)" ON)
option(VRCRTT_ENABLE_VULKAN  "Enable Vulkan GPU backend in whisper.cpp when Vulkan SDK is available" ON)
option(VRCRTT_ENABLE_CUDA    "Enable optional CUDA GPU backend in whisper.cpp when CUDA Toolkit is installed" OFF)

if(PROJECT_IS_TOP_LEVEL)
    if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
        set(CMAKE_BUILD_TYPE Release CACHE STRING "build type" FORCE)
    endif()

    set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

    if(VRCRTT_LTO AND NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE        ON)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELWITHDEBINFO ON)
    endif()

    if(MSVC)
        string(REGEX REPLACE "/EH[a-z-]+" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
        foreach(_cfg RELEASE RELWITHDEBINFO)
            string(REGEX REPLACE "/Ob[0-3]" "/Ob3" CMAKE_CXX_FLAGS_${_cfg} "${CMAKE_CXX_FLAGS_${_cfg}}")
        endforeach()

        if(VRCRTT_STATIC_CRT)
            set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        endif()
    endif()
endif()

add_library(vrc_rtt_options INTERFACE)

if(NOT (MSVC AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang"))
    target_compile_features(vrc_rtt_options INTERFACE cxx_std_23)
endif()
set_target_properties(vrc_rtt_options PROPERTIES CXX_EXTENSIONS OFF)

if(WIN32)
    target_compile_definitions(vrc_rtt_options INTERFACE
        WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS _HAS_EXCEPTIONS=0
        $<$<CONFIG:Debug>:VRCRTT_DEBUG=1>
    )
endif()

if(VRCRTT_PCH)
    target_precompile_headers(vrc_rtt_options INTERFACE
        <algorithm> <array> <atomic> <chrono> <cmath> <cstdint> <cstring> <expected> <filesystem> <format>
        <functional> <memory> <mutex> <optional> <span> <string> <string_view> <thread> <unordered_map>
        <utility> <vector>
    )
endif()

if(MSVC)
    target_compile_options(vrc_rtt_options INTERFACE
        /std:c++latest /W4 /permissive- /utf-8 /Zc:__cplusplus /Zc:inline
        /GR- /EHs-c-
        $<$<NOT:$<CONFIG:Debug>>:/Oi /Gy /Gw>
    )
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        target_compile_options(vrc_rtt_options INTERFACE /Zc:preprocessor /Zc:throwingNew)
    endif()
    target_link_options(vrc_rtt_options INTERFACE $<$<NOT:$<CONFIG:Debug>>:/OPT:REF /OPT:ICF>)

    if(VRCRTT_LTO AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        target_compile_options(vrc_rtt_options INTERFACE $<$<NOT:$<CONFIG:Debug>>:-flto=thin>)
        target_link_options(vrc_rtt_options INTERFACE $<$<NOT:$<CONFIG:Debug>>:-flto=thin>)
    endif()
    if(VRCRTT_WERROR)
        target_compile_options(vrc_rtt_options INTERFACE /WX)
    endif()
endif()
