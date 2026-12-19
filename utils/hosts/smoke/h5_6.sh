#!/usr/bin/env bash
# H5-6's live test (zone-hosts.md 12, H5-6 "Tests"; step5-plan.md 3.2): zone hosts under hs-node, in a SCRATCH
# container beside the test server, with its own config. The test server, its containers and its databases are not
# touched (its cutover to hs-node is D5-4b, wave 13): the scratch DB is a read-only dump of the test DB. Spire is not
# in the scratch container, so its launcher is off there by construction. Run by the integrator on the host.
#
#   h5_6.sh up <worktree>   network hs-h56-net, MariaDB hs-h56-db with a copy of the test DB, and hs-h56 whose main
#                           process is hs-node (from <worktree>'s build) running world, zonehost-1 (a zone host on a
#                           leased block of 7050-7099, kind zonehost, watchdog on) and hs-control (3010 API, 3011
#                           listener for HsNode and ZoneHost), all on loopback, nothing published; world's telnet
#                           console on 127.0.0.1:9000 inside the container (world_console.py)
#   h5_6.sh ps              hs-node's table and GET processes (nodes and the zone hosts' links)
#   h5_6.sh zones           world boots qeynos2, qeynos and freporte into zonehost-1 (`zonehost boot Z static` on world's
#                           console); GET processes shows the host with 3 zones and node_ready ok; exactly one process
#                           binds UDP 9000; no zone process outside the host
#   h5_6.sh kill9           kill -9 zonehost-1: hs-node restarts it (counted crash, 1 s back-off), its links come back,
#                           world boots the 3 zones into it again; hs_process_events has the crash (signal 9) and the
#                           restart rows
#   h5_6.sh crashloop       kill -9 zonehost-1 until it is stopped: the 3rd abnormal exit within 300 s (kill9's counts)
#                           leaves it failed, not restarted (row give_up); then hsctl proc start brings it back
#   h5_6.sh fenced          fencer76 (a zonehost entry that exits 76 every second) is restarted again and again, never
#                           counted; its rows are exit with exit_code 76
#   h5_6.sh stop            hsctl proc stop zonehost-1 with zones running: host.shutdown over its link first (audit
#                           "host.shutdown first"), every zone stops [shutdown], the host exits 0, reason stop, no
#                           signal, not restarted; hsctl proc start again
#   h5_6.sh control         kill -9 hs-control: hs-node restarts it; world's and zonehost-1's pids unchanged; the host's
#                           link and node_ready come back on the new hs-control
#   h5_6.sh events          the scratch DB's hs_process_events rows (logs schema)
#   h5_6.sh all             ps, zones, kill9, crashloop, fenced, stop, control, events
#   h5_6.sh logs            hs-node's log, zonehost-1's and hs-control's output
#   h5_6.sh down            removes the scratch containers, network and folder
#
# Secrets: the scratch DB's passwords, the world key and the API token are random, made here, kept in files of mode
# 0600 under $SCRATCH (default ../scratch-h5-6 beside test-server) and never printed.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd -P)
eqemu=$(cd "$here/../../.." && pwd -P)
case "$eqemu" in */.worktrees/*) eqemu=${eqemu%%/.worktrees/*} ;; esac
top=$(cd "$eqemu/.." && pwd -P)
test_runtime=$top/test-server/runtime
SCRATCH=${SCRATCH:-$top/scratch-h5-6}
NET=hs-h56-net
DB=hs-h56-db
C=hs-h56
TEST_DB=${TEST_DB:-hailstorm-db}
IMAGE=${IMAGE:-hailstorm-server:24.04}
ZONES=${ZONES:-"qeynos2 qeynos freporte"}

die() { echo "h5_6: $*" >&2; exit 1; }
say() { echo "== $*"; }
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; failures=$((failures + 1)); }
failures=0

need() { command -v "$1" >/dev/null || die "needs $1"; }
need jq
need docker

secret() { local s; s=$(LC_ALL=C tr -dc 'A-Za-z0-9' < /dev/urandom 2>/dev/null | head -c 32 || true); printf '%s' "$s"; }

node_status() { docker exec "$C" /server/bin/hs-node status; }
proc_field() { node_status | jq -r --arg n "$1" --arg f "$2" '.processes[] | select(.spec.name == $n) | .[$f]'; }
hsctl() { docker exec -e HSCTL_TOKEN="$(cat "$SCRATCH/.token")" -w /server "$C" /server/bin/hsctl "$@"; }
procs_json() { hsctl --json proc ls; }
host_field() { procs_json | jq -r --arg f "$1" '.hosts[] | select(.host == "1") | .[$f]'; }
host_zones() { procs_json | jq -r '.hosts[] | select(.host == "1") | .zones | length'; }
wait_for() { # seconds, description, command...
	local secs=$1 what=$2; shift 2
	for _ in $(seq 1 "$secs"); do
		if "$@" >/dev/null 2>&1; then return 0; fi
		sleep 1
	done
	echo "timed out waiting for $what" >&2
	return 1
}
running() { [ "$(proc_field "$1" state)" = running ] && [ "$(proc_field "$1" pid)" != 0 ]; }
in_container() { docker exec "$C" sh -c "$1"; }
node_log() { docker logs "$C" 2>&1; }
wconsole() { docker exec -i "$C" python3 - "$1" --port 9000 --wait "${2:-2}" < "$here/world_console.py"; }
db() { docker exec "$DB" sh -c 'mariadb -N -uroot -p"$(cat /run/s/.db-root)" -e "$1"' sh "$1"; }
logs_schema() {
	local s; s=$(jq -r '.database.logs_schema // empty' "$test_runtime/hailstorm.json")
	[ -n "$s" ] || s=$(jq -r '.server.database.db' "$test_runtime/eqemu_config.json")
	echo "$s"
}
events_since() { # id: rows after it
	db "SELECT id, kind, process, pid, IFNULL(exit_code, 'NULL'), \`signal\`, zone FROM \`$(logs_schema)\`.hs_process_events WHERE id > $1 ORDER BY id"
}
last_event_id() { db "SELECT IFNULL(MAX(id), 0) FROM \`$(logs_schema)\`.hs_process_events"; }
host_up() { # the host's link is up on the running pid, and hs-node knows of its hello
	local pid; pid=$(proc_field zonehost-1 pid)
	[ "$pid" != 0 ] && [ "$(host_field connected)" = true ] && [ "$(host_field pid)" = "$pid" ] && [ "$(host_field node_ready)" = ok ] \
		&& [ "$(node_status | jq -r '.processes[] | select(.spec.name == "zonehost-1") | .host_ready')" = true ]
}
boot_zones() {
	for z in $ZONES; do wconsole "zonehost boot $z static" > /dev/null || true; done
	wait_for 120 "$(echo "$ZONES" | wc -w) zones on zonehost-1" sh -c "[ \"\$($0 _zones)\" -ge $(echo "$ZONES" | wc -w) ]"
}
udp9000() { in_container "cat /proc/net/udp /proc/net/udp6 2>/dev/null | awk '\$2 ~ /:2328\$/' | wc -l"; }

cmd=${1:-}; shift || true
case "$cmd" in
	_zones) host_zones ;; # for wait_for in a subshell

	up)
		wt=${1:?worktree name (under eqemu/.worktrees)}
		bin=/src/.worktrees/$wt/build/bin
		for b in hs-node zonehost world hs-control hsctl; do
			[ -e "$eqemu/.worktrees/$wt/build/bin/$b" ] || die "build $wt first (hst-build-wt $wt all): no build/bin/$b"
		done
		docker inspect "$C" >/dev/null 2>&1 && die "$C exists: h5_6.sh down first"
		mkdir -p "$SCRATCH" && chmod 700 "$SCRATCH"
		rt=$SCRATCH/runtime
		mkdir -p "$rt"/{logs,shared,maps,quests,plugins,lua_modules,addons,state,hs-control,zone_state}
		secret > "$SCRATCH/.db-root"; secret > "$SCRATCH/.db-user"; secret > "$SCRATCH/.world-key"
		chmod 600 "$SCRATCH"/.db-root "$SCRATCH"/.db-user "$SCRATCH"/.world-key

		say "network and database"
		docker network create "$NET" >/dev/null
		docker run -d --name "$DB" --network "$NET" \
			-e MARIADB_ROOT_PASSWORD_FILE=/run/s/.db-root -v "$SCRATCH/.db-root:/run/s/.db-root:ro" \
			mariadb:11.8 --max_allowed_packet=256M >/dev/null
		wait_for 90 "the scratch DB" docker exec "$DB" sh -c 'mariadb -uroot -p"$(cat /run/s/.db-root)" -e "select 1"'
		dbs=$(jq -r '.server.database.db' "$test_runtime/eqemu_config.json")
		for k in runtime_schema logs_schema; do
			s=$(jq -r ".database.$k // empty" "$test_runtime/hailstorm.json"); [ -n "$s" ] && dbs="$dbs $s"
		done
		say "copying the test DB ($dbs) read-only from $TEST_DB (a few minutes)"
		docker exec "$TEST_DB" sh -c "mariadb-dump -u\"\$MARIADB_USER\" -p\"\$MARIADB_PASSWORD\" --single-transaction --routines --databases $dbs" \
			| docker exec -i "$DB" sh -c 'mariadb -uroot -p"$(cat /run/s/.db-root)"'
		user_pw=$(cat "$SCRATCH/.db-user")
		grants=""
		for d in $dbs; do grants="$grants GRANT ALL ON \`$d\`.* TO 'scratch_game'@'%';"; done
		docker exec -i "$DB" sh -c 'mariadb -uroot -p"$(cat /run/s/.db-root)"' <<SQL
CREATE USER IF NOT EXISTS 'scratch_game'@'%' IDENTIFIED BY '$user_pw';
$grants
FLUSH PRIVILEGES;
SQL

		say "scratch runtime in $rt"
		jq --rawfile pw "$SCRATCH/.db-user" --rawfile key "$SCRATCH/.world-key" '
			.server.database.host = "'"$DB"'" | .server.database.port = "3306" | .server.database.username = "scratch_game"
			| .server.database.password = ($pw | rtrimstr("\n"))
			| .server.qsdatabase = .server.database
			| .server.world.key = ($key | rtrimstr("\n"))
			| .server.world.address = "127.0.0.1" | .server.world.localaddress = "127.0.0.1"
			| .server.world.tcp = {"ip": "127.0.0.1", "port": "9001"}
			| .server.world.telnet = {"ip": "127.0.0.1", "port": "9000", "enabled": "true"}
			| .server.zones.ports = {"low": "7000", "high": "7049"}
			| .server.ucs.host = "127.0.0.1"
			| del(.spire) | del(."web-admin")' "$test_runtime/eqemu_config.json" > "$rt/eqemu_config.json"
		chmod 600 "$rt/eqemu_config.json"
		# its own hailstorm.json: the zone host block (control link to 127.0.0.1:3011, world boots hosts first), and
		# hs-node's table; Spire is absent (its launcher is off here by construction)
		jq '
			.control = {"listen": "127.0.0.1", "port": 3010, "host_port": 3011, "host_listen": "127.0.0.1"}
			| .zone_host = ((.zone_host // {}) * {
				"defaults": {"max_zones": 20, "control": "127.0.0.1:3011"},
				"hosts": {"1": {"machine": "scratch", "address": "127.0.0.1", "local_address": "127.0.0.1"}},
				"boot_order": "hosts_first"})
			| .node = {
				"id": "scratch-h56", "machine": "scratch", "control": ["127.0.0.1:3011"], "ports": "7050-7099",
				"block": 25, "spare_blocks": 1, "hang_kill_ms": 3000, "crash_limit": 3, "crash_window_s": 300,
				"log_days": 14,
				"processes": [
					{"name": "world", "bin": "bin/world", "ready_tcp": "127.0.0.1:9001"},
					{"name": "zonehost-1", "bin": "bin/zonehost", "kind": "zonehost", "args": ["--host", "1", "--ports", "{ports}"],
					 "ports": "block", "watchdog": true, "after": ["world"], "stop_timeout_s": 120},
					{"name": "hs-control", "bin": "bin/hs-control", "ready_tcp": "127.0.0.1:3010", "after": ["world"]},
					{"name": "fencer76", "bin": "/bin/sh", "kind": "zonehost", "args": ["-c", "sleep 1; exit 76"], "autostart": false}
				]}' "$test_runtime/hailstorm.json" > "$rt/hailstorm.json"
		cp -r "$test_runtime/assets" "$rt/assets"
		# the game data the zones boot from, read-only (each folder alone: nothing else of the test runtime is seen)
		data_mounts=()
		for d in maps quests plugins lua_modules addons; do
			[ -d "$test_runtime/$d" ] && data_mounts+=(-v "$test_runtime/$d:/server/$d:ro")
		done
		ln -sfn "$bin" "$rt/bin"

		say "starting $C (main process: hs-node)"
		docker run -d --name "$C" --network "$NET" --init --ulimit core=-1 \
			-v "$eqemu:/src:ro" -v "$rt:/server" "${data_mounts[@]}" -w /server \
			"$IMAGE" /server/bin/hs-node >/dev/null
		wait_for 180 "world, zonehost-1 and hs-control running" sh -c "
			s=\$(docker exec $C /server/bin/hs-node status) &&
			[ \"\$(echo \"\$s\" | jq '[.processes[] | select(.state == \"running\")] | length')\" = 3 ]"
		wait_for 60 "hs-control's API" docker exec "$C" bash -c 'exec 3<>/dev/tcp/127.0.0.1/3010'
		owner=$(docker exec "$DB" sh -c 'mariadb -N -uroot -p"$(cat /run/s/.db-root)" '"$(echo "$dbs" | cut -d' ' -f1)"' -e "SELECT name FROM hs_admin_accounts WHERE role=\"owner\" AND disabled=0 ORDER BY id LIMIT 1"')
		[ -n "$owner" ] || die "no owner in the copied hs_admin_accounts"
		docker exec -w /server "$C" /server/bin/hs-control admin:token "$owner" --name h5-6-live --expires 1d 2>/dev/null \
			| sed -n 's/^Token: //p' > "$SCRATCH/.token"
		chmod 600 "$SCRATCH/.token"
		[ -s "$SCRATCH/.token" ] || die "no API token made (hs-control admin:token)"
		wait_for 60 "zonehost-1's link on hs-control and proc.ready on hs-node" host_up \
			|| die "zonehost-1 did not say hello to hs-control (or hs-node has no proc.ready)"
		say "up: $(node_status | jq -r '[.processes[] | "\(.spec.name)=\(.state)"] | join(" ")')"
		;;

	ps)
		node_status | jq '{node, hs_node_pid, processes: [.processes[] | {name: .spec.name, state, pid, restarts, host_ready, ports_low, last_exit: (.last_exit | if . then {reason, status, signal_name, counted, crash_loop} else null end)}]}'
		procs_json | jq '{hosts: [.hosts[] | {host, process, node, connected, pid, node_ready, ports, resume_port, zones: [.zones[] | "\(.zone)@\(.instance_id):\(.port)"], metrics_at, rss_kb, threads}],
			zonehost_entries: [.nodes[].processes[] | select(.host) | {name, state, host}]}'
		;;

	zones)
		host_up || wait_for 60 "zonehost-1 up" host_up || die "zonehost-1 is not up"
		say "world boots $ZONES into zonehost-1 (world's console)"
		wconsole "zonehosts" || true
		boot_zones && pass "zonehost-1 runs $(host_zones) zones (GET processes)" || fail "zones not booted into zonehost-1: $(host_zones)"
		procs_json | jq -c '.hosts[] | select(.host == "1") | {zones: [.zones[] | .zone], metrics_at, rss_kb}'
		[ "$(procs_json | jq -r '.nodes[].processes[] | select(.name == "zonehost-1") | .host.zones')" -ge 3 ] \
			&& pass "the zonehost-1 process entry carries its host link (zones, connected)" || fail "no host on the zonehost-1 entry"
		[ "$(host_field node_ready)" = ok ] && pass "hs-node took proc.ready for zonehost-1" || fail "node_ready $(host_field node_ready)"
		n=$(udp9000); [ "$n" = 1 ] && pass "exactly one socket on UDP 9000" || fail "$n sockets on UDP 9000"
		legacy=$(in_container "ps -eo args | grep -E '^(/server/)?bin/zone( |$)' | grep -v grep | wc -l")
		[ "$legacy" = 0 ] && pass "no zone process outside the host (no launcher)" || fail "$legacy legacy zone processes"
		;;

	kill9)
		host_up || wait_for 60 "zonehost-1 up" host_up || die "zonehost-1 is not up"
		[ "$(host_zones)" -ge 1 ] || boot_zones || true
		from=$(last_event_id)
		pid=$(proc_field zonehost-1 pid)
		say "kill -9 zonehost-1 (pid $pid, $(host_zones) zones)"
		in_container "kill -9 $pid"
		wait_for 20 "zonehost-1's exit" sh -c "[ \"\$(docker exec $C /server/bin/hs-node status | jq -r '.processes[] | select(.spec.name==\"zonehost-1\") | .last_exit.pid')\" = $pid ]"
		ex=$(node_status | jq -c '.processes[] | select(.spec.name=="zonehost-1") | .last_exit | {pid, reason, signal_name, counted, by_zone, in_window, restart_in_ms}')
		echo "proc.exit: $ex"
		[ "$(echo "$ex" | jq -r .reason)" = crash ] && [ "$(echo "$ex" | jq -r .signal_name)" = SIGKILL ] && pass "a crash by SIGKILL" || fail "exit $ex"
		[ "$(echo "$ex" | jq -r .counted)" = true ] && pass "counted ($(echo "$ex" | jq -r .in_window) in the window)" || fail "not counted"
		wait_for 30 "zonehost-1 restarted" running zonehost-1 && pass "restarted by hs-node (pid $pid -> $(proc_field zonehost-1 pid))" || fail "not restarted"
		wait_for 60 "zonehost-1's links back" host_up && pass "its hs-control link is back, proc.ready taken again" || fail "host link not back"
		boot_zones && pass "world booted the zones into the restarted host ($(host_zones))" || fail "zones not booted again"
		sleep 2
		rows=$(events_since "$from"); echo "$rows"
		echo "$rows" | awk -v p="$pid" '$2 == "crash" && $4 == p && $6 == 9' | grep -q . && pass "hs_process_events: crash, pid $pid, signal 9" || fail "no crash row"
		echo "$rows" | awk '$2 == "restart" && $3 == "zonehost-1"' | grep -q . && pass "hs_process_events: restart row" || fail "no restart row"
		;;

	crashloop)
		from=$(last_event_id)
		for i in 1 2 3; do
			[ "$(proc_field zonehost-1 state)" = failed ] && break
			wait_for 30 "zonehost-1 running" running zonehost-1 || break
			pid=$(proc_field zonehost-1 pid)
			say "kill -9 zonehost-1 (pid $pid), $i"
			in_container "kill -9 $pid"
			wait_for 20 "its exit" sh -c "[ \"\$(docker exec $C /server/bin/hs-node status | jq -r '.processes[] | select(.spec.name==\"zonehost-1\") | .last_exit.pid')\" = $pid ]"
			sleep 0.5
		done
		ex=$(node_status | jq -c '.processes[] | select(.spec.name=="zonehost-1") | {state, detail, restarts, last: (.last_exit | {in_window, crash_loop})}')
		echo "$ex"
		[ "$(proc_field zonehost-1 state)" = failed ] && pass "stopped after the crash-loop limit: $(proc_field zonehost-1 detail)" || fail "state $(proc_field zonehost-1 state)"
		[ "$(echo "$ex" | jq -r .last.in_window)" = 3 ] && pass "3 abnormal exits in the window (crash_limit 3, 300 s)" || fail "in_window $(echo "$ex" | jq -r .last.in_window)"
		sleep 3
		[ "$(proc_field zonehost-1 state)" = failed ] && pass "not restarted" || fail "restarted after the crash loop"
		events_since "$from" | awk '$2 == "give_up" && $3 == "zonehost-1"' | grep -q . && pass "hs_process_events: give_up" || fail "no give_up row"
		hsctl proc start zonehost-1 && wait_for 30 "zonehost-1 running" running zonehost-1 && pass "hsctl proc start clears the stop" || fail "not started by hand"
		wait_for 60 "zonehost-1 up" host_up && pass "host link back" || fail "host link not back"
		;;

	fenced)
		from=$(last_event_id)
		say "fencer76: a zonehost entry that exits 76 after 1 s, every time"
		hsctl proc start fencer76 || true
		sleep 12
		r=$(proc_field fencer76 restarts); s=$(proc_field fencer76 state)
		[ "$r" -ge 4 ] && [ "$s" != failed ] && pass "restarted $r times, state $s" || fail "restarts $r, state $s"
		[ "$(node_status | jq -r '.processes[] | select(.spec.name=="fencer76") | .policy.window | length')" = 0 ] \
			&& pass "crash window empty (exit 76 never counted)" || fail "exit 76 was counted"
		hsctl proc stop fencer76 || true
		sleep 1
		n=$(events_since "$from" | awk '$3 == "fencer76" && $2 == "exit" && $5 == 76' | wc -l)
		[ "$n" -ge 4 ] && pass "hs_process_events: $n exit rows with exit_code 76" || fail "$n fenced exit rows"
		;;

	stop)
		host_up || wait_for 60 "zonehost-1 up" host_up || die "zonehost-1 is not up"
		[ "$(host_zones)" -ge 1 ] || boot_zones || true
		zones=$(host_zones); pid=$(proc_field zonehost-1 pid)
		log=/server/logs/node/zonehost-1.log
		before=$(in_container "grep -c 'stop \[shutdown[],]\|Zone \[.*\] stopped (shutdown' $log || true")
		say "hsctl proc stop zonehost-1 (pid $pid, $zones zones)"
		t0=$(date +%s)
		hsctl proc stop zonehost-1 && pass "stop answered after $(( $(date +%s) - t0 )) s" || fail "stop failed"
		ex=$(node_status | jq -c '.processes[] | select(.spec.name=="zonehost-1") | {state, last: (.last_exit | {pid, reason, status, signal, counted})}')
		echo "$ex"
		[ "$(echo "$ex" | jq -r .state)" = stopped ] && pass "stopped, not restarted" || fail "state $(echo "$ex" | jq -r .state)"
		[ "$(echo "$ex" | jq -r .last.reason)" = stop ] && [ "$(echo "$ex" | jq -r .last.status)" = 0 ] && [ "$(echo "$ex" | jq -r .last.signal)" = 0 ] \
			&& pass "the host exited 0 by itself (no signal): host.shutdown, not SIGTERM" || fail "exit $ex"
		in_container "grep -q 'hs-control: host shutdown' $log" && pass "the host took host.shutdown from hs-control" || fail "no host.shutdown in the host's log"
		after=$(in_container "grep -c 'stop \[shutdown[],]\|Zone \[.*\] stopped (shutdown' $log || true")
		[ $((after - before)) -ge "$zones" ] && pass "every zone stopped [shutdown] ($((after - before)))" || fail "zone stops $((after - before)) of $zones"
		hsctl audit --action 'proc.stop' --since 1h --limit 3 | grep -q 'host.shutdown first' && pass "audited: host.shutdown first" || fail "audit row"
		hsctl proc start zonehost-1 && wait_for 60 "zonehost-1 up" host_up && pass "started again" || fail "not started again"
		;;

	control)
		host_up || wait_for 60 "zonehost-1 up" host_up || die "zonehost-1 is not up"
		w=$(proc_field world pid); z=$(proc_field zonehost-1 pid); c=$(proc_field hs-control pid)
		say "kill -9 hs-control (pid $c)"
		in_container "kill -9 $c"
		wait_for 30 "hs-control back" sh -c "[ \"\$(docker exec $C /server/bin/hs-node status | jq -r '.processes[] | select(.spec.name==\"hs-control\") | .pid')\" != $c ] && [ \"\$(docker exec $C /server/bin/hs-node status | jq -r '.processes[] | select(.spec.name==\"hs-control\") | .state')\" = running ]" \
			&& pass "hs-control restarted ($c -> $(proc_field hs-control pid))" || fail "hs-control not restarted"
		wait_for 60 "hs-control's API" docker exec "$C" bash -c 'exec 3<>/dev/tcp/127.0.0.1/3010'
		[ "$(proc_field world pid)" = "$w" ] && [ "$(proc_field zonehost-1 pid)" = "$z" ] && pass "world ($w) and zonehost-1 ($z) unchanged" || fail "a game process exited"
		wait_for 60 "zonehost-1's link on the new hs-control" host_up && pass "host link and proc.ready back on the new hs-control" || fail "host link not back"
		;;

	events)
		db "SELECT id, at, node, process, kind, pid, exit_code, \`signal\`, zone FROM \`$(logs_schema)\`.hs_process_events ORDER BY id"
		;;

	all)
		"$0" ps; "$0" zones; "$0" kill9; "$0" crashloop; "$0" fenced; "$0" stop; "$0" control; "$0" events; "$0" ps
		;;

	logs)
		node_log | tail -n 80; echo
		in_container 'tail -n 60 /server/logs/node/zonehost-1.log'; echo
		in_container 'tail -n 40 /server/logs/node/hs-control.log'
		;;

	down)
		docker rm -f "$C" "$DB" >/dev/null 2>&1 || true
		docker network rm "$NET" >/dev/null 2>&1 || true
		[ -d "$SCRATCH" ] && docker run --rm -v "$SCRATCH:/s" "$IMAGE" sh -c 'rm -rf /s/runtime' >/dev/null 2>&1 || true
		rm -rf "$SCRATCH"
		say "scratch stack removed"
		;;

	*) sed -n '2,35p' "$0" >&2; exit 2 ;;
esac
[ "$failures" -eq 0 ] || { echo "$failures check(s) failed"; exit 1; }
