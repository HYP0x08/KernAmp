#!/usr/bin/env python3
"""Convert a .kipr rig file into a complete ARM->DSP boot stream.

Replicates the firmware's LoadPatch logic:
  1. Parse the .kipr MIDI-SMF container
  2. Read ProfMIDI.xml for unit sizes (nrpnbase -> count)
  3. Pad parameter blocks to the unit's full size
  4. Apply copy rules for "Original" fields (amp model)
  5. Frame with the rig-load protocol (16003/16097/16000 brackets)
  6. Append post-rig-settings (globals) and tail

Needs `ProfMIDI.xml`, which lives inside the ARM firmware image's resource filesystem --
run `kaos_unpack.py` on an official update file first (see the README's "Bring Your Own
Firmware" section) and point --profmidi at `<unpack_dir>/X/ProfMIDI.xml`.

Usage:
    python3 kipr2stream.py [--slim] --profmidi <ProfMIDI.xml> <kipr_path> [<output.stream>]

If --profmidi is omitted, this looks for `./unpacked/X/ProfMIDI.xml` (the default output
location if you followed the README's kaos_unpack.py example verbatim).
"""

import os
import sys
import xml.etree.ElementTree as ET

_HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, _HERE)
import kipr
import kwire

# ---------------------------------------------------------------------------
# 1) Parse ProfMIDI.xml for unit definitions
# ---------------------------------------------------------------------------

def _parse_nrpnbase(s):
    return int(s, 16) if s.startswith('0x') else int(s)


def load_unit_sizes(profmidi_xml):
    """Return {nrpnbase: count} from ProfMIDI.xml unit definitions."""
    tree = ET.parse(profmidi_xml)
    root = tree.getroot()
    sizes = {}
    for unit in root.iter('unit'):
        nb = unit.get('nrpnbase')
        if nb:
            nrpnbase = _parse_nrpnbase(nb)
            count = len(unit.findall('nrpn'))
            if count > 0:
                sizes[nrpnbase] = count
    return sizes


def load_unit_params(profmidi_xml):
    """Return {nrpnbase: [param_name, ...]} from ProfMIDI.xml."""
    tree = ET.parse(profmidi_xml)
    root = tree.getroot()
    params = {}
    for unit in root.iter('unit'):
        nb = unit.get('nrpnbase')
        if nb:
            nrpnbase = _parse_nrpnbase(nb)
            names = [n.get('param', '?') for n in unit.findall('nrpn')]
            if names:
                params[nrpnbase] = names
    return params

# ---------------------------------------------------------------------------
# 2) Default values for padding
# ---------------------------------------------------------------------------

# Tail defaults derived from comparing captured streams.
# For amp (1280), indices 17-23 use copy rules (see _apply_amp_copy_rules).
# For tonestack (1408) and cabinet (1536), tail is constant across rigs.

# Default fill value for any slot not covered by a specific rule
_DEFAULT_FILL = 0


def _apply_amp_copy_rules(vals, target_size):
    """Pad amp (1280) block from kipr size to unit size, applying copy rules.

    Indices 17-23 in the 24-param amp unit are "Original/Model" fields:
      [17] AmpModelOriginal          = copy of [0] Type
      [18] AmpModelGainOriginal      = 0
      [19] AmpModelGainReference     = 0
      [20] AmpModelGain              = copy of [4] Gain
      [21] BrightCabIntensity        = 16383  (max)
      [22] AmpPostProfileFreqOrig    = 0
      [23] AmpPostProfileQFactOrig   = 0
    """
    if len(vals) >= target_size:
        return vals[:target_size]
    out = list(vals)
    while len(out) < target_size:
        out.append(0)
    # Apply copy rules
    out[17] = vals[0] if len(vals) > 0 else 1     # AmpModelOriginal = Type
    out[18] = 0                                     # AmpModelGainOriginal
    out[19] = 0                                     # AmpModelGainReference
    out[20] = vals[4] if len(vals) > 4 else 8192   # AmpModelGain = Gain
    out[21] = 16383                                 # BrightCabIntensity
    out[22] = 0                                     # AmpPostProfileFreqOriginal
    out[23] = 0                                     # AmpPostProfileQFactOriginal
    return out


