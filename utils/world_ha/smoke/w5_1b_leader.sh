#!/usr/bin/env bash
# Step 5 slice W5-1b live check (docs/server/world-ha.md 3, 11.2, 16): two worlds in the one server container, a
# leader and a standby, with world.leader.fence set true for the test and put back afterwards.
#
#   utils/world_ha/smoke/w5_1b_leader.sh [all|kill|stop|cont|pause|clash]
#
# Run on the Docker host of the test server, with the W5-1b build installed in /server/bin (or WORLD_BIN pointing at
# it). Nobody should be playing: world restarts several times, and `pause` stops the DB container for 6 s.
#
# Settings (environment):
#   SERVER_CONTAINER  default hailstorm-server
#   DB_CONTAINER      default hailstorm-db
#   WORLD_BIN         the world binary as seen in the server container, run from /server (default ./bin/world)
#   SQL               runs SQL from stdin against the player DB, e.g. the default
#                     docker exec -i hailstorm-db sh -c 'exec mariadb -u"$MARIADB_USER" -p"$MARIADB_PASSWORD" "$MARIADB_DATABASE"'
#   ROOT_SQL          the same as a user allowed to SET GLOBAL general_log (default: root with the DB container's
#                     MARIADB_ROOT_PASSWORD). Only for the general-log check of `stop`; it is skipped when this fails.
#   BOOT_WAIT         seconds a world may take from leading to "Server (TCP) listener started" (default 240)
#   STOP_S            how long `stop` keeps the old leader stopped (default 65: an EQ time save, every 60 s now, and
#                     player event flushes fall due meanwhile)
#   OUT               where the worlds' output and the report go (default /tmp/w5_1b)
#   Passwords are never printed.
#
# Cases (all = kill, stop, cont, pause, clash in this order; each starts the worlds it needs):
#   kill   A leads, B is a standby. kill -9 A: B takes the lock within 2 s, world_epoch is one higher, B boots
#          (the boot time is reported), A's row is demoted (role 0).
#   stop   B leads, A is a standby. kill -STOP B for STOP_S: A leads only once B's heartbeat is older than 8 s
#          (at least 7 s after the STOP), SIGKILLs B (same machine, same start time: "killed" in A's output), and
#          after kill -CONT B is gone. With the general log on: no statement from B's DB connections after A took the
#          lock.
#   cont   A leads, B is a standby. kill -STOP A for 6 s (past the 5 s fence, before the 8 s kill), kill -CONT: A
#          exits 75 at once (run/world-a.fenced with code=75, "FENCED" in its output); B leads.
#   pause  fence false (the default): A leads, B is a standby. docker pause the DB for 6 s (both lock sessions end on
#          the client side): exactly one "would fence" line in A, A keeps running and still leads (it takes the lock
#          back), B never leads and nothing is killed (B holds back while A's heartbeat is under 8 s old).
#   clash  fence true: A leads. A second world started with A's holder id exits 1 within 30 s, saying the id is in
#          use by a running world; A's row (pid, epoch, role 1) is unchanged and A is not fenced.
# At the end hailstorm.json is restored (fence false), the hand-started worlds are stopped, and world is started the
# usual way (Spire's launcher; after 30 s this script starts ./bin/world itself, as W5-0 does).
set -u
cases=${1:-all}
case $cases in all) cases="kill stop cont pause clash" ;; kill|stop|cont|pause|clash) ;; *) sed -n '5,44p' "$0"; exit 2 ;; esac
server=${SERVER_CONTAINER:-hailstorm-server}
db=${DB_CONTAINER:-hailstorm-db}
bin=${WORLD_BIN:-./bin/world}
boot_wait=${BOOT_WAIT:-240}
stop_s=${STOP_S:-65}
out=${OUT:-/tmp/w5_1b}
mkdir -p "$out"
# the inner shell passes its arguments on ("$@", after $0 "sh"), so the -N -B appended below reach mariadb
: "${SQL:=docker exec -i $db sh -c 'exec mariadb -u\"\$MARIADB_USER\" -p\"\$MARIADB_PASSWORD\" \"\$MARIADB_DATABASE\" \"\$@\"' sh}"
: "${ROOT_SQL:=docker exec -i $db sh -c 'exec mariadb -uroot -p\"\$MARIADB_ROOT_PASSWORD\" \"\$@\"' sh}"
cfg=/server/hailstorm.json
cfg_backup=/server/hailstorm.json.w5_1b_backup
failed=0
# to stderr, so that a function whose stdout is captured (a pid) still shows them
pass() { echo "PASS: $*" >&2; echo "PASS: $*" >>"$out/report.txt"; }
fail() { echo "FAIL: $*" >&2; echo "FAIL: $*" >>"$out/report.txt"; failed=1; }
note() { echo "  $*" >&2; echo "  $*" >>"$out/report.txt"; }
dx() { docker exec "$server" "$@"; }
sql() { printf '%s\n' "$1" | sh -c "$SQL -N -B" 2>/dev/null; }
ms() { date +%s%3N; }
: >"$out/report.txt"

