#!/usr/bin/env bash
# Builds, tests and packs the Linux arm64 app: dist/<package>.tar.gz. Used by .github/workflows/build.yml (in a
# debian:trixie container) and by hand; run it on arm64 Linux from anywhere, after vst/bootstrap.sh.
#
#   vst/dist/linux/package.sh <package name> <version text> <commit>
#
# debian:trixie because it is the first Debian with SDL3 (3.2): the program then runs there and on anything newer. The
# C++ runtime is linked in statically; the newest glibc symbol used is printed below (2.38 on 2026-12-28).
#   apt: git ca-certificates python3 g++ cmake ninja-build pkg-config libsdl3-dev libpipewire-0.3-dev libasound2-dev
#        libsystemd-dev libgles-dev
set -euo pipefail
package="${1:?package name}"; version="${2:?version text}"; commit="${3:?commit}"
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
cd "$root"
build="${BUILD_DIR:-build/linux}"
log=(bash .github/scripts/run-logged.sh)

cmake -S vst/KernAmp/linux -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_EXE_LINKER_FLAGS="-static-libstdc++ -static-libgcc"
bash .github/scripts/check-no-fast-math.sh "$build"     # AGENTS.md hard boundary 3
"${log[@]}" "Linux build" cmake --build "$build"

"${log[@]}" "dsp56kTestRunner Linux arm64" "$(find "$build" -type f -name dsp56kTestRunner -perm -u+x | head -n 1)"
for t in resampler_test input_stage_test rm_net_test rig_files_test rig_library_test ir_convolver_test kipr_compose_test system_status_test; do
  "${log[@]}" "$t" "$build/$t"
done

stage="dist/$package"
rm -rf "$stage"
mkdir -p "$stage"
strip -o "$stage/kernamp" "$build/kernamp"
chmod 755 "$stage/kernamp"
echo "needs:"; objdump -p "$stage/kernamp" | awk '/NEEDED/ {print "  " $2}'
newest="$(objdump -T "$stage/kernamp" | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -n 1)"
echo "newest glibc symbol: $newest"
if objdump -p "$stage/kernamp" | grep -q 'libstdc++'; then echo "::error::kernamp needs libstdc++ (expected it linked in)"; exit 1; fi
cp vst/dist/linux/install.sh vst/KernAmp/linux/kernamp.desktop.in vst/KernAmp/linux/kernamp.png vst/KernAmp/linux/kernamp-tmpfiles.conf "$stage/"
sed -e "s|@VERSION@|$version|" -e "s|@COMMIT@|$commit|" vst/dist/README.txt > "$stage/README.txt"
cp LICENSE "$stage/LICENSE.txt"
tar -C dist --owner=0 --group=0 -czf "dist/$package.tar.gz" "$package"
rm -rf "$stage"
tar tzvf "dist/$package.tar.gz"
sha256sum "dist/$package.tar.gz"
