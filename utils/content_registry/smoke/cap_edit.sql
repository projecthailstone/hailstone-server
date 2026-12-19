-- Slice R4, live (docs/server/content-registry.md slice 4): item 1001 (a Cloth Cap in stock data) renamed to
-- "Registry Test Cap" with 50 more hp, not applied. Run on the content database before items_live.quest and
-- cursor_live.quest (through items.sh); cap_restore.sql undoes it. Guarded: running it twice changes nothing more.
UPDATE items SET Name = 'Registry Test Cap', hp = hp + 50 WHERE id = 1001 AND Name = 'Cloth Cap';
