#!/usr/bin/env python3
"""The bulk conversion's batch tool (utils/quests/convert/batches.py, docs/server/quest-data.md slice 8). No runner
needed: the runner's calls are stubbed where a batch runs (run.sh runs a real batch on the fixtures).

    python3 utils/quests/convert/tests/test_batches.py
"""
import contextlib
import copy
import io
import json
import os
import shutil
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import batches  # noqa: E402
import lua2data  # noqa: E402

ROOT = os.path.join(HERE, "root")
TILLIN_TRACE = [["say", "Captain Tillin", "Hail"]]


def read(p):
    with open(p, encoding="latin-1") as f:
        return f.read()


def load_status(w):
    with open(os.path.join(w, "status.json")) as f:
        return json.load(f)


class FakeQtest:
    """The runner as qtest.py drives it: diff answers from `diffs` (one entry per call), run_case from `traces` by
    side ("before"/"after" folder name) and script."""
    LUA_HOST = __file__
    diffs = []
    traces = {}
    calls = []

    @classmethod
    def diff(cls, before, after, scripts, jobs=None):
        cls.calls.append(("diff", sorted(scripts)))
        cls.diff.__func__.cases = 7 * len(scripts)
        return cls.diffs.pop(0) if cls.diffs else {}

    @staticmethod
    def test_path(root, script):
        return os.path.join(root, ".tests", script[:-4] + ".json")

    @staticmethod
    def normalize(trace):
        return trace

    @classmethod
    def run_case(cls, lang, root, script, case):
        return cls.traces.get((os.path.basename(root), script), TILLIN_TRACE)


class BatchTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp()
        self.quests = os.path.join(self.tmp, "quests")
        shutil.copytree(ROOT, self.quests)
        self.tests = os.path.join(self.tmp, "traces")
        os.makedirs(os.path.join(self.tests, "qeynos"))
        with open(os.path.join(self.tests, "qeynos", "Captain_Tillin.json"), "w") as f:
            json.dump({"script": "qeynos/Captain_Tillin.pl", "results": [
                {"case": {"event": "say", "message": "Hail"}, "trace": TILLIN_TRACE}]}, f)
        FakeQtest.diffs, FakeQtest.traces, FakeQtest.calls = [], {}, []
        self.saved = lua2data.load_qtest
        lua2data.load_qtest = lambda: FakeQtest

    def tearDown(self):
        lua2data.load_qtest = self.saved
        shutil.rmtree(self.tmp)

    def run_batch(self, zones, work="work", **kw):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            ok = batches.run_batch(self.quests, os.path.join(self.tmp, work), zones, batch="1",
                                   tests=self.tests, log=lambda *a: print(*a), **kw)
        return ok, out.getvalue(), os.path.join(self.tmp, work)

    def test_batch_passes(self):
        before = batches.manifest(self.quests)
        ok, out, w = self.run_batch(["qeynos", "qeynos2"])
        self.assertTrue(ok, out)
        self.assertEqual(batches.manifest(self.quests), before, "QUESTS is only read")
        st = load_status(w)
        self.assertTrue(st["ok"])
        self.assertEqual(st["kept"], 2)
        self.assertEqual(st["gates"]["check"]["scripts"], 1)
        self.assertEqual(st["gates"]["diff"]["scripts"], 2)
        self.assertEqual(read(os.path.join(w, "names.txt")), "qeynos/Captain_Tillin\nqeynos2/Aenia_Ghenson\n")
        self.assertEqual(sorted(read(os.path.join(w, "files.txt")).split()), [
            "qeynos/Captain_Tillin.lua", "qeynos2/Aenia_Ghenson.lua",
            "quest_data/qeynos/Captain_Tillin.json", "quest_data/qeynos2/Aenia_Ghenson.json"])
        # after = what lua2data.py --write makes of them; before = QUESTS with the traces as .tests
        self.assertIn('quest.data("qeynos/Captain_Tillin")', read(os.path.join(w, "after/qeynos/Captain_Tillin.lua")))
        self.assertEqual(read(os.path.join(w, "before/qeynos/Captain_Tillin.lua")),
                         read(os.path.join(ROOT, "qeynos/Captain_Tillin.lua")))
        self.assertTrue(os.path.exists(os.path.join(w, "before/.tests/qeynos/Captain_Tillin.json")))
        # other zones untouched
        self.assertFalse(os.path.exists(os.path.join(w, "after/quest_data/conv")))
        smoke = read(os.path.join(w, "smoke.quest"))
        self.assertIn("say #gm on\nzone qeynos\nwait 5\nhail Captain_Tillin\nexpect-chat Spend your time wisely in the city of Qeynos\n", smoke)
        self.assertIn("zone qeynos2\nwait 5\nhail Aenia_Ghenson\nexpect-chat ", smoke)
        commit = read(os.path.join(w, "commit.txt"))
        self.assertTrue(commit.startswith("Q8 batch 1: quest data for qeynos, qeynos2\n\n"))
        self.assertIn("plugin.try_tome_handins", commit)
        self.assertIn("ok  ", commit)

    def test_keep_lua(self):
        before = read(os.path.join(ROOT, "qeynos/Captain_Tillin.lua"))
        ok, out, w = self.run_batch(["qeynos", "qeynos2"], keep_lua=["qeynos/Captain_Tillin"])
        self.assertTrue(ok, out)
        st = load_status(w)
        self.assertEqual(st["kept"], 1)
        self.assertEqual(st["kept_lua"], ["qeynos/Captain_Tillin.lua"])
        self.assertEqual(read(os.path.join(w, "names.txt")), "qeynos2/Aenia_Ghenson\n")
        self.assertEqual(read(os.path.join(w, "after/qeynos/Captain_Tillin.lua")), before)
        self.assertFalse(os.path.exists(os.path.join(w, "after/quest_data/qeynos/Captain_Tillin.json")))
        self.assertIn("Kept in Lua (quest-data:check refused", read(os.path.join(w, "commit.txt")))

    def test_subject(self):
        ok, out, w = self.run_batch(["conv", "global", "qeynos", "qeynos2"])
        self.assertTrue(ok, out)
        commit = read(os.path.join(w, "commit.txt"))
        self.assertTrue(commit.startswith("Q8 batch 1: quest data for 4 zones, conv to qeynos2\n\n"
                                          "Zones: conv, global, qeynos, qeynos2.\n"), commit[:200])

    def test_check_gate(self):
        """A recorded trace that passed before and fails after fails the batch."""
        FakeQtest.traces[("after", "qeynos/Captain_Tillin.lua")] = [["say", "Captain Tillin", "something else"]]
        ok, out, w = self.run_batch(["qeynos"])
        self.assertFalse(ok)
        st = load_status(w)
        self.assertFalse(st["gates"]["check"]["ok"])
        self.assertIn("qeynos/Captain_Tillin.lua: 0 failing case(s) before, 1 after, new: 1",
                      st["gates"]["check"]["errors"][0])
        self.assertIn("GATES FAILED", out)

    def test_check_same_failure_passes(self):
        """A case that already failed with the Lua, failing the same way with the data, is no regression."""
        wrong = [["say", "Captain Tillin", "not what Perl said"]]
        FakeQtest.traces[("before", "qeynos/Captain_Tillin.lua")] = wrong
        FakeQtest.traces[("after", "qeynos/Captain_Tillin.lua")] = wrong
        ok, out, w = self.run_batch(["qeynos"])
        self.assertTrue(ok, out)
        st = load_status(w)
        self.assertEqual(st["gates"]["check"]["failing_before"], 1)

    def test_diff_gate(self):
        """The gate runs its own diff of what was kept: a difference there fails the batch."""
        FakeQtest.diffs = [{}, {"qeynos/Captain_Tillin.lua": [({"event": "say"}, ["a"], ["b"])]}]
        ok, out, w = self.run_batch(["qeynos"])
        self.assertFalse(ok)
        self.assertEqual([c[0] for c in FakeQtest.calls], ["diff", "diff"])
        st = load_status(w)
        self.assertEqual(st["gates"]["diff"]["differences"], 1)

    def test_put_back_is_not_a_failure(self):
        """lua2data.py --write puts back what its own diff finds different; the batch still passes without it."""
        FakeQtest.diffs = [{"qeynos2/Aenia_Ghenson.lua": [({"event": "say"}, ["a"], ["b"])]}]
        ok, out, w = self.run_batch(["qeynos", "qeynos2"])
        self.assertTrue(ok, out)
        st = load_status(w)
        self.assertEqual(st["put_back"], ["qeynos2/Aenia_Ghenson.lua"])
        self.assertEqual(read(os.path.join(w, "names.txt")), "qeynos/Captain_Tillin\n")
        self.assertIn("Put back (traces differ):\n  qeynos2/Aenia_Ghenson.lua", read(os.path.join(w, "commit.txt")))

    def test_refusals(self):
        with self.assertRaises(SystemExit):
            self.run_batch(["nowhere"])
        os.makedirs(os.path.join(self.tmp, "used"))
        open(os.path.join(self.tmp, "used", "x"), "w").close()
        with self.assertRaises(SystemExit):
            self.run_batch(["qeynos"], work="used")

    def test_plan(self):
        out, counts = batches.plan(ROOT, size=3, first=["qeynos2", "qeynos"])
        self.assertEqual(out[0]["zones"], ["qeynos2", "qeynos"])
        zones = [z for b in out for z in b["zones"]]
        self.assertEqual(sorted(zones), sorted(z for z in counts if counts[z]["convert"]))
        self.assertEqual(len(zones), len(set(zones)))
        self.assertNotIn("global", zones)  # nothing converts there
        for b in out[1:]:
            self.assertTrue(b["scripts"] <= 3 or len(b["zones"]) == 1, b)
        self.assertEqual([b["batch"] for b in out], list(range(1, len(out) + 1)))


