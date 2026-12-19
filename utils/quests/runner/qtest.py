#!/usr/bin/env python3
"""Quest test runner (docs/server/quest-tests.md).

    qtest.py record ROOT [SCRIPT.pl ...]    run each Perl quest's generated cases; write tests/<script>.json
    qtest.py check  ROOT [SCRIPT.lua ...]   run the Lua quest against tests/<script with .pl>.json; report differences
    qtest.py smoke  ROOT [SCRIPT.lua ...]   run each Lua quest's generated cases (with its quest data's); report errors
    qtest.py cases  ROOT SCRIPT             print the cases generated for a script
    qtest.py record-lua ROOT [SCRIPT.lua ...]   record the Lua quest's own traces where none are recorded yet
    qtest.py diff BEFORE AFTER [SCRIPT.lua ...] run the union of both versions' cases on both; report differences
                                                (no scripts: those that changed, or whose quest data changed)
    check and smoke take --json: one "QTEST-RESULT {...}" line per script as well (hs-control's test jobs); smoke
    then exits 1 when a script has errors

ROOT is a quests folder (an export of quest_scripts). Scripts are paths below it; none means every script of that kind.
Recorded traces are kept in ROOT/.tests (hidden: import and export leave it alone, git keeps it).
Each case is one event with its inputs; its expected result is the trace runner.pl printed for the Perl quest (what was
said, given, set, signalled, returned). A converted quest passes when runner.lua prints the same trace.
"""
import concurrent.futures
import json
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.realpath(__file__))  # realpath: bin/../tools beside a symlinked bin is not a lexical ..
RULES = os.path.join(HERE, "mock_state.json")
LUA_HOST = os.path.abspath(os.environ.get("QUEST_RUNNER_LUA") or os.path.join(HERE, "../../../build/bin/quest_runner_lua"))
PERL_EVENTS = {
    "EVENT_SAY": "say", "EVENT_ITEM": "item", "EVENT_SPAWN": "spawn", "EVENT_DEATH_COMPLETE": "death_complete",
    "EVENT_DEATH": "death", "EVENT_TIMER": "timer", "EVENT_SIGNAL": "signal", "EVENT_COMBAT": "combat",
    "EVENT_ENTER": "enter", "EVENT_EXIT": "exit", "EVENT_WAYPOINT_ARRIVE": "waypoint_arrive",
    "EVENT_WAYPOINT_DEPART": "waypoint_depart", "EVENT_AGGRO": "aggro", "EVENT_HP": "hp", "EVENT_SLAY": "slay",
    "EVENT_NPC_SLAY": "npc_slay", "EVENT_ATTACK": "attack", "EVENT_PROXIMITY_SAY": "proximity_say",
    "EVENT_AGGRO_SAY": "aggro_say", "EVENT_TASK_ACCEPTED": "task_accepted", "EVENT_POPUP_RESPONSE": "popup_response",
}


# ---------------------------------------------------------------------------------------------------------------------
# cases

def regex_to_text(rx):
    """A string the (simple) regex matches: one per top-level alternative."""
    rx = rx.strip()
    alts, depth, cur = [], 0, ""
    for ch in rx:
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
        if ch == "|" and depth == 0:
            alts.append(cur)
            cur = ""
        else:
            cur += ch
    alts.append(cur)
    out = []
    for a in alts:
        a = re.sub(r"\(\?[:i]+", "(", a)
        # inner alternatives: keep the first
        while True:
            m = re.search(r"\(([^()]*)\)", a)
            if not m:
                break
            a = a[:m.start()] + m.group(1).split("|")[0] + a[m.end():]
        a = a.replace("^", "").replace("$", "").replace("\\b", "")
        a = re.sub(r"\\s[+*]?", " ", a)
        a = re.sub(r"\.\*\??|\.\+\??", "", a)
        a = re.sub(r"\[([^\]])[^\]]*\][+*?]?", r"\1", a)
        a = re.sub(r"(.)\?", r"\1", a)
        a = re.sub(r"\\(.)", r"\1", a)
        a = a.replace("+", "").replace("*", "")
        a = a.strip()
        if a and a not in out:
            out.append(a)
    return out


def pattern_to_text(p):
    """A string a Lua find pattern matches."""
    p = p.replace("^", "").replace("$", "")
    p = re.sub(r"%s[+*-]?", " ", p)
    p = re.sub(r"\.[+*-]", "", p)
    p = re.sub(r"%(.)", r"\1", p)
    return p.strip()


