"""Tests for the H5-5b TSan host run's helpers (zone-hosts.md slice H5-5b): utils/scripts/hs_tsan_report.py (counts
and groups TSan reports) and utils/scripts/hs_ws_log.py (the WebSocket API log subscriber), the latter against a
small WebSocket server in a thread that speaks as the zone's API does.

Run: python3 -m unittest discover -s utils/scripts/tests -p 'test_hs_*.py'
"""

import contextlib
import importlib.util
import io
import json
import os
from pathlib import Path
import socket
import sys
import tempfile
import threading
import time
import unittest


def load(name):
    spec = importlib.util.spec_from_file_location(name, Path(__file__).parents[1] / f"{name}.py")
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


TR = load("hs_tsan_report")
WS = load("hs_ws_log")
CP = load("hs_ci_paths")

RACE = """==================
WARNING: ThreadSanitizer: data race (pid=4242)
  Write of size 8 at 0x7b0400000000 by thread T3:
    #0 Foo::Bar() zone/foo.cpp:10 (zone+0x1234)
SUMMARY: ThreadSanitizer: data race zone/foo.cpp:10 in Foo::Bar()
==================
"""
LEAK = """==================
WARNING: ThreadSanitizer: thread leak (pid=4242)
SUMMARY: ThreadSanitizer: thread leak (zone+0x99) in pthread_create
==================
ThreadSanitizer: reported 3 warnings
"""


def report_main(argv):
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        rc = TR.main(argv)
    return rc, out.getvalue()


class TsanReportTest(unittest.TestCase):
    def test_counts_and_groups(self):
        r = TR.Report()
        r.add_text(RACE + RACE + LEAK, "x")
        self.assertEqual(r.reports, 3)
        self.assertEqual(r.fatal, 0)
        self.assertFalse(r.clean())
        lines = r.lines()
        self.assertIn("reports 3", lines)
        # the most frequent first
        self.assertTrue(lines[3].strip().startswith("2 SUMMARY: ThreadSanitizer: data race zone/foo.cpp:10"))
        self.assertTrue(lines[4].strip().startswith("1 SUMMARY: ThreadSanitizer: thread leak"))

    def test_fatal_is_not_clean(self):
        r = TR.Report()
        r.add_text("==1==FATAL: ThreadSanitizer: unexpected memory mapping 0x1-0x2\n")
        self.assertEqual(r.reports, 0)
        self.assertEqual(r.fatal, 1)
        self.assertFalse(r.clean())

    def test_clean_text(self):
        r = TR.Report()
        r.add_text("[Zone] Zone [qeynos] started\nnothing to see\nThreadSanitizer is fine\n")
        self.assertTrue(r.clean())

    def test_folder_and_files(self):
        with tempfile.TemporaryDirectory() as d:
            # an empty folder is clean: TSan writes log_path.<pid> only at its first report
            rc, out = report_main([d])
            self.assertEqual(rc, 0)
            self.assertIn("files 0", out)
            Path(d, "tsan.100").write_text(RACE)
            Path(d, "tsan.200").write_text(LEAK)
            os.mkdir(os.path.join(d, "sub"))  # not walked
            Path(d, "sub", "tsan.300").write_text(RACE)
            rc, out = report_main([d])
            self.assertEqual(rc, 1)
            self.assertIn("files 2", out)
            self.assertIn("reports 2", out)
            rc, out = report_main([os.path.join(d, "tsan.200")])
            self.assertEqual(rc, 1)
            self.assertIn("reports 1", out)

    def test_missing_path(self):
        rc, _ = report_main(["/nonexistent/h5_5b"])
        self.assertEqual(rc, 0)
        with contextlib.redirect_stderr(io.StringIO()):
            rc, _ = report_main(["--require-files", "/nonexistent/h5_5b"])
        self.assertEqual(rc, 2)


