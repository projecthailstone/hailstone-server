# Runbook: restoring the database

Slice D5-11 (hot-patch-ops.md 12.5 and 12.5.1). How the backups are tested every week, how to run a test by hand, the
quarterly drill (a restore into a new database server with a world booted on it), and a real restore after `db-main`
is lost. The backups themselves are D5-10's (hot-patch-ops.md 12.3.1).

**Never restore into `hailstorm-db`** (or whichever server is `db-main`) while it runs: every restore here goes into a
server of its own. A real restore (section 5) replaces `db-main` only after the old one is gone or stopped for good.

## 1. What runs by itself

- The backup container (`hailstorm-backup`) streams the binary log to the backup disk, dumps every night at 04:00,
  copies the disk to the LAN machine every 5 minutes (restic, encrypted).
- Every Sunday at 05:00 (`RESTORE_WEEKDAY`, `RESTORE_AT` in `backup.conf`) it runs `restore_test.sh`: the newest dump
  that ended before 10 minutes ago is loaded into a throwaway MariaDB server inside the container (its own data
  folder under `/var/tmp/hs-restore`, a socket only, no network), the binary log is replayed to 10 minutes ago, and
  the copy is checked (section 3). Every fourth week (`RESTORE_LAN_EVERY_WEEKS`) the test restores from the LAN copy
  instead of the disk. The scratch server is stopped and deleted at the end.
- The result is an `hs_backup_runs` row of kind `restore_test`. `hsctl backup status`, `GET backups` and hs-control's
  Status page show it, with these alerts:

  | Alert | Severity | Meaning | What to do |
  |---|---|---|---|
  | `no_restore_test` | warn | no restore test has passed yet | run one (section 2) |
  | `restore_old` | error | the last good restore test is more than 8 days old | look at the container (`hs-backup.sh logs`), run one |
  | `restore_failed` | error | the newest restore test failed; the message is its error | section 4 |
  | `restore_inconclusive` | warn | the newest restore test's replay was refused across DDL on another schema's table (replayed one schema at a time, hot-patch-ops.md 12.5.1); it says nothing about the backups | run one after the next dump, or with `--to` before the DDL (not recorded) |

## 2. A restore test by hand

From hs-control (the backup container does it within 15 s):

    hsctl backup run restore_test           # from the backup disk
    hsctl backup run restore_test --lan     # from the LAN copy
    hsctl backup ls --kind restore_test     # the result (detail: steps, counts, error)

Or on the Docker host, in a throwaway container of the backup image (the backup disk mounted read-only; the container
and its scratch server are deleted afterwards). It prints the progress on stderr and the result JSON last:

    utils/backup/hs-backup.sh restore-test test-server/backup                       # 10 minutes ago, disk
    utils/backup/hs-backup.sh restore-test test-server/backup --from lan            # the LAN copy
    utils/backup/hs-backup.sh restore-test test-server/backup --to '2026-12-20 18:30:00'   # a time, UTC
    utils/backup/hs-backup.sh restore-test test-server/backup --dump 2026-12-20T040000Z    # that dump

The first two are standard runs and are recorded in `hs_backup_runs` (the summary and its alerts follow them); a run
with `--to`, `--dump` or `--source` tests something else and is not recorded (its result says `recorded: false`).

A test needs `RESTORE_MIN_FREE_MB` (4 GB) plus `RESTORE_FREE_FACTOR` (15) times the dump's compressed size free in the
container's `/var/tmp` (on the host's root filesystem: the live database's disk on a one-disk host), and stops its
scratch server and fails if less than `RESTORE_FLOOR_MB` (2 GB) is left while it runs. It takes a few minutes per
hundred MB of dump.

## 3. What a test checks

