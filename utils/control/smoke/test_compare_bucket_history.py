import unittest
from unittest.mock import Mock, call
from compare_bucket_history import capture, verify, exercise_player_read


class TestCaptureVerify(unittest.TestCase):
    def setUp(self):
        self.events = [
            {"id": i, "user_id": 1, "event_name": f"DATA_BUCKET_{a.upper()}",
             "data": {"action": a, "reason": f"fixture {a}"},
             "created_at": "2024-06-01T12:00:00Z"}
            for i, a in ((3, "delete"), (2, "update"), (1, "create"))]
        self.rows = [
            {"id": str(e["id"]), "actor": "Spire user #1", "action": e["event_name"],
             "at": "2024-06-01 12:00:00", "reason": e["data"]["reason"],
             "result": "Spire"} for e in self.events]

    def test_nonempty_fixture_stops_before_writes(self):
        beta = Mock(side_effect=[{"total": 1}])
        with self.assertRaisesRegex(AssertionError, "empty bucket table"):
            capture(beta)
        self.assertEqual(beta.call_args_list,
                         [call("GET", "data-bucket-editor/buckets")])

    def test_altered_create_reason_fails(self):
        self.events[2]["data"]["reason"] = "altered"
        record = {"id": 1, "key": "fixture_bucket", "value": "marker_v1"}
        beta = Mock(side_effect=[
            {"total": 0}, {}, {"bucket": record}, {},
            {"bucket": {**record, "value": "marker_v2"}},
            {}, {}, {"bucket": {**record, "value": "marker_v2"}},  # 409, 400, reload
            {}, {},  # successful DELETE, 404
            {"data": self.events, "total": 3}])
        with self.assertRaisesRegex(AssertionError, "reason mismatch"):
            capture(beta)
        self.assertEqual(beta.call_count, 11)

    def test_verify_rejects_extra_fields_order_and_leak(self):
        good = {"rows": self.rows, "next": ""}
        extra = [{**self.rows[0], "extra": 1}, *self.rows[1:]]
        cases = (
            [{"rows": extra, "next": ""}],
            [{"rows": self.rows[::-1], "next": ""}],
            [good, {"rows": self.rows[:1], "next": ""}])
        for responses in cases:
            api = Mock(side_effect=responses)
            with self.assertRaisesRegex(AssertionError, "history mismatch"):
                verify(api, self.rows)
            self.assertEqual(api.call_count, len(responses))



class TestPlayerRead(unittest.TestCase):
    def test_matching_seed(self):
        br={"id":7001,"key":"fixture_shared","value":"marker_shared","expires":0,
            "scope_kind":"global","permanent":True}
        row={"id":"7001","key":"fixture_shared","account":"","character":"","npc":"",
             "bot":"","zone":"","instance":"","scope":"global","state":"permanent",
             "expires":"","bytes":"13"}
        beta=Mock(side_effect=[{"data":[br],"total":1},{"bucket":br}])
        api=Mock(side_effect=[{"rows":[row],"summary":{}},{"value":"marker_shared"}])
        result=exercise_player_read(api,beta)
        self.assertEqual(result["id"],"7001")
        self.assertEqual(beta.call_count,2)
        self.assertEqual(api.call_count,2)

    def test_wrong_id_rejected(self):
        br={"id":7002,"key":"fixture_shared","value":"marker_shared","expires":0,
            "scope_kind":"global","permanent":True}
        beta=Mock(return_value={"data":[br],"total":1})
        with self.assertRaisesRegex(AssertionError,"player ID"):
            exercise_player_read(Mock(),beta)


if __name__ == "__main__":
    unittest.main()
