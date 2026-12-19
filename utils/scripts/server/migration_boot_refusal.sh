#!/bin/sh
# The always-on "database is behind" refusal, live (docs/server/hot-patch-ops.md 5.2 and 5.2.1, slice D5-3a).
#
# The database is put one custom expand entry behind this build: the newest required expand entry N (world
# database:version's custom_required_expand) loses its hs_migrations_applied row and db_version.custom_version is set
# to N-1. Its table stays, so its check query says it is applied: a migrating world records it without running SQL.
#   1. hailstorm.json database.migrate_at_boot false: a one-off zone, world, UCS and hs-control each exit 1 with
#      "Database is behind: custom migration [N] [...] (expand) is not applied" in their output;
#   2. migrate_at_boot true and world killed (the container's loop starts it again): the new world records entry N
#      ("[N] ... [already applied]"), connects to the loginserver, row N is in hs_migrations_applied with this
#      build's id, custom_version is back at N or above; a one-off zone gets past the check
#      ("Database check: up to date");
#   3. a session holds GET_LOCK('hs_migrations') for 15 s: a one-off `world database:updates --phase expand` logs
#      "Another migration runner holds [hs_migrations]", waits for it, and exits 0 (nothing is pending).
# hailstorm.json is put back as it was at the end, whatever happens; on a failure the database is put back too
# (custom_version and row N).
#
# Usage: SQL='docker exec -i <db-container> mariadb -u<user> -p<pass> <player db>' migration_boot_refusal.sh
#   SQL            runs the SQL on its stdin against the player database (reads, and the two writes above). Never
#                  printed.
#   HSC_CONTAINER  the server container (default hailstorm-server); SERVER_DIR the server folder in it (/server).
#   RESTART_WAIT   the most seconds to wait for the new world (default 240).
#   SKIP_UCS=1, SKIP_CONTROL=1 leave UCS or hs-control out of step 1.
# Run it in a test window: the one-off world withdraws the content registry's boot version (every world boot does),
# which the restarted world of step 2 publishes again. Takes about 4-6 minutes.
set -u
[ -n "${SQL:-}" ] || { sed -n '2,25p' "$0"; exit 2; }
container=${HSC_CONTAINER:-hailstorm-server}
dir=${SERVER_DIR:-/server}
work=$(mktemp -d)
fail=0
pass() { echo "PASS $*"; }
failed() { echo "FAIL $*"; fail=1; }
sql() { sh -c "$SQL -N -B" 2>"$work/sql.err"; }
inc() { docker exec "$container" sh -c "$1"; }

n=$(inc "cd $dir && ./bin/world database:version 2>/dev/null" | tr -d '\r' |
	sed -n 's/.*"custom_required_expand"[^0-9]*\([0-9]*\).*/\1/p' | tail -1)
case $n in ''|*[!0-9]*) echo "FAIL cannot read custom_required_expand from world database:version (built with D5-3a?)"; exit 1 ;; esac
c0=$(echo "SELECT custom_version FROM db_version LIMIT 1;" | sql)
[ -n "$c0" ] || { echo "FAIL cannot read db_version: $(cat "$work/sql.err")"; exit 1; }
[ "$c0" -ge "$n" ] || { echo "FAIL the database is already behind (custom_version $c0 < $n): run world database:updates first"; exit 1; }
has_table=$(echo "SHOW TABLES LIKE 'hs_migrations_applied';" | sql)
pass "custom_required_expand is $n, custom_version $c0, hs_migrations_applied $( [ -n "$has_table" ] && echo present || echo 'not made yet')"

inc "cp $dir/hailstorm.json $dir/hailstorm.json.d53a-backup 2>/dev/null || echo '{}' > $dir/hailstorm.json.d53a-none"
restore() {
	inc "if [ -f $dir/hailstorm.json.d53a-backup ]; then mv $dir/hailstorm.json.d53a-backup $dir/hailstorm.json; \
		else rm -f $dir/hailstorm.json $dir/hailstorm.json.d53a-none; fi"
	if [ "$fail" != 0 ]; then
		# the database as it was: custom_version, and row N when the table is there
		{
			echo "UPDATE db_version SET custom_version = GREATEST(custom_version, $c0);"
			[ -n "$has_table" ] && echo "INSERT IGNORE INTO hs_migrations_applied (\`set\`, version, phase, state, \`release\`) VALUES ('custom', $n, 'expand', 'applied', 'restored by migration_boot_refusal.sh');"
		} | sql
	fi
	rm -rf "$work"
}
trap restore EXIT
set_migrate() { # set_migrate true|false
	inc "cd $dir && f=hailstorm.json && { [ -f \$f ] || echo '{}' > \$f; } && \
		jq '.database = ((.database // {}) + {\"migrate_at_boot\": $1})' \$f > \$f.tmp && mv \$f.tmp \$f"
}
one_off() { # one_off NAME SECONDS ARGS: runs bin/NAME once; output in $work/NAME.out, exit code in $rc
	rc=0
	inc "cd $dir && timeout $2 ./bin/$1 $3" >"$work/$1.out" 2>&1 || rc=$?
}

