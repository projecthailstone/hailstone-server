#!/usr/bin/env bash
# Runs w5_0_world_restart.sh's "run" against a fake docker and a fake database (no container, no DB), and checks the
# report: boot steps seen, table results, the EQ clock jump, group id reuse, and that a failed snapshot query is an
# error. Called by `w5_0_world_restart.sh self-test`; exits 1 on a failure.
#
# It copies what the real server does (review of W5-0): zones that live through the kill log no new "Time Broadcast"
# line (Zone::GetTimeSync asks only once); zones booted after the restart (here by W50_AFTER_CMD) do. The old world
# handed out three blocks of group ids (three zone connections), so the new group's id 1001 is a restarted counter
# even though it is above every group row from before the kill. merchantlist_temp is only in the runtime schema named
# by hailstorm.json.
set -u
here=$(cd "$(dirname "$0")" && pwd)
script="$here/../w5_0_world_restart.sh"
fake=$(mktemp -d)
trap 'rm -rf "$fake"' EXIT
mkdir -p "$fake/bin" "$fake/server/logs/zone" "$fake/state"
failed=0

# state: world pids, zone pids, the "phase" of the database (before/after/newgroup)
echo 100 >"$fake/state/world"
echo "200 201" >"$fake/state/zone"
echo before >"$fake/state/db"
stamp() { date -u -d "@$1" '+[%m-%d-%Y %H:%M:%S]'; }
t0=$(($(date +%s) - 600))
# zones 200 and 201 synced 600 s ago at 10:00 pm, and live through the kill without syncing again. After the
# restart W50_AFTER_CMD boots two zones: halas gets the right time (10:00 pm + the real seconds since / 3), and
# erudnext a clock 200 EQ minutes back.
echo "$(stamp $t0) [Zone] [Info] Time Broadcast Packet: EQTime [10:00 pm]" >"$fake/server/logs/zone/qeynos_version_0_inst_id_0_port_7000_200.log"
echo "$(stamp $t0) [Zone] [Info] Time Broadcast Packet: EQTime [10:00 pm]" >"$fake/server/logs/zone/qeynos2_version_0_inst_id_0_port_7001_201.log"
# the old world's log: three zone connections (one went away since), so blocks 1-3 (ids 1-3000) were handed out
for i in 1 2 3; do
	echo "$(stamp $t0) [World] [Info] New Zone Server connection from [127.0.0.1] zone_count [$i]"
done >"$fake/server/logs/world_100.log"
# the schema names: hailstorm.json has the runtime schema, eqemu_config.json does not (as on the test server)
echo '{ "database": { "runtime_schema": "peq_runtime", "logs_schema": "peq_logs" } }' >"$fake/server/hailstorm.json"
echo '{ "server": { "database": { "db": "peq" } } }' >"$fake/server/eqemu_config.json"

cat >"$fake/bin/docker" <<EOF
#!/usr/bin/env bash
# fake docker exec for w5_0_mock_run.sh
fake=$fake
EOF
cat >>"$fake/bin/docker" <<'EOF'
[ "$1" = exec ] || exit 1
shift
while [ "${1#-}" != "$1" ]; do [ "$1" = -i ] || [ "$1" = -d ] && shift && continue; shift; done
shift # the container
stamp() { date -u -d "@$1" '+[%m-%d-%Y %H:%M:%S]'; }
case "$*" in
true) exit 0 ;;
"date +%z") echo +0000 ;;
*pgrep*world*) cat "$fake/state/world" | tr ' ' '\n' | grep . ;;
*pgrep*zone*) cat "$fake/state/zone" | tr ' ' '\n' | grep . ;;
"pkill -9 -x world")
	echo >"$fake/state/world"
	# the launcher brings up world 300 a second later; it logs its boot and both zones reconnect
	(
		sleep 1
		echo 300 >"$fake/state/world"
		n=$(date +%s)
		log=$fake/server/logs/world_300.log
		{
			echo "$(stamp "$n") [World] [Info] Loading variables"
			echo "$(stamp "$n") [World] [Info] Content registry: ready in [5896] ms (segments of version 331 reused)"
			echo "$(stamp "$n") [World] [Info] Server (TCP) listener started on port [9001]"
			echo "$(stamp "$n") [World] [Info] Accepting [RoF2] client connections"
			echo "$(stamp "$n") [World] [Info] Connected to Loginserver [127.0.0.1:5998]"
			echo "$(stamp "$n") [World] [Info] New Zone Server connection from [127.0.0.1] zone_count [1]"
			echo "$(stamp "$n") [World] [Info] New Zone Server connection from [127.0.0.1] zone_count [2]"
		} >"$log"
		# the zones reconnect; being up, they do not ask for the time (no Time Broadcast line)
		echo "$(stamp "$n") [Zone] [Info] Zone Connected" >>"$fake/server/logs/zone/qeynos_version_0_inst_id_0_port_7000_200.log"
		echo after >"$fake/state/db"
	) &
	;;
