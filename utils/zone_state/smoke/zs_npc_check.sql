-- Slice S5-3 live test, before anything: "<scripts in the store> <rows at @ZONE@/player.lua> <an NPC type spawned in
-- @ZONE@> <an item id>". The store must be on (first value above 0) and the zone must have no player.lua of its own
-- (second 0); zs_npc.sh uses the type and the item unless NPC_TYPE or ITEM_ID name others.
SELECT
	(SELECT COUNT(*) FROM quest_scripts),
	(SELECT COUNT(*) FROM quest_scripts WHERE path = '@ZONE@/player.lua'),
	(SELECT MIN(se.npcID) FROM spawn2 s JOIN spawnentry se ON se.spawngroupID = s.spawngroupID
		JOIN npc_types n ON n.id = se.npcID WHERE s.zone = '@ZONE@' AND n.bodytype <> 11),
	(SELECT MIN(id) FROM items WHERE id > 1000);