# 1. behind, migrate_at_boot off
set_migrate false || { failed "cannot write hailstorm.json"; exit 1; }
{
	echo "UPDATE db_version SET custom_version = $((n - 1));"
	[ -n "$has_table" ] && echo "DELETE FROM hs_migrations_applied WHERE \`set\` = 'custom' AND version = $n;"
} | sql || { failed "cannot put the database behind: $(cat "$work/sql.err")"; exit 1; }
pass "database put one expand entry behind (custom $n not applied)"

expect_refusal() { # expect_refusal NAME SECONDS ARGS
	one_off "$1" "$2" "$3"
	if [ "$rc" = 1 ] && grep -q "Database is behind: custom migration \[$n\]" "$work/$1.out"; then
		pass "$1 refused to start: $(grep -o "custom migration \[$n\][^\"]*" "$work/$1.out" | head -1)"
	else
		failed "$1 did not refuse (exit $rc); last lines:"
		tail -5 "$work/$1.out" | sed 's/^/  /'
	fi
}
expect_refusal zone 60 ""
expect_refusal world 90 ""
[ "${SKIP_UCS:-0}" = 1 ] || expect_refusal ucs 60 ""
[ "${SKIP_CONTROL:-0}" = 1 ] || expect_refusal hs-control 60 ""

# nothing migrated it
c1=$(echo "SELECT custom_version FROM db_version LIMIT 1;" | sql)
[ "$c1" = "$((n - 1))" ] && pass "no process migrated (custom_version still $c1)" || failed "custom_version moved to $c1 with migrate_at_boot off"

# 2. migrate_at_boot on: world migrates, then everything starts
set_migrate true || { failed "cannot write hailstorm.json"; exit 1; }
old_pid=$(inc "pgrep -x world")
inc "pkill -x world" && pass "world killed (pid ${old_pid:-none})" || pass "no world was running"
waited=0
while :; do
	new_pid=$(inc "pgrep -x world")
	if [ -n "$new_pid" ] && [ "$new_pid" != "$old_pid" ] &&
		inc "grep -q 'Connected to Loginserver' $dir/logs/world_$new_pid.log 2>/dev/null"; then
		break
	fi
	[ "$waited" -ge "${RESTART_WAIT:-240}" ] && { failed "no new world ready within ${RESTART_WAIT:-240} s"; exit 1; }
	sleep 5
	waited=$((waited + 5))
done
pass "world $new_pid is up (about $waited s after the kill)"
if inc "grep -q 'Custom migration \[$n\] .*\[\(already applied\|applied\)\]' $dir/logs/world_$new_pid.log"; then
	pass "world recorded custom migration $n at boot"
else
	# the boot's migrations run before world starts its file log, so the line is only on world's console (Spire's
	# launcher sends that nowhere); the hs_migrations_applied row below, with this build's id, is the proof
	echo "INFO world's log file has no 'Custom migration [$n] ... applied' line (logged before the file log starts)"
fi
row=$(echo "SELECT state, \`release\` FROM hs_migrations_applied WHERE \`set\` = 'custom' AND version = $n;" | sql)
case $row in
	applied*) pass "hs_migrations_applied row $n: $row" ;;
	*) failed "no applied hs_migrations_applied row for $n: '$row' $(cat "$work/sql.err")" ;;
esac
c2=$(echo "SELECT custom_version FROM db_version LIMIT 1;" | sql)
[ "$c2" -ge "$n" ] && pass "custom_version back at $c2" || failed "custom_version is $c2, below $n"

one_off zone 20 ""
grep -q "Database check: up to date" "$work/zone.out" && pass "a zone gets past the check" ||
	{ failed "a one-off zone did not pass the check (exit $rc)"; tail -5 "$work/zone.out" | sed 's/^/  /'; }

# 3. one runner at a time: a session holds GET_LOCK('hs_migrations') for 15 s; world database:updates waits for it,
# then runs (nothing is pending, so it changes nothing) and exits 0
{ echo "SELECT GET_LOCK('hs_migrations', 0); SELECT SLEEP(15); SELECT RELEASE_LOCK('hs_migrations');" | sql >/dev/null; } &
holder=$!
sleep 3
start=$(date +%s)
one_off world 120 "database:updates --phase expand"
took=$(( $(date +%s) - start ))
wait "$holder" 2>/dev/null
if [ "$rc" = 0 ] && grep -q "Another migration runner holds \[hs_migrations" "$work/world.out" && [ "$took" -ge 8 ]; then
	pass "world database:updates waited for the migration lock (about $took s) and exited 0"
else
	failed "world database:updates did not wait for the lock (exit $rc, $took s); last lines:"
	tail -5 "$work/world.out" | sed 's/^/  /'
fi
exit $fail