In order; the first failure ends the run and is its error (`restore_test.sh`'s header has the details):

1. `source`: the backup disk (its marker), the LAN copy (restic restores the newest snapshot's dump and the binary logs
   it needs into the scratch folder; never written back), or a folder (`--source`).
2. `dump`: the newest dump that ended at or before the target and was taken with the binary log on; `SHA256SUMS`,
   each file's sha256 against `MANIFEST.json`, `zstd -t`.
3. `archive`: the binary log files from the dump's position on: no gap (`check_gtids.sh`), and they reach the target.
4. `load`: each dump file into the scratch server.
5. `target`: the GTID of the target time (the last transaction of each domain before it).
6. `replay_checksum_point`: each dump file replayed **from its own GTID and only for its own schemas** (the runtime
   dump is taken after the player one) up to the dump job's checksum point.
7. `checksums`: `CHECKSUM TABLE` of `account` and `character_data` equal to the dump job's at that point.
8. `replay_target`: every schema on to the target.
9. `tables`: every table the live server had at the target time is in the copy.
10. `counts`: `character_data`, `inventory`, `character_currency` and `hs_audit_log` within 1000 rows or 5 % of the
    live counts now.
11. `audit`: `hs_audit_log`'s hash chain verifies on the copy (the same walk as `hsctl audit verify`).
12. `live` (from the disk only): the copy replayed on to a consistent snapshot of the live server has the same row
    checksums of `account` and `character_data`, the same four counts and the same list of tables.

## 4. When a test fails

The error names the step. The usual causes:

| Step | Cause | Fix |
|---|---|---|
| `source` | the LAN machine is down, the ssh key or the restic password changed | `hs-backup.sh list test-server/backup`; the key in the LAN account's `authorized_keys`; `secrets/restic.pass` |
| `dump` | a dump file damaged on the disk (sums differ) | take a dump now (`hsctl backup run dump`); check the disk (`dmesg`, SMART); the LAN copy still holds older snapshots |
| `archive` "gap" | the stream was down longer than the server kept its binary log | the stream's rows (`hsctl backup ls --kind stream`); take a dump now: restores start after it |
| `archive` "ends before" | the stream is behind or stopped | `hs-backup.sh status`; `binlog_stream.sh status` in the container |
| `load`, `replay_*` | the scratch server refused a statement (its error is in the message) | a bug to report with the message; run it again by hand to see the scratch log |
| `checksums` | the copy differs from the dump job's checksum | **the backups are not trustworthy**: take a dump now, run the test on it, report |
| `counts` | a large change since the target (a mass delete, an import) | compare by hand; if nothing explains it, treat as `checksums` |
| `audit` | a sealed audit row differs from its hash | compare with `hsctl audit verify` on the live server: if live verifies, the backup is damaged |
| `live` | the copy and the live server differ at the same position | as `checksums` |

## 5. The quarterly drill: a new db-main and a world on it

Once a quarter, by hand. It proves a full restore works end to end without touching the running stack. Takes about
half an hour. Everything below runs on the Docker host, in the eqemu checkout; `~/hs-drill` is the drill's folder.

1. **Restore and keep the copy.** The test as in section 2, to 10 minutes ago, keeping the restored data folder:

       utils/backup/hs-backup.sh restore-test test-server/backup --no-live --keep ~/hs-drill

   It must print `"ok": true` and `"kept": "/restore-keep/data"`. The folder `~/hs-drill/data` is the restored server.
   The checks in section 3 have passed on it (without the live comparison: the drill's copy stays at the target).

2. **Start it as a database server**, with db-main's settings, on a network of its own (no published port):

       docker network create hs-drill
       docker volume create hs-drill-binlog
       docker run -d --name hs-drill-db --network hs-drill --user "$(id -u):$(id -g)" \
           -v ~/hs-drill/data:/var/lib/mysql -v hs-drill-binlog:/var/lib/mysql-binlog \
           -v "$PWD/utils/db/db-main.cnf:/etc/mysql/conf.d/db-main.cnf:ro" \
           mariadb:11.8 --max_allowed_packet=256M --innodb_buffer_pool_size=1G --innodb_log_file_size=512M

   The copy has only the four schemas and a `root@localhost` without a password (its `mysql` schema is new): no game
   users. Give root a password and make the game user as `test-server/.env` names it:

       docker exec -it hs-drill-db mariadb -uroot
         ALTER USER 'root'@'localhost' IDENTIFIED BY '<a drill password>';
         CREATE USER '<DB_USER>'@'%' IDENTIFIED BY '<a drill password>';
         GRANT ALL ON `peq`.* TO '<DB_USER>'@'%';
         GRANT ALL ON `peq_runtime`.* TO '<DB_USER>'@'%';
         GRANT ALL ON `peq_logs`.* TO '<DB_USER>'@'%';

   (A real `db-main` then gets the audit grants of D5-9 with `utils/db/d5_9_grants.sh` and `DB_CONTAINER=hs-drill-db`,
   and the backup user with `hs-backup.sh db-user`; the drill can skip both.)

3. **Boot a world on it** in a throwaway server container on the drill network: a copy of the server folder with the
   database settings pointing at `hs-drill-db`, nothing published:

       rsync -a --exclude logs --exclude spire-cache test-server/runtime/ ~/hs-drill/server/
       # in ~/hs-drill/server/eqemu_config.json: database.host (and content_database.host) = hs-drill-db, port 3306,
       # the drill user and password
       docker run --rm -it --name hs-drill-world --network hs-drill -v ~/hs-drill/server:/server -w /server \
           hailstorm-server:24.04 bash -c '/server/bin/world database:version && timeout 60 /server/bin/world'

   Pass: `database:version` shows the same versions as the live server, and world boots to its listening line with
   no database error (the `timeout` stops it).

4. **Check the content.** A few queries on `hs-drill-db` against what you expect at the target time: the newest
   characters, a known character's level and money, `SELECT MAX(id) FROM peq_logs.hs_audit_log`.

5. **Clean up**:

       docker rm -f hs-drill-db; docker network rm hs-drill; docker volume rm hs-drill-binlog; rm -rf ~/hs-drill

Write the date, the dump, the target and the time it took in the drill log (the owner's notes).

## 6. A real restore (db-main lost)

1. Stop everything that writes to the database (the server container; the backup container keeps its disk and the
   stream stops by itself). Keep the old data volume if it still exists: do not delete anything yet.
2. Choose the target: the newest time (the stream's last transaction: `hs-backup.sh check-gtids`), or a time just
   before a bad change (a mistaken mass delete). The backup disk is the first source; the LAN copy if the disk is lost
   (`--from lan`; restic needs `secrets/restic.pass`, which the owner keeps a copy of off the machine).
3. Restore with section 5, steps 1 and 2 (`--to` the target), as the new `db-main`: its data folder on the database
   machine's data disk, its container named and placed as the old one (compose), with the D5-9 binary log volume.
   The new server's binary log starts at a new position: **take a dump at once** (`hs-backup.sh run test-server/backup
   dump`) and expect the stream to record a reset (its old files move to `binlog/old-<time>/`, hot-patch-ops.md
   12.3.1).
4. Make the users: the game user, `hs_sealer` and the audit grants (`d5_9_grants.sh`), the backup user
   (`hs-backup.sh db-user`), hs-control's and any read-only users. Their passwords are in the existing config files.
5. Start the server container; `hsctl audit verify`; `hsctl backup status` (a fresh dump, the stream running); then a
   restore test (section 2) once the dump is there.
