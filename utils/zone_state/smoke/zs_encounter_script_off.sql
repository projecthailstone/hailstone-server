-- Slice S5-9 live test: removes the three scripts zs_encounter_script.sql installed (only those rows: updated_by).
DELETE FROM quest_scripts
WHERE path IN ('@ZONE@/player.lua', '@ZONE@/encounters/zs_enc.lua', '@ZONE@/encounters/zs_enc_inline.lua')
	AND updated_by = 's5-9-smoke';
