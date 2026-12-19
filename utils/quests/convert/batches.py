#!/usr/bin/env python3
"""Bulk conversion of a server's quests to quest data, zone by zone (docs/server/quest-data.md slice 8).

    batches.py plan QUESTS [--size=N] [--first=ZONE,ZONE] [--out=PLAN.json]
        group the zones (top folders) of QUESTS into batches of about N converting scripts (default 250), whole
        zones, --first zones in the first batch, the rest by name; print the plan (and write it with --out)
    batches.py run QUESTS WORK (--plan=PLAN.json --batch=N | ZONE ...) [--tests=DIR] [--jobs=N] [--per-zone=N]
            [--keep-lua=FILE]
        the offline half of one batch, on copies (QUESTS is only read): WORK/before (QUESTS, with DIR as its .tests),
        WORK/after (lua2data.py --write on the batch's NPC scripts), then the gates:
          scope     only the batch's zone folders and quest_data/<zone>/ changed, every change a kept conversion
          documents every written document is strict JSON, format 1, named by its path
          diff      qtest.py diff before after: every case of every changed script, 0 differences
          check     qtest.py check of the changed scripts with recorded traces: the same result before and after
        and writes WORK/report.txt, WORK/commit.txt (the commit message), WORK/names.txt, WORK/files.txt,
        WORK/smoke.quest (hails for q8_live.sh) and WORK/status.json. Exit 0 when every gate passes.
        --keep-lua=FILE: quest names (one per line, ZONE/NAME) not converted, their Lua kept as it is (q8_batch.sh
        passes the quests `quest-data:check` refused against the server's database, as `refused` lists them)
    batches.py same A B
        exit 0 when two quests folders hold the same files (hidden files and folders ignored), else list the
        differences
    batches.py qdcheck OUTPUT pre|post
        read `world quest-data:check` output: 0 errors, and no warning but the ones the Lua had as well (a dead link,
        a rule that can never fire, a hand-in needing more than 4 slots); `pre` (drafts not imported yet) also lets
        "no script calls quest.data" pass
    batches.py refused OUTPUT
        the quests `world quest-data:check` output names in its errors, one per line (a converted document naming a
        task, item or faction the database does not have: the Lua names it too and simply never matches, so the
        conversion keeps that script in Lua); exit 1 when a problem names no quest or nothing was refused
    batches.py baseline BEFORE.log HAILS [--min=N]
        whether q8_live.sh's before run is a baseline: it finished and at least N of its HAILS hails were answered
        (default: 1, and a quarter of HAILS); q8_live.sh imports nothing without one
    batches.py compare BEFORE.log AFTER.log
        the live differential of q8_live.sh: every playprobe check that passed before the batch passes after it
        (a before run that did not finish or passed nothing fails: it is no evidence)

Nothing here writes the database or the quests repository: q8_batch.sh does that, through world's quests:import and
quests:export. Python standard library only; `run` needs the quest runner's Lua host (QUEST_RUNNER_LUA, default
build/bin/quest_runner_lua of this checkout).
"""
import concurrent.futures
import contextlib
import hashlib
import io
import json
import os
import re
import shutil
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import lua2data  # noqa: E402

DEFAULT_SIZE = 250
PER_ZONE = 4        # smoke hails per zone
SMOKE_MAX = 60      # smoke hails per batch

# Warnings that describe the Lua as it was (conversion must not change behaviour, so the data keeps them)
CARRIED_WARNINGS = (
    "matches no say rule (a dead link)",
    "can never fire: say rule",
    "more than the 4 an NPC trade has; it can never fire",
)
NO_SCRIPT_WARNING = "no script calls quest.data("


# ---------------------------------------------------------------------------------------------------------------------
# folders

def is_hidden(rel):
    return any(p.startswith(".") for p in rel.split("/"))


