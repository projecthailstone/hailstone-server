-- Slice N7a, before the first apply with the kit domains: every seeded kit names a spell and a type-0 db_str row the
-- content database has. Each row this returns would refuse every #content apply (and switch the feed to its last
-- applied version at boot) until it is fixed. Run on the content database; it changes nothing. Expect no rows.
SELECT k.kit_id, k.name,
       IF(k.spell_id <> 0 AND s.id IS NULL, k.spell_id, NULL) AS missing_spell,
       IF(k.dbstr_id <> 0 AND d.id IS NULL, k.dbstr_id, NULL) AS missing_dbstr,
       IF(c.id IS NULL, k.category_id, NULL) AS missing_category
FROM hs_fellowship_kits k
LEFT JOIN spells_new s ON s.id = k.spell_id
LEFT JOIN db_str d ON d.type = 0 AND d.id = k.dbstr_id
LEFT JOIN hs_fellowship_kit_categories c ON c.id = k.category_id
WHERE (k.spell_id <> 0 AND s.id IS NULL) OR (k.dbstr_id <> 0 AND d.id IS NULL) OR c.id IS NULL;
