-- Slice N6 live test, the database holding content_flags (the PLAYER role on Hailstorm, databases.md): the probe
-- flag present and disabled. The zones read it at the next #reload content_flags (or zone boot).
DELETE FROM content_flags WHERE flag_name = 'hs_n6_probe';
INSERT INTO content_flags (flag_name, enabled, notes) VALUES ('hs_n6_probe', 0, 'N6 zone links live test');
