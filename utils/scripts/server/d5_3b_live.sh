#!/bin/sh
# Migrations and DDL run by code, live (docs/server/hot-patch-ops.md 5.3-5.4, slice D5-3b).
#
#   1. expand under load: an expand statement the linter passes (a nullable column at the end of `account`, a player
#      table no code REPLACEs, ALGORITHM=INSTANT) is applied while the running zones serve the live smoke set; the
#      smoke set passes before and after, nothing restarts, and the ALTER takes well under a second. The probe column
#      is dropped at the end (its contract half), whatever happens. A copy-forcing variant (no ALGORITHM) is shown to
#      fail the linter;
#   2. no DDL at boot: with hailstorm.json database.migrate_at_boot false, the general log is on while world and
#      hs-control restart and a one-off zone and UCS boot; the log holds no CREATE/ALTER/DROP/RENAME TABLE or INDEX
#      from any of them, and does hold their information_schema checks (EnsureDdl in check mode);
#   3. check and create: an engine table renamed away is reported by `world database:engine-ddl` (exit 1, "table
#      hs_change_set_rows"), made again by `world database:updates --phase expand` ("Engine tables: [28] statements
#      ran"), after which `world database:engine-ddl` exits 0. The renamed table is put back;
#   4. the follow-up goes with the statement: quest_scripts loses its data_name column (as a table from before slice Q6
#      has none); `world database:updates --phase expand` adds it back and NULLs every handlers ("[data_name] added,
#      follow-up ran"), so the next script load rescans each script; a second run adds nothing and runs no follow-up.
#      If the column is still missing at the end, the expand phase is run again. Zones fill data_name and handlers
#      again at their next script load.
# hailstorm.json, the general log settings and the renamed table are put back at the end, whatever happens.
#
# Usage: SQL='docker exec -i <db-container> mariadb -uroot -p<pass> <player db>' SMOKE='<command>' d5_3b_live.sh [1|2|3]
#   SQL            runs the SQL on its stdin against the player database; needs SUPER (SET GLOBAL general_log). Never
#                  printed.
#   SMOKE          runs the live smoke set against the running server and exits 0 when it passes, for example
#                  'cd ~/Documents/github/hailstone-client && tools/live_smoke.sh SERVER_ADDRESS USER PASS CHAR'.
#                  Without it step 1 applies the statement and checks the zones stay up, and says the smoke set was
#                  skipped.
#   CONTENT_SQL    the same for the content database, for step 3 (default: SQL; set it when the content database is a
#                  schema of its own)
#   HSC_CONTAINER  the server container (default hailstorm-server); SERVER_DIR the server folder in it (/server).
#   RESTART_WAIT   the most seconds to wait for a restarted world (default 240).
# Steps 2 and 3 start with `world database:engine-ddl --create`, as a deploy's expand phase would, so an engine table
# that no process has made yet (the add-on tables before the first add-on load, say) exists before anything checks it.
# The steps to run (default all): one or more of 1 2 3 4. Step 2 restarts world and hs-control twice (once with the
# setting off, once at the end with it as it was). Run it in a test window; takes about 6-10 minutes.
set -u
[ -n "${SQL:-}" ] || { sed -n '2,36p' "$0"; exit 2; }
CONTENT_SQL=${CONTENT_SQL:-$SQL}
steps=${*:-1 2 3 4}
container=${HSC_CONTAINER:-hailstorm-server}
dir=${SERVER_DIR:-/server}
here=$(cd "$(dirname "$0")/../../.." && pwd)
work=$(mktemp -d)
fail=0
pass() { echo "PASS $*"; }
failed() { echo "FAIL $*"; fail=1; }
info() { echo "INFO $*"; }
sql() { sh -c "$SQL -N -B" 2>"$work/sql.err"; }
csql() { sh -c "$CONTENT_SQL -N -B" 2>"$work/sql.err"; }
inc() { docker exec "$container" sh -c "$1"; }
one_off() { # one_off NAME SECONDS ARGS: runs bin/NAME once; output in $work/NAME.out, exit code in $rc
	rc=0
	inc "cd $dir && timeout $2 ./bin/$1 $3" >"$work/$1.out" 2>&1 || rc=$?
}
probe_added=0
renamed=0
log_on=0
json_saved=0
dropped_data_name=0
has_data_name() {
	echo "SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'quest_scripts' AND COLUMN_NAME = 'data_name';" | csql
}
restore() {
	if [ "$dropped_data_name" = 1 ] && [ "$(has_data_name)" != 1 ]; then
		inc "cd $dir && timeout 120 ./bin/world database:updates --phase expand" >/dev/null 2>&1
		[ "$(has_data_name)" = 1 ] || echo "FAIL quest_scripts.data_name is missing: run world database:updates --phase expand"
	fi
	[ "$probe_added" = 1 ] && echo "ALTER TABLE \`account\` DROP COLUMN IF EXISTS \`hs_d53b_probe\`, ALGORITHM=INSTANT;" | sql
	if [ "$renamed" = 1 ]; then
		echo "DROP TABLE IF EXISTS \`hs_change_set_rows\`; RENAME TABLE \`hs_change_set_rows_d53b\` TO \`hs_change_set_rows\`;" | csql ||
			echo "FAIL put hs_change_set_rows back by hand: RENAME TABLE hs_change_set_rows_d53b TO hs_change_set_rows"
	fi
	[ "$log_on" = 1 ] && echo "SET GLOBAL general_log = $old_general; SET GLOBAL log_output = '$old_output';" | sql
	if [ "$json_saved" = 1 ]; then
		inc "if [ -f $dir/hailstorm.json.d53b-backup ]; then mv $dir/hailstorm.json.d53b-backup $dir/hailstorm.json; \
			else rm -f $dir/hailstorm.json $dir/hailstorm.json.d53b-none; fi"
	fi
	rm -rf "$work"
}
trap restore EXIT

