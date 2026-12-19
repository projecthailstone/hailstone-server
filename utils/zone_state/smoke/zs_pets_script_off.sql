-- Slice S5-5 live test: removes the script zs_pets_script.sql installed (only that row: updated_by).
DELETE FROM quest_scripts WHERE path = '@ZONE@/player.lua' AND updated_by = 's5-5-smoke';
