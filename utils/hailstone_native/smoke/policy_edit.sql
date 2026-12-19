-- Slice N8a live test, step 1 (policy.sh): keep the policy as it is, then edit it without applying.
DROP TABLE IF EXISTS hs_client_policy_smoke_backup;
CREATE TABLE hs_client_policy_smoke_backup AS SELECT * FROM hs_client_policy;
DELETE FROM hs_client_policy WHERE (section = 'map' AND name = 'vanilla') OR (section = 'qol' AND name IN ('npc_level', 'npc_lvl'));
INSERT INTO hs_client_policy (section, name, value, updated_by) VALUES
  ('map', 'vanilla', 'on', 'policy smoke'),
  ('qol', 'npc_level', 'off', 'policy smoke');
