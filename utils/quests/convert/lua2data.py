#!/usr/bin/env python3
"""Convert Lua quests' say and trade handlers into quest data (docs/server/quest-data.md section 7).

    lua2data.py ROOT [SCRIPT.lua ...] --report [-v] [--json]
        what would convert, and why the rest would not; writes nothing
    lua2data.py ROOT [SCRIPT.lua ...] --write [-v]
        write quest_data/<name>.json and the rewritten scripts into ROOT, run `qtest.py diff` (the original scripts
        against the rewritten ones, on the union of the old script's cases and the data's), and put back every
        script whose traces differ in any case
    lua2data.py ROOT SCRIPT.lua --show
        print the JSON and the rewritten script for one script; writes nothing

ROOT is a quests folder (an export of quest_scripts). SCRIPT paths are relative to ROOT; none means every NPC script.
A handler converts only when every statement in it is recognised (section 7's table); one unrecognised statement keeps
that handler in Lua, and the report says which. Python standard library only.

--write needs the quest runner's Lua host (QUEST_RUNNER_LUA, default build/bin/quest_runner_lua of this checkout).
"""
import json
import os
import re
import shutil
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import luaparse  # noqa: E402
from luaparse import Node  # noqa: E402

RUNNER = os.path.normpath(os.path.join(HERE, "..", "runner"))


class Refuse(Exception):
    """The handler (or script) stays Lua; the message is the report's reason."""


# ---------------------------------------------------------------------------------------------------------------------
# canonical JSON (common/quest_data_store.cpp Canonical(), byte for byte)

ARG_KEY_ORDER = [
    "not", "form", "name", "key", "op", "level", "class", "race", "deity", "task", "activity", "count", "spell",
    "npc_type", "signal", "grid", "x", "y", "z", "heading", "delay", "item", "items", "charges", "faction",
    "value", "temp", "options", "duration", "expires", "npc", "char", "zone", "amount", "copper", "silver",
    "gold", "platinum", "exp", "seconds", "color", "text",
]
_RANK = {k: i for i, k in enumerate(ARG_KEY_ORDER)}


def _str(s):
    out = ['"']
    for ch in s:
        c = ord(ch)
        if ch == '"':
            out.append('\\"')
        elif ch == "\\":
            out.append("\\\\")
        elif ch == "\b":
            out.append("\\b")
        elif ch == "\f":
            out.append("\\f")
        elif ch == "\n":
            out.append("\\n")
        elif ch == "\r":
            out.append("\\r")
        elif ch == "\t":
            out.append("\\t")
        elif c < 0x20:
            out.append("\\u%04x" % c)
        else:
            out.append(ch)
    out.append('"')
    return "".join(out)


def _sorted_keys(d):
    return sorted(d, key=lambda k: (_RANK.get(k, len(ARG_KEY_ORDER)), k))


def _value(v):
    if v is None:
        return "null"
    if v is True:
        return "true"
    if v is False:
        return "false"
    if isinstance(v, int):
        return str(v)
    if isinstance(v, float):
        if v == int(v) and abs(v) < 9007199254740992.0:
            return str(int(v))
        return repr(v)
    if isinstance(v, str):
        return _str(v)
    if isinstance(v, list):
        return "[" + ", ".join(_value(x) for x in v) + "]"
    if isinstance(v, dict):
        return "{" + ", ".join(_str(k) + ": " + _value(v[k]) for k in _sorted_keys(v)) + "}"
    raise TypeError(type(v))


def _step(s):
    o = '{"kind": ' + _str(s["kind"])
    for k in _sorted_keys({k: 1 for k in s if k != "kind"}):
        o += ", " + _str(k) + ": " + _value(s[k])
    return o + "}"


def _steps(key, steps):
    if not steps:
        return '\t\t\t"%s": []' % key
    return '\t\t\t"%s": [\n' % key + ",\n".join("\t\t\t\t" + _step(s) for s in steps) + "\n\t\t\t]"


def _rule(r, trade):
    o = "\t\t{\n"
    if not trade:
        o += '\t\t\t"keywords": [' + ", ".join(
            '{"match": %s, "text": %s}' % (_str(k["match"]), _str(k["text"])) for k in r["keywords"]) + "],\n"
    else:
        o += '\t\t\t"items": [' + ", ".join(
            '{"item": %d, "count": %d}' % (i["item"], i["count"]) for i in sorted(r["items"], key=lambda i: i["item"])) + "],\n"
        m = r["money"]
        o += '\t\t\t"money": {"platinum": %d, "gold": %d, "silver": %d, "copper": %d},\n' % (
            m["platinum"], m["gold"], m["silver"], m["copper"])
    o += '\t\t\t"stop": %s,\n' % ("true" if r["stop"] else "false")
    if trade:
        o += '\t\t\t"conditions_when": %s,\n' % _str(r["when"])
    if r.get("note"):
        o += '\t\t\t"note": %s,\n' % _str(r["note"])
    o += _steps("conditions", r["conditions"]) + ",\n" + _steps("actions", r["actions"]) + "\n\t\t}"
    return o


def _rules(key, rules, trade):
    if not rules:
        return '\t"%s": []' % key
    return '\t"%s": [\n' % key + ",\n".join(_rule(r, trade) for r in rules) + "\n\t]"


def canonical(doc):
    """The quest's canonical JSON (quest-data.md 3.2, as common/quest_data_store.cpp writes it)."""
    o = "{\n"
    o += '\t"format": 1,\n'
    o += '\t"name": ' + _str(doc["name"]) + ",\n"
    o += '\t"title": ' + _str(doc.get("title", "")) + ",\n"
    o += '\t"return_items": ' + _str(doc.get("return_items", "rule")) + ",\n"
    o += '\t"enabled": ' + ("true" if doc.get("enabled", True) else "false") + ",\n"
    o += '\t"notes": ' + _str(doc.get("notes", "")) + ",\n"
    o += _rules("say", doc["say"], False) + ",\n"
    o += _rules("trade", doc["trade"], True) + "\n}\n"
    return o


# ---------------------------------------------------------------------------------------------------------------------
# names and scripts

NAME_CHARS = re.compile(r"^[A-Za-z0-9_#./-]+$")


def valid_name(name):
    """common/quest_data_store.cpp ValidName."""
    if not name or len(name) > 64 or not NAME_CHARS.match(name):
        return False
    parts = name.split("/")
    for i, part in enumerate(parts):
        if not part or part[0] == ".":
            return False
        if i + 1 < len(parts) and part.endswith(".json"):
            return False
    return True


def script_package(script):
    """The package the zone loads a script in (as runner.lua's script_package): quest.data is for "npc" only."""
    base = os.path.basename(script)[:-4] if script.endswith(".lua") else os.path.basename(script)
    if base.startswith("player") or base == "global_player":
        return "player"
    if base in ("global_npc", "global_zone", "global_bot", "global_merc", "zone", "bot", "merc", "script_init"):
        return base
    parent = os.path.basename(os.path.dirname(script))
    if parent in ("items", "spells", "encounters"):
        return parent[:-1]
    return "npc"


SKIP_DIRS = ("plugins", "lua_modules", "tests", "quest_data", "mods", "bin")


def scripts_of(root):
    out = []
    for d, dirs, files in os.walk(root):
        dirs[:] = sorted(x for x in dirs if not x.startswith(".") and x not in SKIP_DIRS)
        for f in sorted(files):
            if f.endswith(".lua"):
                out.append(os.path.relpath(os.path.join(d, f), root))
    return sorted(out)


# ---------------------------------------------------------------------------------------------------------------------
# reading expressions

CLASS_IDS = {"Warrior": 1, "Cleric": 2, "Paladin": 3, "Ranger": 4, "Shadow Knight": 5, "Shadowknight": 5, "Druid": 6,
             "Monk": 7, "Bard": 8, "Rogue": 9, "Shaman": 10, "Necromancer": 11, "Wizard": 12, "Magician": 13,
             "Enchanter": 14, "Beastlord": 15, "Berserker": 16}
OPS = {"==": "eq", "~=": "ne", "<": "lt", "<=": "le", ">": "gt", ">=": "ge"}
FLIP = {"eq": "eq", "ne": "ne", "lt": "gt", "le": "ge", "gt": "lt", "ge": "le"}
NEGATE = {"eq": "ne", "ne": "eq", "lt": "ge", "le": "gt", "gt": "le", "ge": "lt"}
PATTERN_CHARS = set("^$()%.[]*+-?")
COINS = ("platinum", "gold", "silver", "copper")
INT32_MAX = 2147483647

_MT = None


def message_types():
    """MT.* from the runner's constants (zone/lua_general.cpp's message types)."""
    global _MT
    if _MT is None:
        _MT = {}
        try:
            with open(os.path.join(RUNNER, "constants.lua"), encoding="latin-1") as f:
                src = f.read()
            for st in luaparse.parse(src)[0]:
                if st.kind == "Assign" and st.targets[0].kind == "Name" and st.targets[0].id == "MT":
                    for kind, key, value, _ in st.exprs[0].fields:
                        if kind == "keyed" and key.kind == "String" and value.kind == "Number":
                            _MT[key.value] = value.value
        except (OSError, luaparse.LuaSyntaxError):
            pass
    return _MT


