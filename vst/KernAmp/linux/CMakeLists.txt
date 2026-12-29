# KernAmp on Linux (2026-12-28): the engine, the panel logic and the headless tools without iPlug2, whose CMake
# scripts and platform layer have no Linux support at the pinned version. First target: a phone running Arch Linux
# ARM (Snapdragon 8 Gen 2). ../CMakeLists.txt (macOS / Windows, iPlug2) is not used here and does not know this file.
#
#   cmake -S vst/KernAmp/linux -B <build> -G Ninja -DCMAKE_BUILD_TYPE=Release
#   cmake --build <build>
cmake_minimum_required(VERSION 3.15)
project(KernAmpLinux VERSION 0.2.2 LANGUAGES C CXX)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
find_package(Threads REQUIRED)
# Plain char is unsigned on Linux/ARM and signed on every platform KernAmp was developed and tested on (macOS arm64,
# x86-64). iPlug2's WDL refuses to compile without this; everything else here must behave as it does there.
add_compile_options(-fsigned-char)

get_filename_component(KA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)          # vst/KernAmp
get_filename_component(KERNAMP_ROOT "${KA_DIR}/../.." ABSOLUTE)
set(IPLUG2_DIR "${KA_DIR}/../iPlug2" CACHE PATH "iPlug2 checkout (vst/bootstrap.sh)")
set(STB_DIR "${IPLUG2_DIR}/Dependencies/IGraphics/NanoVG/src" CACHE PATH "folder with stb_truetype.h")

add_subdirectory("${KERNAMP_ROOT}/engine/dsp56300" "${CMAKE_CURRENT_BINARY_DIR}/dsp56300")

add_library(kempercore_z STATIC "${KERNAMP_ROOT}/core/KemperCore.cpp")
target_include_directories(kempercore_z PUBLIC "${KERNAMP_ROOT}/core" "${KERNAMP_ROOT}/engine/dsp56300/source/dsp56kEmu")
target_link_libraries(kempercore_z PUBLIC dsp56kEmu dsp56kBase asmjit $<TARGET_NAME_IF_EXISTS:vtuneSdk> Threads::Threads)

# The fonts are compiled in, as in ../CMakeLists.txt.
set(_font_cpp "${CMAKE_CURRENT_BINARY_DIR}/generated/panel_fonts.cpp")
set(_src "#include <cstddef>\n")
set(_i 0)
foreach(_f PixelOperator8 PixelOperator PixelOperator-Bold m5x7 Roboto-Regular)
  file(READ "${KA_DIR}/resources/fonts/${_f}.ttf" _hex HEX)
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _bytes "${_hex}")
  string(APPEND _src "static const unsigned char f${_i}[] = {${_bytes}};\n")
  math(EXPR _i "${_i} + 1")
endforeach()
string(APPEND _src "extern const unsigned char* const kLcdFonts[4] = {f0, f1, f2, f3};\n")
string(APPEND _src "extern const unsigned char* const kUiFontData = f4;\nextern const int kUiFontSize = (int)sizeof(f4);\n")
file(GENERATE OUTPUT "${_font_cpp}" CONTENT "${_src}")

add_library(kernamp_panel STATIC "${_font_cpp}"
  ${KA_DIR}/panel/LcdRaster.cpp ${KA_DIR}/panel/ArmDisplay.cpp ${KA_DIR}/panel/FirmwareUi.cpp
  ${KA_DIR}/panel/Kipr.cpp ${KA_DIR}/panel/MiniSqlite.cpp ${KA_DIR}/panel/Performances.cpp
  ${KA_DIR}/panel/PerfBank.cpp ${KA_DIR}/panel/MidiAssign.cpp ${KA_DIR}/panel/RigLibrary.cpp ${KA_DIR}/panel/PanelModel.cpp)
target_include_directories(kernamp_panel PUBLIC "${KA_DIR}" PRIVATE "${STB_DIR}")

add_library(kernamp_firmware STATIC
  ${KA_DIR}/update/KaosPackage.cpp ${KA_DIR}/update/FirmwareImport.cpp ${KA_DIR}/update/DspSegments.cpp)
target_link_libraries(kernamp_firmware PUBLIC kernamp_panel)

add_library(kernamp_rack STATIC ${KA_DIR}/panel/RackEngine.cpp ${KA_DIR}/HostRate.cpp)
target_link_libraries(kernamp_rack PUBLIC kernamp_panel kempercore_z)

# headless tools and tests (the same sources as on the other platforms)
add_executable(kaos_probe ${KA_DIR}/tests/kaos_probe.cpp)
target_link_libraries(kaos_probe PRIVATE kernamp_firmware)
foreach(_t dsp_bench rack_e2e multi_e2e profile_e2e resampler_test input_stage_test rig_files_test kipr_compose_test rig_library_test ir_convolver_test)
  add_executable(${_t} ${KA_DIR}/tests/${_t}.cpp)
  target_link_libraries(${_t} PRIVATE kernamp_rack)