def manifest(root):
    """{relative path: sha256} of every file below root outside hidden files and folders (what quests:import reads)."""
    out = {}
    for d, dirs, files in os.walk(root):
        dirs[:] = [x for x in dirs if not x.startswith(".")]
        for f in files:
            if f.startswith("."):
                continue
            p = os.path.join(d, f)
            with open(p, "rb") as fh:
                out[os.path.relpath(p, root).replace(os.sep, "/")] = hashlib.sha256(fh.read()).hexdigest()
    return out


def compare_manifests(a, b):
    """(only in a, only in b, different) as sorted lists."""
    only_a = sorted(set(a) - set(b))
    only_b = sorted(set(b) - set(a))
    diff = sorted(k for k in set(a) & set(b) if a[k] != b[k])
    return only_a, only_b, diff


def zone_of(path):
    """The batch unit of a path: its top folder, or for quest_data/<zone>/... the folder below quest_data."""
    parts = path.split("/")
    if parts[0] == "quest_data" and len(parts) > 2:
        return parts[1]
    return parts[0] if len(parts) > 1 else None


def zones_of(root):
    """Top folders that hold NPC scripts lua2data looks at."""
    return sorted({s.split("/")[0] for s in lua2data.scripts_of(root) if "/" in s})


def batch_scripts(root, zones):
    zones = set(zones)
    return [s for s in lua2data.scripts_of(root) if "/" in s and s.split("/")[0] in zones]


# ---------------------------------------------------------------------------------------------------------------------
# plan

def plan(root, size=DEFAULT_SIZE, first=()):
    """[{"batch": n, "zones": [...], "scripts": converting scripts}] and the per-zone counts."""
    counts = {}
    for s in lua2data.scripts_of(root):
        if "/" not in s:
            continue
        r = lua2data.convert_script(root, s)
        z = s.split("/")[0]
        c = counts.setdefault(z, {"scripts": 0, "convert": 0, "data": 0})
        c["scripts"] += 1
        if r.converted:
            c["convert"] += 1
            if r.status == "data":
                c["data"] += 1
    batches = []
    first = [z for z in first if z in counts]
    if first:
        batches.append(list(first))
    cur, n = [], 0
    for z in sorted(counts):
        if z in first or counts[z]["convert"] == 0:
            continue
        if cur and n + counts[z]["convert"] > size:
            batches.append(cur)
            cur, n = [], 0
        cur.append(z)
        n += counts[z]["convert"]
    if cur:
        batches.append(cur)
    out = [{"batch": i + 1, "zones": zs, "scripts": sum(counts[z]["convert"] for z in zs)}
           for i, zs in enumerate(batches)]
    return out, counts


def cmd_plan(root, flags):
    size = int(flags.get("--size", DEFAULT_SIZE))
    first = [z for z in flags.get("--first", "").split(",") if z]
    batches, counts = plan(root, size, first)
    unconverted = sorted(z for z in counts if counts[z]["convert"] == 0)
    doc = {"format": 1, "size": size, "first": first, "batches": batches, "zones": counts,
           "zones_with_nothing_to_convert": unconverted}
    for b in batches:
        print("batch %3d  %5d scripts  %s" % (b["batch"], b["scripts"], " ".join(b["zones"])))
    print("%d batches, %d scripts convert, %d zones have nothing to convert" % (
        len(batches), sum(b["scripts"] for b in batches), len(unconverted)))
    if "--out" in flags:
        with open(flags["--out"], "w") as f:
            json.dump(doc, f, indent=1, sort_keys=True)
            f.write("\n")
    return 0


# ---------------------------------------------------------------------------------------------------------------------
# smoke quest

NPC_NAME = re.compile(r"^[A-Za-z][A-Za-z_'`-]*$")
SPEECH = {"say"}


def plain_fragment(text, longest=48, shortest=8):
    """A piece of a reply template that chat shows as written: outside tokens and [bracket] phrases (which the server
    turns into links), with no run of spaces (in case the chat window folds it), trimmed to whole words. None when there is no such piece of shortest characters or more."""
    pieces = re.split(r"\{[^{}]*\}|\[[^\]]*\]|[\[\]{}]|\s{2,}", text)
    best = max((p.strip(" ,.;:!?") for p in pieces), key=len, default="")
    if len(best) > longest:
        cut = best[:longest]
        sp = cut.rfind(" ")
        best = cut[:sp] if sp >= shortest else cut
    best = best.strip(" ,.;:!?")
    if len(best) < shortest or "\n" in best:
        return None
    return best


