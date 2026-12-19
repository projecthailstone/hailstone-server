-- Slice S5-14 live test: installs s5_14_player.lua as @ZONE@/player.lua (content database). s5_14_routing.sh fills in
-- @ZONE@ and @PLAYER@ (FROM_BASE64 of the file) and runs this only when the quest store is on and the path has no
-- script of its own; s5_14_script_off.sql removes the row again.
INSERT INTO quest_scripts (path, body, checksum, updated_by)
SELECT '@ZONE@/player.lua', @PLAYER@, MD5(@PLAYER@), 's5-14-smoke'
WHERE NOT EXISTS (SELECT 1 FROM quest_scripts WHERE path = '@ZONE@/player.lua');
