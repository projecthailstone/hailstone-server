from contextlib import redirect_stderr, redirect_stdout
from copy import deepcopy
import io
import json
import unittest
from unittest.mock import patch

from compare_tasks import ACTIVITY, TASK, Mismatch, compare, main


class TaskComparison(unittest.TestCase):
    def setUp(self):
        first = dict(dict.fromkeys(TASK, 0), id=3, type=1, title="Guard_%", reward_id_list=None)
        second = dict(first, id=12, title="Guard 3", enabled=1)
        activity = dict(dict.fromkeys(ACTIVITY, 0), taskid=3, activityid=0, req_activity_id=-1,
                        item_id_list=None, min_x=1.234567)
        followup = dict(activity, activityid=1, req_activity_id=0)
        self.beta = dict(tasks=[second, first], task_activities=[followup, activity],
                         tasksets=[dict(id=2, taskid=3), dict(id=2, taskid=0)],
                         restrictions=dict(supported=False, allowed_classes=0))
        a = dict(id="3", title="Guard_%", type="1", enabled="0", activities="2")
        b = dict(id="12", title="Guard 3", type="1", enabled="1", activities="0")
        row = dict(dict.fromkeys(TASK, "0"), id="3", type="1", title="Guard_%", reward_id_list=None)
        child = dict(dict.fromkeys(ACTIVITY, "0"), taskid="3", req_activity_id="-1",
                     item_id_list=None, min_x="1.23457")
        self.hs = dict(all=[a, b], details={
            "3": dict(row=row, activities=[child, dict(child, activityid="1", req_activity_id="0")],
                      sets=[dict(id="2", taskid="3")], classRestrictions=False),
            "12": dict(row=dict(row, id="12", title="Guard 3", enabled="1"), activities=[],
                       sets=[], classRestrictions=False)}, searches={
            "q=3&offset=1&limit=1": dict(total=2, items=[b], nextId="13"),
            "q=GUARD_%25": dict(total=1, items=[a], nextId="13"),
            "q=missing": dict(total=0, items=[], nextId="13")})

    def test_full_snapshot(self):
        self.assertEqual(compare(self.beta, self.hs), (2, 2, 1, 3))

    def test_inconsistent_snapshots(self):
        for path, value in [
            (("details", "3", "row", "reward_id_list"), ""),
            (("details", "3", "classRestrictions"), True),
            (("details", "3", "activities", 0, "min_x"), "1.24"),
            (("details", "3", "activities", 1, "req_activity_id"), "-1"),
            (("details", "3", "sets", 0, "id"), "7"),
            (("all", 0, "activities"), 2),
            (("searches", "q=missing", "nextId"), "1"),
        ]:
            with self.subTest(path):
                hs = deepcopy(self.hs)
                node = hs
                for key in path[:-1]:
                    node = node[key]
                node[path[-1]] = value
                with self.assertRaises(Mismatch):
                    compare(self.beta, hs)

    def test_children_and_coverage(self):
        for change in (lambda b, h: h["details"].pop("12"),
                       lambda b, h: h["details"]["3"]["activities"].reverse(),
                       lambda b, h: b["task_activities"].append(b["task_activities"][0]),
                       lambda b, h: b["tasksets"].append(dict(id=1, taskid=4))):
            b, h = deepcopy(self.beta), deepcopy(self.hs)
            change(b, h)
            with self.assertRaises(Mismatch):
                compare(b, h)

    def test_no_record_data_in_errors(self):
        output = io.StringIO()
        self.hs["details"]["3"]["activities"][0]["min_x"] = "private"
        with patch("sys.argv", ["compare", "beta", "control"]), patch("pathlib.Path.read_bytes",
                side_effect=[json.dumps(self.beta), json.dumps(self.hs)]), redirect_stdout(output), \
                redirect_stderr(output), self.assertRaises(SystemExit):
            main()
        self.assertNotIn("private", output.getvalue())


if __name__ == "__main__":
    unittest.main()
