-- Slice S5-9 live test: installs zs_encounter_player.lua as @ZONE@/player.lua and the two test encounters as
-- @ZONE@/encounters/zs_enc.lua and @ZONE@/encounters/zs_enc_inline.lua (content database; then #reloadquests).
-- zs_encounter.sh fills in @ZONE@, @PLAYER@, @ENC@ and @INLINE@ (FROM_BASE64 of the files) and runs this only when the
-- quest store is on and none of the paths has a script of its own; zs_encounter_script_off.sql removes the rows again.
INSERT INTO quest_scripts (path, body, checksum, updated_by)
SELECT '@ZONE@/player.lua', @PLAYER@, MD5(@PLAYER@), 's5-9-smoke'
WHERE NOT EXISTS (SELECT 1 FROM quest_scripts WHERE path = '@ZONE@/player.lua');
INSERT INTO quest_scripts (path, body, checksum, updated_by)
SELECT '@ZONE@/encounters/zs_enc.lua', @ENC@, MD5(@ENC@), 's5-9-smoke'
WHERE NOT EXISTS (SELECT 1 FROM quest_scripts WHERE path = '@ZONE@/encounters/zs_enc.lua');
INSERT INTO quest_scripts (path, body, checksum, updated_by)
SELECT '@ZONE@/encounters/zs_enc_inline.lua', @INLINE@, MD5(@INLINE@), 's5-9-smoke'
WHERE NOT EXISTS (SELECT 1 FROM quest_scripts WHERE path = '@ZONE@/encounters/zs_enc_inline.lua');
