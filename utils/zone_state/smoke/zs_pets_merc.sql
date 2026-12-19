-- Slice S5-5 live test: a merc template to hire with #zonestate hiremerc (the lowest id). Run apart from
-- zs_pets_check.sql: a content database without the merc tables only skips the merc checks.
SELECT MIN(merc_template_id) FROM merc_templates;