def keyword_hits(kw, text):
    """True or False for a contains keyword; None when it cannot be told here (pattern, regex)."""
    if kw.get("match", "contains") != "contains":
        return None
    return kw["text"].lower() in text


def hail_reply(doc, npc_name):
    """The text playprobe's hail ("Hail, NAME") gets back from the data, when it is sure: the first say rule that
    matches, with no conditions and only speech actions. None otherwise."""
    said = "hail, " + npc_name.replace("_", " ").lower()
    for rule in doc.get("say", []):
        kws = rule.get("keywords", [])
        if kws:
            hits = [keyword_hits(k, said) for k in kws]
            if any(h is None for h in hits):
                return None
            if not any(hits):
                continue
        if rule.get("conditions"):
            return None
        acts = rule.get("actions", [])
        if not acts or any(a.get("kind") not in SPEECH for a in acts):
            return None
        for a in acts:
            frag = plain_fragment(a.get("text", ""))
            if frag:
                return frag
        return None
    return None


# Top folders of a quests tree that are no zone: a `zone` step cannot go there, so their NPCs get no smoke hail.
# global/<npc>.lua answers for that NPC in whatever zone it spawns, which the tree does not say.
NOT_ZONES = frozenset({"global", "plugins", "lua_modules", "mods", "bots"})


def smoke_quest(kept, batch, per_zone=PER_ZONE, limit=SMOKE_MAX):
    """playprobe steps hailing converted NPCs; q8_live.sh plays them before and after the batch and compares.
    (text, hails, skipped): skipped is {folder: NPCs that had a hail to check} for folders that are no zone."""
    by_zone, skipped = {}, {}
    for r in sorted(kept, key=lambda r: r.script):
        if "say" not in r.converted or r.doc is None:
            continue
        zone, npc = r.script.split("/")[0], os.path.basename(r.name)
        if zone in NOT_ZONES:
            if NPC_NAME.match(npc) and hail_reply(r.doc, npc) is not None:
                skipped[zone] = skipped.get(zone, 0) + 1
            continue
        if not NPC_NAME.match(npc):
            continue
        frag = hail_reply(r.doc, npc)
        if frag is None:
            continue
        lst = by_zone.setdefault(zone, [])
        if len(lst) < per_zone:
            lst.append((npc, frag))
    lines = [
        "# Q8 batch %s smoke (written by utils/quests/convert/batches.py run): hails NPCs whose say became quest data." % batch,
        "# q8_live.sh plays it before the batch (the Lua answers) and after it (the data answers) and compares: every",
        "# check that passed before must pass after. An NPC that is not up fails on both sides, which is no difference.",
        "# GM mode keeps a city's guards and NPCs from attacking the character before a hail (an NPC in combat does",
        "# not answer; found live in cabwest, batch 3); both runs play this same file. CHAR is a GM.",
        "say #gm on",
    ]
    n = 0
    for zone in sorted(by_zone):
        if n >= limit:
            break
        # a zone booted by the move answers no hail for its first seconds (found live, shadowhaven, batch 13)
        lines += ["zone %s" % zone, "wait 5"]
        for npc, frag in by_zone[zone]:
            if n >= limit:
                break
            lines += ["hail %s" % npc, "expect-chat %s" % frag]
            n += 1
    lines.append("say #gm off")
    for folder in sorted(skipped):
        lines.append("# not hailed: %d NPC(s) of %s/ (no zone to go to; qtest.py diff and check cover them)" % (
            skipped[folder], folder))
    return "\n".join(lines) + "\n", n, skipped


# ---------------------------------------------------------------------------------------------------------------------
# run

