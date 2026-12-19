update spells_new set name='Feed Test Spell' where id=3;
update db_str set value='Feed test text' where id=3 and type=6;
update zone set long_name='North Feedtown' where zoneidnumber=2;
update base_data set hp=251 where level=10 and class=1;
update skill_caps set cap=76 where class_id=1 and skill_id=0 and level=10;
