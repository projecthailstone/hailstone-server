#!/usr/bin/env python3
"""A WebSocket API log subscriber for a zone (docs/server/zone-hosts.md slice H5-5b).

Each zone opens the stock WebSocket API on its own port (TCP, the zone's UDP port number). This connects to one,
logs in, subscribes to the log event (EQ::Net::SubscriptionEventLog, 1) and counts the events until the zone closes
the connection, the time is up or it gets SIGTERM/SIGINT. Python's standard library only (the server container has
no websocket module). It prints, one per line:

    OPEN <host>:<port>
    LOGIN Ok                      (or LOGIN <the server's answer>; then END)
    SUBSCRIBE Ok
    END reason=<closed|timeout|signal|error> events=N first=<unix s> last=<unix s> [error=...]

first/last are the arrival times of the first and the last event (0 when none). Exit status 0 when it logged in
and subscribed, 1 otherwise.

The login: the zone checks the account table first, then lets "admin" in from 127.0.0.1 with any password
(common/net/websocket_server.cpp), so run it inside the server container with the default user. The password is
read from WS_PASS (never printed); the default is a placeholder.

Usage: hs_ws_log.py --port PORT [--host 127.0.0.1] [--user USER] [--seconds 600] [--event 1]
"""

import argparse
import base64
import hashlib
import json
import os
import signal
import socket
import struct
import sys
import time

GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
OP_CONT, OP_TEXT, OP_BINARY, OP_CLOSE, OP_PING, OP_PONG = 0x0, 0x1, 0x2, 0x8, 0x9, 0xA


class Closed(Exception):
    """The peer closed the connection (a close frame or EOF)."""


def accept_key(key):
    """The Sec-WebSocket-Accept value for a Sec-WebSocket-Key (RFC 6455 4.2.2)."""
    return base64.b64encode(hashlib.sha1((key + GUID).encode("ascii")).digest()).decode("ascii")


def encode_frame(opcode, payload, mask_key=None):
    """One final frame. A client masks every frame (mask_key: 4 bytes; None draws one); a server passes b''."""
    if isinstance(payload, str):
        payload = payload.encode("utf-8")
    if mask_key is None:
        mask_key = os.urandom(4)
    head = bytearray([0x80 | opcode])
    mask_bit = 0x80 if mask_key else 0
    n = len(payload)
    if n < 126:
        head.append(mask_bit | n)
    elif n < 65536:
        head.append(mask_bit | 126)
        head += struct.pack("!H", n)
    else:
        head.append(mask_bit | 127)
        head += struct.pack("!Q", n)
    if mask_key:
        head += mask_key
        payload = bytes(b ^ mask_key[i % 4] for i, b in enumerate(payload))
    return bytes(head) + payload


class Conn:
    """A client connection: the handshake, then whole messages (fragments joined, pings answered).

    A socket timeout may fire anywhere (run() reads with a 0.5 s timeout): bytes are taken out of the buffer only as
    whole frames, and the fragments of a message gathered so far are kept on the connection, so the next read
    carries on where the timed-out one stopped."""

    def __init__(self, sock):
        self.sock = sock
        self.buf = b""
        self._parts, self._kind = [], None

    def handshake(self, host, port, path="/"):
        key = base64.b64encode(os.urandom(16)).decode("ascii")
        req = (
            f"GET {path} HTTP/1.1\r\nHost: {host}:{port}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
            f"Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n"
        )
        self.sock.sendall(req.encode("ascii"))
        while b"\r\n\r\n" not in self.buf:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise Closed("eof in the handshake")
            self.buf += chunk
        head, self.buf = self.buf.split(b"\r\n\r\n", 1)
        lines = head.decode("latin-1").split("\r\n")
        if " 101 " not in lines[0] + " ":
            raise ValueError(f"no upgrade: {lines[0]}")
        headers = {}
        for line in lines[1:]:
            if ":" in line:
                k, v = line.split(":", 1)
                headers[k.strip().lower()] = v.strip()
        if headers.get("sec-websocket-accept") != accept_key(key):
            raise ValueError("bad Sec-WebSocket-Accept")

    def _take_frame(self):
        """The frame at the front of the buffer, taken out of it, or None (buffer untouched) when it is not whole."""
        buf = self.buf
        if len(buf) < 2:
            return None
        b0, b1 = buf[0], buf[1]
        n, pos = b1 & 0x7F, 2
        if n == 126:
            if len(buf) < 4:
                return None
            (n,) = struct.unpack("!H", buf[2:4])
            pos = 4
        elif n == 127:
            if len(buf) < 10:
                return None
            (n,) = struct.unpack("!Q", buf[2:10])
            pos = 10
        mask = None
        if b1 & 0x80:
            if len(buf) < pos + 4:
                return None
            mask = buf[pos:pos + 4]
            pos += 4
        if len(buf) < pos + n:
            return None
        payload = buf[pos:pos + n]
        self.buf = buf[pos + n:]
        if mask:
            payload = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
        return bool(b0 & 0x80), b0 & 0x0F, payload

    def read_frame(self):
        """The next whole frame (fin, opcode, payload). A socket timeout leaves the partial frame in the buffer."""
        while True:
            frame = self._take_frame()
            if frame is not None:
                return frame
            chunk = self.sock.recv(65536)
            if not chunk:
                raise Closed("eof")
            self.buf += chunk

    def send_text(self, text):
        self.sock.sendall(encode_frame(OP_TEXT, text))

    def read_message(self):
        """The next text or binary message (str or bytes); raises Closed at a close frame or EOF."""
        while True:
            fin, opcode, payload = self.read_frame()
            if opcode == OP_CLOSE:
                try:
                    self.sock.sendall(encode_frame(OP_CLOSE, payload[:2]))
                except OSError:
                    pass
                raise Closed("close frame")
            if opcode == OP_PING:
                self.sock.sendall(encode_frame(OP_PONG, payload))
                continue
            if opcode == OP_PONG:
                continue
            if opcode in (OP_TEXT, OP_BINARY):
                self._kind, self._parts = opcode, [payload]
            elif opcode == OP_CONT:
                self._parts.append(payload)
            if fin and self._kind is not None:
                data, kind = b"".join(self._parts), self._kind
                self._parts, self._kind = [], None
                return data.decode("utf-8", errors="replace") if kind == OP_TEXT else data


