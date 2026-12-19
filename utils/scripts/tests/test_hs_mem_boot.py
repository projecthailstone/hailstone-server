"""Tests for utils/scripts/hs_mem.sh and hs_boot_timings.sh (zone-hosts.md slice H5-1), on a fake /proc and fake
log lines. Run: python3 -m unittest discover -s utils/scripts/tests -p 'test_hs_*.py'
"""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest

SCRIPTS = Path(__file__).parents[1]
HS_MEM = SCRIPTS / "hs_mem.sh"
HS_BOOT = SCRIPTS / "hs_boot_timings.sh"

ROLLUP = """\
55d0c0000000-7ffd00000000 ---p 00000000 00:00 0                          [rollup]
Rss:               {rss} kB
Pss:               {pss} kB
Pss_Dirty:         0 kB
Shared_Clean:      {sc} kB
Shared_Dirty:      {sd} kB
Private_Clean:     {pc} kB
Private_Dirty:     {pd} kB
Referenced:        0 kB
Anonymous:         0 kB
Swap:              {sw} kB
SwapPss:           0 kB
"""


def fake_proc(root, pid, comm, threads, log=None, **sizes):
    d = Path(root, str(pid))
    (d / "fd").mkdir(parents=True)
    (d / "comm").write_text(comm + "\n")
    (d / "status").write_text(f"Name:\t{comm}\nThreads:\t{threads}\n")
    (d / "smaps_rollup").write_text(ROLLUP.format(**sizes))
    if log:
        os.symlink(log, d / "fd" / "3")


class HsMemTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.proc = self.tmp.name
        fake_proc(self.proc, 214, "zone", 5, "/server/logs/zone/zone_214.log",
                  rss=40000, pss=30000, sc=10000, sd=0, pc=1000, pd=29000, sw=0)
        fake_proc(self.proc, 1000, "zone", 5, "/server/logs/zone/qeynos2_version_0_inst_id_0_port_7001_1000.log",
                  rss=80000, pss=60000, sc=20000, sd=1000, pc=2000, pd=57000, sw=512)
        fake_proc(self.proc, 99, "world", 6, None, rss=9000, pss=8000, sc=1000, sd=0, pc=0, pd=8000, sw=0)

    def tearDown(self):
        self.tmp.cleanup()

    def run_mem(self, *args):
        env = dict(os.environ, HS_MEM_PROC=self.proc)
        return subprocess.run(["sh", str(HS_MEM), *args], capture_output=True, text=True, env=env, check=True).stdout

    def test_tsv_rows(self):
        lines = self.run_mem("-t").splitlines()
        self.assertEqual(lines[0].split("\t")[0], "pid")
        self.assertEqual(len(lines), 3)  # header and the two zone processes, world is not a zone
        self.assertEqual(lines[1].split("\t"), ["214", "zone", "5", "40000", "30000", "30000", "29000", "10000", "0", "-"])
        self.assertEqual(lines[2].split("\t"),
                         ["1000", "zone", "5", "80000", "60000", "59000", "57000", "21000", "512", "qeynos2"])

    def test_table_and_total(self):
        out = self.run_mem("-a").splitlines()
        self.assertEqual(len(out), 5)  # header, world, two zones, total
        self.assertTrue(out[1].startswith("99 "))
        self.assertTrue(out[-1].startswith("total"))
        self.assertIn("3 procs", out[-1])
        # PSS 98000 kB = 95.7 MB, private 97000 kB = 94.7 MB, private dirty 94000 kB = 91.8 MB, swap 0.5 MB
        self.assertEqual(out[-1].split()[3:], ["95.7", "94.7", "91.8", "0.5"])

    def test_pid_selection(self):
        lines = self.run_mem("-t", "-p", "99").splitlines()
        self.assertEqual(len(lines), 2)
        self.assertTrue(lines[1].startswith("99\tworld\t6\t"))


class HsBootTimingsTest(unittest.TestCase):
    def report(self, text):
        return subprocess.run(["sh", str(HS_BOOT), "report", "-"], input=text, capture_output=True, text=True)

    def test_report_latest_boot_slowest_first(self):
        text = (
            "[Info] HS_BOOT_PHASES zone=qeynos2 version=0 instance=0 total_ms=812.3 cfg=1.2 maps=430.0 water=2.0 "
            "nav=100.0 quests=50.0\n"
            "\x1b[0m[Info] HS_BOOT_PHASES zone=gfaydark version=0 instance=0 total_ms=1000.0 maps=10.0\n"
            "noise\n"
            "HS_BOOT_PHASES zone=qeynos2 version=0 instance=0 total_ms=700.0 maps=300.0 nav=50.0\n"
        )
        r = self.report(text)
        self.assertEqual(r.returncode, 0, r.stderr)
        lines = r.stdout.splitlines()
        self.assertEqual(lines[0].split()[:3], ["zone/ver/inst", "total_ms", "map%"])
        self.assertEqual(lines[1].split()[:4], ["gfaydark/0/0", "1000.0", "1%", "0.0"])
        q = lines[2].split()
        self.assertEqual(q[:3], ["qeynos2/0/0", "700.0", "50%"])  # the latest boot only: (300 + 50) / 700
        header = lines[0].split()
        self.assertEqual(q[header.index("water")], "0.0")  # nothing kept from the earlier boot
        self.assertEqual(q[header.index("nav")], "50.0")

    def test_report_without_lines_fails(self):
        r = self.report("nothing here\n")
        self.assertNotEqual(r.returncode, 0)

    def measure(self, port=None):
        """`measure` with a fake zone binary that prints its argument in an HS_BOOT_PHASES line."""
        with tempfile.TemporaryDirectory() as d:
            Path(d, "logs", "zone").mkdir(parents=True)
            zone = Path(d, "zone")
            zone.write_text('#!/bin/sh\necho "HS_BOOT_PHASES zone=$1 version=0 instance=0 total_ms=1.0"\nexec sleep 30\n')
            zone.chmod(0o755)
            Path(d, "proc").mkdir()  # no running zones (and no slow walk of the real /proc)
            env = dict(os.environ, SERVER_DIR=d, ZONE_BIN=str(zone), HS_BOOT_TIMEOUT="10",
                       HS_BOOT_PROC=str(Path(d, "proc")))
            env.pop("HS_BOOT_PORT", None)
            if port is not None:
                env["HS_BOOT_PORT"] = port
            return subprocess.run(["sh", str(HS_BOOT), "measure", "hsfakezone"], env=env, capture_output=True,
                                  text=True, timeout=60)

    def test_measure_lets_world_assign_the_port(self):
        # no `:port`: world hands out a port from its pool and takes it back when the zone stops
        r = self.measure()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout.strip(), "HS_BOOT_PHASES zone=hsfakezone version=0 instance=0 total_ms=1.0")
        self.assertEqual(r.stderr, "")

    def test_measure_with_a_port_warns(self):
        r = self.measure("17099")
        self.assertIn("zone=hsfakezone:17099 ", r.stdout)
        self.assertIn("restart world", r.stderr)
        self.assertNotEqual(self.measure("70x").returncode, 0)


if __name__ == "__main__":
    unittest.main()
