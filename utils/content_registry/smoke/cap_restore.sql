-- Undoes cap_edit.sql: item 1001 back to stock (not applied). Run before the restore quests (through items.sh).
UPDATE items SET Name = 'Cloth Cap', hp = hp - 50 WHERE id = 1001 AND Name = 'Registry Test Cap';
