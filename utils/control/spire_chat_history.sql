-- Run once on a private restored Spire database in batch mode.
-- Set @hs_connection explicitly in the same session before this file.
SET SESSION sql_mode = 'STRICT_ALL_TABLES,NO_ENGINE_SUBSTITUTION';

SET @hs_c = CONCAT(@hs_connection);
SET @hs_valid = IFNULL(
      CHAR_LENGTH(@hs_c) BETWEEN 1 AND 20
  AND @hs_c NOT REGEXP '[^0-9]'
  AND (@hs_c = '0' OR LEFT(@hs_c, 1) <> '0')
  AND CAST(@hs_c AS DECIMAL(20,0)) <= 18446744073709551615, 0);

SET @hs_exists = (SELECT COUNT(*) FROM information_schema.TABLES
  WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'hs_spire_chat_history');
SET @hs_ok = (@hs_valid = 1 AND @hs_exists = 0);

-- Deliberate "table doesn't exist" error stops the batch before any DDL.
SET @hs_sql = CASE
  WHEN @hs_valid = 0 THEN 'SELECT * FROM hs_abort_missing_or_invalid_hs_connection'
  WHEN @hs_exists > 0 THEN 'SELECT * FROM hs_abort_target_exists_no_overwrite'
  ELSE 'DO 0' END;
EXECUTE IMMEDIATE @hs_sql;

-- DDL and DML stay gated as well, in case a client continues after errors.
SET @hs_sql = IF(@hs_ok, '
CREATE TABLE hs_spire_chat_history (
  event_id      BIGINT UNSIGNED NOT NULL PRIMARY KEY,
  connection_id BIGINT UNSIGNED NOT NULL,
  record_kind   VARCHAR(10) CHARACTER SET ascii COLLATE ascii_bin NOT NULL,
  record_id     INT UNSIGNED NOT NULL,
  event_name    VARCHAR(40) CHARACTER SET ascii COLLATE ascii_bin NOT NULL,
  user_id       BIGINT UNSIGNED NOT NULL,
  created_at    DATETIME NOT NULL,
  reason        VARCHAR(255) NULL,
  KEY idx_connection (connection_id),
  KEY idx_kind_id_event (record_kind, record_id, event_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin', 'DO 0');
EXECUTE IMMEDIATE @hs_sql;

SET @hs_sql = IF(@hs_ok, '
INSERT INTO hs_spire_chat_history
  (event_id, connection_id, record_kind, record_id, event_name, user_id, created_at, reason)
SELECT
  x.id,
  CAST(@hs_c AS UNSIGNED),
  x.kind,
  CAST(JSON_UNQUOTE(x.id_json) AS UNSIGNED),
  x.event_name,
  x.user_id,
  x.created_at,
  IF(JSON_TYPE(x.reason_json) = ''STRING'',
     LEFT(JSON_UNQUOTE(x.reason_json), 255), NULL)
FROM (
  SELECT s.id, s.kind, s.event_name, s.user_id, s.created_at,
    JSON_EXTRACT(s.doc, CASE s.kind
      WHEN ''channels'' THEN ''$.channel_id''
      WHEN ''reserved'' THEN ''$.reserved_id''
      ELSE ''$.saylink_id'' END) AS id_json,
    JSON_EXTRACT(s.doc, ''$.reason'') AS reason_json
  FROM (
    SELECT id, event_name, user_id, created_at,
      IF(JSON_VALID(data), data, ''{}'') AS doc,
      CASE
        WHEN BINARY event_name IN (''CHAT_CHANNEL_CREATE'', ''CHAT_CHANNEL_UPDATE'', ''CHAT_CHANNEL_DELETE'')
          THEN ''channels''
        WHEN BINARY event_name IN (''CHAT_RESERVED_NAME_CREATE'', ''CHAT_RESERVED_NAME_UPDATE'', ''CHAT_RESERVED_NAME_DELETE'')
          THEN ''reserved''
        WHEN BINARY event_name IN (''CHAT_SAYLINK_CREATE'', ''CHAT_SAYLINK_UPDATE'', ''CHAT_SAYLINK_DELETE'')
          THEN ''saylinks''
      END AS kind
    FROM spire_user_event_log
    WHERE server_database_connection_id = CAST(@hs_c AS UNSIGNED)
  ) s
  WHERE s.kind IS NOT NULL
) x
WHERE JSON_TYPE(x.id_json) IN (''INTEGER'', ''STRING'')
  AND CHAR_LENGTH(JSON_UNQUOTE(x.id_json)) BETWEEN 1 AND 10
  AND JSON_UNQUOTE(x.id_json) NOT REGEXP ''[^0-9]''
  AND LEFT(JSON_UNQUOTE(x.id_json), 1) <> ''0''
  AND CAST(JSON_UNQUOTE(x.id_json) AS DECIMAL(10,0)) <= 2147483647', 'DO 0');
EXECUTE IMMEDIATE @hs_sql;
