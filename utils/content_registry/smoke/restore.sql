-- Undoes rename.sql (stock name of item 1001). Run with the server stopped, then start it again.
UPDATE items SET Name = 'Cloth Cap' WHERE id = 1001;
