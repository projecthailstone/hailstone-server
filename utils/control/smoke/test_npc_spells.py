from contextlib import redirect_stderr, redirect_stdout
from copy import deepcopy
import io
import json
import unittest
from unittest.mock import patch

from compare_npc_spells import compare, main


class NpcSpellComparison(unittest.TestCase):
    def setUp(self):
        entry = dict(id=28, npc_spells_id=2, spellid=50, type=4, minlevel=1, maxlevel=100,
                     priority=-1, manacost=-1, recast_delay=15, resist_adjust=None, min_hp=0,
                     max_hp=95, min_expansion=-1, max_expansion=3, content_flags="fixture",
                     content_flags_disabled=None)
        self.beta = {
            "lists": [dict(id=12, name="Ward2", parent_list=0), dict(id=2, name="Ward%_", parent_list=12)],
            "entries": [entry, dict(entry, id=7, spellid=51)],
            "names": [dict(id=50, name="Fixture spell")],
            "assignments": [dict(id=1, npc_spells_id=2), dict(id=2, npc_spells_id=0)],
        }
        item = {k: None if v is None else str(v) for k, v in entry.items() if k != "id"}
        self.control = {
            "lists": [
                dict(id="2", name="Ward%_", parent_list="12", spell_count="2", npc_count="1"),
                dict(id="12", name="Ward2", parent_list="0", spell_count="0", npc_count="0"),
            ],
            "entries": [dict(item, key={"id": "7"}, spellid="51"),
                        dict(item, key={"id": "28"}, spell_name="Fixture spell")],
            "filters": {"2": ["2"], "wARD": ["2", "12"], "q=%25_": ["2"], "999": []},
        }

    def test_direct_counts_sorted_rows_and_optional_names(self):
        self.assertEqual(compare(self.beta, self.control), (2, 2, 1, 2, 4))

    def test_each_field_is_required_even_when_null(self):
        for table in ("entries", "lists"):
            for field in self.control[table][-1]:
                with self.subTest(table=table, field=field), self.assertRaises((ValueError, KeyError)):
                    broken = deepcopy(self.control)
                    del broken[table][-1][field]
                    compare(self.beta, broken)

    def test_mismatched_counts_names_values_and_nulls(self):
        for table, field, value in (("lists", "npc_count", "2"), ("lists", "spell_count", "1"),
                                    ("entries", "spell_name", "Extra"), ("entries", "resist_adjust", "0"),
                                    ("entries", "priority", "-2"), ("entries", "min_hp", 0)):
            with self.subTest(field=field), self.assertRaises(ValueError):
                broken = deepcopy(self.control)
                broken[table][0][field] = value
                compare(self.beta, broken)

    def test_reordered_or_missing_rows(self):
        for table in ("entries", "lists"):
            for replacement in (self.control[table][::-1], self.control[table][:1]):
                with self.subTest(table=table), self.assertRaises(ValueError):
                    compare(self.beta, dict(self.control, **{table: replacement}))

    def test_duplicate_reference_ids_rejected(self):
        for table in self.beta:
            with self.subTest(table=table), self.assertRaises(ValueError):
                broken = deepcopy(self.beta)
                broken[table].append(broken[table][0])
                compare(broken, self.control)

    def test_filters_are_required_ordered_and_exact(self):
        for filters in ({"2": ["2"]}, {"ward": ["2", "12"]},
                        {"2": ["2", "12"], "ward": ["2", "12"]},
                        {"2": ["2"], "ward": ["12", "2"]}):
            with self.assertRaises(ValueError):
                compare(self.beta, dict(self.control, filters=filters))

    def test_cli_errors_never_include_values(self):
        self.beta["lists"][0]["id"] = "private-marker"
        output = io.StringIO()
        with patch("sys.argv", ["compare", "beta", "control"]), patch(
            "pathlib.Path.read_bytes", side_effect=[json.dumps(self.beta).encode(), b"{}"]
        ), redirect_stdout(output), redirect_stderr(output), self.assertRaises(SystemExit) as exited:
            main()
        self.assertEqual(exited.exception.code, 1)
        self.assertNotIn("private-marker", output.getvalue())


if __name__ == "__main__":
    unittest.main()
