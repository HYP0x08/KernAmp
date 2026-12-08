# USB/IP: a software Profiler USB device

`kernamp_usbip` exports a software Profiler MK1 (Head / Rack) USB device over **USB/IP**. A machine
running a USB/IP client -- e.g. a Windows 11 VM with [usbip-win2](https://github.com/vadimgrn/usbip-win2) --
then sees a real USB device `133E:0001`, and a USB librarian there can open it. No hardware and no
kernel driver are needed on the Mac side; the device is a TCP server (port 3240).

The descriptors are read at run time from **your** unpacked update (`CPUV2/profiler.bin`, OS 14.2.1);
nothing device-specific is stored in this repository.

**Status:** enumeration and bulk transport work (checked with `tests/usbip_selftest.py`): device /
configuration descriptors, the device's 24-entry string table (manufacturer, product, serial, interface
names, `NAME=`, `OS=`, `TYPE=`, `MGR=` / `DEF=` / `DEF2=` GUIDs from `X/Versions.xml`, ...; the next index
stalls, as a librarian expects), the editor pipe (EP 0x0B out / 0x88 in) and the MIDI pipe (0x05 / 0x82).
The librarian protocol itself is not answered yet -- bulk OUT data is logged, bulk IN stays empty.
Works with the 14.2.1 and 14.2.2 updates.

## Run (Mac)

```bash
kernamp_usbip <unpacked-update-dir> --serial <your unit's serial> --winusb   # listens on 0.0.0.0:3240
kernamp_usbip <unpacked-update-dir> --bind 192.168.64.1 ...                 # only the VM network (UTM)
```

- `--serial`: the librarian tells Head from Rack by the serial prefix (`KP` / `KR`); without one the
  device reports "UNDEF" and `TYPE=1` (Rack; `--head` for 0). `--name` sets `NAME=`.
- `--winusb` (recommended for Windows): declares USB 2.01 and serves the firmware's BOS + Microsoft
  OS 2.0 descriptors (compatible ID WINUSB plus the librarian's DeviceInterfaceGUID), so Windows binds
  WinUSB by itself. A real MK1 declares USB 1.01 without these; this is a deliberate deviation.

It listens on every interface by default so a VM can reach it. Anyone who can reach port 3240 can
attach the device; bind to the VM network address on untrusted networks. Stop with Ctrl-C.

Self-test without a VM: `python3 tests/usbip_selftest.py 127.0.0.1 3240`.

## Windows VM (client)

1. A Windows 11 VM (on Apple Silicon: Windows 11 ARM, e.g. in UTM or Parallels) with network access to
   the Mac. In UTM's default "Shared Network" the Mac is `192.168.64.1` from inside the VM.
2. Install usbip-win2 (ARM64 installer for Windows on ARM) from its GitHub releases and reboot. Its
   ARM64 drivers are attestation-signed; read the project's notes (it recommends a restore point).
3. In an administrator prompt in the VM:
   ```
   usbip list -r 192.168.64.1
   usbip attach -r 192.168.64.1 -b 1-1
   ```
   Device Manager should now show the device (VID 133E, PID 0001).
4. With `--winusb` Windows binds WinUSB itself. Without it (the device then declares USB 1.01 like a
   real MK1) Windows needs a driver package for `USB\VID_133E&PID_0001`; a generic binding (e.g.
   Zadig) works for raw access but registers a different interface GUID than the librarian looks for.
5. Start the librarian and watch the Mac log: it shows every descriptor request and all bulk data.
