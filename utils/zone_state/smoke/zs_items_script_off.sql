-- Slice S5-11 live test: removes the zs_items player script zs_items_script.sql installed (only that row: updated_by).
DELETE FROM quest_scripts WHERE path = '@ZONE@/player.lua' AND updated_by = 's5-11-smoke';
