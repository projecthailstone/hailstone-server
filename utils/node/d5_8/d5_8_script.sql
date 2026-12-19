-- Slice D5-8 live test: installs d5_8_player.lua as @ZONE@/player.lua (content database). live-d5-8.sh fills in @ZONE@
-- and @PLAYER@ (FROM_BASE64 of the file with @VERSION@ filled in) and runs this only when the quest store is on and the
-- path has no script of its own; d5_8_script_off.sql removes the row again.
INSERT INTO quest_scripts (path, body, checksum, updated_by)
SELECT '@ZONE@/player.lua', @PLAYER@, MD5(@PLAYER@), 'd5-8-smoke'
WHERE NOT EXISTS (SELECT 1 FROM quest_scripts WHERE path = '@ZONE@/player.lua');
