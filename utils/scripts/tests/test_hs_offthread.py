"""Tests for utils/scripts/hs_offthread.py (zone-hosts.md slice H5-1).

Run: python3 -m unittest discover -s utils/scripts/tests -p 'test_hs_*.py'
"""

import contextlib
import importlib.util
import io
import os
from pathlib import Path
import sys
import tempfile
import unittest

SCRIPT_PATH = Path(__file__).parents[1] / "hs_offthread.py"
SPEC = importlib.util.spec_from_file_location("hs_offthread", SCRIPT_PATH)
assert SPEC is not None and SPEC.loader is not None
HO = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = HO
SPEC.loader.exec_module(HO)

TASK_LINE = "EQ::Task([=](EQ::Task::ResolveFn resolve, EQ::Task::RejectFn reject) {"


def run(argv):
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        rc = HO.main(argv)
    return rc, out.getvalue()


class HsOffthreadTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = self.tmp.name
        os.makedirs(os.path.join(self.root, "zone"))
        os.makedirs(os.path.join(self.root, "common/event"))
        self.inv = os.path.join(self.root, "inv.txt")
        self.write("zone/quiet.cpp", "int f() { return 1; }\n")
        Path(self.inv).write_text("# empty inventory\n")

    def tearDown(self):
        self.tmp.cleanup()

    def write(self, rel, text):
        Path(self.root, rel).write_text(text)

    def check(self):
        return run(["--root", self.root, "--inventory", self.inv, "--check"])

    def test_clean_tree_passes(self):
        rc, out = self.check()
        self.assertEqual(rc, 0, out)

    def test_new_task_fails_until_listed(self):
        self.write("zone/pathing.cpp", "void g() {\n\t" + TASK_LINE + "\n\t});\n}\n")
        rc, out = self.check()
        self.assertEqual(rc, 1)
        self.assertIn("zone/pathing.cpp:2: EQ::Task site not in inv.txt", out)

        Path(self.inv).write_text(
            "zone/pathing.cpp\t" + TASK_LINE + "\tlibuv pool\tzone->zonemap\tfix H5-3a: pass the map in\n"
        )
        rc, out = self.check()
        self.assertEqual(rc, 0, out)
        self.assertIn("1 still to fix", out)

        # moving the site to another line keeps it listed
        self.write("zone/pathing.cpp", "// moved\n\nvoid g() {\n\t" + TASK_LINE + "\n\t});\n}\n")
        rc, out = self.check()
        self.assertEqual(rc, 0, out)

    def test_each_kind_of_site_is_found(self):
        self.write("common/a.cpp", "\n".join([
            "std::thread t([] {});",
            "auto f = std::async(std::launch::async, [] {});",
            "uv_queue_work(loop, req, a, b);",
            "EQ::Event::TaskScheduler runner;",
            "uv_getaddrinfo(loop, r, cb, host, port, &hints);",
            "uv_getaddrinfo_t* resolver = nullptr;",  # the type alone is not a site
            "pthread_create(&t, nullptr, fn, nullptr);",
            "httplib::Server api;",
            "return httplib::Server::HandlerResponse::Handled;",  # not a server
            "auto srv = std::make_unique<httplib::Server>();",
            "auto *raw = new httplib::Server;",
            "httplib::Server* ptr = nullptr;",
            "httplib::SSLServer secure(cert, key);",
        ]) + "\n")
        sites = HO.find_sites(self.root)
        self.assertEqual(
            [s.pattern for s in sites],
            ["std::thread", "std::async", "uv_queue_work", "TaskScheduler", "uv_getaddrinfo", "pthread_create",
             "httplib::Server", "httplib::Server", "httplib::Server", "httplib::Server", "httplib::Server"],
        )

    def test_comments_and_primitives_are_not_sites(self):
        self.write("zone/c.cpp", "// EQ::Task(old) was here\n/* std::thread t;\n std::thread u; */ int x;\n")
        self.write("common/event/task_scheduler.cpp", "std::thread worker;\n")
        self.assertEqual(HO.find_sites(self.root), [])

    def test_stale_entry_fails(self):
        Path(self.inv).write_text("zone/gone.cpp\tstd::thread t;\tits own\tnothing\tok: gone\n")
        rc, out = self.check()
        self.assertEqual(rc, 1)
        self.assertIn("no such site any more", out)

    def test_same_text_twice_needs_two_lines(self):
        self.write("common/b.cpp", "std::thread t;\nstd::thread t;\n")
        Path(self.inv).write_text("common/b.cpp\tstd::thread t;\tits own\tnothing\tok: test\n")
        rc, out = self.check()
        self.assertEqual(rc, 1)
        Path(self.inv).write_text("common/b.cpp\tstd::thread t;\tits own\tnothing\tok: test\n" * 2)
        rc, out = self.check()
        self.assertEqual(rc, 0, out)

    def test_bad_status_is_refused(self):
        Path(self.inv).write_text("zone/x.cpp\tstd::thread t;\tits own\tnothing\tmaybe\n")
        with self.assertRaises(SystemExit):
            self.check()

    def test_the_tree_matches_its_inventory(self):
        rc, out = run(["--check"])
        self.assertEqual(rc, 0, out)


if __name__ == "__main__":
    unittest.main()
