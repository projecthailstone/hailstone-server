from contextlib import redirect_stderr, redirect_stdout
from copy import deepcopy
import io
import json
import unittest
from unittest.mock import patch

from compare_spawns import compare, main, Mismatch


def npc(key, name):
    return {"id": key, "name": name, "level": 10, "class": 1, "race": 2}


def summary(key, name, groups, zones):
    return {"id": str(key), "name": name, "level": "10", "class": "1", "race": "2",
            "groups": groups, "zones": zones}


def row(record):
    keys = {"npc_id": "npcID", "spawngroup_id": "spawngroupID"}
    return {keys.get(k, k): None if v is None else str(v) for k, v in record.items()}


class SpawnComparison(unittest.TestCase):
    def setUp(self):
        group = dict(id=2, name="Camp", spawn_limit=1, dist=12.5, max_x=50, min_x=-12,
                     max_y=16, min_y=1, delay=500, mindelay=200, despawn=0, despawn_timer=5, wp_spawns=0)
        empty = dict(group, id=10, name="Empty")
        entry = dict(spawngroup_id=2, npc_id=5, chance=35, condition_value_filter=1,
                     min_time=0, max_time=0, min_expansion=-1, max_expansion=4,
                     content_flags=None, content_flags_disabled="")
        sibling = dict(entry, npc_id=12, chance=65)
        missing = dict(entry, npc_id=99, chance=0)
        point = dict(id=1, spawngroup_id=2, zone="Hill", version=-1, x=1234.564, y=-23,
                     z=4, heading=65.2, respawntime=600, variance=5, pathgrid=0,
                     path_when_zone_idle=0, _condition=0, cond_value=1, animation=1,
                     min_expansion=-1, max_expansion=-1, content_flags="demo", content_flags_disabled=None)
        second = dict(point, id=8, version=1, zone="hill")
        third = dict(point, id=17, zone="bay")
        self.beta = {
            "npc_types": [npc(12, "Guard5"), npc(5, "Guard%"), npc(6, "Absent")],
            "spawngroups": [empty, group],
            "spawnentries": [missing, sibling, entry, dict(entry, spawngroup_id=10)],
            "spawn_2s": [third, second, point],
        }
        main_group = {
            "group": row(group),
            "entries": [{"row": row(entry), "name": "Guard%"}, {"row": row(sibling), "name": "Guard5"},
                        {"row": row(missing), "name": None}],
            "points": [dict(row(point), x="1234.56"), row(second), row(third)],
        }
        no_points = {"group": row(empty), "points": [],
                     "entries": [{"row": row(dict(entry, spawngroup_id=10)), "name": "Guard%"}]}
        first = summary(5, "Guard%", ["2", "10"], ["bay", "hill"])
        last = summary(12, "Guard5", ["2"], ["bay", "hill"])
        self.control = {
            "searches": {
                "": dict(total=2, items=[first, last]),
                "zones=empty,bay&offset=1&limit=1&spawned=1": dict(total=2, items=[last]),
                "q=5": dict(total=1, items=[first]),
                "q=gUaRd%25": dict(total=1, items=[first]),
                "spawned=0&offset=1&limit=1": dict(total=3, items=[summary(6, "Absent", [], [])]),
                "offset=2": dict(total=2, items=[]),
            },
            "details": {
                "npc=5": dict(items=[main_group, no_points]),
                "group=2": dict(items=[main_group]),
                "npc=6": dict(items=[]),
            },
        }

    def test_group_and_npc_queries(self):
        self.assertEqual(compare(self.beta, self.control), (6, 3, 2, 4, 3))

    def test_search_counts_projection_and_order(self):
        for change in ("count", "order", "zones", "groups", "class"):
            broken = deepcopy(self.control)
            page = broken["searches"][""]
            if change == "count":
                page["total"] = "2"
            elif change == "order":
                page["items"].reverse()
            else:
                page["items"][0][change] = ""
            with self.subTest(change=change), self.assertRaises(Mismatch):
                compare(self.beta, broken)

    def test_no_hidden_or_duplicate_siblings(self):
        entries = self.control["details"]["npc=5"]["items"][0]["entries"]
        removed = entries.pop()
        with self.assertRaises(Mismatch):
            compare(self.beta, self.control)
        entries.append(removed)
        self.beta["spawnentries"].append(dict(self.beta["spawnentries"][0]))
        with self.assertRaises(Mismatch):
            compare(self.beta, self.control)

    def test_complete_row_and_exact_non_float_columns(self):
        card = self.control["details"]["group=2"]["items"][0]
        for target in (card["group"], card["entries"][0]["row"], card["points"][0]):
            for field in list(target):
                original = target.pop(field)
                with self.subTest(field=field), self.assertRaises(Mismatch):
                    compare(self.beta, self.control)
                target[field] = original
        for field, replacement in (("version", "-1.0"), ("x", "1234.59"), ("heading", "nan"),
                                   ("content_flags_disabled", ""), ("spawngroupID", "10")):
            old = card["points"][0][field]
            card["points"][0][field] = replacement
            with self.subTest(field=field), self.assertRaises(Mismatch):
                compare(self.beta, self.control)
            card["points"][0][field] = old

    def test_point_order_and_linked_name(self):
        card = self.control["details"]["group=2"]["items"][0]
        card["points"].reverse()
        with self.assertRaises(Mismatch):
            compare(self.beta, self.control)
        card["points"].reverse()
        card["entries"][-1]["name"] = "Unexpected"
        with self.assertRaises(Mismatch):
            compare(self.beta, self.control)

    def test_cli_errors_redact_private_values(self):
        self.beta["spawnentries"][0]["npc_id"] = "private-marker"
        output = io.StringIO()
        with patch("sys.argv", ["compare", "beta", "control"]), patch(
            "pathlib.Path.read_bytes", side_effect=[json.dumps(self.beta).encode(), json.dumps(self.control).encode()]
        ), redirect_stdout(output), redirect_stderr(output), self.assertRaises(SystemExit) as exited:
            main()
        self.assertEqual(exited.exception.code, 1)
        self.assertNotIn("private-marker", output.getvalue())


if __name__ == "__main__":
    unittest.main()
