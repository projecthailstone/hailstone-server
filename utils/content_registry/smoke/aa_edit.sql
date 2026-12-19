-- Slice R5, live: the edit aa_live.quest applies. Rank 49991 (the next rank of the test AA, which the character can
-- see and does not own) costs 4 instead of 3; rank 49990 (which it owns, granted by aa.sh) gives 100 more max HP
-- (50 -> 150). Not applied: the quest applies it. aa_restore.sql undoes it.
UPDATE aa_ranks SET cost = 4 WHERE id = 49991 AND cost = 3;
UPDATE aa_rank_effects SET base1 = 150 WHERE rank_id = 49990 AND slot = 1 AND effect_id = 69 AND base1 = 50;
