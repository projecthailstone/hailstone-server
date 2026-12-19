#!/usr/bin/env bash
# D5-4a's live test (hot-patch-ops.md 15, D5-4a "Live"), in a scratch container beside the test server. The test
# server's own process tree is not touched (D5-4b switches it in wave 13). Run by the integrator on the host, from the
# eqemu checkout's layout (hailstorm-server/{eqemu,test-server}).
#
#   live-d5-4a.sh up <worktree>   a scratch stack: network hs-d54a-net, MariaDB hs-d54a-db holding a copy of the test
#                                 DB (dumped read-only from hailstorm-db), and hs-d54a, whose main process is hs-node
#                                 (from <worktree>'s build) running world, a zone (watchdog on) and hs-control (its
#                                 3011 listener on loopback); nothing is published on the host
#   live-d5-4a.sh ps              the process table (hs-node status) and GET processes through hsctl
#   live-d5-4a.sh watchdog        kill -STOP the zone (its feeder thread stops too): hs-node aborts it ~3 s later
#                                 (SIGABRT, then SIGKILL 5 s later), reports a counted hang, and restarts it
#   live-d5-4a.sh reexec          re-exec hs-node into a copy of its binary: its pid and every child's pid unchanged;
#                                 then kill -9 the zone: the new image reads its exit and restarts it
#   live-d5-4a.sh crashloop       a process that exits 3 at once stops after 3 abnormal exits (state failed)
#   live-d5-4a.sh fenced          a process that exits 75 every second is restarted again and again, never counted
#                                 (crasher and fencer are hailstorm.json entries without autostart: the link no longer
#                                 takes a command line, only a release's binary)
#   live-d5-4a.sh api             hsctl proc stop / start / restart of the zone, and their audit rows; a stop of
#                                 hs-control through its own API refused (409 self); hsctl proc restart hs-control
#                                 answered 202 and hs-control back with a new pid; hs-node's local stop / start CLI
#   live-d5-4a.sh all             ps, watchdog, reexec, crashloop, fenced, api, ps
#   live-d5-4a.sh logs            hs-node's log and the zone's output
#   live-d5-4a.sh down            removes the scratch containers, network and folder
#
# Secrets: the scratch DB's passwords, the world key and the API token are random, made here, kept in files of mode
# 0600 under the scratch folder ($SCRATCH, default ../scratch-d5-4a beside test-server) and never printed.
# H5-6 reuses this stack (with its own entries) for its live test.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd -P)
eqemu=$(cd "$here/../.." && pwd -P)
case "$eqemu" in */.worktrees/*) eqemu=${eqemu%%/.worktrees/*} ;; esac
top=$(cd "$eqemu/.." && pwd -P)
test_runtime=$top/test-server/runtime
SCRATCH=${SCRATCH:-$top/scratch-d5-4a}
NET=hs-d54a-net
DB=hs-d54a-db
C=hs-d54a
TEST_DB=${TEST_DB:-hailstorm-db}
IMAGE=${IMAGE:-hailstorm-server:24.04}

die() { echo "live-d5-4a: $*" >&2; exit 1; }
say() { echo "== $*"; }
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; failures=$((failures + 1)); }
failures=0

need() { command -v "$1" >/dev/null || die "needs $1"; }
need jq
need docker

# head closes the pipe after 32 characters, so tr ends on SIGPIPE: with pipefail that must not count as a failure
secret() { local s; s=$(LC_ALL=C tr -dc 'A-Za-z0-9' < /dev/urandom 2>/dev/null | head -c 32 || true); printf '%s' "$s"; }

node_status() { docker exec "$C" /server/bin/hs-node status; }
proc_field() { node_status | jq -r --arg n "$1" --arg f "$2" '.processes[] | select(.spec.name == $n) | .[$f]'; }
hsctl() { docker exec -e HSCTL_TOKEN="$(cat "$SCRATCH/.token")" -w /server "$C" /server/bin/hsctl "$@"; }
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
node_log() { docker logs "$C" 2>&1; } # hs-node logs to its stdout (the container's log), not to a file

cmd=${1:-}; shift || true
case "$cmd" in
	up)
		wt=${1:?worktree name (under eqemu/.worktrees)}
		bin=/src/.worktrees/$wt/build/bin
		[ -x "$eqemu/.worktrees/$wt/build/bin/hs-node" ] || die "build $wt first (hst-build-wt $wt all): no build/bin/hs-node"
		docker inspect "$C" >/dev/null 2>&1 && die "$C exists: live-d5-4a.sh down first"
		mkdir -p "$SCRATCH" && chmod 700 "$SCRATCH"
		rt=$SCRATCH/runtime
		mkdir -p "$rt"/{logs,shared,maps,quests,plugins,lua_modules,state,hs-control}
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
			| .server.world.telnet.enabled = "false"
			| .server.zones.ports = {"low": "7000", "high": "7049"}
			| .server.ucs.host = "127.0.0.1"
			| del(.spire) | del(."web-admin")' "$test_runtime/eqemu_config.json" > "$rt/eqemu_config.json"
		chmod 600 "$rt/eqemu_config.json"
		jq '
			.control = {"listen": "127.0.0.1", "port": 3010, "host_port": 3011, "host_listen": "127.0.0.1"}
			| .node = {
				"id": "scratch-d54a", "machine": "scratch", "control": ["127.0.0.1:3011"], "ports": "7050-7099",
				"block": 25, "spare_blocks": 1, "hang_kill_ms": 3000, "crash_limit": 3, "crash_window_s": 300,
				"log_days": 14,
				"processes": [
					{"name": "world", "bin": "bin/world", "ready_tcp": "127.0.0.1:9001"},
					{"name": "zone-1", "bin": "bin/zone", "after": ["world"], "watchdog": true},
					{"name": "hs-control", "bin": "bin/hs-control", "ready_tcp": "127.0.0.1:3010"},
					{"name": "crasher", "bin": "/bin/sh", "args": ["-c", "exit 3"], "autostart": false},
					{"name": "fencer", "bin": "/bin/sh", "args": ["-c", "sleep 1; exit 75"], "autostart": false}
				]}' "$test_runtime/hailstorm.json" > "$rt/hailstorm.json"
		cp -r "$test_runtime/assets" "$rt/assets"
		ln -sfn "$bin" "$rt/bin"

		say "starting $C (main process: hs-node)"
		docker run -d --name "$C" --network "$NET" --init --ulimit core=-1 \
			-v "$eqemu:/src:ro" -v "$rt:/server" -w /server \
			"$IMAGE" /server/bin/hs-node >/dev/null
		wait_for 120 "world, zone-1 and hs-control running" sh -c "
			s=\$(docker exec $C /server/bin/hs-node status) &&
			[ \"\$(echo \"\$s\" | jq '[.processes[] | select(.state == \"running\")] | length')\" = 3 ]"
		wait_for 60 "hs-control's API" docker exec "$C" bash -c 'exec 3<>/dev/tcp/127.0.0.1/3010'
		owner=$(docker exec "$DB" sh -c 'mariadb -N -uroot -p"$(cat /run/s/.db-root)" '"$(echo "$dbs" | cut -d' ' -f1)"' -e "SELECT name FROM hs_admin_accounts WHERE role=\"owner\" AND disabled=0 ORDER BY id LIMIT 1"')
		[ -n "$owner" ] || die "no owner in the copied hs_admin_accounts"
		docker exec -w /server "$C" /server/bin/hs-control admin:token "$owner" --name d5-4a-live --expires 1d 2>/dev/null \
			| sed -n 's/^Token: //p' > "$SCRATCH/.token"
		chmod 600 "$SCRATCH/.token"
		[ -s "$SCRATCH/.token" ] || die "no API token made (hs-control admin:token)"
		wait_for 30 "the node link (GET processes shows the node)" sh -c \
			"docker exec -e HSCTL_TOKEN=\"\$(cat $SCRATCH/.token)\" -w /server $C /server/bin/hsctl --json proc ls | jq -e '.nodes[0].connected'"
		say "up: $(node_status | jq -r '[.processes[] | "\(.spec.name)=\(.state)"] | join(" ")')"
		;;

	ps)
		node_status | jq '{node, hs_node_pid, build, processes: [.processes[] | {name: .spec.name, state, pid, restarts, ports_low, last_exit: (.last_exit | if . then {reason, status, signal_name, counted} else null end)}]}'
		hsctl proc ls
		;;

	watchdog)
		# zone-1 starts after world is ready, and its watchdog is armed by its first byte: right after `up` (as in
		# `all`) both can still be on their way
		wait_for 60 "zone-1 running" running zone-1 || die "zone-1 is not running"
		armed() { [ "$(node_status | jq -r '.processes[] | select(.spec.name=="zone-1") | .wd_armed')" = true ]; }
		wait_for 30 "zone-1's first watchdog byte" armed \
			|| die "zone-1's watchdog is not armed (no byte yet from its event loop)"
		pid=$(proc_field zone-1 pid)
		say "kill -STOP zone-1 (pid $pid)"
		t0=$(date +%s.%N)
		in_container "kill -STOP $pid"
		wait_for 20 "zone-1's exit" sh -c "[ \"\$(docker exec $C /server/bin/hs-node status | jq -r '.processes[] | select(.spec.name==\"zone-1\") | .last_exit.pid')\" = $pid ]"
		line=$(node_log | grep -F "pid [$pid] hung" | tail -1 || true)
		echo "hs-node: $line"
		exit_json=$(node_status | jq -c '.processes[] | select(.spec.name=="zone-1") | .last_exit')
		echo "proc.exit: $exit_json"
		[ "$(echo "$exit_json" | jq -r .reason)" = hang ] && pass "reason hang" || fail "reason is not hang"
		[ "$(echo "$exit_json" | jq -r .counted)" = true ] && pass "counted" || fail "not counted"
		echo "elapsed from STOP to the exit: $(awk -v a="$(date +%s.%N)" -v b="$t0" 'BEGIN { printf "%.1f", a - b }') s (abort expected at ~3 s; SIGKILL at ~8 s if the handler hangs)"
		wait_for 30 "zone-1 restarted" running zone-1 && pass "zone-1 restarted (pid $(proc_field zone-1 pid))" || fail "zone-1 not restarted"
		;;

	reexec)
		running zone-1 || die "zone-1 is not running"
		before=$(node_status | jq -c '[.processes[] | {n: .spec.name, p: .pid}]')
		node_pid=$(node_status | jq -r .hs_node_pid)
		main_pid=$(docker inspect -f '{{.State.Pid}}' "$C")
		say "re-exec hs-node (pid $node_pid) into /server/hs-node-next (a copy of the build's binary)"
		resumed=$(node_log | grep -c 'Process table resumed from' || true)
		in_container "cp /server/bin/hs-node /server/hs-node-next && /server/bin/hs-node reexec /server/hs-node-next"
		wait_for 20 "the new image's table" sh -c "[ \"\$(docker logs $C 2>&1 | grep -c 'Process table resumed from')\" -gt $resumed ]"
		sleep 2
		after=$(node_status | jq -c '[.processes[] | {n: .spec.name, p: .pid}]')
		[ "$(node_status | jq -r .hs_node_pid)" = "$node_pid" ] && pass "hs-node's pid unchanged ($node_pid)" || fail "hs-node's pid changed"
		[ "$(docker inspect -f '{{.State.Pid}}' "$C")" = "$main_pid" ] && pass "the container's main process is the same" || fail "container main process changed"
		[ "$before" = "$after" ] && pass "every child's pid unchanged: $after" || fail "children changed: $before -> $after"
		in_container "readlink /proc/$node_pid/exe"
		zpid=$(proc_field zone-1 pid)
		say "kill -9 zone-1 (pid $zpid): the new image must read its exit"
		in_container "kill -9 $zpid"
		wait_for 20 "zone-1's exit read" sh -c "[ \"\$(docker exec $C /server/bin/hs-node status | jq -r '.processes[] | select(.spec.name==\"zone-1\") | .last_exit.pid')\" = $zpid ]"
		node_status | jq -c '.processes[] | select(.spec.name=="zone-1") | .last_exit | {pid, reason, signal_name, counted}'
		wait_for 30 "zone-1 restarted" running zone-1 && pass "zone-1 restarted after the re-exec" || fail "zone-1 not restarted"
		;;

	crashloop)
		say "a process that exits 3 at once"
		hsctl proc start crasher || true
		wait_for 30 "crasher failed" sh -c "[ \"\$(docker exec $C /server/bin/hs-node status | jq -r '.processes[] | select(.spec.name==\"crasher\") | .state')\" = failed ]" \
			&& pass "stopped after the crash-loop limit: $(proc_field crasher detail)" || fail "crasher state $(proc_field crasher state)"
		[ "$(proc_field crasher restarts)" = 2 ] && pass "restarted twice (1 s, 2 s), not a third time" || fail "restarts $(proc_field crasher restarts)"
		hsctl proc ls | grep -A1 crasher || true
		;;

	fenced)
		say "a process that exits 75 after 1 s, every time"
		hsctl proc start fencer || true
		sleep 12
		r=$(proc_field fencer restarts); s=$(proc_field fencer state)
		[ "$r" -ge 4 ] && [ "$s" != failed ] && pass "restarted $r times, state $s, never counted" || fail "restarts $r, state $s"
		[ "$(node_status | jq -r '.processes[] | select(.spec.name=="fencer") | .policy.window | length')" = 0 ] \
			&& pass "crash window empty" || fail "fenced exits were counted"
		hsctl proc stop fencer
		;;

	api)
		hsctl proc stop zone-1 && [ "$(proc_field zone-1 state)" = stopped ] && pass "stop" || fail "stop"
		hsctl proc start zone-1 && wait_for 10 "zone-1 running" running zone-1 && pass "start" || fail "start"
		p1=$(proc_field zone-1 pid)
		hsctl proc restart zone-1 && wait_for 10 "zone-1 running" running zone-1 && [ "$(proc_field zone-1 pid)" != "$p1" ] \
			&& pass "restart (pid $p1 -> $(proc_field zone-1 pid))" || fail "restart"
		hsctl proc stop nosuch >/dev/null 2>&1 && fail "an unknown process was accepted" || pass "unknown process refused"
		hsctl proc start evil --release "$(printf 'a%.0s' $(seq 1 40))" --bin sh >/dev/null 2>&1 \
			&& fail "a start of a release that is not here was accepted" || pass "start of a missing release refused"

		say "hs-control through its own API"
		out=$(hsctl proc stop hs-control 2>&1) && fail "hs-control stopped itself: $out" || pass "stop of hs-control refused: $out"
		running hs-control && pass "hs-control still running" || fail "hs-control not running"
		c1=$(proc_field hs-control pid)
		hsctl proc restart hs-control && pass "restart of hs-control answered" || fail "restart of hs-control not answered"
		wait_for 30 "hs-control back with a new pid" sh -c "
			s=\$(docker exec $C /server/bin/hs-node status | jq -r '.processes[] | select(.spec.name==\"hs-control\") | \"\\(.state) \\(.pid)\"') &&
			[ \"\${s%% *}\" = running ] && [ \"\${s#* }\" != $c1 ]" && pass "hs-control restarted (pid $c1 -> $(proc_field hs-control pid))" || fail "hs-control not restarted"
		wait_for 60 "hs-control's API again" docker exec "$C" bash -c 'exec 3<>/dev/tcp/127.0.0.1/3010'
		wait_for 30 "the node link again" sh -c \
			"docker exec -e HSCTL_TOKEN=\"\$(cat $SCRATCH/.token)\" -w /server $C /server/bin/hsctl --json proc ls | jq -e '.nodes[0].connected'" \
			&& pass "API and node link back" || fail "API or node link not back"

		say "hs-node's local CLI (no hs-control needed)"
		in_container "/server/bin/hs-node stop zone-1" && [ "$(proc_field zone-1 state)" = stopped ] && pass "hs-node stop zone-1" || fail "hs-node stop zone-1"
		in_container "/server/bin/hs-node start zone-1" && wait_for 10 "zone-1 running" running zone-1 && pass "hs-node start zone-1" || fail "hs-node start zone-1"
		hsctl audit --action 'proc.*' --since 1h --limit 10
		;;

	all)
		"$0" ps; "$0" watchdog; "$0" reexec; "$0" crashloop; "$0" fenced; "$0" api; "$0" ps
		;;

	logs)
		node_log | tail -n 80; echo; in_container 'tail -n 40 /server/logs/node/zone-1.log'
		;;

	down)
		docker rm -f "$C" "$DB" >/dev/null 2>&1 || true
		docker network rm "$NET" >/dev/null 2>&1 || true
		# files written by the container's user
		[ -d "$SCRATCH" ] && docker run --rm -v "$SCRATCH:/s" "$IMAGE" sh -c 'rm -rf /s/runtime' >/dev/null 2>&1 || true
		rm -rf "$SCRATCH"
		say "scratch stack removed"
		;;

	*) sed -n '2,24p' "$0" >&2; exit 2 ;;
esac
[ "$failures" -eq 0 ] || { echo "$failures check(s) failed"; exit 1; }
