cmake_minimum_required(VERSION 3.18)
project(gles_wallhack LANGUAGES CXX)

# NDK toolchain setup
if(NOT DEFINED ENV{ANDROID_NDK} AND NOT DEFINED ENV{ANDROID_NDK_HOME} AND NOT DEFINED ENV{ANDROID_NDK_ROOT})
    message(FATAL_ERROR "ANDROID_NDK (or ANDROID_NDK_HOME/ANDROID_NDK_ROOT) must be set to your NDK r26+ path")
endif()

set(CMAKE_ANDROID_NDK $ENV{ANDROID_NDK} $ENV{ANDROID_NDK_HOME} $ENV{ANDROID_NDK_ROOT})
set(CMAKE_SYSTEM_NAME Android)
set(CMAKE_SYSTEM_VERSION 24)  # Android 7.0+ API level; module runs on 15/16 but NDK min API
set(CMAKE_ANDROID_ARCH_ABI arm64-v8a)  # default, overridden by -DANDROID_ABI
set(CMAKE_ANDROID_STL_TYPE c++_static)
set(CMAKE_ANDROID_NDK_TOOLCHAIN_VERSION clang)

# Build both ABIs if not explicitly set
if(NOT CMAKE_ANDROID_ARCH_ABI)
    set(CMAKE_ANDROID_ARCH_ABI "arm64-v8a;armeabi-v7a" CACHE STRING "Target ABIs" FORCE)
endif()

# Output directories
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/libs/${ANDROID_ABI})
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/libs/${ANDROID_ABI})

# Compiler flags
set(COMMON_CXX_FLAGS
    "-fPIC"
    "-fvisibility=hidden"
    "-fno-exceptions"
    "-fno-rtti"
    "-ffunction-sections"
    "-fdata-sections"
    "-Wall"
    "-Wextra"
    "-Wno-unused-parameter"
    "-Wno-missing-field-initializers"
    "-O2"
    "-DNDEBUG"
    "-DLOG_TAG=\\\"GLESWH\\\""
)

# arm64-v8a specific
set(ARM64_CXX_FLAGS "${COMMON_CXX_FLAGS} -march=armv8-a")
# armeabi-v7a specific
set(ARM32_CXX_FLAGS "${COMMON_CXX_FLAGS} -march=armv7-a -mfloat-abi=softfp -mfpu=neon")

# Linker flags
set(COMMON_LINK_FLAGS
    "-Wl,--gc-sections"
    "-Wl,--exclude-libs,ALL"
    "-Wl,--strip-all"
    "-llog"
    "-ldl"
    "-lEGL"
    "-lGLESv2"
)

# Zygisk Next header path (expected at $NDK/toolchains/llvm/prebuilt/.../sysroot/usr/include/zygisk.hpp
# or provided locally. We'll search common locations.
find_path(ZYGISK_INCLUDE_DIR zygisk.hpp
    PATHS
    ${CMAKE_ANDROID_NDK}/toolchains/llvm/prebuilt/*/sysroot/usr/include
    ${CMAKE_ANDROID_NDK}/toolchains/llvm/prebuilt/*/sysroot/usr/include/zygisk
    ${CMAKE_SOURCE_DIR}/../../zygisk-next/include
    /usr/include
    DOC "Path to zygisk.hpp"
)
if(ZYGISK_INCLUDE_DIR)
    message(STATUS "Found zygisk.hpp at ${ZYGISK_INCLUDE_DIR}")
else()
    message(WARNING "zygisk.hpp not found — Zygisk module will not compile. Install Zygisk Next headers.")
endif()

# Sources
set(SOURCES
    module.cpp
    loader.cpp
    resolver_hook.cpp
    egl_hook.cpp
    payload.cpp
    sig.cpp
    log.cpp
)

# Headers
set(HEADERS
    loader.h
    resolver_hook.h
    egl_hook.h
    payload.h
    sig.h
    log.h
)

# Shared library target
add_library(gles_wallhack SHARED ${SOURCES} ${HEADERS})
target_include_directories(gles_wallhack PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
if(ZYGISK_INCLUDE_DIR)
    target_include_directories(gles_wallhack PRIVATE ${ZYGISK_INCLUDE_DIR})
endif()

# Per-ABI compile options
target_compile_options(gles_wallhack PRIVATE
    $<$<ANDROID_ABI_STREQUAL:arm64-v8a>:${ARM64_CXX_FLAGS}>
    $<$<ANDROID_ABI_STREQUAL:armeabi-v7a>:${ARM32_CXX_FLAGS}>
)

target_link_options(gles_wallhack PRIVATE ${COMMON_LINK_FLAGS})

# Set output name to match zygisk/<abi>.so expectation
set_target_properties(gles_wallhack PROPERTIES
    OUTPUT_NAME "zygisk/${ANDROID_ABI}"
    PREFIX ""
    SUFFIX ".so"
    ANDROID_SO_UNDEFINED off
)

# Install step: copy to module root zygisk/ directory
# (Run: cmake --install <build> --prefix <module_root>)
install(TARGETS gles_wallhack
    LIBRARY DESTINATION zygisk
    CONFIGURATIONS Release
)

# Custom target to copy .so files to module zygisk/ for packaging
add_custom_target(copy_to_module
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_LIBRARY_OUTPUT_DIRECTORY}/zygisk/${ANDROID_ABI}.so
        ${CMAKE_SOURCE_DIR}/../zygisk/${ANDROID_ABI}.so
    COMMENT "Copy ${ANDROID_ABI}.so to module zygisk/"
    VERBATIM
)

# Build both ABIs with a single command hint
message(STATUS "=== Build both ABIs ===")
message(STATUS "mkdir build-arm64 && cd build-arm64 && cmake -DANDROID_ABI=arm64-v8a .. && cmake --build . --config Release")
message(STATUS "mkdir build-armv7  && cd build-armv7  && cmake -DANDROID_ABI=armeabi-v7a .. && cmake --build . --config Release")
