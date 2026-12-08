# Cross-compile the plugin for Windows from macOS / Linux with clang-cl + lld-link and a Microsoft
# CRT + Windows SDK laid out by `xwin splat` (https://github.com/Jake-Shadle/xwin; you accept
# Microsoft's license when you run it). Not the reference build -- the Windows build verified on
# Windows uses Visual Studio (see AGENTS.md); use this when no Windows machine is at hand.
#
#   xwin --accept-license --arch x86_64 splat --output <xwin-dir>
#   cmake -S vst/KernAmp -B <build> -G Ninja -DCMAKE_BUILD_TYPE=Release \
#         -DCMAKE_TOOLCHAIN_FILE=vst/cmake/WindowsCrossClangCl.cmake -DXWIN_DIR=<xwin-dir> \
#         [-DLLVM_BIN=<dir with clang-cl, lld-link, llvm-rc, llvm-lib, llvm-mt>] [-DXWIN_ARCH=x86_64|aarch64]
#   cmake --build <build> --target KernAmp-vst3
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_VERSION 10.0)

set(XWIN_DIR "" CACHE PATH "output directory of `xwin splat`")
set(XWIN_ARCH "x86_64" CACHE STRING "x86_64 or aarch64")
# try_compile projects re-read this file without the cache: hand the settings down
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES XWIN_DIR XWIN_ARCH LLVM_BIN)
if(NOT XWIN_DIR)
  message(FATAL_ERROR "set -DXWIN_DIR=<xwin splat output>")
endif()
if(NOT LLVM_BIN)
  foreach(_d /opt/homebrew/opt/llvm/bin /usr/local/opt/llvm/bin /usr/lib/llvm/bin)
    if(EXISTS "${_d}/clang-cl")
      set(LLVM_BIN "${_d}")
      break()
    endif()
  endforeach()
endif()
set(LLVM_BIN "${LLVM_BIN}" CACHE PATH "LLVM tools (clang-cl, lld-link, llvm-rc, llvm-lib, llvm-mt)")
find_program(_LLD_LINK lld-link HINTS "${LLVM_BIN}" /opt/homebrew/opt/lld/bin /usr/local/opt/lld/bin REQUIRED)

if(XWIN_ARCH STREQUAL "aarch64")
  set(CMAKE_SYSTEM_PROCESSOR ARM64)
  set(_triple aarch64-pc-windows-msvc)
else()
  set(CMAKE_SYSTEM_PROCESSOR AMD64)
  set(_triple x86_64-pc-windows-msvc)
endif()

set(CMAKE_C_COMPILER "${LLVM_BIN}/clang-cl")
set(CMAKE_CXX_COMPILER "${LLVM_BIN}/clang-cl")
set(CMAKE_RC_COMPILER "${LLVM_BIN}/llvm-rc")
set(CMAKE_AR "${LLVM_BIN}/llvm-lib")
set(CMAKE_MT "${LLVM_BIN}/llvm-mt")
set(CMAKE_LINKER "${_LLD_LINK}")
set(CMAKE_C_COMPILER_TARGET ${_triple})
set(CMAKE_CXX_COMPILER_TARGET ${_triple})

# headers / libraries from the xwin layout (case-insensitive aliases are symlinked by xwin)
set(_inc "/imsvc ${XWIN_DIR}/crt/include /imsvc ${XWIN_DIR}/sdk/include/ucrt /imsvc ${XWIN_DIR}/sdk/include/um /imsvc ${XWIN_DIR}/sdk/include/shared /imsvc ${XWIN_DIR}/sdk/include/winrt")
set(CMAKE_C_FLAGS_INIT "--target=${_triple} ${_inc}")
set(CMAKE_CXX_FLAGS_INIT "--target=${_triple} ${_inc} /EHsc")
set(CMAKE_RC_FLAGS_INIT "-I${XWIN_DIR}/sdk/include/um -I${XWIN_DIR}/sdk/include/shared")
set(_lib "/libpath:${XWIN_DIR}/crt/lib/${XWIN_ARCH} /libpath:${XWIN_DIR}/sdk/lib/um/${XWIN_ARCH} /libpath:${XWIN_DIR}/sdk/lib/ucrt/${XWIN_ARCH}")
set(CMAKE_EXE_LINKER_FLAGS_INIT "${_lib}")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "${_lib}")
set(CMAKE_MODULE_LINKER_FLAGS_INIT "${_lib}")

# a cross build has no Windows plug-in folder to copy into
set(IPLUG_DEPLOY_PLUGINS OFF CACHE BOOL "Deploy built plugins to system directories")

# static CRT, like the Visual Studio build (-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>" CACHE STRING "")
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
