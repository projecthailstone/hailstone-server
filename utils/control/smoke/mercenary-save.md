# Failed mercenary save smoke test

Use only an isolated disposable MariaDB database. Fixtures are synthetic owner 2 and active mercenary ID 1, slot 0, named Snowguard, with one saved buff 269 above 120 ticks. Set UnitMode 0.

## 1. Check and snapshot

Expect one row with `Snowguard`, one saved buff and more than 120 ticks. Take a full fixture snapshot before installing the triggers.

```sql
SELECT Name, b.TicsRemaining,
  (SELECT COUNT(*) FROM merc_buffs WHERE MercId=1) AS buff_rows
FROM mercs m JOIN merc_buffs b ON b.MercId=m.MercID
WHERE m.MercID=1 AND m.OwnerCharacterID=2 AND m.Slot=0
  AND m.IsSuspended=0 AND b.SpellId=269;
```

## 2. Setup

Run as a script without `--force`. Stop on any error.

```sql
DELIMITER $$
BEGIN NOT ATOMIC
  IF (SELECT COUNT(*) FROM mercs
       WHERE MercID=1 AND OwnerCharacterID=2 AND Slot=0 AND Name='Snowguard' AND IsSuspended=0) <> 1
  OR (SELECT COUNT(*) FROM merc_buffs WHERE MercId=1) <> 1
  OR (SELECT COUNT(*) FROM merc_buffs WHERE MercId=1 AND SpellId=269 AND TicsRemaining>120) <> 1
  OR (SELECT COUNT(*) FROM information_schema.TABLES
       WHERE TABLE_SCHEMA=DATABASE() AND TABLE_NAME IN ('mercs','merc_buffs')
         AND ENGINE='InnoDB') <> 2
  THEN
    SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='rbk preflight failed';
  END IF;
END$$
DELIMITER ;

CREATE TABLE zz_rbk_baseline ENGINE=InnoDB AS
  SELECT MercID, Name FROM mercs WHERE MercID=1 AND OwnerCharacterID=2 AND Slot=0;

CREATE TABLE zz_rbk_attempts (
  parent_attempts INT NOT NULL,
  buff_attempts   INT NOT NULL
) ENGINE=MEMORY;
INSERT INTO zz_rbk_attempts VALUES (0,0);

DELIMITER $$
CREATE TRIGGER zz_rbk_parent BEFORE UPDATE ON mercs FOR EACH ROW
BEGIN
  IF OLD.MercID=1 AND OLD.OwnerCharacterID=2 AND OLD.Slot=0 THEN
    UPDATE zz_rbk_attempts SET parent_attempts=parent_attempts+1;
    SET NEW.Name='ZZRbkProbe';
  END IF;
END$$

CREATE TRIGGER zz_rbk_buff BEFORE INSERT ON merc_buffs FOR EACH ROW
BEGIN
  IF NEW.MercId=1 THEN
    UPDATE zz_rbk_attempts SET buff_attempts=buff_attempts+1;
    SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='rbk: buff insert rejected';
  END IF;
END$$
DELIMITER ;
```

## 3. Exercise

Start the hosts and log in as character 2 with the headless client. Check that Snowguard joins the group, wait five seconds, camp and stop the hosts. Keep the database running.

## 4. Verify

Both counters must be positive and `name_rolled_back` must be `1`.

```sql
SELECT a.parent_attempts, a.buff_attempts, m.Name=b.Name AS name_rolled_back
  FROM zz_rbk_attempts a, zz_rbk_baseline b JOIN mercs m ON m.MercID=b.MercID;
```

## 5. Teardown

Run even if the test fails, with hosts stopped.

```sql
DROP TRIGGER IF EXISTS zz_rbk_buff;
DROP TRIGGER IF EXISTS zz_rbk_parent;

UPDATE mercs m JOIN zz_rbk_baseline b ON b.MercID=m.MercID
   SET m.Name=b.Name
 WHERE m.MercID=1 AND m.OwnerCharacterID=2 AND m.Slot=0 AND m.Name='ZZRbkProbe';

DROP TABLE IF EXISTS zz_rbk_attempts;
DROP TABLE IF EXISTS zz_rbk_baseline;
```

Finally, restore the full fixture snapshot. Login consumes the buff, and a failed save cannot restore it. Repeat step 1 to confirm restoration.
