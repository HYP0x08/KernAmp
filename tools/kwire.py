"""Decode/encode the Kemper internal ARM<->DSP wire format (0xF4 framing).

The DSP's parser (see reference_kemper_dsp_midi_parser) reaches the same func-code dispatch
from both `f4 <func>` and `f0 00 20 33 <p!=1> <d> <func>`, so the two framings carry identical
fields.  Field layouts below are read straight off the DSP state tables:

  func 1/7  (table 0x42724): <slot> <bank> <len_hi> <len_lo> <payload[len]>
  func 0/6  (table 0x4271b): <slot> <id_hi> <id_lo> <cnt_hi> <cnt_lo> (<val_hi> <val_lo>)*cnt
  func >=8  (table 0x42716): <slot> <id_hi> <id_lo> <val_hi> <val_lo>
  func 2,3,4,5             : REJECTED at func_000ab5
"""

def split_stream(buf):
    """Split a concatenation of wire messages on the f4/f0 .. f7 framing."""
    out, i = [], 0
    while i < len(buf):
        if buf[i] not in (0xF0, 0xF4):
            i += 1
            continue
        j = buf.index(0xF7, i)
        out.append(bytes(buf[i:j + 1]))
        i = j + 1
    return out


def decode(m):
    """Return a dict describing one wire message, or {'err':...}."""
    if m[0] == 0xF4:
        func, p = m[1], m[2:-1]
    elif m[0] == 0xF0 and m[1:4] == b'\x00\x20\x33':
        func, p = m[6], m[7:-1]
    else:
        return {'err': 'unknown framing', 'raw': m}
    d = {'func': func, 'n': len(m)}
    if func & 0xF in (1, 7):
        d.update(kind='blob', slot=p[0], bank=p[1],
                 length=p[2] * 128 + p[3], payload=bytes(p[4:]))
        d['ok'] = d['length'] == len(d['payload'])
    elif func & 0xF in (0, 6):
        d.update(kind='multi', slot=p[0], id=p[1] * 128 + p[2],
                 count=p[3] * 128 + p[4])
        v = p[5:]
        d['values'] = [v[k] * 128 + v[k + 1] for k in range(0, len(v) - 1, 2)]
        d['ok'] = len(v) == 2 * d['count']
    elif func & 0xF >= 8:
        d.update(kind='single', slot=p[0], id=p[1] * 128 + p[2],
                 value=p[3] * 128 + p[4])
        d['ok'] = len(p) == 5
    else:
        d.update(kind='REJECTED-BY-DSP', ok=False)
    return d


def enc_blob(bank, payload, func=7):
    n = len(payload)
    return bytes([0xF4, func, 0x00, bank, n >> 7, n & 0x7F]) + bytes(payload) + b'\xF7'


def enc_multi(id_, values, slot=0, func=6):
    b = bytearray([0xF4, func, slot, id_ >> 7, id_ & 0x7F,
                   len(values) >> 7, len(values) & 0x7F])
    for v in values:
        b += bytes([(v >> 7) & 0x7F, v & 0x7F])
    return bytes(b + b'\xF7')


def enc_single(id_, value, slot=0, func=0x0B):
    return bytes([0xF4, func, slot, id_ >> 7, id_ & 0x7F,
                  (value >> 7) & 0x7F, value & 0x7F, 0xF7])
