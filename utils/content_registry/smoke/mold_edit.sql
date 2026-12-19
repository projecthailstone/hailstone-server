-- Wave 4's manual check of slice R3c (Client::m_summon_held, content-registry.md slice 3c): a retired item a player
-- holds comes back from a transformation mold. This makes item 1040002, "Registry Mold Blade", a copy of the lowest
-- id one-hand slashing weapon (itemtype 0) that is neither no-drop nor no-rent nor lore; mold.sh summons it with a
-- transformation mold for one-hand slashers (bagtype 55, charmfile ITEMTransfig1HS), then mold_retire.sql retires it.
-- Item 1040002 must not be in the table (retired is fine).
CREATE TEMPORARY TABLE hs_registry_mold AS
  SELECT * FROM items WHERE itemtype = 0 AND nodrop <> 0 AND norent <> 0 AND loregroup = 0 AND id < 1000000
  ORDER BY id LIMIT 1;
-- Any class, race and deity may wield it from level 1 in the primary hand: mold_before.quest equips it there to free
-- the cursor for the mold (a summoned item queued behind a full cursor never reaches the client).
UPDATE hs_registry_mold SET id = 1040002, Name = 'Registry Mold Blade', lore = 'Registry Mold Blade',
  classes = 65535, races = 65535, deity = 0, reqlevel = 0, reclevel = 0, slots = slots | 8192;
INSERT INTO items SELECT * FROM hs_registry_mold;
DROP TEMPORARY TABLE hs_registry_mold;
-- the mold mold.sh summons (printed for the record)
SELECT id AS mold_id, Name AS mold_name FROM items
  WHERE bagtype = 55 AND LOWER(charmfile) = 'itemtransfig1hs' ORDER BY id LIMIT 1;
