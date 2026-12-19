-- Slice S5-12 live test: removes the script zs_effects_death_script.sql installed (only that row: updated_by).
DELETE FROM quest_scripts WHERE path = '@ZONE@/player.lua' AND updated_by = 's5-12-smoke';
