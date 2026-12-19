-- Slice N6 live test (docs/server/hailstone-native.md section 2), CONTENT database: one zone point from qeynos2
-- (2) to airplane (71), shown only while the content flag hs_n6_probe is enabled. Far out of reach, so nobody
-- zones through it. zone_links_restore.sql takes it away. Run by zone_links.sh before zone_links.quest.
DELETE FROM zone_points WHERE zone = 'qeynos2' AND number = 990;
INSERT INTO zone_points
	(zone, version, number, y, x, z, heading, target_y, target_x, target_z, target_heading, zoneinst, target_zone_id,
	 target_instance, buffer, client_version_mask, min_expansion, max_expansion, content_flags, content_flags_disabled,
	 is_virtual, height, width)
VALUES
	('qeynos2', 0, 990, -99999, -99999, -99999, 0, 0, 0, 0, 0, 0, 71,
	 0, 0, 4294967295, -1, -1, 'hs_n6_probe', NULL,
	 0, 0, 0);
