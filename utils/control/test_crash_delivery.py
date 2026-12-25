import contextlib
import json
import shutil
import sqlite3
import ssl
import subprocess
import tempfile
import threading
import time
import unittest
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
from unittest.mock import call, patch

import crash_alerts as alerts


class TLSDeliveryTest(unittest.TestCase):
    @unittest.skipUnless(shutil.which("openssl"), "openssl is required")
    def test_retry_then_receipt_suppression(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        cert, key, state, url = (root / n for n in ("cert.pem", "key.pem", "state.db", "url"))
        subprocess.run(
            ["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
             "-subj", "/CN=localhost", "-addext", "subjectAltName=IP:127.0.0.1",
             "-keyout", str(key), "-out", str(cert)],
            check=True, capture_output=True, timeout=30)
        requests, statuses = [], iter((503, 200))

        class Handler(BaseHTTPRequestHandler):
            def do_POST(self):
                body = self.rfile.read(int(self.headers["Content-Length"]))
                requests.append((self.path, json.loads(body), sorted(self.headers.items())))
                self.send_response(next(statuses, 500))
                self.send_header("Content-Length", "0")
                self.end_headers()

            def log_message(self, *args):
                pass

        server = HTTPServer(("127.0.0.1", 0), Handler)
        self.addCleanup(server.server_close)
        server_tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        server_tls.load_cert_chain(cert, key)
        server.socket = server_tls.wrap_socket(server.socket, server_side=True)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        self.addCleanup(thread.join, 5)
        self.addCleanup(server.shutdown)

        path = "/api/webhooks/123/synthetic_token_123456"
        url.write_text("https://discord.com" + path + "\n")
        url.chmod(0o600)
        destination = alerts.read_destination(url)
        alerts.initialize(state)
        with contextlib.closing(sqlite3.connect(state)) as db:
            since, = db.execute("SELECT start FROM activation").fetchone()
        while time.time() < since + 0.05:  # margin for coarse file mtimes
            time.sleep(0.01)
        row = {"pid": 42, "time": since, "signal": 11, "thread_kind": "zone",
               "player": "private-player", "stack": "private-stack", "token": "private-token"}
        (root / "one.rec").write_text(json.dumps(row) + "\n")

        real_connection = alerts.http.client.HTTPSConnection
        trust = ssl.create_default_context(cafile=str(cert))
        connections = []

        def factory(host, timeout):
            connection = real_connection("127.0.0.1", server.server_port,
                                         timeout=timeout, context=trust)
            connections.append(connection)
            return connection

        with patch.object(alerts, "http") as transport:
            mocked = transport.client.HTTPSConnection
            mocked.side_effect = factory
            with self.assertRaisesRegex(OSError, "^Delivery failed$"):
                alerts.poll(root, state, destination)
            self.assertEqual(alerts.poll(root, state, destination), 1)
            self.assertEqual(alerts.poll(root, state, destination), 0)

        self.assertEqual(mocked.call_args_list, [call("discord.com", timeout=8)] * 2)
        self.assertEqual((trust.verify_mode, trust.check_hostname), (ssl.CERT_REQUIRED, True))
        for connection in connections:
            self.assertIsInstance(connection, real_connection)
            self.assertEqual((connection.host, connection.port), ("127.0.0.1", server.server_port))
        payload = {"content": f"Hailstone zone process crashed <t:{since}:F> (signal 11, zone thread).",
                   "allowed_mentions": {"parse": []}}
        headers = sorted({"Host": f"127.0.0.1:{server.server_port}", "Accept-Encoding": "identity",
                          "Content-Length": str(len(json.dumps(payload))),
                          "Content-Type": "application/json"}.items())
        self.assertEqual(requests, [(path + "?wait=true", payload, headers)] * 2)

    @unittest.skipUnless(shutil.which("openssl"), "openssl is required")
    def test_full_report_chunks_use_tls_and_receipt_after_delivery(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        cert, key, state, url = (root / n for n in ("cert.pem", "key.pem", "state.db", "url"))
        subprocess.run(
            ["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
             "-subj", "/CN=localhost", "-addext", "subjectAltName=IP:127.0.0.1",
             "-keyout", str(key), "-out", str(cert)],
            check=True, capture_output=True, timeout=30)
        requests = []

        class Handler(BaseHTTPRequestHandler):
            def do_POST(self):
                body = self.rfile.read(int(self.headers["Content-Length"]))
                requests.append((self.path, json.loads(body)))
                self.send_response(200)
                self.send_header("Content-Length", "0")
                self.end_headers()

            def log_message(self, *args):
                pass

        server = HTTPServer(("127.0.0.1", 0), Handler)
        self.addCleanup(server.server_close)
        server_tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        server_tls.load_cert_chain(cert, key)
        server.socket = server_tls.wrap_socket(server.socket, server_side=True)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        self.addCleanup(thread.join, 5)
        self.addCleanup(server.shutdown)

        path = "/api/webhooks/123/synthetic_token_123456"
        url.write_text("https://discord.com" + path + "\n")
        url.chmod(0o600)
        destination = alerts.read_destination(url)
        alerts.initialize(state)
        with contextlib.closing(sqlite3.connect(state)) as db:
            since, = db.execute("SELECT start FROM report_activation").fetchone()
        while time.time() < since + 0.05:
            time.sleep(0.01)
        reports = root / "logs" / "crashes"
        reports.mkdir(parents=True)
        directory = root / "logs" / "crash"
        directory.mkdir()
        report_id = "a" * 32
        report = "synthetic diagnostic sentinel\n" * 200 + "[HS] Crash report complete\n"
        (reports / f"crash-{report_id}.log").write_text(report)

        real_connection = alerts.http.client.HTTPSConnection
        trust = ssl.create_default_context(cafile=str(cert))
        connections = []

        def factory(host, timeout):
            connection = real_connection("127.0.0.1", server.server_port,
                                         timeout=timeout, context=trust)
            connections.append(connection)
            return connection

        with patch.object(alerts, "http") as transport:
            mocked = transport.client.HTTPSConnection
            mocked.side_effect = factory
            class StopAfterCycle:
                def __init__(self):
                    self.stopped = False

                def is_set(self):
                    return self.stopped

                def wait(self, interval):
                    self.assert_interval(interval)
                    self.stopped = True

                @staticmethod
                def assert_interval(interval):
                    if interval != 0.1:
                        raise AssertionError(f"unexpected interval {interval}")

            alerts.watch(directory, state, url, True, "Synthetic Test", 0.1, StopAfterCycle())
            self.assertEqual(alerts.poll_reports(directory, state, destination), 0)
            sent = len(requests)

        self.assertGreater(sent, 1)
        self.assertEqual(len(requests), sent)
        self.assertTrue(all(route == path + "?wait=true" for route, _ in requests))
        self.assertTrue(all(payload["allowed_mentions"] == {"parse": []} for _, payload in requests))
        self.assertTrue(all(len(payload["content"]) <= 1800 for _, payload in requests))
        self.assertIn("synthetic diagnostic sentinel", "".join(payload["content"] for _, payload in requests))
        self.assertNotIn("Crash report complete", "".join(payload["content"] for _, payload in requests))
        self.assertEqual((trust.verify_mode, trust.check_hostname), (ssl.CERT_REQUIRED, True))
        self.assertTrue(all(connection.host == "127.0.0.1" for connection in connections))