def copy_tree(src, dst):
    shutil.copytree(src, dst, symlinks=True, ignore=shutil.ignore_patterns(".git"))


def check_traces(q, before, after, scripts, jobs=None):
    """qtest.py check, both sides: {script: (cases, before failures, after failures)} for scripts with traces. A
    failure is (case index, got) for a case whose recorded trace is not what the Lua printed."""
    todo = [s for s in scripts if os.path.exists(q.test_path(before, s))]

    def side(root, script, test):
        fails = []
        for i, r in enumerate(test["results"]):
            expected = q.normalize(r["trace"])
            if any(t and t[0] == "error" for t in expected):
                continue
            got = q.normalize(q.run_case("lua", root, script, r["case"]))
            got = json.loads(json.dumps(got).replace(json.dumps(root)[1:-1], "ROOT"))
            if got != expected:
                fails.append((i, got))
        return fails

    def one(script):
        with open(q.test_path(before, script)) as f:
            test = json.load(f)
        return script, len(test["results"]), side(before, script, test), side(after, script, test)

    out = {}
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs or os.cpu_count()) as ex:
        for script, n, a, b in ex.map(one, todo):
            out[script] = (n, a, b)
    return out


def scope_errors(changes, zones, kept_scripts):
    """Changes that are not this batch's: outside its zones, a deletion, or a script that was not a kept conversion
    (and its document)."""
    only_before, only_after, different = changes
    zones = set(zones)
    allowed = set(kept_scripts) | {"quest_data/%s.json" % s[:-4] for s in kept_scripts}
    errs = ["removed: %s" % p for p in only_before]
    for p in only_after + different:
        if zone_of(p) not in zones:
            errs.append("outside the batch's zones: %s" % p)
        elif p not in allowed:
            errs.append("not a kept conversion: %s" % p)
    for s in kept_scripts:
        if "quest_data/%s.json" % s[:-4] not in only_after + different:
            errs.append("no document written for %s" % s)
    return errs


GATES = ("scope", "documents", "diff", "check")


def _no_duplicates(pairs):
    keys = [k for k, _ in pairs]
    if len(keys) != len(set(keys)):
        raise ValueError("duplicate key")
    return dict(pairs)


def document_error(root, name):
    """Why quest_data/NAME.json would not import as quest NAME (None when it would, as far as this can tell)."""
    path = os.path.join(root, "quest_data", name + ".json")
    try:
        with open(path, "rb") as f:
            raw = f.read()
        doc = json.loads(raw.decode("utf-8"), object_pairs_hook=_no_duplicates)
    except (OSError, UnicodeDecodeError, ValueError) as e:
        return "not a JSON document (%s)" % e
    if not isinstance(doc, dict) or doc.get("format") != 1:
        return "not a format 1 document"
    if doc.get("name") != name or not lua2data.valid_name(name):
        return "its name is not its path"
    if not raw.endswith(b"\n") or b"\r" in raw:
        return "not written as quests:export writes it"
    return None