class FakeZoneApi(threading.Thread):
    """One connection, served as zone/api_service.cpp and common/net/websocket_server*.cpp do: login (Ok for the
    right password), subscribe, then `events` log events (one split in two fragments, a ping between), then a close
    frame, or nothing more when close is False. stall > 0: event 0's frame stops in its payload and event 1 between
    its fragments for that many seconds (longer than the client's 0.5 s read timeout)."""

    def __init__(self, events=3, password="pw", close=True, stall=0):
        super().__init__(daemon=True)
        self.srv = socket.socket()
        self.srv.bind(("127.0.0.1", 0))
        self.srv.listen(1)
        self.port = self.srv.getsockname()[1]
        self.events, self.password, self.close, self.stall = events, password, close, stall
        self.requests = []
        self.pong = False
        self.done = threading.Event()

    def send(self, s, opcode, payload, fin=True):
        frame = bytearray(WS.encode_frame(opcode, payload, mask_key=b""))
        if not fin:
            frame[0] &= 0x7F
        s.sendall(bytes(frame))

    def run(self):
        s, _ = self.srv.accept()
        try:
            conn = WS.Conn(s)
            while b"\r\n\r\n" not in conn.buf:
                conn.buf += s.recv(4096)
            head, conn.buf = conn.buf.split(b"\r\n\r\n", 1)
            key = [l.split(":", 1)[1].strip() for l in head.decode().split("\r\n") if l.lower().startswith("sec-websocket-key")][0]
            s.sendall(("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                       f"Sec-WebSocket-Accept: {WS.accept_key(key)}\r\n\r\n").encode())
            for _ in range(2):
                fin, opcode, payload = conn.read_frame()
                req = json.loads(payload)
                self.requests.append(req)
                if req["method"] == "login":
                    ok = req["params"][1] == self.password
                    data = {"status": "Ok" if ok else "Not Authorized"}
                else:
                    data = {"status": "Ok"}
                self.send(s, WS.OP_TEXT, json.dumps({"type": "method", "data": data, "method": req["method"],
                                                      "id": req["id"]}))
                if req["method"] == "login" and not ok:
                    return
            for i in range(self.events):
                ev = json.dumps({"type": "event", "event": 1, "data": {"log_category": 1, "msg": f"line {i}"}})
                if i == 0 and self.stall:
                    frame = WS.encode_frame(WS.OP_TEXT, ev, mask_key=b"")
                    s.sendall(frame[:1])
                    time.sleep(self.stall)
                    s.sendall(frame[1:len(frame) // 2])
                    time.sleep(self.stall)
                    s.sendall(frame[len(frame) // 2:])
                elif i == 1:
                    half = len(ev) // 2
                    self.send(s, WS.OP_TEXT, ev[:half], fin=False)
                    if self.stall:
                        time.sleep(self.stall)
                    self.send(s, WS.OP_PING, b"p")
                    self.send(s, WS.OP_CONT, ev[half:])
                    fin, opcode, payload = conn.read_frame()
                    self.pong = opcode == WS.OP_PONG and payload == b"p"
                else:
                    self.send(s, WS.OP_TEXT, ev)
            # an event of another kind is not counted
            self.send(s, WS.OP_TEXT, json.dumps({"type": "event", "event": 2, "data": {}}))
            if self.close:
                self.send(s, WS.OP_CLOSE, b"\x03\xe8")
                try:
                    conn.read_frame()  # the client's close
                except WS.Closed:
                    pass
            else:
                self.done.wait(5)
        finally:
            s.close()
            self.srv.close()


class WsLogTest(unittest.TestCase):
    def test_accept_key(self):
        # RFC 6455 1.3's example
        self.assertEqual(WS.accept_key("dGhlIHNhbXBsZSBub25jZQ=="), "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=")

    def test_frames_round_trip(self):
        for n in (0, 5, 125, 126, 300, 65535, 65536):
            payload = bytes(i % 251 for i in range(n))
            a, b = socket.socketpair()
            try:
                a.sendall(WS.encode_frame(WS.OP_BINARY, payload, mask_key=b"\x01\x02\x03\x04"))
                fin, opcode, got = WS.Conn(b).read_frame()
                self.assertTrue(fin)
                self.assertEqual(opcode, WS.OP_BINARY)
                self.assertEqual(got, payload)
            finally:
                a.close()
                b.close()

    def test_client_frames_are_masked(self):
        frame = WS.encode_frame(WS.OP_TEXT, "hello")
        self.assertTrue(frame[1] & 0x80)
        self.assertNotIn(b"hello", frame)

    def run_client(self, server, password="pw", seconds=10, stop=None):
        server.start()
        out = io.StringIO()
        result = WS.run("127.0.0.1", server.port, "admin", password, seconds, 1, out=out, stop=stop)
        server.done.set()
        server.join(5)
        return result, out.getvalue()

    def test_subscribes_counts_and_sees_the_close(self):
        server = FakeZoneApi(events=3)
        (status, reason, events, first, last), out = self.run_client(server)
        self.assertEqual(status, 0, out)
        self.assertEqual(reason, "closed")
        self.assertEqual(events, 3)
        self.assertGreater(first, 0)
        self.assertGreaterEqual(last, first)
        self.assertTrue(server.pong)
        self.assertEqual([r["method"] for r in server.requests], ["login", "subscribe"])
        self.assertEqual(server.requests[1]["params"], [1])
        self.assertIn("LOGIN Ok", out)
        self.assertIn("SUBSCRIBE Ok", out)
        self.assertIn("END reason=closed events=3", out)

    def test_read_timeouts_inside_a_frame_and_a_message(self):
        # the TSan zone is slow: a frame or a fragmented message that spans the client's 0.5 s read timeout
        server = FakeZoneApi(events=3, stall=1.2)
        (status, reason, events, *_), out = self.run_client(server)
        self.assertEqual((status, reason, events), (0, "closed", 3), out)
        self.assertTrue(server.pong)

    def test_partial_frame_kept_across_a_timeout(self):
        a, b = socket.socketpair()
        try:
            conn = WS.Conn(b)
            b.settimeout(0.2)
            frame = WS.encode_frame(WS.OP_TEXT, "x" * 300, mask_key=b"")
            for cut in (1, 3, len(frame) - 1):
                a.sendall(frame[:cut])
                with self.assertRaises(socket.timeout):
                    conn.read_message()
                a.sendall(frame[cut:])
                self.assertEqual(conn.read_message(), "x" * 300)
            self.assertEqual(conn.buf, b"")
        finally:
            a.close()
            b.close()

    def test_login_refused(self):
        server = FakeZoneApi(password="other")
        (status, reason, events, *_), out = self.run_client(server, password="pw")
        self.assertEqual(status, 1)
        self.assertEqual(reason, "error")
        self.assertIn("LOGIN Not Authorized", out)

    def test_timeout_and_stop(self):
        server = FakeZoneApi(events=1, close=False)
        (status, reason, events, *_), out = self.run_client(server, seconds=1.5)
        self.assertEqual((status, reason, events), (0, "timeout", 1))
        server = FakeZoneApi(events=0, close=False)
        (status, reason, *_), out = self.run_client(server, stop=lambda: True)
        self.assertEqual((status, reason), (0, "signal"))

    def test_no_listener(self):
        s = socket.socket()
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
        s.close()
        out = io.StringIO()
        status, reason, *_ = WS.run("127.0.0.1", port, "admin", "pw", 1, 1, out=out)
        self.assertEqual((status, reason), (1, "error"))
        self.assertIn("END reason=error", out.getvalue())


class CiPathsTest(unittest.TestCase):
    def test_touches(self):
        self.assertTrue(CP.touches(["zone/zone.cpp"], ["zone", "common"]))
        self.assertTrue(CP.touches(["docs/x.md", "common/net/a.cpp"], ["zone", "common/"]))
        self.assertFalse(CP.touches(["zoneserver/a.cpp", "docs/zone/b.md"], ["zone"]))
        self.assertFalse(CP.touches([], ["zone"]))

    def test_touches_single_files(self):
        gate = ["zone", "common", "libs", "tests", "CMakeLists.txt", "vcpkg.json", "utils/scripts/tsan.supp"]
        self.assertTrue(CP.touches(["utils/scripts/tsan.supp"], gate))
        self.assertTrue(CP.touches(["CMakeLists.txt"], gate))
        self.assertTrue(CP.touches(["vcpkg.json"], gate))
        self.assertTrue(CP.touches(["libs/luabind/src/class_registry.cpp"], gate))
        self.assertTrue(CP.touches(["tests/zone_host_test.h"], gate))
        # a file target is that file only
        self.assertFalse(CP.touches(["world/CMakeLists.txt", "utils/scripts/tsan.supp.bak"], gate))
        self.assertFalse(CP.touches(["vcpkg.json5", "docs/CMakeLists.txt"], gate))

    def git(self, d, *args):
        import subprocess
        return subprocess.run(["git", "-C", d, "-c", "user.name=t", "-c", "user.email=t@t", *args], check=True,
                              capture_output=True, text=True).stdout.strip()

    def test_decide_on_a_repository(self):
        with tempfile.TemporaryDirectory() as d:
            self.git(d, "init", "-q")
            Path(d, "docs").mkdir()
            Path(d, "docs", "a.md").write_text("a")
            self.git(d, "add", ".")
            self.git(d, "commit", "-q", "-m", "a")
            base = self.git(d, "rev-parse", "HEAD")
            Path(d, "docs", "a.md").write_text("b")
            self.git(d, "commit", "-q", "-am", "b")
            docs_only = self.git(d, "rev-parse", "HEAD")
            Path(d, "zone").mkdir()
            Path(d, "zone", "z.cpp").write_text("z")
            self.git(d, "add", ".")
            self.git(d, "commit", "-q", "-m", "z")
            cwd = os.getcwd()
            os.chdir(d)
            try:
                self.assertFalse(CP.decide(base, docs_only, ["zone", "common"]))
                self.assertTrue(CP.decide(base, "HEAD", ["zone", "common"]))
                self.assertTrue(CP.decide(docs_only, "HEAD", ["zone"]))
                # it cannot tell: it runs
                self.assertTrue(CP.decide("", "HEAD", ["zone"]))
                self.assertTrue(CP.decide("0" * 40, "HEAD", ["zone"]))
                self.assertTrue(CP.decide("1" * 40, "HEAD", ["zone"]))
                out = io.StringIO()
                with contextlib.redirect_stdout(out):
                    self.assertEqual(CP.main([base, docs_only, "zone", "common"]), 0)
                self.assertEqual(out.getvalue().strip(), "run=false")
            finally:
                os.chdir(cwd)


if __name__ == "__main__":
    unittest.main()
