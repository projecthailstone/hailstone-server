-- Slice S5-4 live test: removes the script zs_ai_script.sql installed (only that row: updated_by).
DELETE FROM quest_scripts WHERE path = '@ZONE@/player.lua' AND updated_by = 's5-4-smoke';
