import unittest

from check_bot_spell_reload import verify


class BotReloadTest(unittest.TestCase):
    def test_active_identity_and_results(self):
        lines = ["QUEST PASS [6]: group: Frostvale, Skyward"]
        for level, success in [(1, False), (2, True), (2, False), (2, True), (1, False)]:
            lines += ["chat: BOT_PRESENT_23", f"chat: Cleric [#2] - Level {level}",
                      "chat: Skyward casted [True North] on Skyward." if success else
                      "chat: No bots are capable of casting [True North] on Frostvale."]
        lines.append("QUEST SUMMARY: 18 passed, 0 failed, 66 of 66 steps run")
        verify(lines)
        for index, bad in [(0, ""), (4, "chat: BOT_PRESENT_24"), (5, lines[2]),
                           (6, lines[3]), (7, ""), (-1, "QUEST FAIL")]:
            sample = lines.copy()
            sample[index] = bad
            with self.assertRaises(ValueError):
                verify(sample)
