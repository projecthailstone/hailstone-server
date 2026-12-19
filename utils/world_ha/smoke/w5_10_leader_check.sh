#!/usr/bin/env bash
# Step 5 slice W5-10 live check (docs/server/world-ha.md 11.1, 16; runbook-world-ha.md): `hs-node leader-check
# world`, keepalived's track script, against two real worlds in the one server container (the W5-1b harness). No
# keepalived runs here: the address move itself is D5-15's test (a second machine). This checks the answers the
# address would follow, and how fast they change.
#
#   utils/world_ha/smoke/w5_10_leader_check.sh [all|leader|kill|stop|db|wrapper]
#
# Run on the Docker host of the test server with the W5-10 build installed (hs-node and world in /server/bin, or
# NODE_BIN / WORLD_BIN pointing at them). Nobody should be playing: world restarts several times and `db` pauses the
# DB container for 3 s.
#
# Settings (environment):
#   SERVER_CONTAINER  default hailstorm-server
#   DB_CONTAINER      default hailstorm-db
#   WORLD_BIN         world as seen in the server container, run from /server (default ./bin/world)
#   NODE_BIN          hs-node as seen in the server container (default /server/bin/hs-node)
#   SQL               runs SQL from stdin against the player DB (default: the DB container's MARIADB_USER)
#   BOOT_WAIT         seconds a world may take from leading to "Server (TCP) listener started" (default 240)
#   OUT               where the worlds' output and the report go (default /tmp/w5_10)
#   Passwords are never printed.
#
# Cases (all = leader, kill, stop, db, wrapper in this order; each starts the worlds it needs; world.leader.fence is
# set true for the test, as in W5-1b, except in db; worlds started with the other setting are restarted; hailstorm.json
# is restored at exit):
#   leader   A leads, B is a standby. leader-check exits 0 naming world-a; --holder world-a 0; --holder world-b 1 (a
#            standby); --holder world-c 4; --machine no-such-machine 4; --max-age-ms 100 (a 1 s ping) 0 or 3, never
#            anything else; 20 checks in a row, each under 500 ms (keepalived checks every second).
#   kill     kill -9 A: --holder world-a is non-zero within 1 s (3: the process is gone, or 1: demoted); the plain
#            check is 0 again (naming world-b) within 3 s of the kill.
#   stop     B leads, A is a standby. kill -STOP B: the plain check turns non-zero (3, the heartbeat over 3 s old)
#            within 4.5 s, stays non-zero until A leads (about 8 s, A SIGKILLs B), then is 0 naming world-a.
#   db       fence false (as W5-1b's pause; with the fence on, A's lock session ends during the pause and A fences
#            with 75 once the DB is back: world-ha.md 12 row 5). A leads, B is a standby. docker pause the DB for 3 s:
#            the check exits 5 within 3 s of the pause; 0 again (naming world-a) within 5 s of the unpause; exactly
#            one "would fence" line and no FENCED line in A's output; A still runs and leads; B still a standby.
#   wrapper  utils/world_ha/keepalived/hs-leader-check from the host with HS_CONTROL_CONTAINER (keepalived on the
#            host): 0 while A leads; with --holder world-b in HS_LEADER_CHECK_ARGS: 1.
# At the end hailstorm.json is restored, the hand-started worlds are stopped, and world is started the usual way
# (Spire's launcher; after 30 s this script starts ./bin/world itself, as W5-1b does).
set -u
cases=${1:-all}
case $cases in all) cases="leader kill stop db wrapper" ;; leader|kill|stop|db|wrapper) ;; *) sed -n '2,40p' "$0"; exit 2 ;; esac
here=$(cd "$(dirname "$0")" && pwd)
server=${SERVER_CONTAINER:-hailstorm-server}
db=${DB_CONTAINER:-hailstorm-db}
bin=${WORLD_BIN:-./bin/world}
node_bin=${NODE_BIN:-/server/bin/hs-node}
boot_wait=${BOOT_WAIT:-240}
out=${OUT:-/tmp/w5_10}
mkdir -p "$out"
: "${SQL:=docker exec -i $db sh -c 'exec mariadb -u\"\$MARIADB_USER\" -p\"\$MARIADB_PASSWORD\" \"\$MARIADB_DATABASE\" \"\$@\"' sh}"
cfg=/server/hailstorm.json
cfg_backup=/server/hailstorm.json.w5_10_backup
failed=0
pass() { echo "PASS: $*" >&2; echo "PASS: $*" >>"$out/report.txt"; }
fail() { echo "FAIL: $*" >&2; echo "FAIL: $*" >>"$out/report.txt"; failed=1; }
note() { echo "  $*" >&2; echo "  $*" >>"$out/report.txt"; }
dx() { docker exec "$server" "$@"; }
sql() { printf '%s\n' "$1" | sh -c "$SQL -N -B" 2>/dev/null; }
ms() { date +%s%3N; }
: >"$out/report.txt"

