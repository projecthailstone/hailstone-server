-- Slice S5-3 live test: installs zs_npc_player.lua as @ZONE@/player.lua and zs_npc_type.lua as @ZONE@/@TYPE@.lua
-- (content database; then #reloadquests). zs_npc.sh fills in @ZONE@, @TYPE@, @PLAYER@ and @NPC@ (FROM_BASE64 of the
-- files) and runs this only when the quest store is on and neither path has a script of its own;
-- zs_npc_script_off.sql removes the rows again.
INSERT INTO quest_scripts (path, body, checksum, updated_by)
SELECT '@ZONE@/player.lua', @PLAYER@, MD5(@PLAYER@), 's5-3-smoke'
WHERE NOT EXISTS (SELECT 1 FROM quest_scripts WHERE path = '@ZONE@/player.lua');
INSERT INTO quest_scripts (path, body, checksum, updated_by)
SELECT '@ZONE@/@TYPE@.lua', @NPC@, MD5(@NPC@), 's5-3-smoke'
WHERE NOT EXISTS (SELECT 1 FROM quest_scripts WHERE path = '@ZONE@/@TYPE@.lua');
