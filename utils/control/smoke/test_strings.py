from contextlib import redirect_stderr, redirect_stdout
from copy import deepcopy
import io
import json
import unittest
from unittest.mock import patch

from compare_strings import compare, main, Mismatch


def page(rows, total=None, next_cursor=None):
    return dict(table="db_str", total=len(rows) if total is None else total, next=next_cursor,
                items=[dict(key=dict(id=str(r["id"]), type=str(r["type"])), label=r["value"]) for r in rows])


class StringComparison(unittest.TestCase):
    def setUp(self):
        self.rows = [
            dict(id=1, type=6, value="Frost"),
            dict(id=2, type=0, value="Banner"),
            dict(id=2, type=6, value="Frost 1%_ é"),
        ]
        self.beta = dict(strings=self.rows[::-1])
        self.control = dict(pages=[page(self.rows)], searches={
            "type=6&q=fRosT&limit=1": page(self.rows[:1], 2, "1"),
            "type=6&q=fRosT&limit=1&after=1": page(self.rows[2:], 2),
            "q=%25_": page(self.rows[2:]), "id=1": page(self.rows[:1]),
            "q=1": page(self.rows[::2]), "id=2": page(self.rows[1:]),
            "id=2&type=0": page(self.rows[1:2]), "type=6&after=500": page([], 2),
        })
        self.export = "1^6^Frost^0\n2^0^Banner^0\n2^6^Frost 1%_ é^0".encode()

    def test_primary_key_order_independent_of_legacy_order(self):
        for order in (None, ["id", "type"], ["type", "id"]):
            if order:
                self.control["keyOrder"] = order
                self.control["pages"] = [page(sorted(self.rows, key=lambda r: (r[order[0]], r[order[1]])))]
            self.assertEqual(compare(self.beta, self.control, self.export)["legacy_bytes"], len(self.export))

    def test_multiline_and_long_labels_are_not_truncated(self):
        self.rows[1]["value"] = "é" * 18000 + "\nlast"
        self.control.update(pages=[page(self.rows)], searches={"q=last": page(self.rows[1:2])})
        self.assertEqual(compare(self.beta, self.control)["multiline"], 1)
        with self.assertRaises(Mismatch):
            compare(self.beta, self.control, self.export)
        self.control["pages"][0]["items"][1]["label"] = "é" * 18000
        with self.assertRaises(Mismatch):
            compare(self.beta, self.control)

    def test_cursor_boundaries(self):
        rows = [dict(type=0, id=i, value="fixture") for i in range(501)]
        control = dict(pages=[page(rows[:500], 501, "500"), page(rows[500:], 501)],
                       searches={"type=0&after=500": page(rows[500:], 501)})
        self.assertEqual(compare(dict(strings=rows), control)["pages"], 2)
        control["pages"][0]["next"] = "499"
        with self.assertRaises(Mismatch):
            compare(dict(strings=rows), control)

    def test_wrong_counts_keys_duplicates_and_searches(self):
        with self.assertRaises(Mismatch):
            compare(dict(strings=self.rows * 2), self.control)
        for change in (dict(table="other"), dict(total=4), dict(next="3"), dict(items=[]),
                       page(self.rows[:2] + self.rows[:1]), page(self.rows[::-1])):
            bad = deepcopy(self.control)
            bad["pages"][0].update(change)
            with self.assertRaises(Mismatch):
                compare(self.beta, bad)
        for query in ("id=2", "type=0&type=6", "id=1&limit=501", "q=missing", "id=1&ignored=0"):
            with self.assertRaises(Mismatch):
                compare(self.beta, dict(self.control, searches={query: page(self.rows[:1])}))

    def test_legacy_requires_exact_bytes(self):
        for altered in (self.export + b"\n", self.export[:-1], self.export.replace(b"\n", b"\r\n")):
            with self.assertRaises(Mismatch):
                compare(self.beta, self.control, altered)

    def test_cli_redacts_private_values(self):
        self.control["pages"][0]["items"][0]["label"] = "private-marker"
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
