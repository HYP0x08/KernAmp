#!/usr/bin/env python3
# KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
# Copyright (C) 2026 KernAmp contributors. GPLv3 or later (see LICENSE).
"""Keep KernAmp's version number the same everywhere it is written down.

The plug-in's version lives in six files: vst/KernAmp/config.h (PLUG_VERSION_STR / PLUG_VERSION_HEX, what
hosts see), the project() lines of vst/KernAmp/CMakeLists.txt and vst/KernAmp/linux/CMakeLists.txt, the two
Info.plist files of the macOS bundles and the Windows version resource (main.rc). Before 2026-12-07 they disagreed (0.1.0, 1.0.0 and 0.0.1).

    tools/set_version.py 0.2.0           write 0.2.0 into all of them
    tools/set_version.py --check         all files agree? prints the version, exit 1 if not
    tools/set_version.py --check 0.2.0   ... and the version is 0.2.0 (CI: the release tag v0.2.0)

Versions are MAJOR.MINOR.PATCH (each 0..255 for the minor and patch, as PLUG_VERSION_HEX packs them).
Standard library only.
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VST = os.path.join(ROOT, "vst", "KernAmp")
CONFIG_H = os.path.join(VST, "config.h")
CMAKE = os.path.join(VST, "CMakeLists.txt")
CMAKE_LINUX = os.path.join(VST, "linux", "CMakeLists.txt")
PLISTS = [os.path.join(VST, "resources", n) for n in ("KernAmp-VST3-Info.plist", "KernAmp-macOS-Info.plist")]
RC = os.path.join(VST, "resources", "main.rc")

VERSION_RE = re.compile(r"^(\d+)\.(\d+)\.(\d+)$")


def parse(v):
    m = VERSION_RE.match(v)
    if not m:
        raise SystemExit("version must be MAJOR.MINOR.PATCH, got %r" % v)
    major, minor, patch = (int(x) for x in m.groups())
    if major > 0xFFFF or minor > 0xFF or patch > 0xFF:
        raise SystemExit("version %s does not fit PLUG_VERSION_HEX (major <= 65535, minor / patch <= 255)" % v)
    return major, minor, patch


def hexof(v):
    major, minor, patch = parse(v)
    return "0x%08X" % ((major << 16) | (minor << 8) | patch)


# (file, regex with one group per version occurrence, how to write the version into it)
def rules(v=None):
    major, minor, patch = parse(v) if v else (0, 0, 0)
    return [
        (CONFIG_H, re.compile(r'(#define PLUG_VERSION_STR ")([^"]*)(")'), lambda: v),
        (CONFIG_H, re.compile(r"(#define PLUG_VERSION_HEX )(0x[0-9A-Fa-f]+)()"), lambda: hexof(v)),
        (CMAKE, re.compile(r"(project\(KernAmp VERSION )([0-9.]+)(\))"), lambda: v),
        (CMAKE_LINUX, re.compile(r"(project\(KernAmpLinux VERSION )([0-9.]+)( )"), lambda: v),
    ] + [
        (p, re.compile(r"(<key>%s</key>\s*<string>)([^<]*)(</string>)" % key), lambda: v)
        for p in PLISTS for key in ("CFBundleShortVersionString", "CFBundleVersion")
    ] + [
        (p, re.compile(r"(<key>CFBundleGetInfoString</key>\s*<string>KernAmp v)([0-9.]+)( )"), lambda: v)
        for p in PLISTS
    ] + [
        (RC, re.compile(r"(FILEVERSION )([0-9, ]+)(\n)"), lambda: "%d,%d,%d,0" % (major, minor, patch)),
        (RC, re.compile(r"(PRODUCTVERSION )([0-9, ]+)(\n)"), lambda: "%d,%d,%d,0" % (major, minor, patch)),
        (RC, re.compile(r'(VALUE "FileVersion", ")([^"]*)(")'), lambda: v),
        (RC, re.compile(r'(VALUE "ProductVersion", ")([^"]*)(")'), lambda: v),
    ]


def read(path):
    with open(path, "r", encoding="utf-8", newline="") as f:
        return f.read()


def found(text, rx, path):
    hits = rx.findall(text)
    if len(hits) != 1:
        raise SystemExit("%s: expected one match of %s, found %d" % (os.path.relpath(path, ROOT), rx.pattern, len(hits)))
    return hits[0][1]


def check(want=None):
    current = found(read(CONFIG_H), rules("0.0.0")[0][1], CONFIG_H)
    parse(current)
    bad = []
    for path, rx, value in rules(current):
        have = found(read(path), rx, path)
        need = value()
        if have.replace(" ", "") != need.replace(" ", ""):
            bad.append("%s: %r, expected %r" % (os.path.relpath(path, ROOT), have, need))
    if want is not None and want != current:
        bad.append("config.h says %s, expected %s" % (current, want))
    for b in bad:
        print("version mismatch: " + b, file=sys.stderr)
    if bad:
        return 1
    print(current)
    return 0


def write(v):
    parse(v)
    texts = {}
    for path, rx, value in rules(v):
        text = texts.get(path) or read(path)
        found(text, rx, path)
        texts[path] = rx.sub(lambda m: m.group(1) + value() + m.group(3), text)
    for path, text in texts.items():
        with open(path, "w", encoding="utf-8", newline="") as f:
            f.write(text)
    return check(v)


def main(argv):
    if len(argv) >= 1 and argv[0] == "--check" and len(argv) <= 2:
        return check(argv[1] if len(argv) == 2 else None)
    if len(argv) == 1 and not argv[0].startswith("-"):
        return write(argv[0])
    print(__doc__.strip(), file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
