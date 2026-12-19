-- Slice S5-5 live test, before anything: "<scripts in the store> <rows at @ZONE@/player.lua> <an NPC type spawned in
-- @ZONE@> <a summon-pet spell>". The store must be on (first value above 0) and the zone must have no player.lua of its
-- own (second 0); zs_pets.sh uses the type and the spell unless NPC_TYPE or PET_SPELL name others. The NPC type is the
-- lowest-level one spawned in the zone (it is held invulnerable and fights the GM's pet, bot and merc for minutes); the
-- pet spell is the lowest id that summons a pet (effect 33) of a pets row.
SELECT
	(SELECT COUNT(*) FROM quest_scripts),
	(SELECT COUNT(*) FROM quest_scripts WHERE path = '@ZONE@/player.lua'),
	(SELECT se.npcID FROM spawn2 s JOIN spawnentry se ON se.spawngroupID = s.spawngroupID
		JOIN npc_types n ON n.id = se.npcID WHERE s.zone = '@ZONE@' AND n.bodytype <> 11
		ORDER BY n.level, n.id LIMIT 1),
	(SELECT MIN(sn.id) FROM spells_new sn JOIN pets p ON p.type = sn.teleport_zone
		WHERE sn.effectid1 = 33 AND sn.id > 0);
