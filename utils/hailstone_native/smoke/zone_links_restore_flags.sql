-- Slice N6 live test, undo (PLAYER role): the probe content flag.
DELETE FROM content_flags WHERE flag_name = 'hs_n6_probe';
