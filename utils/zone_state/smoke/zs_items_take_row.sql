-- Slice S5-11 live test (player database): deletes the hs_ground_items rows of @ITEM@ in @ZONEID@ (instance 0), as
-- another owner of the zone or an admin would, so the next pickup finds the row gone (zs_items_gone.quest).
DELETE FROM hs_ground_items WHERE zone_id = @ZONEID@ AND instance_id = 0 AND item_id = @ITEM@;
SELECT ROW_COUNT();
