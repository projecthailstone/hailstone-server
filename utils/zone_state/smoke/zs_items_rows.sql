-- Slice S5-11 live test (player database): the hs_ground_items rows of @ITEM@ in @ZONEID@ (instance 0) that have not
-- decayed (a decayed row is deleted only by a load with the rule on, so one an interrupted run left behind would
-- otherwise be counted for good).
SELECT COUNT(*) FROM hs_ground_items WHERE zone_id = @ZONEID@ AND instance_id = 0 AND item_id = @ITEM@
	AND decay_at > NOW(3);
