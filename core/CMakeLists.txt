cmake_minimum_required(VERSION 3.15)
project(kempercore VERSION 0.1.0 LANGUAGES CXX)

# dsp56kEmu: use the engine/dsp56300/ tree (sibling of this directory's parent). When building
# standalone (not as a subdirectory of dsp56300), add it so its targets are available.
set(DSP56300_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../engine/dsp56300" CACHE PATH "dsp56300 source root")

if(NOT TARGET dsp56kEmu)
    add_subdirectory("${DSP56300_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/dsp56300")
endif()

add_library(kempercore STATIC KemperCore.cpp KemperCore.h)

target_include_directories(kempercore PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

target_link_libraries(kempercore PRIVATE dsp56kEmu)

# dsp56kEmu exports its include dir as .../source/ (so consumers use "dsp56kEmu/dsp.h").
# KemperCore.cpp uses bare includes ("dsp.h") matching that convention, so add
# the dsp56kEmu source dir directly.
target_include_directories(kempercore PRIVATE "${DSP56300_DIR}/source/dsp56kEmu")

set_target_properties(kempercore PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)

# ---- Shared library with a C ABI, for consumers that need a plain C/FFI boundary
# instead of linking C++ directly (e.g. a non-C++ plugin host, or a scripting-language
# prototype). Not linked into kempercore; a separate target so a static-link consumer's
# build stays untouched.
option(KEMPERCORE_BUILD_C_ABI "Build libkempercore_c.so (extern \"C\" ABI for FFI consumers)" ON)
if(KEMPERCORE_BUILD_C_ABI)
    add_library(kempercore_c SHARED KemperCoreC.cpp KemperCoreC.h KemperCore.cpp KemperCore.h)
    target_include_directories(kempercore_c PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_include_directories(kempercore_c PRIVATE "${DSP56300_DIR}/source/dsp56kEmu")
    target_link_libraries(kempercore_c PRIVATE dsp56kEmu dsp56kBase asmjit $<TARGET_NAME_IF_EXISTS:vtuneSdk>)
    if(NOT WIN32)
        target_link_libraries(kempercore_c PRIVATE pthread dl)
    endif()
    set_target_properties(kempercore_c PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        CXX_VISIBILITY_PRESET hidden
        POSITION_INDEPENDENT_CODE ON
        OUTPUT_NAME kempercore_c
    )
endif()
