cmake_minimum_required(VERSION 3.15)
project(Zamphenom VERSION 0.1.0)

# Honor CMAKE_MSVC_RUNTIME_LIBRARY for OUR targets (kempercore_z) so they match iPlug2's /MT
# static runtime (iPlug2.cmake sets it). Without CMP0091 NEW the runtime falls back to the
# /MD default in CMAKE_CXX_FLAGS and the link fails with RuntimeLibrary mismatches.
if(MSVC)
  cmake_policy(SET CMP0091 NEW)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# iPlug2 lives alongside this project (cloned via vst/bootstrap.sh).
if(NOT DEFINED IPLUG2_DIR)
  set(IPLUG2_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../iPlug2" CACHE PATH "iPlug2 root directory")
endif()

include(${IPLUG2_DIR}/iPlug2.cmake)
find_package(iPlug2 REQUIRED)

# ---------------------------------------------------------------------------
# kempercore: the shared DSP engine, built from source against the sibling
# engine/dsp56300 tree (same layout as examples/CMakeLists.txt).
# ---------------------------------------------------------------------------
set(ZAMPHENOM_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set(DSP56300_DIR "${ZAMPHENOM_ROOT}/engine/dsp56300" CACHE PATH "dsp56300 source root")

if(NOT TARGET dsp56kEmu)
  add_subdirectory("${DSP56300_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/dsp56300")
endif()

add_library(kempercore_z STATIC "${ZAMPHENOM_ROOT}/core/KemperCore.cpp")
target_compile_features(kempercore_z PUBLIC cxx_std_17)
target_include_directories(kempercore_z PUBLIC
  "${ZAMPHENOM_ROOT}/core"
  "${DSP56300_DIR}/source/dsp56kEmu"
)
target_link_libraries(kempercore_z PUBLIC dsp56kEmu dsp56kBase asmjit vtuneSdk)

# ---------------------------------------------------------------------------
# The plugin: standalone APP (fast debug loop) + VST3 (Ableton target).
# ---------------------------------------------------------------------------
iplug_add_plugin(${PROJECT_NAME}
  FORMATS APP VST3
  LINK kempercore_z
  SOURCES
    Zamphenom.cpp
    Zamphenom.h
    ZamphenomConfig.cpp
    ZamphenomConfig.h
    resources/resource.h
    ${IPLUG2_DIR}/WDL/fft.c   # WDL FFT -- required by the spectrum analyzer (ISpectrumSender)
  RESOURCES
    resources/fonts/Roboto-Regular.ttf
)

# Embed Windows resources (the Roboto font) into the VST3 too. iPlug2's iplug_add_plugin only
# compiles resources/main.rc into the APP target -- the VST3 gets no embedded font, so LoadFont
# fails in-host and text does not render (the UI looks all-black). Add the .rc to the VST3 here.
if(WIN32 AND TARGET ${PROJECT_NAME}-vst3)
  set(_zrc "${CMAKE_CURRENT_SOURCE_DIR}/resources/main.rc")
  set_source_files_properties("${_zrc}" PROPERTIES
    COMPILE_FLAGS "/I\"${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts\" /I\"${CMAKE_CURRENT_SOURCE_DIR}/resources\"")
  target_sources(${PROJECT_NAME}-vst3 PRIVATE "${_zrc}")
endif()

# Headless audio smoke test -- drives the same engine against a caller-supplied segDir + rig
# stream (no embedded data). No DAW needed.
add_executable(zamphenom_smoke tests/smoke.cpp)
target_include_directories(zamphenom_smoke PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(zamphenom_smoke PRIVATE kempercore_z)
set_target_properties(zamphenom_smoke PROPERTIES
  CXX_STANDARD 17
  CXX_STANDARD_REQUIRED ON
  CXX_EXTENSIONS OFF
)