def perl_cases(src):
    events = {m.group(1) for m in re.finditer(r"^\s*sub\s+(EVENT_[A-Z_]+)", src, re.M)}
    cases = []

    def add(event, **kw):
        c = {"event": event}
        c.update(kw)
        if c not in cases:
            cases.append(c)

    if "EVENT_SAY" in events:
        add("say", vars={"text": "Hail, Test NPC"})
        for m in re.finditer(r"\$text\s*=~\s*(?:m)?/(.+?)/[a-z]*", src):
            for t in regex_to_text(m.group(1)):
                add("say", vars={"text": t})
        for m in re.finditer(r"\$text\s+eq\s+[\"']([^\"']*)[\"']", src):
            add("say", vars={"text": m.group(1)})
        add("say", vars={"text": "xyzzy"})
    if "EVENT_ITEM" in events:
        for m in re.finditer(r"(?:check_handin|handin)\s*\(\s*(?:\\%itemcount\s*,)?\s*\{?([^)]*?)\}?\s*\)", src):
            items, money = [], {}
            for k, v in re.findall(r"[\"']?(\w+)[\"']?\s*=>\s*(\d+)", m.group(1)):
                if k.isdigit():
                    items += [[int(k), 1]] * int(v)
                elif k in ("platinum", "gold", "silver", "copper"):
                    money[k] = int(v)
            if items or money:
                add("item", items=items[:4], money=money)
        add("item", items=[[13005, 1]])
    for ev, name in PERL_EVENTS.items():
        if ev in events and name not in ("say", "item", "timer", "signal", "waypoint_arrive", "waypoint_depart", "hp", "combat"):
            add(name)
    if "EVENT_TIMER" in events:
        names = set(re.findall(r"\$timer\s*(?:eq|==)\s*[\"']?([\w ]+?)[\"']?\s*\)", src))
        names |= set(re.findall(r"quest::settimer\(\s*[\"']([^\"']+)[\"']", src))
        for n in sorted(names) or ["1"]:
            add("timer", vars={"timer": n})
    if "EVENT_SIGNAL" in events:
        for n in sorted({int(x) for x in re.findall(r"\$signal\s*==\s*(\d+)", src)}) or [1]:
            add("signal", vars={"signal": n})
    for ev, name in (("EVENT_WAYPOINT_ARRIVE", "waypoint_arrive"), ("EVENT_WAYPOINT_DEPART", "waypoint_depart")):
        if ev in events:
            for n in sorted({int(x) for x in re.findall(r"\$wp\s*==\s*(\d+)", src)}) or [1]:
                add(name, vars={"wp": n})
    if "EVENT_HP" in events:
        for n in sorted({int(x) for x in re.findall(r"\$hpevent\s*==\s*(\d+)", src)}) or [50]:
            add("hp", vars={"hpevent": n, "inchpevent": -1})
    if "EVENT_COMBAT" in events:
        add("combat", vars={"combat_state": 1})
        add("combat", vars={"combat_state": 0})
    return with_variants(src, cases, perl=True)


def with_variants(src, cases, perl):
    """Each case again in the worlds the script tests for: other classes, races, levels, factions and globals."""
    variants = [{}]
    if perl:
        classes = set(re.findall(r"\$class\s+(?:eq|ne)\s+[\"']([^\"']+)[\"']", src))
        races = set(re.findall(r"\$race\s+(?:eq|ne)\s+[\"']([^\"']+)[\"']", src))
        levels = {int(x) for x in re.findall(r"\$ulevel\s*[<>=!]=?\s*(\d+)", src)}
        factions = {int(x) for x in re.findall(r"\$faction\s*[<>=!]=?\s*(\d+)", src)}
        globals_ = re.findall(r"\$qglobals\{\s*[\"']?([\w]+)[\"']?\s*\}\s*(?:==|eq|>=|>|<=|<)\s*[\"']?(\w+)", src)
        globals_ += [(g, "1") for g in re.findall(r"defined\s*\(?\s*\$qglobals\{\s*[\"']?([\w]+)", src)]
    else:
        classes = set(re.findall(r"GetClass\(\)\s*==\s*(\d+)", src))
        races, levels, factions, globals_ = set(), set(), set(), []
    for c in sorted(classes)[:6]:
        variants.append({"client": {"class_name": c, "class": class_id(c)}} if perl else {"client": {"class": int(c)}})
    for r in sorted(races)[:6]:
        variants.append({"client": {"race_name": r}})
    for lv in sorted(levels)[:4]:
        variants.append({"client": {"level": lv}})
        variants.append({"client": {"level": max(1, lv - 1)}})
    for f in sorted(factions)[:4]:
        variants.append({"client": {"faction_level": f}})
        variants.append({"client": {"faction_level": min(9, f + 1)}})
    for name, value in globals_[:6]:
        variants.append({"client": {"globals": {name: value}}})
    out = []
    for c in cases:
        for v in variants:
            x = dict(c)
            if v:
                x["state"] = v
            if x not in out:
                out.append(x)
    return out[:200]


