import contextlib
import io
import json
import os
from pathlib import Path
import signal
import sqlite3
import tempfile
import unittest
from unittest.mock import patch

import crash_alerts as alerts


class CrashAlertsTest(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.state = self.root / "state"
        self.record = self.root / "test.rec"
        self.event = dict(pid=54321, time=101, signal=11, thread_kind="zone", zone="private",
                          host="private", reason="private", instance=12345)
        with patch.object(alerts.time, "time", return_value=100):
            alerts.initialize(self.state)

    def line(self, **values):
        return json.dumps({**self.event, **values}) + "\n"

    def test_preview_omits_raw_fields_and_leaves_delivery_pending(self):
        self.record.write_text(self.line(thread_kind="private"))
        with patch.object(alerts, "deliver") as send, contextlib.redirect_stdout(io.StringIO()) as output:
            self.assertEqual(alerts.poll(self.root, self.state), 1)
            send.assert_not_called()
            self.assertEqual(alerts.poll(self.root, self.state, "fixture"), 1)
            self.assertEqual(alerts.poll(self.root, self.state, "fixture"), 0)
            send.assert_called_once()
            self.assertEqual(json.loads(output.getvalue()), send.call_args.args[1])
        self.assertEqual(send.call_args.args[1], {
            "content": "Hailstone zone process crashed <t:101:F> (signal 11, unknown thread).",
            "allowed_mentions": {"parse": []},
        })

    def test_incomplete_old_future_invalid_and_linked_records(self):
        self.record.write_text("x" * 5000 + self.line() + "{}\n" + self.line(time=100)
                               + self.line(time=150) + self.line(pid=True) + self.line(signal=-1)
                               + self.line(time=120) + self.line().rstrip())
        (self.root / "linked.rec").symlink_to(self.record)
        self.assertEqual([key for key, _ in alerts.alerts(self.root, 101, 120)], [(120, 54321)])
        with self.assertRaises(FileExistsError):
            alerts.initialize(self.state)

    def test_failure_retries_and_batch_limit(self):
        self.record.write_text("".join(self.line(pid=n) for n in range(1, 8)))
        with patch.object(alerts, "deliver", side_effect=OSError()), self.assertRaises(OSError):
            alerts.poll(self.root, self.state, "fixture")
        with patch.object(alerts, "deliver") as send:
            self.assertEqual(alerts.poll(self.root, self.state, "fixture"), 5)
            self.assertEqual(alerts.poll(self.root, self.state, "fixture"), 2)
            self.assertEqual(send.call_count, 7)

    def test_private_destination_only(self):
        path = self.root / "fixture"
        suffix = "/api/webhooks/123/" + "x" * 32
        for prefix in ("http://discord.com", "https://example.org", "https://discord.com.example.org"):
            path.write_text(prefix + suffix)
            path.chmod(0o600)
            with self.assertRaises(ValueError):
                alerts.read_destination(path)
        path.write_text("https://discord.com" + suffix + "\n")
        self.assertEqual(alerts.read_destination(path), suffix)
        path.chmod(0o640)
        with self.assertRaises(ValueError):
            alerts.read_destination(path)

    def report_dirs(self):
        directory = self.root / "logs" / "crash"
        reports = self.root / "logs" / "crashes"
        directory.mkdir(parents=True)
        reports.mkdir()
        return directory, reports

    def write_report(self, path, data, complete=True):
        if complete:
            data += b"\n[HS] Crash report complete\n"
        path.write_bytes(data)
        old = alerts.time.time() - 5
        os.utime(path, (old, old))

    def test_full_reports_are_independent_chunked_and_receipted(self):
        directory, reports = self.report_dirs()
        report_id = "a" * 32
        self.write_report(reports / f"crash-{report_id}.log", b"z" * 4000)
        with patch.object(alerts, "deliver") as send:
            self.assertEqual(alerts.poll_reports(directory, self.state, "fixture"), 3)
        self.assertEqual(send.call_count, 3)
        for call in send.call_args_list:
            payload = call.args[1]
            self.assertEqual(payload["allowed_mentions"], {"parse": []})
            self.assertLessEqual(len(payload["content"]), 1800)
        with patch.object(alerts, "deliver") as send:
            self.assertEqual(alerts.poll_reports(directory, self.state, "fixture"), 0)
        send.assert_not_called()

    def test_full_report_payload_matches_beta_header_cleanup_and_chunk_format(self):
        report_id = "4" * 32
        payloads = list(alerts.report_payloads(
            "2026-12-24 [Crash]  first line  \nordinary `second` line", report_id, "QA Server"))
        self.assertEqual(len(payloads), 1)
        content = payloads[0]["content"]
        self.assertIn(f"**Crash Report | Server [QA Server] File [crash-{report_id}.log]**", content)
        self.assertIn("**Chunk** [1]\n```bash\nfirst line\nordinary \\`second\\` line\n```", content)
        self.assertLessEqual(len(content.encode("utf-8")), alerts.REPORT_CHUNK_BYTES)
        self.assertEqual(payloads[0]["allowed_mentions"], {"parse": []})

    def test_clean_report_splits_only_on_lf_and_keeps_other_unicode_lines(self):
        text = "first\u2028line\n[Crash] second\u0085line\nlast  "
        cleaned = alerts.clean_report(text)
        self.assertEqual(cleaned, "first\u2028line\nsecond\u0085line\nlast")
        self.assertEqual(cleaned.split("\n"), ["first\u2028line", "second\u0085line", "last"])
        self.assertEqual(alerts.clean_report("one\n[Crash] two\nthree"), "one\ntwo\nthree")
        self.assertEqual(alerts.clean_report("a\nb\n"), "a\nb\n")

    def test_full_report_payload_rejects_unsafe_server_labels(self):
        with self.assertRaises(ValueError):
            list(alerts.report_payloads("content", "a" * 32, "bad\nlabel"))

    def test_full_report_payload_keeps_unicode_within_byte_bound(self):
        text = "😀" * 1000
        payloads = list(alerts.report_payloads(text, "5" * 32, "QA Server"))
        self.assertGreater(len(payloads), 1)
        bodies = []
        for payload in payloads:
            content = payload["content"]
            self.assertLessEqual(len(content.encode("utf-8")), alerts.REPORT_CHUNK_BYTES)
            bodies.append(content.split("\n```bash\n", 1)[1].removesuffix("\n```"))
        self.assertEqual("".join(bodies), text)

    def test_escaped_large_report_keeps_four_digit_chunk_headers_within_byte_bound(self):
        payloads = list(alerts.report_payloads("`" * alerts.REPORT_MAX_BYTES, "6" * 32))
        self.assertGreater(len(payloads), 999)
        self.assertTrue(any("**Chunk** [1000]" in payload["content"] for payload in payloads))
        self.assertTrue(all(len(payload["content"].encode("utf-8")) <= alerts.REPORT_CHUNK_BYTES
                            for payload in payloads))

    def test_full_report_failure_retries_all_chunks(self):
        directory, reports = self.report_dirs()
        report_id = "b" * 32
        self.write_report(reports / f"crash-{report_id}.log", b"z" * 4000)
        with patch.object(alerts, "deliver", side_effect=[None, OSError("failed")]), self.assertRaises(OSError):
            alerts.poll_reports(directory, self.state, "fixture")
        with patch.object(alerts, "deliver") as send:
            self.assertEqual(alerts.poll_reports(directory, self.state, "fixture"), 2)
        self.assertEqual(send.call_count, 2)

    def test_full_report_chunk_batch_resumes_without_repeats(self):
        directory, reports = self.report_dirs()
        report_id = "9" * 32
        self.write_report(reports / f"crash-{report_id}.log", b"z" * 12000)
        with patch.object(alerts, "deliver") as send:
            self.assertEqual(alerts.poll_reports(directory, self.state, "fixture"), 5)
            self.assertEqual(alerts.poll_reports(directory, self.state, "fixture"), 3)
            self.assertEqual(alerts.poll_reports(directory, self.state, "fixture"), 0)
        self.assertEqual(send.call_count, 8)

    def test_legacy_report_name_is_delivered_and_pid_reuse_gets_new_receipt(self):
        directory, reports = self.report_dirs()
        path = reports / "crash_qeynos2_123.log"
        self.write_report(path, b"first report")
        with patch.object(alerts, "deliver") as send:
            self.assertEqual(alerts.poll_reports(directory, self.state, "fixture"), 1)
        self.assertIn("File [crash_qeynos2_123.log]", send.call_args.args[1]["content"])
        with patch.object(alerts, "deliver") as send:
            self.assertEqual(alerts.poll_reports(directory, self.state, "fixture"), 0)
            send.assert_not_called()

        before = path.stat()
        self.write_report(path, b"other report")
        os.utime(path, ns=(before.st_atime_ns, before.st_mtime_ns + 1_000_000_000))
        with patch.object(alerts, "deliver") as send:
            self.assertEqual(alerts.poll_reports(directory, self.state, "fixture"), 1)
        self.assertIn("other report", send.call_args.args[1]["content"])

    def test_empty_completed_report_is_not_receipted(self):
        directory, reports = self.report_dirs()
        report_id = "8" * 32
        self.write_report(reports / f"crash-{report_id}.log", b"")
        with patch.object(alerts, "deliver") as send:
            self.assertEqual(alerts.poll_reports(directory, self.state, "fixture"), 0)
            send.assert_not_called()

    def test_report_directory_does_not_block_later_files(self):
        directory, reports = self.report_dirs()
        (reports / f"crash-{'0' * 32}.log").mkdir()
        report_id = "1" * 32
        self.write_report(reports / f"crash-{report_id}.log", b"valid report")
        with patch.object(alerts, "deliver") as send:
            self.assertEqual(alerts.poll_reports(directory, self.state, "fixture"), 1)
        send.assert_called_once()

    def test_completion_marker_is_excluded_from_size_limit(self):
        directory, reports = self.report_dirs()
        report_id = "2" * 32
        body = b"x" * (alerts.REPORT_MAX_BYTES - 27)
        self.write_report(reports / f"crash-{report_id}.log", body)
        report = alerts.read_report(directory, report_id, 0)
        self.assertEqual(len(report), len(body))
        self.assertNotIn("truncated", report)

    def test_exact_one_mib_report_is_not_marked_truncated(self):
        directory, reports = self.report_dirs()
        report_id = "3" * 32
        body = b"x" * alerts.REPORT_MAX_BYTES
        self.write_report(reports / f"crash-{report_id}.log", body)
        report = alerts.read_report(directory, report_id, 0)
        self.assertEqual(len(report), alerts.REPORT_MAX_BYTES)
        self.assertNotIn("truncated", report)

    def test_full_report_reader_rejects_links_and_caps_bytes(self):
        directory, reports = self.report_dirs()
        outside = self.root / "outside.log"
        self.write_report(outside, b"private")
        symlink_id = "c" * 32
        hardlink_id = "d" * 32
        (reports / f"crash-{symlink_id}.log").symlink_to(outside)
        (reports / f"crash-{hardlink_id}.log").hardlink_to(outside)
        self.assertIsNone(alerts.read_report(directory, symlink_id, 0))
        self.assertIsNone(alerts.read_report(directory, hardlink_id, 0))

        large_id = "e" * 32
        self.write_report(reports / f"crash-{large_id}.log", b"x" * (alerts.REPORT_MAX_BYTES + 20))
        report = alerts.read_report(directory, large_id, 0)
        self.assertTrue(report.endswith("[report truncated at 1 MiB by HS Control]"))
        self.assertEqual(len(report.split("\n[report truncated")[0]), alerts.REPORT_MAX_BYTES)

    def test_missing_full_report_stays_pending_and_preview_does_not_read_it(self):
        directory, reports = self.report_dirs()
        report_id = "f" * 32
        self.assertEqual(alerts.poll_reports(directory, self.state, "fixture"), 0)
        path = reports / f"crash-{report_id}.log"
        self.write_report(path, b"private crash details", complete=False)
        with contextlib.redirect_stdout(io.StringIO()) as output:
            self.assertEqual(alerts.poll(directory, self.state), 0)
        self.assertNotIn("private crash details", output.getvalue())
        self.assertEqual(alerts.poll_reports(directory, self.state, "fixture"), 0)
        self.write_report(path, b"private crash details")
        with patch.object(alerts, "deliver") as send:
            self.assertEqual(alerts.poll_reports(directory, self.state, "fixture"), 1)
        self.assertEqual(send.call_count, 1)
        self.assertIn("private crash details", send.call_args.args[1]["content"])

    def test_legacy_receipt_database_skips_reports_before_first_opt_in(self):
        directory, reports = self.report_dirs()
        path = reports / f"crash-{'1' * 32}.log"
        self.write_report(path, b"historical")
        with contextlib.closing(sqlite3.connect(self.state)) as db, db:
            db.execute("DROP TABLE report_activation")
        with patch.object(alerts, "deliver") as send:
            self.assertEqual(alerts.poll_reports(directory, self.state, "fixture"), 0)
        send.assert_not_called()
        with contextlib.closing(sqlite3.connect(self.state)) as db:
            since, = db.execute("SELECT start FROM report_activation").fetchone()
        os.utime(path, (since + 1, since + 1))
        with patch.object(alerts, "deliver") as send:
            self.assertEqual(alerts.poll_reports(directory, self.state, "fixture"), 1)
        send.assert_called_once()

    @patch.object(alerts.http.client, "HTTPSConnection")
    def test_transport_does_not_follow_redirects(self, connection):
        client = connection.return_value
        client.getresponse.return_value.status = 302
        with self.assertRaises(OSError):
            alerts.deliver("/fixture", {})
        client.request.assert_called_once_with("POST", "/fixture?wait=true", "{}", {"Content-Type": "application/json"})
        client.close.assert_called_once()
        client.getresponse.return_value.status = 200
        alerts.deliver("/fixture", {})

    def test_poll_lock_prevents_overlapping_runs(self):
        with alerts.polling_lock(self.state):
            with self.assertRaises(BlockingIOError):
                with alerts.polling_lock(self.state):
                    pass

    def test_watch_rereads_destination_and_retries_generic_failures(self):
        class StopAfterTwoWaits:
            def __init__(self):
                self.waits = 0

            def is_set(self):
                return self.waits >= 2

            def wait(self, interval):
                self.assert_interval(interval)
                self.waits += 1

            def assert_interval(self, interval):
                if interval != 0.25:
                    raise AssertionError(f"unexpected interval {interval}")

        stop = StopAfterTwoWaits()
        with patch.object(alerts, "read_destination", side_effect=[ValueError("private URL"), "fixture"] ) as read, \
             patch.object(alerts, "poll_once", return_value=1) as run, \
             contextlib.redirect_stderr(io.StringIO()) as errors, \
             contextlib.redirect_stdout(io.StringIO()):
            alerts.watch(self.root, self.state, self.root / "destination", False,
                         "QA Server", 0.25, stop)
        self.assertEqual(read.call_count, 2)
        run.assert_called_once_with(self.root, self.state, "fixture", False, "QA Server")
        self.assertNotIn("private URL", errors.getvalue())
        self.assertEqual(stop.waits, 2)

    def test_watch_main_stops_on_sigterm_and_restores_handlers(self):
        previous_int = signal.getsignal(signal.SIGINT)
        previous_term = signal.getsignal(signal.SIGTERM)

        def terminate_watch(*_args):
            signal.raise_signal(signal.SIGTERM)
            return 0

        argv = ["crash_alerts.py", str(self.root), str(self.state),
                "--deliver", str(self.root / "destination"), "--watch"]
        with patch.object(alerts.sys, "argv", argv), \
             patch.object(alerts, "read_destination", return_value="fixture"), \
             patch.object(alerts, "poll_once", side_effect=terminate_watch), \
             contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(alerts.main(), 0)
        self.assertIs(signal.getsignal(signal.SIGINT), previous_int)
        self.assertIs(signal.getsignal(signal.SIGTERM), previous_term)

    def test_watch_initializes_private_state_without_backfilling_old_reports(self):
        self.state.unlink()
        directory, reports = self.report_dirs()
        old_report = reports / f"crash-{('a' * 32)}.log"
        self.write_report(old_report, b"historical report")
        os.utime(old_report, (90, 90))
        destination_file = self.root / "destination"
        destination_file.write_text("https://discord.com/api/webhooks/123/" + "x" * 32 + "\n")
        destination_file.chmod(0o600)

        class StopAfterCycle:
            def __init__(self):
                self.stopped = False

            def is_set(self):
                return self.stopped

            def wait(self, _interval):
                self.stopped = True

        with patch.object(alerts, "deliver") as send, contextlib.redirect_stdout(io.StringIO()):
            alerts.watch(directory, self.state, destination_file, True, "QA Server", 0.1, StopAfterCycle())
        self.assertTrue(self.state.is_file())
        self.assertEqual(self.state.stat().st_mode & 0o777, 0o600)
        with contextlib.closing(sqlite3.connect(self.state)) as db:
            since, = db.execute("SELECT start FROM report_activation").fetchone()
        self.assertLess(old_report.stat().st_mtime, since)
        send.assert_not_called()


if __name__ == "__main__":
    unittest.main()
