import unittest

from compare_npc_emotes import compare


class EmoteComparison(unittest.TestCase):
    def setUp(self):
        self.beta = [{"id": 23, "emoteid": 701, "event_": 9, "type": 0, "text": "Hail $name"}]
        filters = {f"event_={i}": [] for i in range(9)}
        filters.update({f"type={i}": [] for i in range(4)})
        filters.update({"type=0": ["23"], "q=70": ["23"], "q=HAIL": ["23"], "emoteid=70": []})
        self.page = {"rows": [{"key": {"id": "23"}, "emoteid": "701", "event_": "9",
                               "type": "0", "label": "Hail $name"}], "filters": filters}

    def test_preserves_unknown_events_and_zero_delivery(self):
        self.assertEqual(compare(self.beta, self.page), (1, 16, {9: 1}))

    def test_hidden_or_changed_text_fails(self):
        self.page["rows"][0]["label"] = "Changed"
        with self.assertRaises(ValueError):
            compare(self.beta, self.page)

    def test_filter_coverage_required(self):
        del self.page["filters"]["event_=8"]
        with self.assertRaises(ValueError):
            compare(self.beta, self.page)

    def test_group_filter_must_be_exact(self):
        self.page["filters"]["emoteid=70"] = ["23"]
        with self.assertRaises(ValueError):
            compare(self.beta, self.page)
