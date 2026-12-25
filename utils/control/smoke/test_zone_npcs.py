import unittest

from compare_zone_npcs import compare


class ZoneNpcComparison(unittest.TestCase):
    def setUp(self):
        self.beta = {
            "npc_types": [{"id": 10, "name": "a guard", "level": 15},
                          {"id": 20, "name": "Guard", "level": 30},
                          {"id": 30, "name": "Scout", "level": 1}],
            "spawnentries": [{"spawngroup_id": 1, "npc_id": 10},
                             {"spawngroup_id": 2, "npc_id": 10},
                             {"spawngroup_id": 2, "npc_id": 20},
                             {"spawngroup_id": 3, "npc_id": 30}],
            "spawn_2s": [{"zone": "east", "version": 0, "spawngroup_id": 1},
                         {"zone": "east", "version": 0, "spawngroup_id": 2},
                         {"zone": "east", "version": -1, "spawngroup_id": 3}],
        }

    def test_filters_and_exact_versions(self):
        self.assertEqual(compare(self.beta, {
            "zone=east&version=0": ["20", "10"],
            "zone=east&version=0&q=guard&level=20&levelOp=ge": ["20"],
            "zone=east&version=-1": ["30"],
            "zone=east&version=1": [],
        }), (4, 4))

    def test_duplicates_missing_other_version_and_case_order(self):
        for ids in [["20", "10", "10"], ["20"], ["20", "30"], ["10", "20"]]:
            with self.subTest(ids=ids), self.assertRaises(ValueError):
                compare(self.beta, {"zone=east&version=0": ids})