# Per-parameter default values, keyed by parameter NAME from ProfMIDI.xml.
# These are used to fill missing slots when the kipr has fewer values than
# the unit's full size. Derived from observing captured streams.
# A "center" value is 8192 (0x2000) in the 14-bit NRPN range.
_PARAM_DEFAULTS = {
    # Tonestack "Original" fields (indices 9-13): store the profiled-original
    # EQ values.  The firmware initialises them to center (8192) except
    # TonestackPositionOriginal which is 0.
    'BassOriginal': 8192,
    'MiddleOriginal': 8192,
    'TrebleOriginal': 8192,
    'PresenceOriginal': 8192,
    'TonestackPositionOriginal': 0,
    # Cabinet tail fields
    'ImprintSelectRig': 127,
    'CabLowCut': 0,
    'CabHighCut': 16383,
    'CabinetResonanceFrequency': 0,
    'CabinetResonanceQFactor': 8192,
    'CabinetResonanceFrequencyOriginal': 0,
    'CabinetResonanceQFactorOriginal': 0,
}


def pad_values(nrpnbase, vals, target_size, param_names=None):
    """Pad a parameter block to the unit's full size.

    Uses _apply_amp_copy_rules for the amp unit (1280), and _PARAM_DEFAULTS
    keyed by parameter name for everything else.
    """
    if nrpnbase == 1280:
        return _apply_amp_copy_rules(vals, target_size)

    if len(vals) >= target_size:
        return vals[:target_size]

    out = list(vals)
    for i in range(len(vals), target_size):
        default = _DEFAULT_FILL
        if param_names and i < len(param_names):
            default = _PARAM_DEFAULTS.get(param_names[i], _DEFAULT_FILL)
        out.append(default)
    return out

# ---------------------------------------------------------------------------
# 3) Parse kipr and build the rig payload
# ---------------------------------------------------------------------------