# ---- leader-check ----
LC_LINE=
lc() { # args...: runs leader-check in the server container; sets LC_LINE, returns its exit code
	local rc
	LC_LINE=$(docker exec -w /server "$server" "$node_bin" leader-check world --server /server "$@" 2>&1)
	rc=$?
	echo "$(date +%T.%3N) [$*] -> $rc $LC_LINE" >>"$out/checks.log"
	return $rc
}
lc_code() { lc "$@"; echo $?; }
last() { tail -n1 "$out/checks.log"; } # the newest check (lc_code and wait_code run in a subshell)
wait_code() { # want (0 or "nz"), seconds, args...: prints the ms waited; 1 when it never came
	local want=$1 secs=$2 t0 end rc
	shift 2
	t0=$(ms)
	end=$((t0 + secs * 1000))
	while [ "$(ms)" -lt "$end" ]; do
		lc "$@"
		rc=$?
		if { [ "$want" = 0 ] && [ $rc = 0 ]; } || { [ "$want" = nz ] && [ $rc != 0 ]; }; then
			echo $(($(ms) - t0))
			return 0
		fi
		sleep 0.2
	done
	return 1
}

# ---- hailstorm.json: world.leader.fence (as W5-1b) ----
dx test -x "$node_bin" || { echo "no $node_bin in $server (install the W5-10 build)"; exit 2; }
dx "$node_bin" leader-check >/dev/null 2>&1
[ $? = 2 ] || { echo "$node_bin has no leader-check (exit 2 expected for no arguments): not the W5-10 build"; exit 2; }
dx test -f "$cfg" || { echo "no $cfg in $server"; exit 2; }
dx test -f "$cfg_backup" || dx cp -p "$cfg" "$cfg_backup"
fence_now=
set_fence() { # true|false; world reads it at boot, so worlds started with the other value are stopped
	[ "$fence_now" = "$1" ] && return 0
	dx sh -c "jq '.world.leader.fence = $1' '$cfg_backup' > '$cfg.tmp' && mv '$cfg.tmp' '$cfg'" ||
		{ echo "could not write $cfg"; exit 1; }
	[ -z "$fence_now" ] || kill_all_worlds
	fence_now=$1
}

