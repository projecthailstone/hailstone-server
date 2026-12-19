-- Slice R3b, live: every query SqlApplyStore::ReadReferences can run (common/content_validate.cpp ReferenceSql and
-- AaRankEffectsSql, with the id list "0"), one per line. check.sh runs each on the content database so a column or
-- JSON path that is wrong on the real schema shows before a GM's retirement hits it; a table that does not exist is
-- skipped, as the store skips it. ContentValidateTest::ReferenceSqlTest keeps this file in step with the code.
SELECT DISTINCT `Itemid` FROM `fishing` WHERE `Itemid` IN (0);
SELECT DISTINCT `Itemid` FROM `forage` WHERE `Itemid` IN (0);
SELECT DISTINCT `bardeffect` FROM `items` WHERE `bardeffect` IN (0);
SELECT DISTINCT `clickeffect` FROM `items` WHERE `clickeffect` IN (0);
SELECT DISTINCT `focuseffect` FROM `items` WHERE `focuseffect` IN (0);
SELECT DISTINCT `item_id` FROM `alternate_currency` WHERE `item_id` IN (0);
SELECT DISTINCT `item_id` FROM `hs_quest_handin` WHERE `item_id` IN (0);
SELECT DISTINCT `item_id` FROM `lootdrop_entries` WHERE `item_id` IN (0);
SELECT DISTINCT `item_id` FROM `starting_items` WHERE `item_id` IN (0);
SELECT DISTINCT `item_id` FROM `tradeskill_recipe_entries` WHERE `item_id` IN (0);
SELECT DISTINCT `item` FROM `ground_spawns` WHERE `item` IN (0);
SELECT DISTINCT `item` FROM `merchantlist` WHERE `item` IN (0);
SELECT DISTINCT `keyitem` FROM `doors` WHERE `keyitem` IN (0);
SELECT DISTINCT `material_item_id` FROM `hs_fellowship_kits` WHERE `material_item_id` IN (0);
SELECT DISTINCT `proceffect` FROM `items` WHERE `proceffect` IN (0);
SELECT DISTINCT `scrolleffect` FROM `items` WHERE `scrolleffect` IN (0);
SELECT DISTINCT `spell_id` FROM `bot_spells_entries` WHERE `spell_id` IN (0);
SELECT DISTINCT `spell_id` FROM `hs_fellowship_kits` WHERE `spell_id` IN (0);
SELECT DISTINCT `spell_id` FROM `merc_spell_list_entries` WHERE `spell_id` IN (0);
SELECT DISTINCT `spell` FROM `aa_ranks` WHERE `spell` IN (0);
SELECT DISTINCT `spellid` FROM `damageshieldtypes` WHERE `spellid` IN (0);
SELECT DISTINCT `spellid` FROM `npc_spells_entries` WHERE `spellid` IN (0);
SELECT DISTINCT `worneffect` FROM `items` WHERE `worneffect` IN (0);
SELECT JSON_EXTRACT(`args`, '$.item') FROM `hs_quest_action` WHERE JSON_EXTRACT(`args`, '$.item') IS NOT NULL AND JSON_EXTRACT(`args`, '$.item') <> '';
SELECT JSON_EXTRACT(`args`, '$.items') FROM `hs_quest_action` WHERE JSON_EXTRACT(`args`, '$.items') IS NOT NULL AND JSON_EXTRACT(`args`, '$.items') <> '';
SELECT JSON_EXTRACT(`args`, '$.spell') FROM `hs_quest_action` WHERE JSON_EXTRACT(`args`, '$.spell') IS NOT NULL AND JSON_EXTRACT(`args`, '$.spell') <> '';
SELECT JSON_EXTRACT(`args`, '$.spell') FROM `hs_quest_cond` WHERE JSON_EXTRACT(`args`, '$.spell') IS NOT NULL AND JSON_EXTRACT(`args`, '$.spell') <> '';
SELECT `effect_id`, `base1`, `base2` FROM `aa_rank_effects` WHERE `effect_id` IN (85,139,201,288,289,323,333,339,340,360,365,373,374,383,386,387,406,407,419,442,443,476,481);
SELECT `item_id_list` FROM `task_activities` WHERE `item_id_list` IS NOT NULL AND `item_id_list` <> '';
SELECT `reward_id_list` FROM `tasks` WHERE `reward_id_list` IS NOT NULL AND `reward_id_list` <> '';
SELECT `spell_list` FROM `task_activities` WHERE `spell_list` IS NOT NULL AND `spell_list` <> '';
