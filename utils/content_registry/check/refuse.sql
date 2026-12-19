-- Slice R3b, live (docs/server/content-registry.md, slice 3b): an item edit made after world booted names a
-- spell that does not exist, so #content check refuses it. Spell 44999 is past the stock spells table (highest id
-- 42602). Run by check.sh on the content database while the servers run, after world booted (the edit must not be
-- in world's boot baseline). check.sh saves item 1001's clickeffect before and puts that value back after.
UPDATE items SET clickeffect = 44999 WHERE id = 1001;
