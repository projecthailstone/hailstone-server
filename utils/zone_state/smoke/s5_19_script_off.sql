-- Slice S5-19 live test: removes the script s5_19_script.sql installed (only that row: updated_by).
DELETE FROM quest_scripts WHERE path = '@ZONE@/player.lua' AND updated_by = 's5-19-smoke';