restart() { # restart PROGRAM: kills it (the container's loop starts it again) and waits for a new pid
	old=$(inc "pgrep -x $1" | head -1)
	inc "pkill -x $1" || true
	waited=0
	while :; do
		new=$(inc "pgrep -x $1" | head -1)
		if [ -n "$new" ] && [ "$new" != "$old" ]; then
			if [ "$1" != world ] || inc "grep -q 'Connected to Loginserver' $dir/logs/world_$new.log 2>/dev/null"; then
				break
			fi
		fi
		[ "$waited" -ge "${RESTART_WAIT:-240}" ] && { failed "no new $1 within ${RESTART_WAIT:-240} s"; return 1; }
		sleep 5
		waited=$((waited + 5))
	done
	pass "$1 restarted (pid ${old:-none} -> $new, about $waited s)"
}

smoke() { # smoke LABEL
	if [ -z "${SMOKE:-}" ]; then
		info "live smoke set skipped ($1): SMOKE is not set"
		return 0
	fi
	if sh -c "$SMOKE" >"$work/smoke.out" 2>&1; then
		pass "live smoke set ($1)"
	else
		failed "live smoke set ($1); last lines:"
		tail -8 "$work/smoke.out" | sed 's/^/  /'
	fi
}

# ---- 1. an expand statement while the old release's zones run ----
if echo "$steps" | grep -q 1; then
	grep -qx account "$here/utils/scripts/replaced_tables.txt" &&
		failed "account is in replaced_tables.txt: pick another table for the probe"
	stmt='ALTER TABLE `account` ADD COLUMN IF NOT EXISTS `hs_d53b_probe` int unsigned NULL DEFAULT NULL, ALGORITHM=INSTANT'
	mk_manifest() { # the statement as a custom expand entry, for the linter
		cat >"$work/manifest_custom.h" <<EOF
std::vector<ManifestEntry> manifest_entries_custom = {
	ManifestEntry{ .version = 999, .description = "d53b_probe", .sql = R"($1)", .phase = MigrationPhase::Expand, },
};
EOF
	}
	mk_manifest "$stmt"
	if python3 "$here/utils/scripts/migration_lint.py" --root "$here" --manifest "$work/manifest_custom.h" \
		--allow /dev/null >"$work/lint.out" 2>&1; then
		pass "the probe statement passes migration_lint.py as an expand entry"
	else
		failed "migration_lint.py refused the probe statement:"; sed 's/^/  /' "$work/lint.out"
	fi
	mk_manifest 'ALTER TABLE `account` ADD COLUMN `hs_d53b_probe` int unsigned NULL AFTER `id`'
	if python3 "$here/utils/scripts/migration_lint.py" --root "$here" --manifest "$work/manifest_custom.h" \
		--allow /dev/null >"$work/lint.out" 2>&1; then
		failed "migration_lint.py passed a copying ALTER with AFTER"
	else
		grep -q "online-alter" "$work/lint.out" && grep -q "after-first" "$work/lint.out" &&
			pass "the copying variant is refused (online-alter, after-first)" ||
			failed "the copying variant was refused for other reasons: $(cat "$work/lint.out")"
	fi
	zones0=$(inc "pgrep -x zone | wc -l")
	smoke "before"
	start=$(date +%s%N)
	if echo "$stmt;" | sql; then
		probe_added=1
		ms=$(( ($(date +%s%N) - start) / 1000000 ))
		[ "$ms" -lt 1000 ] && pass "expand ALTER applied in $ms ms while $zones0 zone processes run" ||
			failed "expand ALTER took $ms ms (INSTANT should be milliseconds)"
	else
		failed "the expand ALTER failed: $(cat "$work/sql.err")"
	fi
	zones1=$(inc "pgrep -x zone | wc -l")
	[ "$zones1" -ge "$zones0" ] && pass "zone processes still up ($zones1)" || failed "zone processes went from $zones0 to $zones1"
	smoke "after the expand ALTER, no restart"
	col=$(echo "SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'account' AND COLUMN_NAME = 'hs_d53b_probe';" | sql)
	[ "$col" = 1 ] && pass "account.hs_d53b_probe is there during the smoke set" || failed "probe column missing ($col)"
	if echo 'ALTER TABLE `account` DROP COLUMN IF EXISTS `hs_d53b_probe`, ALGORITHM=INSTANT;' | sql; then
		probe_added=0
		pass "probe column dropped (its contract half)"
	else
		failed "cannot drop the probe column: $(cat "$work/sql.err")"
	fi