*)
	# grep, cat, ls on /server: run locally with /server mapped to the fake root
	args=()
	for a in "$@"; do args+=("${a//\/server/$fake/server}"); done
	# and the output mapped back, as the container would print it
	set -o pipefail
	"${args[@]}" | sed "s#$fake/server#/server#g"
	;;
esac
EOF
chmod +x "$fake/bin/docker"

# the fake database: answers by query and phase
cat >"$fake/bin/fakedb" <<EOF
#!/usr/bin/env bash
fake=$fake
EOF
cat >>"$fake/bin/fakedb" <<'EOF'
q=${*: -1}
[ -e "$fake/state/dbfail" ] && { echo "ERROR 2013 (HY000): Lost connection to server during query" >&2; exit 1; }
phase=$(cat "$fake/state/db")
hdr=1
case " $* " in *" --skip-column-names "*) hdr=0 ;; esac
row() { printf '%s\n' "$@"; }
h() { [ "$hdr" = 1 ] && printf '%s\n' "$1"; }
case $q in
"SELECT DATABASE()") echo peq ;;
"SELECT COALESCE(MAX(group_id), 0) FROM group_id") echo 2 ;;
"SELECT DISTINCT group_id FROM group_id ORDER BY group_id")
	# the new group: id 1001, the new world's second block, which the old world had handed out too
	[ -e "$fake/state/newgroup" ] && echo 1001 ;;
*"FROM group_id g"*)
	h $'group_id\tname\tzone_id\tzone_instance'
	[ "$phase" = before ] && row $'2\tLeader\t1\t0' $'2\tMember\t2\t0' ;;
*"FROM group_id "*)
	h $'group_id\tname\tcharacter_id\tbot_id\tmerc_id'
	[ "$phase" = before ] && row $'2\tLeader\t11\t0\t0' $'2\tMember\t12\t0\t0' ;;
*"FROM guild_members"*)
	h $'char_id\tguild_id'
	row $'13\t1'
	[ "$phase" = before ] && row $'14\t1' ;;
*"FROM trader"*)
	h $'id\tchar_id'
	[ "$phase" = before ] && row $'1\t15' ;;
*'`peq_runtime`.merchantlist_temp'*)
	h $'npcid\tslot'
	row $'1001\t1' ;;
*merchantlist_temp*)
	echo "ERROR 1146 (42S02): Table 'peq.merchantlist_temp' doesn't exist" >&2
	exit 1 ;;
*"FROM eqtime"*)
	h $'minute\thour\tday\tmonth\tyear\trealtime'
	row $'0\t23\t1\t1\t3100\t1765600000' ;;
*"FROM rule_values"*)
	h $'rule_name\trule_value' ;;
*) h x ;;
esac
exit 0 # a query with no rows succeeds, as in mariadb
EOF
chmod +x "$fake/bin/fakedb"

# W50_AFTER_CMD: the new group, and two zones booted after the restart, each logging the time world gave it
cat >"$fake/bin/aftercmd" <<EOF
#!/usr/bin/env bash
fake=$fake
t0=$t0
EOF
cat >>"$fake/bin/aftercmd" <<'EOF'
touch "$fake/state/newgroup"
fmt() {
	local m=$(((($1 % 1440) + 1440) % 1440)) hh ap=am
	hh=$((m / 60))
	[ $hh -ge 12 ] && ap=pm
	hh=$((hh % 12))
	[ $hh -eq 0 ] && hh=12
	printf '%02d:%02d %s' "$hh" $((m % 60)) "$ap"
}
n=$(date +%s)
right=$((1320 + (n - t0) / 3))
stamp=$(date -u -d "@$n" '+[%m-%d-%Y %H:%M:%S]')
echo "$stamp [Zone] [Info] Time Broadcast Packet: EQTime [$(fmt $right)]" >"$fake/server/logs/zone/halas_version_0_inst_id_0_port_7002_202.log"
echo "$stamp [Zone] [Info] Time Broadcast Packet: EQTime [$(fmt $((right - 200)))]" >"$fake/server/logs/zone/erudnext_version_0_inst_id_0_port_7003_203.log"
EOF
chmod +x "$fake/bin/aftercmd"

