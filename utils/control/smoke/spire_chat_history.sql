-- Empty disposable MariaDB only. Run from the repository root.
CREATE TABLE spire_user_event_log (
    id BIGINT UNSIGNED PRIMARY KEY,
    server_database_connection_id BIGINT UNSIGNED,
    user_id BIGINT UNSIGNED,
    created_at DATETIME,
    event_name VARCHAR(50),
    data LONGTEXT
);

-- 9 valid events
INSERT INTO spire_user_event_log VALUES
(1,0,100,'2024-01-01 00:00:01','CHAT_CHANNEL_CREATE',       '{"channel_id":1,"reason":"fixture","password":"synthetic_marker"}'),
(2,0,100,'2024-01-01 00:00:02','CHAT_CHANNEL_UPDATE',       '{"channel_id":1,"reason":"fixture","password":"synthetic_marker"}'),
(3,0,100,'2024-01-01 00:00:03','CHAT_CHANNEL_DELETE',       '{"channel_id":1,"reason":"fixture","password":"synthetic_marker"}'),
(4,0,100,'2024-01-01 00:00:04','CHAT_RESERVED_NAME_CREATE', '{"reserved_id":1,"reason":"fixture","password":"synthetic_marker"}'),
(5,0,100,'2024-01-01 00:00:05','CHAT_RESERVED_NAME_UPDATE', '{"reserved_id":1,"reason":"fixture","password":"synthetic_marker"}'),
(6,0,100,'2024-01-01 00:00:06','CHAT_RESERVED_NAME_DELETE', '{"reserved_id":1,"reason":"fixture","password":"synthetic_marker"}'),
(7,0,100,'2024-01-01 00:00:07','CHAT_SAYLINK_CREATE',       '{"saylink_id":1,"reason":"fixture","password":"synthetic_marker"}'),
(8,0,100,'2024-01-01 00:00:08','CHAT_SAYLINK_UPDATE',       '{"saylink_id":1,"reason":"fixture","password":"synthetic_marker"}'),
(9,0,100,'2024-01-01 00:00:09','CHAT_SAYLINK_DELETE',       '{"saylink_id":1,"reason":"fixture","password":"synthetic_marker"}');

-- Invalid events: each must be excluded
INSERT INTO spire_user_event_log VALUES
(10,99,100,'2024-01-01 00:00:10','CHAT_CHANNEL_CREATE', '{"channel_id":1,"reason":"fixture","password":"synthetic_marker"}'),
(11,0,100,'2024-01-01 00:00:11','CHAT_CHANNEL_CREATE',  '{"channel_id":1,"reason":"fixture","password":"synthetic_marker"'),
(12,0,100,'2024-01-01 00:00:12','CHAT_CHANNEL_CREATE',  '{"channel_id":0,"reason":"fixture","password":"synthetic_marker"}'),
(13,0,100,'2024-01-01 00:00:13','CHAT_SAYLINK_CREATE',  '{"saylink_id":"1abc","reason":"fixture","password":"synthetic_marker"}'),
(14,0,100,'2024-01-01 00:00:14','chat_channel_create',  '{"channel_id":1,"reason":"fixture","password":"synthetic_marker"}'),
(15,0,100,'2024-01-01 00:00:15','CHAT_CHANNEL_CREATE',  '{"Channel_ID":1,"reason":"fixture","password":"synthetic_marker"}');

SET @hs_connection = 0;
SOURCE utils/control/spire_chat_history.sql;

-- Expect 9, 9 and five zeros.
SELECT
    COUNT(*) AS total_rows,                                              -- 9
    COUNT(DISTINCT BINARY event_name) AS distinct_events,                -- 9
    COALESCE(SUM(COALESCE(BINARY event_name IN (
        'CHAT_CHANNEL_CREATE','CHAT_CHANNEL_UPDATE','CHAT_CHANNEL_DELETE',
        'CHAT_RESERVED_NAME_CREATE','CHAT_RESERVED_NAME_UPDATE','CHAT_RESERVED_NAME_DELETE',
        'CHAT_SAYLINK_CREATE','CHAT_SAYLINK_UPDATE','CHAT_SAYLINK_DELETE'
    ), 0) = 0), 0) AS unexpected_events,                                 -- 0
    COALESCE(SUM(NOT (BINARY CAST(connection_id AS CHAR) <=> '0')), 0)
        AS wrong_connection_count,                                       -- 0
    COALESCE(SUM(NOT (BINARY CAST(record_id AS CHAR) <=> '1')), 0)
        AS wrong_record_id_count,                                        -- 0
    COALESCE(SUM(NOT (BINARY reason <=> 'fixture')), 0)
        AS wrong_reason_count,                                           -- 0
    COALESCE(SUM(INSTR(LOWER(CONCAT_WS('|', event_id, connection_id, record_kind, record_id, event_name, user_id, created_at, reason)),
        'synthetic_marker') > 0), 0) AS leaked_marker_count              -- 0
FROM hs_spire_chat_history;
