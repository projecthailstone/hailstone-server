-- Slice S5-12 live test (player database): where @ITEM@ is. The world container's object_contents rows of it, the
-- character's inventory rows of it (charges counted: a stack is one row), and the zone's kind 7 rows for the container
-- written since @SINCE@ (the test's start, by the DB's clock).
SELECT
	(SELECT COUNT(*) FROM object_contents WHERE parentid = @PARENT@ AND itemid = @ITEM@),
	(SELECT COUNT(*) FROM inventory WHERE character_id = (SELECT id FROM character_data WHERE name = '@CHAR@') AND item_id = @ITEM@),
	(SELECT COUNT(*) FROM hs_zone_effects WHERE zone_id = @ZONEID@ AND instance_id = 0 AND kind = 7 AND slot = @PARENT@
		AND created_at >= '@SINCE@'),
	(SELECT COUNT(*) FROM object_contents WHERE parentid = @PARENT@);
