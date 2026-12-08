#!/usr/bin/env python3
"""extract_dsp_bootstrap.py - Pull the two DSP56720 core boot-stage loaders out of a
decoded 14.2.1 or 14.2.2 MK1 ARM firmware image (CPUV2/profiler.bin, after kaos_unpack.py).
The version is detected by validating each known offset table against the image.

These are the tiny programs the ARM streams into each DSP core's P-memory at boot to bring
it up far enough to receive the rest of its code over the same link. They are stored as
plain, uncompressed data inside the ARM binary at fixed file offsets and can be read out
directly -- no ARM code execution needed.

IMPORTANT SCOPE NOTE: this gives you the two boot-stage loaders only. It does NOT give you
the DSP engine program itself (the amp/effects code that actually processes audio) -- that
is transmitted to the DSP by the ARM firmware at runtime and is not stored anywhere in the
image as a plain, directly-readable block. KernAmp does not include a way to derive it from
a firmware update file; see dsp_segments/1421/MANIFEST.md5 for the list of DSP segment files
(name + hash) the engine actually needs, which you must obtain and verify yourself.

Usage:
    python3 extract_dsp_bootstrap.py <profiler.bin> [output_dir]
"""
import struct
import sys
import os

# Each block is stored in DSP56300 boot-ROM load format: <count u32 LE><load addr u32 LE>
# followed by `count` u32 LE words (24-bit payload, top byte 0).
#
# Per firmware version: (name, file offset, expected word count, expected P load address or
# None = not checked). Different versions need different offsets; add a new table here after
# locating them. Verified against both official images: the two loaders are byte-identical in
# 14.2.1 and 14.2.2; 14.2.2 only shifts them by +0x2A8 (CPUV2/profiler.bin grew by exactly
# 0x2A8 bytes ahead of them), keeping the same 0x1C5C spacing.
BOOTSTRAPS = {
    "14.2.1": [
        ("core0_bootstrap", 0xAD101C, 790, 0x100),
        ("core1_bootstrap", 0xAD2C78, 1030, 0x100),
    ],
    "14.2.2": [
        ("core0_bootstrap", 0xAD12C4, 790, 0x100),
        ("core1_bootstrap", 0xAD2F20, 1030, 0x100),
    ],
}


def read_header(fw: bytes, file_offset: int):
    if file_offset + 8 > len(fw):
        return None
    return struct.unpack_from("<II", fw, file_offset)


def extract(fw: bytes, file_offset: int):
    count, load = struct.unpack_from("<II", fw, file_offset)
    words = struct.unpack_from("<%dI" % count, fw, file_offset + 8)
    payload = bytearray()
    for w in words:
        payload += (w & 0xFFFFFF).to_bytes(3, "big")
    return bytes(payload), load, count


def table_matches(fw: bytes, table) -> bool:
    for _name, offset, expected_words, expected_load in table:
        hdr = read_header(fw, offset)
        if hdr is None or hdr[0] != expected_words:
            return False
        if expected_load is not None and hdr[1] != expected_load:
            return False
        end = offset + 8 + 4 * expected_words
        if end > len(fw):
            return False
        words = struct.unpack_from("<%dI" % expected_words, fw, offset + 8)
        if any(w >> 24 for w in words):    # not a 24-bit word stream
            return False
    return True


def detect_version(fw: bytes):
    for version, table in BOOTSTRAPS.items():
        if table_matches(fw, table):
            return version, table
    return None, None


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(1)
    fw_path = sys.argv[1]
    outdir = sys.argv[2] if len(sys.argv) > 2 else "dsp_bootstrap_out"
    fw = open(fw_path, "rb").read()

    version, table = detect_version(fw)
    if table is None:
        print("error: no known bootstrap offset table matches this image (supported: "
              + ", ".join(BOOTSTRAPS) + "). Is this a MK1 CPUV2/profiler.bin from a supported "
              "firmware version?", file=sys.stderr)
        sys.exit(2)
    print(f"detected firmware {version}")

    os.makedirs(outdir, exist_ok=True)
    for name, offset, _expected_words, _expected_load in table:
        payload, load, count = extract(fw, offset)
        out_path = os.path.join(outdir, f"{name}_{count}w.p24")
        with open(out_path, "wb") as fh:
            fh.write(payload)
        print(f"{name}: load=P:{load:#06x} count={count}w -> {out_path}")


if __name__ == "__main__":
    main()