# ---- hailstorm.json: world.leader.fence ----
dx test -f "$cfg" || { echo "no $cfg in $server"; exit 2; }
dx test -f "$cfg_backup" || dx cp -p "$cfg" "$cfg_backup"
set_fence() { # true|false: a copy of the original with world.leader.fence set (other keys untouched)
	dx sh -c "jq '.world.leader.fence = $1' '$cfg_backup' > '$cfg.tmp' && mv '$cfg.tmp' '$cfg'" ||
		{ echo "could not write $cfg"; exit 1; }
}

# ---- worlds ----
world_pids() { dx pgrep -x world | tr '\n' ' '; }
alive() { # pid: running and not a zombie
	local st
	st=$(dx sh -c "awk '{ sub(/.*\\) /, \"\"); print \$1 }' /proc/$1/stat 2>/dev/null")
	[ -n "$st" ] && [ "$st" != Z ] && [ "$st" != X ]
}
start_world() { # holder id; output in /server/logs/w5_1b_<id>.out (and copied to $out at the end)
	dx rm -f "/server/run/$1.fenced"
	# each start opens a section of the output file; wait_out and out_count read only the newest one, so a line of an
	# earlier case (a FENCED, a kill) is not counted again
	dx sh -c "echo '### w5_1b start $1' >> /server/logs/w5_1b_$1.out"
	docker exec -d -e "HS_WORLD_HOLDER_ID=$1" "$server" sh -c "cd /server && exec $bin >>logs/w5_1b_$1.out 2>&1"
}
row() { # holder id -> "role pid epoch"
	sql "SELECT role, pid, epoch FROM hs_holders WHERE holder_id = '$1'"
}
wait_role() { # holder id, role, seconds -> 0 when the row shows the role (pid printed)
	local end=$(($(date +%s) + $3)) r
	while [ "$(date +%s)" -lt "$end" ]; do
		r=$(row "$1")
		if [ "$(echo "$r" | cut -f1)" = "$2" ]; then echo "$r" | cut -f2; return 0; fi
		sleep 0.1
	done
	return 1
}
wait_out() { # holder id, pattern, seconds
	local end=$(($(date +%s) + $3))
	while [ "$(date +%s)" -lt "$end" ]; do
		cur_out "$1" | grep -q -- "$2" && return 0
		sleep 0.25
	done
	return 1
}
# the output of the newest start of a world (all of it for clash, which is written once)
cur_out() { dx sh -c "awk '/^### w5_1b start /{ n = 0; delete l; next } { l[++n] = \$0 } END { for (i = 1; i <= n; i++) print l[i] }' /server/logs/w5_1b_$1.out 2>/dev/null"; }
out_count() { cur_out "$1" | grep -c -- "$2"; }
epoch() { sql "SELECT value FROM hs_counters WHERE name = 'world_epoch'"; }
kill_all_worlds() {
	local p
	for p in $(world_pids); do dx kill -CONT "$p" 2>/dev/null; dx kill -9 "$p" 2>/dev/null; done
}
ours() { # pid: started by this script (world-a or world-b)
	dx sh -c "tr '\\0' '\\n' < /proc/$1/environ 2>/dev/null" | grep -qxE "HS_WORLD_HOLDER_ID=world-[ab]"
}
kill_foreign() { # a world Spire's launcher started meanwhile would be a third candidate for the lock
	local p
	for p in $(world_pids); do
		if alive "$p" && ! ours "$p"; then note "stopping world pid $p (not started by this test)"; dx kill -9 "$p"; fi
	done
}
fresh_leader() { # holder id: every world stopped, this one started and booted; prints its pid
	kill_all_worlds
	start_world "$1"
	sleep 1
	kill_foreign
	local pid
	pid=$(wait_role "$1" 1 30) || { fail "$1 did not take the lock within 30 s"; return 1; }
	wait_out "$1" "Server (TCP) listener started" "$boot_wait" || { fail "$1 did not boot in $boot_wait s"; return 1; }
	echo "$pid"
}
standby() { # holder id: started and waiting; prints its pid
	start_world "$1"
	local pid
	pid=$(wait_role "$1" 2 30) || { fail "$1 did not write its standby row within 30 s"; return 1; }
	echo "$pid"
}