# ---- worlds (the W5-1b helpers) ----
world_pids() { dx pgrep -x world | tr '\n' ' '; }
alive() {
	local st
	st=$(dx sh -c "awk '{ sub(/.*\\) /, \"\"); print \$1 }' /proc/$1/stat 2>/dev/null")
	[ -n "$st" ] && [ "$st" != Z ] && [ "$st" != X ]
}
start_world() {
	dx rm -f "/server/run/$1.fenced"
	dx sh -c "echo '### w5_10 start $1' >> /server/logs/w5_10_$1.out"
	docker exec -d -e "HS_WORLD_HOLDER_ID=$1" "$server" sh -c "cd /server && exec $bin >>logs/w5_10_$1.out 2>&1"
}
row() { sql "SELECT role, pid, epoch FROM hs_holders WHERE holder_id = '$1'"; }
wait_role() {
	local end=$(($(date +%s) + $3)) r
	while [ "$(date +%s)" -lt "$end" ]; do
		r=$(row "$1")
		if [ "$(echo "$r" | cut -f1)" = "$2" ]; then echo "$r" | cut -f2; return 0; fi
		sleep 0.1
	done
	return 1
}
cur_out() { dx sh -c "awk '/^### w5_10 start /{ n = 0; delete l; next } { l[++n] = \$0 } END { for (i = 1; i <= n; i++) print l[i] }' /server/logs/w5_10_$1.out 2>/dev/null"; }
wait_out() {
	local end=$(($(date +%s) + $3))
	while [ "$(date +%s)" -lt "$end" ]; do
		cur_out "$1" | grep -q -- "$2" && return 0
		sleep 0.25
	done
	return 1
}
out_count() { cur_out "$1" | grep -c -- "$2"; }
kill_all_worlds() {
	local p
	for p in $(world_pids); do dx kill -CONT "$p" 2>/dev/null; dx kill -9 "$p" 2>/dev/null; done
}
ours() { dx sh -c "tr '\\0' '\\n' < /proc/$1/environ 2>/dev/null" | grep -qxE "HS_WORLD_HOLDER_ID=world-[ab]"; }
kill_foreign() {
	local p
	for p in $(world_pids); do
		if alive "$p" && ! ours "$p"; then note "stopping world pid $p (not started by this test)"; dx kill -9 "$p"; fi
	done
}
fresh_leader() {
	kill_all_worlds
	start_world "$1"
	sleep 1
	kill_foreign
	local pid
	pid=$(wait_role "$1" 1 30) || { fail "$1 did not take the lock within 30 s"; return 1; }
	wait_out "$1" "Server (TCP) listener started" "$boot_wait" || { fail "$1 did not boot in $boot_wait s"; return 1; }
	echo "$pid"
}
standby() {
	start_world "$1"
	local pid
	pid=$(wait_role "$1" 2 30) || { fail "$1 did not write its standby row within 30 s"; return 1; }
	echo "$pid"
}

cleanup() {
	echo "clean-up"
	docker unpause "$db" >/dev/null 2>&1
	dx sh -c "cp -p '$cfg_backup' '$cfg' && rm -f '$cfg_backup'" && echo "  $cfg restored"
	for id in world-a world-b; do dx cat "/server/logs/w5_10_$id.out" >"$out/$id.out" 2>/dev/null; done
	kill_all_worlds
	local end=$(($(date +%s) + 30))
	while [ "$(date +%s)" -lt "$end" ] && [ -z "$(world_pids)" ]; do sleep 1; done
	if [ -z "$(world_pids)" ]; then
		echo "  nobody started world in 30 s; starting ./bin/world"
		dx sh -c 'cd /server && nohup ./bin/world >/dev/null 2>&1 &'
	fi
	echo "  report: $out/report.txt; every check: $out/checks.log; world output: $out/world-a.out, $out/world-b.out"
}
trap cleanup EXIT
dx rm -f /server/logs/w5_10_world-a.out /server/logs/w5_10_world-b.out
: >"$out/checks.log"
[ -n "$(sql "SHOW TABLES LIKE 'hs_holders'")" ] || { echo "no hs_holders table (custom migration 16)"; exit 1; }

# A leads and B waits, unless that is already so
a_leads_b_waits() {
	local a b
	if [ "$(row world-a | cut -f1)" = 1 ] && alive "$(row world-a | cut -f2)" &&
	   [ "$(row world-b | cut -f1)" = 2 ] && alive "$(row world-b | cut -f2)"; then
		return 0
	fi
	a=$(fresh_leader world-a) || return 1
	b=$(standby world-b) || return 1
	kill_foreign
	note "leader world-a pid $a, standby world-b pid $b"
}

