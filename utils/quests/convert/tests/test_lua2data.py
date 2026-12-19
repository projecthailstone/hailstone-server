#!/usr/bin/env python3
"""Converter fixtures (docs/server/quest-data.md section 7, slice Q4). No runner needed.

    python3 utils/quests/convert/tests/test_lua2data.py            check
    python3 utils/quests/convert/tests/test_lua2data.py --update   rewrite expected/ from the current converter
                                                                   (then review the diff)

root/ is a quests folder: conv/ holds one script per recognised shape of section 7's table, refuse/ one per refusal,
qeynos/Captain_Tillin.lua and qeynos2/Aenia_Ghenson.lua are copies of the test server's. expected/ holds what the
converter makes of them: quest_data/<name>.json and scripts/<script> for every script that converts, and report.txt,
the --report -v output (the counts and every script's reasons). tests/quest_data_convert_test.h (the C++ unit tests)
checks that every expected JSON is canonical and compiles; run.sh runs the converted scripts with the quest runner.
"""
import contextlib
import io
import os
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import lua2data  # noqa: E402
import luaparse  # noqa: E402

ROOT = os.path.join(HERE, "root")
EXPECTED = os.path.join(HERE, "expected")


def converted():
    out = {}
    for script in lua2data.scripts_of(ROOT):
        out[script] = lua2data.convert_script(ROOT, script)
    return out


def report_text(results):
    buf = io.StringIO()
    lua2data.summarize(list(results.values()), out=buf, verbose=True)
    return buf.getvalue()


def expected_files(results):
    files = {"report.txt": report_text(results)}
    for script, r in results.items():
        if r.json is not None:
            files[os.path.join("quest_data", r.name + ".json")] = r.json
            files[os.path.join("scripts", script)] = r.script_text
    return files


def encoding(path):
    # quest data is UTF-8 JSON; scripts are Latin-1 bytes
    return "utf-8" if path.endswith(".json") else "latin-1"


def read(path):
    with open(path, encoding=encoding(path), newline="") as f:
        return f.read()


