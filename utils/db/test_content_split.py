import unittest

from content_split import generate, inventory, literals


class ContentSplit(unittest.TestCase):
    def setUp(self):
        self.tables = inventory()
        self.present = self.tables | {'account', 'character_data', 'inventory', 'object_contents',
                                     'zone_flags', 'data_buckets', 'hs_zone_owner', 'hs_audit_log',
                                     'respawn_times', 'faction_values', 'hs_migrations_applied'}

    def test_role_boundaries(self):
        self.assertTrue({'find_locations', 'first_use_alerts', 'hs_content_feed', 'hs_quest_rule',
                         'hs_change_sets', 'quest_scripts', 'merc_types', 'bot_spells_entries'} <= self.tables)
        sql = generate('apply', 'player', 'content', self.present)
        self.assertEqual(sql.count('RENAME TABLE'), 1)
        self.assertEqual(sql.count('SQL SECURITY INVOKER VIEW'), len(self.tables))
        for t in self.present - self.tables:
            self.assertNotIn(f'`{t}`', sql)
        self.assertNotIn('DROP TABLE', sql)
        self.assertLess(sql.index('SIGNAL'), sql.index('RENAME TABLE'))

    def test_inverse_and_optional_tables(self):
        present = self.present - {'merc_types'}
        forward = generate('apply', 'p', 'c', present)
        undo = generate('undo', 'p', 'c', present)
        self.assertNotIn('`merc_types`', forward + undo)
        self.assertLess(undo.index('DROP VIEW IF EXISTS'), undo.index('RENAME TABLE'))
        for t in self.tables & present:
            self.assertIn(f'`p`.`{t}` TO `c`.`{t}`', forward)
            self.assertIn(f'`c`.`{t}` TO `p`.`{t}`', undo)

    def test_rejections(self):
        for p, c in [('same', 'SAME'), ('', 'c'), ('a.b', 'c'), ('p', 'x`'), ('p', 'x' * 65)]:
            with self.assertRaises(ValueError):
                generate('apply', p, c, self.present)
        with self.assertRaises(ValueError):
            generate('apply', 'p', 'c', self.present - {'items'})
        with self.assertRaises(ValueError):
            literals('"zone", other_list()')


if __name__ == '__main__':
    unittest.main()
