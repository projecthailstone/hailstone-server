-- Slice S5-2 live test, before anything: "<scripts in the store> <rows at @ZONE@/player.lua> <ground spawns in @ZONE@>".
-- The store must be on (first value above 0), the zone must have no player.lua of its own (second 0); the third
-- says whether the ground spawn step can run.
SELECT
	(SELECT COUNT(*) FROM quest_scripts),
	(SELECT COUNT(*) FROM quest_scripts WHERE path = '@ZONE@/player.lua'),
	(SELECT COUNT(*) FROM ground_spawns g JOIN zone z ON z.zoneidnumber = g.zoneid WHERE z.short_name = '@ZONE@');
