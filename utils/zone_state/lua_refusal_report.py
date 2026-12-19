#!/usr/bin/env python3
"""The S5-8 refusal report over a quest folder (docs/server/zone-state.md 3.9, 15, 16.7; question 4.14).

    lua_refusal_report.py <quests folder> [load.tsv] [--list]

Two parts:
 1. load time, measured: load.tsv is the output of the zone_state_lua_report tool (built with the tests), which loads
    every script the way the zone does and runs the zone's own capture on it right after its load. Its refusals are
    real: values the capture cannot carry that a script holds from the moment it loads.
 2. runtime, a static scan: what a handler assigns later cannot be seen without playing the quest, so this scans the
    source. The "stateful" scripts are found by the same patterns as the design's count (zone-state.md 15: a name
    declared at file level and assigned inside indented code). For each such assignment the right-hand side is
    classed by pattern: an inline function (a closure made at runtime), a coroutine, or a call known to return a
    userdata that is not a quest object (ItemInst, Group, Raid, EntityList, ...). This part is a heuristic: it can miss
    a value reached through a helper and it cannot tell a call on an NPC from a call on an item.

A script "carries fully" when neither part refuses anything. --list prints every refused script with its causes.
"""

import os
import re
import sys
from collections import Counter, defaultdict

DEC = re.compile(r'^local ([A-Za-z_][A-Za-z_0-9]*(?:\s*,\s*[A-Za-z_][A-Za-z_0-9]*)*)\s*=')
GLOB = re.compile(r'^([A-Za-z_][A-Za-z_0-9]*)\s*=[^=]')

# Right-hand sides a capture refuses, by cause (the capture's cause names, zone/zone_state_lua_capture.cpp).
RHS = [
    ('function', re.compile(r'^\s*function\b')),
    ('coroutine', re.compile(r'\bcoroutine\.(create|wrap)\s*\(')),
    ('userdata:ItemInst', re.compile(r'(\be\.item\b|:GetItem\s*\(|:GetItemAt\s*\(|:GetInventory\(\)\s*:\s*GetItem|'
                                     r'eq\.create_item|:GetAugment\s*\(|:GetCursor\s*\()')),
    ('userdata:Inventory', re.compile(r':GetInventory\s*\(\s*\)\s*$')),
    # raid:GetGroup(client) is a group number, not a Group
    ('userdata:Group', re.compile(r'(?<![Rr]aid):GetGroup\s*\(')),
    ('userdata:Raid', re.compile(r':GetRaid\s*\(')),
    ('userdata:HateEntry', re.compile(r':GetHateList\w*\s*\(')),
    ('userdata:Spawn', re.compile(r':GetSpawn\s*\(\s*\)\s*$')),
    ('userdata:Expedition', re.compile(r'(:GetExpedition\w*\s*\(|eq\.get_expedition\w*\s*\(|:CreateExpedition\s*\()')),
    ('userdata:Door', re.compile(r'(:GetDoorByID\s*\(|:GetDoorByDoorID\s*\(|:FindDoor\s*\()')),
    ('userdata:Object', re.compile(r':GetObjectByID\s*\(')),
    ('userdata:Spell', re.compile(r'(eq\.get_spell\s*\(|\bSpell\s*\()')),
]


def stateful_names(lines):
    names = set()
    for line in lines:
        m = DEC.match(line)
        if m:
            names.update(n.strip() for n in m.group(1).split(','))
            continue
        m = GLOB.match(line)
        if m:
            names.add(m.group(1))
    return names


