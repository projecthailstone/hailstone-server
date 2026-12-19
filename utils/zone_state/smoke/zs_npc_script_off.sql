-- Slice S5-3 live test: removes the two scripts zs_npc_script.sql installed (only those rows: updated_by).
DELETE FROM quest_scripts WHERE path IN ('@ZONE@/player.lua', '@ZONE@/@TYPE@.lua') AND updated_by = 's5-3-smoke';
