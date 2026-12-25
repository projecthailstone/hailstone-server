from contextlib import redirect_stderr, redirect_stdout
from copy import deepcopy
import io
import unittest
from unittest.mock import patch

from compare_merchants import compare, main, Mismatch, parameters


def slot(merchant, key, item):
    return dict(merchantid=merchant, slot=key, item=item, faction_required=-100, level_required=0,
                min_status=0, max_status=255, alt_currency_cost=0, classes_required=65535, probability=100,
                bucket_name="", bucket_value="", bucket_comparison=0, min_expansion=-1, max_expansion=-1,
                content_flags=None, content_flags_disabled="winter")


def entry(record, item=None, legacy=False):
    return {"row": {k: None if v is None else str(v) for k, v in record.items()},
            "name": item, "price": "103" if item else None, "icon": "7" if item else None,
            "stacksize": "20" if item else None, "readOnly": legacy}


class MerchantComparison(unittest.TestCase):
    def setUp(self):
        first = slot(5, 1, 20)
        other = slot(5, 500, 99)
        legacy = slot(12, 0, 21)
        self.beta = {
            "npc_types": [
                dict(id=12, name="Trader", merchant_id=5),
                dict(id=9, name="Keeper", merchant_id=5),
                dict(id=8, name="Candidate", merchant_id=30),
            ],
            "items": [dict(id=20, name="Tea_%", price=103, icon=7, stacksize=20),
                      dict(id=21, name="Flour", price=103, icon=7, stacksize=20)],
            "merchantlists": [legacy, other, first],
        }
        self.spawns = {
            "spawnentries": [dict(npc_id=12, spawngroup_id=7), dict(npc_id=12, spawngroup_id=1)],
            "spawn_2s": [dict(zone="West", version=0, spawngroup_id=7),
                         dict(zone="west", version=1, spawngroup_id=1),
                         dict(zone="East", version=2, spawngroup_id=1)],
        }
        npcs = [dict(id="9", name="Keeper", zones=[]), dict(id="12", name="Trader", zones=["east", "west"])]
        a = dict(id="5", count="2", npcs=npcs)
        b = dict(id="12", count="1", npcs=[])

        def result(*rows, total=None):
            return dict(total=len(rows) if total is None else total, nextId="31", items=list(rows))

        self.control = {
            "all": [a, b],
            "searches": {
                "q=5": result(a), "item=99": result(a), "item=_%25": result(a), "item=flOur": result(b),
                "q=TRAd&zone=east&version=-1&item=tea": result(a), "q=keeper&zone=west&version=0": result(),
                "zone=east&version=1": result(), "limit=1&offset=1": result(b, total=2),
            },
            "details": {
                "5": dict(id="5", npcs=npcs, nextSlot="", items=[entry(first, "Tea_%"), entry(other, legacy=True)]),
                "12": dict(id="12", npcs=[], nextSlot="1", items=[entry(legacy, "Flour", True)]),
            },
        }

    def test_counts_and_search_projection(self):
        self.assertEqual(compare(self.beta, self.spawns, self.control), (2, 2, 2, 8, 2, 3, 2, 1))

    def test_strict_by_default(self):
        del self.control["details"]["12"]
        with self.assertRaises(Mismatch):
            compare(self.beta, self.spawns, self.control)
        self.assertEqual(compare(self.beta, self.spawns, self.control, sample_details=True)[4], 1)

    def test_detects_snapshot_drift(self):
        for mutation in (
            lambda c: c["all"].reverse(),
            lambda c: c["all"][0]["npcs"][1]["zones"].pop(),
            lambda c: c["all"][0]["npcs"][0].update(name="different"),
            lambda c: c["searches"]["q=5"].update(nextId="13"),
            lambda c: c["searches"]["item=99"].update(total=True),
            lambda c: c["details"]["5"].update(nextSlot="501"),
            lambda c: c["details"]["5"]["items"][1].update(name="unknown"),
            lambda c: c["details"]["5"]["items"][1].update(readOnly=False),
            lambda c: c["details"]["5"]["items"][0].update(price="104"),
            lambda c: c["details"]["5"]["items"][0]["row"].update(content_flags=""),
            lambda c: c["details"]["12"]["items"][0].update(readOnly=False),
        ):
            candidate = deepcopy(self.control)
            mutation(candidate)
            with self.assertRaises(Mismatch):
                compare(self.beta, self.spawns, candidate)

    def test_query_validation(self):
        for query in ("q=0", "item=2147483648", "zone=missing", "q=a&q=b",
                      "offset=-1", "limit=101", "q=%00", "unexpected=1"):
            with self.assertRaises(Mismatch):
                parameters(query)

    def test_failure_does_not_disclose_inputs(self):
        logs = io.StringIO()
        with patch("sys.argv", ["compare", "private-input", "spawns", "details"]), \
             patch("pathlib.Path.read_bytes", return_value=b'{"private-name":{}, "private-name":2}'), \
             redirect_stderr(logs), redirect_stdout(logs), self.assertRaises(SystemExit) as exit_info:
            main()
        self.assertEqual(exit_info.exception.code, 1)
        self.assertNotIn("private", logs.getvalue())


if __name__ == "__main__":
    unittest.main()
