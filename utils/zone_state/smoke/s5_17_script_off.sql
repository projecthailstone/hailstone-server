-- Slice S5-17 live test: removes the script s5_17_script.sql installed (only that row: updated_by).
DELETE FROM quest_scripts WHERE path = '@ZONE@/player.lua' AND updated_by = 's5-17-smoke';
