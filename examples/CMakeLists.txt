cmake_minimum_required(VERSION 3.15)
project(kernamp_examples VERSION 0.1.0 LANGUAGES CXX)

set(DSP56300_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../engine/dsp56300" CACHE PATH "dsp56300 source root")
set(CORE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../core" CACHE PATH "kempercore source root")

if(NOT TARGET kempercore)
    add_subdirectory("${CORE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/core")
endif()

add_executable(kernamp_render render.cpp)
target_link_libraries(kernamp_render PRIVATE kempercore dsp56kEmu dsp56kBase asmjit $<TARGET_NAME_IF_EXISTS:vtuneSdk>)
if(NOT WIN32)
    target_link_libraries(kernamp_render PRIVATE pthread dl)
endif()
target_include_directories(kernamp_render PRIVATE
    "${CORE_DIR}"
    "${DSP56300_DIR}/source/dsp56kEmu"
)
set_target_properties(kernamp_render PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)
