-- Slice N8b live test, step 1 (min_build.sh): keep the policy as it is, then set [client] min_build = 99.0.0, a
-- build no client has. Not applied: min_build.quest applies it.
DROP TABLE IF EXISTS hs_client_policy_min_build_backup;
CREATE TABLE hs_client_policy_min_build_backup AS SELECT * FROM hs_client_policy;
REPLACE INTO hs_client_policy (section, name, value, updated_by) VALUES ('client', 'min_build', '99.0.0', 'min_build smoke');
