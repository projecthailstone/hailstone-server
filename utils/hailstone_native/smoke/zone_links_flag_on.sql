-- Slice N6 live test, the database holding content_flags (PLAYER role): the probe flag enabled. The zones read it
-- at the next #reload content_flags, which zone_links.quest says.
UPDATE content_flags SET enabled = 1 WHERE flag_name = 'hs_n6_probe';
