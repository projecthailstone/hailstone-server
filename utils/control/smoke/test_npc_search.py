import unittest

from compare_npc_search import compare, FIELDS


class NpcSearchComparison(unittest.TestCase):
    def setUp(self):
        row = dict.fromkeys(FIELDS, 0)
        row.update(id=9, name="Test NPC", hp=2147483647)
        self.beta = {"rows": [row], "results": {"first": [9]}}
        self.control = {"rows": [{k: str(v) for k, v in row.items()}], "results": {"first": ["9"]}}

    def test_numeric_strings_and_zero_fields(self):
        self.assertEqual(compare(self.beta, self.control), (1, 1))

    def test_empty_is_not_zero(self):
        self.control["rows"][0]["race"] = ""
        with self.assertRaises(ValueError):
            compare(self.beta, self.control)

    def test_repeated_cursor(self):
        for snapshot in (self.beta, self.control):
            snapshot["rows"] *= 2
        with self.assertRaises(ValueError):
            compare(self.beta, self.control)

    def test_missing_search_hit(self):
        self.control["results"]["first"] = []
        with self.assertRaises(ValueError):
            compare(self.beta, self.control)
