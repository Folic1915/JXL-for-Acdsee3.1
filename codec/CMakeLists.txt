# -- codec/CMakeLists.txt - JxlCodec static library -------------------------
#
# Wraps libjxl's decode-only API. libjxl is added by the top-level CMakeLists
# via add_subdirectory; its targets (jxl, jxl_cms, hwy) are available here.
#

add_library(JxlCodec STATIC
    JxlDecoder.cpp
)

# jxl_dec is the decode-only libjxl library (no encoder code), which keeps the
# plug-in small. jxl_cms provides JxlGetDefaultCms() for XYB -> sRGB output,
# jxl_threads provides the shared parallel runner.
target_link_libraries(JxlCodec PRIVATE
    jxl_dec
    jxl_cms
    jxl_threads
)

# libjxl's public headers live under lib/include (provided by the jxl target),
# but add them explicitly so our own header can be included by the plugin.
target_include_directories(JxlCodec PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_compile_definitions(JxlCodec PUBLIC
    $<$<BOOL:${DEBUG_JXL_TRACE}>:DEBUG_JXL_TRACE=1>
)