fi

baseline() {
	one_off world 120 "database:engine-ddl --create"
	[ "$rc" = 0 ] && pass "world database:engine-ddl --create: every engine table made or there" ||
		{ failed "world database:engine-ddl --create exit $rc:"; grep -v "	ok$" "$work/world.out" | tail -5 | sed 's/^/  /'; }
}

# ---- 2. no DDL at boot with migrate_at_boot off ----
if echo "$steps" | grep -q 2; then
	baseline
	old_general=$(echo "SELECT @@GLOBAL.general_log;" | sql)
	old_output=$(echo "SELECT @@GLOBAL.log_output;" | sql)
	case $old_general in 0|1) ;; *) failed "cannot read the general log settings: $(cat "$work/sql.err")"; exit 1 ;; esac
	inc "cp $dir/hailstorm.json $dir/hailstorm.json.d53b-backup 2>/dev/null || echo '{}' > $dir/hailstorm.json.d53b-none"
	json_saved=1
	inc "cd $dir && f=hailstorm.json && { [ -f \$f ] || echo '{}' > \$f; } && \
		jq '.database = ((.database // {}) + {\"migrate_at_boot\": false})' \$f > \$f.tmp && mv \$f.tmp \$f" ||
		{ failed "cannot write hailstorm.json"; exit 1; }
	pass "hailstorm.json database.migrate_at_boot false"
	t0=$(echo "SELECT NOW(6);" | sql)
	echo "SET GLOBAL log_output = 'TABLE'; SET GLOBAL general_log = 1;" | sql || { failed "cannot turn the general log on (SUPER?)"; exit 1; }
	log_on=1
	pass "general log on from $t0"
	restart world
	[ "${SKIP_CONTROL:-0}" = 1 ] || restart hs-control
	one_off zone 60 ""
	grep -q "Database check: up to date" "$work/zone.out" && pass "a one-off zone booted past the checks" ||
		{ failed "the one-off zone did not boot (exit $rc)"; tail -5 "$work/zone.out" | sed 's/^/  /'; }
	[ "${SKIP_UCS:-0}" = 1 ] || one_off ucs 30 ""
	echo "SET GLOBAL general_log = 0;" | sql
	ddl="CONVERT(argument USING utf8mb4) REGEXP '^[[:space:]]*(CREATE|ALTER|DROP|RENAME)[[:space:]]+(TABLE|INDEX|ONLINE|IGNORE|UNIQUE|OR)' \
		AND CONVERT(argument USING utf8mb4) NOT REGEXP '^[[:space:]]*(CREATE|DROP)[[:space:]]+TEMPORARY'"
	n=$(echo "SELECT COUNT(*) FROM mysql.general_log WHERE event_time >= '$t0' AND command_type = 'Query' AND $ddl;" | sql)
	if [ "$n" = 0 ]; then
		pass "no CREATE/ALTER/DROP/RENAME of a table or index in the general log since $t0"
	else
		failed "$n DDL statements in the general log since $t0:"
		echo "SELECT event_time, user_host, LEFT(CONVERT(argument USING utf8mb4), 120) FROM mysql.general_log \
			WHERE event_time >= '$t0' AND command_type = 'Query' AND $ddl LIMIT 20;" | sql | sed 's/^/  /'
	fi
	checks=$(echo "SELECT COUNT(*) FROM mysql.general_log WHERE event_time >= '$t0' AND command_type = 'Query' \
		AND CONVERT(argument USING utf8mb4) LIKE '%information_schema.COLUMNS%';" | sql)
	[ "${checks:-0}" -gt 0 ] && pass "EnsureDdl checked in place of DDL ($checks information_schema.COLUMNS reads)" ||
		failed "no information_schema.COLUMNS read in the general log: was EnsureDdl in check mode?"
	truncs=$(echo "SELECT COUNT(*) FROM mysql.general_log WHERE event_time >= '$t0' AND command_type = 'Query' \
		AND CONVERT(argument USING utf8mb4) REGEXP '^[[:space:]]*TRUNCATE';" | sql)
	info "$truncs TRUNCATE statements at boot (world's clears of shared tasks and the like: data, not schema; W5-4b's warm boot)"
	# put the setting back and restart world and hs-control on it
	inc "if [ -f $dir/hailstorm.json.d53b-backup ]; then mv $dir/hailstorm.json.d53b-backup $dir/hailstorm.json; \
		else rm -f $dir/hailstorm.json $dir/hailstorm.json.d53b-none; fi" && json_saved=0
	echo "SET GLOBAL general_log = $old_general; SET GLOBAL log_output = '$old_output';" | sql && log_on=0
	restart world
	[ "${SKIP_CONTROL:-0}" = 1 ] || restart hs-control
