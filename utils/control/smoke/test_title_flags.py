from contextlib import redirect_stderr
from copy import deepcopy
import io
import json
import unittest
from unittest.mock import patch

from compare_title_flags import compare, main, Mismatch


def pages(rows, **extra):
    values = [{k: str(v) for k, v in row.items()} for row in rows]
    return [dict(rows=values[n:n+50], more=n+50 < len(rows), total=len(rows), **deepcopy(extra))
            for n in range(0, max(1, len(rows)), 50)]


class TitleFlagComparison(unittest.TestCase):
    def setUp(self):
        default = dict(skill_id=-1, min_skill_value=-1, max_skill_value=-1, min_aa_points=-1,
                       max_aa_points=-1, gender=-1, char_id=-1, status=-1, item_id=0,
                       prefix="", suffix="", title_set=0)
        default["class"] = -1
        titles = [
            dict(default, id=1, prefix="Scout", item_id=7, skill_id=0, title_set=10),
            dict(default, id=2, suffix="Guide", skill_id=0, title_set=10),
            dict(default, id=3, suffix="Ranger", title_set=2),
            dict(default, id=4, char_id=0, min_aa_points=0),
            dict(default, id=5, max_aa_points=0, status=0),
            dict(default, id=6, status=0),
            *[dict(default, id=i) for i in range(7, 52)],
        ]
        flags = [dict(id=1, flag_name="test_a", enabled=0, notes="One"),
                 dict(id=2, flag_name="test_b", enabled=1, notes="Two")]
        sets = [dict(id="2", count="1", sample="Ranger"), dict(id="10", count="2", sample="Scout")]
        self.beta = dict(titles=titles[::-1], flags=flags[::-1])
        self.control = dict(titles=pages(titles, sets=sets), flags=pages(flags, enabledCount=1, disabledCount=1),
                            categories=dict(linked=pages([titles[0], titles[3]], sets=sets),
                                            progression=[2, 5], special=["3", "6"]))

    def test_priority_zero_thresholds_and_both_category_formats(self):
        self.assertEqual(compare(self.beta, self.control),
                         dict(titles=51, flags=2, sets=2, linked=2, progression=2, special=2))

    def test_all_definition_fields(self):
        for kind in ("titles", "flags"):
            for field in self.control[kind][0]["rows"][0]:
                with self.subTest(kind=kind, field=field), self.assertRaises(Mismatch):
                    control = deepcopy(self.control)
                    control[kind][0]["rows"][0][field] += "x"
                    compare(self.beta, control)

    def test_duplicate_beta_ids(self):
        for key in ("titles", "flags"):
            with self.subTest(key=key), self.assertRaises(Mismatch):
                beta = deepcopy(self.beta)
                beta[key].append(beta[key][0])
                compare(beta, self.control)

    def test_missing_page_and_wrong_totals(self):
        for key, value in (("more", False), ("total", 50)):
            with self.subTest(key=key), self.assertRaises(Mismatch):
                control = deepcopy(self.control)
                control["titles"][0][key] = value
                compare(self.beta, control)
        self.control["titles"].pop()
        with self.assertRaises(Mismatch):
            compare(self.beta, self.control)

    def test_filtered_pages_retain_full_sets(self):
        for field in ("count", "sample", "id"):
            with self.subTest(field=field), self.assertRaises(Mismatch):
                control = deepcopy(self.control)
                control["categories"]["linked"][0]["sets"][0][field] = "wrong"
                compare(self.beta, control)

    def test_category_excludes_linked_skill_and_preserves_order(self):
        for ids in ([1, 2, 5], [5, 2], [2, 2]):
            with self.subTest(ids=ids), self.assertRaises(Mismatch):
                self.control["categories"]["progression"] = ids
                compare(self.beta, self.control)

    def test_flag_status_counts(self):
        for field in ("disabledCount", "enabledCount"):
            with self.subTest(field=field), self.assertRaises(Mismatch):
                control = deepcopy(self.control)
                control["flags"][0][field] = 0
                compare(self.beta, control)

    def test_cli_rejects_player_data_without_disclosing_it(self):
        self.control["titles"][0]["characters"] = {"7": "PrivateFixture"}
        output = io.StringIO()
        with patch("sys.argv", ["check", "beta", "control"]), redirect_stderr(output), \
             patch("pathlib.Path.read_bytes", side_effect=[json.dumps(self.beta), json.dumps(self.control)]), \
             self.assertRaises(SystemExit) as error:
            main()
        self.assertEqual(error.exception.code, 1)
        self.assertIn("exclude player lookups", output.getvalue())
        self.assertNotIn("PrivateFixture", output.getvalue())


if __name__ == "__main__":
    unittest.main()
