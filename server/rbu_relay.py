#!/usr/bin/env python3
"""
UnpluggedDeluxe Online Room & UDP Relay Server (rbu_relay.py)
-------------------------------------------------------------
Ultralight zero-dependency Python 3 server designed for Oracle Cloud Always Free
(Ubuntu / Oracle Linux) or any Linux VPS / local PC.

Ports:
  - 19733/udp : Room signaling (create / list / join / keepalive / leave) +
                transparent raw gameplay packet relay + UDP hole-punching info.
  - 19734/udp : Optional transparent relay for custom song transfers (NET_XPORT).

Protocol (signaling packets start with 4-byte ASCII magic b"RBMO"):
  Client -> Server:
    OP_CREATE   (1)  : <4sBBH12s  magic, op=1, flags(bit0=public), ver, name[12]
    OP_LIST     (3)  : <4sBBH     magic, op=3, 0, ver
    OP_JOIN     (5)  : <4sBBH     magic, op=5, 0, code_u16
    OP_KEEP     (7)  : <4sBBH     magic, op=7, 0, code_u16
    OP_LEAVE    (8)  : <4sBBH     magic, op=8, 0, code_u16
    OP_XPAIR    (9)  : <4sBBH     magic, op=9, role(1=host,2=guest), code_u16  (on port 19734)
    OP_PING     (12) : <4sBBHI    magic, op=12, 0, code_u16, ts_ms (forwarded raw to peer)
    OP_PONG     (13) : <4sBBHI    magic, op=13, 0, code_u16, ts_ms (forwarded raw to peer)
    OP_SRV_PING (14) : <4sBBHI    magic, op=14, 0, 0, ts_ms (echoed by server with client cc)

  Server -> Client:
    OP_CREATED  (2)  : <4sBBHI2s      magic, op=2, status(0=ok), code_u16, room_id, host_cc[2]
    OP_LIST_R   (4)  : <4sBB2s        magic, op=4, count(0..8), my_cc[2] + count * <HH12s2s (code, age_s, name, cc)
    OP_PAIRED   (6)  : <4sBBH4sH2s2s  magic, op=6, role(1=host,2=guest), code_u16, peer_ip4, peer_port_be, peer_cc[2], my_cc[2]
    OP_ERROR    (10) : <4sBBH         magic, op=10, err_code(1=not_found,2=full,3=ver), code_u16
    OP_SRV_PING (14) : <4sBB2sI       magic, op=14, 0, my_cc[2], ts_ms

  Any non-RBMO UDP datagram (and OP_PING/OP_PONG) received from a paired client is forwarded RAW to its peer!
"""

import argparse
import ipaddress
import json
import random
import select
import socket
import struct
import threading
import time
import urllib.request

MAGIC = b"RBMO"

OP_CREATE = 1
OP_CREATED = 2
OP_LIST = 3
OP_LIST_R = 4
OP_JOIN = 5
OP_PAIRED = 6
OP_KEEP = 7
OP_LEAVE = 8
OP_XPAIR = 9
OP_ERROR = 10
OP_PUNCH = 11
OP_PING = 12
OP_PONG = 13
OP_SRV_PING = 14

ERR_NOT_FOUND = 1
ERR_FULL = 2
ERR_VERSION = 3

ROOM_TTL_WAIT = 25.0     # seconds without keepalive while waiting for guest
ROOM_TTL_ACTIVE = 60.0   # seconds without traffic while paired/playing
XFER_TTL = 120.0
GEO_TTL = 86400.0        # cache GeoIP country codes for 24 hours
MAX_ROOMS_PER_IP = 8


