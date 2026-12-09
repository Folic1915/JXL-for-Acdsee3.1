cmake_minimum_required(VERSION 3.10)

# -- Project ----------------------------------------------------------
# JPEG XL image decoder plug-in for ACDSee 3.1 / Pro 5 (32-bit).
# Build artifact: ID_JXL.apl (a DLL with .apl extension).
project(JXLPlugin VERSION 1.0.0 LANGUAGES C CXX)

# -- Global settings --------------------------------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(MSVC)
    add_compile_options(/source-charset:utf-8)
else()
    # Keep the final .apl small: allow the linker to drop unused code from
    # libjxl / Highway / skcms, then strip symbols.
    # NOTE: -flto is deliberately NOT used here - it breaks libjxl's
    # hwy_list_targets helper with this MinGW toolchain.
    add_compile_options(-ffunction-sections -fdata-sections)
    add_link_options(-Wl,--gc-sections)
endif()

# -- Options ----------------------------------------------------------
option(DEBUG_JXL_TRACE "Enable JXL trace logging via OutputDebugString" OFF)

# -- libjxl (external source tree, decode-only) -----------------------
set(JPEGXL_PATH "D:/code/AI/libjxl-0.13.0" CACHE PATH "Path to libjxl source")

# Pin libjxl options BEFORE add_subdirectory so its option() calls cannot
# override them. We only need the decoder core, no tools/tests/encoders.
set(BUILD_SHARED_LIBS        OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING            OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_TOOLS      OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_DEVTOOLS   OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_EXAMPLES   OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_BENCHMARK  OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_MANPAGES   OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_DOXYGEN    OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_JNI        OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_PLUGINS    OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_VIEWERS    OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_OPENEXR    OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_TCMALLOC   OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_SJPEG      OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_FUZZERS    OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_TRANSCODE_JPEG OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_BOXES      OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_SKCMS      ON  CACHE BOOL "" FORCE)  # avoid empty lcms submodule
set(HWY_CMAKE_SSE2           ON  CACHE BOOL "" FORCE)  # 32-bit x86 safety

add_subdirectory("${JPEGXL_PATH}" "${CMAKE_BINARY_DIR}/libjxl")

# -- Sub-projects -----------------------------------------------------
add_subdirectory(codec)   # JxlCodec (static) + libjxl
add_subdirectory(plugin)  # ID_JXL.apl   (ACDSee plug-in)
