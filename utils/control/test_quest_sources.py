from contextlib import redirect_stderr
import email.message
import io
import json
import tempfile
import unittest
import urllib.request
import urllib.response
import warnings
import zipfile
from pathlib import Path
from unittest.mock import patch
import quest_sources as qs

URL = "https://codeload.github.com/o/n/zip/refs/heads/main"


class TestSourceUrl(unittest.TestCase):
    def test_valid(self):
        for ref in ("refs/heads/main", "refs/heads/feature/x", "refs/tags/v1.0"):
            self.assertEqual(qs.source_url("o/n", ref), "https://codeload.github.com/o/n/zip/" + ref)

    def test_unsafe(self):
        refs = ["main", "refs/pull/1", "refs/heads/", "refs/heads/../x", "refs/heads/a//b",
                "refs/heads/a\x00b", "refs/heads/main\n", "refs/heads/" + "a/" * 100]
        repos = ["o", "o/n/x", "../x", "-bad/n", "o/.n", "o/n?x", "o/n\n", "a" * 101 + "/n"]
        for repo, ref in [("o/n", r) for r in refs] + [(r, "refs/heads/main") for r in repos]:
            with self.subTest(repo=repo, ref=ref), self.assertRaises(ValueError):
                qs.source_url(repo, ref)


class TestDownload(unittest.TestCase):
    def fetch(self, body, code=200, existing=None):
        headers = email.message.Message()
        headers["Location"] = "https://example.invalid/x"
        response = urllib.response.addinfourl(body, headers, URL, code)
        response.msg = "test"
        self.addCleanup(response.close)
        with tempfile.TemporaryDirectory() as td, \
                patch("socket.getaddrinfo", side_effect=AssertionError("network")), \
                patch.object(urllib.request.HTTPSHandler, "https_open", return_value=response) as send:
            dest = Path(td) / "out.zip"
            if existing is not None:
                dest.write_bytes(existing)
            try:
                qs.download(URL, dest)
                error = None
            except (ValueError, OSError) as e:
                error = e
            return error, dest.read_bytes() if dest.exists() else None, send.call_count

    def test_download(self):
        self.assertEqual(self.fetch(io.BytesIO(b"data")), (None, b"data", 1))

    def test_redirect_and_read_failure_leave_no_file(self):
        class Broken(io.BytesIO):
            def read(self, *args):
                raise OSError("broken")
        for body, code in ((io.BytesIO(), 302), (Broken(), 200)):
            error, data, calls = self.fetch(body, code)
            self.assertIsNotNone(error)
            self.assertEqual((data, calls), (None, 1))

    def test_existing_file_kept(self):
        error, data, _ = self.fetch(io.BytesIO(b"new"), existing=b"old")
        self.assertIsNotNone(error)
        self.assertEqual(data, b"old")


class TestUnpack(unittest.TestCase):
    def run_zip(self, entries, kind="definitions", clean=False):
        with tempfile.TemporaryDirectory() as td:
            arc, dest = Path(td) / "a.zip", Path(td) / "out"
            dest.mkdir()
            with warnings.catch_warnings(), zipfile.ZipFile(arc, "w") as z:
                warnings.simplefilter("ignore")
                for name, data in entries:
                    z.writestr(name, data)
            try:
                return qs.unpack(arc, dest, kind)
            finally:
                if clean:
                    self.assertEqual(list(dest.iterdir()), [])

    def test_selection(self):
        names = ["r/zone/a.cpp", "r/zone/event_codes.h", "r/common/ruletypes.h", "r/zone/sub/b.cpp",
                 "r/common/c.cpp", "r/zone/d.h", "r/e.lua", "r/sub/f.LUA", "r/.g.lua"]
        entries = [(n, b"x") for n in names]
        self.assertEqual(self.run_zip(entries), 3)
        self.assertEqual(self.run_zip(entries, "examples"), 2)

    def test_bad_entries(self):
        link = zipfile.ZipInfo("r/zone/link.cpp")
        link.create_system, link.external_attr = 3, 0o120777 << 16
        bad = ["/r/zone/b.cpp", "r/../../b.cpp", "r\\zone\\b.cpp", "r//b.cpp",
               "r/c:b.cpp", "r/\x01.cpp", "s/zone/b.cpp", "r/zone/a.cpp", link]
        for name in bad:
            with self.subTest(name=name), self.assertRaises(ValueError):
                self.run_zip([("r/zone/a.cpp", b"x"), (name, b"y")], clean=True)

    def test_bad_content(self):
        for data in (b"\xff\xfe", b"x" * (2 * 1024 * 1024 + 1)):
            with self.assertRaises(ValueError):
                self.run_zip([("r/ok.lua", b"x"), ("r/bad.lua", data)], "examples")

    def test_no_files(self):
        for entries in ([], [("r/readme.txt", b"x")]):
            with self.assertRaises(ValueError):
                self.run_zip(entries)


