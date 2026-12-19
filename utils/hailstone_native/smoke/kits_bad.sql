-- Slice N7a: a kit in a category that is not a row (2). #content apply must refuse it (kits_bad.quest).
-- kits_restore.sql undoes it.
UPDATE hs_fellowship_kits SET category_id = 2 WHERE kit_id = 7389;