def parse_kipr_events(path):
    """Parse a .kipr file into structured events: params, blobs, strings."""
    events = kipr.parse(path)
    params = {}   # nrpn -> [values]
    blobs = {}    # bank -> payload_bytes
    for func, p in events:
        if func in (2, 8):
            # func 8: the same block with the morph targets appended (a unit's values, then as many morph
            # values): seen for DLY / REV (7680 / 7808) in rigs with morphing. Only the first half are the
            # parameters; without this the slot was dropped (no delay / reverb on load, 2026-11-19).
            # p[0] holds the bits above 14 (ids >= 16384, ARM-side parameters such as the effect-button slots,
            # ModMatrix 0x5200..; 2026-11-21): none of them is in the DSP payload below, so the stream is unchanged
            nrpn = p[0] * 16384 + p[1] * 128 + p[2]
            v = p[3:]
            vals = [v[k] * 128 + v[k + 1] for k in range(0, len(v) - 1, 2)]
            if func == 8 and len(vals) % 2 == 0:
                vals = vals[:len(vals) // 2]
            params[nrpn] = vals
        elif func == 4:
            bank = p[2]
            blobs[bank] = bytes(p[7:])
        # func 3 (strings): not forwarded to DSP
        # func 6 (extended): not forwarded in rig payload
    return params, blobs


def build_rig_payload(params, blobs, unit_sizes, unit_params):
    """Build the 27-message rig payload matching the captured format.

    Order (from captured streams, matches ProfMIDI.xml <group id="rig">):
      1. multi  583 (patch_parallelpath)
      2. single 512=val (or 7680 if not in kipr)
      3. single 514=val (or 0)
      4. multi  513
      5. multi  515
      6. multi  15104 (rig_stomp_global_1)
      7. multi  15116 (rig_stomp_global_2)
      8-10. blob 0x31, 0x11, 0x21 (old-format rigs: 0x10, 0x20)
      11-13. multi 576, 577, 578 (group_mute)
      14. multi 580 (volume_pedal)
      15. multi 1152 (input)
      16. multi 1280 (amp) -- padded to 24
      17. multi 1408 (tonestack) -- padded to 14
      18. multi 1536 (cabinet) -- padded to 15
      19-26. multi 6400..7808 (stomp1-8)
      27. single 512=7680 (closing marker)
    """
    msgs = []

    def _pad(nrpn, vals):
        target = unit_sizes.get(nrpn, len(vals))
        names = unit_params.get(nrpn)
        return pad_values(nrpn, vals, target, names)

    # 1. patch_parallelpath
    msgs.append(kwire.enc_multi(583, _pad(583, params.get(583, [0, 8192, 0, 0]))))

    # 2-5. patch singles/multis (512, 514 as singles; 513, 515 as multis)
    msgs.append(kwire.enc_single(512, params.get(512, [7680])[0] if 512 in params else 7680))
    msgs.append(kwire.enc_single(514, params.get(514, [0])[0] if 514 in params else 0))
    msgs.append(kwire.enc_multi(513, params.get(513, [8192])))
    msgs.append(kwire.enc_multi(515, params.get(515, [8192, 64])))

    # 6-7. rig_stomp_global
    for nrpn in [15104, 15116]:
        msgs.append(kwire.enc_multi(nrpn, _pad(nrpn, params.get(nrpn, []))))

    # 8-10. blobs (0x31, 0x11, 0x21 -- inside the rig bracket). Rigs from older OS versions carry their profile as
    # "old blobs" in banks 0x10 / 0x20 instead (e.g. 1065 bytes, first byte 01): the ARM forwards those to the DSP
    # too (DSPOutFilter treats 0x10/0x20 specially but sends them), and the DSP converts them at the end of the patch
    # frame (P:$324D) and reports the v3 blobs back. Until 2026-11-20 they were dropped: such rigs loaded without
    # their own amp and cabinet (AGENTS.md, "旧格式 profile").
    for bank in [0x31, 0x11, 0x21, 0x10, 0x20]:
        if bank in blobs:
            msgs.append(kwire.enc_blob(bank, blobs[bank], func=7))

    # 11-14. group_mute and volume_pedal
    for nrpn in [576, 577, 578, 580]:
        vals = params.get(nrpn, [])
        if vals:
            msgs.append(kwire.enc_multi(nrpn, _pad(nrpn, vals)))

    # 15. input
    vals = params.get(1152, [])
    if vals:
        msgs.append(kwire.enc_multi(1152, _pad(1152, vals)))

    # 16-18. amp, tonestack, cabinet (padded via param names)
    for nrpn in [1280, 1408, 1536]:
        msgs.append(kwire.enc_multi(nrpn, _pad(nrpn, params.get(nrpn, []))))

    # 19-26. stomps 1-8
    for nrpn in [6400, 6528, 6656, 6784, 7168, 7424, 7680, 7808]:
        msgs.append(kwire.enc_multi(nrpn, _pad(nrpn, params.get(nrpn, []))))

    # 27. closing single 512=7680
    msgs.append(kwire.enc_single(512, 7680))

    return msgs

# ---------------------------------------------------------------------------
# 4) Post-rig-settings: globals sent between load 2 and load 3
# ---------------------------------------------------------------------------

# These are CONSTANT across rigs (verified: init vs JMP are byte-identical).
# Extracted from the init capture, msgs 63-89.

def _build_post_rig_settings(slim=False):
    """Build the messages between rig load 2 and rig load 3.

    slim=True omits hardware/UI globals (LEDs, LCD, DAC levels, looper, tuner,
    TwinCone/Kabinet) and sets Main Volume to 90% -- a DSP-only stream suitable
    for standalone rendering without the ARM firmware.
    """
    msgs = []
    # [63] single 16000=2 (bulk-edit mode 2)
    msgs.append(kwire.enc_single(16000, 2))
    # [64] single 512=7680
    msgs.append(kwire.enc_single(512, 7680))
    # [65] single 16000=0
    msgs.append(kwire.enc_single(16000, 0))

    if slim:
        # DSP-essential globals only, Main Volume at 90%
        main_vol = int(16383 * 0.9)  # ~14745
        msgs.append(kwire.enc_multi(16256, [main_vol, 8192, 8192, 8192, 16383, 8192, 0, 8192]))
        msgs.append(kwire.enc_multi(16264, [0]))
        msgs.append(kwire.enc_multi(16268, [8192, 8192, 8192, 8192, 0, 8192, 8192, 8192,
                                             8192, 16383, 9, 12, 9, 7, 2, 0, 0]))
        msgs.append(kwire.enc_multi(16287, [8192]))
        msgs.append(kwire.enc_multi(16288, [0, 0, 0]))
        msgs.append(kwire.enc_multi(16291, [0]))
        msgs.append(kwire.enc_multi(16292, [4915, 1]))
        msgs.append(kwire.enc_multi(16300, [0, 8192]))
        msgs.append(kwire.enc_multi(16306, [0, 4915]))
        msgs.append(kwire.enc_multi(16314, [8192, 0, 1, 0, 0, 0]))
        msgs.append(kwire.enc_multi(16133, [4096, 12]))
        msgs.append(kwire.enc_multi(16077, [4096]))
    else:
        # Full globals -- exact replica of captured boot stream
        msgs.append(kwire.enc_multi(16320, [0, 0, 0, 0, 3, 0, 0, 1]))
        msgs.append(kwire.enc_multi(16256, [8192, 8192, 8192, 8192, 16383, 8192, 0, 8192]))
        msgs.append(kwire.enc_multi(16264, [0]))
        msgs.append(kwire.enc_multi(16268, [8192, 8192, 8192, 8192, 0, 8192, 8192, 8192,
                                             8192, 16383, 9, 12, 9, 7, 2, 0, 0]))
        msgs.append(kwire.enc_multi(16287, [8192]))
        msgs.append(kwire.enc_multi(16288, [0, 0, 0]))
        msgs.append(kwire.enc_multi(16291, [0]))
        msgs.append(kwire.enc_multi(16292, [4915, 1]))
        msgs.append(kwire.enc_multi(16294, [0, 0, 0, 8192, 0]))
        msgs.append(kwire.enc_multi(16300, [0, 8192]))
        msgs.append(kwire.enc_multi(16306, [0, 4915]))
        msgs.append(kwire.enc_multi(16308, [16383]))
        msgs.append(kwire.enc_multi(16309, [1, 1]))
        msgs.append(kwire.enc_multi(16312, [4915, 0]))
        msgs.append(kwire.enc_multi(16314, [8192, 0, 1, 0, 0, 0]))
        msgs.append(kwire.enc_multi(16133, [4096, 12]))
        msgs.append(kwire.enc_multi(16350, [0, 13926, 16383, 128, 1, 1, 0, 6, 1, 1, 1, 0]))
        msgs.append(kwire.enc_multi(16077, [4096]))
        msgs.append(kwire.enc_multi(15873, [75]))
        msgs.append(kwire.enc_multi(15874, [16383, 16383, 16383, 16383, 16383, 16383, 16383]))
        msgs.append(kwire.enc_multi(15883, [16383, 16383]))
        msgs.append(kwire.enc_multi(15888, [13926, 8192, 16383, 16383, 16383, 16383, 16383, 16383]))
        msgs.append(kwire.enc_multi(15902, [13926, 90]))
        msgs.append(kwire.enc_multi(16081, [1, 0, 1]))
    return msgs

# ---------------------------------------------------------------------------
# 5) Build the complete boot stream
# ---------------------------------------------------------------------------

# Global/DSPHardwareModel (NRPN 16135), the first message the ARM sends: the DSP derives per-generation
# behaviour from it. Values per the 14.2.x ARM program's model table: MK1 Head/Rack 2, MK2 Head/Rack 4.
HW_MODEL = {'MK1': 2, 'MK2': 4}


def build_stream(kipr_path, profmidi_xml, slim=False, model='MK1'):
    """Build a complete ARM->DSP boot stream from a .kipr file.

    slim=True produces a smaller stream with only DSP-essential globals
    (no LED/LCD/DAC/looper/tuner) and Main Volume at 90%.

    Stream structure (130 messages in full mode, matching the captured 14.2.1 format):
      [0]       single 16135=2 (MK1) / 4 (MK2): Global/DSPHardwareModel
      [1]       single 16003=1          (load-start)
      [2]       single 16097=129        (generation)
      [3]       single 16000=1          (bulk-edit open)
      [4..30]   rig payload             (27 messages)
      [31]      single 16000=0          (bulk-edit close)
      [32]      single 16299=1
      [33]      single 16097=130
      [34]      single 16000=1
      [35..61]  rig payload             (same 27 messages)
      [62]      single 16000=0
      [63..65]  single 16000=2, 512=7680, 16000=0
      [66..89]  post-rig-settings       (24 global units)
      [90]      single 16097=131
      [91]      single 16000=1
      [92..118] rig payload             (same 27 messages)
      [119]     single 16000=0
      [120..124] tail globals
      [125..128] tail singles (rig-dependent: 1500, 7, 1, 4)
      [129]     blob 0x41
    """
    unit_sizes = load_unit_sizes(profmidi_xml)
    unit_params_map = load_unit_params(profmidi_xml)
    params, blobs = parse_kipr_events(kipr_path)
    rig_payload = build_rig_payload(params, blobs, unit_sizes, unit_params_map)
    post_rig = _build_post_rig_settings(slim=slim)

    msgs = []

    # [0] init: the hardware model
    msgs.append(kwire.enc_single(16135, HW_MODEL[model]))

    # ---- Load 1 (gen 129) ----
    msgs.append(kwire.enc_single(16003, 1))
    msgs.append(kwire.enc_single(16097, 129))
    msgs.append(kwire.enc_single(16000, 1))
    msgs.extend(rig_payload)
    msgs.append(kwire.enc_single(16000, 0))

    # ---- Load 2 (gen 130) ----
    msgs.append(kwire.enc_single(16299, 1))
    msgs.append(kwire.enc_single(16097, 130))
    msgs.append(kwire.enc_single(16000, 1))
    msgs.extend(rig_payload)
    msgs.append(kwire.enc_single(16000, 0))

    # ---- Post-rig-settings ----
    msgs.extend(post_rig)

    # ---- Load 3 (gen 131) ----
    msgs.append(kwire.enc_single(16097, 131))
    msgs.append(kwire.enc_single(16000, 1))
    msgs.extend(rig_payload)
    msgs.append(kwire.enc_single(16000, 0))

    # ---- Tail globals (constant) ----
    msgs.append(kwire.enc_multi(16004, [1, 1]))
    msgs.append(kwire.enc_multi(16133, [4096, 12]))
    msgs.append(kwire.enc_single(16080, 0))
    msgs.append(kwire.enc_single(16282, 2))
    msgs.append(kwire.enc_single(16003, 0))

    # ---- Tail singles ----
    # NRPNs 1500, 7, 1, 4 are sent after the rig brackets.
    # In captured streams, 1500=1 and 7=16383 (same values, order varies).
    # The order difference is a firmware timing artefact; the DSP does not
    # care about order for singles.
    msgs.append(kwire.enc_single(1500, 1))
    msgs.append(kwire.enc_single(7, 16383))
    msgs.append(kwire.enc_single(1, 16383))
    msgs.append(kwire.enc_single(4, 16383))

    # ---- Blob 0x41 (sent outside the rig bracket) ----
    if 0x41 in blobs:
        msgs.append(kwire.enc_blob(0x41, blobs[0x41], func=7))

    return msgs

# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

_DEFAULT_PROFMIDI = os.path.join('unpacked', 'X', 'ProfMIDI.xml')


def main():
    args = sys.argv[1:]
    slim = '--slim' in args
    args = [a for a in args if a != '--slim']
    model = 'MK1'
    if '--model' in args:
        i = args.index('--model')
        model = args[i + 1].upper()
        args = args[:i] + args[i + 2:]
        if model not in HW_MODEL:
            print("error: --model is MK1 or MK2", file=sys.stderr)
            sys.exit(1)

    profmidi = _DEFAULT_PROFMIDI
    if '--profmidi' in args:
        i = args.index('--profmidi')
        profmidi = args[i + 1]
        args = args[:i] + args[i + 2:]

    if len(args) < 1:
        print(f"Usage: {sys.argv[0]} [--slim] [--model MK1|MK2] [--profmidi <ProfMIDI.xml>] <kipr_path> [<output.stream>]")
        print(f"  --model MK1|MK2      hardware generation the DSP is told it runs on (default MK1)")
        print(f"  --slim               Omit hardware/UI globals, set Main Volume to 90%")
        print(f"  --profmidi <path>    Path to ProfMIDI.xml (default: {_DEFAULT_PROFMIDI})")
        sys.exit(1)

    if not os.path.exists(profmidi):
        print(f"error: ProfMIDI.xml not found at '{profmidi}'.", file=sys.stderr)
        print("Run kaos_unpack.py on an official update file first, or pass --profmidi <path>.",
              file=sys.stderr)
        sys.exit(1)

    kipr_path = args[0]
    out_path = args[1] if len(args) > 1 else None

    msgs = build_stream(kipr_path, profmidi, slim=slim, model=model)
    stream = b''.join(msgs)

    if out_path:
        with open(out_path, 'wb') as f:
            f.write(stream)
        print(f"Wrote {len(msgs)} messages ({len(stream)} bytes) to {out_path}")
    else:
        print(f"{len(msgs)} messages, {len(stream)} bytes")
        for i, m in enumerate(msgs):
            d = kwire.decode(m)
            k = d.get('kind', '?')
            if k == 'single':
                print(f"  [{i:3d}] single  id={d['id']:5d} val={d['value']}")
            elif k == 'multi':
                print(f"  [{i:3d}] multi   id={d['id']:5d} cnt={d['count']}")
            elif k == 'blob':
                print(f"  [{i:3d}] blob    bank={d['bank']:#04x} len={d['length']}")
            else:
                print(f"  [{i:3d}] {k}")


if __name__ == '__main__':
    main()
