-- Slice N7a: undoes kits_edit.sql and kits_bad.sql. Run on the content database, then kits_restore.quest.
UPDATE hs_fellowship_kits SET enabled = 1, category_id = 6 WHERE kit_id = 7389;
