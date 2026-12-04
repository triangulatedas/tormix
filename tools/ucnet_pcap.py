#!/usr/bin/env python3
"""Decode UCNET traffic from a pcap (loopback or Ethernet) capture.

Reassembles each TCP direction, splits UCNET packets, decompresses
ZB/ZM payloads, and writes a readable transcript plus extracted blobs.
"""
import argparse
import json
import os
import struct
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ucnet_probe import MAGIC, Ubj  # noqa: E402


def read_pcap(path):
    with open(path, "rb") as f:
        b = f.read()
    magic = b[:4]
    if magic in (b"\xd4\xc3\xb2\xa1", b"\x4d\x3c\xb2\xa1"):
        e = "<"
    elif magic in (b"\xa1\xb2\xc3\xd4", b"\xa1\xb2\x3c\x4d"):
        e = ">"
    else:
        raise SystemExit("not a classic pcap file (pcapng unsupported)")
    linktype = struct.unpack(e + "I", b[20:24])[0]
    i = 24
    while i + 16 <= len(b):
        ts, tus, incl, _ = struct.unpack(e + "IIII", b[i:i + 16])
        i += 16
        yield ts + tus / 1e6, linktype, b[i:i + incl]
        i += incl


def ip_payload(linktype, frame):
    if linktype == 0:  # DLT_NULL (macOS lo0)
        return frame[4:]
    if linktype == 1:  # Ethernet
        return frame[14:] if frame[12:14] == b"\x08\x00" else None
    if linktype == 12 or linktype == 101:  # raw IP
        return frame
    return None


def tcp_segments(path):
    for ts, lt, frame in read_pcap(path):
        ip = ip_payload(lt, frame)
        if not ip or ip[0] >> 4 != 4 or ip[9] != 6:
            continue
        ihl = (ip[0] & 0xF) * 4
        total = struct.unpack(">H", ip[2:4])[0]
        src = ".".join(map(str, ip[12:16]))
        dst = ".".join(map(str, ip[16:20]))
        tcp = ip[ihl:total]
        sp, dp, seq = struct.unpack(">HHI", tcp[:8])
        off = (tcp[12] >> 4) * 4
        flags = tcp[13]
        data = tcp[off:]
        yield ts, (src, sp, dst, dp), seq, flags, data


def decode_payload(ptype, payload):
    if ptype in (b"JM",) and len(payload) >= 4:
        return payload[4:].decode("utf-8", "replace"), None
    if ptype in (b"ZB", b"ZM"):
        try:
            raw = zlib.decompress(payload[4:])
        except zlib.error:
            return f"<zlib error, {len(payload)} bytes>", None
        if raw[:1] == b"{" and raw[1:2] in (b'"', b" ", b"\n"):
            try:
                return raw.decode(), json.loads(raw)
            except Exception:
                pass
        try:
            obj = Ubj(raw).value()
            return f"<UBJSON {len(raw)} bytes>", obj
        except Exception as ex:
            return f"<{len(raw)} bytes, undecoded: {ex}>", raw
    return payload[:64].hex(), None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("pcap")
    ap.add_argument("--port", type=int, default=49154)
    ap.add_argument("--out", default=None)
    a = ap.parse_args()
    out = a.out or os.path.splitext(a.pcap)[0] + "_decoded"
    os.makedirs(out, exist_ok=True)

    streams = {}  # key -> {"next": seq, "buf": bytearray, "pending": {seq: data}}
    events = []
    for ts, key, seq, flags, data in tcp_segments(a.pcap):
        if a.port not in (key[1], key[3]):
            continue
        st = streams.setdefault(key, {"next": None, "buf": bytearray(), "pend": {}})
        if flags & 0x02:  # SYN
            st["next"] = seq + 1
            continue
        if not data:
            continue
        if st["next"] is None:
            st["next"] = seq
        st["pend"][seq] = data
        while st["next"] in st["pend"]:
            d = st["pend"].pop(st["next"])
            st["buf"].extend(d)
            st["next"] += len(d)
        buf = st["buf"]
        direction = "C->D" if key[3] == a.port else "D->C"
        while True:
            j = buf.find(MAGIC)
            if j < 0 or len(buf) < j + 6:
                break
            if j:
                del buf[:j]
            (ln,) = struct.unpack("<H", buf[4:6])
            if len(buf) < 6 + ln:
                break
            body = bytes(buf[6:6 + ln])
            del buf[:6 + ln]
            events.append((ts, key, direction, body[:2], body[2:6], body[6:]))

    t0 = events[0][0] if events else 0
    lines, blob_n = [], 0
    for ts, key, d, ptype, cb, payload in events:
        text, obj = decode_payload(ptype, payload)
        if obj is not None and not isinstance(obj, (bytes, bytearray)):
            blob_n += 1
            fn = os.path.join(out, f"{blob_n:04d}_{d.replace('->', '_')}_{ptype.decode('latin-1')}.json")
            with open(fn, "w", encoding="utf-8") as f:
                json.dump(obj, f, indent=1)
            text += f"  [saved {os.path.basename(fn)}]"
        elif isinstance(obj, (bytes, bytearray)):
            blob_n += 1
            fn = os.path.join(out, f"{blob_n:04d}_{d.replace('->', '_')}_{ptype.decode('latin-1')}.bin")
            with open(fn, "wb") as f:
                f.write(obj)
            text += f"  [saved {os.path.basename(fn)}]"
        lines.append(f"{ts - t0:8.3f} {key[1] if d == 'C->D' else key[3]:>5} {d} "
                     f"{ptype.decode('latin-1')} cb={cb.hex()} len={len(payload):6d} {text}")
    with open(os.path.join(out, "transcript.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    print(f"{len(events)} UCNET packets, {blob_n} blobs -> {out}/")


if __name__ == "__main__":
    main()
