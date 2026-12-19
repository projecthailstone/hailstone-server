-- Group ids across a world restart (slice W5-2), read by group_ids.sh on the player DB. Prints one tab-separated
-- line: the hs_counters group_id value, then the lowest group id with a member named @CHAR@ (NULL when none).
SELECT (SELECT `value` FROM `hs_counters` WHERE `name` = 'group_id'),
       (SELECT MIN(`group_id`) FROM `group_id` WHERE `name` = '@CHAR@');
