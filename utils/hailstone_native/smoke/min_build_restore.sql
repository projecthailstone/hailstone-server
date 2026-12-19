-- Slice N8b live test, last step (min_build.sh): the policy as it was before min_build.sql. Not applied:
-- min_build_restore.quest applies it.
DELETE FROM hs_client_policy;
INSERT INTO hs_client_policy SELECT * FROM hs_client_policy_min_build_backup;
DROP TABLE hs_client_policy_min_build_backup;
