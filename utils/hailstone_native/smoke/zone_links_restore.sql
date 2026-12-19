-- Slice N6 live test, undo: the probe zone point (CONTENT database). zone_links_restore_flags.sql removes the flag
-- (PLAYER role); then zone_links_restore.quest reloads both and checks the link is gone.
DELETE FROM zone_points WHERE zone = 'qeynos2' AND number = 990;
