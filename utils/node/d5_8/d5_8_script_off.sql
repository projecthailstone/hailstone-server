-- Slice D5-8 live test: removes the script d5_8_script.sql installed (only that row: updated_by).
DELETE FROM quest_scripts WHERE path = '@ZONE@/player.lua' AND updated_by = 'd5-8-smoke';
