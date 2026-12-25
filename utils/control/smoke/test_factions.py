from contextlib import redirect_stderr, redirect_stdout
from copy import deepcopy
import io
import json
import unittest
from unittest.mock import patch

from compare_factions import compare, main, Mismatch


class FactionComparison(unittest.TestCase):
    def setUp(self):
        player = dict(id=2, name="Ward_%", base=-50)
        template = dict(id=2, name="Town", primaryfaction=2, ignore_primary_assist=1)
        self.beta = dict(
            player=[dict(id=0), dict(**player, modifier_count=1, npc_template_count=1,
                                    npc_standing_count=1, item_reference_count=1, task_reference_count=2)],
            npc=[dict(id=2, name="Town", primary_faction=2, primary_name="Ward_%",
                      ignore_primary_assist=True, entry_count=1, npc_count=1)],
            faction_lists=[dict(id=0, name="None", base=0), player],
            npc_factions=[template],
            items=[dict(id=4, name="Book", factionmod1=2, factionmod2=2, factionmod3=0, factionmod4=0)],
            npc_types=[dict(id=5, name="Guard", level=1, race=2, npc_faction_id=2, **{"class": 3})],
            faction_list_mods=[dict(id=9, faction_id=2, mod_name="c1", mod=-2)],
            npc_faction_entries=[dict(npc_faction_id=2, faction_id=2, value=-25, npc_value=-1, temp=3)],
            faction_base_data=[dict(client_faction_id=2, min=-100, max=300, unk_hero_1=None,
                                    unk_hero_2=0, unk_hero_3=1)],
            faction_associations=[dict(id=2, **{f"id_{i}": 2 for i in range(1, 11)})],
            tasks=[dict(id=1, title="Win", faction_amount=-1, faction_reward=2),
                   dict(id=2, title="Lose", faction_amount=0, faction_reward=2)])
        p = dict(row=dict(id="2", name="Ward_%", base="-50"), primaryName="",
                 counts=dict(primary="1", modifiers="1", standings="1", items="1", tasks="1"))
        n = dict(row=dict(id="2", name="Town", primaryfaction="2", ignore_primary_assist="1"),
                 primaryName="Ward_%", counts=dict(entries="1", npcs="1", tasks="1"))
        pd = dict(p, counts=dict(p["counts"], associations="1"),
                  tasks=[dict(id="1", name="Win", extra="")], items=[dict(id="4", name="Book", extra="")],
                  templates=[dict(id="2", name="Town", extra="both")],
                  modifiers=[dict(id="9", faction_id="2", mod_name="c1", mod="-2")],
                  base=dict(client_faction_id="2", min="-100", max="300",
                            unk_hero1=None, unk_hero2="0", unk_hero3="1"))
        nd = dict(n, tasks=[dict(id="2", name="Lose", extra="")],
                  npcs=[dict(id="5", name="Guard", level="1", race="2", **{"class": "3"})],
                  entries=[dict(row=dict(npc_faction_id="2", faction_id="2", value="-25",
                                         npc_value="-1", temp="3"), name="Ward_%")])
        self.hs = dict(player=[p], npc=[n], details=dict(player={"2": pd}, npc={"2": nd}), searches={
            "kind=player&q=ward_%25": dict(total=1, nextId="1", nextMod="10", items=[p]),
            "kind=npc&q=2&limit=1&offset=1": dict(total=1, nextId="1", nextMod="", items=[])})

    def test_differences(self):
        self.assertEqual(compare(self.beta, self.hs), (1, 1, 2, 2))

    def test_mismatches(self):
        for path in (("player", 0, "counts", "tasks"), ("npc", 0, "primaryName"),
                     ("details", "player", "2", "base", "unk_hero1"),
                     ("details", "player", "2", "templates", 0, "extra"),
                     ("details", "player", "2", "counts", "associations"),
                     ("details", "npc", "2", "entries", 0, "row", "temp"),
                     ("details", "npc", "2", "tasks", 0, "name"),
                     ("details", "npc", "2", "npcs"),
                     ("details", "npc", "2", "npcs", 0, "race"),
                     ("details", "player", "2", "items", 0, "name"),
                     ("searches", "kind=player&q=ward_%25", "nextMod")):
            with self.subTest(path):
                hs = deepcopy(self.hs)
                node = hs
                for key in path[:-1]:
                    node = node[key]
                node[path[-1]] = [] if path[-1] == "npcs" else "bad"
                with self.assertRaises(Mismatch):
                    compare(self.beta, hs)

    def test_private_error(self):
        output = io.StringIO()
        self.hs["npc"][0]["row"]["name"] = "private"
        with patch("sys.argv", ["compare", "beta", "hs"]), patch("pathlib.Path.read_bytes",
                side_effect=[json.dumps(self.beta), json.dumps(self.hs)]), redirect_stdout(output), \
                redirect_stderr(output), self.assertRaises(SystemExit):
            main()
        self.assertNotIn("private", output.getvalue())


if __name__ == "__main__":
    unittest.main()