out="$fake/out"
report=$(PATH="$fake/bin:$PATH" MARIADB="$fake/bin/fakedb" W50_OUT="$out" W50_SETTLE=0 W50_ZONE_WAIT=10 \
	W50_AFTER_CMD="$fake/bin/aftercmd" W50_NEW_GROUP_WAIT=5 W50_CLOCK_WAIT=10 bash "$script" run 2>"$fake/err")
rc=$?

check() { if echo "$report" | grep -qF -- "$2"; then echo "PASS mock: $1"; else echo "FAIL mock: $1 (no '$2')"; failed=1; fi; }
[ $rc = 0 ] && echo "PASS mock: run exit 0" || { echo "FAIL mock: run exit $rc"; cat "$fake/err"; failed=1; }
check "new world found" "new world pid 300, started by the launcher"
check "every zone back" "| every zone reconnected (2 of 2) |"
for step in "servertalk listener" "accepting clients" "login server connected" "every zone reconnected \(2 of 2\)"; do
	if echo "$report" | grep -qE "^\| $step \| [0-9]+\.[0-9] \|$"; then echo "PASS mock: $step timed"; else
		echo "FAIL mock: $step: $(echo "$report" | grep -E "^\| $step")"; failed=1; fi
done
check "groups wiped" "| group_id | 2 | 0 | wiped |"
check "guild online partly" "| guild_online | 2 | 1 | partly lost (1 rows) |"
check "trader wiped" "| trader | 1 | 0 | wiped |"
check "merchant kept" "| merchantlist_temp | 1 | 1 | kept |"
check "registry time" "Content registry: ready in [5896] ms"
check "group id reuse" "new group id 1001 is in block 2 (ids 1001-2000, what the new world gives its zone connection number 2); the old world had handed out at least 3 blocks (ids 1-3000)"
check "counter started again" "the counter started again"
check "zone connections" "Old world's zone connections (group id blocks handed out): 3; the new world's: 2."
check "clock reference" "Reference, the last time broadcast before the kill: qeynos"
row_of() { echo "$report" | grep -E "^\| $1 "; }
if row_of halas_version_0_inst_id_0_port_7002_202.log | grep -qE '\| -?[0-2] \|$'; then
	echo "PASS mock: zone booted after the restart, clock ran on"
else
	echo "FAIL mock: halas clock: $(row_of halas)"
	failed=1
fi
if row_of erudnext_version_0_inst_id_0_port_7003_203.log | grep -qE '\| -2(0[0-2]|19[89]) \|$'; then
	echo "PASS mock: zone booted after the restart, clock went back about 200 EQ minutes"
else
	echo "FAIL mock: erudnext clock: $(row_of erudnext)"
	failed=1
fi
if echo "$report" | grep -qE '^\| qeynos'; then
	echo "FAIL mock: a surviving zone has a clock row: $(echo "$report" | grep -E '^\| qeynos')"
	failed=1
else
	echo "PASS mock: surviving zones have no clock row"
fi
[ "$(cat "$out/before/runtime_schema.txt" 2>/dev/null)" = peq_runtime ] && echo "PASS mock: runtime schema from hailstorm.json" ||
	{ echo "FAIL mock: runtime schema '$(cat "$out/before/runtime_schema.txt" 2>/dev/null)'"; failed=1; }

# a failed query is an error, not zero rows
touch "$fake/state/dbfail"
chk=$(PATH="$fake/bin:$PATH" MARIADB="$fake/bin/fakedb" bash "$script" check "$fake/chk" 2>&1)
rc=$?
if [ $rc = 1 ] && echo "$chk" | grep -q 'FAIL a snapshot query failed' && echo "$chk" | grep -q 'Lost connection'; then
	echo "PASS mock: check fails on a query error"
else
	echo "FAIL mock: check with a failing database: exit $rc, '$chk'"
	failed=1
fi
rm -f "$fake/state/dbfail"
echo '{}' >"$fake/server/hailstorm.json"
chk=$(PATH="$fake/bin:$PATH" MARIADB="$fake/bin/fakedb" bash "$script" check "$fake/chk2" 2>&1)
rc=$?
if [ $rc = 1 ] && echo "$chk" | grep -q "merchantlist_temp.tsv: ERROR 1146"; then
	echo "PASS mock: a missing merchantlist_temp is an error"
else
	echo "FAIL mock: check without the runtime schema: exit $rc, '$chk'"
	failed=1
fi
[ -s "$out/report.md" ] && echo "PASS mock: report.md written" || { echo "FAIL mock: no report.md"; failed=1; }
[ $failed = 0 ] || { echo "--- report"; echo "$report"; echo "--- stderr"; cat "$fake/err"; }
exit $failed