case_leader() {
	echo "== leader: the answers while A leads and B waits"
	set_fence true
	a_leads_b_waits || return
	lc; local rc=$?
	[ $rc = 0 ] && echo "$(last)" | grep -q "leader: world-a" && pass "plain check 0: $(last)" ||
		fail "plain check $rc: $(last)"
	[ "$(lc_code --holder world-a)" = 0 ] && pass "--holder world-a: 0" || fail "--holder world-a: $(last)"
	[ "$(lc_code --holder world-b)" = 1 ] && pass "--holder world-b (standby): 1" || fail "--holder world-b: $(last)"
	[ "$(lc_code --holder world-c)" = 4 ] && pass "--holder world-c: 4" || fail "--holder world-c: $(last)"
	[ "$(lc_code --machine no-such-machine)" = 4 ] && pass "--machine no-such-machine: 4" || fail "--machine: $(last)"
	local codes="" i c
	for i in 1 2 3 4 5 6 7 8 9 10; do c=$(lc_code --max-age-ms 100); codes="$codes $c"; sleep 0.13; done
	echo "$codes" | grep -qvE '^( [03])+$' && fail "--max-age-ms 100 gave codes other than 0 and 3:$codes" ||
		pass "--max-age-ms 100 (shorter than the 1 s ping):$codes"
	local worst=0 t0 t
	for i in $(seq 20); do
		t0=$(ms); lc >/dev/null; t=$(($(ms) - t0))
		[ $t -gt $worst ] && worst=$t
	done
	[ $worst -lt 500 ] && pass "20 checks, the slowest $worst ms (docker exec included)" ||
		fail "the slowest of 20 checks took $worst ms (want under 500)"
}

case_kill() {
	echo "== kill: kill -9 of the leader"
	set_fence true
	a_leads_b_waits || return
	local a t0 w
	a=$(row world-a | cut -f2)
	t0=$(ms)
	dx kill -9 "$a"
	if w=$(wait_code nz 5 --holder world-a); then
		[ "$w" -le 1000 ] && pass "--holder world-a non-zero $w ms after the kill: $(last)" ||
			fail "--holder world-a non-zero only $w ms after the kill (want 1000 at most)"
	else
		fail "--holder world-a still 0 five seconds after kill -9"
	fi
	if wait_code 0 10 >/dev/null; then
		local took=$(($(ms) - t0))
		echo "$(last)" | grep -q "leader: world-b" || fail "the check passes again, but not for world-b: $(last)"
		[ $took -le 3000 ] && pass "plain check 0 again $took ms after the kill: $(last)" ||
			fail "plain check 0 again only $took ms after the kill (want 3000 at most)"
	else
		fail "plain check not 0 within 10 s of the kill: $(last)"
	fi
}

case_stop() {
	echo "== stop: kill -STOP of the leader"
	set_fence true
	local a b t0 w took
	if [ "$(row world-b | cut -f1)" != 1 ] || ! alive "$(row world-b | cut -f2)"; then
		b=$(fresh_leader world-b) || return
	else
		b=$(row world-b | cut -f2)
	fi
	if [ "$(row world-a | cut -f1)" != 2 ] || ! alive "$(row world-a | cut -f2)"; then
		a=$(standby world-a) || return
	fi
	kill_foreign
	[ "$(lc_code)" = 0 ] || { fail "plain check not 0 before the STOP: $(last)"; return; }
	t0=$(ms)
	dx kill -STOP "$b"
	if w=$(wait_code nz 10); then
		[ "$w" -le 4500 ] && pass "plain check non-zero $w ms after the STOP: $(last)" ||
			fail "plain check non-zero only $w ms after the STOP (want 4500 at most)"
	else
		fail "plain check still 0 ten seconds after the STOP"
	fi
	if wait_code 0 20 >/dev/null; then
		took=$(($(ms) - t0))
		echo "$(last)" | grep -q "leader: world-a" && pass "plain check 0 again $took ms after the STOP: $(last)" ||
			fail "plain check 0 again after $took ms, but not for world-a: $(last)"
		[ "$(row world-a | cut -f1)" = 1 ] || fail "world-a's row is not role 1: $(row world-a)"
	else
		fail "plain check not 0 within 20 s of the STOP: $(last)"
	fi
	dx kill -CONT "$b" 2>/dev/null
}

