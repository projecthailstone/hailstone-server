-- Slice N4 live test: take hailstone.lua out of the quest store, so only the zone can answer 0x1432.
-- Content database. Check the path first: SELECT path FROM quest_scripts WHERE path LIKE '%encounters/hailstone.lua';
-- Then #reloadquests in game (or reloadquests on the world console). script_on.sql puts it back.
UPDATE quest_scripts
SET path = 'global/encounters/hailstone.lua.n4-off', updated_by = 'n4-smoke'
WHERE path = 'global/encounters/hailstone.lua';