def unparen(x):
    while x.kind == "Paren":
        x = x.expr
    return x


def is_name(x, name):
    return x.kind == "Name" and x.id == name


def field_of(x):
    """`a.b` -> (a, "b") or None."""
    if x.kind == "Index" and x.key.kind == "String" and (x.dot or True):
        return x.obj, x.key.value
    return None


def dotted(x):
    """`a.b.c` as "a.b.c", or None."""
    x = unparen(x)
    if x.kind == "Name":
        return x.id
    f = field_of(x)
    if f and f[1].isidentifier():
        base = dotted(f[0])
        return base + "." + f[1] if base else None
    return None


def int_lit(x, lo=None, hi=None, what="number"):
    x = unparen(x)
    neg = False
    if x.kind == "Unop" and x.op == "-":
        neg, x = True, unparen(x.operand)
    if x.kind != "Number":
        raise Refuse("%s is not a literal" % what)
    v = x.value
    if isinstance(v, float):
        if v != int(v):
            raise Refuse("%s is not an integer" % what)
        v = int(v)
    v = -v if neg else v
    if (lo is not None and v < lo) or (hi is not None and v > hi):
        raise Refuse("%s %d out of range" % (what, v))
    return v


def num_lit(x, lo=None, hi=None, what="number"):
    x = unparen(x)
    neg = False
    if x.kind == "Unop" and x.op == "-":
        neg, x = True, unparen(x.operand)
    if x.kind != "Number":
        raise Refuse("%s is not a literal" % what)
    v = -x.value if neg else x.value
    if isinstance(v, float) and v == int(v) and abs(v) < 2 ** 53:
        v = int(v)
    if (lo is not None and v < lo) or (hi is not None and v > hi):
        raise Refuse("%s %s out of range" % (what, v))
    return v


def ascii_text(s, what="text"):
    if any(ord(c) > 0x7e or (ord(c) < 0x20 and c not in "\t\n\r") for c in s):
        raise Refuse("%s has bytes outside printable ASCII" % what)
    return s


def str_lit(x, what="text", maxlen=None):
    x = unparen(x)
    if x.kind != "String":
        raise Refuse("%s is not a string literal" % what)
    s = ascii_text(x.value, what)
    if maxlen is not None and (len(s) < 1 or len(s) > maxlen):
        raise Refuse("%s length out of range" % what)
    return s


def scalar_lit(x, what="value"):
    x = unparen(x)
    if x.kind == "String":
        return ascii_text(x.value, what)
    return int_lit(x, -INT32_MAX - 1, INT32_MAX, what)


# ---------------------------------------------------------------------------------------------------------------------
# one handler

# condition kinds an action can change, so a condition copied onto several rules (tested again) could differ from the
# one test the Lua made
MUTATES = {
    "exp": {"level"}, "quest_reward": {"level"}, "faction": {"faction"}, "bucket_set": {"bucket"},
    "bucket_delete": {"bucket"}, "task_assign": {"task_active", "task_activity"},
    "task_update": {"task_active", "task_activity"}, "spell": {"spell_scribed"},
}

TEXT_TOKENS = {("other", "GetName"): "name", ("other", "GetCleanName"): "cleanname", ("other", "GetRaceName"): "race",
               ("other", "GetClassName"): "class", ("self", "GetCleanName"): "npc"}
TOKEN_LEN = {"name": 64, "cleanname": 64, "race": 32, "class": 32, "npc": 64}


class Handler:
    """A say or trade handler of a script: its function, and how to cut it out."""

    def __init__(self, event, func, style, stat=None, field=None, call=None):
        self.event = event      # "say" | "trade"
        self.func = func        # Function node
        self.style = style      # "function" (function event_say(e)) | "table" (quest.npc(target, {say = ...}))
        self.stat = stat        # FunctionStat (style function)
        self.field = field      # (index, field tuple) in the table (style table)
        self.call = call        # the quest.npc CallStat (style table)