case_db() {
	echo "== db: fence false, the DB paused for 3 s, with a standby"
	set_fence false
	a_leads_b_waits || return
	local a b t0 w n
	a=$(row world-a | cut -f2)
	b=$(row world-b | cut -f2)
	[ "$(lc_code)" = 0 ] || { fail "plain check not 0 before the pause: $(last)"; return; }
	t0=$(ms)
	docker pause "$db" >/dev/null || { fail "docker pause $db"; return; }
	lc; local rc=$?
	w=$(($(ms) - t0))
	[ $rc = 5 ] && [ $w -le 3000 ] && pass "check with the DB paused: 5 after $w ms ($(last))" ||
		fail "check with the DB paused: $rc after $w ms (want 5 within 3000 ms): $(last)"
	local left=$((3000 - ($(ms) - t0)))
	[ $left -gt 0 ] && sleep "$(printf '%d.%03d' $((left / 1000)) $((left % 1000)))"
	docker unpause "$db" >/dev/null
	if w=$(wait_code 0 5); then
		echo "$(last)" | grep -q "leader: world-a" && pass "plain check 0 again $w ms after the unpause: $(last)" ||
			fail "plain check 0 again after the unpause, but not for world-a: $(last)"
	else
		fail "not 0 within 5 s of the unpause: $(last)"
	fi
	sleep 2 # A's "would fence" line comes with its first ping after the unpause
	n=$(out_count world-a 'would fence (exit 75)')
	[ "$n" = 1 ] && pass "exactly one \"would fence\" line in world-a" || fail "$n \"would fence\" lines in world-a (want 1)"
	[ "$(out_count world-a 'FENCED')" = 0 ] && pass "no FENCED line" || fail "world-a logged FENCED with the fence off"
	alive "$a" && [ "$(row world-a | cut -f1)" = 1 ] &&
		pass "world-a still runs and leads (lock taken again: $(out_count world-a 'took the leader lock again') time(s))" ||
		fail "world-a: $(row world-a)"
	alive "$b" && [ "$(row world-b | cut -f1)" = 2 ] && pass "world-b still a standby" || fail "world-b: $(row world-b)"
}

case_wrapper() {
	echo "== wrapper: hs-leader-check from the host (keepalived on the host, docker exec)"
	set_fence true
	a_leads_b_waits || return
	local env="$out/leader-check.env" line rc
	printf 'HS_CONTROL_CONTAINER=%s\nHS_NODE_BIN=%s\nHS_SERVER_DIR=/server\n' "$server" "$node_bin" >"$env"
	line=$(HS_LEADER_CHECK_ENV=$env "$here/../keepalived/hs-leader-check" 2>&1); rc=$?
	[ $rc = 0 ] && pass "hs-leader-check: 0 ($line)" || fail "hs-leader-check: $rc ($line)"
	printf 'HS_LEADER_CHECK_ARGS=--holder world-b\n' >>"$env"
	line=$(HS_LEADER_CHECK_ENV=$env "$here/../keepalived/hs-leader-check" 2>&1); rc=$?
	[ $rc = 1 ] && pass "hs-leader-check --holder world-b: 1 ($line)" || fail "hs-leader-check --holder world-b: $rc ($line)"
}

for c in $cases; do "case_$c"; done
grep -q '^FAIL' "$out/report.txt" && failed=1
[ $failed = 0 ] && echo "ALL PASSED" || echo "SOME CHECKS FAILED"
exit $failed
