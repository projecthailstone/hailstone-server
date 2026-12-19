-- Slice S5-11 live test: installs zs_items_player.lua as @ZONE@/player.lua (content database; then #reload quest).
-- zs_items.sh fills in @ZONE@ and @BODY@ (FROM_BASE64 of the file, @ITEM@ filled in) and runs this only when the quest
-- store is on and the zone has no player.lua of its own; zs_items_script_off.sql removes the row again.
INSERT INTO quest_scripts (path, body, checksum, updated_by)
SELECT '@ZONE@/player.lua', @BODY@, MD5(@BODY@), 's5-11-smoke'
WHERE NOT EXISTS (SELECT 1 FROM quest_scripts WHERE path = '@ZONE@/player.lua');
