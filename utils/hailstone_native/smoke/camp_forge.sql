-- Slice N8b live test, step 0 (camp_forge.sh): keep the policy as it is, then make sure [camping]
-- client_fast_camp = on (camp_forge_apply.quest applies it).
DROP TABLE IF EXISTS hs_client_policy_camp_backup;
CREATE TABLE hs_client_policy_camp_backup AS SELECT * FROM hs_client_policy;
REPLACE INTO hs_client_policy (section, name, value, updated_by) VALUES ('camping', 'client_fast_camp', 'on', 'camp smoke');
