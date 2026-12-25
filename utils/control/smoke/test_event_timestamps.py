"""Guard the four ETL entry builders against NULL retention timestamps."""

from pathlib import Path
import re
import unittest


SOURCE = Path(__file__).resolve().parents[3] / "common/events/player_event_logs.cpp"


class EventTimestamps(unittest.TestCase):
    def test_children_inherit_event_time_before_enqueue(self):
        # A default-initialized timestamp becomes SQL NULL in both generated
        # repositories. Cleanup compares each entry's own created_at to a cutoff.
        source = re.sub(r"//[^\n]*|/\*.*?\*/", "", SOURCE.read_text(), flags=re.S)
        for items, queue in (
            ("handin_items", "npc_handin_entries"),
            ("return_items", "npc_handin_entries"),
            ("character_1_give_items", "trade_entries"),
            ("character_2_give_items", "trade_entries"),
        ):
            with self.subTest(items=items):
                bodies = re.findall(
                    rf"for\s*\([^)]*:\s*in\.{items}\s*\)\s*\{{(.*?)^\s*\}}",
                    source, re.M | re.S,
                )
                self.assertEqual(len(bodies), 1)
                before, push, _ = re.sub(r"\s+", "", bodies[0]).partition(
                    f"etl_queues.{queue}.push_back(entry);"
                )
                self.assertTrue(push)
                self.assertEqual(re.findall(r"entry\.created_at=([^;]*);", before), ["r.created_at"])


if __name__ == "__main__":
    unittest.main()