CLASS_IDS = {"Warrior": 1, "Cleric": 2, "Paladin": 3, "Ranger": 4, "Shadow Knight": 5, "Shadowknight": 5, "Druid": 6,
             "Monk": 7, "Bard": 8, "Rogue": 9, "Shaman": 10, "Necromancer": 11, "Wizard": 12, "Magician": 13,
             "Enchanter": 14, "Beastlord": 15, "Berserker": 16}


CLASS_NAMES = {v: k for k, v in CLASS_IDS.items() if k != "Shadowknight"}


def class_id(name):
    return CLASS_IDS.get(name, 1)


# ---------------------------------------------------------------------------------------------------------------------
# quest data (docs/server/quest-data.md section 8)

DATA_CALL = re.compile(r"""quest\.data\(\s*["']([^"']+)["']""")
OTHER_ITEM = 13005
DATA_CASE_LIMIT = 400


def data_names(src):
    """The quest data a script names with quest.data("NAME")."""
    return list(dict.fromkeys(m.group(1) for m in DATA_CALL.finditer(src)))


def load_data(root, name):
    path = os.path.join(root, "quest_data", name + ".json")
    try:
        with open(path, encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return None


def keyword_texts(kw):
    text, match = kw.get("text", ""), kw.get("match", "contains")
    if match == "regex":
        return regex_to_text(text)
    if match == "pattern":
        return [pattern_to_text(text)]
    return [text]


def coin_total(money):
    return {c: int((money or {}).get(c, 0)) for c in ("platinum", "gold", "silver", "copper") if (money or {}).get(c, 0)}


def handin_cases(rule):
    """A trade rule's hand-in exactly, with an extra item, with extra money, and with one item short."""
    items = []
    for it in rule.get("items", []):
        items += [[int(it["item"]), 1]] * int(it.get("count", 1))
    money = coin_total(rule.get("money"))
    out = [{"items": items[:8], "money": money}]
    if len(items) < 8:
        out.append({"items": (items + [[OTHER_ITEM, 1]])[:8], "money": money})
    extra = dict(money)
    extra["copper"] = extra.get("copper", 0) + 1
    out.append({"items": items[:8], "money": extra})
    if items:
        out.append({"items": items[:-1][:8], "money": money})
    return out


def other_class(c):
    return 2 if c == 1 else 1


def condition_states(cond):
    """Mock states on both sides of a condition's boundary: (state, unset) pairs."""
    kind, op = cond.get("kind"), cond.get("op")
    out = []
    if kind == "faction":
        bound = int(cond.get("level", 5))
        for lv in sorted({1, bound, min(9, bound + 1), max(1, bound - 1), 9}):
            out.append(({"client": {"faction_level": lv}}, None))
        if cond.get("form") != "client":
            # no faction: quest.faction_level() is nil, which compares as 0; Client:GetFaction always has a level
            out.append(({}, {"client": ["faction_level"]}))
    elif kind == "level":
        v = int(cond.get("value", 1))
        for lv in sorted({max(1, v - 1), v, v + 1}):
            out.append(({"client": {"level": lv}}, None))
    elif kind == "class":
        c = int(cond.get("class", 1))
        for v in (c, other_class(c)):
            # GetClassName answers from class_name: keep the two in step
            out.append(({"client": {"class": v, "class_name": CLASS_NAMES.get(v, "Warrior")}}, None))
    elif kind == "race":
        r = int(cond.get("race", 1))
        key = "base_race" if cond.get("form") == "base" else "race"
        for v in sorted({max(0, r - 1), r, r + 1}):
            out.append(({"client": {key: v}}, None))
    elif kind == "deity":
        d = int(cond.get("deity", 0))
        for v in sorted({max(0, d - 1), d, d + 1}):
            out.append(({"client": {"deity": v}}, None))
    elif kind == "gm":
        out += [({"client": {"gm": True}}, None), ({"client": {"gm": False}}, None)]  # GetGM is a boolean
    elif kind == "qglobal":
        name, value = cond.get("name", ""), cond.get("value")
        out.append(({"client": {"globals": {}}}, None))  # unset
        out.append(({"client": {"globals": {name: "1"}}}, None))  # set
        if value is not None:
            out.append(({"client": {"globals": {name: str(value)}}}, None))  # equal
            out.append(({"client": {"globals": {name: "other"}}}, None))
            try:
                n = int(value)
                out.append(({"client": {"globals": {name: str(n - 1)}}}, None))
                out.append(({"client": {"globals": {name: str(n + 1)}}}, None))
                out.append(({"client": {"globals": {name: str(n) + ".0"}}}, None))  # P.n's number, not its text
            except (TypeError, ValueError):
                pass
    elif kind == "bucket":
        key, value = cond.get("key", ""), cond.get("value", "")
        out.append(({"client": {"buckets": {}}}, None))
        out.append(({"client": {"buckets": {key: str(value)}}}, None))
        out.append(({"client": {"buckets": {key: "other"}}}, None))
        try:
            n = int(value)
            out.append(({"client": {"buckets": {key: str(n - 1)}}}, None))
            out.append(({"client": {"buckets": {key: str(n + 1)}}}, None))
            out.append(({"client": {"buckets": {key: str(n) + ".0"}}}, None))  # P.n's number, not its text
        except (TypeError, ValueError):
            pass
    # task, spell and hook conditions: the mock answers false; their true side needs the script's own cases
    return out


def data_cases(doc, name=None, limit=DATA_CASE_LIMIT):
    """Cases made from a quest's data: each keyword as written and inside a sentence, a text matching nothing; each
    hand-in exactly, with an extra item, with extra money, one item short; each case again on both sides of every
    condition's boundary (so a cond_when = after rule's hand-in also runs with its condition false). A condition
    varies only its own event's cases (a say rule's faction gate, the say cases). Past limit (DATA_CASE_LIMIT
    for check and record; diff passes None and runs them all) the list is cut, with a warning on stderr."""
    say_rules, trade_rules = doc.get("say") or [], doc.get("trade") or []
    say_base, trade_base = [], []
    if say_rules:
        say_base.append({"event": "say", "vars": {"text": "Hail, Test NPC"}})
        for r in say_rules:
            for kw in r.get("keywords", []):
                for t in keyword_texts(kw):
                    say_base.append({"event": "say", "vars": {"text": t}})
                    say_base.append({"event": "say", "vars": {"text": "I want to " + t + " now"}})
        say_base.append({"event": "say", "vars": {"text": "xyzzy"}})
    if trade_rules:
        for r in trade_rules:
            for h in handin_cases(r):
                trade_base.append(dict({"event": "item"}, **h))
        trade_base.append({"event": "item", "items": [[OTHER_ITEM, 1]]})

    def variants_of(rules):
        out = []
        for r in rules:
            for c in r.get("conditions", []):
                for v in condition_states(c):
                    if v not in out:
                        out.append(v)
        return out

    cases = []

    def add(c):
        if c not in cases:
            cases.append(c)

    def varied(base, state, unset):
        for b in base:
            c = dict(b)
            if state:
                c["state"] = state
            if unset:
                c["unset"] = unset
            add(c)

    # every base case first, then each event's cases in each of its conditions' states, the events interleaved so a
    # cut drops the last states of both rather than all of one
    varied(say_base, {}, None)
    varied(trade_base, {}, None)
    say_v, trade_v = variants_of(say_rules), variants_of(trade_rules)
    for i in range(max(len(say_v), len(trade_v))):
        if i < len(say_v):
            varied(say_base, *say_v[i])
        if i < len(trade_v):
            varied(trade_base, *trade_v[i])
    if limit is not None and len(cases) > limit:
        dropped = cases[limit:]
        states = {json.dumps([c.get("state"), c.get("unset")], sort_keys=True) for c in dropped}
        print(f"warning: quest data {name or '?'}: {len(cases)} cases, only the first {limit} run; "
              f"{len(dropped)} dropped, in {len(states)} condition state(s), first {json.dumps(dropped[0])}",
              file=sys.stderr)
        cases = cases[:limit]
    return cases


def lua_events(src):
    """Handlers a Lua script defines: function event_x(e), or x = function(e) in a quest.<kind>(target, {...}) table."""
    events = set(re.findall(r"^\s*function\s+event_(\w+)\s*\(", src, re.M))
    if re.search(r"^quest\.\w+\(", src, re.M):
        events |= set(re.findall(r"^\s*(\w+)\s*=\s*function\s*\(", src, re.M))
    return events


def lua_cases(src, root=None, limit=DATA_CASE_LIMIT):
    events = lua_events(src)
    cases = []

    def add(event, **kw):
        c = {"event": event}
        c.update(kw)
        if c not in cases:
            cases.append(c)

    if "say" in events:
        add("say", vars={"text": "Hail, Test NPC"})
        for m in re.finditer(r"e\.message:findi\(\s*[\"']([^\"']+)[\"']\s*\)", src):
            add("say", vars={"text": pattern_to_text(m.group(1))})
        for m in re.finditer(r"P\.m\(\s*e\.message\s*,\s*\[\[(.*?)\]\]", src):
            for t in regex_to_text(m.group(1)):
                add("say", vars={"text": t})
        add("say", vars={"text": "xyzzy"})
    if "trade" in events:
        for m in re.finditer(r"check_turn_in\([^,]+,\s*\{([^}]*)\}", src):
            items, money = [], {}
            for k, v in re.findall(r"(\w+)\s*=\s*(\d+)", m.group(1)):
                if k.startswith("item"):
                    items.append([int(v), 1])
                elif k in ("platinum", "gold", "silver", "copper"):
                    money[k] = int(v)
            if items or money:
                add("item", items=items[:4], money=money)
        # plugin.check_handin(P.itemcount(e), id, count, ...), several joined by and: one hand-in of all of them
        # and each of them alone (the zone uses up a hand-in that matched even when a later one fails)
        for m in re.finditer(r"if\s+(.*?)\s+then\b", src):
            items, money, parts_of = [], {}, []
            for h in re.finditer(r"check_handin\(\s*P\.itemcount\(e\)\s*,([^)]*)\)", m.group(1)):
                parts = [x.strip() for x in h.group(1).split(",")]
                its, mon = [], {}
                for k, v in zip(parts[0::2], parts[1::2]):
                    k = k.strip("\"'")
                    if k.isdigit() and v.isdigit():
                        its += [[int(k), 1]] * int(v)
                    elif k in ("platinum", "gold", "silver", "copper") and v.isdigit():
                        mon[k] = int(v)
                items += its
                money.update(mon)
                parts_of.append((its, mon))
            if items or money:
                add("item", items=items[:4], money=money)
            if len(parts_of) > 1:
                for its, mon in parts_of:
                    if its or mon:
                        add("item", items=its[:4], money=mon)
        add("item", items=[[13005, 1]])
    for name in sorted(events - {"say", "trade", "timer", "signal", "waypoint_arrive", "waypoint_depart", "hp", "combat"}):
        add(name)
    if "timer" in events:
        for n in sorted(set(re.findall(r"e\.timer\s*==\s*[\"']([^\"']+)[\"']", src))) or ["1"]:
            add("timer", vars={"timer": n})
    if "signal" in events:
        for n in sorted({int(x) for x in re.findall(r"e\.signal\s*==\s*(\d+)", src)}) or [1]:
            add("signal", vars={"signal": n})
    for name in ("waypoint_arrive", "waypoint_depart"):
        if name in events:
            for n in sorted({int(x) for x in re.findall(r"e\.wp\s*==\s*(\d+)", src)}) or [1]:
                add(name, vars={"wp": n})
    if "combat" in events:
        add("combat", vars={"combat_state": 1})
        add("combat", vars={"combat_state": 0})
    out = with_variants(src, cases, perl=False)
    # and the cases made from the quest data the script attaches (section 8 of docs/server/quest-data.md)
    if root is not None:
        for name in data_names(src):
            doc = load_data(root, name)
            more = data_cases(doc, name, limit) if doc is not None else [{"event": "say", "vars": {"text": "Hail, Test NPC"}}]
            for c in more:
                if c not in out:
                    out.append(c)
    return out


# ---------------------------------------------------------------------------------------------------------------------
# running

def run_case(lang, root, script, case):
    c = dict(case)
    c.update({"script": script, "root": root, "rules": RULES})
    with tempfile.NamedTemporaryFile("w", suffix=".json", delete=False) as f:
        json.dump(c, f)
        path = f.name
    try:
        if lang == "perl":
            cmd = ["perl", os.path.join(HERE, "runner.pl"), path]
        else:
            cmd = [LUA_HOST, os.path.join(HERE, "runner.lua"), path]
        p = subprocess.run(cmd, cwd=root, capture_output=True, timeout=30)
    except subprocess.TimeoutExpired:
        return [["error", "timeout"]]
    finally:
        os.unlink(path)
    trace = []
    stdout = p.stdout.decode("utf-8", "replace")
    stderr = p.stderr.decode("utf-8", "replace")
    for line in stdout.splitlines():
        line = line.strip()
        if line:
            try:
                trace.append(json.loads(line))
            except json.JSONDecodeError:
                trace.append(["error", "output", line])
    if p.returncode != 0:
        trace.append(["error", "exit", stderr.strip()[-500:]])
    return trace


def norm_value(x):
    if isinstance(x, bool):
        return int(x)
    if isinstance(x, float):
        x = round(x, 4)
        return int(x) if x == int(x) else x
    if isinstance(x, str) and re.fullmatch(r"-?\d+", x):
        # Perl does not tell 5 from "5"; the converter passes what the binding takes (a timer name is a string)
        return int(x)
    return x


def same_call(entry):
    """One spelling for calls that are the same call in the zone (quest-data.md 3.5: the data engine uses one of
    them): quest.exp is Client:AddEXP, quest.ding SendSound; a binding's default arguments are written out."""
    if not entry or not isinstance(entry[0], str):
        return entry
    name, args = entry[0], list(entry[1:])
    if name == "quest.exp":
        name = "client:AddEXP"
    elif name == "quest.ding" and not args:
        name = "client:SendSound"
    elif name == "quest.faction" and len(args) == 2:
        args.append(0)
    elif name == "quest.givecash" and len(args) < 4:
        args += [0] * (4 - len(args))
    elif name in ("quest.signalwith", "eq.signal"):
        name = "eq.signal"
        if len(args) == 3 and args[2] == 0:
            args = args[:2]
    elif name == "quest.depop" and not args:
        name = "eq.depop"
    elif name == "quest.depop_withtimer" and not args:
        name = "eq.depop_with_timer"
    elif name == "quest.settimer" and len(args) == 2 and isinstance(args[1], (int, float)) and not isinstance(args[1], bool):
        name, args = "eq.set_timer", [args[0], args[1] * 1000]
    elif name == "quest.spawn2":
        name = "eq.spawn2"
    return [name] + args


def normalize(trace):
    """Values compare as Perl sees them: 5, 5.0 and "5" are one value, a boolean is 1 or 0; calls that are the same
    call in the zone are one call (same_call)."""
    return [same_call([norm_value(x) for x in entry]) for entry in trace]


def scripts_of(root, ext):
    out = []
    for d, dirs, files in os.walk(root):
        dirs[:] = [x for x in dirs if not x.startswith(".") and x not in ("plugins", "lua_modules", "tests", "quest_data")]
        for f in files:
            if f.endswith(ext):
                out.append(os.path.relpath(os.path.join(d, f), root))
    return sorted(out)


# recorded traces live with the quests, in a hidden folder the content database leaves out
TESTS_DIR = ".tests"


# --json (hs-control's test jobs, docs/server/management.md slice 5): one line per script, "QTEST-RESULT " and a
# JSON object, besides the text for people; at most JSON_KEEP failed cases or errors are listed in it
RESULT_PREFIX = "QTEST-RESULT "
JSON_KEEP = 5


def result_line(obj):
    print(RESULT_PREFIX + json.dumps(obj, sort_keys=True), flush=True)


def test_path(root, script):
    base = re.sub(r"\.(pl|lua)$", "", script)
    return os.path.join(root, TESTS_DIR, base + ".json")


def record(root, scripts):
    scripts = scripts or scripts_of(root, ".pl")

    def one(script):
        src = open(os.path.join(root, script), encoding="latin-1").read()
        cases = perl_cases(src)
        results = []
        for c in cases:
            results.append({"case": c, "trace": run_case("perl", root, script, c)})
        path = test_path(root, script)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            json.dump({"script": script, "results": results}, f, indent=1, sort_keys=True)
            f.write("\n")
        errors = sum(1 for r in results for t in r["trace"] if t and t[0] == "error")
        return script, len(results), errors

    total = errs = 0
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count()) as ex:
        for script, n, e in ex.map(one, scripts):
            total += n
            if e:
                errs += 1
                print(f"perl errors: {script}")
    print(f"recorded {total} cases for {len(scripts)} scripts; {errs} scripts with Perl errors")


