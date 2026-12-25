from contextlib import redirect_stderr, redirect_stdout
from copy import deepcopy
import io
import json
import unittest
from unittest.mock import patch

from compare_auras import compare, main, Mismatch


class AuraComparison(unittest.TestCase):
    def setUp(self):
        aura = dict(type=5, name="Shield", npc_type=7, spell_id=9, distance=60, aura_type=0,
                    spawn_type=0, movement=1, duration=15, icon=-1, cast_time=2)
        stage = dict(id=22, item_evo_id=12, item_evolve_level=1, item_id=54,
                     type=4, sub_type="2.11", required_amount=9007199254740993)
        effects = {f"effectid_{i}": 0 for i in range(1, 13)}
        self.beta = {
            "auras": [dict(aura, type=9, spell_id=12, npc_type=8), aura],
            "stages": [stage, dict(stage, id=6, item_id=98, item_evolve_level=2)],
            "spells": [dict(effects, id=5, name="Caster", new_icon=15, effectid_12=351),
                       dict(effects, id=9, name="Effect", new_icon=17)],
            "npcs": [dict(id=7, name="Keeper")],
            "items": [dict(id=54, name="Ring", evoitem=1, evoid=12, evolvinglevel=1, evomax=2)],
        }
        direct = {k: str(v) for k, v in aura.items()}
        detail = {k: str(v) for k, v in stage.items() if k != "id"}
        self.control = {
            "auras": [
                dict(direct, casting_name="Caster", spell_name="Effect", npc_name="Keeper",
                     new_icon="17", cast_persistent="1", effect_persistent="0"),
                dict(direct, type="9", spell_id="12", npc_type="8", casting_name="Effect",
                     spell_name=None, npc_name=None, new_icon=None, cast_persistent="0", effect_persistent="0"),
            ],
            "stages": [
                dict(detail, key={"id": "6"}, label="98", item_id="98", item_evolve_level="2"),
                dict(detail, key={"id": "22"}, label="54", item_name="Ring"),
            ],
        }

    def test_joins_and_numeric_sort(self):
        self.assertEqual(compare(self.beta, self.control), dict(
            auras=2, casting_spells=2, effect_spells=1, npcs=1, chains=1, stages=2,
            linked_items=1, missing_items=1, beta_matching_item_metadata=1, beta_mismatched_item_metadata=0,
            persistent_casts=1, persistent_effects=0))

    def test_persistent_effect_on_each_side(self):
        self.beta["spells"][1]["effectid_1"] = 351
        with self.assertRaises(Mismatch):
            compare(self.beta, self.control)
        self.control["auras"][0]["effect_persistent"] = "1"
        self.control["auras"][1]["cast_persistent"] = "1"
        compare(self.beta, self.control)

    def test_nullable_stages_and_missing_item_omit_name(self):
        self.beta["stages"][1]["sub_type"] = None
        self.control["stages"][0]["sub_type"] = None
        compare(self.beta, self.control)
        self.control["stages"][0]["item_name"] = None
        with self.assertRaises(Mismatch):
            compare(self.beta, self.control)

    def test_duplicate_keys_and_incomplete_inputs(self):
        for key, values in self.beta.items():
            for rows in ([], values + values):
                with self.subTest(key=key), self.assertRaises(Mismatch):
                    compare({**self.beta, key: rows}, self.control)
        for key, values in self.control.items():
            for rows in (values[:1], values[::-1], values[:1] * 2):
                with self.subTest(key=key), self.assertRaises(Mismatch):
                    compare(self.beta, {**self.control, key: rows})

    def test_every_field_is_compared(self):
        for key, index in (("auras", 0), ("stages", 1)):
            for field in self.control[key][index]:
                with self.subTest(key=key, field=field), self.assertRaises(Mismatch):
                    bad = deepcopy(self.control)
                    bad[key][index][field] = "changed"
                    compare(self.beta, bad)

    def test_beta_metadata_count_is_independent(self):
        self.beta["items"][0]["evomax"] = 3
        self.assertEqual(compare(self.beta, self.control)["beta_matching_item_metadata"], 0)

    def test_cli_discloses_no_values_or_paths(self):
        self.control["auras"][0]["spell_name"] = "private-marker"
        for source in (json.dumps(self.beta).encode(), b"private-marker"):
            output = io.StringIO()
            with patch("sys.argv", ["compare", "private-marker", "control"]), patch(
                "pathlib.Path.read_bytes", side_effect=[source, json.dumps(self.control).encode()]
            ), redirect_stdout(output), redirect_stderr(output), self.assertRaises(SystemExit) as exited:
                main()
            self.assertEqual(exited.exception.code, 1)
            self.assertNotIn("private-marker", output.getvalue())


if __name__ == "__main__":
    unittest.main()
