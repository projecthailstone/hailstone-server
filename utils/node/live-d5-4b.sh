#!/usr/bin/env bash
# D5-4b's live test (docs/server/hot-patch-ops.md 6.7 and section 15's D5-4b row; zone-hosts.md H5-6 "the same
# checks are re-run on the test server by D5-4b's cutover"): the test server (hailstorm-server on the test host) cut over to
# hs-node, each process killed in turn, a world exit 75, the crash-loop stop, the drain timing, the way back to
# Spire's launcher and the cutover again. Run by the integrator on the host, in this order:
#
#   live-d5-4b.sh pre          hs-cutover check and the dry run (diff, secrets redacted); today's processes
#   live-d5-4b.sh cutover      hs-cutover apply --restart (players are disconnected); waits until hs-node runs all 7
#                              entries, hs-control's API answers and both zone hosts said hello
#   live-d5-4b.sh all          ps, zones, kill, fenced, crashloop, drain, events (below)
#   live-d5-4b.sh probe HOST USER PASS CHAR
#                              a player zones through the hosts (d5_4b_zone.quest with playprobe); then the live smoke
#                              set (hailstone-client tools/live_smoke.sh) as at every merge
#   live-d5-4b.sh restart      docker compose restart server, timed: hs-node stops every child within the 150 s
#                              stop_grace_period (a zone host's stop_timeout_s is 120 s) and starts them again
#   live-d5-4b.sh back         hs-cutover back --restart: Spire's launcher runs world and its idle zones again, the
#                              four files are today's byte for byte; then the live smoke set there
#   live-d5-4b.sh cutover      again, so the server ends on hs-node; then live-d5-4b.sh ps
#
# The steps of `all`, each also alone:
#   ps         hs-node's table: 7 entries running; exactly one socket on UDP 9000; no spire-launcher and no legacy
#              zone process; every spire process is in the spire entry's process group (its forked child included);
#              Spire's UI answers on 127.0.0.1:3004 and hs-control on 127.0.0.1:3005; world's console lists hosts 1
#              and 2; GET processes shows both host links with node_ready ok
#   zones      world boots ZONES (static) into the hosts; each zone's port is in a host's block of 7000-7099
#   kill       kill -9 each of KILL_LIST in turn (default: login world ucs hs-control spire zonehost-1 zonehost-2): it
#              comes back with a new pid within 60 s and no other entry's pid changes; after world, both hosts are
#              back in world's list; after a host, its links are back and the zones boot again on demand; after
#              spire, no process of the old spire's group is left (hs-node SIGKILLs what an entry leaves in its group)
#              and every spire process is in the new one's group
#   fenced     world exits 75: its lock connection (IS_USED_LOCK('hs_world_leader')) is killed in the DB, world finds
#              the lock lost at its next ping and fences (world.leader.fence true); hs-node restarts it after 1 s
#              without counting it (reason fenced, crash window unchanged); hs_process_events has the exit 75
#   crashloop  ucs killed until hs-node stops it: the 3rd abnormal exit within 300 s (counting `kill`'s) leaves it
#              failed, not restarted, with a give_up row; `hs-node start ucs` (the local CLI) brings it back
#   drain      DRAIN_ZONES (default 20) static zones booted on zonehost-2, fewer past its max_zones (MAX_ZONES 20) (host 1 drained meanwhile), taken from
#              DRAIN_LIST minus every zone already running on a host (ZONES, booted by `zones` and `kill`, stay where
#              they are); then `hsctl proc stop zonehost-2` timed: host.shutdown, every zone saves, exit 0. Prints
#              "DRAIN: N zones in S s" with N the zones zonehost-2 had when it was stopped (the measurement D5-4a left
#              for H5-6's hosts; stop_timeout_s and stop_grace_period follow from it); zonehost-2 started again
#   events     the hs_process_events rows of this run
#
# Environment: C (default hailstorm-server), DB_CONTAINER (hailstorm-db), TS (the test-server folder beside eqemu),
# HSCTL_URL (default http://<the container's address>:3010), OWNER (the owner account the API token is made for;
# default the first owner), ZONES (default "qeynos2 qeynos freporte"), PLAYPROBE (default playprobe on PATH, with
# EQ_GAME_DIR set as for live_smoke.sh). Secrets: the API token is made with `hs-control admin:token` (1 day) and kept
# in a mode-0600 file under $SCRATCH (default ../scratch-d5-4b beside test-server); no password is printed.
set -uo pipefail