def check(root, scripts, verbose=False, json_out=False):
    scripts = scripts or [s for s in scripts_of(root, ".lua") if os.path.exists(test_path(root, s))]

    def one(script):
        try:
            test = json.load(open(test_path(root, script)))
        except (OSError, ValueError) as e:
            return script, 0, 0, [], f"no recorded cases: {e}"
        fails = []
        compared = 0
        for r in test["results"]:
            expected = normalize(r["trace"])
            if any(t and t[0] == "error" for t in expected):
                continue  # the Perl failed too: nothing to compare
            compared += 1
            got = normalize(run_case("lua", root, script, r["case"]))
            if got != expected:
                fails.append((r["case"], expected, got))
        return script, len(test["results"]), compared, fails, None

    passed = failed = 0
    report = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count()) as ex:
        for script, n, compared, fails, problem in ex.map(one, scripts):
            if json_out:
                result_line({"mode": "check", "script": script, "cases": n, "compared": compared,
                             "passed": compared - len(fails), "failed_count": len(fails), "problem": problem,
                             "failed": [{"case": c, "expected": e, "got": g} for c, e, g in fails[:JSON_KEEP]]})
            if fails or problem:
                failed += 1
                report.append((script, fails, problem))
            else:
                passed += 1
    for script, fails, problem in report:
        if problem:
            print(f"FAIL {script}: {problem}")
            continue
        print(f"FAIL {script}: {len(fails)} case(s)")
        if verbose:
            for case, exp, got in fails[:3]:
                print("  case    ", json.dumps(case))
                print("  expected", json.dumps(exp))
                print("  got     ", json.dumps(got))
    print(f"{passed} passed, {failed} failed")
    return failed == 0