def run_batch(quests, work, zones, batch="-", tests=None, jobs=None, per_zone=PER_ZONE, log=print, keep_lua=()):
    q = lua2data.load_qtest()
    if not os.path.exists(q.LUA_HOST):
        raise SystemExit("batches: the quest runner's Lua host %s does not exist (set QUEST_RUNNER_LUA)" % q.LUA_HOST)
    missing = [z for z in zones if not os.path.isdir(os.path.join(quests, z))]
    if missing:
        raise SystemExit("batches: no such zone folder in %s: %s" % (quests, " ".join(missing)))
    if os.path.exists(work) and os.listdir(work):
        raise SystemExit("batches: %s is not empty (a batch's folder is written once)" % work)
    os.makedirs(work, exist_ok=True)
    before, after = os.path.join(work, "before"), os.path.join(work, "after")
    copy_tree(quests, before)
    if tests:
        shutil.rmtree(os.path.join(before, ".tests"), ignore_errors=True)
        copy_tree(tests, os.path.join(before, ".tests"))
    copy_tree(before, after)

    scripts = batch_scripts(after, zones)
    keep_lua = set(keep_lua)
    held = sorted(s for s in scripts if s[:-4] in keep_lua)
    scripts = [s for s in scripts if s[:-4] not in keep_lua]
    log("batch %s: %d NPC scripts in %s%s" % (batch, len(scripts), " ".join(zones),
                                             ", %d kept in Lua (--keep-lua)" % len(held) if held else ""))
    results = [lua2data.convert_script(after, s) for s in scripts]
    report = io.StringIO()
    lua2data.summarize(results, out=report)
    written = io.StringIO()
    with contextlib.redirect_stdout(written):
        kept, back = lua2data.write_results(after, results, jobs=jobs)
    log(written.getvalue().strip().splitlines()[-1] if written.getvalue().strip() else "nothing written")

    gates = {}
    kept_scripts = sorted(r.script for r in kept)

    # scope
    changes = compare_manifests(manifest(before), manifest(after))
    errs = scope_errors(changes, zones, kept_scripts)
    gates["scope"] = {"ok": not errs, "changed_files": len(changes[1]) + len(changes[2]), "errors": errs[:50]}

    # documents: what quests:import reads (its byte-for-byte canonical form is checked after the import, when
    # q8_batch.sh compares the repository world exported with WORK/after)
    errs = []
    for s in kept_scripts:
        why = document_error(after, s[:-4])
        if why:
            errs.append("%s: %s" % (s, why))
    gates["documents"] = {"ok": not errs, "documents": len(kept_scripts), "errors": errs[:50]}

    # diff: the converter ran it to choose what to keep; this is the gate's own run, on what was kept
    diffs = q.diff(before, after, kept_scripts, jobs=jobs) if kept_scripts else {}
    gates["diff"] = {"ok": not diffs, "scripts": len(kept_scripts), "cases": getattr(q.diff, "cases", 0) if kept_scripts else 0,
                     "differences": sum(len(v) for v in diffs.values()),
                     "errors": ["%s: %d case(s), first %s" % (s, len(v), json.dumps(v[0][0])) for s, v in sorted(diffs.items())][:50]}

    # check: the recorded (mostly Perl) traces, the same result on both sides
    traces = check_traces(q, before, after, kept_scripts, jobs=jobs)
    errs, cases, passed_before = [], 0, 0
    for s, (n, a, b) in sorted(traces.items()):
        cases += n
        passed_before += 0 if a else 1
        if a != b:
            new = sorted({i for i, _ in b} - {i for i, _ in a})
            errs.append("%s: %d failing case(s) before, %d after%s" % (
                s, len(a), len(b), (", new: " + ", ".join(str(i + 1) for i in new[:10])) if new else ", other output"))
    gates["check"] = {"ok": not errs, "scripts": len(traces), "cases": cases, "passing_before": passed_before,
                      "failing_before": len(traces) - passed_before, "errors": errs[:50]}

    ok = all(g["ok"] for g in gates.values())
    smoke, hails, smoke_skipped = smoke_quest(kept, batch, per_zone=per_zone)
    names = [s[:-4] for s in kept_scripts]

    def w(name, text):
        with open(os.path.join(work, name), "w") as f:
            f.write(text)

    w("names.txt", "".join(n + "\n" for n in names))
    w("files.txt", "".join(p + "\n" for p in changes[1] + changes[2]))
    w("smoke.quest", smoke)

    tome = sum(1 for r in results if "try_tome_handins" in r.reasons.get("trade", ""))
    if len(zones) <= 3:
        lines = ["Q8 batch %s: quest data for %s" % (batch, ", ".join(zones)), ""]
    else:
        lines = ["Q8 batch %s: quest data for %d zones, %s to %s" % (batch, len(zones), zones[0], zones[-1]), "",
                 "Zones: %s." % ", ".join(zones), ""]
    data = sum(1 for r in kept if r.status == "data")
    lines.append("Converted by utils/quests/convert/lua2data.py --write (docs/server/quest-data.md slice 8): "
                 "%d scripts, %d of them entirely data; %d put back whose traces differed." % (len(kept), data, len(back)))
    lines.append("")
    lines.append("Gates:")
    for g in GATES:
        lines.append("  %-9s %s  %s" % (g, "ok  " if gates[g]["ok"] else "FAIL", json.dumps(
            {k: v for k, v in gates[g].items() if k not in ("ok", "errors")}, sort_keys=True)))
        for e in gates[g]["errors"][:10]:
            lines.append("            " + e)
    lines.append("")
    lines.append("Kept in Lua on purpose: plugin.try_tome_handins trade handlers (%d here; owner: kept as a hook, so "
                 "the call stays in Lua) and handlers reading nil qglobal globals (owner: a separate fix)." % tome)
    lines.append("")
    lines.append("In-game smoke: %d hail(s) in smoke.quest%s." % (hails, "".join(
        "; not hailed: %d NPC(s) of %s/, which is no zone (checked offline only)" % (c, f)
        for f, c in sorted(smoke_skipped.items()))))
    if back:
        lines.append("")
        lines.append("Put back (traces differ):")
        lines += ["  %s" % r.script for r, _ in back]
    if held:
        lines.append("")
        lines.append("Kept in Lua (quest-data:check refused their data against this server's database, e.g. a task "
                     "that does not exist; the Lua never matches it either):")
        lines += ["  %s" % h for h in held]
    lines.append("")
    lines.append("Converter report for the batch's scripts:")
    lines += ["  " + l for l in report.getvalue().rstrip().splitlines()]
    commit = "\n".join(lines) + "\n"
    w("commit.txt", commit)
    full = commit + "\nWritten:\n" + written.getvalue() + "\nScripts:\n" + "".join(
        "  %-9s %s%s\n" % (r.status, r.script, "  (" + "; ".join("%s: %s" % kv for kv in sorted(r.reasons.items())) + ")"
                           if r.reasons else "") for r in results if r.status != "skipped")
    w("report.txt", full)
    status = {"format": 1, "batch": batch, "zones": zones, "ok": ok, "gates": gates, "kept": len(kept),
              "entirely_data": data, "put_back": [r.script for r, _ in back], "kept_lua": held, "smoke_hails": hails,
              "smoke_skipped": smoke_skipped,
              "quests": os.path.abspath(quests), "tests": os.path.abspath(tests) if tests else None,
              "base": hashlib.sha256(json.dumps(sorted(manifest(before).items())).encode()).hexdigest()}
    with open(os.path.join(work, "status.json"), "w") as f:
        json.dump(status, f, indent=1, sort_keys=True)
        f.write("\n")
    for g in GATES:
        log("%-9s %s" % (g, "ok" if gates[g]["ok"] else "FAIL: " + "; ".join(gates[g]["errors"][:3])))
    log("batch %s: %s (%d scripts, %d entirely data, %d put back, %d smoke hails%s)" % (
        batch, "all gates pass" if ok else "GATES FAILED", len(kept), data, len(back), hails,
        "".join(", %d %s/ NPCs not hailed (no zone)" % (c, f) for f, c in sorted(smoke_skipped.items()))))
    return ok


