-- Slice S5-14 live test: removes the script s5_14_script.sql installed (only that row: updated_by).
DELETE FROM quest_scripts WHERE path = '@ZONE@/player.lua' AND updated_by = 's5-14-smoke';
