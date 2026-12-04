#!/usr/bin/env python3
"""UCNET probe for PreSonus ucdaemon (read-mostly).

1. Connects to ucdaemon and listens passively for a few seconds.
2. If nothing has arrived, sends a StudioLive-style hello (UM) and a
   Subscribe (JM), then sends keep-alives (KA) while recording replies.
It never sends parameter changes (PV/PS/etc).

Raw stream, per-packet summary, and any decompressed ZB payloads are
written to the output directory.
"""
import argparse
import json
import os
import socket
import struct
import time
import zlib

MAGIC = b"UC\x00\x01"
CBYTES = b"\x6a\x00\x66\x00"  # [client id,0, endpoint id,0]; 0x66 = device session (0x65 midi, 0x67 device list)


def packet(ptype: bytes, payload: bytes = b"", cbytes: bytes = CBYTES) -> bytes:
    body = ptype + cbytes + payload
    return MAGIC + struct.pack("<H", len(body)) + body


def jm(obj: dict) -> bytes:
    data = json.dumps(obj, separators=(",", ":")).encode()
    return packet(b"JM", struct.pack("<I", len(data)) + data)


# ---------- minimal UBJSON decoder ----------
class Ubj:
    def __init__(self, b: bytes):
        self.b, self.i = b, 0

    def _take(self, n):
        v = self.b[self.i:self.i + n]
        if len(v) < n:
            raise ValueError("truncated")
        self.i += n
        return v

    def _int(self, t):
        fmt = {b"i": ">b", b"U": ">B", b"I": ">h", b"l": ">i", b"L": ">q"}[t]
        return struct.unpack(fmt, self._take(struct.calcsize(fmt)))[0]

    def _str(self):
        return self._take(self._int(self._take(1))).decode("utf-8", "replace")

    def value(self, t=None):
        t = t or self._take(1)
        while t == b"N":
            t = self._take(1)
        if t in (b"i", b"U", b"I", b"l", b"L"):
            return self._int(t)
        if t == b"d":
            return struct.unpack(">f", self._take(4))[0]
        if t == b"D":
            return struct.unpack(">d", self._take(8))[0]
        if t == b"T":
            return True
        if t == b"F":
            return False
        if t == b"Z":
            return None
        if t == b"C":
            return self._take(1).decode("latin-1")
        if t in (b"S", b"H"):
            return self._str()
        if t in (b"{", b"["):
            return self._container(t)
        raise ValueError(f"unknown UBJSON marker {t!r} at {self.i - 1}")

    def _container(self, t):
        typ = cnt = None
        if self.b[self.i:self.i + 1] == b"$":
            self.i += 1
            typ = self._take(1)
        if self.b[self.i:self.i + 1] == b"#":
            self.i += 1
            cnt = self._int(self._take(1))
        out = {} if t == b"{" else []
        n = 0
        while True:
            if cnt is not None and n >= cnt:
                break
            if cnt is None and self.b[self.i:self.i + 1] in (b"}", b"]"):
                self.i += 1
                break
            if t == b"{":
                k = self._str()
                out[k] = self.value(typ)
            else:
                out.append(self.value(typ))
            n += 1
        return out


def try_decode_zb(payload: bytes):
    # StudioLive: 4-byte LE uncompressed size, then zlib stream
    for off in (4, 0, 8):
        try:
            raw = zlib.decompress(payload[off:])
            break
        except zlib.error:
            continue
    else:
        return None, None
    try:
        return raw, Ubj(raw).value()
    except Exception:
        try:
            return raw, json.loads(raw)
        except Exception:
            return raw, None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=49154)
    ap.add_argument("--passive", type=float, default=3.0)
    ap.add_argument("--active", type=float, default=8.0)
    ap.add_argument("--out", default="captures")
    ap.add_argument("--client-name", default="OpenQuantumMixer")
    ap.add_argument("--internal-name", default="tormix")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    with open(os.path.join(a.out, "stream.bin"), "wb") as raw_log, \
         open(os.path.join(a.out, "udp.bin"), "ab") as udp_log:
        probe(a, raw_log, udp_log)