def cmd_run(args, flags):
    if len(args) < 2:
        raise SystemExit(__doc__)
    quests, work = os.path.abspath(args[0]), os.path.abspath(args[1])
    zones, batch = args[2:], "-"
    if "--plan" in flags or "--batch" in flags:
        if zones or "--plan" not in flags or "--batch" not in flags:
            raise SystemExit("batches: give --plan and --batch, or zones")
        with open(flags["--plan"]) as f:
            doc = json.load(f)
        found = [b for b in doc["batches"] if str(b["batch"]) == flags["--batch"]]
        if not found:
            raise SystemExit("batches: no batch %s in %s" % (flags["--batch"], flags["--plan"]))
        zones, batch = found[0]["zones"], flags["--batch"]
    if not zones:
        raise SystemExit("batches: no zones")
    jobs = int(flags["--jobs"]) if "--jobs" in flags else None
    per_zone = int(flags.get("--per-zone", PER_ZONE))
    keep = []
    if flags.get("--keep-lua"):
        with open(flags["--keep-lua"]) as f:
            keep = [l.strip() for l in f if l.strip()]
    return 0 if run_batch(quests, work, zones, batch, flags.get("--tests"), jobs, per_zone, keep_lua=keep) else 1


# ---------------------------------------------------------------------------------------------------------------------
# same, qdcheck, compare