class UnpackEncodingTest(unittest.TestCase):
    def test_mixed_encodings(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            archive = root / "mixed.zip"
            with zipfile.ZipFile(archive, "w") as zf:
                zf.writestr("root/utf8.lua", "héllo €".encode("utf-8"))
                zf.writestr("root/legacy.lua", "café €".encode("cp1252"))

            with self.assertRaisesRegex(ValueError, "non-UTF-8"):
                qs.unpack(archive, root / "strict", "examples")

            err = io.StringIO()
            with redirect_stderr(err):
                count = qs.unpack(archive, root / "legacy", "examples", legacy=True)

            self.assertEqual(count, 2)
            self.assertEqual(err.getvalue(), "converted 1 file(s) from CP1252\n")
            self.assertEqual((root / "legacy/utf8.lua").read_bytes(), "héllo €".encode("utf-8"))
            self.assertEqual((root / "legacy/legacy.lua").read_bytes(), "café €".encode("utf-8"))


class TestDashboardCLI(unittest.TestCase):
    def run_cli(self, kind, repo="owner/repo", member="root/file.lua", data=b""):
        self.dests = []

        def download(url, dest):
            self.dests.append(Path(dest))
            with zipfile.ZipFile(dest, "w") as archive:
                archive.writestr(member, data)

        stdout = io.TextIOWrapper(io.BytesIO(), encoding="utf-8")
        self.addCleanup(stdout.close)
        argv = ["quest_sources.py", "--dashboard", kind, repo, "refs/heads/main"]
        completed = unittest.mock.Mock(returncode=0, stdout=b'[{"name":"example"}]')
        with patch.object(qs, "download", side_effect=download) as self.download, \
             patch("subprocess.run", return_value=completed) as self.run_mock, \
             patch("sys.argv", argv), patch("sys.stdout", stdout):
            qs.main()
            stdout.flush()
            return json.loads(stdout.buffer.getvalue().decode("utf-8"))

    def assert_cleaned_up(self):
        self.assertEqual(len(self.dests), 1)
        self.assertFalse(self.dests[0].parent.exists())

    def test_examples(self):
        body = "héllo 世界\r\nwörld\r\n"
        for path in ("file.lua", "zone/x.lua"):
            with self.subTest(path=path):
                result = self.run_cli(
                    "examples", member="root/" + path, data=body.encode("utf-8"))
                self.assertEqual(
                    [(i["path"], i["body"]) for i in result["items"]],
                    [(path, body)])
                self.run_mock.assert_not_called()
                self.assert_cleaned_up()

    def test_definitions(self):
        result = self.run_cli("definitions", member="root/zone/x.cpp")
        self.assertEqual([i["name"] for i in result["items"]], ["example"])
        self.run_mock.assert_called_once()
        self.assert_cleaned_up()

    def test_invalid_repository(self):
        for kind in ("examples", "definitions"):
            with self.subTest(kind=kind):
                with redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                    self.run_cli(kind, repo="bad_input")
                self.download.assert_not_called()
                self.run_mock.assert_not_called()


if __name__ == "__main__":
    unittest.main()
