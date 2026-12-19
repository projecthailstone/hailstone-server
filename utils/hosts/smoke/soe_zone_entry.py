#!/usr/bin/env python3
# Slice H5-5d, live helper for h5_5d.sh: opens one SOE session to HOST:PORT and sends a stock RoF2 zone-in's first
# packet (OP_ZoneEntry, wire 0x5089, a 76-byte ClientZoneEntry_Struct with NAME), so the stream identifier there
# matches RoF2_zone, not RoF2_resume. On a host's resume port the endpoint must close it ("only resume hellos are taken
# here"). Prints what it saw; exit 0 when the session was answered and then closed by the server (SessionDisconnect)
# within WAIT seconds, 1 otherwise, 2 on bad arguments.
#
#   python3 -I soe_zone_entry.py HOST PORT [NAME] [WAIT]
#
# The SOE framing follows the server's (common/net/reliable_stream_connection.cpp): SessionRequest (protocol 3),
# SessionResponse (encode key, CRC bytes, encode passes), then one OP_Packet (sequence 0) carrying the app packet; a
# compression pass gets the 0xa5 "not compressed" flag, an XOR pass is not supported (zones use compression or none).
import os
import socket
import struct
import sys
import time
import zlib

OP_SESSION_REQUEST = 0x01
OP_SESSION_RESPONSE = 0x02
OP_SESSION_DISCONNECT = 0x05
OP_PACKET = 0x09
ENCODE_NONE, ENCODE_COMPRESSION, ENCODE_XOR = 0, 1, 4
ROF2_OP_ZONE_ENTRY = 0x5089


def crc(data, key, nbytes):
    c = zlib.crc32(struct.pack("<I", key & 0xFFFFFFFF) + data) & 0xFFFFFFFF
    if nbytes == 2:
        return struct.pack(">H", c & 0xFFFF)
    if nbytes == 4:
        return struct.pack(">I", c)
    return b""


def main():
    if len(sys.argv) < 3:
        print(__doc__ or "usage: soe_zone_entry.py HOST PORT [NAME] [WAIT]")
        return 2
    host, port = sys.argv[1], int(sys.argv[2])
    name = (sys.argv[3] if len(sys.argv) > 3 else "Zoneinprobe").encode()[:63]
    wait = float(sys.argv[4]) if len(sys.argv) > 4 else 5.0

    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(0.5)
    to = (host, port)
    code = struct.unpack(">I", os.urandom(4))[0]
    s.sendto(struct.pack(">BBIII", 0, OP_SESSION_REQUEST, 3, code, 512), to)

    reply = None
    end = time.time() + 3
    while time.time() < end and reply is None:
        try:
            d, _ = s.recvfrom(4096)
        except socket.timeout:
            s.sendto(struct.pack(">BBIII", 0, OP_SESSION_REQUEST, 3, code, 512), to)
            continue
        if len(d) >= 17 and d[0] == 0 and d[1] == OP_SESSION_RESPONSE:
            reply = d
    if reply is None:
        print(f"no SessionResponse from {host}:{port}")
        return 1
    _, _, rcode, key, crc_bytes, pass1, pass2, maxlen = struct.unpack(">BBIIBBBI", reply[:17])
    print(f"session: code {rcode:#x}, crc bytes {crc_bytes}, passes {pass1}/{pass2}, max {maxlen}")
    if ENCODE_XOR in (pass1, pass2):
        print("the server asks for an XOR pass: not supported here")
        return 1

    payload = struct.pack("<I", 0) + name.ljust(64, b"\0") + struct.pack("<II", 0, 0)  # 76 bytes
    app = struct.pack("<H", ROF2_OP_ZONE_ENTRY) + payload  # low byte 0x89 is not 0: no extra 0 byte
    body = struct.pack(">H", 0) + app  # sequence 0
    if ENCODE_COMPRESSION in (pass1, pass2):
        body = b"\xa5" + body  # "not compressed"
    pkt = bytes([0, OP_PACKET]) + body
    pkt += crc(pkt, key, crc_bytes)
    s.sendto(pkt, to)
    print(f"sent OP_ZoneEntry ({len(payload)} bytes) as [{name.decode()}]")

    end = time.time() + wait
    while time.time() < end:
        try:
            d, _ = s.recvfrom(4096)
        except socket.timeout:
            continue
        if len(d) >= 2 and d[0] == 0 and d[1] == OP_SESSION_DISCONNECT:
            print("closed by the server (SessionDisconnect)")
            return 0
    print(f"no SessionDisconnect within {wait} s")
    return 1


if __name__ == "__main__":
    sys.exit(main())