fi

# ---- 3. world database:engine-ddl reports a missing engine table; the expand phase makes it ----
if echo "$steps" | grep -q 3; then
	baseline
	one_off world 60 "database:engine-ddl"
	[ "$rc" = 0 ] && pass "world database:engine-ddl: every engine table is there ($(tail -1 "$work/world.out"))" ||
		{ failed "world database:engine-ddl exit $rc before the test:"; grep -v "	ok$" "$work/world.out" | tail -5 | sed 's/^/  /'; }
	if echo "RENAME TABLE \`hs_change_set_rows\` TO \`hs_change_set_rows_d53b\`;" | csql; then
		renamed=1
		pass "hs_change_set_rows renamed away"
	else
		failed "cannot rename hs_change_set_rows: $(cat "$work/sql.err")"
	fi
	one_off world 60 "database:engine-ddl"
	[ "$rc" = 1 ] && grep -q "table hs_change_set_rows" "$work/world.out" &&
		pass "world database:engine-ddl exits 1: $(grep -o '\[hs_change_set_rows\][^:]*' "$work/world.out" | head -1)" ||
		failed "world database:engine-ddl did not report the missing table (exit $rc)"
	one_off world 120 "database:updates --phase expand"
	[ "$rc" = 0 ] && grep -q "Engine tables: \[28\] statements ran" "$work/world.out" &&
		pass "world database:updates --phase expand made the engine tables" ||
		{ failed "world database:updates --phase expand (exit $rc):"; tail -5 "$work/world.out" | sed 's/^/  /'; }
	one_off world 60 "database:engine-ddl"
	[ "$rc" = 0 ] && pass "world database:engine-ddl exits 0 again" || failed "world database:engine-ddl exit $rc after the expand phase"
	if echo "DROP TABLE \`hs_change_set_rows\`; RENAME TABLE \`hs_change_set_rows_d53b\` TO \`hs_change_set_rows\`;" | csql; then
		renamed=0
		pass "hs_change_set_rows put back"
	else
		failed "cannot put hs_change_set_rows back: $(cat "$work/sql.err")"
	fi
