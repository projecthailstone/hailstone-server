-- Empty disposable MariaDB only. Run from the repository root.
CREATE TABLE spire_user_event_log (
    id                            BIGINT UNSIGNED PRIMARY KEY,
    server_database_connection_id BIGINT UNSIGNED,
    user_id                       BIGINT UNSIGNED,
    created_at                    DATETIME,
    event_name                    VARCHAR(50),
    data                          LONGTEXT
);

-- 9 valid events (3 event names, 3 rows each)
INSERT INTO spire_user_event_log VALUES
(1,0,100,'2024-01-01 00:00:01','DATA_BUCKET_CREATE','{"bucket_id":1,"reason":"fixture","extra":"synthetic_marker"}'),
(2,0,100,'2024-01-01 00:00:02','DATA_BUCKET_UPDATE','{"bucket_id":1,"reason":"fixture","extra":"synthetic_marker"}'),
(3,0,100,'2024-01-01 00:00:03','DATA_BUCKET_DELETE','{"bucket_id":1,"reason":"fixture","extra":"synthetic_marker"}'),
(4,0,100,'2024-01-01 00:00:04','DATA_BUCKET_CREATE','{"bucket_id":18446744073709551615,"reason":"fixture","extra":"synthetic_marker"}'),
(5,0,100,'2024-01-01 00:00:05','DATA_BUCKET_UPDATE','{"bucket_id":18446744073709551615,"reason":"fixture","extra":"synthetic_marker"}'),
(6,0,100,'2024-01-01 00:00:06','DATA_BUCKET_DELETE','{"bucket_id":18446744073709551615,"reason":"fixture","extra":"synthetic_marker"}'),
(7,0,100,'2024-01-01 00:00:07','DATA_BUCKET_CREATE','{"bucket_id":"42","reason":"fixture","extra":"synthetic_marker"}'),
(8,0,100,'2024-01-01 00:00:08','DATA_BUCKET_UPDATE','{"bucket_id":"42","reason":"fixture","extra":"synthetic_marker"}'),
(9,0,100,'2024-01-01 00:00:09','DATA_BUCKET_DELETE','{"bucket_id":"18446744073709551615","reason":"fixture","extra":"synthetic_marker"}');

-- Invalid events: each must be excluded
INSERT INTO spire_user_event_log VALUES
(10,99,100,'2024-01-01 00:00:10','DATA_BUCKET_CREATE','{"bucket_id":1,"reason":"fixture"}'),
(11,0,100,'2024-01-01 00:00:11','DATA_BUCKET_CREATE','{"bucket_id":1,"reason":"fixture"'),
(12,0,100,'2024-01-01 00:00:12','DATA_BUCKET_CREATE','{"bucket_id":0}'),
(13,0,100,'2024-01-01 00:00:13','DATA_BUCKET_CREATE','{"bucket_id":"1abc"}'),
(14,0,100,'2024-01-01 00:00:14','data_bucket_create','{"bucket_id":1}'),
(15,0,100,'2024-01-01 00:00:15','DATA_BUCKET_CREATE','{"Bucket_ID":1}'),
(16,0,100,'2024-01-01 00:00:16','CHAT_CHANNEL_CREATE','{"bucket_id":1}'),
(17,0,100,'2024-01-01 00:00:17','DATA_BUCKET_CREATE','{"channel_id":1}'),
(18,0,100,'2024-01-01 00:00:18','DATA_BUCKET_CREATE','{"bucket_id":18446744073709551616}'),
(19,0,100,'2024-01-01 00:00:19','DATA_BUCKET_CREATE','{"bucket_id":"18446744073709551616"}'),
(20,0,100,'2024-01-01 00:00:20','DATA_BUCKET_CREATE','{"bucket_id":"042"}'),
(21,0,100,'2024-01-01 00:00:21','DATA_BUCKET_CREATE','{"bucket_id":-1}'),
(22,0,100,'2024-01-01 00:00:22','DATA_BUCKET_CREATE','{"bucket_id":1.0}');

SET @hs_connection = 0;
SOURCE utils/control/spire_bucket_history.sql;

-- Expect 9, 3 and five zeros.
SELECT
    COUNT(*) AS total_rows,                                  -- 9
    COUNT(DISTINCT BINARY event_name) AS distinct_events,    -- 3
    COALESCE(SUM(NOT (BINARY event_name <=> ELT(MOD(event_id - 1, 3) + 1,
        'DATA_BUCKET_CREATE','DATA_BUCKET_UPDATE','DATA_BUCKET_DELETE'))), 0)
        AS wrong_event_count,                                -- 0
    COALESCE(SUM(NOT (BINARY CAST(connection_id AS CHAR) <=> '0')), 0)
        AS wrong_connection_count,                           -- 0
    COALESCE(SUM(NOT (BINARY CAST(record_id AS CHAR) <=> CASE
        WHEN event_id IN (1,2,3) THEN '1'
        WHEN event_id IN (4,5,6,9) THEN '18446744073709551615'
        WHEN event_id IN (7,8) THEN '42'
    END)), 0) AS wrong_record_id_count,                      -- 0
    COALESCE(SUM(NOT (BINARY reason <=> 'fixture')), 0)
        AS wrong_reason_count,                               -- 0
    COALESCE(SUM(INSTR(LOWER(CONCAT_WS('|', event_id, connection_id, record_id,
        user_id, event_name, created_at, reason)), 'synthetic_marker') > 0), 0)
        AS leaked_marker_count                               -- 0
FROM hs_spire_bucket_history;