cleanup() {
	echo "clean-up"
	docker unpause "$db" >/dev/null 2>&1
	if [ -n "${general_log_was:-}" ]; then
		printf "SET GLOBAL general_log = %s; SET GLOBAL log_output = '%s';\n" "$general_log_was" "$log_output_was" |
			sh -c "$ROOT_SQL" >/dev/null 2>&1
	fi
	dx sh -c "cp -p '$cfg_backup' '$cfg' && rm -f '$cfg_backup'" && echo "  $cfg restored (world.leader.fence as before the test)"
	for id in world-a world-b clash; do dx cat "/server/logs/w5_1b_$id.out" >"$out/$id.out" 2>/dev/null; done
	kill_all_worlds
	local end=$(($(date +%s) + 30))
	while [ "$(date +%s)" -lt "$end" ] && [ -z "$(world_pids)" ]; do sleep 1; done
	if [ -z "$(world_pids)" ]; then
		echo "  nobody started world in 30 s; starting ./bin/world"
		dx sh -c 'cd /server && nohup ./bin/world >/dev/null 2>&1 &'
	fi
	echo "  report: $out/report.txt; world output: $out/world-a.out, $out/world-b.out, $out/clash.out"
}
trap cleanup EXIT
dx rm -f /server/logs/w5_1b_world-a.out /server/logs/w5_1b_world-b.out /server/logs/w5_1b_clash.out

[ -n "$(sql "SHOW TABLES LIKE 'hs_holders'")" ] || { echo "no hs_holders table (custom migration 16)"; exit 1; }

case_kill() {
	echo "== kill: kill -9 of the leader"
	set_fence true
	local a b e0 t0 t1 e1
	a=$(fresh_leader world-a) || return
	b=$(standby world-b) || return
	kill_foreign
	e0=$(epoch)
	note "leader world-a pid $a, standby world-b pid $b, world_epoch $e0"
	t0=$(ms)
	dx kill -9 "$a"
	if wait_role world-b 1 10 >/dev/null; then
		t1=$(ms)
		[ $((t1 - t0)) -lt 2000 ] && pass "standby led $((t1 - t0)) ms after kill -9" ||
			fail "standby led only $((t1 - t0)) ms after kill -9 (want under 2000)"
	else
		fail "standby did not lead within 10 s of kill -9"; return
	fi
	e1=$(epoch)
	[ "$e1" = $((e0 + 1)) ] && pass "world_epoch $e0 -> $e1" || fail "world_epoch $e0 -> $e1 (want $((e0 + 1)))"
	if wait_out world-b "Server (TCP) listener started" "$boot_wait"; then
		pass "new leader listening $(($(ms) - t0)) ms after the kill (lock to listener: the standby takeover boot)"
	else
		fail "new leader did not boot in $boot_wait s"
	fi
	[ "$(row world-a | cut -f1)" = 0 ] && pass "old leader's row demoted (role 0)" || fail "world-a row: $(row world-a)"
}

