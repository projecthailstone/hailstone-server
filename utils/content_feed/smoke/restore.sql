update spells_new set name='Summon Corpse' where id=3;
update db_str set value='Summons your target''s corpse to you. This spell works on characters up to level #1.  Consumes a jade inlaid coffin when cast.' where id=3 and type=6;
update zone set long_name='North Qeynos' where zoneidnumber=2;
update base_data set hp=250 where level=10 and class=1;
update skill_caps set cap=75 where class_id=1 and skill_id=0 and level=10;
