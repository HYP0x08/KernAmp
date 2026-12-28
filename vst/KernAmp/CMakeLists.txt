cmake_minimum_required(VERSION 3.15)
project(KernAmp VERSION 0.2.0)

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
set(KERNAMP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set(DSP56300_DIR "${KERNAMP_ROOT}/engine/dsp56300" CACHE PATH "dsp56300 source root")

if(NOT TARGET dsp56kEmu)
  add_subdirectory("${DSP56300_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/dsp56300")
endif()

add_library(kempercore_z STATIC "${KERNAMP_ROOT}/core/KemperCore.cpp")
target_compile_features(kempercore_z PUBLIC cxx_std_17)
target_include_directories(kempercore_z PUBLIC
  "${KERNAMP_ROOT}/core"
  "${DSP56300_DIR}/source/dsp56kEmu"
)
target_link_libraries(kempercore_z PUBLIC dsp56kEmu dsp56kBase asmjit $<TARGET_NAME_IF_EXISTS:vtuneSdk>)

# Front-panel logic (firmware resource readers, rig file reader, panel model). No firmware data is
# compiled in: everything is read at runtime from the user's own unpacked update (BYOF).
# The LCD rasteriser draws with pixel fonts (Pixel Operator and m5x7, both CC0 -- resources/fonts); embed them.
# Roboto (the panel's UI font) is embedded too and loaded from memory when the resource lookup fails:
# iPlug2 finds Windows font resources by stripping quote characters that rc.exe keeps in the resource
# name, which llvm-rc (cross build) does not write -- the panel then had no text on Windows.
set(_lcd_font_cpp "${CMAKE_CURRENT_BINARY_DIR}/generated/panel_fonts.cpp")
set(_lcd_fonts PixelOperator8 PixelOperator PixelOperator-Bold m5x7 Roboto-Regular)
set(_lcd_regen FALSE)
foreach(_f ${_lcd_fonts})
  if(NOT EXISTS "${_lcd_font_cpp}" OR "${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts/${_f}.ttf" IS_NEWER_THAN "${_lcd_font_cpp}")
    set(_lcd_regen TRUE)
  endif()
endforeach()
if(_lcd_regen)
  set(_src "#include <cstddef>\n")
  set(_i 0)
  foreach(_f ${_lcd_fonts})
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts/${_f}.ttf" _hex HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _bytes "${_hex}")
    string(APPEND _src "static const unsigned char f${_i}[] = {${_bytes}};\n")
    math(EXPR _i "${_i} + 1")
  endforeach()
  string(APPEND _src "extern const unsigned char* const kLcdFonts[4] = {f0, f1, f2, f3};\n")
  string(APPEND _src "extern const unsigned char* const kUiFontData = f4;\nextern const int kUiFontSize = (int)sizeof(f4);\n")
  file(WRITE "${_lcd_font_cpp}" "${_src}")
endif()

add_library(kernamp_panel STATIC
  "${_lcd_font_cpp}"
  panel/LcdRaster.cpp
  panel/ArmDisplay.cpp
  panel/FirmwareUi.cpp
  panel/Kipr.cpp
  panel/MiniSqlite.cpp
  panel/Performances.cpp
  panel/PerfBank.cpp
  panel/MidiAssign.cpp
  panel/RigLibrary.cpp
  panel/PanelModel.cpp
)
target_include_directories(kernamp_panel PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(kernamp_panel PRIVATE "${IPLUG2_DIR}/Dependencies/IGraphics/NanoVG/src")   # stb_truetype.h
set_target_properties(kernamp_panel PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
if(MSVC)
  set_property(TARGET kernamp_panel PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# ---------------------------------------------------------------------------
# The plugin: standalone APP (fast debug loop) + VST3 (Ableton target).
# ---------------------------------------------------------------------------
iplug_add_plugin(${PROJECT_NAME}
  FORMATS APP VST3
  LINK kempercore_z kernamp_panel
  SOURCES
    KernAmp.cpp
    HostRate.cpp
    HostRate.h
    IrConvolver.cpp
    IrConvolver.h
    Dsp24.h
    panel/RackEngine.cpp
    panel/RackEngine.h
    panel/RackPanel.cpp
    panel/RigManagerView.cpp
    panel/DspInfoView.cpp
    panel/EffectButtonsView.cpp
    panel/RackPanel.h
    KernAmp.h
    KernAmpConfig.cpp
    KernAmpConfig.h
    resources/resource.h
    ${IPLUG2_DIR}/WDL/fft.c   # WDL FFT -- required by the spectrum analyzer (ISpectrumSender)
  RESOURCES
    resources/fonts/Roboto-Regular.ttf
)

# the firmware import (kaos.bin -> firmware folder + factory rigs)
foreach(_t ${PROJECT_NAME}-app ${PROJECT_NAME}-vst3)
  if(TARGET ${_t})
    target_link_libraries(${_t} PRIVATE kernamp_firmware)
  endif()
endforeach()

# Windows: redraw from WM_TIMER, not iPlug2's VSYNC thread (2026-11-20, owner: in a Windows host, with two or more
# instances and the transport running, the panel kept animating but took no clicks). The VSYNC thread posts
# WM_VBLANK to each editor window on every vertical blank, and Windows hands out posted messages BEFORE mouse and
# keyboard input (PeekMessage: sent, posted, input, sent, WM_PAINT, WM_TIMER). One window skips the vblanks it was
# late for, which leaves the queue empty now and then; with two editor windows on the host's UI thread drawing
# slower than a vblank (the whole panel redraws ~30 times a second for the PWM lights, the emulated DSPs take the
# CPU while playing), each draw outlasts the next vblank, a WM_VBLANK is always waiting, and input never comes
# out of the queue. WM_TIMER is only generated when the queue is empty, so input always goes first.
# IGRAPHICS_DISABLE_VSYNC is iPlug2's own switch (IGraphicsWin.cpp); it is compiled into each plugin target
# (an INTERFACE source that does not include config.h), so it is set on the targets, not in config.h.
if(WIN32)
  foreach(_t ${PROJECT_NAME}-app ${PROJECT_NAME}-vst3)
    if(TARGET ${_t})
      target_compile_definitions(${_t} PRIVATE IGRAPHICS_DISABLE_VSYNC)
    endif()
  endforeach()
endif()

# Embed Windows resources (the Roboto font) into the VST3 too. iPlug2's iplug_add_plugin only
# compiles resources/main.rc into the APP target -- the VST3 gets no embedded font, so LoadFont
# fails in-host and text does not render (the UI looks all-black). Add the .rc to the VST3 here.
if(WIN32 AND TARGET ${PROJECT_NAME}-vst3)
  set(_zrc "${CMAKE_CURRENT_SOURCE_DIR}/resources/main.rc")
  set_source_files_properties("${_zrc}" PROPERTIES
    COMPILE_FLAGS "/I\"${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts\" /I\"${CMAKE_CURRENT_SOURCE_DIR}/resources\"")
  target_sources(${PROJECT_NAME}-vst3 PRIVATE "${_zrc}")
endif()

# Update-file (kaos.bin) unpacker, used by the plugin's firmware import; kaos_probe compares it with
# tools/kaos_unpack.py.
add_library(kernamp_firmware STATIC update/KaosPackage.cpp update/FirmwareImport.cpp update/DspSegments.cpp)
target_include_directories(kernamp_firmware PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(kernamp_firmware PUBLIC kernamp_panel)
set_target_properties(kernamp_firmware PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
if(MSVC)
  set_property(TARGET kernamp_firmware PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
add_executable(kaos_probe tests/kaos_probe.cpp)   # also: kaos_probe --import <kaos.bin> <base-dir>
target_link_libraries(kaos_probe PRIVATE kernamp_firmware)
set_target_properties(kaos_probe PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# Headless panel-logic check: prints LCD/LED state for a firmware dir + rig (no DAW, no GUI).
add_executable(panel_probe tests/panel_probe.cpp)
target_link_libraries(panel_probe PRIVATE kernamp_panel)
set_target_properties(panel_probe PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# Headless audio smoke test -- drives the same engine against a caller-supplied segDir + rig
# stream (no embedded data). No DAW needed.
add_executable(kernamp_smoke tests/smoke.cpp)
target_include_directories(kernamp_smoke PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(kernamp_smoke PRIVATE kempercore_z)
set_target_properties(kernamp_smoke PROPERTIES
  CXX_STANDARD 17
  CXX_STANDARD_REQUIRED ON
  CXX_EXTENSIONS OFF
)

# Engine speed check through RackEngine (portable; BYOF data at run time).
add_executable(dsp_bench tests/dsp_bench.cpp panel/RackEngine.cpp)
target_link_libraries(dsp_bench PRIVATE kernamp_panel kempercore_z)
target_include_directories(dsp_bench PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(dsp_bench PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
if(MSVC)
  set_property(TARGET dsp_bench PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  target_compile_definitions(dsp_bench PRIVATE _USE_MATH_DEFINES NOMINMAX)
endif()

# The Profiler's analog guitar input (InputStage.h): inverse of the firmware's measured input response, headroom, NaN. No data needed.
add_executable(input_stage_test tests/input_stage_test.cpp)
target_include_directories(input_stage_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(input_stage_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
if(MSVC)
  set_property(TARGET input_stage_test PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  target_compile_definitions(input_stage_test PRIVATE NOMINMAX)
endif()

# Host rate <-> 44.1 kHz conversion (HostRate.cpp): response, aliasing, imaging, block-size independence. No data needed.
add_executable(resampler_test tests/resampler_test.cpp HostRate.cpp)
target_include_directories(resampler_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(resampler_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
if(MSVC)
  set_property(TARGET resampler_test PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  target_compile_definitions(resampler_test PRIVATE _USE_MATH_DEFINES NOMINMAX)
endif()

# End-to-end panel <-> engine test through RackEngine (BYOF data required at run time; see the file).
# Library view file operations (rename / edit tags / copy / move / trash / favourites) and amp + cabinet composing: no firmware needed.
add_executable(rig_files_test tests/rig_files_test.cpp panel/RackEngine.cpp)
target_link_libraries(rig_files_test PRIVATE kernamp_panel kempercore_z)
target_include_directories(rig_files_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(rig_files_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
add_executable(kipr_compose_test tests/kipr_compose_test.cpp)
target_link_libraries(kipr_compose_test PRIVATE kernamp_panel)
target_include_directories(kipr_compose_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(kipr_compose_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
add_executable(rack_e2e tests/rack_e2e.cpp panel/RackEngine.cpp)
target_link_libraries(rack_e2e PRIVATE kernamp_panel kempercore_z)
target_include_directories(rack_e2e PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(rack_e2e PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# Several engines in one process (one per plugin instance): each renders bit-identically alone and next
# to another (BYOF data required at run time; see the file).
add_executable(multi_e2e tests/multi_e2e.cpp panel/RackEngine.cpp)
target_link_libraries(multi_e2e PRIVATE kernamp_panel kempercore_z)
target_include_directories(multi_e2e PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(multi_e2e PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# PROFILER mode end to end: profile two "reference amps" through Send/Return, store, reload, compare (BYOF data).
add_executable(profile_e2e tests/profile_e2e.cpp panel/RackEngine.cpp)
target_link_libraries(profile_e2e PRIVATE kernamp_panel kempercore_z)
target_include_directories(profile_e2e PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(profile_e2e PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# Rig Manager over the network (net/): the plugin answers RM's discovery and serves its protocol3 session
# (research/rm_net/PROTOCOL.md). rm_server runs the same device headless over a firmware folder and a rig
# folder; rm_net_test checks discovery, GateKeeper and protocol3 against RM's recorded bytes (no firmware
# or rig data needed). Windows too since 2026-11-19: Winsock + GetAdaptersAddresses behind net/RmSocket.*
# (what differs there and why: the header comment of net/RmSocket.h).
add_library(kernamp_net STATIC net/RmCbor.cpp net/RmDevice.cpp net/RmSession.cpp net/RmServer.cpp net/RmSocket.cpp
  net/RmFolderBackend.cpp)
target_include_directories(kernamp_net PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(kernamp_net PUBLIC kernamp_panel)
set_target_properties(kernamp_net PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
find_package(Threads REQUIRED)
target_link_libraries(kernamp_net PUBLIC Threads::Threads)
if(WIN32)
  target_link_libraries(kernamp_net PUBLIC ws2_32 iphlpapi)
endif()
add_executable(rm_server tests/rm_server.cpp)
target_link_libraries(rm_server PRIVATE kernamp_net)
set_target_properties(rm_server PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
# rig_library_test: the Rig Manager view's folder tree (panel/RigLibrary), no firmware, no iPlug2
add_executable(rig_library_test tests/rig_library_test.cpp panel/RigLibrary.cpp)
target_include_directories(rig_library_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(rig_library_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

# ir_convolver_test: the impulse-response cabinet (IrConvolver.cpp): against direct convolution, zero latency, WAV formats, IR loading. No data needed.
add_executable(ir_convolver_test tests/ir_convolver_test.cpp IrConvolver.cpp HostRate.cpp)
target_include_directories(ir_convolver_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(ir_convolver_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)

add_executable(rm_net_test tests/rm_net_test.cpp)
target_link_libraries(rm_net_test PRIVATE kernamp_net)
set_target_properties(rm_net_test PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
if(MSVC)
  foreach(_t kernamp_net rm_server rm_net_test)
    set_property(TARGET ${_t} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  endforeach()
endif()
# the plugin's side (net/RmLink: RackEngine <-> the server), only in the plugin targets
foreach(_t ${PROJECT_NAME}-app ${PROJECT_NAME}-vst3)
  if(TARGET ${_t})
    target_sources(${_t} PRIVATE net/RmLink.cpp)
    target_link_libraries(${_t} PRIVATE kernamp_net)
    target_compile_definitions(${_t} PRIVATE KERNAMP_RIGMANAGER_NET=1)
  endif()
endforeach()

# USB/IP export of a software Profiler MK1 USB device (USB librarian bring-up). POSIX sockets: not on
# Windows yet. Descriptors come from the user's unpacked update at run time (see usb/KemperUsbDevice.h).
if(NOT WIN32)
  add_executable(kernamp_usbip usb/kernamp_usbip.cpp usb/UsbIpServer.cpp usb/KemperUsbDevice.cpp)
  set_target_properties(kernamp_usbip PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
  find_package(Threads REQUIRED)
  target_link_libraries(kernamp_usbip PRIVATE Threads::Threads)
endif()