def write_file(path, data, mode="wb"):
    with open(path, mode) as f:
        f.write(data)


def probe(a, raw_log, udp_log):
    s = socket.create_connection((a.host, a.port), timeout=5)
    s.settimeout(0.25)
    buf = bytearray()
    summary = []
    zb_n = 0

    def pump():
        try:
            d = s.recv(65536)
        except socket.timeout:
            return
        if not d:
            raise ConnectionError("closed by ucdaemon")
        raw_log.write(d)
        buf.extend(d)

    def parse():
        nonlocal zb_n
        while True:
            j = buf.find(MAGIC)
            if j < 0:
                return
            if j > 0:
                summary.append(f"!! skipped {j} non-UCNET bytes: {bytes(buf[:min(j, 32)]).hex()}")
                del buf[:j]
            if len(buf) < 6:
                return
            (ln,) = struct.unpack("<H", buf[4:6])
            if len(buf) < 6 + ln:
                return
            body = bytes(buf[6:6 + ln])
            del buf[:6 + ln]
            ptype, cb, payload = body[:2], body[2:6], body[6:]
            line = f"{ptype.decode('latin-1')} cb={cb.hex()} len={len(payload)}"
            if ptype == b"JM" and len(payload) >= 4:
                line += " " + payload[4:].decode("utf-8", "replace")[:400]
            elif ptype in (b"ZB", b"ZM"):
                raw, obj = try_decode_zb(payload)
                zb_n += 1
                base = os.path.join(a.out, f"{ptype.decode().lower()}_{zb_n}")
                write_file(base + ".compressed.bin", payload)
                if raw is not None:
                    write_file(base + ".raw.bin", raw)
                    line += f" -> decompressed {len(raw)} bytes"
                if obj is not None:
                    write_file(base + ".json", json.dumps(obj, indent=1), "w")
                    line += f" -> parsed, saved {base}.json"
            else:
                line += " " + payload[:48].hex()
            summary.append(line)
            print(line[:200])

    print(f"connected to {a.host}:{a.port}; passive listen {a.passive}s")
    t_end = time.time() + a.passive
    while time.time() < t_end:
        pump()
        parse()

    print("sending UM hello + JM Subscribe")
    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp.bind(("127.0.0.1", 0))
    udp.setblocking(False)
    udp_port = udp.getsockname()[1]
    s.sendall(packet(b"UM", struct.pack("<H", udp_port), cbytes=b"\x00\x00" + CBYTES[2:]))
    s.sendall(jm({
        "id": "Subscribe",
        "clientName": a.client_name,
        "clientInternalName": a.internal_name,
        "clientType": "Mac",
        "clientDescription": "tormix probe",
        "clientIdentifier": "tormix-probe",
        "clientOptions": "perm users levl redu rtan",
        "clientEncoding": 23106,
    }))
    t_end = time.time() + a.active
    next_ka = 0.0
    udp_n = [0]
    try:
        while time.time() < t_end:
            if time.time() >= next_ka:
                s.sendall(packet(b"KA"))
                next_ka = time.time() + 1.0
            pump()
            parse()
            # Drain every waiting datagram: meters arrive at ~340/s, and reading one per
            # loop lets the socket buffer fill up with stale packets.
            while True:
                try:
                    d, _ = udp.recvfrom(65536)
                except BlockingIOError:
                    break
                udp_n[0] += 1
                if udp_n[0] <= 3:
                    summary.append(f"UDP {len(d)} bytes: {d[:48].hex()}")
                    print(summary[-1])
                udp_log.write(struct.pack("<I", len(d)) + d)
    except ConnectionError as e:
        print(f"!! {e}")
        summary.append(f"!! {e}")
    s.close()
    write_file(os.path.join(a.out, "summary.txt"), "\n".join(summary) + "\n", "w")
    print(f"UDP datagrams: {udp_n[0]}")
    print(f"done: {len(summary)} packets/lines, {zb_n} ZB blobs, see {a.out}/")


if __name__ == "__main__":
    main()
