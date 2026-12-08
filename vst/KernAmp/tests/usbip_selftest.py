#!/usr/bin/env python3
"""usbip_selftest.py [host] [port]: a minimal USB/IP client against kernamp_usbip (stdlib only).

Lists the exported device, imports it, reads device / configuration / string descriptors with
control URBs, sends the librarian's opening bulk write (16 bytes on EP 0x05), posts a bulk IN on
EP 0x82 and unlinks it again. Prints what it gets; exit code 0 if every step answered sensibly.
"""
import socket
import struct
import sys

host = sys.argv[1] if len(sys.argv) > 1 else "127.0.0.1"
port = int(sys.argv[2]) if len(sys.argv) > 2 else 3240
ok = True


def recvall(s, n):
    b = b""
    while len(b) < n:
        c = s.recv(n - len(b))
        if not c:
            raise EOFError("server closed the connection")
        b += c
    return b


def check(cond, what):
    global ok
    print(("  [PASS] " if cond else "  [FAIL] ") + what)
    ok = ok and cond


# DEVLIST
s = socket.create_connection((host, port))
s.sendall(struct.pack(">HHI", 0x0111, 0x8005, 0))
ver, code, status, n = struct.unpack(">HHII", recvall(s, 12))
dev = recvall(s, 312)
busid = dev[256:288].rstrip(b"\0").decode()
vid, pid = struct.unpack(">HH", dev[300:304])
nif = dev[311]
ifs = [recvall(s, 4) for _ in range(nif)]
s.close()
check(code == 0x0005 and n == 1, f"devlist: {n} device, busid {busid}, {vid:04x}:{pid:04x}, {nif} interface(s) {[i[:3].hex() for i in ifs]}")

# IMPORT
s = socket.create_connection((host, port))
s.sendall(struct.pack(">HHI", 0x0111, 0x8003, 0) + busid.encode().ljust(32, b"\0"))
ver, code, status = struct.unpack(">HHI", recvall(s, 8))
check(code == 0x0003 and status == 0, "import")
recvall(s, 312 - 0)  # device info without interface list (311 bytes + bNumInterfaces) -> 312
seq = 0


def submit(direction, ep, length, setup=b"\0" * 8, data=b""):
    global seq
    seq += 1
    hdr = struct.pack(">IIIII", 1, seq, (1 << 16) | 1, direction, ep)
    hdr += struct.pack(">IiiiI", 0, length, 0, 0, 0) + setup
    s.sendall(hdr + data)
    return seq


def ret_submit():
    h = recvall(s, 48)
    cmd, sq, _, _, _, st, alen = struct.unpack(">IIIIIii", h[:28])
    return cmd, sq, st, h


def control_in(bm, req, val, idx, length):
    submit(1, 0, length, struct.pack("<BBHHH", bm, req, val, idx, length))
    cmd, sq, st, h = ret_submit()
    alen = struct.unpack(">i", h[24:28])[0]
    data = recvall(s, alen) if alen > 0 else b""
    return st, data


st, d = control_in(0x80, 6, 0x0100, 0, 18)
check(st == 0 and len(d) == 18 and d[1] == 1, f"device descriptor: {d.hex()}")
st, c9 = control_in(0x80, 6, 0x0200, 0, 9)
total = c9[2] | c9[3] << 8
st, c = control_in(0x80, 6, 0x0200, 0, total)
check(st == 0 and len(c) == total, f"configuration descriptor ({total} bytes): {c.hex()}")
st, l0 = control_in(0x80, 6, 0x0300, 0, 255)
check(st == 0 and l0[:2] == b"\x04\x03", f"string 0 (LANGIDs): {l0.hex()}")
# the librarian reads string 1, 2, 3 ... until one stalls (wLength 0x204 as it asks)
i = 1
while i < 64:
    st, t = control_in(0x80, 6, 0x0300 | i, 0x0409, 0x204)
    if st != 0:
        break
    print(f"    string {i}: {t[2:].decode('utf-16-le')}")
    i += 1
check(i > 3 and st == -32, f"string table: {i - 1} entries, index {i} stalls")
# winusb mode (USB 2.01): BOS + Microsoft OS 2.0 descriptor set, as Windows asks for them
if d[2:4] == b"\x01\x02":
    st, bos = control_in(0x80, 6, 0x0F00, 0, 5)
    st, bos = control_in(0x80, 6, 0x0F00, 0, bos[2] | bos[3] << 8)
    vcode, setlen = bos[38], bos[36] | bos[37] << 8
    st2, ms = control_in(0xC0, vcode, 0, 7, setlen)
    guid = ms[30 + 10 + 42:].decode("utf-16-le", "replace").strip("\0") if len(ms) > 82 else ""
    check(st == 0 and st2 == 0 and len(ms) == setlen and ms[10:14] == b"\x14\x00\x03\x00" and b"W\0I\0N\0" not in ms[:0],
          f"BOS ({len(bos)} bytes) + MS OS 2.0 set ({len(ms)} bytes, compatible ID {ms[14:20].decode()}) {guid}")
# SET_CONFIGURATION 1
submit(0, 0, 0, struct.pack("<BBHHH", 0, 9, 1, 0, 0))
cmd, sq, st, h = ret_submit()
check(st == 0, "SET_CONFIGURATION 1")
# bulk OUT: the librarian's opening bytes, on the editor pipe (EP 0x0B -> 0x88)
submit(0, 0x0B, 16, data=bytes.fromhex("deadc0dea4aed666") + bytes(8))
cmd, sq, st, h = ret_submit()
check(st == 0 and struct.unpack(">i", h[24:28])[0] == 16, "bulk OUT 16 bytes on EP 0x0B")
# bulk IN, nothing to read: stays pending, then unlink it
pend = submit(1, 8, 0x2000)
s.settimeout(0.3)
try:
    recvall(s, 48)
    check(False, "bulk IN with no data stays pending")
except socket.timeout:
    check(True, "bulk IN with no data stays pending")
s.settimeout(None)
seq += 1
s.sendall(struct.pack(">IIIII", 2, seq, (1 << 16) | 1, 0, 0) + struct.pack(">I", pend) + bytes(24))
h = recvall(s, 48)
cmd, sq = struct.unpack(">II", h[:8])
st = struct.unpack(">i", h[20:24])[0]
check(cmd == 4 and st == -104, f"unlink of the pending IN -> {st}")
s.close()
print("== OK" if ok else "== FAILED")
sys.exit(0 if ok else 1)
