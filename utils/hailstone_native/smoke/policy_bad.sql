-- Slice N8a live test, step 2 (policy.sh): a bad value of a known key. #content apply must refuse it.
UPDATE hs_client_policy SET value = 'maybe', updated_by = 'policy smoke' WHERE section = 'qol' AND name = 'npc_level';