class Fixtures(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.results = converted()

    def test_expected(self):
        """Every fixture converts (or not) exactly as recorded in expected/."""
        want = {}
        for d, _, files in os.walk(EXPECTED):
            for f in files:
                p = os.path.join(d, f)
                want[os.path.relpath(p, EXPECTED)] = read(p)
        got = expected_files(self.results)
        self.assertEqual(sorted(got), sorted(want), "files made differ from expected/ (run with --update and review)")
        for k in sorted(got):
            self.assertEqual(got[k], want[k], "%s differs from expected/%s" % (k, k))

    def test_every_table_row(self):
        """Each conv/ fixture converts all its say and trade handlers."""
        for script, r in self.results.items():
            if script.startswith("conv/"):
                self.assertEqual(r.reasons, {}, script)
                self.assertTrue(r.converted, script)

    def test_refusals(self):
        """Each refuse/ fixture keeps a handler in Lua (or is not looked at) for its reason."""
        want = {
            "refuse/Bare_Global.lua": ("say", "test reads the global FindTomer"),
            "refuse/Tome_Handins.lua": ("trade", "plugin.try_tome_handins"),
            "refuse/Random_Speech.lua": ("say", "reply text is not a literal or template"),
            "refuse/Loop.lua": ("say", "numfor statement"),
            "refuse/Local_Var.lua": ("say", "local variable"),
            "refuse/Nested_Handin.lua": ("trade", "an if inside a hand-in branch"),
            "refuse/Mixed_Handin.lua": ("trade", "conditions mixed between hand-ins"),
            "refuse/And_Keywords.lua": ("say", "two keyword tests joined by and"),
            "refuse/Unknown_Call.lua": ("say", "test calls HasItem"),
            "refuse/Chain_Then_More.lua": ("say", "an if/elseif chain followed by more statements"),
            "refuse/Trade_Else.lua": ("trade", "else branch in trade"),
            "refuse/Long_Reply.lua": ("say", "reply longer than 999 bytes"),
            "refuse/Latin1.lua": ("say", "text has bytes outside printable ASCII"),
            "refuse/Number_Value.lua": ("say", "qglobal compared without P.n"),
            "refuse/And_Handins.lua": ("trade", "hand-ins joined by and"),
            "refuse/Numeric_Ne.lua": ("say", "compared with P.n by ~="),
            "refuse/Cleared_Qglobal.lua": ("trade", "cleared the event's copy"),
            "refuse/Faction_Local.lua": ("trade", "faction local tested after"),
        }
        for script, (event, why) in want.items():
            r = self.results[script]
            self.assertIn(event, r.reasons, script)
            self.assertIn(why, r.reasons[event], script)
        self.assertEqual(self.results["refuse/player.lua"].skip, "not an NPC script")
        self.assertEqual(self.results["refuse/Uses_Data.lua"].skip, "already uses quest data")
        # the say of the tome script still converts; only its trade stays Lua
        self.assertEqual(self.results["refuse/Tome_Handins.lua"].converted, ["say"])

    def test_tillin(self):
        """Captain Tillin converts entirely except event_signal (quest-data.md section 7)."""
        r = self.results["qeynos/Captain_Tillin.lua"]
        self.assertEqual(r.converted, ["say", "trade"])
        self.assertEqual(r.status, "data+lua")
        self.assertEqual(r.doc["return_items"], "always")
        self.assertEqual(len(r.doc["trade"]), 6)
        kinds = [a["kind"] for a in r.doc["trade"][4]["actions"]]
        self.assertIn("cash_random", kinds)
        self.assertIn("spawn", kinds)
        self.assertIn('quest.data("qeynos/Captain_Tillin")', r.script_text)
        self.assertIn("function event_signal(e)", r.script_text)
        self.assertNotIn("event_say", r.script_text)
        self.assertNotIn("event_trade", r.script_text)
        stmts, _ = luaparse.parse(r.script_text)
        self.assertEqual([s.kind for s in stmts], ["CallStat", "FunctionStat"])

    def test_stub(self):
        """A script left with nothing but its handlers becomes the stub; its comments become the quest's notes."""
        r = self.results["qeynos2/Aenia_Ghenson.lua"]
        self.assertEqual(r.script_text, lua2data.stub("qeynos2/Aenia_Ghenson"))
        self.assertEqual(r.doc["notes"], "items: 18027")
        # quest.npc naming the NPC its path names: the stub attaches the same way
        self.assertEqual(self.results["conv/Check_Handin.lua"].script_text, lua2data.stub("conv/Check_Handin"))
        # ... and one that names something else keeps quest.npc (here: with its signal handler)
        self.assertIn('quest.npc({zone = "conv", file = "Regex"}', self.results["conv/Regex.lua"].script_text)

    def test_handin_then_condition(self):
        """`if HANDIN and cond` is a rule with its conditions after the hand-in."""
        rules = self.results["conv/Perl_Gates.lua"].doc["trade"]
        self.assertEqual(rules[0]["when"], "before")
        self.assertEqual(rules[1]["when"], "after")
        self.assertEqual(rules[1]["conditions"], [{"kind": "level", "op": "ge", "value": 30}])

    def test_numeric_equality(self):
        """P.n(bucket) == 3 is two numeric conditions, not the text eq (which "3.0" would fail)."""
        say = self.results["conv/Perl_Gates.lua"].doc["say"]
        self.assertEqual(say[2]["conditions"][1:], [{"kind": "bucket", "key": "conv_ward", "op": "ge", "value": 3},
                                                    {"kind": "bucket", "key": "conv_ward", "op": "le", "value": 3}])

    def test_nested_gate_blocks_chain(self):
        """A gate inside a chain branch: the gated rule, then a rule that only stops."""
        say = self.results["conv/Nested_Gate.lua"].doc["say"]
        self.assertEqual(say[0]["conditions"], [{"kind": "level", "op": "ge", "value": 10}])
        self.assertEqual((say[1]["actions"], say[1]["conditions"], say[1]["stop"]), ([], [], True))


class Units(unittest.TestCase):
    def test_canonical_escapes(self):
        doc = {"name": "a/b", "say": [], "trade": [], "notes": "tab\there \"q\" \\ \x01 café"}
        text = lua2data.canonical(doc)
        self.assertIn('"notes": "tab\\there \\"q\\" \\\\ \\u0001 café",', text)
        self.assertTrue(text.endswith("\n}\n"))

    def test_canonical_numbers_and_order(self):
        step = {"kind": "spawn", "heading": 0.0, "x": 1.5, "form": "spawn2", "npc_type": 3, "grid": 0, "y": -2, "z": 1e21}
        self.assertEqual(lua2data._step(step), '{"kind": "spawn", "form": "spawn2", "npc_type": 3, "grid": 0, '
                                               '"x": 1.5, "y": -2, "z": 1e+21, "heading": 0}')

    def test_names(self):
        self.assertTrue(lua2data.valid_name("qeynos/Captain_Tillin"))
        self.assertTrue(lua2data.valid_name("#Some.Name-1"))
        for bad in ("", "/a", "a//b", "a/.b", "a.json/b", "a b", "x" * 65, "a'b"):
            self.assertFalse(lua2data.valid_name(bad), bad)

    def test_packages(self):
        self.assertEqual(lua2data.script_package("qeynos/Captain_Tillin.lua"), "npc")
        self.assertEqual(lua2data.script_package("qeynos/player.lua"), "player")
        self.assertEqual(lua2data.script_package("global/global_npc.lua"), "global_npc")
        self.assertEqual(lua2data.script_package("qeynos/items/x.lua"), "item")

    def test_lua_strings(self):
        stmts, comments = luaparse.parse('x = "a\\65\\x42\\z   c\\u{e9}" .. [[\nlong]] -- note\n--[==[ block ]==]')
        self.assertEqual(stmts[0].exprs[0].left.value, "aABcÃ©")
        self.assertEqual(stmts[0].exprs[0].right.value, "long")
        self.assertEqual([c[2].strip() for c in comments], ["note", "block"])

    def test_precedence(self):
        stmts, _ = luaparse.parse("x = a or b and c == 1 .. 2")
        e = stmts[0].exprs[0]
        self.assertEqual((e.op, e.right.op, e.right.right.op, e.right.right.right.op), ("or", "and", "==", ".."))

    def test_template_escapes(self):
        r = self.results_of('function event_say(e)\n\tif(e.message:findi("x")) then\n\t\te.self:Say("{a} " .. '
                            'eq.say_link("b|c}", true, "d"));\n\tend\nend\n')
        self.assertEqual(r.doc["say"][0]["actions"][0]["text"], "{{a}} {silent:b||c}}|d}")

    def test_copied_condition_changed(self):
        """A gate's condition copied onto two rules, with an action between that changes what it reads: stays Lua."""
        r = self.results_of('function event_say(e)\n\tif(e.other:GetLevel() < 10) then\n'
                            '\t\tif(e.message:findi("a")) then e.other:AddEXP(5000); end\n'
                            '\t\tif(e.message:findi("b")) then e.self:Say("b"); end\n\tend\nend\n')
        self.assertIn("tested again", r.reasons["say"])

    def test_not_numeric_equality(self):
        r = self.results_of('function event_say(e)\n\tlocal qglobals = eq.get_qglobals(e.self, e.other);\n'
                            '\tif(e.message:findi("a") and not (P.n(qglobals["x"]) == 1)) then e.self:Say("a"); end\nend\n')
        self.assertIn("not around a P.n equality", r.reasons["say"])

    def test_cleared_qglobal_in_stopping_rule(self):
        """A rule that clears the copy and stops: no later rule runs after it, so it converts."""
        r = self.results_of('function event_say(e)\n\tlocal qglobals = eq.get_qglobals(e.self, e.other);\n'
                            '\tif(e.message:findi("a")) then quest.delglobal("x"); qglobals["x"] = nil;\n'
                            '\telseif(e.message:findi("b") and qglobals["x"] == nil) then e.self:Say("b"); end\nend\n')
        self.assertEqual(r.reasons, {})

    def test_write_puts_back(self):
        """--write puts a script whose traces differ back as it was, and removes the quest data it wrote."""
        import shutil
        import tempfile

        class FakeQtest:
            LUA_HOST = __file__

            @staticmethod
            def diff(before, after, scripts, jobs=None):
                return {"conv/Gates.lua": [({"event": "say"}, ["a"], ["b"])]}

        tmp = tempfile.mkdtemp()
        try:
            root = os.path.join(tmp, "q")
            shutil.copytree(ROOT, root)
            results = [lua2data.convert_script(root, s) for s in ("conv/Gates.lua", "conv/Keywords.lua")]
            old = read(os.path.join(root, "conv/Gates.lua"))
            saved, lua2data.load_qtest = lua2data.load_qtest, lambda: FakeQtest
            try:
                with contextlib.redirect_stdout(io.StringIO()) as out:
                    kept, back = lua2data.write_results(root, results)
            finally:
                lua2data.load_qtest = saved
            self.assertEqual([r.script for r in kept], ["conv/Keywords.lua"])
            self.assertEqual([r.script for r, _ in back], ["conv/Gates.lua"])
            self.assertIn("put back conv/Gates.lua", out.getvalue())
            self.assertEqual(read(os.path.join(root, "conv/Gates.lua")), old)
            self.assertFalse(os.path.exists(os.path.join(root, "quest_data/conv/Gates.json")))
            self.assertTrue(os.path.exists(os.path.join(root, "quest_data/conv/Keywords.json")))
        finally:
            shutil.rmtree(tmp)

    @staticmethod
    def results_of(src):
        return lua2data.convert_script(ROOT, "conv/Inline.lua", src)


def update():
    results = converted()
    files = expected_files(results)
    if os.path.isdir(EXPECTED):
        for d, _, fs in os.walk(EXPECTED):
            for f in fs:
                os.unlink(os.path.join(d, f))
    for rel, text in files.items():
        p = os.path.join(EXPECTED, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w", encoding=encoding(p), newline="") as f:
            f.write(text)
    for d, dirs, fs in sorted(os.walk(EXPECTED), reverse=True):
        if not os.listdir(d):
            os.rmdir(d)
    print("wrote %d files to %s" % (len(files), EXPECTED))


if __name__ == "__main__":
    if "--update" in sys.argv:
        update()
    else:
        unittest.main()
