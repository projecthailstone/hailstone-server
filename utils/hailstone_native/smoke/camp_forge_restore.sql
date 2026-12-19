-- Slice N8b live test, last step (camp_forge.sh): the policy as it was before camp_forge.sql (policy_apply.quest
-- applies it).
DELETE FROM hs_client_policy;
INSERT INTO hs_client_policy SELECT * FROM hs_client_policy_camp_backup;
DROP TABLE hs_client_policy_camp_backup;