def cmd_same(a, b):
    only_a, only_b, diff = compare_manifests(manifest(a), manifest(b))
    for p in only_a:
        print("only in %s: %s" % (a, p))
    for p in only_b:
        print("only in %s: %s" % (b, p))
    for p in diff:
        print("differs: %s" % p)
    if only_a or only_b or diff:
        print("%d differences" % (len(only_a) + len(only_b) + len(diff)))
        return 1
    print("same")
    return 0


def qdcheck(text, stage):
    """(ok, problems) for `world quest-data:check` output (see the module doc)."""
    problems, summary = [], None
    # a message can span lines (a link's text holds a line end: "[was\nrestricted] matches no say rule"): a line that
    # starts no message continues the error or warning before it
    records = []
    for line in text.splitlines():
        if records and records[-1].startswith(("error: ", "warning: ")) and not (
                line.startswith(("error: ", "warning: ")) or re.match(r"^\d+ quests checked, ", line)):
            records[-1] += "\n" + line
        else:
            records.append(line)
    for line in records:
        if line.startswith("error: "):
            problems.append(line)
        elif line.startswith("warning: "):
            if any(w in line for w in CARRIED_WARNINGS):
                continue
            if stage == "pre" and NO_SCRIPT_WARNING in line:
                continue
            problems.append(line)
        elif re.match(r"^\d+ quests checked, ", line):
            summary = line
    if summary is None:
        problems.append("no summary line (quest-data:check did not finish)")
    return not problems, problems


REFUSED_LINE = re.compile(r"^error: quest ([^\s:]+)")  # a quest name holds no space and no colon


def refused(text):
    """(names, others) from `world quest-data:check` output: the quests its errors name, and the problems that name
    none (with qdcheck's rules for warnings)."""
    ok, problems = qdcheck(text, "pre")
    names, others = [], []
    for p in problems:
        m = REFUSED_LINE.match(p)
        if m:
            if m.group(1) not in names:
                names.append(m.group(1))
        else:
            others.append(p)
    return names, others