class Conv:
    """Converts one handler's body into rules, or raises Refuse."""

    def __init__(self, event, module_aliases, comments, src):
        self.event = event
        self.items_mod = {n for n, m in module_aliases.items() if m == "items"}
        self.perl = {n for n, m in module_aliases.items() if m == "hs_perl"}
        self.plugin = {n for n, m in module_aliases.items() if m == "plugin"}
        self.qglobals = set()      # locals holding the event's qglobals
        self.faction_locals = {}   # local name -> faction form
        self.comments = comments
        self.src = src
        self.return_items = "rule"
        self.e = "e"

    # --- basic shapes
    def is_e(self, x, who):
        """e.self / e.other."""
        x = unparen(x)
        f = field_of(x)
        return bool(f) and is_name(f[0], self.e) and f[1] == who

    def is_message(self, x):
        x = unparen(x)
        f = field_of(x)
        return bool(f) and is_name(f[0], self.e) and f[1] == "message"

    def method_on(self, x, who):
        """e.<who>:Name(args) -> (Name, args) or None."""
        x = unparen(x)
        if x.kind == "Method" and self.is_e(x.obj, who):
            return x.name, x.args
        return None

    def call_named(self, x):
        """A call of `a.b(...)`: ("a.b", args) with module aliases resolved (P., plugin., items.)."""
        x = unparen(x)
        if x.kind != "Call":
            return None, None
        name = dotted(x.func)
        if not name:
            return None, None
        head, _, rest = name.partition(".")
        if head in self.perl:
            name = "P." + rest
        elif head in self.plugin:
            name = "plugin." + rest
        elif head in self.items_mod:
            name = "items." + rest
        return name, x.args

    def strip_pn(self, x):
        """P.n(x) -> (x, True); else (x, False)."""
        x = unparen(x)
        name, args = self.call_named(x)
        if name == "P.n" and len(args) == 1:
            return unparen(args[0]), True
        return x, False

    # --- text templates (3.6)
    def template(self, x):
        pieces = self.text_pieces(x)
        out, size = [], 0
        for kind, v in pieces:
            if kind == "text":
                ascii_text(v)
                out.append(v.replace("{", "{{").replace("}", "}}"))
                size += len(v)
            elif kind == "token":
                out.append("{" + v + "}")
                size += TOKEN_LEN[v]
            else:  # link
                silent, text, label = v
                esc = lambda s: s.replace("{", "{{").replace("}", "}}").replace("|", "||")
                if not text or len(text) > 64 or (label is not None and (not label or len(label) > 256)):
                    raise Refuse("saylink text or label length out of range")
                ascii_text(text, "saylink")
                if label is not None:
                    ascii_text(label, "saylink label")
                tag = "silent" if silent else "link"
                out.append("{%s:%s}" % (tag, esc(text)) if label is None else "{%s:%s|%s}" % (tag, esc(text), esc(label)))
                size += (2 * len(text) if label is None else len(text) + len(label)) + 64
        text = "".join(out)
        if not text:
            raise Refuse("empty reply")
        return text, size

    def text_pieces(self, x):
        x = unparen(x)
        if x.kind == "String":
            return [("text", x.value)]
        if x.kind == "Number" and isinstance(x.value, int):
            return [("text", str(x.value))]
        if x.kind == "Binop" and x.op == "..":
            return self.text_pieces(x.left) + self.text_pieces(x.right)
        name, args = self.call_named(x)
        if name == "P.s" and len(args) == 1:
            inner = unparen(args[0])
            if inner.kind != "Number":
                return self.text_pieces(inner)
        if name in ("eq.say_link", "quest.saylink"):
            return [("link", self.saylink(args))]
        if name == "string.format" and args:
            fmt = str_lit(args[0], "format")
            parts, rest, i = [], list(args[1:]), 0
            for m in re.finditer(r"%(.)", fmt):
                if m.group(1) == "%":
                    parts.append(("text", fmt[i:m.start()] + "%"))
                elif m.group(1) == "s":
                    if not rest:
                        raise Refuse("string.format has too few arguments")
                    parts.append(("text", fmt[i:m.start()]))
                    parts += self.text_pieces(rest.pop(0))
                else:
                    raise Refuse("string.format with %" + m.group(1))
                i = m.end()
            if rest:
                raise Refuse("string.format has too many arguments")
            parts.append(("text", fmt[i:]))
            return [p for p in parts if p != ("text", "")]
        for who in ("other", "self"):
            m = self.method_on(x, who)
            if m and not m[1] and (who, m[0]) in TEXT_TOKENS:
                return [("token", TEXT_TOKENS[(who, m[0])])]
        raise Refuse("reply text is not a literal or template")

    def saylink(self, args):
        if not 1 <= len(args) <= 3:
            raise Refuse("saylink arguments")
        text = str_lit(args[0], "saylink")
        silent = False
        if len(args) >= 2:
            a = unparen(args[1])
            if a.kind not in ("True", "False"):
                raise Refuse("saylink silent is not a literal")
            silent = a.kind == "True"
        label = str_lit(args[2], "saylink label") if len(args) == 3 else None
        if label == "":
            label = None
        return silent, text, label

    # --- keywords (3.3)
    def keywords(self, x):
        """A keyword test as a list of keywords, or None if x is not one."""
        x = unparen(x)
        if x.kind == "Binop" and x.op == "or":
            a, b = self.keywords(x.left), self.keywords(x.right)
            if a is None or b is None:
                if a is not None or b is not None:
                    raise Refuse("a keyword test joined by or with something else")
                return None
            return a + b
        if x.kind == "Binop" and x.op == "~=" and unparen(x.right).kind == "Nil":
            k = self.keywords(x.left)
            if k is not None:
                return k
            return None
        name, args = self.call_named(x)
        if name == "P.t" and len(args) == 1:
            k = self.keywords(args[0])
            if k is not None:
                return k
        if x.kind == "Method" and x.name == "findi" and self.is_message(x.obj):
            if len(x.args) != 1:
                raise Refuse("findi with more than one argument")
            kw = str_lit(x.args[0], "keyword")
            if not 1 <= len(kw) <= 255 or "\n" in kw or "\r" in kw or "\t" in kw:
                raise Refuse("keyword length or characters")
            match = "pattern" if any(c in PATTERN_CHARS for c in kw) else "contains"
            return [{"match": match, "text": kw}]
        if name == "P.m" and args and self.is_message(args[0]):
            if len(args) != 3 or str_lit(args[2], "regex flags") != "i":
                raise Refuse("P.m without exactly the flag i")
            rx = str_lit(args[1], "regex")
            if not 1 <= len(rx) <= 255 or any(c in rx for c in "\r\n\t"):
                raise Refuse("regex length or characters")
            return [{"match": "regex", "text": rx}]
        if self.is_message(x) or (x.kind in ("Method", "Call") and self.uses_message(x)):
            raise Refuse("keyword test not recognised")
        return None

    def uses_message(self, x):
        if self.is_message(x):
            return True
        for v in x.f.values():
            items = v if isinstance(v, list) else [v]
            for it in items:
                if isinstance(it, Node) and self.uses_message(it):
                    return True
        return False

    # --- conditions (3.4)
    def query(self, x):
        """A value a condition compares: (kind, fixed args, numeric) or None."""
        x, pn = self.strip_pn(x)
        name, args = self.call_named(x)
        if name == "quest.faction_level" and not args:
            return ("faction", {"form": "quest"}, True)
        if x.kind == "Name" and x.id in self.faction_locals:
            return ("faction", {"form": self.faction_locals[x.id]}, True)
        m = self.method_on(x, "other")
        if m:
            meth, margs = m
            if meth == "GetFaction" and len(margs) == 1 and self.is_e(margs[0], "self"):
                return ("faction", {"form": "client"}, True)
            simple = {"GetLevel": ("level", {}), "GetClass": ("class", {}), "GetRace": ("race", {"form": "race"}),
                      "GetBaseRace": ("race", {"form": "base"}), "GetDeity": ("deity", {})}
            if meth in simple and not margs:
                return (simple[meth][0], dict(simple[meth][1]), True)
            if meth == "GetClassName" and not margs:
                return ("class_name", {}, False)
            if meth == "GetBucket" and len(margs) == 1:
                return ("bucket", {"key": str_lit(margs[0], "bucket key", 255)}, pn)
        qg = self.qglobal_ref(x)
        if qg is not None:
            return ("qglobal", {"name": qg}, pn)
        return None

    def qglobal_ref(self, x):
        """QG["name"] / QG.name with QG the event's qglobals: the name, or None."""
        x = unparen(x)
        if x.kind != "Index":
            return None
        obj = unparen(x.obj)
        is_qg = (obj.kind == "Name" and obj.id in self.qglobals)
        if not is_qg:
            name, args = self.call_named(obj)
            is_qg = name == "P.qglobals" and len(args) == 1 and is_name(unparen(args[0]), self.e)
        if not is_qg:
            return None
        if x.key.kind != "String":
            raise Refuse("qglobal name is computed")
        return str_lit(x.key, "qglobal name", 64)

    def condition(self, x):
        """A condition dict, or None if x is not a recognised condition."""
        x = unparen(x)
        if x.kind == "Unop" and x.op == "not":
            c = self.condition(x.operand)
            if c is None:
                return None
            if isinstance(c, list):
                raise Refuse("not around a P.n equality (two conditions)")
            if c["kind"] == "qglobal" and c["op"] in ("set", "unset") and "not" not in c:
                c["op"] = "unset" if c["op"] == "set" else "set"
            elif c.get("not"):
                del c["not"]
            else:
                c["not"] = True
            return c
        if x.kind == "Binop" and x.op in OPS:
            left, right, op = x.left, x.right, OPS[x.op]
            lu, ru = unparen(left), unparen(right)
            lit_kinds = ("Number", "String", "Nil", "True", "False", "Unop")
            if lu.kind in lit_kinds and not (lu.kind == "Unop" and lu.op != "-"):
                if ru.kind not in lit_kinds:
                    left, right, op = right, left, FLIP[op]
            return self.comparison(left, op, right)
        # truthy calls
        m = self.method_on(x, "other")
        if m:
            meth, margs = m
            if meth == "IsTaskActive" and len(margs) == 1:
                return {"kind": "task_active", "task": int_lit(margs[0], 1, INT32_MAX, "task")}
            if meth == "IsTaskActivityActive" and len(margs) == 2:
                return {"kind": "task_activity", "task": int_lit(margs[0], 1, INT32_MAX, "task"),
                        "activity": int_lit(margs[1], 0, 65535, "activity")}
            if meth == "HasSpellScribed" and len(margs) == 1:
                return {"kind": "spell_scribed", "spell": int_lit(margs[0], 1, 45000, "spell")}
            if meth == "GetGM" and not margs:
                return {"kind": "gm", "value": True}
        name, args = self.call_named(x)
        if name == "P.t" and len(args) == 1:
            inner, iargs = self.call_named(args[0])
            if inner == "quest.istaskactivityactive" and len(iargs) == 2:
                return {"kind": "task_activity", "task": int_lit(iargs[0], 1, INT32_MAX, "task"),
                        "activity": int_lit(iargs[1], 0, 65535, "activity")}
            return None
        qg = self.qglobal_ref(x)
        if qg is not None:
            return {"kind": "qglobal", "name": qg, "op": "set"}  # a set qglobal is a string: always true
        return None

    def comparison(self, left, op, right):
        q = self.query(left)
        r = unparen(right)
        if q is None:
            return None
        kind, fixed, numeric = q
        if kind == "qglobal":
            if r.kind == "Nil":
                if op not in ("eq", "ne"):
                    raise Refuse("qglobal compared with nil by order")
                return {"kind": "qglobal", "name": fixed["name"], "op": "unset" if op == "eq" else "set"}
            if numeric:
                value = int_lit(r, -INT32_MAX - 1, INT32_MAX, "qglobal value")
                return self.numeric_text("qglobal", {"name": fixed["name"]}, op, value)
            else:
                if r.kind != "String" or op not in ("eq", "ne"):
                    raise Refuse("qglobal compared without P.n to a number or by order")
                value = str_lit(r, "qglobal value")
                if len(value) > 255:
                    raise Refuse("qglobal value too long")
            return {"kind": "qglobal", "name": fixed["name"], "op": op, "value": value}
        if kind == "bucket":
            if numeric:
                value = int_lit(r, -INT32_MAX - 1, INT32_MAX, "bucket value")
                return self.numeric_text("bucket", {"key": fixed["key"]}, op, value)
            else:
                if r.kind != "String" or op not in ("eq", "ne"):
                    raise Refuse("bucket compared without P.n to a number or by order")
                value = str_lit(r, "bucket value")
                if len(value) > 255:
                    raise Refuse("bucket value too long")
            return {"kind": "bucket", "key": fixed["key"], "op": op, "value": value}
        if kind == "class_name":
            name = str_lit(r, "class name")
            if op not in ("eq", "ne") or name not in CLASS_IDS:
                raise Refuse("class name comparison")
            return {"kind": "class", "op": op, "class": CLASS_IDS[name]}
        if r.kind in ("True", "False", "Nil", "String"):
            raise Refuse("%s compared with a non-number" % kind)
        if kind == "faction":
            v = int_lit(r, None, None, "faction level")
            # a bound outside 1-9 is the same as one inside it for every level (1..9) or no faction (0)
            if not 1 <= v <= 9:
                raise Refuse("faction level %d out of range" % v)
            return {"kind": "faction", "form": fixed["form"], "op": op, "level": v}
        if kind == "level":
            return {"kind": "level", "op": op, "value": int_lit(r, 1, 255, "level")}
        if kind == "class":
            if op not in ("eq", "ne"):
                raise Refuse("class compared by order")
            return {"kind": "class", "op": op, "class": int_lit(r, 1, 16, "class")}
        if kind == "race":
            return {"kind": "race", "form": fixed["form"], "op": op, "race": int_lit(r, 0, 65535, "race")}
        if kind == "deity":
            return {"kind": "deity", "op": op, "deity": int_lit(r, 0, 65535, "deity")}
        return None

    @staticmethod
    def numeric_text(kind, fixed, op, value):
        """P.n(text) compared with a number. The engine compares a qglobal's or bucket's eq and ne as text, so "1.0" or
        "01" would not equal 1 as they did through P.n; eq becomes ge and le (both numeric, so true only for the
        number), and ne (one of two numeric tests: an or) stays Lua. Returns a condition, or a list of them."""
        if op == "ne":
            raise Refuse("%s compared with P.n by ~= (the data compares ne as text)" % kind)
        if op == "eq":
            return [dict(fixed, kind=kind, op="ge", value=value), dict(fixed, kind=kind, op="le", value=value)]
        return dict(fixed, kind=kind, op=op, value=value)

    def and_terms(self, x):
        x = unparen(x)
        if x.kind == "Binop" and x.op == "and":
            return self.and_terms(x.left) + self.and_terms(x.right)
        return [x]

    # --- hand-ins (trade)
    def handin(self, x):
        """A hand-in test: (items {id: count}, money {coin: n}) or None."""
        x = unparen(x)
        name, args = self.call_named(x)
        if name == "P.t" and len(args) == 1:
            inner = self.handin(args[0])
            if inner is not None:
                return inner
            return None
        if name == "items.check_turn_in":
            if len(args) != 2 or not self.is_trade(args[0]) or unparen(args[1]).kind != "Table":
                raise Refuse("check_turn_in arguments")
            items, money = {}, {}
            for kind, key, value, _ in unparen(args[1]).fields:
                if kind != "named":
                    raise Refuse("check_turn_in table with a positional or computed key")
                if re.fullmatch(r"item[1-4]", key):
                    v = int_lit(value, 0, INT32_MAX, "hand-in item")
                    if v:
                        items[v] = items.get(v, 0) + 1
                elif key in COINS:
                    v = int_lit(value, 0, INT32_MAX, "hand-in money")
                    if v:
                        money[key] = v
                else:
                    raise Refuse("check_turn_in key %s" % key)
            return items, money
        if name == "plugin.check_handin":
            if not args or not self.is_itemcount(args[0]) or len(args) % 2 != 1:
                raise Refuse("check_handin arguments")
            items, money = {}, {}
            for i in range(1, len(args), 2):
                k, v = unparen(args[i]), args[i + 1]
                if k.kind == "String" and k.value in COINS:
                    money[k.value] = money.get(k.value, 0) + int_lit(v, 0, INT32_MAX, "hand-in money")
                else:
                    item = int_lit(k, 1, INT32_MAX, "hand-in item")
                    items[item] = items.get(item, 0) + int_lit(v, 1, 65535, "hand-in count")
            return items, money
        return None

    def is_trade(self, x):
        x = unparen(x)
        f = field_of(x)
        return bool(f) and is_name(f[0], self.e) and f[1] == "trade"

    def is_itemcount(self, x):
        name, args = self.call_named(x)
        return name == "P.itemcount" and len(args) == 1 and is_name(unparen(args[0]), self.e)

    # --- actions (3.5)
    def action(self, st):
        """A statement as a list of actions ([] for a statement that does nothing), or Refuse."""
        if st.kind == "Assign":
            # P.qglobals(e)["x"] = nil after quest.delglobal("x"): only the event's own copy
            if len(st.targets) == 1 and len(st.exprs) == 1 and unparen(st.exprs[0]).kind == "Nil":
                qg = self.qglobal_ref(st.targets[0])
                if qg is not None:
                    return [("clear", qg)]
            raise Refuse("assignment")
        if st.kind != "CallStat":
            raise Refuse("%s statement" % st.kind.lower())
        x = st.call
        m = self.method_on(x, "self")
        if m:
            meth, args = m
            if meth in ("Say", "Emote", "Shout") and len(args) == 1:
                return [self.say_action(meth.lower(), args[0])]
            if meth == "CastSpell" and len(args) == 2:
                tm = self.method_on(args[1], "other")
                if tm and tm[0] == "GetID" and not tm[1]:
                    return [{"kind": "spell", "form": "npc_cast", "spell": int_lit(args[0], 1, 45000, "spell")}]
            if meth == "ReturnHandinItems" and len(args) == 1 and self.is_e(args[0], "other"):
                return [("return", "always")]
            raise Refuse("e.self:%s" % meth)
        m = self.method_on(x, "other")
        if m:
            meth, args = m
            if meth == "Message" and len(args) == 2:
                a = self.say_action("message", args[1])
                a["color"] = self.color(args[0])
                return [a]
            if meth == "SummonItem" and 1 <= len(args) <= 2:
                a = {"kind": "item", "form": "client", "item": int_lit(args[0], 1, INT32_MAX, "item")}
                if len(args) == 2:
                    a["charges"] = int_lit(args[1], 0, 32767, "charges")
                return [a]
            if meth == "AddEXP" and len(args) == 1:
                return [{"kind": "exp", "amount": int_lit(args[0], 0, INT32_MAX, "exp")}]
            if meth in ("Ding", "SendSound") and not args:
                return [{"kind": "ding"}]
            if meth == "GiveCash" and len(args) <= 4:
                return [self.cash("client", args)]
            if meth == "Faction" and 2 <= len(args) <= 3:
                return [self.faction("client", args)]
            if meth == "QuestReward" and len(args) == 2 and self.is_e(args[0], "self"):
                return [self.quest_reward(args[1])]
            if meth == "SetBucket" and 2 <= len(args) <= 3:
                a = {"kind": "bucket_set", "key": str_lit(args[0], "bucket key", 255), "value": str_lit(args[1], "bucket value")}
                if len(a["value"]) > 4096:
                    raise Refuse("bucket value too long")
                if len(args) == 3:
                    a["expires"] = str_lit(args[2], "bucket expiry", 32)
                return [a]
            if meth == "DeleteBucket" and len(args) == 1:
                return [{"kind": "bucket_delete", "key": str_lit(args[0], "bucket key", 255)}]
            if meth == "AssignTask" and len(args) == 1:
                return [{"kind": "task_assign", "task": int_lit(args[0], 1, INT32_MAX, "task")}]
            if meth == "UpdateTaskActivity" and len(args) == 3:
                return [{"kind": "task_update", "task": int_lit(args[0], 1, INT32_MAX, "task"),
                         "activity": int_lit(args[1], 0, 65535, "activity"),
                         "count": int_lit(args[2], 1, INT32_MAX, "count")}]
            raise Refuse("e.other:%s" % meth)
        name, args = self.call_named(x)
        if name is None:
            raise Refuse("call not recognised")
        if name in ("quest.say", "quest.emote", "quest.me") and len(args) == 1:
            return [self.say_action({"quest.say": "quest_say", "quest.emote": "quest_emote", "quest.me": "me"}[name], args[0])]
        if name == "quest.summonitem" and 1 <= len(args) <= 2:
            inner, iargs = self.call_named(self.strip_pn(args[0])[0])
            if inner in ("quest.ChooseRandom", "eq.ChooseRandom") and len(args) == 1:
                if not 2 <= len(iargs) <= 32:
                    raise Refuse("ChooseRandom with fewer than 2 or more than 32 items")
                return [{"kind": "item_random", "items": [int_lit(a, 1, INT32_MAX, "item") for a in iargs]}]
            a = {"kind": "item", "form": "quest", "item": int_lit(args[0], 1, INT32_MAX, "item")}
            if len(args) == 2:
                a["charges"] = int_lit(args[1], 0, 32767, "charges")
            return [a]
        if name == "quest.exp" and len(args) == 1:
            return [{"kind": "exp", "amount": int_lit(args[0], 0, INT32_MAX, "exp")}]
        if name == "quest.ding" and not args:
            return [{"kind": "ding"}]
        if name == "quest.givecash" and 1 <= len(args) <= 4:
            return [self.cash("quest", args)]
        if name == "quest.faction" and 2 <= len(args) <= 3:
            return [self.faction("quest", args)]
        if name == "quest.selfcast" and len(args) == 1:
            return [{"kind": "spell", "form": "selfcast", "spell": int_lit(args[0], 1, 45000, "spell")}]
        if name == "quest.setglobal" and len(args) == 4:
            return [{"kind": "qglobal_set", "form": "set", "name": str_lit(args[0], "qglobal name", 64),
                     "value": self.qvalue(args[1]), "options": int_lit(args[2], 0, 7, "options"),
                     "duration": str_lit(args[3], "duration", 16)}]
        if name == "quest.targlobal" and len(args) == 6:
            return [{"kind": "qglobal_set", "form": "tar", "name": str_lit(args[0], "qglobal name", 64),
                     "value": self.qvalue(args[1]), "duration": str_lit(args[2], "duration", 16),
                     "npc": self.target(args[3], "self", "GetNPCTypeID", INT32_MAX),
                     "char": self.target(args[4], "other", "CharacterID", INT32_MAX),
                     "zone": self.target(args[5], None, "eq.get_zone_id", 65535)}]
        if name == "quest.delglobal" and len(args) == 1:
            return [{"kind": "qglobal_delete", "name": str_lit(args[0], "qglobal name", 64)}]
        if name in ("eq.signal", "quest.signalwith") and 2 <= len(args) <= 3:
            a = {"kind": "signal", "npc_type": int_lit(args[0], 1, INT32_MAX, "npc type"),
                 "signal": int_lit(args[1], 0, INT32_MAX, "signal")}
            if len(args) == 3:
                a["delay"] = int_lit(args[2], 0, INT32_MAX, "delay")
            return [a]
        if name in ("eq.depop", "quest.depop") and not args:
            return [{"kind": "depop", "form": "now"}]
        if name in ("eq.depop_with_timer", "quest.depop_withtimer") and not args:
            return [{"kind": "depop", "form": "timer"}]
        if name in ("eq.spawn2", "quest.spawn2", "eq.unique_spawn") and len(args) == 7:
            if int_lit(args[2], None, None, "spawn's unused argument") != 0:
                raise Refuse("spawn with a non-zero unused argument")
            return [{"kind": "spawn", "form": "unique" if name == "eq.unique_spawn" else "spawn2",
                     "npc_type": int_lit(args[0], 1, INT32_MAX, "npc type"), "grid": int_lit(args[1], 0, INT32_MAX, "grid"),
                     "x": num_lit(args[3], -1000000, 1000000, "x"), "y": num_lit(args[4], -1000000, 1000000, "y"),
                     "z": num_lit(args[5], -1000000, 1000000, "z"), "heading": num_lit(args[6], 0, 512, "heading")}]
        if name == "eq.set_timer" and len(args) == 2:
            ms = int_lit(args[1], 1, INT32_MAX, "timer")
            return [{"kind": "timer", "name": self.timer_name(args[0]), "seconds": ms / 1000 if ms % 1000 else ms // 1000}]
        if name == "quest.settimer" and len(args) == 2:
            return [{"kind": "timer", "name": self.timer_name(args[0]), "seconds": int_lit(args[1], 1, 2147483, "timer")}]
        if name in ("items.return_items",) and len(args) == 3 and self.is_e(args[0], "self") and \
                self.is_e(args[1], "other") and self.is_trade(args[2]):
            return [("return", "always")]
        if name == "plugin.return_items" and len(args) == 1 and self.is_itemcount(args[0]):
            return [("return", "rule")]
        if name == "plugin.returnUnusedItems" and not args:
            return [("return", "rule")]
        if name == "plugin.try_tome_handins":
            raise Refuse("plugin.try_tome_handins (kept as Lua: a trade rule cannot run on every trade)")
        raise Refuse("%s" % name)

    def say_action(self, form, x):
        text, size = self.template(x)
        limit = 4095 if form == "message" else 999
        if size > limit:
            raise Refuse("reply longer than %d bytes" % limit)
        return {"kind": "say", "form": form, "text": text}

    def color(self, x):
        x = unparen(x)
        d = dotted(x)
        if d and d.startswith("MT."):
            v = message_types().get(d[3:])
            if v is None:
                raise Refuse("unknown message type %s" % d)
            return v
        return int_lit(x, 0, 65535, "color")

    # the binding takes text for these (luabind passes no number as a std::string)
    def timer_name(self, x):
        return str_lit(x, "timer name", 64)

    def qvalue(self, x):
        v = str_lit(x, "qglobal value")
        if len(v) > 255:
            raise Refuse("qglobal value too long")
        return v

    def target(self, x, who, method, hi):
        x = unparen(x)
        if who:
            m = self.method_on(x, who)
            if m and m[0] == method and not m[1]:
                return "self"
        else:
            name, args = self.call_named(x)
            if name == method and not args:
                return "self"
        return int_lit(x, 0, hi, "targlobal target")

    def cash(self, form, args):
        coins = ["copper", "silver", "gold", "platinum"]
        values, randoms = {}, {}
        for i, c in enumerate(coins):
            if i >= len(args):
                values[c] = 0
                continue
            a = unparen(args[i])
            name, rargs = self.call_named(a)
            if name == "math.random":
                if len(rargs) != 1:
                    raise Refuse("math.random with other than one argument")
                randoms[c] = int_lit(rargs[0], 1, 1000000, "random money")
            else:
                values[c] = int_lit(a, 0, INT32_MAX, "money")
        if randoms:
            if any(values.get(c, 0) for c in coins):
                raise Refuse("random money mixed with a fixed amount")
            a = {"kind": "cash_random", "form": form}
            for c in coins:
                a[c] = randoms.get(c, 0)
            return a
        a = {"kind": "cash", "form": form}
        a.update(values)
        return a

    def faction(self, form, args):
        a = {"kind": "faction", "form": form, "faction": int_lit(args[0], 1, INT32_MAX, "faction"),
             "value": int_lit(args[1], -2000, 2000, "faction value"), "temp": 0}
        if len(args) == 3:
            a["temp"] = int_lit(args[2], 0, 2, "faction temp")
        return a

    def quest_reward(self, x):
        x = unparen(x)
        if x.kind != "Table":
            raise Refuse("QuestReward without a table")
        a = {"kind": "quest_reward"}
        for kind, key, value, _ in x.fields:
            if kind != "named":
                raise Refuse("QuestReward table key")
            if key in ("copper", "silver", "gold", "platinum", "exp"):
                a[key] = int_lit(value, 0, INT32_MAX, key)
            elif key == "itemid":
                a["item"] = int_lit(value, 1, INT32_MAX, "item")
            else:
                raise Refuse("QuestReward key %s" % key)
        return a

    # --- locals at the start of a handler
    def handler_local(self, st):
        """`local x = require("items")`, `local qglobals = eq.get_qglobals(e.self, e.other)` / P.qglobals(e),
        `local fac = e.other:GetFaction(e.self)` / quest.faction_level(): True when recognised."""
        if st.kind != "Local" or len(st.names) != 1 or len(st.exprs) != 1 or st.attribs[0] is not None:
            return False
        n, x = st.names[0], unparen(st.exprs[0])
        name, args = self.call_named(x)
        if name == "require" and len(args) == 1 and unparen(args[0]).kind == "String":
            mod = unparen(args[0]).value
            {"items": self.items_mod, "hs_perl": self.perl, "plugin": self.plugin}.get(mod, set()).add(n)
            return mod in ("items", "hs_perl", "plugin")
        if name == "eq.get_qglobals" and len(args) == 2 and self.is_e(args[0], "self") and self.is_e(args[1], "other"):
            self.qglobals.add(n)
            return True
        if name == "P.qglobals" and len(args) == 1 and is_name(unparen(args[0]), self.e):
            self.qglobals.add(n)
            return True
        x2, _ = self.strip_pn(x)
        try:
            q = self.query(x2) if x2.kind != "Name" else None
        except Refuse:
            q = None
        if q and q[0] == "faction":
            self.faction_locals[n] = q[1]["form"]
            return True
        return False

    # --- rules
    def convert(self, func):
        if len(func.params) < 1 or func.vararg:
            raise Refuse("handler parameters")
        self.e = func.params[0]
        body = list(func.body)
        while body and self.handler_local(body[0]):
            body.pop(0)
        for st in body:
            if st.kind == "Local":
                raise Refuse("local variable")
        # the trade's last statement may give back the items
        if self.event == "trade":
            while body and body[-1].kind == "CallStat":
                try:
                    acts = self.action(body[-1])
                except Refuse:
                    break
                if len(acts) == 1 and isinstance(acts[0], tuple) and acts[0][0] == "return":
                    self.return_items = acts[0][1]
                    body.pop()
                else:
                    break
        rules = self.block(body, None, [], last=True)
        for r in rules:
            for a in r["actions"]:
                if isinstance(a, tuple):
                    raise Refuse("hand-in items given back inside a rule" if a[0] == "return" else "unexpected statement")
        if not rules:
            raise Refuse("only gives the items back (no hand-in rule)" if self.event == "trade" else "no rules")
        self.check_read_once(rules)
        return rules

    def new_rule(self, kw, conds, actions, stop, span, items=None, money=None, when="before"):
        r = {"keywords": kw or [], "conditions": [dict(c) for c in conds], "actions": actions, "stop": stop,
             "span": span}
        if self.event == "trade":
            r["items"] = [{"item": k, "count": v} for k, v in sorted((items or {}).items())]
            m = dict.fromkeys(COINS, 0)
            m.update(money or {})
            r["money"] = m
            r["when"] = when
        return r

    def flush(self, actions, kw, conds, span):
        acts, cleared = [], []
        for a in actions:
            if isinstance(a, tuple) and a[0] == "clear":
                if not any(x.get("kind") == "qglobal_delete" and x.get("name") == a[1] for x in acts if isinstance(x, dict)):
                    raise Refuse("a qglobal copy cleared without delglobal")
                cleared.append(a[1])
                continue
            acts.append(a)
        if self.event == "trade":
            raise Refuse("an action outside a hand-in test")
        if len(acts) > 64:
            raise Refuse("more than 64 actions in a rule")
        r = self.new_rule(kw, conds, acts, False, span)
        r["cleared"] = cleared
        return r

    def block(self, stmts, kw, conds, last):
        """Rules equivalent to running stmts once kw and conds hold. last: nothing runs after this block."""
        rules, pending, pspan = [], [], None
        producing = [i for i, st in enumerate(stmts) if not self.is_noop(st)]
        last_index = producing[-1] if producing else -1
        for i, st in enumerate(stmts):
            if st.kind == "If":
                if pending:
                    rules.append(self.flush(pending, kw, conds, pspan))
                    pending, pspan = [], None
                rules += self.if_rules(st, kw, conds, last and i >= last_index)
            else:
                acts = self.action(st)
                pending += acts
                if acts:
                    pspan = (pspan[0] if pspan else st.start, st.end)
        if pending:
            rules.append(self.flush(pending, kw, conds, pspan))
        return rules

    def is_noop(self, st):
        return st.kind == "Assign" and len(st.exprs) == 1 and unparen(st.exprs[0]).kind == "Nil"

    def test_parts(self, test):
        """An if test as (keywords or None, conditions before, hand-ins [(items, money)], conditions after, alternatives)."""
        x = unparen(test)
        # hand-ins joined by or: alternatives, each a whole test of its own
        if self.event == "trade" and x.kind == "Binop" and x.op == "or":
            alts = self.or_terms(x)
            if all(self.handin(a) is not None for a in alts):
                return None, [], [], [], [self.handin(a) for a in alts]
            raise Refuse("or in a trade test")
        kw, before, handins, after = None, [], [], []
        for t in self.and_terms(x):
            k = self.keywords(t)
            if k is not None:
                if self.event != "say":
                    raise Refuse("keyword test in trade")
                if kw is not None:
                    raise Refuse("two keyword tests joined by and")
                kw = k
                continue
            if self.event == "trade":
                h = self.handin(t)
                if h is not None:
                    if after:
                        raise Refuse("conditions mixed between hand-ins")
                    handins.append(h)
                    continue
            c = self.condition(t)
            if c is None:
                raise Refuse(self.why_not(t))
            (after if handins else before).extend(c if isinstance(c, list) else [c])
        return kw, before, handins, after, None

    KNOWN_GLOBALS = {"quest", "eq", "math", "string", "table", "tostring", "tonumber", "type", "require", "P",
                     "plugin", "MT", "Class", "Race", "Skill", "Slot", "Zones", "Faction"}

    def why_not(self, x):
        """The report's reason for a test the converter does not recognise."""
        names = []

        def walk(n, top=True):
            if n.kind == "Name" and n.id != self.e and n.id not in self.KNOWN_GLOBALS and n.id not in self.perl \
                    and n.id not in self.plugin and n.id not in self.items_mod and n.id not in self.qglobals \
                    and n.id not in self.faction_locals:
                names.append(n.id)
            for v in n.f.values():
                for it in (v if isinstance(v, list) else [v]):
                    if isinstance(it, Node):
                        walk(it)
                    elif isinstance(it, tuple):
                        for y in it:
                            if isinstance(y, Node):
                                walk(y)
        walk(unparen(x))
        if names:
            return "test reads the global %s" % names[0]
        x = unparen(x)
        if x.kind == "Binop" and x.op == "or":
            return "conditions joined by or"
        if x.kind == "Method":
            return "test calls %s" % x.name
        name, _ = self.call_named(x)
        if name:
            return "test calls %s" % name
        if x.kind == "Binop" and x.op in OPS:
            for side in (x.left, x.right):
                side = self.strip_pn(side)[0]
                if side.kind == "Method":
                    return "test compares %s" % side.name
                n, _ = self.call_named(side)
                if n:
                    return "test compares %s" % n
        return "test not recognised"

    def or_terms(self, x):
        x = unparen(x)
        if x.kind == "Binop" and x.op == "or":
            return self.or_terms(x.left) + self.or_terms(x.right)
        return [x]

    def branch_span(self, st, i):
        """[start, end) of branch i of an if (its test to the next branch)."""
        test, body = st.branches[i]
        start = test.start if i else st.start
        if i + 1 < len(st.branches):
            end = st.branches[i + 1][0].start
        elif st.orelse is not None:
            end = st.orelse[0].start if st.orelse else st.end
        else:
            end = st.end
        return start, end

    def if_rules(self, st, kw, conds, last):
        multi = len(st.branches) > 1 or st.orelse is not None
        if multi and not last:
            raise Refuse("an if/elseif chain followed by more statements")
        # the last if of an event is a chain: stopping after it is the same as not stopping
        chain = last
        branches = [(t, b, self.branch_span(st, i)) for i, (t, b) in enumerate(st.branches)]
        if st.orelse is not None:
            branches.append((None, st.orelse, ((st.orelse[0].start if st.orelse else st.end), st.end)))
        out = []
        for bi, (test, body, span) in enumerate(branches):
            final = bi == len(branches) - 1
            if test is None:
                if self.event == "trade":
                    raise Refuse("else branch in trade")
                bkw, bconds, handins, alts, when = kw, list(conds), [], None, "before"
            else:
                tkw, before, handins, after, alts = self.test_parts(test)
                if tkw is not None and kw is not None:
                    raise Refuse("keyword test inside a keyword test")
                if before and after:
                    raise Refuse("conditions on both sides of the hand-in")
                if after and conds:
                    raise Refuse("a condition after the hand-in inside a gate")
                bkw = tkw if tkw is not None else kw
                bconds = list(conds) + before + after
                when = "after" if after else "before"
            if self.event == "trade":
                if handins or alts:
                    rules = self.trade_branch(body, bconds, handins, alts, when, chain, span)
                else:
                    # a gate around hand-ins: its conditions are copied onto each hand-in rule inside it; a chain of
                    # gates would need a rule that stops without a hand-in
                    if multi:
                        raise Refuse("a chain of conditions around hand-ins")
                    rules = self.block(body, None, bconds, last)
                    self.check_copied(rules, bconds)
            else:
                rules = self.block(body, bkw, bconds, last)
                if chain:
                    if rules and rules[-1]["keywords"] == (bkw or []) and rules[-1]["conditions"] == bconds:
                        rules[-1]["stop"] = True
                    elif not final:
                        # the branch was taken: end the chain even when no rule of it fired (the final branch has
                        # nothing after it to stop)
                        rules.append(self.new_rule(bkw, bconds, [], True, span))
                self.check_copied(rules, bconds)
            for r in rules:
                if r["span"] is None:
                    r["span"] = span
            if rules:
                a, b = rules[0]["span"]
                rules[0]["span"] = (min(a, span[0]), max(b, span[1]))
            out += rules
        return out

    def trade_branch(self, body, conds, handins, alts, when, chain, span):
        acts, cleared = [], []
        for st in body:
            if st.kind == "If":
                raise Refuse("an if inside a hand-in branch")
            for a in self.action(st):
                if isinstance(a, tuple):
                    if a[0] == "clear" and any(isinstance(x, dict) and x.get("kind") == "qglobal_delete" and x.get("name") == a[1] for x in acts):
                        cleared.append(a[1])
                        continue
                    raise Refuse("hand-in items given back inside a rule" if a[0] == "return" else "a qglobal copy cleared without delglobal")
                acts.append(a)
        if len(acts) > 64:
            raise Refuse("more than 64 actions in a rule")
        if alts and not chain:
            raise Refuse("hand-ins joined by or, followed by more statements")
        if len(handins) > 1:
            # NPC::CheckHandin uses up a hand-in's items when it matches, even if a later one joined by and fails: a
            # rule (all or nothing) would give them back
            raise Refuse("hand-ins joined by and (a partial hand-in uses up the first one's items)")
        groups = alts if alts else handins
        rules = []
        for items, money in groups:
            if not items and not money:
                raise Refuse("a hand-in of nothing")
            if len(items) > 4:
                raise Refuse("more than 4 hand-in items")
            r = self.new_rule(None, conds, [dict(a) for a in acts], chain, span, items, money, when)
            r["cleared"] = list(cleared)
            rules.append(r)
        return rules

    def check_read_once(self, rules):
        """State the Lua read once per event, which the data reads again for each rule: refuse when a rule that does
        not stop changes it and a later rule tests it.
        - `qglobals.x = nil` after delglobal: the Lua's later tests see x unset; the engine's qglobals (read once per
          event, as P.qglobals) still hold it.
        - `local fac = e.other:GetFaction(e.self)`: the Lua's later tests see the faction from the start of the event;
          the data's faction conditions read it again, after a rule's faction action."""
        cleared, faction_changed = set(), False
        for r in rules:
            for c in r["conditions"]:
                if c["kind"] == "qglobal" and c["name"] in cleared:
                    raise Refuse("a qglobal tested after an earlier rule cleared the event's copy")
                if c["kind"] == "faction" and faction_changed and self.faction_locals:
                    raise Refuse("a faction local tested after an earlier rule changed the faction")
            if r["stop"]:
                continue
            cleared.update(r.get("cleared", ()))
            if any(isinstance(a, dict) and "faction" in MUTATES.get(a["kind"], ()) for a in r["actions"]):
                faction_changed = True

    def check_copied(self, rules, conds):
        """Conditions copied from one Lua test onto several rules are tested again for each: refuse when an earlier
        rule's action can change what they read."""
        kinds = {c["kind"] for c in conds}
        changed = set()
        for r in rules:
            if kinds & changed and any(c["kind"] in changed for c in r["conditions"]):
                raise Refuse("a condition tested again after an action that changes it")
            for a in r["actions"]:
                if isinstance(a, dict):
                    changed |= MUTATES.get(a["kind"], set())


# ---------------------------------------------------------------------------------------------------------------------
# one script

class Result:
    def __init__(self, script):
        self.script = script
        self.name = script[:-4] if script.endswith(".lua") else script
        self.status = None       # "data", "data+lua" (say and trade data, other Lua kept), "partial", "none", "skipped"
        self.reasons = {}        # event -> reason the handler stays Lua
        self.skip = None         # why the script was not looked at
        self.events = []         # say / trade handlers present
        self.converted = []      # events converted
        self.doc = None
        self.json = None
        self.script_text = None  # the rewritten script
        self.other_lua = False   # the script keeps other code (other handlers, top-level code)


MODULES = {"items", "hs_perl", "plugin"}


def module_aliases(stmts):
    out = {}
    for st in stmts:
        if st.kind == "Local" and len(st.names) == 1 and len(st.exprs) == 1:
            x = unparen(st.exprs[0])
            if x.kind == "Call" and is_name(x.func, "require") and len(x.args) == 1 and unparen(x.args[0]).kind == "String":
                mod = unparen(x.args[0]).value
                if mod in MODULES:
                    out[st.names[0]] = mod
    return out


def find_handlers(stmts):
    """{event: Handler} for say and trade, plus whether the script has other code. Refuses scripts that define a
    handler twice or assign event_ globals."""
    found = {}
    npc_calls = []
    for st in stmts:
        if st.kind == "FunctionStat":
            parts, method = st.name
            if method is None and len(parts) == 1 and parts[0] in ("event_say", "event_trade"):
                ev = parts[0][6:]
                if ev in found:
                    raise Refuse("%s defined twice" % ev)
                found[ev] = Handler(ev, st.func, "function", stat=st)
        elif st.kind == "Assign":
            for t in st.targets:
                if t.kind == "Name" and t.id.startswith("event_"):
                    raise Refuse("an event_ global assigned")
        elif st.kind == "CallStat":
            x = st.call
            if x.kind == "Call" and dotted(x.func) in ("quest.npc",):
                npc_calls.append(st)
            elif x.kind == "Call" and dotted(x.func) == "quest.data":
                raise Refuse("already uses quest data")
    if len(npc_calls) > 1:
        raise Refuse("quest.npc called more than once")
    for st in npc_calls:
        x = st.call
        if len(x.args) != 2:
            raise Refuse("quest.npc arguments")
        tbl = handlers_table(x.args[1])
        if tbl is None:
            raise Refuse("quest.npc handlers are not a table")
        for idx, fld in enumerate(tbl.fields):
            kind, key, value, _ = fld
            if kind != "named":
                raise Refuse("quest.npc handler table key")
            if key in ("say", "trade"):
                if unparen(value).kind != "Function":
                    raise Refuse("%s handler is not a function literal" % key)
                if key in found:
                    raise Refuse("%s defined twice" % key)
                found[key] = Handler(key, unparen(value), "table", field=(idx, fld, tbl), call=st)
    return found


def handlers_table(x):
    x = unparen(x)
    if x.kind == "Table":
        return x
    if x.kind == "Call" and dotted(x.func) and dotted(x.func).endswith(".handlers"):
        args = x.args
        if len(args) == 2 and unparen(args[0]).kind == "String" and unparen(args[0]).value == "npc":
            args = args[1:]
        if len(args) == 1 and unparen(args[0]).kind == "Table":
            return unparen(args[0])
    return None


def comment_text(c):
    text = c[2].strip()
    return re.sub(r"\s+", " ", text)


def line_end(src, i):
    j = src.find("\n", i)
    return len(src) if j < 0 else j


def attach_notes(conv_rules, comments, src, span):
    """Comments inside a converted handler: each rule's own as its note (one line, at most 255 characters), the rest
    as notes of the quest."""
    loose = []
    used = set()
    ext = []
    for r in conv_rules:
        a, b = r["span"] if r["span"] else (None, None)
        if b is not None:
            # a comment after the rule's last statement, on its line
            le = line_end(src, b)
            if src[b:le].strip().lstrip(";,").strip().startswith("--"):
                b = le
        ext.append((a, b))
    for ci, c in enumerate(comments):
        if not (span[0] <= c[0] < span[1]):
            continue
        text = comment_text(c)
        if not text:
            continue
        for r, (a, b) in zip(conv_rules, ext):
            if a is not None and a <= c[0] < b:
                notes = r.setdefault("_notes", [])
                if text not in notes:
                    notes.append(text)
                used.add(ci)
                break
        else:
            loose.append(text)
    for r in conv_rules:
        notes = r.pop("_notes", [])
        note = "; ".join(notes)
        if len(note) > 255:
            loose.append(note)
            note = ""
        r["note"] = note
    return loose


def to_doc_rule(r, event):
    out = {"stop": r["stop"], "conditions": r["conditions"], "actions": r["actions"], "note": r.get("note", "")}
    if event == "say":
        out["keywords"] = r["keywords"]
    else:
        out["items"] = r["items"]
        out["money"] = r["money"]
        out["when"] = r["when"]
    return out


def convert_script(root, script, src=None):
    res = Result(script)
    if src is None:
        with open(os.path.join(root, script), encoding="latin-1") as f:
            src = f.read()
    if script_package(script) != "npc":
        res.status, res.skip = "skipped", "not an NPC script"
        return res
    if not valid_name(res.name):
        res.status, res.skip = "skipped", "path is not a quest data name"
        return res
    try:
        stmts, comments = luaparse.parse(src)
    except luaparse.LuaSyntaxError as e:
        res.status, res.skip = "skipped", "does not parse: %s" % e
        return res
    try:
        handlers = find_handlers(stmts)
    except Refuse as e:
        res.status, res.skip = "skipped", str(e)
        return res
    res.events = sorted(handlers)
    if not handlers:
        res.status, res.skip = "skipped", "no say or trade handler"
        return res
    aliases = module_aliases(stmts)
    rules = {"say": [], "trade": []}
    return_items = "rule"
    notes = []
    for ev in ("say", "trade"):
        h = handlers.get(ev)
        if not h:
            continue
        conv = Conv(ev, aliases, comments, src)
        try:
            rs = conv.convert(h.func)
            if len(rs) > 256:
                raise Refuse("more than 256 rules")
            for r in rs:
                if ev == "say" and len(r["keywords"]) > 32:
                    raise Refuse("more than 32 keywords in a rule")
                if len(r["conditions"]) > 16:
                    raise Refuse("more than 16 conditions in a rule")
        except Refuse as e:
            res.reasons[ev] = str(e)
            continue
        notes += attach_notes(rs, comments, src, (h.func.start, h.func.end))
        rules[ev] = [to_doc_rule(r, ev) for r in rs]
        res.converted.append(ev)
        if ev == "trade":
            return_items = conv.return_items
    if not res.converted:
        res.status = "none"
        return res
    res.doc = {"format": 1, "name": res.name, "title": "", "return_items": return_items, "enabled": True,
               "notes": "\n".join(notes), "say": rules["say"], "trade": rules["trade"]}
    res.script_text, res.other_lua = rewrite(src, stmts, comments, handlers, res)
    if not res.other_lua:
        # the script becomes the stub: its comments outside the handlers are kept as the quest's notes
        spans = [(handlers[ev].func.start, handlers[ev].func.end) for ev in res.converted]
        outside = [comment_text(c) for c in comments if not any(a <= c[0] < b for a, b in spans)]
        res.doc["notes"] = "\n".join([t for t in outside if t] + ([res.doc["notes"]] if res.doc["notes"] else []))
    if len(res.doc["notes"].encode("utf-8")) > 65535:
        res.doc["notes"] = res.doc["notes"].encode("utf-8")[:65535].decode("utf-8", "ignore")
    res.json = canonical(res.doc)
    if len(res.converted) < len(handlers):
        res.status = "partial"
    else:
        res.status = "data+lua" if res.other_lua else "data"
    return res


def npc_stem(target):
    """The attach stem of quest.npc({zone = "Z", file = "F"}) (or name = "N"), as ScriptStore::AttachStem gives it
    for these simple headers; None for any other header (id, version, positional, computed)."""
    t = unparen(target)
    if t.kind != "Table":
        return None
    fields = {}
    for kind, key, value, _ in t.fields:
        if kind != "named" or unparen(value).kind != "String":
            return None
        fields[key] = unparen(value).value
    if set(fields) - {"zone", "file", "name"} or "zone" not in fields:
        return None
    leaf = fields["name"].replace(" ", "_") if "name" in fields else fields.get("file")
    if not leaf or "/" in leaf or "\\" in leaf or leaf.startswith(".") or "/" in fields["zone"] or fields["zone"].startswith("."):
        return None
    return fields["zone"] + "/" + leaf


def stub(name):
    return '-- say and trade are quest data %s (quest_data/%s.json)\nquest.data("%s")\n' % (name, name, name)


def cut(src, start, end):
    """Extend [start, end) of a statement to whole lines when it stands alone on them."""
    ls = src.rfind("\n", 0, start) + 1
    if src[ls:start].strip() == "":
        start = ls
    le = line_end(src, end)
    if src[end:le].strip() == "" or src[end:le].strip() in (";", ","):
        end = min(le + 1, len(src))
    return start, end


def rewrite(src, stmts, comments, handlers, res):
    """The script with the converted handlers removed and quest.data added: (text, keeps other Lua code)."""
    name = res.name
    call = 'quest.data("%s")\n' % name
    edits = []  # (start, end, replacement)
    converted = [handlers[e] for e in res.converted]
    styles = {h.style for h in converted}
    if "function" in styles:
        fs = [h for h in converted if h.style == "function"]
        fs.sort(key=lambda h: h.stat.start)
        for i, h in enumerate(fs):
            s, e = cut(src, h.stat.start, h.stat.end)
            edits.append((s, e, call if i == 0 and "table" not in styles else ""))
    if "table" in styles:
        th = [h for h in converted if h.style == "table"]
        npc_call = th[0].call
        tbl = th[0].field[2]
        idxs = {h.field[0] for h in th}
        for idx, fld in enumerate(tbl.fields):
            if idx in idxs:
                value = fld[2]
                s, e = fld[3], value.end
                # the separator after the field
                j = e
                while j < len(src) and src[j] in " \t":
                    j += 1
                if j < len(src) and src[j] in ",;":
                    e = j + 1
                s, e = cut(src, s, e)
                edits.append((s, e, ""))
        ls = src.rfind("\n", 0, npc_call.start) + 1
        edits.append((ls, ls, call))
    # what is left: other handlers or top-level code
    removed = {id(h.stat) for h in converted if h.style == "function"}
    if "table" in styles:
        # quest.npc left with no handlers, naming the NPC its path names: the stub attaches the same way
        th = [h for h in converted if h.style == "table"]
        tbl = th[0].field[2]
        if len(tbl.fields) == len(th) and npc_stem(th[0].call.call.args[0]) == name:
            removed.add(id(th[0].call))
    other = False
    for st in stmts:
        if id(st) in removed:
            continue
        if st.kind == "Local" and all(unparen(x).kind == "Call" and is_name(unparen(x).func, "require") for x in st.exprs):
            continue
        other = True
    if not other:
        return stub(name), False
    out = src
    for s, e, rep in sorted(edits, key=lambda t: t[0], reverse=True):
        out = out[:s] + rep + out[e:]
    return out, True


# ---------------------------------------------------------------------------------------------------------------------
# report and write

def load_qtest():
    import importlib.util
    spec = importlib.util.spec_from_file_location("qtest", os.path.join(RUNNER, "qtest.py"))
    q = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(q)
    return q


def summarize(results, out=sys.stdout, verbose=False, as_json=False):
    total = len(results)
    looked = [r for r in results if r.status != "skipped"]
    say = sum(1 for r in looked if "say" in r.events)
    trade = sum(1 for r in looked if "trade" in r.events)
    say_ok = sum(1 for r in looked if "say" in r.converted)
    trade_ok = sum(1 for r in looked if "trade" in r.converted)
    data = [r for r in looked if r.status == "data"]
    talk_data = [r for r in looked if r.status == "data+lua"]
    partial = [r for r in looked if r.status == "partial"]
    none = [r for r in looked if r.status == "none"]
    reasons, skips = {}, {}
    for r in results:
        if r.skip:
            key = r.skip.split(":")[0]
            skips[key] = skips.get(key, 0) + 1
        for ev, why in r.reasons.items():
            k = "%s: %s" % (ev, why)
            reasons[k] = reasons.get(k, 0) + 1
    if as_json:
        json.dump({
            "scripts": total, "with_say_or_trade": len(looked), "entirely_data": len(data),
            "say_and_trade_data_other_lua": len(talk_data), "partly_data": len(partial), "no_data": len(none),
            "say_handlers": say, "say_converted": say_ok, "trade_handlers": trade, "trade_converted": trade_ok,
            "reasons": reasons, "skipped": skips,
            "scripts_by_status": {r.script: {"status": r.status, "converted": r.converted, "reasons": r.reasons,
                                             "skip": r.skip} for r in results} if verbose else None,
        }, out, indent=1, sort_keys=True)
        out.write("\n")
        return

    def pct(a, b):
        return "%5.1f%%" % (100.0 * a / b) if b else "    -"

    p = lambda *a: print(*a, file=out)
    p("scripts: %d; NPC scripts with say or trade: %d" % (total, len(looked)))
    p("  entirely data:                          %6d  %s" % (len(data), pct(len(data), len(looked))))
    p("  say and trade data, other Lua kept:     %6d  %s" % (len(talk_data), pct(len(talk_data), len(looked))))
    p("  say or trade data, the other kept Lua:  %6d  %s" % (len(partial), pct(len(partial), len(looked))))
    p("  nothing converts:                       %6d  %s" % (len(none), pct(len(none), len(looked))))
    p("handlers: say %d of %d convert (%s), trade %d of %d (%s)" % (
        say_ok, say, pct(say_ok, say).strip(), trade_ok, trade, pct(trade_ok, trade).strip()))
    p("why handlers stay Lua:")
    for k, n in sorted(reasons.items(), key=lambda kv: (-kv[1], kv[0]))[:40]:
        p("  %6d  %s" % (n, k))
    if len(reasons) > 40:
        p("  ... %d more reasons (--json lists them all)" % (len(reasons) - 40))
    p("scripts not looked at:")
    for k, n in sorted(skips.items(), key=lambda kv: (-kv[1], kv[0])):
        p("  %6d  %s" % (n, k))
    if verbose:
        for r in results:
            if r.status == "skipped":
                continue
            why = "; ".join("%s: %s" % kv for kv in sorted(r.reasons.items()))
            p("%-9s %s%s" % (r.status, r.script, ("  (" + why + ")") if why else ""))


def write_results(root, results, verbose=False, jobs=None):
    """Write the converted scripts and data into root; keep only those qtest.py diff proves the same."""
    q = load_qtest()
    if not os.path.exists(q.LUA_HOST):
        sys.exit("lua2data: the quest runner's Lua host %s does not exist (set QUEST_RUNNER_LUA)" % q.LUA_HOST)
    todo = [r for r in results if r.converted]
    before = tempfile.mkdtemp(prefix="lua2data-before-")
    try:
        shutil.rmtree(before)
        shutil.copytree(root, before, symlinks=True, ignore=shutil.ignore_patterns(".git"))
        saved = {}
        for r in todo:
            path = os.path.join(root, r.script)
            jpath = os.path.join(root, "quest_data", r.name + ".json")
            with open(path, "rb") as f:
                old = f.read()
            old_json = open(jpath, "rb").read() if os.path.exists(jpath) else None
            saved[r.script] = (old, old_json)
            os.makedirs(os.path.dirname(jpath), exist_ok=True)
            with open(jpath, "wb") as f:
                f.write(r.json.encode("utf-8"))
            with open(path, "wb") as f:
                f.write(r.script_text.encode("latin-1"))
        diffs = q.diff(before, root, [r.script for r in todo], jobs=jobs)
        kept, back = [], []
        for r in todo:
            fails = diffs.get(r.script, [])
            if fails:
                old, old_json = saved[r.script]
                with open(os.path.join(root, r.script), "wb") as f:
                    f.write(old)
                jpath = os.path.join(root, "quest_data", r.name + ".json")
                if old_json is None:
                    os.unlink(jpath)
                    d = os.path.dirname(jpath)
                    while d != os.path.join(root, "quest_data") and os.path.isdir(d) and not os.listdir(d):
                        os.rmdir(d)
                        d = os.path.dirname(d)
                else:
                    with open(jpath, "wb") as f:
                        f.write(old_json)
                back.append((r, fails))
            else:
                kept.append(r)
        for r, fails in back:
            case, exp, got = fails[0]
            print("put back %s: %d case(s) differ; first %s" % (r.script, len(fails), json.dumps(case)))
            if verbose:
                print("  lua  ", json.dumps(exp))
                print("  data ", json.dumps(got))
        data = sum(1 for r in kept if r.status == "data")
        print("wrote %d scripts (%d entirely data), put back %d whose traces differ" % (len(kept), data, len(back)))
        return kept, back
    finally:
        shutil.rmtree(before, ignore_errors=True)


def main(argv):
    args = [a for a in argv if not a.startswith("-")]
    flags = {a for a in argv if a.startswith("-")}
    if not args or not ({"--report", "--write", "--show"} & flags):
        sys.exit(__doc__)
    root = os.path.abspath(args[0])
    scripts = args[1:] or scripts_of(root)
    results = [convert_script(root, s) for s in scripts]
    if "--show" in flags:
        for r in results:
            if r.json is None:
                print("%s: nothing converts (%s)" % (r.script, r.skip or "; ".join("%s: %s" % kv for kv in sorted(r.reasons.items()))))
                continue
            for ev, why in sorted(r.reasons.items()):
                print("-- %s stays Lua: %s" % (ev, why))
            print("==> quest_data/%s.json" % r.name)
            sys.stdout.write(r.json)
            print("==> %s" % r.script)
            sys.stdout.write(r.script_text)
        return 0
    if "--report" in flags:
        summarize(results, verbose="-v" in flags, as_json="--json" in flags)
        return 0
    jobs = None
    for a in argv:
        if a.startswith("--jobs="):
            jobs = int(a[7:])
    kept, back = write_results(root, results, verbose="-v" in flags, jobs=jobs)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
