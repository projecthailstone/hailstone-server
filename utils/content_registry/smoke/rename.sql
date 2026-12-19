-- Slice R2, live (docs/server/content-registry.md, slice 2): an item edit made while the server is down shows
-- after the restart (world builds the bases at every boot; nothing stale is reused). Run on the content database
-- with the server stopped; restore.sql puts it back. Item 1001 is a Cloth Cap in stock data.
UPDATE items SET Name = 'Registry Boot Cap' WHERE id = 1001;
