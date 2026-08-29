#!/usr/bin/env python3
"""extract_dsp_bootstrap.py - Pull the two DSP56720 core boot-stage loaders out of a
decoded 14.2.1 ARM firmware image (profiler.bin, after kaos_unpack.py).

These are the tiny programs the ARM streams into each DSP core's P-memory at boot to bring
it up far enough to receive the rest of its code over the same link. They are stored as
plain, uncompressed data inside the ARM binary at fixed file offsets and can be read out
directly -- no ARM code execution needed.

IMPORTANT SCOPE NOTE: this gives you the two boot-stage loaders only. It does NOT give you
the DSP engine program itself (the amp/effects code that actually processes audio) -- that
is transmitted to the DSP by the ARM firmware at runtime and is not stored anywhere in the
image as a plain, directly-readable block. Zamphenom does not include a way to derive it from
a firmware update file; see dsp_segments/1421/MANIFEST.md5 for the list of DSP segment files
(name + hash) the engine actually needs, which you must obtain and verify yourself.

Usage:
    python3 extract_dsp_bootstrap.py <profiler-14.2.1.bin> [output_dir]
"""
import struct
import sys
import os

# (name, file offset, expected word count) -- 14.2.1 only. A different firmware version
# needs different offsets; this tool does not attempt to locate them automatically.
BOOTSTRAPS_1421 = [
    ("core0_bootstrap", 0xAD101C, 790),
    ("core1_bootstrap", 0xAD2C78, 1030),
]


def extract(fw: bytes, file_offset: int):
    count, load = struct.unpack_from("<II", fw, file_offset)
    words = struct.unpack_from("<%dI" % count, fw, file_offset + 8)
    payload = bytearray()
    for w in words:
        payload += (w & 0xFFFFFF).to_bytes(3, "big")
    return bytes(payload), load, count


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(1)
    fw_path = sys.argv[1]
    outdir = sys.argv[2] if len(sys.argv) > 2 else "dsp_bootstrap_out"
    fw = open(fw_path, "rb").read()
    os.makedirs(outdir, exist_ok=True)
    for name, offset, expected_words in BOOTSTRAPS_1421:
        payload, load, count = extract(fw, offset)
        if count != expected_words:
            print(f"warning: {name} word count {count} != expected {expected_words} "
                  f"-- is this really a 14.2.1 image?", file=sys.stderr)
        out_path = os.path.join(outdir, f"{name}_{count}w.p24")
        with open(out_path, "wb") as fh:
            fh.write(payload)
        print(f"{name}: load=P:{load:#06x} count={count}w -> {out_path}")


if __name__ == "__main__":
    main()
