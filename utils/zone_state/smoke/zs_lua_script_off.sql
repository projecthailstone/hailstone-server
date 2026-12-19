-- Slice S5-8 live test: removes the two scripts zs_lua_script.sql installed (only those rows: updated_by).
DELETE FROM quest_scripts WHERE path IN ('@ZONE@/player.lua', '@ZONE@/@TYPE@.lua') AND updated_by = 's5-8-smoke';