case_stop() {
	echo "== stop: kill -STOP of the leader for $stop_s s"
	set_fence true
	local a b t0 t1 lock_time conns gl=0
	if [ "$(row world-b | cut -f1)" != 1 ] || ! alive "$(row world-b | cut -f2)"; then
		b=$(fresh_leader world-b) || return
	else
		b=$(row world-b | cut -f2)
	fi
	a=$(standby world-a) || return
	note "leader world-b pid $b, standby world-a pid $a"

	# the general log, to show no statement of the stopped leader's connections reaches the DB after the takeover
	general_log_was=$(printf 'SELECT @@general_log;\n' | sh -c "$ROOT_SQL -N -B" 2>/dev/null)
	log_output_was=$(printf 'SELECT @@log_output;\n' | sh -c "$ROOT_SQL -N -B" 2>/dev/null)
	if [ -n "$general_log_was" ] &&
	   printf "SET GLOBAL log_output = 'TABLE'; SET GLOBAL general_log = 1;\n" | sh -c "$ROOT_SQL" >/dev/null 2>&1; then
		gl=1
		# B's DB sessions: its sockets to the DB (ss in the server container) matched to PROCESSLIST hosts by port
		conns=$(for port in $(dx ss -tnpH 2>/dev/null | grep "pid=$b," | awk '{ n = split($4, a, ":"); print a[n] }'); do
			sql "SELECT ID FROM information_schema.PROCESSLIST WHERE HOST LIKE '%:$port'"
		done | tr '\n' ',' | sed 's/,$//')
		note "world-b's DB sessions: ${conns:-none found}"
	else
		general_log_was=
		note "general log not available (ROOT_SQL): that check is skipped"
	fi

	kill_foreign
	t0=$(ms)
	dx kill -STOP "$b"
	if a=$(wait_role world-a 1 20); then
		t1=$(ms)
		lock_time=$(sql "SELECT DATE_FORMAT(NOW(3), '%Y-%m-%d %H:%i:%s.%f')")
		[ $((t1 - t0)) -ge 7000 ] && pass "standby led $((t1 - t0)) ms after the STOP (not before the 8 s heartbeat limit)" ||
			fail "standby led $((t1 - t0)) ms after the STOP: before the 8 s heartbeat limit"
	else
		fail "standby did not lead within 20 s of the STOP"; dx kill -CONT "$b"; return
	fi
	wait_out world-a "on this machine: killed" 5 && pass "new leader SIGKILLed the stopped one (same machine, 11.2)" ||
		fail "no \"on this machine: killed\" line in world-a's output"
	local left=$(( stop_s - (t1 - t0) / 1000 ))
	[ $left -gt 0 ] && sleep $left
	dx kill -CONT "$b" 2>/dev/null
	sleep 2
	if alive "$b"; then
		fail "old leader pid $b still runs after kill -CONT"
	else
		pass "old leader gone after kill -CONT ($(dx cat /server/run/world-b.fenced 2>/dev/null || echo 'killed by the new leader'))"
	fi
	if [ $gl = 1 ] && [ -n "${conns:-}" ]; then
		local late
		late=$(printf "SELECT COUNT(*) FROM mysql.general_log WHERE thread_id IN (%s) AND event_time > '%s' AND command_type = 'Query';\n" \
			"$conns" "$lock_time" | sh -c "$ROOT_SQL -N -B" 2>/dev/null)
		[ "$late" = 0 ] && pass "no statement from world-b's sessions after the new leader's lock time" ||
			fail "$late statements from world-b's sessions after the new leader took the lock"
		local saves
		saves=$(printf "SELECT COUNT(*) FROM mysql.general_log WHERE thread_id IN (%s) AND event_time > '%s' AND (argument LIKE '%%eqtime%%' OR argument LIKE '%%player_event_logs%%');\n" \
			"$conns" "$lock_time" | sh -c "$ROOT_SQL -N -B" 2>/dev/null)
		note "eqtime / player_event_logs statements from world-b after the lock time: ${saves:-?}"
	fi
}

