#!/usr/bin/env bash
# Bootstrap the VST prototype's external dependencies.
#
# iPlug2 and the Steinberg VST3 SDK are NOT vendored in this repo (they are gitignored).
# This script fetches them at PINNED versions so a clean checkout builds reproducibly.
#
# Recorded toolchain (the environment this was validated on, 2026-08-14):
#   - Windows x64, Visual Studio 2026 Community
#   - MSVC toolset 14.51.36231 (cl 19.51)
#   - CMake 4.3.1 (bundled with VS: Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin)
#   - CMake generator: "Visual Studio 18 2026", -A x64
#
# Pinned dependency versions:
readonly IPLUG2_COMMIT="5c2df9dce3f5258acfeff3846a6a9563f382212c"   # 2026-08-01
readonly IPLUG2_REPO="https://github.com/iPlug2/iPlug2.git"
readonly VST3_SDK_REPO="https://github.com/steinbergmedia/vst3sdk.git"
readonly VST3_SDK_TAG="v3.8.1_build_84"                             # commit 3cdf9ca5

set -euo pipefail

# Paths derived from this script's location (project is relocatable).
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IPLUG2_DIR="$HERE/iPlug2"
SDK_DIR="$IPLUG2_DIR/Dependencies/IPlug/VST3_SDK"

echo "== iPlug2 =="
if [ ! -d "$IPLUG2_DIR/.git" ]; then
  echo "Cloning iPlug2 -> $IPLUG2_DIR"
  git clone "$IPLUG2_REPO" "$IPLUG2_DIR"
  git -C "$IPLUG2_DIR" checkout "$IPLUG2_COMMIT"
else
  have="$(git -C "$IPLUG2_DIR" rev-parse HEAD)"
  echo "iPlug2 present at $have (pinned: $IPLUG2_COMMIT)"
fi

echo "== VST3 SDK =="
# iPlug2's Scripts/cmake/VST3.cmake expects the SDK unpacked at:
#   Dependencies/IPlug/VST3_SDK/{base,pluginterfaces,public.sdk}/...
# A fresh iPlug2 checkout ships only a README stub there. NOTE: VST3.cmake only checks that
# the DIRECTORY exists (not its contents), so an empty stub silently disables VST3 — we must
# ensure the sources are actually present (validated below).
if [ ! -f "$SDK_DIR/base/source/fstring.cpp" ]; then
  echo "Fetching Steinberg VST3 SDK ($VST3_SDK_TAG) -> $SDK_DIR"
  tmp="$SDK_DIR.clone"
  rm -rf "$tmp"
  git clone --recursive --depth 1 --branch "$VST3_SDK_TAG" "$VST3_SDK_REPO" "$tmp"
  rm -rf "$SDK_DIR"
  mv "$tmp" "$SDK_DIR"
else
  echo "VST3 SDK already present at $SDK_DIR"
fi

echo "== Validating the source files VST3.cmake references =="
missing=0
for f in \
  base/source/baseiids.cpp base/source/fdebug.cpp base/source/fobject.cpp \
  base/source/fstring.cpp base/source/updatehandler.cpp base/thread/source/flock.cpp \
  pluginterfaces/base/funknown.cpp pluginterfaces/base/ustring.cpp pluginterfaces/base/coreiids.cpp \
  public.sdk/source/common/pluginview.cpp public.sdk/source/common/commoniids.cpp \
  public.sdk/source/vst/vstbus.cpp public.sdk/source/vst/vstcomponent.cpp \
  public.sdk/source/vst/vstcomponentbase.cpp public.sdk/source/vst/vstinitiids.cpp \
  public.sdk/source/vst/vstparameters.cpp public.sdk/source/vst/vstsinglecomponenteffect.cpp \
  public.sdk/source/main/pluginfactory.cpp public.sdk/source/main/dllmain.cpp ; do
  if [ ! -f "$SDK_DIR/$f" ]; then echo "  MISSING: $f"; missing=$((missing+1)); fi
done
if [ "$missing" -ne 0 ]; then
  echo "ERROR: $missing SDK source file(s) missing — SDK/iPlug2 version mismatch." >&2
  exit 1
fi

echo "OK — dependencies ready. Build the plugin with CMake + the 'Visual Studio 18 2026' generator."
