-- Slice S5-19 live test: installs s5_19_player.lua as @ZONE@/player.lua (content database). s5_19_copy.sh fills in
-- @ZONE@ and @PLAYER@ (FROM_BASE64 of the file with its placeholders filled in) and runs this only when the quest
-- store is on and the path has no script of its own; s5_19_script_off.sql removes the row again.
INSERT INTO quest_scripts (path, body, checksum, updated_by)
SELECT '@ZONE@/player.lua', @PLAYER@, MD5(@PLAYER@), 's5-19-smoke'
WHERE NOT EXISTS (SELECT 1 FROM quest_scripts WHERE path = '@ZONE@/player.lua');
