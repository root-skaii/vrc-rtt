include_guard(GLOBAL)
include(ExternalProject)

set(VRCRTT_WHISPER_TAG "v1.9.6" CACHE STRING "whisper.cpp git tag")
set(VRCRTT_WHISPER_SHARED_ROOT "${CMAKE_SOURCE_DIR}/build/_deps/whisper-${VRCRTT_WHISPER_TAG}")
set(VRCRTT_WHISPER_SRC_DIR     "${VRCRTT_WHISPER_SHARED_ROOT}/whisper-src")
set(VRCRTT_WHISPER_BUILD_DIR   "${VRCRTT_WHISPER_SHARED_ROOT}/build")
set(VRCRTT_WHISPER_STAMP_DIR   "${VRCRTT_WHISPER_SHARED_ROOT}/stamp")
set(VRCRTT_WHISPER_STAGE_DIR   "${VRCRTT_WHISPER_SHARED_ROOT}/stage")

set(_whisper_vulkan OFF)
if(VRCRTT_ENABLE_VULKAN)
    find_package(Vulkan QUIET)
    find_program(_glslc_exe glslc HINTS "$ENV{VULKAN_SDK}/Bin")
    if(Vulkan_FOUND AND _glslc_exe)
        set(_whisper_vulkan ON)
        message(STATUS "vrc-rtt: whisper.cpp Vulkan GPU backend ENABLED (${_glslc_exe})")
    else()
        message(STATUS "vrc-rtt: Vulkan SDK / glslc not found, whisper.cpp will use CPU SIMD backend")
    endif()
endif()

set(_whisper_cuda OFF)
if(VRCRTT_ENABLE_CUDA)
    find_package(CUDAToolkit QUIET)
    if(CUDAToolkit_FOUND)
        set(_whisper_cuda ON)
        message(STATUS "vrc-rtt: whisper.cpp CUDA GPU backend ENABLED (${CUDAToolkit_VERSION})")
    else()
        message(STATUS "vrc-rtt: CUDA Toolkit not found, skipping whisper.cpp CUDA backend")
    endif()
endif()

set(_whisper_local_src "${CMAKE_SOURCE_DIR}/third_party/whisper.cpp")
if(EXISTS "${_whisper_local_src}/CMakeLists.txt")
    set(_whisper_source_args SOURCE_DIR "${_whisper_local_src}")
else()
    set(_whisper_source_args
        GIT_REPOSITORY "https://github.com/ggml-org/whisper.cpp.git"
        GIT_TAG        "${VRCRTT_WHISPER_TAG}"
        GIT_SHALLOW    TRUE
    )
endif()

ExternalProject_Add(whisper_cpp_ext
    PREFIX         "${VRCRTT_WHISPER_SHARED_ROOT}"
    STAMP_DIR      "${VRCRTT_WHISPER_STAMP_DIR}"
    ${_whisper_source_args}
    SOURCE_DIR     "${VRCRTT_WHISPER_SRC_DIR}"
    BINARY_DIR     "${VRCRTT_WHISPER_BUILD_DIR}"
    CMAKE_GENERATOR "Ninja"
    CMAKE_ARGS
        -DCMAKE_BUILD_TYPE=Release
        -DCMAKE_C_COMPILER=cl
        -DCMAKE_CXX_COMPILER=cl
        -DBUILD_SHARED_LIBS=ON
        -DWHISPER_BUILD_TESTS=OFF
        -DWHISPER_BUILD_EXAMPLES=OFF
        -DWHISPER_BUILD_SERVER=OFF
        -DWHISPER_CURL=OFF
        -DWHISPER_SDL2=OFF
        -DGGML_VULKAN=${_whisper_vulkan}
        -DGGML_CUDA=${_whisper_cuda}
        -DGGML_BACKEND_DL=ON
        -DGGML_CPU_ALL_VARIANTS=ON
        -DGGML_NATIVE=OFF
        -DCMAKE_INSTALL_PREFIX=${VRCRTT_WHISPER_STAGE_DIR}
    INSTALL_COMMAND ${CMAKE_COMMAND} -E make_directory "${VRCRTT_WHISPER_STAGE_DIR}/bin"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${VRCRTT_WHISPER_STAGE_DIR}/include"
            COMMAND ${CMAKE_COMMAND}
                    -DSRC_DIR=${VRCRTT_WHISPER_SRC_DIR}
                    -DBUILD_DIR=${VRCRTT_WHISPER_BUILD_DIR}
                    -DSTAGE_DIR=${VRCRTT_WHISPER_STAGE_DIR}
                    -P "${CMAKE_CURRENT_LIST_DIR}/stage_whisper_dlls.cmake"
    BUILD_BYPRODUCTS "${VRCRTT_WHISPER_STAGE_DIR}/bin/whisper.dll"
)

add_library(whisper_headers INTERFACE)
add_dependencies(whisper_headers whisper_cpp_ext)
target_include_directories(whisper_headers INTERFACE "${VRCRTT_WHISPER_STAGE_DIR}/include")
