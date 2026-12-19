-- Slice N8a live test, step 3 (policy.sh): the bad value fixed, and a key Hailstone does not know (a typo). The
-- apply goes through with a warning, and the key is sent.
UPDATE hs_client_policy SET value = 'off', updated_by = 'policy smoke' WHERE section = 'qol' AND name = 'npc_level';
INSERT INTO hs_client_policy (section, name, value, updated_by) VALUES ('qol', 'npc_lvl', 'off', 'policy smoke');
