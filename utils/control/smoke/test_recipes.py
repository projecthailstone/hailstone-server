from contextlib import redirect_stderr, redirect_stdout
from copy import deepcopy
import io
import json
import unittest
from unittest.mock import patch

from compare_recipes import Mismatch, compare, main


class RecipeComparison(unittest.TestCase):
    def setUp(self):
        recipe = dict(id=1, name="Bread%_", tradeskill=60, skillneeded=3, trivial=12, enabled=1,
                      quest=0, nofail=1, replace_container=0, notes=None, must_learn=18,
                      learned_by_item_id=500, min_expansion=0, max_expansion=-1, content_flags="",
                      content_flags_disabled="legacy")
        header = dict(id="1", name="Bread%_", tradeskill="60", skillneeded="3", trivial="12",
                      enabled="1", quest="0", nofail="1", replace_container="0", notes=None, must_learn="18",
                      learned_by_item_id="500", min_expansion="0", max_expansion="-1", content_flags="",
                      content_flags_disabled="legacy")
        component = dict(id=9, recipe_id=1, item_id=301, successcount=0, failcount=0,
                         componentcount=2, salvagecount=1, iscontainer=0)
        container = dict(component, id=5, item_id=15, componentcount=0, salvagecount=0, iscontainer=1)
        result = dict(component, id=7, item_id=302, componentcount=0, successcount=1, salvagecount=0)
        failure = dict(result, id=11, item_id=303, successcount=0, failcount=1)
        others = [dict(recipe, id=i, name=f"Test {i}", tradeskill=63, trivial=5,
                       min_expansion=-1, notes="") for i in range(2, 102)]
        self.beta = dict(recipes=others + [recipe], entries=[failure, result, component, container],
                         items=[dict(id=301, name="Flour", icon=8), dict(id=500, name="Book", icon=9)])
        a = dict(id="1", name="Bread%_", tradeskill="60", skillneeded="3", trivial="12",
                 enabled="1", quest="0", entries="4")
        rows = [a] + [dict(a, id=str(i), name=f"Test {i}", tradeskill="63", trivial="5", entries="0")
                      for i in range(2, 102)]
        suggestions = dict(nextId="102", nextEntry="12")
        meta = dict(suggestions, counts={"60": 1, "63": 100})
        details = dict(suggestions, row=header,
                       entries=[{k: str(v) for k, v in e.items()} for e in [container, result, component, failure]],
                       items={"301": dict(name="Flour", icon="8"), "500": dict(name="Book", icon="9")})
        self.hs = dict(pages=[dict(meta, total=101, items=rows[:100]), dict(meta, total=101, items=rows[100:])],
                       details={"1": details}, searches={
                           "q=bread%25_&skill=60&maxTrivial=12": dict(meta, total=1, items=[a]),
                           "q=1&skill=60": dict(meta, total=1, items=[a]),
                           "sort=trivial&direction=desc&limit=2": dict(meta, total=101, items=rows[:2]),
                           "maxTrivial=5&offset=100": dict(meta, total=100, items=[])})

    def test_two_pages_and_details(self):
        self.assertEqual(compare(self.beta, self.hs), (101, 2, 2, 4, 1, 4, 2))

    def test_mismatch(self):
        for path, bad in [
            (("pages", 1, "items"), []),
            (("pages", 0, "counts", "63"), 99),
            (("pages", 0, "items", 0, "entries"), "3"),
            (("searches", "q=1&skill=60", "nextEntry"), "13"),
            (("details", "1", "row", "notes"), ""),
            (("details", "1", "row", "min_expansion"), "-1"),
            (("details", "1", "entries", 2, "salvagecount"), "0"),
            (("details", "1", "items", "500", "icon"), 9),
            (("details", "1", "entries", 3, "recipe_id"), "2"),
        ]:
            with self.subTest(path):
                hs = deepcopy(self.hs)
                node = hs
                for key in path[:-1]:
                    node = node[key]
                node[path[-1]] = bad
                with self.assertRaises(Mismatch):
                    compare(self.beta, hs)

    def test_missing_and_duplicate_rows(self):
        for change in (lambda b, h: h["pages"].pop(), lambda b, h: h["details"].clear(),
                       lambda b, h: h["details"]["1"]["entries"].reverse(),
                       lambda b, h: b["entries"].append(b["entries"][0])):
            b, h = deepcopy(self.beta), deepcopy(self.hs)
            change(b, h)
            with self.assertRaises(Mismatch):
                compare(b, h)

    def test_private_error(self):
        output = io.StringIO()
        self.hs["details"]["1"]["row"]["notes"] = "private"
        with patch("sys.argv", ["compare", "beta", "control"]), patch("pathlib.Path.read_bytes",
                side_effect=[json.dumps(self.beta), json.dumps(self.hs)]), redirect_stdout(output), \
                redirect_stderr(output), self.assertRaises(SystemExit):
            main()
        self.assertNotIn("private", output.getvalue())


if __name__ == "__main__":
    unittest.main()
