-- Slice S5-7 live test: installs zs_qt_player.lua as @ZONE@/player.lua and zs_qt_type.lua as @ZONE@/@TYPE@.lua
-- (content database; then #reloadquests). zs_quest_timer.sh fills in @ZONE@, @TYPE@, @PLAYER@ and @NPC@ (FROM_BASE64 of the
-- files) and runs this only when the quest store is on and neither path has a script of its own;
-- zs_qt_script_off.sql removes the rows again.
INSERT INTO quest_scripts (path, body, checksum, updated_by)
SELECT '@ZONE@/player.lua', @PLAYER@, MD5(@PLAYER@), 's5-7-smoke'
WHERE NOT EXISTS (SELECT 1 FROM quest_scripts WHERE path = '@ZONE@/player.lua');
INSERT INTO quest_scripts (path, body, checksum, updated_by)
SELECT '@ZONE@/@TYPE@.lua', @NPC@, MD5(@NPC@), 's5-7-smoke'
WHERE NOT EXISTS (SELECT 1 FROM quest_scripts WHERE path = '@ZONE@/@TYPE@.lua');
