#!/bin/sh
# Installs KernAmp for the current user (no root): the program, a launcher entry and an icon.
#   ./install.sh              into ~/.local
#   ./install.sh /some/where  into another prefix
#   ./install.sh --remove [prefix]
# Settings and imported data (~/.config/kernamp) are never touched.
set -eu
here="$(cd "$(dirname "$0")" && pwd)"
remove=0
if [ "${1:-}" = "--remove" ]; then remove=1; shift; fi
prefix="${1:-$HOME/.local}"
id=io.github.hyp0x08.KernAmp
bin="$prefix/bin/kernamp"
desktop="$prefix/share/applications/$id.desktop"
icon="$prefix/share/icons/hicolor/256x256/apps/$id.png"

if [ "$remove" = 1 ]; then
  rm -f "$bin" "$desktop" "$icon"
  echo "KernAmp removed from $prefix (settings kept in ~/.config/kernamp)"
  exit 0
fi

[ "$(uname -m)" = aarch64 ] || { echo "This package is for 64-bit ARM (aarch64); this machine is $(uname -m)." >&2; exit 1; }
missing="$(ldd "$here/kernamp" 2>&1 | grep -E 'not found' || true)"
if [ -n "$missing" ]; then
  echo "Libraries this system lacks:" >&2
  echo "$missing" >&2
  echo "Install them with your distribution's package manager (SDL3 3.2+, PipeWire, ALSA, systemd, OpenGL ES;" >&2
  echo "glibc 2.38+), then run this again." >&2
  exit 1
fi
mkdir -p "$(dirname "$bin")" "$(dirname "$desktop")" "$(dirname "$icon")"
# copy and rename: works while an older KernAmp is running
cp "$here/kernamp" "$bin.new" && chmod 755 "$bin.new" && mv -f "$bin.new" "$bin"
cp "$here/kernamp.png" "$icon"
sed "s|@CMAKE_INSTALL_PREFIX@|$prefix|" "$here/kernamp.desktop.in" > "$desktop"
echo "Installed: $bin"
echo "Start KernAmp from the launcher. First start: MENU > Import, or: $bin --import /path/to/kaos.bin"