def smoke(root, scripts, json_out=False):
    scripts = scripts or scripts_of(root, ".lua")

    def one(script):
        try:
            src = open(os.path.join(root, script), encoding="latin-1").read()
        except OSError as e:
            return script, 0, [], f"cannot read the script: {e}"
        errors = []
        cases = lua_cases(src, root)
        for c in cases:
            for t in run_case("lua", root, script, c):
                if t and t[0] == "error":
                    errors.append((c, t))
        return script, len(cases), errors, None

    bad = 0
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count()) as ex:
        for script, n, errors, problem in ex.map(one, scripts):
            if json_out:
                result_line({"mode": "smoke", "script": script, "cases": n, "error_count": len(errors),
                             "problem": problem, "errors": [{"case": c, "error": t} for c, t in errors[:JSON_KEEP]]})
            if problem:
                bad += 1
                print(f"{script}: {problem}")
            elif errors:
                bad += 1
                c, t = errors[0]
                print(f"{script}: {len(errors)} error(s); first: {json.dumps(c)} -> {t}")
    print(f"{len(scripts)} scripts, {bad} with errors")
    return bad == 0


def record_lua(root, scripts, force=False):
    """Record each Lua quest's own traces (its cases, and its quest data's) into .tests/<script>.json where none are
    recorded; the records carry "source": "lua" (quest-data.md section 8)."""
    scripts = scripts or scripts_of(root, ".lua")
    todo = [s for s in scripts if force or not os.path.exists(test_path(root, s))]

    def one(script):
        src = open(os.path.join(root, script), encoding="latin-1").read()
        results = [{"case": c, "trace": run_case("lua", root, script, c)} for c in lua_cases(src, root)]
        path = test_path(root, script)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            json.dump({"script": script, "source": "lua", "results": results}, f, indent=1, sort_keys=True)
            f.write("\n")
        errors = sum(1 for r in results for t in r["trace"] if t and t[0] == "error")
        return script, len(results), errors

    total = errs = 0
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count()) as ex:
        for script, n, e in ex.map(one, todo):
            total += n
            if e:
                errs += 1
                print(f"lua errors: {script}")
    print(f"recorded {total} cases for {len(todo)} scripts ({len(scripts) - len(todo)} already recorded); "
          f"{errs} scripts with Lua errors")


