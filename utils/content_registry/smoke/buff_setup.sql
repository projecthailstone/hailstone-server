-- Slice R7, live (docs/server/content-registry.md slice 7): the test buff. Spell %SPELL% (44995 unless buff.sh is
-- told another id) as a copy of spell 278 (Spirit of Wolf, a beneficial buff with a long duration) named
-- "Registry Buff Test" whose only effect is +100 maximum hp (effect 69, formula 100: flat). Run on the content
-- database through buff.sh, which applies it (buff_setup.quest). An earlier run's row, live or retired, is replaced:
-- inserting a retired id again brings it back (content-registry.md 6.5).
DELETE FROM spells_new WHERE id = %SPELL%;
CREATE TEMPORARY TABLE hs_registry_buff AS SELECT * FROM spells_new WHERE id = 278;
UPDATE hs_registry_buff SET id = %SPELL%, name = 'Registry Buff Test',
  effectid1 = 69, effect_base_value1 = 100, effect_limit_value1 = 0, max1 = 0, formula1 = 100,
  effectid2 = 254, effect_base_value2 = 0, effect_limit_value2 = 0, max2 = 0, formula2 = 100,
  effectid3 = 254, effect_base_value3 = 0, effect_limit_value3 = 0, max3 = 0, formula3 = 100,
  effectid4 = 254, effect_base_value4 = 0, effect_limit_value4 = 0, max4 = 0, formula4 = 100,
  effectid5 = 254, effect_base_value5 = 0, effect_limit_value5 = 0, max5 = 0, formula5 = 100,
  effectid6 = 254, effect_base_value6 = 0, effect_limit_value6 = 0, max6 = 0, formula6 = 100,
  effectid7 = 254, effect_base_value7 = 0, effect_limit_value7 = 0, max7 = 0, formula7 = 100,
  effectid8 = 254, effect_base_value8 = 0, effect_limit_value8 = 0, max8 = 0, formula8 = 100,
  effectid9 = 254, effect_base_value9 = 0, effect_limit_value9 = 0, max9 = 0, formula9 = 100,
  effectid10 = 254, effect_base_value10 = 0, effect_limit_value10 = 0, max10 = 0, formula10 = 100,
  effectid11 = 254, effect_base_value11 = 0, effect_limit_value11 = 0, max11 = 0, formula11 = 100,
  effectid12 = 254, effect_base_value12 = 0, effect_limit_value12 = 0, max12 = 0, formula12 = 100;
INSERT INTO spells_new SELECT * FROM hs_registry_buff;
DROP TEMPORARY TABLE hs_registry_buff;
