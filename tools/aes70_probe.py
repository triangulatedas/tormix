#!/usr/bin/env python3
"""Read-only AES70 (OCA) probe over WebSocket, no dependencies.

Sends a KeepAlive, then OcaBlock.GetMembersRecursive on the root block
(ONo 100) and OcaRoot.GetRole / GetClassIdentification for each member.
Prints the object tree. Never calls a setter.
"""
import argparse
import base64
import json
import os
import socket
import struct


# ---------- minimal WebSocket client ----------
class WS:
    def __init__(self, host, port, path="/"):
        self.s = socket.create_connection((host, port), timeout=5)
        key = base64.b64encode(os.urandom(16)).decode()
        req = (f"GET {path} HTTP/1.1\r\nHost: {host}:{port}\r\nUpgrade: websocket\r\n"
               f"Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n")
        self.s.sendall(req.encode())
        resp = b""
        while b"\r\n\r\n" not in resp:
            resp += self.s.recv(1)
        if b" 101 " not in resp.split(b"\r\n")[0]:
            raise SystemExit(f"upgrade failed: {resp!r}")

    def send(self, data: bytes):
        hdr = bytearray([0x82])  # FIN + binary
        n = len(data)
        if n < 126:
            hdr.append(0x80 | n)
        elif n < 65536:
            hdr += bytes([0x80 | 126]) + struct.pack(">H", n)
        else:
            hdr += bytes([0x80 | 127]) + struct.pack(">Q", n)
        mask = os.urandom(4)
        self.s.sendall(bytes(hdr) + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(data)))

    def _exact(self, n):
        b = b""
        while len(b) < n:
            c = self.s.recv(n - len(b))
            if not c:
                raise ConnectionError("closed")
            b += c
        return b

    def recv(self):
        b0, b1 = self._exact(2)
        n = b1 & 0x7F
        if n == 126:
            n = struct.unpack(">H", self._exact(2))[0]
        elif n == 127:
            n = struct.unpack(">Q", self._exact(8))[0]
        mask = self._exact(4) if b1 & 0x80 else None
        data = self._exact(n)
        if mask:
            data = bytes(b ^ mask[i % 4] for i, b in enumerate(data))
        op = b0 & 0x0F
        if op == 0x9:  # ping -> pong
            self.s.sendall(bytes([0x8A, 0x80 | len(data)]) + b"\0\0\0\0" + data)
            return self.recv()
        return op, data


# ---------- AES70 (OCP.1) encoding ----------
def pdu(msg_type: int, messages: list[bytes]) -> bytes:
    body = b"".join(messages)
    size = 2 + 4 + 1 + 2 + len(body)
    return b"\x3b" + struct.pack(">HIBH", 1, size, msg_type, len(messages)) + body


def keepalive(seconds=5):
    return pdu(4, [struct.pack(">H", seconds)])


def command(handle, ono, level, index, params=b"", nparams=0):
    size = 4 + 4 + 4 + 4 + 1 + len(params)
    return struct.pack(">IIIHHB", size, handle, ono, level, index, nparams) + params


class R:
    def __init__(self, b, i=0):
        self.b, self.i = b, i

    def u(self, fmt):
        v = struct.unpack_from(">" + fmt, self.b, self.i)
        self.i += struct.calcsize(">" + fmt)
        return v[0] if len(v) == 1 else v

    def string(self):
        n = self.u("H")  # number of unicode code points; UTF-8 encoded
        out, cps = bytearray(), 0
        while cps < n:
            c = self.b[self.i]
            ln = 1 if c < 0x80 else 2 if c < 0xE0 else 3 if c < 0xF0 else 4
            out += self.b[self.i:self.i + ln]
            self.i += ln
            cps += 1
        return out.decode("utf-8", "replace")

    def class_id(self):
        n = self.u("H")
        fields = [self.u("H") for _ in range(n)]
        ver = self.u("H")
        return ".".join(map(str, fields)), ver


def parse_responses(data):
    """A WebSocket frame may carry several PDUs; return all responses."""
    r = R(data)
    out = []
    while r.i < len(data):
        assert r.u("B") == 0x3B, "bad sync"
        pdu_start = r.i
        _ver, size, mtype, count = r.u("HIBH")
        if mtype == 3:
            for _ in range(count):
                start = r.i
                msize, handle, status, npar = r.u("IIBB")
                out.append((handle, status, npar, data[r.i:start + msize]))
                r.i = start + msize
        r.i = pdu_start + size
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=58323)
    ap.add_argument("--path", default="/")
    ap.add_argument("--out", default="captures/aes70")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    ws = WS(a.host, a.port, a.path)
    ws.send(keepalive())
    handle = [0]
    pending = {}

    def call(ono, level, index, params=b"", nparams=0):
        handle[0] += 1
        ws.send(pdu(1, [command(handle[0], ono, level, index, params, nparams)]))
        while True:
            op, data = ws.recv()
            if op != 2 or not data or data[0] != 0x3B:
                continue
            resps = parse_responses(data)
            for h, st, npar, payload in resps:
                pending[h] = (st, npar, payload)
            if handle[0] in pending:
                return pending.pop(handle[0])

    # Walk blocks with OcaBlock.GetMembers (3.5); blocks have class 1.1.3...
    members = []
    queue = [100]
    while queue:
        blk = queue.pop(0)
        st, npar, p = call(blk, 3, 5)
        if st != 0:
            print(f"GetMembers on {blk} failed, status {st}")
            continue
        r = R(p)
        for _ in range(r.u("H")):
            ono = r.u("I")
            cid, cver = r.class_id()
            members.append((ono, cid, cver, blk))
            if cid.startswith("1.1.3"):
                queue.append(ono)
    print(f"{len(members)} objects")
    tree = []
    for ono, cid, cver, container in members:
        st, _, p = call(ono, 1, 5)  # OcaRoot.GetRole
        role = R(p).string() if st == 0 else f"<status {st}>"
        tree.append({"ono": ono, "class": cid, "classVersion": cver, "container": container, "role": role})
    with open(os.path.join(a.out, "tree.json"), "w", encoding="utf-8") as f:
        json.dump(tree, f, indent=1)

    children = {}
    for t in tree:
        children.setdefault(t["container"], []).append(t)

    def show(cont, depth):
        for t in children.get(cont, []):
            print("  " * depth + f"{t['role']}  [ONo {t['ono']}, class {t['class']}]")
            show(t["ono"], depth + 1)

    show(100, 0)


if __name__ == "__main__":
    main()
