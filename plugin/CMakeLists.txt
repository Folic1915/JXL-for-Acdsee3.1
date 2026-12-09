# -- plugin/CMakeLists.txt - ID_JXL.apl (ACDSee plug-in DLL) ----------------
#
# Produces a shared library with .apl extension. Links against JxlCodec and
# Windows GDI32 / USER32 implicitly.
#

project(ID_JXL)

add_library(${PROJECT_NAME} SHARED
    dllmain.cpp
    ID_JXL.cpp
    JxlPlugin.cpp
    res/resources.rc
    ID_JXL.def
)

target_link_libraries(${PROJECT_NAME} PRIVATE
    JxlCodec
)

target_include_directories(${PROJECT_NAME} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
)

set_target_properties(${PROJECT_NAME} PROPERTIES
    VERSION ${CMAKE_PROJECT_VERSION}
    SUFFIX  ".apl"
    PREFIX  ""   # no "lib" prefix (MinGW adds it by default; MSVC does not)
)

# Make the plug-in self-contained: no MinGW runtime DLLs are required on the
# target machine (matches the original MSVC build's behaviour).
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_link_options(${PROJECT_NAME} PRIVATE
        -static-libgcc
        -static-libstdc++
        -static            # also fold in libwinpthread (libjxl uses threads)
        -s                 # strip symbols from the shipped .apl
    )
endif()
