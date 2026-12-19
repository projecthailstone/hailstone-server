-- Slice S5-4 live test, before anything: "<scripts in the store> <rows at @ZONE@/player.lua> <an NPC type spawned in
-- @ZONE@> <a max-hp buff> <a snare debuff>". The store must be on (first value above 0) and the zone must have no
-- player.lua of its own (second 0); zs_ai.sh uses the type and the spells unless NPC_TYPE, BUFF or DEBUFF name others.
-- The NPC type is the lowest-level one spawned in the zone (it fights the GM for minutes). The buff raises max hp
-- (effect 69) for at least 5 minutes; the debuff is a snare (effect 3, negative) that does no damage.
SELECT
	(SELECT COUNT(*) FROM quest_scripts),
	(SELECT COUNT(*) FROM quest_scripts WHERE path = '@ZONE@/player.lua'),
	(SELECT se.npcID FROM spawn2 s JOIN spawnentry se ON se.spawngroupID = s.spawngroupID
		JOIN npc_types n ON n.id = se.npcID WHERE s.zone = '@ZONE@' AND n.bodytype <> 11
		ORDER BY n.level, n.id LIMIT 1),
	(SELECT MIN(id) FROM spells_new WHERE effectid1 = 69 AND effect_base_value1 > 0 AND goodEffect = 1
		AND buffduration >= 50 AND effectid2 IN (254, 69, 0, 1, 79) AND id > 0 AND targettype = 5),
	(SELECT MIN(id) FROM spells_new WHERE effectid1 = 3 AND effect_base_value1 < 0 AND goodEffect = 0
		AND buffduration >= 50 AND effectid2 IN (254, 3) AND id > 0);
