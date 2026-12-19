-- Slice R7, live: the test buff deleted, which an apply turns into a retirement (content-registry.md 6.5). Not
-- applied: buff_retire.quest casts the buff first, then applies this. Nothing else names the spell, so the
-- retirement is not refused.
DELETE FROM spells_new WHERE id = %SPELL%;
