-- Slice N7a: retire one illusion kit (the Aery Elemental, 7389), not applied. Run on the content database while
-- the server is up (a zone process that starts after this and before the apply leaves the edited row out until
-- the apply, by design). kits_restore.sql undoes it.
UPDATE hs_fellowship_kits SET enabled = 0 WHERE kit_id = 7389;
