#!/usr/bin/env python3
"""Parse a Kemper .kipr/.krig rig file and convert it to the ARM->DSP wire format.

The file is a MIDI-SMF-like container: 'KThd' header, 'KTrk' track, then events of
`<varlen delta> f0 <varlen length> <payload> f7`, where payload starts with Kemper's manufacturer
id `00 20 33` followed by `<product> <device> <func> ...`.

The ARM does NOT forward these verbatim; the DSP rejects funcs 2/3/4/5 outright (see
reference_kemper_dsp_midi_parser). It translates:
    file func-04 (blob)   -> wire func-07  `f4 07 00 <bank> <len_hi> <len_lo> <payload> f7`
    file func-02 (params) -> wire func-06  `f4 06 <slot> <id_hi> <id_lo> <cnt_hi> <cnt_lo> <vals> f7`
    file func-03 (strings)-> not sent at all (names/labels stay on the ARM)
"""
import sys

sys.path.insert(0, __file__.rsplit('/', 1)[0])
import kwire


def _varlen(b, i):
    v = 0
    while True:
        v = (v << 7) | (b[i] & 0x7F)
        more = b[i] & 0x80
        i += 1
        if not more:
            return v, i


def parse(path):
    b = open(path, 'rb').read()
    if b[:4] != b'KThd':
        raise ValueError('not a .kipr (missing KThd)')
    i = b.index(b'KTrk') + 4
    i += 4                                   # track length
    out = []
    while i < len(b):
        _, i = _varlen(b, i)                 # delta time
        if i >= len(b):
            break
        if b[i] != 0xF0:
            i += 1
            continue
        i += 1
        n, i = _varlen(b, i)
        payload = b[i:i + n]
        i += n
        if payload[:3] != b'\x00\x20\x33':
            continue
        # payload = 00 20 33 <product> <device> <func> <rest...> [f7]
        func = payload[5]
        rest = payload[6:]
        if rest and rest[-1] == 0xF7:
            rest = rest[:-1]
        out.append((func, rest))
    return out


def to_wire(events):
    """Translate parsed file events into the wire messages the ARM actually sends."""
    msgs = []
    for func, p in events:
        if func == 4:
            # file blob payload: `00 00 <bank> 00 00 <len_hi> <len_lo> <data[len]>` (531 bytes),
            # which the ARM re-frames as `f4 07 00 <bank> <len_hi> <len_lo> <data> f7`.
            bank = p[2]
            data = p[7:]
            msgs.append(kwire.enc_blob(bank, data, func=7))
        elif func in (2, 8):                 # params: <slot> <id_hi> <id_lo> <val_hi val_lo>*
            slot, idh, idl = p[0], p[1], p[2]   # func 8: values, then as many morph targets (first half only)
            v = p[3:]
            vals = [v[k] * 128 + v[k + 1] for k in range(0, len(v) - 1, 2)]
            if func == 8 and len(vals) % 2 == 0:
                vals = vals[:len(vals) // 2]
            if vals:
                msgs.append(kwire.enc_multi(idh * 128 + idl, vals, slot=slot, func=6))
        # func 3 (strings) and anything else: the ARM does not forward it
    return msgs


if __name__ == '__main__':
    ev = parse(sys.argv[1])
    print(f'{len(ev)} SysEx events in the file')
    kinds = {}
    for f, p in ev:
        kinds[f] = kinds.get(f, 0) + 1
    print('by file func:', dict(sorted(kinds.items())))
    w = to_wire(ev)
    print(f'-> {len(w)} wire messages, {sum(len(m) for m in w)} bytes')
    for m in w[:40]:
        d = kwire.decode(m)
        print(f"   {d.get('kind'):6s} func={d['func']:#04x} id={d.get('id')} "
              f"cnt={d.get('count')} bank={d.get('bank')} len={d.get('length')}")
