#!/usr/bin/env python3
"""kaos_unpack.py - Decode and unpack a Kemper UBERKAOS kaos.bin into components.

Pipeline: decode the LFSR cipher (see kaos_decode.py), then split the payload
frames into their named components (CPUVx/profiler.bin, nanoboot.bin, ESP32
firmware, factory.db SQLite, X/*.xml, ...).

Frame body layout (after the 5-byte `BA DA 55 02 00` marker):
    [15-byte binary header][tag bytes ... 0x00][name\\0][zero padding][payload]

Usage:
    python3 kaos_unpack.py <kaos.bin> [output_dir]
"""
import sys, os, re
import kaos_decode

NAME_RE = re.compile(rb'[\x20-\x7e/]{4,}')


HEADER_LEN = 15


def _parse_name(body):
    """Read the name structurally: [15-byte header][tag bytes ... 0x00][name\\0].

    The 15-byte binary header can contain bytes that happen to form printable, path-like runs
    (seen in practice: "=.;'!" in 14.2.2's X/buildinfo.xml frame, "`x:/" in 14.2.1's
    CPUV3/nanoboot.bin frame), so the name must not be searched for inside it.
    """
    head = bytes(body[:64])
    tags_end = head.find(b"\x00", HEADER_LEN)
    if tags_end < 0:
        return None, None
    name_end = head.find(b"\x00", tags_end + 1)
    if name_end < 0:
        return None, None
    raw = head[tags_end + 1:name_end]
    if len(raw) < 4 or not NAME_RE.fullmatch(raw):
        return None, None
    return raw.decode("latin1"), name_end


def _pick_name(body):
    """Choose the component name from the frame header (prefer path-like runs)."""
    name, end = _parse_name(body)
    if name is not None:
        return name, end
    # Fallback heuristic for headers that don't follow the documented layout.
    cands = [(m.start(), m.group()) for m in NAME_RE.finditer(body[:64])]
    if not cands:
        return None, None
    for start, g in cands:
        s = g.decode("latin1")
        if "/" in s or "." in s:
            return s, start + len(g)
    start, g = max(cands, key=lambda c: len(c[1]))
    return g.decode("latin1"), start + len(g)


def unpack(path, outdir):
    data = open(path, "rb").read()
    out, bounds, init = kaos_decode.decode(data)
    os.makedirs(outdir, exist_ok=True)
    manifest = []
    written = set()   # destination paths written in this run
    for (F, G) in bounds:
        body = out[F + 5:G]
        name, name_end = _pick_name(body)
        if name is None:
            name, name_end = f"unnamed_{F:08x}.bin", 15
        # Exact payload size comes from the 24-bit big-endian field at header
        # offset 8. Never trim trailing bytes heuristically: 0xFF is the CBOR
        # "break" code and 0x00 is a valid CBOR/binary byte, so rstrip() would
        # silently corrupt payloads that legitimately end with them.
        size = int.from_bytes(bytes(body[8:11]), "big")
        if not 0 < size <= len(body):
            continue
        payload = bytes(body[len(body) - size:])
        # A header can yield a garbage name (e.g. "`x:/"). Left unchecked it is created
        # as a directory and the following open() raises IsADirectoryError, aborting the
        # whole unpack — which is how the 14.2.1 tree ended up missing every frame after
        # the bad one, including all of B/. Fall back to a positional name instead.
        safe = name.strip().replace("\\", "/").lstrip("/")
        dest = os.path.join(outdir, safe)
        if not os.path.basename(safe) or os.path.isdir(dest):
            safe = f"unnamed_{F:08x}.bin"
            dest = os.path.join(outdir, safe)
        # The package can carry two components with the same name (14.2.x: two F/factory.db,
        # 3.3 MB and 1.1 MB). Writing both to one path kept only the last; keep every one:
        # the second becomes "<name>.2", and so on.
        if dest in written:
            n = 2
            while f"{dest}.{n}" in written:
                n += 1
            dest = f"{dest}.{n}"
            safe = os.path.relpath(dest, outdir)
        written.add(dest)
        os.makedirs(os.path.dirname(dest) or outdir, exist_ok=True)
        with open(dest, "wb") as fh:
            fh.write(payload)
        manifest.append((F, name, len(payload), payload[:4]))
    return manifest


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(1)
    path = sys.argv[1]
    outdir = sys.argv[2] if len(sys.argv) > 2 else path.rsplit(".", 1)[0] + "_components"
    man = unpack(path, outdir)
    print(f"unpacked {len(man)} components into {outdir}/")
    for F, name, sz, magic in man:
        print(f"  @0x{F:08x}  {sz:9d}  {magic.hex():8s}  {name}")


if __name__ == "__main__":
    main()
