-- Slice S5-12 live test: installs zs_effects_death_player.lua as @ZONE@/player.lua (content database; then #reloadquests).
-- zs_effects_death.sh fills in @ZONE@ and @PLAYER@ (FROM_BASE64 of the file) and runs this only when the quest store is on
-- and the path has no script of its own; zs_effects_death_script_off.sql removes the row again.
INSERT INTO quest_scripts (path, body, checksum, updated_by)
SELECT '@ZONE@/player.lua', @PLAYER@, MD5(@PLAYER@), 's5-12-smoke'
WHERE NOT EXISTS (SELECT 1 FROM quest_scripts WHERE path = '@ZONE@/player.lua');