def diff_cases(before, after, script):
    """The union of the cases of both versions of a script: the old Lua's (lua_cases) and the new one's, which holds
    the cases made from its quest data."""
    cases = []
    for root in (before, after):
        path = os.path.join(root, script)
        if not os.path.exists(path):
            continue
        src = open(path, encoding="latin-1").read()
        # every case: a script proven on part of its cases is not proven
        for c in lua_cases(src, root, limit=None):
            if c not in cases:
                cases.append(c)
    return cases


def read_bytes(path):
    try:
        with open(path, "rb") as f:
            return f.read()
    except OSError:
        return None


def changed_scripts(before, after):
    """The scripts of AFTER that differ from BEFORE's, or whose quest data does."""
    out = []
    for script in scripts_of(after, ".lua"):
        a = read_bytes(os.path.join(after, script))
        if a != read_bytes(os.path.join(before, script)):
            out.append(script)
            continue
        for name in data_names(a.decode("latin-1")):
            rel = os.path.join("quest_data", name + ".json")
            if read_bytes(os.path.join(after, rel)) != read_bytes(os.path.join(before, rel)):
                out.append(script)
                break
    return out


def diff(before, after, scripts=None, jobs=None):
    """Run every case of each script on both folders, with the same mock state per case on both sides, and compare the
    traces. {script: [(case, before trace, after trace), ...]} for the scripts that differ (quest-data.md section 8).
    No scripts: every script that changed (changed_scripts)."""
    scripts = scripts or changed_scripts(before, after)
    work = []
    for script in scripts:
        for c in diff_cases(before, after, script):
            work.append((script, c))

    def side(root, script, c):
        if not os.path.exists(os.path.join(root, script)):
            return [["missing"]]
        # an error naming a file names the folder it ran in: the same file on both sides
        return json.loads(json.dumps(normalize(run_case("lua", root, script, c))).replace(json.dumps(root)[1:-1], "ROOT"))

    def one(item):
        script, c = item
        return script, c, side(before, script, c), side(after, script, c)

    out = {}
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs or os.cpu_count()) as ex:
        for script, c, a, b in ex.map(one, work):
            if a != b:
                out.setdefault(script, []).append((c, a, b))
    diff.cases = len(work)
    return out