class GeoResolver:
    """Non-blocking background IP -> 2-letter ISO country code resolver with 24h cache."""
    def __init__(self):
        self._lock = threading.Lock()
        self._cache = {}       # ip -> (cc_bytes, expiry_monotonic)
        self._inflight = set()

    @staticmethod
    def _is_public_ip(ip: str) -> bool:
        try:
            addr = ipaddress.ip_address(ip)
            return not (addr.is_private or addr.is_loopback or addr.is_link_local or addr.is_reserved or addr.is_multicast)
        except ValueError:
            return False

    @staticmethod
    def _fetch_cc(ip: str) -> bytes:
        # Primary: ip-api.com (fast, no key, 45 req/min); Fallback: ipwho.is
        urls = (
            (f"http://ip-api.com/json/{ip}?fields=status,countryCode", "countryCode"),
            (f"https://ipwho.is/{ip}", "country_code"),
        )
        for url, key in urls:
            try:
                req = urllib.request.Request(url, headers={"User-Agent": "UnpluggedDeluxe-Relay/1.0"})
                with urllib.request.urlopen(req, timeout=2.5) as resp:
                    obj = json.loads(resp.read(4096).decode("utf-8", "ignore"))
                cc = str(obj.get(key, "")).strip().upper()
                if len(cc) == 2 and cc.isascii() and cc.isalpha():
                    return cc.encode("ascii")
            except Exception:
                continue
        return b"--"

    def _worker(self, ip: str):
        cc = self._fetch_cc(ip)
        ttl = GEO_TTL if cc != b"--" else 300.0
        exp = time.monotonic() + ttl
        with self._lock:
            self._cache[ip] = (cc, exp)
            self._inflight.discard(ip)
        if cc != b"--":
            print(f"[rbu_relay] GeoIP {ip} -> {cc.decode('ascii')}", flush=True)

    def get(self, ip: str) -> bytes:
        if not self._is_public_ip(ip):
            return b"--"
        now = time.monotonic()
        with self._lock:
            ent = self._cache.get(ip)
            if ent and now < ent[1]:
                return ent[0]
            if ip not in self._inflight and len(self._inflight) < 16:
                self._inflight.add(ip)
                t = threading.Thread(target=self._worker, args=(ip,), daemon=True)
                t.start()
            return ent[0] if ent else b"--"


class Room:
    def __init__(self, code: int, room_id: int, host_addr, name: bytes, public: bool, ver: int, now: float):
        self.code = code
        self.room_id = room_id
        self.host = host_addr
        self.guest = None
        self.name = name[:12].ljust(12, b"\x00")
        self.public = public
        self.ver = ver
        self.created = now
        self.last_seen = now


