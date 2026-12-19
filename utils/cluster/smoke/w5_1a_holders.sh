#!/usr/bin/env bash
# Step 5 slice W5-1a live check (docs/server/world-ha.md 5.1, step5-plan.md 1.6): after a world boot with this
# build, custom migration hs_holders has run, the table is in the player schema (not runtime or logs on a split
# server), with the columns world-ha.md 5.1 names, and db_version's custom_version is at least the migration's.
#
#   MARIADB='docker exec -i hailstorm-db mariadb -u<user> -p<pass> <player-db>' \
#     utils/cluster/smoke/w5_1a_holders.sh [CUSTOM_VERSION]
#
#   MARIADB          the client command for the player database, as one string (default: mariadb). Never printed.
#   CUSTOM_VERSION   the version the migration got at merge (default 16, its number since the wave 1 merge)
#   RUNTIME_SCHEMA, LOGS_SCHEMA   the split schemas (default peq_runtime, peq_logs: test-server/runtime/hailstorm.json)
#
# Read-only: SELECTs on information_schema and db_version.
set -u
mariadb=${MARIADB:-mariadb}
want=${1:-16}
runtime=${RUNTIME_SCHEMA:-peq_runtime} logs=${LOGS_SCHEMA:-peq_logs}
failed=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; failed=1; }
sql() { $mariadb --skip-column-names -e "$1"; }

player=$(sql "SELECT DATABASE()") || { echo "cannot reach the player database through MARIADB"; exit 2; }
echo "player schema: $player"

v=$(sql "SELECT custom_version FROM db_version LIMIT 1")
[ -n "$v" ] && [ "$v" -ge "$want" ] && pass "db_version.custom_version $v >= $want" || fail "db_version.custom_version is '$v', want >= $want"

where=$(sql "SELECT GROUP_CONCAT(TABLE_SCHEMA ORDER BY TABLE_SCHEMA) FROM information_schema.TABLES WHERE TABLE_NAME = 'hs_holders'")
[ "$where" = "$player" ] && pass "hs_holders is in $player only" || fail "hs_holders is in [$where], want [$player] only ($runtime / $logs must not have it)"

cols=$(sql "SELECT GROUP_CONCAT(CONCAT(COLUMN_NAME, ' ', COLUMN_TYPE, IF(IS_NULLABLE = 'NO', ' nn', '')) ORDER BY ORDINAL_POSITION SEPARATOR ', ')
	FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'hs_holders'")
expect="holder_id varchar(64) nn, kind tinyint(3) unsigned nn, epoch bigint(20) unsigned nn, role tinyint(3) unsigned nn, lock_conn_id bigint(20) unsigned nn, main_conn_id bigint(20) unsigned nn, machine varchar(64) nn, pid int(10) unsigned nn, proc_start bigint(20) unsigned nn, build varchar(64) nn, started_at datetime(3) nn, heartbeat_at datetime(3) nn"
# MariaDB 11 may print integer types without display widths; compare with them removed.
norm() { sed -E 's/(int|bigint|tinyint)\([0-9]+\)/\1/g'; }
[ "$(norm <<<"$cols")" = "$(norm <<<"$expect")" ] && pass "columns as world-ha.md 5.1" || { fail "columns"; echo "  got:  $cols"; echo "  want: $expect"; }

pk=$(sql "SELECT GROUP_CONCAT(COLUMN_NAME) FROM information_schema.KEY_COLUMN_USAGE WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'hs_holders' AND CONSTRAINT_NAME = 'PRIMARY'")
[ "$pk" = holder_id ] && pass "primary key holder_id" || fail "primary key is '$pk'"

engine=$(sql "SELECT ENGINE FROM information_schema.TABLES WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'hs_holders'")
[ "$engine" = InnoDB ] && pass "InnoDB" || fail "engine is '$engine'"

[ $failed = 0 ] && echo "ALL PASSED" || echo "SOME CHECKS FAILED"
exit $failed
