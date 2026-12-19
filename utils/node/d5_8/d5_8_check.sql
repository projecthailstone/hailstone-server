-- Slice D5-8 live test, before anything: "<scripts in the store> <rows at @ZONE@/player.lua>". The store must be on
-- (first value above 0) and the zone must have no player.lua of its own (second 0).
SELECT (SELECT COUNT(*) FROM quest_scripts), (SELECT COUNT(*) FROM quest_scripts WHERE path = '@ZONE@/player.lua');
