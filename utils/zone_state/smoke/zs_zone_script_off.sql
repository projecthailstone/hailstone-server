-- Slice S5-2 live test: removes the zs_zone player script zs_zone_script.sql installed (only that row: updated_by).
DELETE FROM quest_scripts WHERE path = '@ZONE@/player.lua' AND updated_by = 's5-2-smoke';
