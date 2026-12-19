-- Slice D5-8 live test: the next version of the test script (only the row d5_8_script.sql made). A quest reload makes it
-- live; live-d5-8.sh fills in @ZONE@ and @PLAYER@.
UPDATE quest_scripts SET body = @PLAYER@, checksum = MD5(@PLAYER@)
WHERE path = '@ZONE@/player.lua' AND updated_by = 'd5-8-smoke';
SELECT ROW_COUNT();
