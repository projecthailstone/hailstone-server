-- Slice S5-12 live test (content database): @ZONE@'s zone id, and its first world container (a tradeskill object of
-- type 10 or more with no item: object_contents holds what is put in it) with its place. zs_effects.sh fills in @ZONE@.
SELECT z.zoneidnumber, o.id, ROUND(o.xpos, 1), ROUND(o.ypos, 1), ROUND(o.zpos + 1, 1)
	FROM zone z JOIN object o ON o.zoneid = z.zoneidnumber
	WHERE z.short_name = '@ZONE@' AND o.type >= 10 AND o.type <> 255 AND o.itemid = 0 AND o.version IN (0, -1)
	ORDER BY o.id LIMIT 1;