def scan(path):
    """(stateful, {cause: [line numbers]}) for one script."""
    try:
        with open(path, encoding='utf-8', errors='replace') as f:
            lines = f.read().splitlines()
    except OSError:
        return False, {}
    names = stateful_names(lines)
    if not names:
        return False, {}
    stateful = False
    causes = defaultdict(list)
    for no, line in enumerate(lines, 1):
        if not line[:1].isspace():
            # a file-level value the quest API makes at load (the report tool's stub hides these)
            m = re.match(r'^(?:local\s+)?[A-Za-z_][A-Za-z_0-9]*\s*=(?!=)(.*)$', line.split('--', 1)[0])
            if m:
                for cause, pattern in RHS:
                    if cause.startswith('userdata') and pattern.search(m.group(1).strip()):
                        causes[cause + ' (load)'].append(no)
                        break
            continue
        code = line.split('--', 1)[0]
        for name in names:
            n = re.escape(name)
            m = (re.match(r'^\s+' + n + r'(\s*\[[^\]]*\])?\s*=(?!=)(.*)$', code) or
                 re.match(r'^\s+' + n + r'\.[A-Za-z_][A-Za-z_0-9]*\s*=(?!=)(.*)$', code))
            rhs = None
            if m:
                rhs = m.groups()[-1]
            else:
                m = re.search(r'table\.insert\(\s*' + n + r'\b\s*,(.*)\)', code)
                if m:
                    rhs = m.group(1)
                    if ',' in rhs and not rhs.strip().startswith('function'):
                        rhs = rhs.split(',')[-1]
            if rhs is None:
                continue
            stateful = True
            for cause, pattern in RHS:
                if pattern.search(rhs.strip()):
                    causes[cause].append(no)
                    break
    return stateful, dict(causes)


def read_tsv(path):
    out = {}
    with open(path, encoding='utf-8', errors='replace') as f:
        for line in f:
            parts = line.rstrip('\n').split('\t')
            if len(parts) < 5:
                continue
            rel, status, entries, causes, first = parts[:5]
            c = {}
            for item in filter(None, causes.split(',')):
                k, _, n = item.rpartition(':')
                c[k] = int(n) if n.isdigit() else 1
            out[rel] = (status, int(entries or 0), c, first)
    return out


def main(argv):
    args = [a for a in argv[1:] if not a.startswith('--')]
    listing = '--list' in argv
    if not args:
        print(__doc__)
        return 2
    root = args[0]
    load = read_tsv(args[1]) if len(args) > 1 else {}

    files = []
    for d, dirs, names in os.walk(root):
        rel_d = os.path.relpath(d, root)
        dirs[:] = sorted(x for x in dirs if not x.startswith('.') and
                         not (rel_d == '.' and x in ('lua_modules', 'plugins')))
        for n in sorted(names):
            if n.endswith('.lua') and not n.startswith('script_init'):
                files.append(os.path.relpath(os.path.join(d, n), root))
    files.sort()

    stateful = 0
    carried_stateful = 0
    by_cause_scripts = Counter()
    by_cause_values = Counter()
    load_by_cause = Counter()
    load_refused = 0
    load_errors = 0
    refused_files = []
    for rel in files:
        st, runtime = scan(os.path.join(root, rel))
        lstatus, _, lcauses, first = load.get(rel, ('', 0, {}, ''))
        if lstatus == 'load-error':
            load_errors += 1
        if lstatus == 'refused':
            load_refused += 1
            for k in lcauses:
                load_by_cause[k] += 1
        causes = {}
        for k, v in lcauses.items():
            causes[k + ' (load)'] = v
        for k, v in runtime.items():
            causes[k] = len(v)
        if st:
            stateful += 1
            if not causes:
                carried_stateful += 1
        for k, v in causes.items():
            by_cause_scripts[k] += 1
            by_cause_values[k] += v
        if causes:
            refused_files.append((rel, st, causes, runtime, first))

    print(f'quest files {len(files)}; stateful (zone-state.md 15 patterns) {stateful}')
    if load:
        print(f'load time (the capture, run): {len(load) - load_errors} loaded, {load_errors} did not load with the '
              f'stub quest API, {load_refused} refused')
        for k, n in load_by_cause.most_common():
            print(f'  load cause {k}: {n} script(s)')
    else:
        print('load time: not run (no load.tsv)')
    print(f'stateful scripts that carry fully: {carried_stateful} of {stateful}; '
          f'refused: {stateful - carried_stateful}')
    print(f'scripts with a refusal (stateful or not): {len(refused_files)}')
    for k, n in by_cause_scripts.most_common():
        print(f'  cause {k}: {n} script(s), {by_cause_values[k]} value(s)')
    if listing:
        for rel, st, causes, runtime, first in refused_files:
            where = '; '.join(f'{k} line(s) {",".join(map(str, v[:5]))}' for k, v in runtime.items())
            load_note = f' load: {first}' if first else ''
            print(f'{rel}\t{"stateful" if st else "-"}\t{",".join(sorted(causes))}\t{where}{load_note}')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
