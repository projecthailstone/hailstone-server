-- Slice S5-11 live test (content database): whether the quest store is on, whether @ZONE@ has a player.lua of its
-- own, and @ZONE@'s zone id. zs_items.sh fills in @ZONE@.
SELECT
	(SELECT COUNT(*) FROM quest_scripts),
	(SELECT COUNT(*) FROM quest_scripts WHERE path = '@ZONE@/player.lua'),
	(SELECT zoneidnumber FROM zone WHERE short_name = '@ZONE@' ORDER BY version LIMIT 1);
