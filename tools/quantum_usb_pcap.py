#!/usr/bin/env python3
"""Decode the Quantum HD 8's USB control traffic (vendor interface 5, bulk 0x01/0x81) from a usbmon capture.

See QUANTUM_USB_PROTOCOL.md. Reads tshark's fields, so tshark must be installed:

    tshark -r - < capture.pcapng -Y 'usb.device_address==6 && usb.capdata' \
        -T fields -e frame.time_relative -e usb.endpoint_address -e usb.capdata \
        | tools/quantum_usb_pcap.py [--all] [--status]

(`tshark -r -` with the file on stdin: Ubuntu's AppArmor profile keeps tshark from opening files
in most of the home folder.) The device address is the Quantum's on its bus (`lsusb`).

By default it prints every SetP, one line each, with a drag of mixer gains folded into one line
per gesture. --all prints every message, the status polls too. --status prints the decoded state
from the last status reply.
"""
import struct
import sys

GLOBAL_IDS = {
    0: 'dim/mute (bits: 1 dim, 2 mute)', 1: 'mute button mode', 2: 'main volume dB',
    3: 'dim amount dB', 4: 'main encoder', 5: 'speaker switching mode', 6: 'speakers (bits: 1 A, 2 B)',
    7: 'phones 1 dB', 8: 'phones 1 source', 9: 'phones 2 dB', 10: 'phones 2 source',
    11: 'S/PDIF source', 14: 'mixer configuration', 15: 'LED brightness',
}
INPUT_IDS = {0: 'name', 1: 'link', 2: 'gain dB', 3: 'trim dB', 4: 'HPF', 5: 'pad', 6: 'auto gain', 10: '48V'}


def fourcc(b):
    return b[::-1].decode('latin1')


def decode(b):
    """One message as a dict, or None when it is too short."""
    if len(b) < 8:
        return None
    length, one, direction, seq = struct.unpack_from('<HBBI', b, 0)
    m = {'len': length, 'dir': direction, 'seq': seq}
    if len(b) < 28:
        return m  # an ack: 8 bytes, the header only
    m.update(op=fourcc(b[8:12]), target=fourcc(b[12:16]).strip('\0'),
             section=struct.unpack_from('<I', b, 16)[0], kind=fourcc(b[20:24]),
             size=struct.unpack_from('<I', b, 24)[0])
    body = b[28:]
    kind = m['kind']
    if kind in ('Pari', 'Para', 'St32') and len(body) >= 12:
        m['ch'], m['id'] = struct.unpack_from('<II', body, 0)
        if kind == 'Pari':
            m['value'] = struct.unpack_from('<i', body, 8)[0]
        elif kind == 'Para':
            m['value'] = round(struct.unpack_from('<f', body, 8)[0], 3)
        else:
            m['value'] = body[8:].split(b'\0')[0].decode('latin1')
    elif kind == 'mprm':
        count = struct.unpack_from('<I', body, len(body) - 4)[0]
        recs = []
        for k in range(count):
            o = 4 + 8 * k
            src, _, mix, side = body[o:o + 4]
            recs.append((mix, side, src, struct.unpack_from('<f', body, o + 4)[0]))
        m['gains'] = recs
    elif kind == 'QUSt':
        m['body'] = body
    return m


def describe(m):
    if 'op' not in m:
        return f"ack seq={m['seq']}"
    head = f"{m['op']} {m['target'] or '-'} sec={m['section']} {m['kind']}"
    if 'value' in m:
        names = GLOBAL_IDS if m['section'] == 0 else INPUT_IDS
        what = names.get(m['id'], '?')
        return f"{head} ch={m['ch']} id={m['id']} ({what}) = {m['value']}"
    if 'gains' in m:
        g = m['gains']
        txt = ' '.join(f"m{mix}{'LR'[side]}<s{src}={v:.2f}" for mix, side, src, v in g[:8])
        return f"{head} n={len(g)} {txt}{' …' if len(g) > 8 else ''}"
    return head


def status(body):
    f = lambda o: round(struct.unpack_from('<f', body, o)[0], 3)
    i = lambda o: struct.unpack_from('<i', body, o)[0]
    out = {
        'dim/mute': i(280), 'main dB': f(284), 'dim dB': f(288), 'mute button mode': i(292),
        'phones 1 dB': f(296), 'phones 2 dB': f(300), 'main encoder': i(304),
        'speaker mode': i(308), 'speakers': i(312), 'LED': i(316),
        'firmware': body[320:336].split(b'\0')[0].decode('latin1'),
        'phones 1 source': i(336), 'phones 2 source': i(340), 'S/PDIF source': i(344),
    }
    for ch in range(8):
        o = 348 + 19 * ch
        out[f'in {ch + 1}'] = dict(gain=f(o), trim=f(o + 4), p48v=body[o + 9], hpf=body[o + 11],
                                   pad=body[o + 12], link=body[o + 13], autogain=body[o + 18],
                                   autogain_state=body[o + 15])
    return out


def main():
    show_all = '--all' in sys.argv
    last_status = None
    gesture = None  # [t0, t1, count, mixes] of consecutive gain packets

    def flush():
        nonlocal gesture
        if gesture:
            t0, t1, n, first, last = gesture
            changed = sorted({k[0] for k in last if first.get(k) != last[k]})
            sample = next((k for k in sorted(last) if first.get(k) != last[k]), None)
            txt = f" e.g. m{sample[0]}{'LR'[sample[1]]}<s{sample[2]} {first[sample]:.2f} -> {last[sample]:.2f}" if sample else ''
            print(f"{t0:9.3f}-{t1:.3f} SetP mprm x{n}, mixes changed {changed}{txt}")
        gesture = None

    for line in sys.stdin:
        parts = line.rstrip('\n').split('\t')
        if len(parts) != 3 or not parts[2]:
            continue
        t, ep, data = float(parts[0]), parts[1], bytes.fromhex(parts[2].replace(':', ''))
        m = decode(data)
        if m is None:
            continue
        if m.get('kind') == 'QUSt' and m['dir'] == 0x81:
            last_status = m['body']
        if show_all:
            print(f"{t:9.3f} {ep} {describe(m)}")
            continue
        if m.get('op') != 'SetP':
            continue
        if 'gains' in m:
            if gesture and t - gesture[1] > 1.0:
                flush()
            if not gesture:
                gesture = [t, t, 0, {}, {}]
            gesture[1] = t
            gesture[2] += 1
            for mix, side, src, v in m['gains']:
                gesture[3].setdefault((mix, side, src), v)
                gesture[4][(mix, side, src)] = v
            continue
        flush()
        print(f"{t:9.3f} {describe(m)}")
    flush()
    if '--status' in sys.argv and last_status:
        for k, v in status(last_status).items():
            print(f'{k}: {v}')


if __name__ == '__main__':
    main()
