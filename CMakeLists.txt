cmake_minimum_required(VERSION 3.24)

project(reshade_android VERSION 1.0.1 LANGUAGES C CXX ASM)

if(NOT ANDROID)
    message(FATAL_ERROR "ReShade Android must be cross-compiled with the Android NDK toolchain (arm64-v8a, NDK r27).")
endif()

if(NOT CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a")
    message(FATAL_ERROR "Only arm64-v8a is supported (POCO X7 Pro / Mali-G720).")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
set(CMAKE_CXX_FLAGS_RELEASE "-O2 -DNDEBUG -g0")
set(CMAKE_C_FLAGS_RELEASE "-O2 -DNDEBUG -g0")

add_compile_definitions(
    VK_NO_PROTOTYPES
    RESHADE_ANDROID_VERSION="1.0.1"
)

add_compile_options(
    -Wall
    -Wextra
    -Wno-unused-parameter
    -Wno-missing-field-initializers
    -fdata-sections
    -ffunction-sections
)

add_link_options(
    -Wl,--gc-sections
    -Wl,--exclude-libs,ALL
    -Wl,-z,max-page-size=16384
)

include(FetchContent)
set(FETCHCONTENT_QUIET OFF)

# ---------------------------------------------------------------------------
# ReShade FX parser / preprocessor / code generators (crosire/reshade v6.9.1)
# ---------------------------------------------------------------------------
FetchContent_Declare(
    reshade
    URL https://github.com/crosire/reshade/archive/refs/tags/v6.9.1.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR _no_cmake
)

# ---------------------------------------------------------------------------
# Dear ImGui v1.91.9b
# ---------------------------------------------------------------------------
FetchContent_Declare(
    imgui
    URL https://github.com/ocornut/imgui/archive/refs/tags/v1.91.9b.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR _no_cmake
)

# ---------------------------------------------------------------------------
# ShadowHook (ByteDance android-inline-hook), pinned commit
# ---------------------------------------------------------------------------
FetchContent_Declare(
    shadowhook
    URL https://github.com/bytedance/android-inline-hook/archive/6db881581301733d1a305d21f37b6596a3bf5912.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR _no_cmake
)

# ---------------------------------------------------------------------------
# SPIRV-Headers (for ReShade's SPIR-V codegen headers)
# ---------------------------------------------------------------------------
FetchContent_Declare(
    spirv_headers
    URL https://github.com/KhronosGroup/SPIRV-Headers/archive/refs/tags/vulkan-sdk-1.4.341.0.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR _no_cmake
)

# ---------------------------------------------------------------------------
# glslang (GLSL 450 -> SPIR-V)
# ---------------------------------------------------------------------------
set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)
set(ENABLE_GLSLANG_JS OFF CACHE BOOL "" FORCE)
set(ENABLE_GLSLANG_INSTALL OFF CACHE BOOL "" FORCE)
set(ENABLE_HLSL OFF CACHE BOOL "" FORCE)
set(ENABLE_OPT OFF CACHE BOOL "" FORCE)
set(ENABLE_PCH OFF CACHE BOOL "" FORCE)
set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(BUILD_EXTERNAL OFF CACHE BOOL "" FORCE)
set(ALLOW_EXTERNAL_SPIRV_TOOLS OFF CACHE BOOL "" FORCE)
set(BUILD_WERROR OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    glslang
    URL https://github.com/KhronosGroup/glslang/archive/refs/tags/vulkan-sdk-1.4.341.0.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)

# ---------------------------------------------------------------------------
# SPIRV-Cross (SPIR-V -> GLSL ES 3.20)
# ---------------------------------------------------------------------------
set(SPIRV_CROSS_STATIC ON CACHE BOOL "" FORCE)
set(SPIRV_CROSS_SHARED OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_CLI OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_ENABLE_GLSL ON CACHE BOOL "" FORCE)
set(SPIRV_CROSS_ENABLE_HLSL OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_ENABLE_MSL OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_ENABLE_CPP OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_ENABLE_REFLECT OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_ENABLE_C_API OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_ENABLE_UTIL OFF CACHE BOOL "" FORCE)
set(SPIRV_CROSS_SKIP_INSTALL ON CACHE BOOL "" FORCE)
set(SPIRV_CROSS_WERROR OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    spirv_cross
    URL https://github.com/KhronosGroup/SPIRV-Cross/archive/refs/tags/vulkan-sdk-1.4.341.0.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)

FetchContent_MakeAvailable(reshade imgui shadowhook spirv_headers glslang spirv_cross)

message(STATUS "ReShade FX source: ${reshade_SOURCE_DIR}")
message(STATUS "glslang source:    ${glslang_SOURCE_DIR}")
message(STATUS "SPIRV-Cross source:${spirv_cross_SOURCE_DIR}")

# ---------------------------------------------------------------------------
# ReShade FX library (standalone FX preprocessor/parser/codegen from ReShade)
# ---------------------------------------------------------------------------
add_library(reshadefx STATIC
    ${reshade_SOURCE_DIR}/source/effect_expression.cpp
    ${reshade_SOURCE_DIR}/source/effect_lexer.cpp
    ${reshade_SOURCE_DIR}/source/effect_parser_exp.cpp
    ${reshade_SOURCE_DIR}/source/effect_parser_stmt.cpp
    ${reshade_SOURCE_DIR}/source/effect_preprocessor.cpp
    ${reshade_SOURCE_DIR}/source/effect_symbol_table.cpp
    ${reshade_SOURCE_DIR}/source/effect_codegen_glsl.cpp
    ${reshade_SOURCE_DIR}/source/effect_codegen_spirv.cpp
)
target_include_directories(reshadefx
    PUBLIC
        ${reshade_SOURCE_DIR}/source
        ${reshade_SOURCE_DIR}/include
    PRIVATE
        ${spirv_headers_SOURCE_DIR}/include/spirv/unified1
)
target_compile_options(reshadefx PRIVATE
    -Wno-unused-parameter -Wno-sign-compare -Wno-switch -Wno-c++11-narrowing
    # ReShade's lexer needs floating-point std::from_chars, which NDK r27's
    # libc++ does not implement yet. This header supplies the overload.
    -include ${CMAKE_CURRENT_SOURCE_DIR}/src/compat/charconv_compat.hpp
)

# ---------------------------------------------------------------------------
# SHADOWHOOK static library (sh_jni.c is deliberately excluded so it does not
# export a conflicting JNI_OnLoad)
# ---------------------------------------------------------------------------
set(SH_ROOT ${shadowhook_SOURCE_DIR}/shadowhook/src/main/cpp)
file(GLOB SHADOWHOOK_SOURCES
    ${SH_ROOT}/*.c
    ${SH_ROOT}/arch/arm64/*.c
    ${SH_ROOT}/arch/arm64/*.S
    ${SH_ROOT}/common/*.c
    ${SH_ROOT}/third_party/xdl/*.c
    ${SH_ROOT}/third_party/bsd/*.c
    ${SH_ROOT}/third_party/lss/*.c
)
list(FILTER SHADOWHOOK_SOURCES EXCLUDE REGEX "/sh_jni\\.c$")
# Do not fail shadowhook_init() when the bionic linker hook is unsupported
# (Android 16/17): only address-based hooks on already loaded GL libraries are used.
list(APPEND SHADOWHOOK_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/gl/shadowhook_compat.c)
set_source_files_properties(${SH_ROOT}/shadowhook.c
    PROPERTIES COMPILE_DEFINITIONS "sh_linker_init=ra_shadowhook_linker_init_skip")
add_library(shadowhook STATIC ${SHADOWHOOK_SOURCES})
target_include_directories(shadowhook
    PUBLIC ${SH_ROOT}/include
    PRIVATE
        ${SH_ROOT}
        ${SH_ROOT}/arch/arm64
        ${SH_ROOT}/common
        ${SH_ROOT}/third_party/xdl
        ${SH_ROOT}/third_party/bsd
        ${SH_ROOT}/third_party/lss
)
target_compile_features(shadowhook PRIVATE c_std_11)
target_compile_options(shadowhook PRIVATE -Os -ffunction-sections -fdata-sections -w)
target_link_libraries(shadowhook PUBLIC log)

# ---------------------------------------------------------------------------
# Dear ImGui + backends
# ---------------------------------------------------------------------------
add_library(imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_android.cpp
)
target_include_directories(imgui
    PUBLIC
        ${imgui_SOURCE_DIR}
        ${imgui_SOURCE_DIR}/backends
)
target_compile_definitions(imgui PUBLIC VK_NO_PROTOTYPES IMGUI_IMPL_VULKAN_NO_PROTOTYPES)
target_link_libraries(imgui PUBLIC android log dl)
target_compile_options(imgui PRIVATE -Wno-unused-parameter -Wno-missing-field-initializers -Wno-deprecated-declarations)

# ---------------------------------------------------------------------------
# Core: config, logging, real ReShade FX compiler, effect runtime, ImGui UI,
# JNI overlay bridge
# ---------------------------------------------------------------------------
if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/src/android/overlay_dex.inc)
    message(FATAL_ERROR "src/android/overlay_dex.inc is missing. Run scripts/build_overlay_dex.sh before CMake configure (the CI workflow does this automatically).")
endif()

add_library(reshade_core STATIC
    src/core/log.cpp
    src/core/config.cpp
    src/core/image.cpp
    src/core/fx_compiler.cpp
    src/core/engine.cpp
    src/core/ui.cpp
    src/android/overlay.cpp
)
target_include_directories(reshade_core
    PUBLIC src
    PRIVATE third_party/stb
)
target_link_libraries(reshade_core
    PUBLIC
        reshadefx
        glslang::glslang
        glslang::glslang-default-resource-limits
        spirv-cross-glsl
        spirv-cross-core
        imgui
        android
        log
        dl
)

# ---------------------------------------------------------------------------
# OpenGL ES interception and renderer backend
# ---------------------------------------------------------------------------
add_library(reshade_gles STATIC
    src/gl/gl_loader.cpp
    src/gl/gl_renderer.cpp
    src/gl/gl_hooks.cpp
)
target_include_directories(reshade_gles PUBLIC src)
target_link_libraries(reshade_gles
    PUBLIC
        reshade_core
        shadowhook
        EGL
        GLESv3
        android
        log
        dl
)
target_compile_options(reshade_gles PRIVATE -Wno-unused-parameter)

# ---------------------------------------------------------------------------
# Vulkan renderer (shared by hooks and the real Vulkan layer)
# ---------------------------------------------------------------------------
add_library(reshade_vk_core STATIC
    src/vk/vk_loader.cpp
    src/vk/vk_renderer.cpp
)
target_include_directories(reshade_vk_core PUBLIC src)
target_link_libraries(reshade_vk_core
    PUBLIC
        reshade_core
        android
        log
        dl
)
target_compile_options(reshade_vk_core PRIVATE -Wno-unused-parameter)

add_library(reshade_vk_hooks STATIC
    src/vk/vk_hooks.cpp
)
target_include_directories(reshade_vk_hooks PUBLIC src)
target_link_libraries(reshade_vk_hooks
    PUBLIC
        reshade_vk_core
        shadowhook
        android
        log
        dl
)
target_compile_options(reshade_vk_hooks PRIVATE -Wno-unused-parameter)

# ---------------------------------------------------------------------------
# Standalone shared library: libreshade_android.so
# (JNI_OnLoad + __attribute__((constructor)), manual APK injection)
# ---------------------------------------------------------------------------
add_library(reshade_android SHARED
    src/entry/reshade_android.cpp
)
target_include_directories(reshade_android PRIVATE src)
target_link_libraries(reshade_android
    PRIVATE
        reshade_gles
        reshade_vk_hooks
        reshade_core
        shadowhook
        EGL
        GLESv3
        android
        log
        dl
        m
)
set_target_properties(reshade_android PROPERTIES
    OUTPUT_NAME "reshade_android"
    LINKER_LANGUAGE CXX
)

# ---------------------------------------------------------------------------
# Zygisk module library: libzygisk_reshade.so (packaged as zygisk/arm64-v8a.so)
# ---------------------------------------------------------------------------
add_library(zygisk_reshade SHARED
    src/entry/zygisk_module.cpp
)
target_include_directories(zygisk_reshade PRIVATE src third_party/zygisk)
target_link_libraries(zygisk_reshade
    PRIVATE
        reshade_gles
        reshade_vk_hooks
        reshade_core
        shadowhook
        EGL
        GLESv3
        android
        log
        dl
        m
)
set_target_properties(zygisk_reshade PROPERTIES
    OUTPUT_NAME "zygisk_reshade"
    LINKER_LANGUAGE CXX
)

# ---------------------------------------------------------------------------
# Real loadable Vulkan layer: libVkLayer_reshade_android.so
# ---------------------------------------------------------------------------
add_library(VkLayer_reshade_android SHARED
    src/vk/vk_layer.cpp
)
target_include_directories(VkLayer_reshade_android PRIVATE src)
target_link_libraries(VkLayer_reshade_android
    PRIVATE
        reshade_vk_core
        reshade_core
        android
        log
        dl
        m
)
set_target_properties(VkLayer_reshade_android PROPERTIES
    OUTPUT_NAME "VkLayer_reshade_android"
    PREFIX "lib"
    LINKER_LANGUAGE CXX
)

# Stage static FX assets in the build tree (configure-time copy avoids
# concurrent POST_BUILD copies racing between the two shared targets).
foreach(_asset_dir shaders textures presets)
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${_asset_dir})
        file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/${_asset_dir} DESTINATION ${CMAKE_BINARY_DIR}/reshade)
    endif()
endforeach()