def call(conn, request_id, method, params, on_event=None):
    """Sends one API call and returns its answer's JSON; events that arrive first go to on_event."""
    conn.send_text(json.dumps({"id": request_id, "method": method, "params": params}))
    while True:
        msg = json.loads(conn.read_message())
        if msg.get("type") == "event":
            if on_event:
                on_event(msg)
            continue
        if msg.get("type") == "method" and (msg.get("id") in (None, request_id)):
            return msg


def answer_status(msg):
    if "error" in msg:
        return str(msg["error"])
    return str((msg.get("data") or {}).get("status", "no status"))


def run(host, port, user, password, seconds, event, out=sys.stdout, stop=None):
    """Subscribes and counts events; returns (exit status, end reason, events, first, last)."""
    stats = {"events": 0, "first": 0.0, "last": 0.0}

    def on_event(msg):
        if msg.get("event") == event:
            now = time.time()
            stats["events"] += 1
            stats["first"] = stats["first"] or now
            stats["last"] = now

    def end(reason, status, error=None):
        line = (f"END reason={reason} events={stats['events']} first={stats['first']:.3f} "
                f"last={stats['last']:.3f}")
        if error:
            line += f" error={error}"
        print(line, file=out, flush=True)
        return status, reason, stats["events"], stats["first"], stats["last"]

    subscribed = False
    try:
        sock = socket.create_connection((host, port), timeout=10)
    except OSError as e:
        return end("error", 1, f"connect: {e}")
    try:
        conn = Conn(sock)
        conn.handshake(host, port)
        print(f"OPEN {host}:{port}", file=out, flush=True)
        st = answer_status(call(conn, "1", "login", [user, password], on_event))
        print(f"LOGIN {st}", file=out, flush=True)
        if st != "Ok":
            return end("error", 1, "login refused")
        st = answer_status(call(conn, "2", "subscribe", [event], on_event))
        print(f"SUBSCRIBE {st}", file=out, flush=True)
        if st != "Ok":
            return end("error", 1, "subscribe refused")
        subscribed = True
        deadline = time.time() + seconds
        while True:
            if stop is not None and stop():
                return end("signal", 0)
            left = deadline - time.time()
            if left <= 0:
                return end("timeout", 0)
            sock.settimeout(min(left, 0.5))
            try:
                msg = conn.read_message()
            except socket.timeout:
                continue
            try:
                parsed = json.loads(msg)
            except (TypeError, ValueError):
                continue
            if parsed.get("type") == "event":
                on_event(parsed)
    except Closed:
        return end("closed", 0 if subscribed else 1)
    except (OSError, ValueError) as e:
        return end("error", 0 if subscribed else 1, str(e).replace(" ", "_"))
    finally:
        sock.close()


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, required=True)
    ap.add_argument("--user", default="admin")
    ap.add_argument("--seconds", type=float, default=600)
    ap.add_argument("--event", type=int, default=1, help="the subscription event (1: log)")
    args = ap.parse_args(argv)
    flag = {"stop": False}

    def on_signal(_sig, _frame):
        flag["stop"] = True

    signal.signal(signal.SIGTERM, on_signal)
    signal.signal(signal.SIGINT, on_signal)
    status, *_ = run(args.host, args.port, args.user, os.environ.get("WS_PASS", "x"), args.seconds, args.event,
                     stop=lambda: flag["stop"])
    return status


if __name__ == "__main__":
    sys.exit(main())