class RelayServer:
    def __init__(self, host: str, port: int, xport: int):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 512 * 1024)
            self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 512 * 1024)
        except OSError:
            pass
        self.sock.bind((host, port))
        self.sock.setblocking(False)

        self.xsock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.xsock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            self.xsock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 512 * 1024)
            self.xsock.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 512 * 1024)
        except OSError:
            pass
        self.xsock.bind((host, xport))
        self.xsock.setblocking(False)

        self.geo = GeoResolver()
        self.rooms = {}          # code -> Room
        self.addr_room = {}      # addr -> code
        self.xrooms = {}         # code -> {"host": addr, "guest": addr, "last": float}
        self.xaddr_peer = {}     # addr -> (peer_addr, code)
        self.next_id = 1
        print(f"[rbu_relay] Listening on UDP {host}:{port} (game) and {host}:{xport} (xfer)", flush=True)

    def _free_code(self) -> int:
        for _ in range(200):
            c = random.randint(1000, 9999)
            if c not in self.rooms:
                return c
        for c in range(1000, 10000):
            if c not in self.rooms:
                return c
        return 0

    def _remove_addr(self, addr):
        code = self.addr_room.pop(addr, None)
        if code is None:
            return
        r = self.rooms.get(code)
        if not r:
            return
        if r.host == addr:
            if r.guest:
                self.addr_room.pop(r.guest, None)
            self.rooms.pop(code, None)
            print(f"[rbu_relay] Room {code} closed (host left)", flush=True)
        elif r.guest == addr:
            r.guest = None
            print(f"[rbu_relay] Guest left room {code}", flush=True)

    def _send_paired(self, r: Room):
        hip = socket.inet_aton(r.host[0])
        gip = socket.inet_aton(r.guest[0])
        hcc = self.geo.get(r.host[0])
        gcc = self.geo.get(r.guest[0])
        p_host = struct.pack("<4sBBH", MAGIC, OP_PAIRED, 1, r.code) + gip + struct.pack("!H", r.guest[1]) + gcc + hcc
        p_guest = struct.pack("<4sBBH", MAGIC, OP_PAIRED, 2, r.code) + hip + struct.pack("!H", r.host[1]) + hcc + gcc
        try:
            self.sock.sendto(p_host, r.host)
            self.sock.sendto(p_guest, r.guest)
        except OSError:
            pass

    def _handle_game(self, data: bytes, addr, now: float):
        if len(data) >= 8 and data[:4] == MAGIC:
            op = data[4]
            arg1 = data[5]
            arg2 = struct.unpack_from("<H", data, 6)[0]

            if op == OP_PING or op == OP_PONG:
                code = self.addr_room.get(addr)
                if code is not None:
                    r = self.rooms.get(code)
                    if r and r.guest:
                        r.last_seen = now
                        peer = r.guest if addr == r.host else r.host
                        try:
                            self.sock.sendto(data, peer)
                        except OSError:
                            pass
                return

            if op == OP_SRV_PING and len(data) >= 12:
                my_cc = self.geo.get(addr[0])
                ts = struct.unpack_from("<I", data, 8)[0]
                try:
                    self.sock.sendto(struct.pack("<4sBB2sI", MAGIC, OP_SRV_PING, 0, my_cc, ts), addr)
                except OSError:
                    pass
                return

            if op == OP_CREATE:
                self._remove_addr(addr)
                same_ip = sum(1 for rm in self.rooms.values() if rm.host[0] == addr[0] and rm.guest is None)
                if same_ip >= MAX_ROOMS_PER_IP:
                    return
                public = (arg1 & 1) != 0
                ver = arg2
                raw_name = data[8:20] if len(data) >= 20 else b"ROCK BAND"
                code = self._free_code()
                if not code:
                    return
                rid = self.next_id
                self.next_id += 1
                r = Room(code, rid, addr, raw_name, public, ver, now)
                self.rooms[code] = r
                self.addr_room[addr] = code
                hcc = self.geo.get(addr[0])
                resp = struct.pack("<4sBBHI2s", MAGIC, OP_CREATED, 0, code, rid, hcc)
                self.sock.sendto(resp, addr)
                nm = raw_name.split(b"\x00", 1)[0].decode("utf-8", "replace")
                print(f"[rbu_relay] Room {code} created by {addr} [{hcc.decode('ascii')}] ({'public' if public else 'private'}, '{nm}')", flush=True)
                return

            if op == OP_LIST:
                ver = arg2
                my_cc = self.geo.get(addr[0])
                open_rooms = [
                    r for r in self.rooms.values()
                    if r.public and r.guest is None and (ver == 0 or r.ver == ver)
                ]
                open_rooms.sort(key=lambda r: r.created, reverse=True)
                open_rooms = open_rooms[:8]
                out = bytearray(struct.pack("<4sBB2s", MAGIC, OP_LIST_R, len(open_rooms), my_cc))
                for r in open_rooms:
                    age = max(0, min(65535, int(now - r.created)))
                    rcc = self.geo.get(r.host[0])
                    out += struct.pack("<HH12s2s", r.code, age, r.name, rcc)
                self.sock.sendto(bytes(out), addr)
                return

            if op == OP_JOIN:
                code = arg2
                self.geo.get(addr[0])
                r = self.rooms.get(code)
                if not r:
                    self.sock.sendto(struct.pack("<4sBBH", MAGIC, OP_ERROR, ERR_NOT_FOUND, code), addr)
                    return
                if r.guest is not None and r.guest != addr:
                    self.sock.sendto(struct.pack("<4sBBH", MAGIC, OP_ERROR, ERR_FULL, code), addr)
                    return
                if r.host == addr:
                    return
                self._remove_addr(addr)
                r.guest = addr
                r.last_seen = now
                self.addr_room[addr] = code
                self._send_paired(r)
                print(f"[rbu_relay] Room {code} paired: host={r.host} <-> guest={r.guest}", flush=True)
                return

            if op == OP_KEEP:
                code = self.addr_room.get(addr, arg2)
                r = self.rooms.get(code)
                if r and (r.host == addr or r.guest == addr):
                    r.last_seen = now
                    if r.guest is not None:
                        self._send_paired(r)
                return

            if op == OP_LEAVE:
                self._remove_addr(addr)
                return
            return

        # Raw gameplay packet relay (zero overhead!)
        code = self.addr_room.get(addr)
        if code is None:
            return
        r = self.rooms.get(code)
        if not r or not r.guest:
            return
        r.last_seen = now
        peer = r.guest if addr == r.host else r.host
        try:
            self.sock.sendto(data, peer)
        except OSError:
            pass

    def _handle_xfer(self, data: bytes, addr, now: float):
        if len(data) >= 8 and data[:4] == MAGIC and data[4] == OP_XPAIR:
            role = data[5]
            code = struct.unpack_from("<H", data, 6)[0]
            xr = self.xrooms.setdefault(code, {"host": None, "guest": None, "last": now})
            xr["last"] = now
            if role == 1:
                xr["host"] = addr
            else:
                xr["guest"] = addr
            if xr["host"] and xr["guest"]:
                self.xaddr_peer[xr["host"]] = (xr["guest"], code)
                self.xaddr_peer[xr["guest"]] = (xr["host"], code)
            return

        entry = self.xaddr_peer.get(addr)
        if not entry:
            return
        peer, code = entry
        xr = self.xrooms.get(code)
        if xr:
            xr["last"] = now
        try:
            self.xsock.sendto(data, peer)
        except OSError:
            pass

    def _cleanup(self, now: float):
        dead = []
        for code, r in self.rooms.items():
            ttl = ROOM_TTL_ACTIVE if r.guest else ROOM_TTL_WAIT
            if now - r.last_seen > ttl:
                dead.append(code)
        for code in dead:
            r = self.rooms.pop(code, None)
            if r:
                self.addr_room.pop(r.host, None)
                if r.guest:
                    self.addr_room.pop(r.guest, None)
                print(f"[rbu_relay] Room {code} expired", flush=True)

        xdead = [c for c, xr in self.xrooms.items() if now - xr["last"] > XFER_TTL]
        for c in xdead:
            xr = self.xrooms.pop(c, None)
            if xr:
                if xr["host"]:
                    self.xaddr_peer.pop(xr["host"], None)
                if xr["guest"]:
                    self.xaddr_peer.pop(xr["guest"], None)

    def run(self):
        last_gc = time.monotonic()
        while True:
            rlist, _, _ = select.select([self.sock, self.xsock], [], [], 1.0)
            now = time.monotonic()
            for s in rlist:
                for _ in range(64):
                    try:
                        data, addr = s.recvfrom(2048)
                    except BlockingIOError:
                        break
                    except OSError:
                        break
                    if s is self.sock:
                        self._handle_game(data, addr, now)
                    else:
                        self._handle_xfer(data, addr, now)
            if now - last_gc >= 5.0:
                last_gc = now
                self._cleanup(now)


def main():
    ap = argparse.ArgumentParser(description="UnpluggedDeluxe UDP Room & Relay Server")
    ap.add_argument("--host", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=19733)
    ap.add_argument("--xport", type=int, default=19734)
    args = ap.parse_args()
    RelayServer(args.host, args.port, args.xport).run()


if __name__ == "__main__":
    main()
