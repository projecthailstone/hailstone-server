#!/usr/bin/env python3
"""Count and group ThreadSanitizer reports (docs/server/zone-hosts.md slice H5-5b).

A TSan build writes its reports to stderr, or with TSAN_OPTIONS log_path=PREFIX to PREFIX.<pid> (one file per
process, made at the first report). This reads such files (or folders of them, or a captured stderr) and prints:

    reports N                         the "WARNING: ThreadSanitizer:" headers (one per report)
    fatal N                           "FATAL: ThreadSanitizer" lines (the runtime itself failed: nothing was checked)
       COUNT SUMMARY: ThreadSanitizer: <kind> <place>     each distinct summary, most frequent first

Exit status: 0 when there is no report and no fatal line, 1 otherwise, 2 on a usage error. With --require-files a
path that names no file is a usage error (a folder with no log is fine: TSan writes a file only when it reports).

Usage: hs_tsan_report.py [--max N] PATH...
"""

import argparse
import collections
import os
import re
import sys

WARNING = re.compile(r"^WARNING: ThreadSanitizer: ")
FATAL = re.compile(r"FATAL: ThreadSanitizer")
SUMMARY = re.compile(r"^SUMMARY: ThreadSanitizer: (.*\S)\s*$")


class Report:
    def __init__(self):
        self.reports = 0
        self.fatal = 0
        self.summaries = collections.Counter()
        self.files = []

    def add_text(self, text, name=None):
        if name is not None:
            self.files.append(name)
        for line in text.splitlines():
            if WARNING.match(line):
                self.reports += 1
            elif FATAL.search(line):
                self.fatal += 1
            else:
                m = SUMMARY.match(line)
                if m:
                    self.summaries[m.group(1)] += 1

    def clean(self):
        return self.reports == 0 and self.fatal == 0

    def lines(self, limit=40):
        out = [f"files {len(self.files)}", f"reports {self.reports}", f"fatal {self.fatal}"]
        for summary, n in sorted(self.summaries.items(), key=lambda kv: (-kv[1], kv[0]))[:limit]:
            out.append(f"{n:7d} SUMMARY: ThreadSanitizer: {summary}")
        return out


def log_files(path):
    """The files PATH names: itself, or every regular file in a folder (not recursive), sorted."""
    if os.path.isdir(path):
        return sorted(
            os.path.join(path, f) for f in os.listdir(path) if os.path.isfile(os.path.join(path, f))
        )
    if os.path.isfile(path):
        return [path]
    return []


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("paths", nargs="+", help="TSan log files, folders of them, or a captured stderr")
    ap.add_argument("--max", type=int, default=40, help="distinct summaries to print (default 40)")
    ap.add_argument("--require-files", action="store_true", help="a path that is neither a file nor a folder fails")
    args = ap.parse_args(argv)
    report = Report()
    for p in args.paths:
        if not os.path.exists(p):
            if args.require_files:
                print(f"no such file or folder: {p}", file=sys.stderr)
                return 2
            continue
        for f in log_files(p):
            with open(f, encoding="utf-8", errors="replace") as fh:
                report.add_text(fh.read(), f)
    for line in report.lines(args.max):
        print(line)
    return 0 if report.clean() else 1


if __name__ == "__main__":
    sys.exit(main())
