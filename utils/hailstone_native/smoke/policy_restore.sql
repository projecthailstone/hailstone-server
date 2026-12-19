-- Slice N8a live test, step 4 (policy.sh): the policy as it was before policy_edit.sql.
DELETE FROM hs_client_policy;
INSERT INTO hs_client_policy SELECT * FROM hs_client_policy_smoke_backup;
DROP TABLE hs_client_policy_smoke_backup;
