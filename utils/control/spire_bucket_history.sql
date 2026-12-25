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
  WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'hs_spire_bucket_history');
SET @hs_ok = (@hs_valid = 1 AND @hs_exists = 0);

-- Deliberate "table doesn't exist" error stops the batch before any DDL.
SET @hs_sql = CASE
  WHEN @hs_valid = 0 THEN 'SELECT * FROM hs_abort_missing_or_invalid_hs_connection'
  WHEN @hs_exists > 0 THEN 'SELECT * FROM hs_abort_target_exists_no_overwrite'
  ELSE 'DO 0' END;
EXECUTE IMMEDIATE @hs_sql;

-- DDL and DML stay gated as well, in case a client continues after errors.
SET @hs_sql = IF(@hs_ok, '
CREATE TABLE hs_spire_bucket_history (
  event_id      BIGINT UNSIGNED NOT NULL PRIMARY KEY,
  connection_id BIGINT UNSIGNED NOT NULL,
  record_id     BIGINT UNSIGNED NOT NULL,
  user_id       BIGINT UNSIGNED NOT NULL,
  event_name    VARCHAR(40) CHARACTER SET ascii COLLATE ascii_bin NOT NULL,
  created_at    DATETIME NOT NULL,
  reason        VARCHAR(255) NULL,
  KEY idx_connection (connection_id),
  KEY idx_record_event (record_id, event_id)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin', 'DO 0');
EXECUTE IMMEDIATE @hs_sql;

SET @hs_sql = IF(@hs_ok, '
INSERT INTO hs_spire_bucket_history
  (event_id, connection_id, record_id, user_id, event_name, created_at, reason)
SELECT
  x.id,
  CAST(@hs_c AS UNSIGNED),
  CAST(JSON_UNQUOTE(x.bucket_json) AS UNSIGNED),
  x.user_id,
  x.event_name,
  x.created_at,
  IF(JSON_TYPE(x.reason_json) = ''STRING'',
     LEFT(JSON_UNQUOTE(x.reason_json), 255), NULL)
FROM (
  SELECT s.id, s.event_name, s.user_id, s.created_at,
    JSON_EXTRACT(s.doc, ''$.bucket_id'') AS bucket_json,
    JSON_EXTRACT(s.doc, ''$.reason'')    AS reason_json
  FROM (
    SELECT id, event_name, user_id, created_at,
      IF(JSON_VALID(data), data, ''{}'') AS doc
    FROM spire_user_event_log
    WHERE server_database_connection_id = CAST(@hs_c AS UNSIGNED)
      AND BINARY event_name IN (''DATA_BUCKET_CREATE'',
                                ''DATA_BUCKET_UPDATE'',
                                ''DATA_BUCKET_DELETE'')
  ) s
) x
WHERE JSON_TYPE(x.bucket_json) IN (''INTEGER'', ''STRING'')
  AND CHAR_LENGTH(JSON_UNQUOTE(x.bucket_json)) BETWEEN 1 AND 20
  AND JSON_UNQUOTE(x.bucket_json) NOT REGEXP ''[^0-9]''
  AND LEFT(JSON_UNQUOTE(x.bucket_json), 1) <> ''0''
  AND CAST(JSON_UNQUOTE(x.bucket_json) AS DECIMAL(20,0)) <= 18446744073709551615', 'DO 0');
EXECUTE IMMEDIATE @hs_sql;
