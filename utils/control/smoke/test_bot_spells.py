from contextlib import redirect_stderr, redirect_stdout
from copy import deepcopy
import io
import json
import unittest
from unittest.mock import patch

from compare_bot_spells import compare, main, Mismatch


class BotSpellComparison(unittest.TestCase):
    def setUp(self):
        direct = dict(id=9, npc_spells_id=3001, spell_id=20, type=0, minlevel=1, maxlevel=255,
                      priority=3, manacost=-1, recast_delay=-1, resist_adjust=None, min_hp=0,
                      max_hp=90, bucket_name="gate", bucket_value="001", bucket_comparison=1)
        self.beta = {
            "lists": [dict(id=3016, name=None, parent_list=None), dict(id=50, name="Parent", parent_list=0),
                      dict(id=3001, name="Fixture", parent_list=50)],
            "entries": [dict(direct, id=32, npc_spells_id=50, spell_id=21), direct],
            "names": [dict(id=20, name="Example", mana=0, recast_time=2500)],
        }
        item = {k: None if v is None else str(v) for k, v in direct.items() if k not in ("id", "spell_id")}
        self.control = {
            "directory": dict(nextId="33", items=[
                dict(id="3001", name="Fixture", parent_list="50", spell_count="1"),
                dict(id="3016", name="", parent_list="0", spell_count="0"),
            ]),
            "entries": [dict(item, key={"id": "9"}, label="20", spell_name="Example",
                             spell_mana="0", spell_recast="2500"),
                        dict(item, key={"id": "32"}, label="21", npc_spells_id="50")],
        }

    def test_only_class_headers_but_all_entries(self):
        self.assertEqual(compare(self.beta, self.control), (2, 2, 1))

    def test_global_id_exhaustion(self):
        self.beta["entries"][0]["id"] = 4294967295
        self.control["entries"][1]["key"]["id"] = "4294967295"
        self.control["directory"]["nextId"] = ""
        self.assertEqual(compare(self.beta, self.control), (2, 2, 1))

    def test_duplicate_or_missing_records(self):
        for key in self.beta:
            for rows in ([], self.beta[key] + self.beta[key]):
                with self.subTest(key=key), self.assertRaises(Mismatch):
                    compare({**self.beta, key: rows}, self.control)
        for rows in ([], self.control["entries"][::-1], self.control["entries"][:1] * 2):
            with self.assertRaises(Mismatch):
                compare(self.beta, dict(self.control, entries=rows))

    def test_class_summary_and_global_suggestion(self):
        directory = self.control["directory"]
        items = directory["items"]
        for change in (dict(items=items[::-1]), dict(nextId="10"),
                       dict(items=[dict(items[0], spell_count="2"), items[1]])):
            with self.assertRaises(Mismatch):
                compare(self.beta, dict(self.control, directory={**directory, **change}))

    def test_every_projected_field_and_missing_spell(self):
        for field in self.control["entries"][0]:
            with self.subTest(field=field), self.assertRaises(Mismatch):
                altered = deepcopy(self.control)
                altered["entries"][0][field] = "changed"
                compare(self.beta, altered)
        self.control["entries"][1]["spell_name"] = None
        with self.assertRaises(Mismatch):
            compare(self.beta, self.control)

    def test_cli_does_not_echo_private_data(self):
        for value in (b"private-marker", json.dumps(self.beta).encode()):
            self.control["entries"][0]["bucket_value"] = "private-marker"
            output = io.StringIO()
            with patch("sys.argv", ["compare", "beta", "control"]), patch(
                "pathlib.Path.read_bytes", side_effect=[value, json.dumps(self.control).encode()]
            ), redirect_stdout(output), redirect_stderr(output), self.assertRaises(SystemExit) as exited:
                main()
            self.assertEqual(exited.exception.code, 1)
            self.assertNotIn("private-marker", output.getvalue())


if __name__ == "__main__":
    unittest.main()