endforeach()
target_sources(ir_convolver_test PRIVATE ${KA_DIR}/IrConvolver.cpp)
add_executable(system_status_test ${KA_DIR}/tests/system_status_test.cpp SystemStatus.cpp)
target_include_directories(system_status_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(system_status_test PRIVATE Threads::Threads)

# ---------------------------------------------------------------------------
# The app: the plug-in class on iPlug2's core and IGraphics, with this folder's platform layer (SDL3 / OpenGL ES 3
# window, ALSA + PipeWire audio, raw MIDI). Needs vst/iPlug2 with vst/patches applied (vst/bootstrap.sh) and SDL3,
# PipeWire, ALSA, libsystemd and GLES development files. KERNAMP_APP=OFF builds the tools only.
# ---------------------------------------------------------------------------
option(KERNAMP_APP "Build the app (needs iPlug2, SDL3, PipeWire, ALSA)" ON)
if(KERNAMP_APP)
  find_package(SDL3 REQUIRED CONFIG)
  find_package(ALSA REQUIRED)
  find_path(PIPEWIRE_INC pipewire/pipewire.h PATH_SUFFIXES pipewire-0.3 REQUIRED)
  find_path(SPA_INC spa/param/audio/format-utils.h PATH_SUFFIXES spa-0.2 REQUIRED)
  find_library(PIPEWIRE_LIB pipewire-0.3 REQUIRED)
  find_path(SYSTEMD_INC systemd/sd-bus.h REQUIRED)
  find_library(SYSTEMD_LIB systemd REQUIRED)
  find_library(GLES_LIB GLESv2 REQUIRED)
  set(IG ${IPLUG2_DIR}/IGraphics)
  set(IP ${IPLUG2_DIR}/IPlug)

  # iPlug2, only what the app uses
  add_library(iplug2_linux STATIC
    ${IP}/IPlugAPIBase.cpp ${IP}/IPlugParameter.cpp ${IP}/IPlugPluginBase.cpp ${IP}/IPlugProcessor.cpp ${IP}/IPlugTimer.cpp
    ${IG}/IControl.cpp ${IG}/IGraphics.cpp ${IG}/IGraphicsEditorDelegate.cpp ${IG}/Controls/IControls.cpp
    ${IG}/Controls/IPopupMenuControl.cpp ${IG}/Controls/ITextEntryControl.cpp ${IG}/Drawing/IGraphicsNanoVG.cpp
    ${IPLUG2_DIR}/Dependencies/IGraphics/NanoVG/src/nanovg.c ${IPLUG2_DIR}/WDL/fft.c
    IPlugAPP.cpp IGraphicsLinux.cpp)
  target_include_directories(iplug2_linux PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"   # first: IPlugAPP.h and IGraphicsLinux.h replace iPlug2's
    "${KA_DIR}" ${IP} ${IP}/Extras ${IPLUG2_DIR}/WDL ${IG} ${IG}/Controls ${IG}/Drawing ${IG}/Extras ${IG}/Platforms
    ${IPLUG2_DIR}/Dependencies/IGraphics/NanoVG/src ${IPLUG2_DIR}/Dependencies/IGraphics/NanoSVG/src
    ${IPLUG2_DIR}/Dependencies/IGraphics/STB)
  target_compile_definitions(iplug2_linux PUBLIC APP_API IPLUG_EDITOR=1 IPLUG_DSP=1 NOMINMAX IGRAPHICS_NANOVG IGRAPHICS_GLES3
    $<$<NOT:$<CONFIG:Debug>>:NDEBUG>)
  target_compile_options(iplug2_linux PUBLIC -Wno-deprecated-declarations -Wno-multichar)
  target_link_libraries(iplug2_linux PUBLIC SDL3::SDL3 ${GLES_LIB} Threads::Threads)

  add_library(kernamp_net STATIC ${KA_DIR}/net/RmCbor.cpp ${KA_DIR}/net/RmDevice.cpp ${KA_DIR}/net/RmSession.cpp
    ${KA_DIR}/net/RmServer.cpp ${KA_DIR}/net/RmSocket.cpp ${KA_DIR}/net/RmFolderBackend.cpp)
  target_link_libraries(kernamp_net PUBLIC kernamp_panel Threads::Threads)

  add_executable(kernamp main.cpp AudioIo.cpp MidiIn.cpp SpeedTest.cpp SpeedTestView.cpp AudioSettingsView.cpp SystemStatus.cpp
    ${KA_DIR}/KernAmp.cpp ${KA_DIR}/KernAmpConfig.cpp ${KA_DIR}/IrConvolver.cpp ${KA_DIR}/panel/RackPanel.cpp ${KA_DIR}/panel/TouchPanel.cpp
    ${KA_DIR}/panel/TouchRigList.cpp ${KA_DIR}/panel/RigManagerView.cpp
    ${KA_DIR}/panel/DspInfoView.cpp ${KA_DIR}/panel/EffectButtonsView.cpp ${KA_DIR}/net/RmLink.cpp)
  target_compile_definitions(kernamp PRIVATE KERNAMP_RIGMANAGER_NET=1)
  target_include_directories(kernamp PRIVATE ${PIPEWIRE_INC} ${SPA_INC} ${SYSTEMD_INC})
  target_link_libraries(kernamp PRIVATE iplug2_linux kernamp_rack kernamp_firmware kernamp_net ALSA::ALSA ${PIPEWIRE_LIB} ${SYSTEMD_LIB})

  add_executable(rm_net_test ${KA_DIR}/tests/rm_net_test.cpp)
  target_link_libraries(rm_net_test PRIVATE kernamp_net)
endif()

# cmake --install <build> --component kernamp --prefix ~/.local     (just the app, its launcher entry and icon)
if(KERNAMP_APP)
  set(_id io.github.hyp0x08.KernAmp)   # the Wayland app id (main.cpp), so the compositor matches window and launcher
  install(TARGETS kernamp RUNTIME DESTINATION bin COMPONENT kernamp)
  install(FILES kernamp.png DESTINATION share/icons/hicolor/256x256/apps RENAME ${_id}.png COMPONENT kernamp)
  install(CODE "configure_file(\"${CMAKE_CURRENT_SOURCE_DIR}/kernamp.desktop.in\" \"\${CMAKE_INSTALL_PREFIX}/share/applications/${_id}.desktop\" @ONLY)"
    COMPONENT kernamp)
endif()
