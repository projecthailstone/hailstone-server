-- Slice N8b live test, step 4 (camp_forge.sh, after camp_forge.sql made the backup): [camping] client_fast_camp =
-- off (camp_forge_off_apply.quest applies it).
REPLACE INTO hs_client_policy (section, name, value, updated_by) VALUES ('camping', 'client_fast_camp', 'off', 'camp smoke');
