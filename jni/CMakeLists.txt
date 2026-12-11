cmake_minimum_required(VERSION 3.18)

# NDK toolchain setup (prefer -DCMAKE_TOOLCHAIN_FILE=..., else derive from env)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
    if(DEFINED ENV{ANDROID_NDK} AND NOT "$ENV{ANDROID_NDK}" STREQUAL "")
        set(_NDK_ROOT "$ENV{ANDROID_NDK}")
    elseif(DEFINED ENV{ANDROID_NDK_HOME} AND NOT "$ENV{ANDROID_NDK_HOME}" STREQUAL "")
        set(_NDK_ROOT "$ENV{ANDROID_NDK_HOME}")
    elseif(DEFINED ENV{ANDROID_NDK_ROOT} AND NOT "$ENV{ANDROID_NDK_ROOT}" STREQUAL "")
        set(_NDK_ROOT "$ENV{ANDROID_NDK_ROOT}")
    else()
        message(FATAL_ERROR "ANDROID_NDK (or ANDROID_NDK_HOME/ANDROID_NDK_ROOT) must be set to your NDK r26+ path")
    endif()
    set(CMAKE_TOOLCHAIN_FILE "${_NDK_ROOT}/build/cmake/android.toolchain.cmake" CACHE FILEPATH "Android NDK toolchain")
endif()

if(NOT DEFINED ANDROID_ABI)
    set(ANDROID_ABI "arm64-v8a" CACHE STRING "Target ABI")
endif()
if(NOT DEFINED ANDROID_PLATFORM)
    set(ANDROID_PLATFORM "android-24" CACHE STRING "Android API level")
endif()
if(NOT DEFINED ANDROID_STL)
    set(ANDROID_STL "c++_static" CACHE STRING "Android STL")
endif()

project(gles_wallhack LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Output directories
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/libs/${ANDROID_ABI}/zygisk)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/libs/${ANDROID_ABI}/zygisk)

# Compiler flags
set(COMMON_CXX_FLAGS
    -fPIC
    -fvisibility=hidden
    -fno-exceptions
    -fno-rtti
    -ffunction-sections
    -fdata-sections
    -flto=thin
    -Wall
    -Wextra
    -Wno-unused-parameter
    -Wno-missing-field-initializers
    -O2
    -DNDEBUG
)

# Linker flags
set(COMMON_LINK_FLAGS
    -flto=thin
    -Wl,--gc-sections
    -Wl,--exclude-libs,ALL
    -Wl,--strip-all
)

# Zygisk Next header path (passed via -DZYGISK_INCLUDE_DIR=... or searched)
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
    message(FATAL_ERROR "zygisk.hpp not found — pass -DZYGISK_INCLUDE_DIR=<dir> or install Zygisk headers.")
endif()

# Sources
set(SOURCES
    module.cpp
    plt_hook.cpp
    resolver_hook.cpp
    egl_hook.cpp
    payload.cpp
    sig.cpp
    log.cpp
)

# Headers
set(HEADERS
    plt_hook.h
    resolver_hook.h
    egl_hook.h
    payload.h
    sig.h
    log.h
)

# Shared library target
add_library(gles_wallhack SHARED ${SOURCES} ${HEADERS})
target_include_directories(gles_wallhack PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${ZYGISK_INCLUDE_DIR}
)
target_compile_definitions(gles_wallhack PRIVATE LOG_TAG="GLESWH")

# Per-ABI compile options
target_compile_options(gles_wallhack PRIVATE ${COMMON_CXX_FLAGS})
if(ANDROID_ABI STREQUAL "arm64-v8a")
    target_compile_options(gles_wallhack PRIVATE -march=armv8-a)
elseif(ANDROID_ABI STREQUAL "armeabi-v7a")
    target_compile_options(gles_wallhack PRIVATE -march=armv7-a -mfloat-abi=softfp -mfpu=neon)
endif()

target_link_options(gles_wallhack PRIVATE ${COMMON_LINK_FLAGS})
target_link_libraries(gles_wallhack PRIVATE log dl EGL GLESv2)

# Set output name to match zygisk/<abi>.so expectation
set_target_properties(gles_wallhack PROPERTIES
    OUTPUT_NAME "${ANDROID_ABI}"
    PREFIX ""
    SUFFIX ".so"
    ANDROID_SO_UNDEFINED off
)

# Install step: copy to module root zygisk/ directory
install(TARGETS gles_wallhack
    LIBRARY DESTINATION zygisk
    CONFIGURATIONS Release
)

# Custom target to copy .so files to module zygisk/ for packaging
add_custom_target(copy_to_module
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_LIBRARY_OUTPUT_DIRECTORY}/${ANDROID_ABI}.so
        ${CMAKE_SOURCE_DIR}/../zygisk/${ANDROID_ABI}.so
    COMMENT "Copy ${ANDROID_ABI}.so to module zygisk/"
    VERBATIM
)
