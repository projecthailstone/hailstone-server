-- Slice N4 live test: put hailstone.lua back (undoes script_off.sql). Content database; then #reloadquests.
UPDATE quest_scripts
SET path = 'global/encounters/hailstone.lua', updated_by = 'n4-smoke'
WHERE path = 'global/encounters/hailstone.lua.n4-off';
