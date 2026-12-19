#!/usr/bin/env python3
"""World's telnet console, one command (slice H5-5c's live test, utils/hosts/smoke/host_zones.sh).

Run inside the server's container (a connection from 127.0.0.1 is the console's admin without a login):

    docker exec -i hailstorm-server python3 - "zonehosts" < world_console.py
    python3 world_console.py "zonehost stop t1 qeynos" [--port 9000] [--wait 2]

Prints what the console answered between the command and `quit` (no prompt lines). Exit 0 when the console took the
connection, 1 when it did not answer.
"""
import argparse
import socket
import sys
import time


def read_for(sock, seconds):
    out = b""
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        sock.settimeout(max(0.05, end - time.monotonic()))
        try:
            chunk = sock.recv(65536)
        except socket.timeout:
            break
        if not chunk:
            break
        out += chunk
    return out


def main():
    p = argparse.ArgumentParser()
    p.add_argument("command")
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--port", type=int, default=9000)
    p.add_argument("--wait", type=float, default=2.0, help="seconds to read the answer")
    a = p.parse_args()
    try:
        s = socket.create_connection((a.host, a.port), timeout=5)
    except OSError as e:
        print(f"world console: no connection to {a.host}:{a.port}: {e}", file=sys.stderr)
        return 1
    greeting = read_for(s, 1.0)
    if b"assuming admin" not in greeting:
        print("world console: not taken as admin (the connection must come from 127.0.0.1)", file=sys.stderr)
        s.close()
        return 1
    s.sendall(a.command.encode() + b"\n")
    answer = read_for(s, a.wait)
    try:
        s.sendall(b"quit\n")
    except OSError:
        pass
    s.close()
    for line in answer.decode(errors="replace").replace("\r", "").split("\n"):
        line = line.strip("\x00 ")
        if line and not line.endswith(">") and line != a.command:
            print(line)
    return 0


if __name__ == "__main__":
    sys.exit(main())