fi

# ---- 4. the expand phase adds quest_scripts.data_name with its follow-up (every handlers NULLed) ----
if echo "$steps" | grep -q 4; then
	rows=$(echo "SELECT COUNT(*) FROM quest_scripts;" | csql)
	scanned=$(echo "SELECT COUNT(*) FROM quest_scripts WHERE handlers IS NOT NULL;" | csql)
	info "quest_scripts: [$rows] rows, [$scanned] with handlers"
	[ "${rows:-0}" -gt 0 ] 2>/dev/null || info "quest_scripts is empty: the follow-up still runs, but there is nothing to rescan"
	if [ "$(has_data_name)" = 1 ] &&
		echo "ALTER TABLE quest_scripts DROP KEY IF EXISTS data_name, DROP COLUMN data_name;" | csql; then
		dropped_data_name=1
		pass "quest_scripts.data_name dropped (a table from before slice Q6)"
	else
		failed "cannot drop quest_scripts.data_name: $(cat "$work/sql.err")"
	fi
	one_off world 120 "database:updates --phase expand"
	[ "$rc" = 0 ] && grep -q "\[data_name\] added, follow-up ran" "$work/world.out" &&
		pass "world database:updates --phase expand added data_name and ran its follow-up" ||
		{ failed "world database:updates --phase expand (exit $rc) did not run the follow-up:"; tail -5 "$work/world.out" | sed 's/^/  /'; }
	[ "$(has_data_name)" = 1 ] && pass "quest_scripts.data_name is back" || failed "quest_scripts.data_name is still missing"
	left=$(echo "SELECT COUNT(*) FROM quest_scripts WHERE handlers IS NOT NULL;" | csql)
	[ "$left" = 0 ] && pass "every handlers is NULL: each script is scanned again at the next load" ||
		failed "[$left] scripts kept their handlers: they would never get a data_name"
	one_off world 120 "database:updates --phase expand"
	[ "$rc" = 0 ] && ! grep -q "follow-up ran" "$work/world.out" &&
		pass "a second expand run adds nothing and runs no follow-up" ||
		failed "the second expand run (exit $rc) ran the follow-up again"
fi
exit $fail
