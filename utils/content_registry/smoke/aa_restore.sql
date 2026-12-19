-- Slice R5, live: the test AA back to its setup values and disabled (an applied ability cannot be deleted, only
-- disabled; content-registry.md 6.4). aa_live_restore.quest applies it: the owned rank stops giving its bonus.
UPDATE aa_ranks SET cost = 3 WHERE id = 49991;
UPDATE aa_rank_effects SET base1 = 50 WHERE rank_id = 49990 AND slot = 1 AND effect_id = 69;
UPDATE aa_ability SET enabled = 0 WHERE id = 49990;
