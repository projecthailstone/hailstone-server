-- Slice S5-10 live test: removes the player script zs_systems_script.sql installed (only that row: updated_by).
DELETE FROM quest_scripts WHERE path = '@ZONE@/player.lua' AND updated_by = 's5-10-smoke';
