-- Slice S5-2 live test: installs zs_zone_player.lua as @ZONE@/player.lua (content database; then #reloadquests).
-- zs_zone.sh fills in @ZONE@ and @BODY@ (FROM_BASE64 of the file) and runs this only when the quest store is on (the table
-- has rows) and the zone has no player.lua of its own; zs_zone_script_off.sql removes the row again.
INSERT INTO quest_scripts (path, body, checksum, updated_by)
SELECT '@ZONE@/player.lua', @BODY@, MD5(@BODY@), 's5-2-smoke'
WHERE NOT EXISTS (SELECT 1 FROM quest_scripts WHERE path = '@ZONE@/player.lua');