here=$(cd "$(dirname "$0")" && pwd -P)
eqemu=$(cd "$here/../.." && pwd -P)
case "$eqemu" in */.worktrees/*) eqemu=${eqemu%%/.worktrees/*} ;; esac
top=$(cd "$eqemu/.." && pwd -P)
TS=${TS:-$top/test-server}
SCRATCH=${SCRATCH:-$top/scratch-d5-4b}
C=${C:-hailstorm-server}
DB_CONTAINER=${DB_CONTAINER:-hailstorm-db}
ZONES=${ZONES:-"qeynos2 qeynos freporte"}
KILL_LIST=${KILL_LIST:-"login world ucs hs-control spire zonehost-1 zonehost-2"}
DRAIN_ZONES=${DRAIN_ZONES:-20}
MAX_ZONES=${MAX_ZONES:-20}
DRAIN_LIST=${DRAIN_LIST:-"qrg qeytoqrg highkeep freportn freportw ecommons nro sro oasis innothule gfaydark lfaydark crushbone butcher steamfont akanon felwithea felwitheb kaladima kaladimb rivervale misty erudnext paineel halas everfrost neriaka neriakb"}
ENTRIES="login world ucs hs-control zonehost-1 zonehost-2 spire"
cutover=$here/cutover/hs-cutover
console_py=$here/../hosts/smoke/world_console.py

failures=0
say() { echo "== $*"; }
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; failures=$((failures + 1)); }
die() { echo "live-d5-4b: $*" >&2; exit 1; }
command -v jq >/dev/null || die "needs jq"

in_c() { docker exec "$C" sh -c "$1"; }
node_status() { docker exec "$C" /server/bin/hs-node status 2>/dev/null; }
proc_field() { node_status | jq -r --arg n "$1" --arg f "$2" '.processes[] | select(.spec.name == $n) | .[$f]'; }
pids() { node_status | jq -c '[.processes[] | {key: .spec.name, value: .pid}] | from_entries'; }
running() { [ "$(proc_field "$1" state)" = running ] && [ "$(proc_field "$1" pid)" != 0 ]; }
all_running() { for n in $ENTRIES; do running "$n" || return 1; done; }
wait_for() { # seconds, what, command...
	local secs=$1 what=$2; shift 2
	for _ in $(seq 1 "$secs"); do
		if "$@" >/dev/null 2>&1; then return 0; fi
		sleep 1
	done
	echo "timed out waiting for $what" >&2
	return 1
}
wconsole() { docker exec -i "$C" python3 - "$1" --port 9000 --wait "${2:-2}" < "$console_py"; }
dbq() { # the game DB as its own user (the same user as world's, so it may KILL world's connections)
	docker exec "$DB_CONTAINER" sh -c 'mariadb -N -u"$MARIADB_USER" -p"$MARIADB_PASSWORD" "$MARIADB_DATABASE" -e "$1"' sh "$1"
}
logs_schema() {
	local s; s=$(jq -r '.database.logs_schema // empty' "$TS/runtime/hailstorm.json")
	[ -n "$s" ] || s=$(jq -r '.server.database.db' "$TS/runtime/eqemu_config.json")
	echo "$s"
}
last_event_id() { dbq "SELECT IFNULL(MAX(id), 0) FROM \`$(logs_schema)\`.hs_process_events"; }
events_since() {
	dbq "SELECT id, kind, process, pid, IFNULL(exit_code, 'NULL'), \`signal\`, IFNULL(zone, '') FROM \`$(logs_schema)\`.hs_process_events WHERE id > $1 ORDER BY id"
}

token() {
	mkdir -p "$SCRATCH" && chmod 700 "$SCRATCH"
	if [ ! -s "$SCRATCH/.token" ]; then
		local owner=${OWNER:-}
		[ -n "$owner" ] || owner=$(dbq "SELECT name FROM hs_admin_accounts WHERE role='owner' AND disabled=0 ORDER BY id LIMIT 1" 2>/dev/null)
		[ -n "$owner" ] || die "no owner account found: set OWNER"
		(umask 077; docker exec -w /server "$C" /server/bin/hs-control admin:token "$owner" --name d5-4b-live --expires 1d 2>/dev/null \
			| sed -n 's/^Token: //p' > "$SCRATCH/.token")
		[ -s "$SCRATCH/.token" ] || die "no API token made (hs-control admin:token)"
	fi
}
hsctl_url() { [ -n "${HSCTL_URL:-}" ] && echo "$HSCTL_URL" || echo "http://$(docker exec "$C" hostname -i | awk '{print $1}'):3010"; }
hsctl() { docker exec -e HSCTL_TOKEN="$(cat "$SCRATCH/.token")" -e HSCTL_URL="$(hsctl_url)" -w /server "$C" /server/bin/hsctl "$@"; }
procs_json() { hsctl --json proc ls; }
host_up() { # host N: its hs-control link is up on the running pid and hs-node took its proc.ready
	local n=$1 pid; pid=$(proc_field "zonehost-$n" pid)
	[ "$pid" != 0 ] && [ "$pid" != null ] || return 1
	procs_json | jq -e --arg h "$n" --argjson p "$pid" '.hosts[] | select(.host == $h and .connected == true and .pid == $p and .node_ready == "ok")' >/dev/null \
		&& [ "$(node_status | jq -r --arg n "zonehost-$n" '.processes[] | select(.spec.name == $n) | .host_ready')" = true ]
}
in_world() { wconsole zonehosts | grep -q "Host $1 ::"; } # world's host list ("Host N :: ...") names it
world_hosts_up() { local o; o=$(wconsole zonehosts 2>/dev/null) && grep -q 'Host 1 ::' <<< "$o" && grep -q 'Host 2 ::' <<< "$o"; }
host_zone_count() { procs_json | jq -r '[.hosts[].zones | length] | add // 0'; }
udp9000() { in_c "cat /proc/net/udp /proc/net/udp6 2>/dev/null | awk '\$2 ~ /:2328\$/' | wc -l"; }
http_code() { curl -s -o /dev/null -m 5 -w '%{http_code}' "$1" 2>/dev/null; }
# spire processes (comm spire) whose process group is not the spire entry's pid: an orphan of an earlier spire
spire_strays() {
	local g; g=$(proc_field spire pid)
	in_c "ps -eo pid=,pgid=,comm= | awk -v g=$g '\$3 == \"spire\" && \$2 != g { print \$1 \"(pgid \" \$2 \")\" }'" | tr '\n' ' ' | sed 's/ *$//'
}

up() {
	wait_for 240 "every entry running" all_running || return 1
	wait_for 60 "hs-control's API" docker exec "$C" bash -c "exec 3<>/dev/tcp/$(docker exec "$C" hostname -i | awk '{print $1}')/3010" || return 1
	token
	wait_for 90 "zonehost-1 and zonehost-2 said hello to hs-control" sh -c "\"$0\" _hostup 1 && \"$0\" _hostup 2"
}

do_ps() {
	node_status | jq '{node, hs_node_pid, processes: [.processes[] | {name: .spec.name, state, pid, restarts, ports_low, host_ready, last_exit: (.last_exit | if . then {reason, status, signal_name, counted} else null end)}]}'
	for n in $ENTRIES; do running "$n" && pass "$n running (pid $(proc_field "$n" pid))" || fail "$n is $(proc_field "$n" state)"; done
	local u; u=$(udp9000); [ "$u" = 1 ] && pass "exactly one socket on UDP 9000" || fail "$u sockets on UDP 9000"
	in_c "pgrep -f '[s]pire-launcher' >/dev/null" && fail "a spire-launcher runs (Spire's launcher is not off)" || pass "no spire-launcher"
	local strays; strays=$(spire_strays)
	[ -z "$strays" ] && pass "every spire process is in the spire entry's group ($(in_c "pgrep -g $(proc_field spire pid) | wc -l") processes)" \
		|| fail "spire processes outside the spire entry's group: $strays"
	local legacy; legacy=$(in_c "for p in \$(pgrep -x zone); do echo \$p; done | wc -l")
	[ "$legacy" = 0 ] && pass "no legacy zone process (comm zone; the hosts are zonehost)" || fail "$legacy legacy zone processes"
	node_status | jq -c '[.processes[] | select(.ports_low > 0) | {(.spec.name): .ports_low}] | add // {}' | sed 's/^/blocks (first port): /'
	local s; s=$(http_code http://127.0.0.1:3004/); [ "$s" != 000 ] && pass "Spire's UI answers on 127.0.0.1:3004 ($s)" || fail "Spire's UI does not answer"
	s=$(http_code http://127.0.0.1:3005/); [ "$s" != 000 ] && pass "hs-control answers on 127.0.0.1:3005 ($s)" || fail "hs-control does not answer on 3005"
	world_hosts_up && pass "world's console lists hosts 1 and 2" || fail "world's zonehosts: $(wconsole zonehosts 2>&1 | tr '\n' ' ')"
	token
	for n in 1 2; do host_up "$n" && pass "zonehost-$n: link up, node_ready ok" || fail "zonehost-$n's link to hs-control"; done
	procs_json | jq -c '.hosts[] | {host, pid, connected, node_ready, ports, resume_port, zones: [.zones[] | "\(.zone):\(.port)"]}'
}

do_zones() {
	token
	for z in $ZONES; do wconsole "zonehost boot $z static" > /dev/null || true; done
	local want; want=$(echo "$ZONES" | wc -w)
	wait_for 180 "$want zones on the hosts" sh -c "[ \"\$(\"$0\" _zones)\" -ge $want ]" \
		&& pass "$(host_zone_count) zones on the hosts (GET processes)" || fail "zones booted: $(host_zone_count) of $want"
	local bad; bad=$(procs_json | jq -r '[.hosts[].zones[] | select(.port < 7000 or .port > 7099)] | length')
	[ "$bad" = 0 ] && pass "every zone's port is in hs-node's pool 7000-7099" || fail "$bad zones outside 7000-7099"
	procs_json | jq -c '.hosts[] | {host, ports, zones: [.zones[] | "\(.zone):\(.port)"]}'
}

kill_one() {
	local name=$1 before after old new
	running "$name" || wait_for 60 "$name running" running "$name" || { fail "$name is not running before its kill"; return; }
	before=$(pids); old=$(jq -r --arg n "$name" '.[$n]' <<< "$before")
	say "kill -9 $name (pid $old)"
	in_c "kill -9 $old"
	if wait_for 60 "$name back" sh -c "[ \"\$(\"$0\" _pid $name)\" != $old ] && \"$0\" _running $name"; then
		new=$(proc_field "$name" pid)
		pass "$name restarted by hs-node ($old -> $new, reason $(node_status | jq -r --arg n "$name" '.processes[] | select(.spec.name == $n) | .last_exit.reason'))"
	else
		fail "$name not restarted"; return
	fi
	sleep 2
	after=$(pids)
	local moved; moved=$(jq -n --argjson a "$before" --argjson b "$after" --arg n "$name" '[$a | keys[] | select(. != $n and $a[.] != $b[.])] | join(" ")')
	[ "$moved" = '""' ] && pass "nothing else restarted" || fail "also restarted: $moved"
	case "$name" in
		world) wait_for 90 "both hosts back in world's list" world_hosts_up && pass "both hosts reconnected to the new world" || fail "hosts not back in world's list" ;;
		zonehost-*) local n=${name#zonehost-}
			wait_for 90 "zonehost-$n's links" sh -c "\"$0\" _hostup $n" && pass "zonehost-$n's links and proc.ready back" || fail "zonehost-$n's link not back"
			wait_for 60 "zonehost-$n in world's list" in_world "$n" || true ;;
		spire) local left; left=$(in_c "pgrep -g $old | tr '\n' ' '" || true)
			[ -z "${left// /}" ] && pass "nothing left in the old spire's group $old" || fail "left in the old spire's group $old: $left"
			wait_for 30 "Spire's UI" sh -c "[ \"\$(curl -s -o /dev/null -m 5 -w '%{http_code}' http://127.0.0.1:3004/)\" != 000 ]" \
				&& pass "Spire's UI answers again" || fail "Spire's UI does not answer after its restart"
			local strays; strays=$(spire_strays)
			[ -z "$strays" ] && pass "the UI's spire processes are all in the new spire's group $new" || fail "spire processes outside the new group: $strays" ;;
		hs-control) wait_for 60 "hs-control's API" sh -c "[ \"\$(curl -s -o /dev/null -m 5 -w '%{http_code}' http://127.0.0.1:3005/)\" != 000 ]" \
			&& pass "hs-control answers again" || fail "hs-control does not answer after its restart"
			for n in 1 2; do wait_for 60 "zonehost-$n's link on the new hs-control" sh -c "\"$0\" _hostup $n" || fail "zonehost-$n's link not back on hs-control"; done ;;
	esac
}

do_kill() {
	token
	local from; from=$(last_event_id)
	for n in ${1:-$KILL_LIST}; do kill_one "$n"; done
	local rows; rows=$(events_since "$from"); echo "$rows"
	for n in ${1:-$KILL_LIST}; do
		awk -v p="$n" '$2 == "crash" && $3 == p && $6 == 9' <<< "$rows" | grep -q . && awk -v p="$n" '$2 == "restart" && $3 == p' <<< "$rows" | grep -q . \
			&& pass "hs_process_events: $n crash (signal 9) and restart" || fail "hs_process_events rows for $n"
	done
	do_zones
}

do_fenced() {
	token
	local from conn pid ex window_before
	from=$(last_event_id)
	pid=$(proc_field world pid)
	window_before=$(node_status | jq -r '.processes[] | select(.spec.name == "world") | .policy.window | length')
	conn=$(dbq "SELECT IFNULL(IS_USED_LOCK('hs_world_leader'), 0)")
	[ -n "$conn" ] && [ "$conn" != 0 ] || { fail "nobody holds hs_world_leader"; return; }
	say "world (pid $pid) holds hs_world_leader on connection $conn: KILL CONNECTION $conn"
	dbq "KILL CONNECTION $conn" || { fail "KILL CONNECTION $conn refused (world's DB user differs from MARIADB_USER: run it as root)"; return; }
	wait_for 30 "world's exit" sh -c "[ \"\$(docker exec $C /server/bin/hs-node status | jq -r '.processes[] | select(.spec.name==\"world\") | .last_exit.pid')\" = $pid ]" \
		|| { fail "world did not exit (is world.leader.fence true?)"; return; }
	ex=$(node_status | jq -c '.processes[] | select(.spec.name == "world") | .last_exit | {pid, status, reason, counted, restart_in_ms}')
	echo "proc.exit: $ex"
	[ "$(jq -r .status <<< "$ex")" = 75 ] && [ "$(jq -r .reason <<< "$ex")" = fenced ] && pass "world exited 75 (fenced)" || fail "world's exit: $ex"
	[ "$(jq -r .counted <<< "$ex")" = false ] && pass "not counted" || fail "the exit 75 was counted"
	wait_for 30 "world back" running world && pass "world restarted ($pid -> $(proc_field world pid))" || fail "world not restarted"
	[ "$(node_status | jq -r '.processes[] | select(.spec.name == "world") | .policy.window | length')" = "$window_before" ] \
		&& pass "crash window unchanged ($window_before)" || fail "crash window changed"
	in_c "ls /server/run/*.fenced 2>/dev/null | head -3" || true
	wait_for 90 "both hosts back in world's list" world_hosts_up && pass "both hosts reconnected" || fail "hosts not back after the fence"
	sleep 2
	events_since "$from" | awk -v p="$pid" '$2 == "exit" && $3 == "world" && $4 == p && $5 == 75' | grep -q . \
		&& pass "hs_process_events: world exit 75" || fail "no exit 75 row"
}

do_crashloop() {
	local from; from=$(last_event_id)
	for i in 1 2 3; do
		[ "$(proc_field ucs state)" = failed ] && break
		wait_for 70 "ucs running" running ucs || break
		local pid; pid=$(proc_field ucs pid)
		say "kill -9 ucs (pid $pid), $i"
		in_c "kill -9 $pid"
		wait_for 20 "its exit" sh -c "[ \"\$(docker exec $C /server/bin/hs-node status | jq -r '.processes[] | select(.spec.name==\"ucs\") | .last_exit.pid')\" = $pid ]"
		sleep 0.5
	done
	node_status | jq -c '.processes[] | select(.spec.name == "ucs") | {state, detail, restarts, last: (.last_exit | {in_window, crash_loop})}'
	[ "$(proc_field ucs state)" = failed ] && pass "ucs stopped at the crash-loop limit: $(proc_field ucs detail)" || fail "ucs is $(proc_field ucs state)"
	sleep 3
	[ "$(proc_field ucs state)" = failed ] && pass "not restarted" || fail "restarted after the crash loop"
	events_since "$from" | awk '$2 == "give_up" && $3 == "ucs"' | grep -q . && pass "hs_process_events: give_up" || fail "no give_up row"
	docker exec "$C" /server/bin/hs-node start ucs && wait_for 30 "ucs running" running ucs \
		&& pass "hs-node start ucs (the local CLI) clears the stop" || fail "ucs not started by hand"
}

do_drain() {
	token
	local zones=() z n=0 running base want
	on2() { procs_json | jq -r '[.hosts[] | select(.host == "2") | .zones | length] | add // 0'; }
	# a zone already running on a host stays there when booted again: take only zones that run nowhere
	running=" $(procs_json | jq -r '[.hosts[].zones[].zone] | join(" ")') "
	# zonehost-2 ends with DRAIN_ZONES zones in all: a host takes at most MAX_ZONES (max_zones, zone-hosts.md; 20), and
	# a boot past that is refused with `full`
	base=$(on2)
	local boot=$DRAIN_ZONES; [ $((base + boot)) -le "$MAX_ZONES" ] || boot=$((MAX_ZONES - base))
	for z in $DRAIN_LIST; do
		[ "$n" -lt "$boot" ] || break
		case "$running" in *" $z "*) continue ;; esac
		zones+=("$z"); n=$((n + 1))
	done
	[ "${#zones[@]}" -ge "$boot" ] || fail "DRAIN_LIST has only ${#zones[@]} zones that run nowhere (want $boot)"
	want=$((base + ${#zones[@]}))
	say "host 1 drained; ${#zones[@]} static zones booted on zonehost-2 (it has $base already)"
	wconsole "zonehost drain 1" > /dev/null
	for z in "${zones[@]}"; do wconsole "zonehost boot $z static" 1 > /dev/null || true; done
	for _ in $(seq 1 300); do [ "$(on2)" -ge "$want" ] && break; sleep 1; done
	wconsole "zonehost undrain 1" > /dev/null
	local have; have=$(on2)
	[ "$have" -ge "$want" ] && pass "$have zones on zonehost-2 (${#zones[@]} booted for the drain)" || fail "only $have of $want zones on zonehost-2"
	local pid t0 t1; pid=$(proc_field zonehost-2 pid)
	say "hsctl proc stop zonehost-2 (pid $pid, $have zones): host.shutdown, every zone saves"
	t0=$(date +%s.%N)
	hsctl proc stop zonehost-2 || fail "the stop failed"
	t1=$(date +%s.%N)
	local secs; secs=$(awk -v a="$t0" -v b="$t1" 'BEGIN { printf "%.1f", b - a }')
	local ex; ex=$(node_status | jq -c '.processes[] | select(.spec.name == "zonehost-2") | .last_exit | {pid, reason, status, signal}')
	[ "$(jq -r .reason <<< "$ex")" = stop ] && [ "$(jq -r .status <<< "$ex")" = 0 ] && [ "$(jq -r .signal <<< "$ex")" = 0 ] \
		&& pass "zonehost-2 exited 0 by itself after host.shutdown" || fail "exit $ex"
	echo "DRAIN: $have zones in $secs s (zonehost stop_timeout_s 120; stop_grace_period 150 s)"
	awk -v s="$secs" 'BEGIN { exit !(s < 120) }' && pass "the drain fits the zone host's 120 s stop_timeout_s" || fail "the drain took $secs s, over 120 s"
	hsctl proc start zonehost-2 && wait_for 60 "zonehost-2 up" sh -c "\"$0\" _hostup 2" && pass "zonehost-2 started again" || fail "zonehost-2 not started again"
}

do_probe() {
	[ $# -eq 4 ] || die "probe HOST[:PORT] USER PASS CHAR"
	local probe=${PLAYPROBE:-playprobe} log=$SCRATCH/d5_4b_zone.log
	mkdir -p "$SCRATCH"
	say "playprobe zones through the hosts (d5_4b_zone.quest)"
	timeout 600 "$probe" "$1" "$2" "$3" --char "$4" --seconds 300 --quest "$here/d5_4b_zone.quest" > "$log" 2>&1
	local rc=$? sum; sum=$(grep -o 'QUEST SUMMARY: .*' "$log" | tail -1)
	[ "$rc" = 0 ] && pass "the player zoned through the hosts: $sum" || fail "probe rc $rc: $sum (log $log)"
	token
	procs_json | jq -c '.hosts[] | {host, zones: [.zones[] | "\(.zone):\(.port)"]}'
	local legacy; legacy=$(in_c "pgrep -x zone | wc -l"); [ "$legacy" = 0 ] && pass "no legacy zone process served it" || fail "$legacy legacy zone processes"
}

do_restart() {
	local t0 t1
	say "docker compose restart server (hs-node stops every child, then starts them)"
	t0=$(date +%s)
	(cd "$TS" && docker compose restart server) || fail "restart failed"
	t1=$(date +%s)
	[ $((t1 - t0)) -lt 150 ] && pass "stopped and started in $((t1 - t0)) s (grace 150 s)" || fail "restart took $((t1 - t0)) s"
	up && pass "every entry running again, both hosts up" || fail "not all up after the restart"
}

do_back() {
	say "the way back: hs-cutover back --restart"
	python3 -I "$cutover" back --dir "$TS" --restart || { fail "hs-cutover back"; return; }
	python3 -I "$cutover" status --dir "$TS" | grep -q '^state: before' && pass "the four files are today's again" || fail "hs-cutover status is not before"
	local saved=$TS/cutover/before
	for f in docker-compose.yml scripts/hst-setup runtime/eqemu_config.json runtime/hailstorm.json; do
		cmp -s "$TS/$f" "$saved/${f//\//__}" && pass "$f byte for byte as saved" || fail "$f differs from the saved copy"
	done
	wait_for 180 "Spire's launcher running world" in_c "pgrep -f '[s]pire-launcher' >/dev/null && pgrep -x world >/dev/null" \
		&& pass "Spire's launcher runs world again" || fail "no launcher or world"
	wait_for 180 "idle zone processes" sh -c "[ \"\$(docker exec $C sh -c 'pgrep -x zone | wc -l')\" -ge 5 ]" \
		&& pass "minZoneProcesses 5 again ($(in_c 'pgrep -x zone | wc -l') zone processes)" || fail "fewer than 5 zone processes"
	in_c "pgrep -x hs-node >/dev/null" && fail "hs-node still runs" || pass "no hs-node"
	local u; u=$(udp9000); [ "$u" = 1 ] && pass "exactly one socket on UDP 9000" || fail "$u sockets on UDP 9000"
	say "now the live smoke set on the way-back setup, then: live-d5-4b.sh cutover"
}

do_pre() {
	python3 -I "$cutover" check --dir "$TS" || fail "hs-cutover check"
	python3 -I "$cutover" diff --dir "$TS"
	in_c "ps -eo pid,ppid,args --forest | cut -c1-150"
}

do_cutover() {
	say "hs-cutover apply --restart (players are disconnected)"
	python3 -I "$cutover" apply --dir "$TS" --restart || { fail "hs-cutover apply"; return; }
	up && pass "hs-node runs every entry, hs-control answers, both hosts up" || { fail "not up after the cutover"; docker logs --tail 60 "$C"; }
}

cmd=${1:-}; shift || true
case "$cmd" in
	_hostup) token; host_up "$1" ;;
	_zones) token; host_zone_count ;;
	_pid) proc_field "$1" pid ;;
	_running) running "$1" ;;
	pre) do_pre ;;
	cutover) do_cutover ;;
	ps) do_ps ;;
	zones) do_zones ;;
	kill) do_kill "${1:-}" ;;
	fenced) do_fenced ;;
	crashloop) do_crashloop ;;
	drain) do_drain ;;
	probe) do_probe "$@" ;;
	restart) do_restart ;;
	back) do_back ;;
	events) dbq "SELECT id, at, node, process, kind, pid, exit_code, \`signal\`, zone FROM \`$(logs_schema)\`.hs_process_events ORDER BY id DESC LIMIT ${1:-60}" ;;
	all) for s in ps zones kill fenced crashloop drain; do "$0" "$s" || failures=$((failures + 1)); done; "$0" events 40 ;;
	*) sed -n '2,47p' "$0" >&2; exit 2 ;;
esac
rc=$?
[ "$failures" -eq 0 ] || { echo "$failures check(s) failed"; exit 1; }
exit $rc