def diff_report(before, after, scripts, verbose=False):
    scripts = scripts or changed_scripts(before, after)
    result = diff(before, after, scripts)
    for script in sorted(result):
        fails = result[script]
        print(f"DIFF {script}: {len(fails)} case(s)")
        for case, a, b in fails[:3 if verbose else 1]:
            print("  case  ", json.dumps(case))
            if verbose:
                print("  before", json.dumps(a))
                print("  after ", json.dumps(b))
    n = sum(len(v) for v in result.values())
    print(f"{len(scripts)} scripts, {diff.cases} cases, {n} differences in {len(result)} scripts")
    return not result


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    cmd, root = sys.argv[1], os.path.abspath(sys.argv[2])
    args = [a for a in sys.argv[3:] if not a.startswith("-")]
    if cmd == "diff":
        if not args:
            sys.exit(__doc__)
        after = os.path.abspath(args[0])
        sys.exit(0 if diff_report(root, after, args[1:], verbose="-v" in sys.argv) else 1)
    if cmd == "record-lua":
        record_lua(root, args, force="--force" in sys.argv)
        return
    if cmd == "record":
        record(root, args)
    elif cmd == "check":
        sys.exit(0 if check(root, args, verbose="-v" in sys.argv, json_out="--json" in sys.argv) else 1)
    elif cmd == "smoke":
        ok = smoke(root, args, json_out="--json" in sys.argv)
        # with --json (hs-control) a script with errors fails the run; without, smoke reports and exits 0 as it did
        if "--json" in sys.argv and not ok:
            sys.exit(1)
    elif cmd == "cases":
        src = open(os.path.join(root, args[0]), encoding="latin-1").read()
        cases = perl_cases(src) if args[0].endswith(".pl") else lua_cases(src, root)
        for c in cases:
            print(json.dumps(c))
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
