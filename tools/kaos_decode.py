#!/usr/bin/env python3
"""kaos_decode.py - Decode Kemper PROFILER UBERKAOS kaos.bin firmware.

The payload is an additive stream cipher, NOT compression:
  - keystream = 17-bit LFSR, taps [1,4,5,13,14,15,17] over GF(2)
    recurrence: B[i] = B[i-1]^B[i-4]^B[i-5]^B[i-13]^B[i-14]^B[i-15]^B[i-17]
  - keystream byte at stream offset p = LFSR bits B[p..p+7] (MSB first);
    consecutive keystream bytes overlap 7 bits (LFSR advances 1 bit/byte).
  - plaintext = ciphertext XOR keystream XOR 0xFF   (0xFF = erased-flash padding)

Two container formats, same cipher:
  - UBERKAOS (magic 'UBERKAOS', OS >= 8.0): payload is frames each starting with
    the 5-byte plaintext marker `BA DA 55 02 00`; every frame RE-SEEDS the LFSR
    with the same fixed initial 17-bit state at its body start.
  - AC1335 (magic AC 13 35 0E, OS 1.8.2 - 7.3.2): one continuous LFSR stream over
    the whole file.

The fixed init state is recovered per-file from a long "shift-run" (a 0xFF
padding region where (d[i+1]>>1)==(d[i]&0x7f)).

Usage:
    python3 kaos_decode.py <kaos.bin> [output.bin]
"""
import sys, re, collections, math

TAPS = [1, 4, 5, 13, 14, 15, 17]
FRAME_MARK = b"\xba\xda\x55\x02\x00"


def longest_shift_run(a, lo, hi):
    """Return (start, length) of the longest padding/keystream run in a[lo:hi]."""
    best = 0; bstart = -1; cur = 0; st = 0
    for i in range(lo, hi - 1):
        if (a[i + 1] >> 1) == (a[i] & 0x7f):
            if cur == 0:
                st = i
            cur += 1
            if cur > best:
                best = cur; bstart = st
        else:
            cur = 0
    return bstart, best


def recover_init(d, body0, frame0_end):
    """Recover the 17-bit LFSR init state (bits at frame-0 body start)."""
    r, rl = longest_shift_run(d, body0, frame0_end)
    if r < 0 or rl < 34:
        raise ValueError("no padding run found in frame 0 to seed the LFSR")
    span = frame0_end - body0
    B = bytearray(span + 8)
    rj = r - body0
    seed = [(d[r] >> (7 - k)) & 1 for k in range(8)] + [d[r + 1 + k] & 1 for k in range(9)]
    for k in range(17):
        B[rj + k] = seed[k]
    # propagate backward to the frame body start
    for j in range(rj - 1, -1, -1):
        B[j] = B[j+17]^B[j+16]^B[j+13]^B[j+12]^B[j+4]^B[j+3]^B[j+2]
    return [B[k] for k in range(17)]


def keystream_bits(init, length):
    C = bytearray(length)
    for k in range(17):
        C[k] = init[k]
    for i in range(17, length):
        C[i] = C[i-1]^C[i-4]^C[i-5]^C[i-13]^C[i-14]^C[i-15]^C[i-17]
    return C


def _decode_uberkaos(d):
    n = len(d)
    frames = [m.start() for m in re.finditer(FRAME_MARK, d)]
    bounds = list(zip(frames, frames[1:] + [n]))
    init = recover_init(d, frames[0] + 5, bounds[0][1])
    C = keystream_bits(init, max(G - F for F, G in bounds) + 16)
    out = bytearray(d)
    for (F, G) in bounds:
        body = F + 5
        k = 0
        for j in range(8):
            k = (k << 1) | C[j]
        for x in range(body, G):
            out[x] = d[x] ^ k ^ 0xff
            k = ((k << 1) & 0xff) | C[x - body + 8]
    return out, bounds, init


def _decode_ac1335(d):
    """Old format: one continuous LFSR stream over the whole file."""
    n = len(d)
    r, rl = longest_shift_run(d, 0, n)
    if rl < 34:
        raise ValueError("no padding run found to seed the LFSR")
    B = bytearray(n + 8)
    seed = [(d[r] >> (7 - k)) & 1 for k in range(8)] + [d[r + 1 + k] & 1 for k in range(9)]
    for k in range(17):
        B[r + k] = seed[k]
    for j in range(r - 1, -1, -1):
        B[j] = B[j+17]^B[j+16]^B[j+13]^B[j+12]^B[j+4]^B[j+3]^B[j+2]
    for i in range(r + 17, n + 8):
        B[i] = B[i-1]^B[i-4]^B[i-5]^B[i-13]^B[i-14]^B[i-15]^B[i-17]
    init = [B[k] for k in range(17)]
    out = bytearray(n)
    k = 0
    for j in range(8):
        k = (k << 1) | B[j]
    for x in range(n):
        out[x] = d[x] ^ k ^ 0xff
        k = ((k << 1) & 0xff) | B[x + 8]
    return out, [(0, n)], init


def decode(data):
    d = data
    if d[:8] == b"UBERKAOS":
        return _decode_uberkaos(d)
    if d[:4] == b"\xac\x13\x35\x0e":
        return _decode_ac1335(d)
    # fall back on framing if magic is unrecognized
    if FRAME_MARK in d:
        return _decode_uberkaos(d)
    raise ValueError("unrecognized kaos.bin format")


def _entropy(b):
    if not b:
        return 0.0
    c = collections.Counter(b); m = len(b)
    return -sum((v / m) * math.log2(v / m) for v in c.values())


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(1)
    path = sys.argv[1]
    outp = sys.argv[2] if len(sys.argv) > 2 else path.rsplit(".", 1)[0] + "_decoded.bin"
    d = open(path, "rb").read()
    out, bounds, init = decode(d)
    open(outp, "wb").write(out)
    state = "".join(str(b) for b in init)
    mp = "".join("X" if _entropy(out[o:o+(1 << 20)]) < 7.0 else "."
                 for o in range(0, len(out), 1 << 20))
    printable = sum(1 for b in out if 9 <= b < 127) / len(out)
    print(f"decoded {path} -> {outp}")
    print(f"  frames={len(bounds)} lfsr_init={state} printable={printable:.3f}")
    print(f"  entropy map (X=structured <7 bits/byte per 1MB): {mp}")


if __name__ == "__main__":
    main()
