"""Synthetic beta export and HS Control snapshot checks for compare_loot."""

from copy import deepcopy
import unittest

from compare_loot import compare


def strings(row):
    return {key: None if value is None else str(value) for key, value in row.items()}


class LootComparison(unittest.TestCase):
    def setUp(self):
        table = dict(id=4, name="Cache", mincash=10, maxcash=45, avgcoin=25, content_flags=None)
        other = dict(table, id=8, name="Reserve")
        shared = dict(id=12, name="Supplies")
        exclusive = dict(id=14, name="Equipment")
        first = dict(loottable_id=4, lootdrop_id=12, multiplier=2, probability=65.125)
        second = dict(first, lootdrop_id=14)
        missing = dict(first, lootdrop_id=19)
        reused = dict(first, loottable_id=8)
        tea = dict(lootdrop_id=12, item_id=21, chance=150.125, disabled_chance=0.25,
                   item_charges=2, multiplier=1, npc_min_level=5, npc_max_level=0)
        orphan = dict(tea, item_id=99)
        shield = dict(tea, lootdrop_id=14, item_id=24, chance=40)
        self.beta = {
            "loottables": [other, table],
            "lootdrops": [exclusive, shared],
            "loottable_entries": [missing, second, reused, first],
            "lootdrop_entries": [orphan, shield, tea],
            "items": [dict(id=24, name="Shield", icon=None), dict(id=21, name="Tea_%", icon=57)],
            "npc_types": [dict(id=7, name="Guard", level=10, race=1, loottable_id=4)],
            "global_loots": [dict(id=1, loottable_id=4), dict(id=2, loottable_id=10)],
        }
        a = dict(id="4", name="Cache", drops="3", npcs="1", mincash="10", maxcash="45")
        b = dict(id="8", name="Reserve", drops="1", npcs="0", mincash="10", maxcash="45")

        def result(*rows, total=None):
            # Include the dangling global table and missing drop in suggested IDs.
            return dict(total=len(rows) if total is None else total, nextId="11", nextDrop="20", items=list(rows))

        common = dict(entry=strings(first), lootdrop=strings(shared), uses="2", items=[
            dict(entry=strings(tea), name="Tea_%", icon="57"),
            dict(entry=strings(orphan), name=None, icon=None),
        ])
        self.control = {
            "all": [a, b],
            "searches": {
                "q=cache&drop=Supplies&item=tea": result(a),
                "drop=Supplies&item=Shield": result(),
                "drop=14&item=21": result(),
                "drop=12&item=99": result(a, b),
                "drop=19": result(a),
                "item=_%25": result(a, b),
                "limit=1&offset=1": result(b, total=2),
            },
            "choices": {
                "kind=drop&q=12": dict(total=1, items=[dict(id="12", name="Supplies", uses="2", icon=None)]),
                "kind=item&q=tea": dict(total=1, items=[dict(id="21", name="Tea_%", uses="1", icon="57")]),
                "kind=item&limit=1&offset=1": dict(total=2, items=[dict(id="24", name="Shield", uses="1", icon=None)]),
            },
            "details": {
                "4": dict(id="4", loottable=strings(table), globals="1",
                          npcs=[dict(id="7", name="Guard", level="10", race="1")], drops=[
                              common,
                              dict(entry=strings(second), lootdrop=strings(exclusive), uses="1",
                                   items=[dict(entry=strings(shield), name="Shield", icon=None)]),
                              dict(entry=strings(missing), lootdrop=None, uses="1", items=[]),
                          ]),
                "8": dict(id="8", loottable=strings(other), globals="0", npcs=[],
                          drops=[dict(deepcopy(common), entry=strings(reused))]),
            },
        }

    def test_inventory_and_rounded_weight_above_100(self):
        self.control["details"]["4"]["drops"][0]["items"][0]["entry"]["chance"] = "150.1251"
        self.assertEqual(compare(self.beta, self.control), (2, 7, 3, 2, 4, 5))

    def test_drop_and_item_must_match_the_same_link(self):
        for query in ("drop=Supplies&item=Shield", "drop=14&item=21"):
            candidate = deepcopy(self.control)
            candidate["searches"][query].update(total=1, items=candidate["all"][:1])
            with self.subTest(query=query), self.assertRaises(ValueError):
                compare(self.beta, candidate)

    def test_duplicate_keys(self):
        for section in ("loottables", "lootdrops", "items", "loottable_entries", "lootdrop_entries", "npc_types"):
            candidate = deepcopy(self.beta)
            candidate[section].append(candidate[section][0].copy())
            with self.subTest(section=section), self.assertRaisesRegex(ValueError, "[Dd]uplicate"):
                compare(candidate, self.control)

    def test_summary_and_selector_mismatches(self):
        for mutate in (
            lambda c: c["all"].reverse(),
            lambda c: c["searches"]["drop=19"].update(nextDrop="15"),
            lambda c: c["searches"]["drop=19"].update(nextId="9"),
            lambda c: c["choices"]["kind=drop&q=12"]["items"][0].update(uses="1"),
            lambda c: c["choices"]["kind=item&q=tea"]["items"][0].update(uses="2"),
        ):
            candidate = deepcopy(self.control)
            mutate(candidate)
            with self.subTest(line=mutate.__code__.co_firstlineno), self.assertRaises(ValueError):
                compare(self.beta, candidate)

    def test_detail_drift(self):
        for mutate in (
            lambda d: d.update(globals="0"),
            lambda d: d["npcs"][0].update(name="Other"),
            lambda d: d["loottable"].update(content_flags=""),
            lambda d: d["loottable"].pop("avgcoin"),
            lambda d: d["drops"].pop(),
            lambda d: d["drops"].reverse(),
            lambda d: d["drops"][0].update(uses="1"),
            lambda d: d["drops"][0]["entry"].update(probability="60"),
            lambda d: d["drops"][0]["items"].pop(),
            lambda d: d["drops"][0]["items"][0].update(icon="58"),
            lambda d: d["drops"][0]["items"][0]["entry"].update(chance="100"),
            lambda d: d["drops"][0]["items"][0]["entry"].update(disabled_chance="nan"),
            lambda d: d["drops"][0]["items"][1].update(name="Unknown"),
            lambda d: d["drops"][2].update(lootdrop=dict(id="19", name="Missing")),
        ):
            candidate = deepcopy(self.control)
            mutate(candidate["details"]["4"])
            with self.subTest(line=mutate.__code__.co_firstlineno), self.assertRaises(ValueError):
                compare(self.beta, candidate)


if __name__ == "__main__":
    unittest.main()
