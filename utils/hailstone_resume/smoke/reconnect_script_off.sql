-- Slice C5-4b live test: removes the script reconnect_script.sql installed (only that row: updated_by).
DELETE FROM quest_scripts WHERE path = '@ZONE@/player.lua' AND updated_by = 'c5-4b-smoke';