def cmd_refused(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        names, others = refused(f.read())
    for o in others[:20]:
        print("not a quest's error: " + o, file=sys.stderr)
    for n in names:
        print(n)
    return 0 if names and not others else 1


def cmd_qdcheck(path, stage):
    if stage not in ("pre", "post"):
        raise SystemExit("batches: qdcheck OUTPUT pre|post")
    with open(path, encoding="utf-8", errors="replace") as f:
        ok, problems = qdcheck(f.read(), stage)
    for p in problems[:50]:
        print(p)
    if len(problems) > 50:
        print("... %d more" % (len(problems) - 50))
    print("quest-data:check (%s): %s" % (stage, "clean" if ok else "%d problem(s)" % len(problems)))
    return 0 if ok else 1


CHECK_LINE = re.compile(r"QUEST (PASS|FAIL) \[(\d+)\]: (.*)$")


def probe_checks(text):
    """{step: (passed, what)} from a playprobe --quest log."""
    out = {}
    for line in text.splitlines():
        m = CHECK_LINE.search(line)
        if m:
            out[int(m.group(2))] = (m.group(1) == "PASS", m.group(3))
    return out


def hail_passes(text):
    """The expect-chat checks (playprobe prints them `chat "..."`) that passed in a playprobe --quest log."""
    return sum(1 for ok, what in probe_checks(text).values() if ok and what.startswith("chat "))


def min_baseline(hails):
    """The passing hails a before run needs by default: one, and a quarter of the batch's hails."""
    return max(1, hails // 4)


def baseline(text, hails, minimum=None):
    """(ok, lines): whether a before run is evidence to compare with: it finished (QUEST SUMMARY) and at least
    `minimum` (default min_baseline(hails)) of its hails were answered. Without it a later compare proves nothing:
    a run that passed nothing has nothing that can regress."""
    minimum = min_baseline(hails) if minimum is None else minimum
    passed, lines = hail_passes(text), []
    if "QUEST SUMMARY:" not in text:
        lines.append("the before run has no QUEST SUMMARY (it did not finish: login, zoning or a timeout)")
    if passed < minimum:
        lines.append("the before run answered %d of %d hails, fewer than %d: no baseline to compare with "
                     "(are the batch's NPCs up? MIN_PASS sets the minimum)" % (passed, hails, minimum))
    lines.append("baseline: %d of %d hails answered (minimum %d)" % (passed, hails, minimum))
    return len(lines) == 1, lines


def cmd_baseline(path, hails, flags):
    with open(path, errors="replace") as f:
        text = f.read()
    ok, lines = baseline(text, int(hails), int(flags["--min"]) if flags.get("--min") else None)
    print("\n".join(lines))
    return 0 if ok else 1


def compare(before_text, after_text):
    """(ok, lines): every check that passed before passed after; an after log without a summary fails, and so does
    a before log without one or without a single passing check (nothing in it could regress: no evidence)."""
    b, a = probe_checks(before_text), probe_checks(after_text)
    lines, regressions = [], 0
    if "QUEST SUMMARY:" not in before_text:
        lines.append("the before run has no QUEST SUMMARY (it did not finish): no baseline")
        regressions += 1
    if not any(v[0] for v in b.values()):
        lines.append("the before run passed no check: no baseline")
        regressions += 1
    for step in sorted(b):
        if b[step][0] and not a.get(step, (False,))[0]:
            regressions += 1
            lines.append("regression at step %d: %s (%s after)" % (
                step, b[step][1], "failed" if step in a else "not run"))
    if "QUEST SUMMARY:" not in after_text:
        lines.append("the after run has no QUEST SUMMARY (it did not finish)")
        regressions += 1
    passed_b = sum(1 for v in b.values() if v[0])
    passed_a = sum(1 for v in a.values() if v[0])
    lines.append("before: %d of %d checks passed; after: %d of %d; %d regression(s)" % (
        passed_b, len(b), passed_a, len(a), regressions))
    return regressions == 0, lines


def cmd_compare(bpath, apath):
    with open(bpath, errors="replace") as f:
        bt = f.read()
    with open(apath, errors="replace") as f:
        at = f.read()
    ok, lines = compare(bt, at)
    print("\n".join(lines))
    return 0 if ok else 1


def parse_flags(argv):
    args, flags = [], {}
    for a in argv:
        if a.startswith("--"):
            k, _, v = a.partition("=")
            flags[k] = v
        else:
            args.append(a)
    return args, flags


def main(argv):
    args, flags = parse_flags(argv)
    if not args:
        raise SystemExit(__doc__)
    cmd, rest = args[0], args[1:]
    if cmd == "plan" and len(rest) == 1:
        return cmd_plan(os.path.abspath(rest[0]), flags)
    if cmd == "run":
        return cmd_run(rest, flags)
    if cmd == "same" and len(rest) == 2:
        return cmd_same(rest[0], rest[1])
    if cmd == "qdcheck" and len(rest) == 2:
        return cmd_qdcheck(rest[0], rest[1])
    if cmd == "refused" and len(rest) == 1:
        return cmd_refused(rest[0])
    if cmd == "baseline" and len(rest) == 2:
        return cmd_baseline(rest[0], rest[1], flags)
    if cmd == "compare" and len(rest) == 2:
        return cmd_compare(rest[0], rest[1])
    raise SystemExit(__doc__)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
