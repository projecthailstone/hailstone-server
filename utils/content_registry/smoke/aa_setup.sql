-- Slice R5, live (docs/server/content-registry.md slice 5): the test AA the live test plays with, so it does not
-- depend on stock AA data. Ability 49990 "Registry Test AA" (every class, race, deity and heritage; general tab), two
-- ranks: 49990 (cost 3, max HP +50) then 49991 (cost 3, max HP +50). Run on the content database by aa.sh, which
-- checks first that ids 49990 and 49991 hold nothing else, then applies it (aa_setup.quest). Idempotent: a rerun puts
-- the test values back and enables the ability again (aa_restore.sql leaves it disabled: an applied ability cannot be
-- deleted, content-registry.md 6.4).
INSERT INTO aa_ability (id, name, category, classes, races, drakkin_heritage, deities, status, type, charges,
                        grant_only, first_rank_id, enabled, reset_on_death, auto_grant_enabled)
VALUES (49990, 'Registry Test AA', -1, 65535, 65535, 127, 131071, 0, 1, 0, 0, 49990, 1, 0, 0)
ON DUPLICATE KEY UPDATE name = VALUES(name), category = VALUES(category), classes = VALUES(classes),
  races = VALUES(races), drakkin_heritage = VALUES(drakkin_heritage), deities = VALUES(deities),
  status = VALUES(status), type = VALUES(type), charges = VALUES(charges), grant_only = VALUES(grant_only),
  first_rank_id = VALUES(first_rank_id), enabled = 1, reset_on_death = VALUES(reset_on_death),
  auto_grant_enabled = VALUES(auto_grant_enabled);

INSERT INTO aa_ranks (id, upper_hotkey_sid, lower_hotkey_sid, title_sid, desc_sid, cost, level_req, spell, spell_type,
                      recast_time, expansion, prev_id, next_id)
VALUES (49990, -1, -1, -1, -1, 3, 1, -1, 0, 0, 0, -1, 49991),
       (49991, -1, -1, -1, -1, 3, 1, -1, 0, 0, 0, 49990, -1)
ON DUPLICATE KEY UPDATE upper_hotkey_sid = VALUES(upper_hotkey_sid), lower_hotkey_sid = VALUES(lower_hotkey_sid),
  title_sid = VALUES(title_sid), desc_sid = VALUES(desc_sid), cost = VALUES(cost), level_req = VALUES(level_req),
  spell = VALUES(spell), spell_type = VALUES(spell_type), recast_time = VALUES(recast_time),
  expansion = VALUES(expansion), prev_id = VALUES(prev_id), next_id = VALUES(next_id);

-- SPA 69 (TotalHP): a flat max HP bonus
DELETE FROM aa_rank_effects WHERE rank_id IN (49990, 49991);
INSERT INTO aa_rank_effects (rank_id, slot, effect_id, base1, base2)
VALUES (49990, 1, 69, 50, 0),
       (49991, 1, 69, 50, 0);
DELETE FROM aa_rank_prereqs WHERE rank_id IN (49990, 49991);