class PartsTest(unittest.TestCase):
    def test_fragment(self):
        f = batches.plain_fragment
        self.assertEqual(f("Hail, {name}! Spend your time wisely in the city of Qeynos. Do not let"),
                         "Spend your time wisely in the city of Qeynos")
        self.assertEqual(f("Go see [Bob] about the {link:job}, friend of mine"), "friend of mine")
        self.assertIsNone(f("{name}! [Hi]"))
        self.assertEqual(f("Why, hello there!  I'm Aenia, daughter of Dranom.  It's such"), "I'm Aenia, daughter of Dranom")

    def test_hail_reply(self):
        say = lambda text: {"kind": "say", "form": "say", "text": text}
        kw = lambda t, m="contains": {"match": m, "text": t}
        doc = {"say": [{"keywords": [kw("bread")], "actions": [say("no bread here today, sorry")]},
                       {"keywords": [kw("hail")], "conditions": [], "actions": [say("Welcome to the store, friend")]}]}
        self.assertEqual(batches.hail_reply(doc, "Bob"), "Welcome to the store, friend")
        # the NPC's own name in the hail can match a keyword
        doc2 = {"say": [{"keywords": [kw("bob")], "actions": [say("You said my name, traveller")]}]}
        self.assertEqual(batches.hail_reply(doc2, "Bob_Smith"), "You said my name, traveller")
        # not sure: conditions, actions with effects, a pattern before the hail rule, no rule
        cond = {"say": [{"keywords": [kw("hail")], "conditions": [{"kind": "level"}], "actions": [say("x" * 20)]}]}
        self.assertIsNone(batches.hail_reply(cond, "Bob"))
        item = {"say": [{"keywords": [kw("hail")], "actions": [say("take this, it is yours"), {"kind": "item"}]}]}
        self.assertIsNone(batches.hail_reply(item, "Bob"))
        pat = {"say": [{"keywords": [kw("h.il", "pattern")], "actions": [say("a pattern answered")]}]}
        self.assertIsNone(batches.hail_reply(pat, "Bob"))
        self.assertIsNone(batches.hail_reply({"say": []}, "Bob"))
        # a rule without keywords answers anything
        anyr = {"say": [{"keywords": [], "actions": [say("I answer whatever you say")]}]}
        self.assertEqual(batches.hail_reply(anyr, "Bob"), "I answer whatever you say")

    def test_smoke_quest(self):
        r = lua2data.convert_script(ROOT, "qeynos/Captain_Tillin.lua")
        n = lua2data.convert_script(ROOT, "conv/Keywords.lua")
        text, hails, skipped = batches.smoke_quest([r, n], "7", per_zone=1, limit=1)
        self.assertEqual(hails, 1)
        self.assertEqual(skipped, {})
        self.assertIn("batch 7", text)
        self.assertEqual(text.count("\nhail "), 1)

    def test_smoke_quest_skips_global(self):
        # global/ is no zone: `zone global` could never be answered, so its NPCs are reported, not hailed
        r = lua2data.convert_script(ROOT, "qeynos/Captain_Tillin.lua")
        g = copy.copy(r)
        g.script, g.name = "global/Captain_Tillin.lua", "global/Captain_Tillin"
        text, hails, skipped = batches.smoke_quest([r, g], "6")
        self.assertEqual(hails, 1)
        self.assertEqual(skipped, {"global": 1})
        self.assertNotIn("zone global", text)
        self.assertEqual([l for l in text.splitlines() if l.startswith("zone ")], ["zone qeynos"])
        self.assertIn("# not hailed: 1 NPC(s) of global/", text)
        text, hails, skipped = batches.smoke_quest([g], "6")
        self.assertEqual((hails, skipped), (0, {"global": 1}))
        self.assertNotIn("\nzone ", text)

    def test_scope(self):
        kept = ["qeynos/Captain_Tillin.lua"]
        good = ([], ["quest_data/qeynos/Captain_Tillin.json"], ["qeynos/Captain_Tillin.lua"])
        self.assertEqual(batches.scope_errors(good, ["qeynos"], kept), [])
        self.assertEqual(batches.scope_errors(([], [], ["qeynos/Captain_Tillin.lua"]), ["qeynos"], kept),
                         ["no document written for qeynos/Captain_Tillin.lua"])
        errs = batches.scope_errors((["qeynos/Gone.lua"], good[1] + ["quest_data/conv/X.json"],
                                     good[2] + ["qeynos/Other.lua"]), ["qeynos"], kept)
        self.assertEqual(sorted(errs), sorted([
            "removed: qeynos/Gone.lua", "outside the batch's zones: quest_data/conv/X.json",
            "not a kept conversion: qeynos/Other.lua"]))

    def test_manifest_ignores_hidden(self):
        tmp = tempfile.mkdtemp()
        try:
            a, b = os.path.join(tmp, "a"), os.path.join(tmp, "b")
            for d in (a, b):
                os.makedirs(os.path.join(d, "z"))
                with open(os.path.join(d, "z", "s.lua"), "w") as f:
                    f.write("x")
            os.makedirs(os.path.join(b, ".tests", "z"))
            open(os.path.join(b, ".tests", "z", "s.json"), "w").close()
            open(os.path.join(b, ".gitignore"), "w").close()
            self.assertEqual(batches.compare_manifests(batches.manifest(a), batches.manifest(b)), ([], [], []))
            with open(os.path.join(b, "z", "s.lua"), "w") as f:
                f.write("y")
            open(os.path.join(a, "z", "t.lua"), "w").close()
            self.assertEqual(batches.compare_manifests(batches.manifest(a), batches.manifest(b)),
                             (["z/t.lua"], [], ["z/s.lua"]))
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(batches.cmd_same(a, b), 1)
                self.assertEqual(batches.cmd_same(a, a), 0)
        finally:
            shutil.rmtree(tmp)

    def test_document_error(self):
        tmp = tempfile.mkdtemp()
        try:
            os.makedirs(os.path.join(tmp, "quest_data", "q"))

            def doc(text):
                with open(os.path.join(tmp, "quest_data", "q", "A.json"), "w", newline="") as f:
                    f.write(text)
                return batches.document_error(tmp, "q/A")
            self.assertIsNone(doc('{"format": 1, "name": "q/A"}\n'))
            self.assertIn("not a JSON document", doc('{"format": 1, "name": "q/A", "name": "q/A"}\n'))
            self.assertIn("not a JSON document", doc('{"format": 1,'))
            self.assertEqual(doc('{"format": 2, "name": "q/A"}\n'), "not a format 1 document")
            self.assertEqual(doc('{"format": 1, "name": "q/B"}\n'), "its name is not its path")
            self.assertEqual(doc('{"format": 1, "name": "q/A"}'), "not written as quests:export writes it")
            self.assertEqual(doc('{"format": 1,\r\n"name": "q/A"}\n'), "not written as quests:export writes it")
            self.assertIn("not a JSON document", batches.document_error(tmp, "q/Missing"))
        finally:
            shutil.rmtree(tmp)

    def test_zone_of(self):
        self.assertEqual(batches.zone_of("qeynos/A.lua"), "qeynos")
        self.assertEqual(batches.zone_of("quest_data/qeynos/A.json"), "qeynos")
        self.assertIsNone(batches.zone_of("README.md"))

    def test_qdcheck(self):
        out = ("warning: quest q/A say rule 2: [x] matches no say rule (a dead link)\n"
               "warning: quest q/A say rule 3: can never fire: say rule 1 has the same keywords\n"
               "warning: quest q/B: no script calls quest.data(\"q/B\")\n"
               "2 quests checked, 0 with errors, 0 errors, 3 warnings\n")
        self.assertEqual(batches.qdcheck(out, "pre"), (True, []))
        ok, problems = batches.qdcheck(out, "post")
        self.assertFalse(ok)
        self.assertIn("no script calls", problems[0])
        ok, problems = batches.qdcheck("error: quest q/A: item 5 does not exist\n1 quests checked, 1 with errors, "
                                       "1 errors, 0 warnings\n", "pre")
        self.assertFalse(ok)
        ok, problems = batches.qdcheck("warning: quest q/A: something new\n1 quests checked, 0 with errors, 0 errors, "
                                       "1 warnings\n", "pre")
        self.assertFalse(ok)
        # a dead link whose text holds a line end is one warning over two lines
        self.assertEqual(batches.qdcheck("warning: quest q/R say rule 2 action 1: [was\nrestricted] matches no say rule "
                                         "(a dead link)\n1 quests checked, 0 with errors, 0 errors, 1 warnings\n", "pre"),
                         (True, []))
        self.assertEqual(batches.qdcheck("reference check failed: lost connection\n", "pre")[1],
                         ["no summary line (quest-data:check did not finish)"])

    def test_refused(self):
        out = ("error: quest butcher/Horgram say rule 2 condition 1: task 4 does not exist\n"
               "error: quest butcher/Horgram trade rule 1 action 2: task 4 does not exist\n"
               "error: quest q/A: item 5 does not exist\n"
               "warning: quest q/A say rule 2: [x] matches no say rule (a dead link)\n"
               "3 quests checked, 2 with errors, 3 errors, 1 warnings\n")
        self.assertEqual(batches.refused(out), (["butcher/Horgram", "q/A"], []))
        names, others = batches.refused("warning: quest q/A: something new\nerror: quest q/B: item 5 does not exist\n"
                                        "1 quests checked, 1 with errors, 1 errors, 1 warnings\n")
        self.assertEqual(names, ["q/B"])
        self.assertEqual(len(others), 1)
        self.assertEqual(batches.refused("reference check failed\n")[0], [])

    def test_compare(self):
        before = ("  QUEST PASS [1]: in qeynos\n  QUEST PASS [3]: chat \"spend your time\"\n"
                  "  QUEST FAIL [5]: chat \"not up\"\n  QUEST PASS [7]: chat \"aenia\"\nQUEST SUMMARY: 3 passed\n")
        same = before.replace("FAIL [5]", "FAIL [5]")
        self.assertTrue(batches.compare(before, same)[0])
        worse = before.replace("PASS [3]", "FAIL [3]").replace("  QUEST PASS [7]: chat \"aenia\"\n", "")
        ok, lines = batches.compare(before, worse)
        self.assertFalse(ok)
        self.assertIn("regression at step 3: chat \"spend your time\" (failed after)", lines)
        self.assertIn("regression at step 7: chat \"aenia\" (not run after)", lines)
        better = before.replace("FAIL [5]", "PASS [5]")
        self.assertTrue(batches.compare(before, better)[0])
        ok, lines = batches.compare(before, before.replace("QUEST SUMMARY: 3 passed\n", ""))
        self.assertFalse(ok)

    def test_compare_needs_a_baseline(self):
        # a before run that passed nothing (NPCs not up, a timeout, a failed login) has nothing that can regress:
        # it is no evidence, whatever the after run did
        nothing = "  QUEST FAIL [1]: in qeynos\n  QUEST FAIL [3]: chat \"spend\"\nQUEST SUMMARY: 0 passed\n"
        ok, lines = batches.compare(nothing, nothing)
        self.assertFalse(ok)
        self.assertIn("the before run passed no check: no baseline", lines)
        ok, lines = batches.compare("", "QUEST SUMMARY: 0 passed\n")
        self.assertFalse(ok)
        self.assertTrue(any("before run has no QUEST SUMMARY" in l for l in lines))
        unfinished = "  QUEST PASS [1]: in qeynos\n  QUEST PASS [3]: chat \"spend\"\n"
        self.assertFalse(batches.compare(unfinished, unfinished + "QUEST SUMMARY: 2 passed\n")[0])

    def test_baseline(self):
        log = ("  QUEST PASS [1]: in qeynos\n  QUEST PASS [3]: chat \"a\"\n  QUEST FAIL [5]: chat \"b\"\n"
               "  QUEST PASS [7]: chat \"c\"\nQUEST SUMMARY: 3 passed\n")
        self.assertEqual(batches.hail_passes(log), 2)  # the zone step is no hail
        self.assertTrue(batches.baseline(log, 8)[0])  # default minimum: max(1, 8 // 4) = 2
        ok, lines = batches.baseline(log, 12)  # minimum 3
        self.assertFalse(ok)
        self.assertTrue(any("answered 2 of 12 hails, fewer than 3" in l for l in lines))
        self.assertTrue(batches.baseline(log, 12, minimum=2)[0])
        zero = "  QUEST PASS [1]: in qeynos\n  QUEST FAIL [3]: chat \"a\"\nQUEST SUMMARY: 1 passed\n"
        self.assertFalse(batches.baseline(zero, 1)[0])  # at least one, always by default
        self.assertFalse(batches.baseline(log.replace("QUEST SUMMARY: 3 passed\n", ""), 8)[0])
        tmp = tempfile.mkdtemp()
        try:
            path = os.path.join(tmp, "before.log")
            with open(path, "w") as f:
                f.write(zero)
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(batches.main(["baseline", path, "1"]), 1)
                self.assertEqual(batches.main(["baseline", path, "1", "--min=0"]), 0)
        finally:
            shutil.rmtree(tmp)


if __name__ == "__main__":
    unittest.main(verbosity=1)
