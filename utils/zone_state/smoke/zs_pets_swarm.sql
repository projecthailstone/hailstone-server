-- Slice S5-5 live test: a swarm pet spell for the ownerless swarm pet check (the lowest id with the temporary pets
-- effect, 152, in one of its first three slots, whose pet type is a pets row). Run apart from zs_pets_check.sql: none
-- found only skips that check.
SELECT MIN(sn.id) FROM spells_new sn JOIN pets p ON p.type = sn.teleport_zone
	WHERE 152 IN (sn.effectid1, sn.effectid2, sn.effectid3) AND sn.id > 0;
