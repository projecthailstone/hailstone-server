-- Slice S5-6 live test: removes the script zs_corpse_script.sql installed (only that row: updated_by).
DELETE FROM quest_scripts WHERE path = '@ZONE@/player.lua' AND updated_by = 's5-6-smoke';
