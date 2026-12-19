#!/usr/bin/env python3
"""Off-thread work in zone and common, checked against an inventory (docs/server/zone-hosts.md 3.9, slice H5-1).

Once the per-zone globals are thread_local (H5-3a), code that runs on another thread (a libuv pool thread, a
std::thread, a TaskScheduler) reads that thread's copy: an empty entity list, a null `zone`. Every place that starts
such work is listed in utils/scripts/hs_offthread.txt with what it reads, and this check fails on a new one.

Usage:
  hs_offthread.py [--root DIR] [--inventory FILE]          list the sites found
  hs_offthread.py --check [--root DIR] [--inventory FILE]  exit 1 on a site not in the inventory, or an inventory
                                                           line that matches no site (CI)

A site is a source line under zone/ or common/ (.cpp, .h, .hpp, .c, .cc) that matches one of PATTERNS, comments
left out. It is keyed by its file and its trimmed text (not its line number, so edits elsewhere in the file do not
break the check); the same text twice in one file needs two inventory lines. The thread primitives' own files and
vendored libraries (EXCLUDE) are not sites.

Inventory lines are tab separated: file, the site's trimmed text, the thread it runs on, the per-zone state it reads,
and its status (`ok: <why>` when it is safe in a zone host, `fix <slice>: <what>` when a slice must change it).
"""

import argparse
import collections
import os
import re
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
DEFAULT_INVENTORY = os.path.join(SCRIPT_DIR, "hs_offthread.txt")
REPO_ROOT = os.path.dirname(os.path.dirname(SCRIPT_DIR))

DIRS = ("zone", "common")
EXTENSIONS = (".cpp", ".h", ".hpp", ".c", ".cc")

# What starts work on another thread (zone-hosts.md 3.9's grep, plus the other ways C++ and libuv start a thread).
PATTERNS = [
    ("EQ::Task", re.compile(r"\bEQ::Task\s*\(")),
    ("uv_queue_work", re.compile(r"\buv_queue_work\s*\(")),
    ("std::thread", re.compile(r"\bstd::thread\b(?!::)")),  # not std::thread::id (no thread started)
    ("std::jthread", re.compile(r"\bstd::jthread\b")),
    ("std::async", re.compile(r"\bstd::async\s*\(")),
    ("TaskScheduler", re.compile(r"\bTaskScheduler\b")),
    ("uv_getaddrinfo", re.compile(r"\buv_getaddrinfo\s*\(")),
    ("uv_thread_create", re.compile(r"\buv_thread_create\s*\(")),
    ("pthread_create", re.compile(r"\bpthread_create\s*\(")),
    # an httplib server in any form (declared, new, make_unique, a pointer, SSLServer): its handlers run on its own
    # threads. `httplib::Server::HandlerResponse` and the like name a member, not a server.
    ("httplib::Server", re.compile(r"\bhttplib::(?:SSL)?Server\b(?!::)")),
]

# The primitives themselves (their uses are the sites) and vendored code.
EXCLUDE = (
    "common/event/task.h",
    "common/event/task_scheduler.h",
    "common/event/task_scheduler.cpp",
    "common/http/httplib.h",
    "common/stacktrace/backward.hpp",
    "common/StackWalker/",
)

Site = collections.namedtuple("Site", "file line text pattern")


def strip_comment(line, in_block):
    """The code of one line without // and /* */ comments; tracks an open block comment."""
    if not in_block and "/" not in line:
        return line, False
    if in_block and "*/" not in line:
        return "", True
    out = []
    i = 0
    while i < len(line):
        if in_block:
            end = line.find("*/", i)
            if end < 0:
                return "".join(out), True
            i = end + 2
            in_block = False
            continue
        if line.startswith("//", i):
            break
        if line.startswith("/*", i):
            in_block = True
            i += 2
            continue
        out.append(line[i])
        i += 1
    return "".join(out), in_block


def find_sites(root):
    sites = []
    for d in DIRS:
        base = os.path.join(root, d)
        for dirpath, dirnames, filenames in os.walk(base):
            dirnames.sort()
            for fn in sorted(filenames):
                if not fn.endswith(EXTENSIONS):
                    continue
                path = os.path.join(dirpath, fn)
                rel = os.path.relpath(path, root).replace(os.sep, "/")
                if any(rel == e or (e.endswith("/") and rel.startswith(e)) for e in EXCLUDE):
                    continue
                try:
                    with open(path, encoding="utf-8", errors="replace") as f:
                        lines = f.read().splitlines()
                except OSError:
                    continue
                in_block = False
                for n, raw in enumerate(lines, 1):
                    code, in_block = strip_comment(raw, in_block)
                    for name, rx in PATTERNS:
                        if rx.search(code):
                            sites.append(Site(rel, n, raw.strip(), name))
                            break
    return sites


def read_inventory(path):
    entries = []
    with open(path, encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            line = line.rstrip("\n")
            if not line.strip() or line.startswith("#"):
                continue
            parts = line.split("\t")
            if len(parts) != 5 or not all(p.strip() for p in parts):
                sys.exit(f"hs_offthread: {path}:{n}: want 5 tab-separated fields: file, site text, runs on, reads, "
                         f"status")
            status = parts[4].strip()
            if not (status.startswith("ok:") or re.match(r"^fix [A-Z]\d+-\w+:", status)):
                sys.exit(f"hs_offthread: {path}:{n}: status must be 'ok: <why>' or 'fix <slice>: <what>'")
            entries.append((n, parts[0].strip(), parts[1].strip(), parts[2], parts[3], status))
    return entries


def check(sites, entries, inventory_name):
    want = collections.Counter((s.file, s.text) for s in sites)
    have = collections.Counter((e[1], e[2]) for e in entries)
    errors = 0
    for s in sites:
        key = (s.file, s.text)
        if have[key] < want[key]:
            print(f"hs_offthread: {s.file}:{s.line}: {s.pattern} site not in {inventory_name}: {s.text}")
            print(f"  add: {s.file}\\t{s.text}\\t<runs on>\\t<per-zone state it reads>\\t<ok: why | fix <slice>: what>")
            errors += 1
            have[key] += 1  # report each missing copy once
    for e in entries:
        key = (e[1], e[2])
        if want[key] <= 0:
            print(f"hs_offthread: {inventory_name}:{e[0]}: no such site any more: {e[1]}: {e[2]}")
            errors += 1
        else:
            want[key] -= 1
    return errors


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--root", default=REPO_ROOT)
    ap.add_argument("--inventory", default=DEFAULT_INVENTORY)
    ap.add_argument("--check", action="store_true")
    args = ap.parse_args(argv)

    sites = find_sites(args.root)
    if not args.check:
        for s in sites:
            print(f"{s.file}:{s.line}\t{s.pattern}\t{s.text}")
        return 0

    entries = read_inventory(args.inventory)
    errors = check(sites, entries, os.path.basename(args.inventory))
    if errors:
        print(f"hs_offthread: check FAILED ({errors} problems). A new thread site must say what per-zone state it "
              f"reads (zone-hosts.md 3.9).")
        return 1
    todo = sum(1 for e in entries if e[5].startswith("fix"))
    print(f"hs_offthread: check passed ({len(sites)} sites, {todo} still to fix)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
