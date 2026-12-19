-- Slice R3c, live (docs/server/content-registry.md slice 3c): server-only edits an apply takes while the server
-- runs. Run on the content database before server_edit.quest (through server.sh); items_restore.sql undoes it.
-- Item 1001 is a Cloth Cap in stock data; item 1040000 and spell 44994 must not be in their tables (an INSERT then
-- fails; retired is fine), and no content row may name spell 44994 (its retirement is then refused).
-- The new spell is a copy of spell 3 (Summon Corpse) under another id.
CREATE TEMPORARY TABLE hs_registry_smoke AS SELECT * FROM items WHERE id = 1001;
UPDATE hs_registry_smoke SET id = 1040000, Name = 'Registry Test Item';
INSERT INTO items SELECT * FROM hs_registry_smoke;
DROP TEMPORARY TABLE hs_registry_smoke;
UPDATE items SET Name = 'Registry Test Cap', hp = hp + 50 WHERE id = 1001;
CREATE TEMPORARY TABLE hs_registry_smoke_spell AS SELECT * FROM spells_new WHERE id = 3;
UPDATE hs_registry_smoke_spell SET id = 44994, name = 'Registry Test Spell';
INSERT INTO spells_new SELECT * FROM hs_registry_smoke_spell;
DROP TEMPORARY TABLE hs_registry_smoke_spell;
