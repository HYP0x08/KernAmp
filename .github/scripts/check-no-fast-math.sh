#!/usr/bin/env bash
# Fail if a configured build tree compiles anything with fast-math (AGENTS.md hard boundary 3: the emulation must
# stay bit-exact). Run it after `cmake -S ... -B <build-dir>`, before building: it reads the generated project
# files, so it sees the flags of every target, the engine's (engine/dsp56300/source/base.cmake) included.
#
#   bash .github/scripts/check-no-fast-math.sh <build-dir>
#
# Generators: Ninja (*.ninja), Makefiles (flags.make), Xcode (project.pbxproj), Visual Studio (*.vcxproj). Two
# of them rewrite the flags: CMake's Xcode generator turns -Ofast into GCC_OPTIMIZATION_LEVEL = fast (no
# "-Ofast" is left in the project; checked 2026-12-07 with the old base.cmake), and Visual Studio's /fp:fast
# becomes <FloatingPointModel>Fast</FloatingPointModel>. Added 2026-12-07, when the engine's upstream
# -Ofast / /fp:fast were removed; an upstream sync could bring them back.
set -uo pipefail

dir="${1:?usage: check-no-fast-math.sh <build-dir>}"
pattern='-Ofast|-ffast-math|-ffp-model=fast|-funsafe-math-optimizations|-fassociative-math|-freciprocal-math|[/-]fp:fast|FloatingPointModel>Fast|GCC_FAST_MATH = YES|GCC_OPTIMIZATION_LEVEL = fast'

files=()
while IFS= read -r -d '' f; do files+=("$f"); done < <(
  find "$dir" \( -name '*.ninja' -o -name 'flags.make' -o -name 'project.pbxproj' -o -name '*.vcxproj' \) -type f -print0)
if [ "${#files[@]}" -eq 0 ]; then
  echo "::error title=fast-math check::no project files under $dir (configure first)"
  exit 1
fi
# not vacuous: the engine's targets must be among the files read
if ! grep -q -l 'dsp56kEmu' "${files[@]}"; then
  echo "::error title=fast-math check::the engine (dsp56kEmu) is not in the project files under $dir"
  exit 1
fi

hits="$(grep -n -o -E -- "$pattern" "${files[@]}" | sort | uniq -c | sort -rn)"
if [ -n "$hits" ]; then
  echo "$hits"
  msg="fast-math flags in the configured build (AGENTS.md hard boundary 3):"$'\n'"$(echo "$hits" | head -n 20)"
  msg="${msg//'%'/'%25'}"
  msg="${msg//$'\n'/'%0A'}"
  echo "::error title=fast-math check::${msg}"
  exit 1
fi
echo "no fast-math flags in ${#files[@]} project files under $dir"
