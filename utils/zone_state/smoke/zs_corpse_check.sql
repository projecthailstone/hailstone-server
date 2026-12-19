-- Slice S5-6 live test, before anything: "<scripts in the store> <rows at @ZONE@/player.lua> <an NPC type spawned in
-- @ZONE@> <an item> <an aura spell> <a rain spell>". The store must be on (first value above 0) and the zone must have
-- no player.lua of its own (second 0); zs_corpse.sh uses the rest unless NPC_TYPE, ITEM, AURA or RAIN name others.
-- The NPC type is the lowest-level one spawned in the zone (killed at once for its corpse). The item is a plain one the
-- corpse carries. The aura spell is one with an auras row (not a trap or totem) whose cast spell and NPC type exist:
-- the GM casts it on itself (a client aura is also kept in character_auras and made again when it zones in). The rain
-- spell makes a beacon: a caster-centred AE with the longest AE duration, beneficial ones first.
SELECT
	(SELECT COUNT(*) FROM quest_scripts),
	(SELECT COUNT(*) FROM quest_scripts WHERE path = '@ZONE@/player.lua'),
	(SELECT se.npcID FROM spawn2 s JOIN spawnentry se ON se.spawngroupID = s.spawngroupID
		JOIN npc_types n ON n.id = se.npcID WHERE s.zone = '@ZONE@' AND n.bodytype <> 11 AND n.merchant_id = 0
		ORDER BY n.level, n.id LIMIT 1),
	(SELECT MIN(id) FROM items WHERE id >= 1001 AND itemtype <> 17),
	(SELECT MIN(a.type) FROM auras a JOIN spells_new s ON s.id = a.type JOIN spells_new t ON t.id = a.spell_id
		JOIN npc_types n ON n.id = a.npc_type WHERE a.aura_type IN (0, 1, 2) AND a.duration >= 600
		AND 351 IN (s.effectid1, s.effectid2, s.effectid3, s.effectid4)),
	(SELECT id FROM spells_new WHERE targettype = 4 AND AEDuration >= 2500 AND id > 0
		ORDER BY goodEffect DESC, AEDuration DESC, id LIMIT 1);
