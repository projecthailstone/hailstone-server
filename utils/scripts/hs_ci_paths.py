#!/usr/bin/env python3
"""Does a change touch these paths? For CI steps that run only then (docs/server/zone-hosts.md H5-5b: the TSan
jobs run on every change to what builds the zone host or sets up TSan: zone/, common/, libs/, tests/, the top-level
CMakeLists.txt, vcpkg.json, utils/scripts/tsan.supp and the run's own scripts).

Usage: hs_ci_paths.py BASE HEAD PATH...

Each PATH is a folder or a single file: a changed file matches when it is the PATH or lies under it (zone matches
zone/a.cpp, not zoneserver/a.cpp; CMakeLists.txt matches the top-level file only, not zone/CMakeLists.txt).
Prints `run=true` or `run=false` (for $GITHUB_OUTPUT) and exits 0. It runs (true) when a file changed between BASE
and HEAD matches, and also whenever it cannot tell: no BASE (a new branch, a manual run), a BASE that is not a
commit here (a shallow clone, a force push) or a failing git.
"""

import subprocess
import sys


def touches(paths, targets):
    """True when a path is one of the targets or inside one (a/b.cpp is in a; ab/c.cpp is not; a file target
    matches itself only)."""
    names = {t.strip("/") for t in targets if t.strip("/")}
    prefixes = tuple(n + "/" for n in names)
    return any(p in names or p.startswith(prefixes) for p in paths)


def changed_paths(base, head, git="git"):
    """The paths changed between base and head, or None when git cannot tell."""
    if not base or set(base) == {"0"}:
        return None
    try:
        subprocess.run([git, "cat-file", "-e", base + "^{commit}"], check=True, capture_output=True)
        out = subprocess.run([git, "diff", "--name-only", base, head], check=True, capture_output=True, text=True)
    except (OSError, subprocess.CalledProcessError):
        return None
    return [line for line in out.stdout.splitlines() if line]


def decide(base, head, targets, git="git"):
    paths = changed_paths(base, head, git)
    return True if paths is None else touches(paths, targets)


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    if len(argv) < 3:
        print(__doc__, file=sys.stderr)
        return 2
    base, head, targets = argv[0], argv[1], argv[2:]
    print("run=" + ("true" if decide(base, head, targets) else "false"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
