-- Undoes items_edit.sql: item 1001 back to stock, item 1040000 and spell 44994 deleted (an apply retires them).
-- Run before server_restore.quest (through server.sh).
DELETE FROM items WHERE id = 1040000;
UPDATE items SET Name = 'Cloth Cap', hp = hp - 50 WHERE id = 1001 AND Name = 'Registry Test Cap';
DELETE FROM spells_new WHERE id = 44994;