case_cont() {
	echo "== cont: kill -STOP of the leader for 6 s, then kill -CONT: exit 75"
	set_fence true
	local a b
	a=$(fresh_leader world-a) || return
	b=$(standby world-b) || return
	note "leader world-a pid $a, standby world-b pid $b"
	kill_foreign
	dx kill -STOP "$a"
	sleep 6
	dx kill -CONT "$a"
	local end=$(($(date +%s) + 5))
	while [ "$(date +%s)" -lt "$end" ] && alive "$a"; do sleep 0.1; done
	if alive "$a"; then
		fail "world-a still runs 5 s after kill -CONT (it should have fenced)"
		return
	fi
	local marker
	marker=$(dx cat /server/run/world-a.fenced 2>/dev/null)
	echo "$marker" | grep -q "pid=$a .*code=75" && pass "world-a fenced: $marker" ||
		fail "no run/world-a.fenced with code=75 (got: ${marker:-nothing})"
	[ "$(out_count world-a 'FENCED (exit 75)')" -ge 1 ] && pass "world-a logged FENCED" || fail "no FENCED line in world-a's output"
	wait_role world-b 1 5 >/dev/null && pass "world-b leads after world-a's exit" || fail "world-b did not lead within 5 s"
}

case_pause() {
	echo "== pause: fence false, DB paused 6 s, with a standby"
	set_fence false
	local a b e0
	a=$(fresh_leader world-a) || return
	b=$(standby world-b) || return
	e0=$(epoch)
	note "leader world-a pid $a, standby world-b pid $b (fence off), world_epoch $e0"
	kill_foreign
	sleep 3
	docker pause "$db" >/dev/null || { fail "docker pause $db"; return; }
	sleep 6
	docker unpause "$db" >/dev/null
	sleep 8
	local n
	n=$(out_count world-a 'would fence (exit 75)')
	[ "$n" = 1 ] && pass "exactly one \"would fence\" line" || fail "$n \"would fence\" lines (want 1)"
	alive "$a" && pass "world-a still runs" || fail "world-a exited"
	[ "$(out_count world-a 'FENCED')" = 0 ] && pass "no FENCED line" || fail "world-a logged FENCED with the fence off"
	[ "$(row world-a | cut -f1)" = 1 ] && pass "world-a still leads (lock taken again: $(out_count world-a 'took the leader lock again') time(s))" ||
		fail "world-a row: $(row world-a)"
	[ "$(row world-b | cut -f1)" = 2 ] && [ "$(epoch)" = "$e0" ] && pass "world-b still a standby, world_epoch unchanged" ||
		fail "world-b row: $(row world-b), world_epoch $(epoch) (was $e0)"
	alive "$b" && [ "$(out_count world-b 'killing its connections')" = 0 ] && [ "$(out_count world-a 'on this machine: killed')" = 0 ] &&
		pass "nothing killed" || fail "a world or connection was killed (see the outputs)"
}

case_clash() {
	echo "== clash: a second world with the leader's holder id"
	set_fence true
	local a before after rc
	a=$(fresh_leader world-a) || return
	kill_foreign
	before=$(row world-a)
	rc=$(docker exec -e HS_WORLD_HOLDER_ID=world-a "$server" sh -c "cd /server && timeout 30 $bin >logs/w5_1b_clash.out 2>&1; echo \$?")
	[ "$rc" = 1 ] && pass "second world-a exited 1" || fail "second world-a exit code ${rc:-?} (want 1)"
	[ "$(out_count clash 'in use by a running world')" -ge 1 ] && pass "it said the holder id is in use" ||
		fail "no \"in use by a running world\" line in its output"
	after=$(row world-a)
	[ "$before" = "$after" ] && [ "$(echo "$after" | cut -f1)" = 1 ] && pass "world-a's row unchanged ($after)" ||
		fail "world-a's row changed: $before -> $after"
	sleep 2
	alive "$a" && ! dx test -f /server/run/world-a.fenced && pass "world-a still runs, not fenced" ||
		fail "world-a fenced or gone"
}

for c in $cases; do "case_$c"; done
# a fail() inside $(...) (a function whose pid is captured) sets `failed` in a subshell only: the report counts
grep -q '^FAIL' "$out/report.txt" && failed=1
[ $failed = 0 ] && echo "ALL PASSED" || echo "SOME CHECKS FAILED"
exit $failed
