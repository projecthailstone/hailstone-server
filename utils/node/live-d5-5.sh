#!/usr/bin/env bash
# Slice D5-5 live test (docs/server/hot-patch-ops.md 8.2 and 15; step5-plan.md D5-5): the planned world handover
# through hs-control (POST world/handover, hsctl world handover) on the test server under hs-node, after D5-4b's
# cutover. Run on the Docker host of the test server with the D5-5 build installed (world, hs-control, hsctl).
#
#   utils/node/live-d5-5.sh setup              add the standby world entry world-b to the test server's hailstorm.json
#                                              (node.processes; a copy of the file is kept in $SCRATCH first) when it
#                                              has none, then `docker compose restart server` (hs-node reads its table
#                                              at start only). Nothing is changed when world-b is there already
#   utils/node/live-d5-5.sh standby            both world entries run; hs_holders has one leader and one standby
#                                              (world-<host> and world-<host>-world-b), both heartbeating
#   utils/node/live-d5-5.sh handover [N]       N handovers (default 3) with no player: each exits 0, the new leader
#                                              leads in under 5 s (leader_ms), world_epoch +1, the old leader's entry
#                                              exits 0 (reason exit, not counted) and is back as a standby within
#                                              30 s, the zone hosts keep their pids, the new leader kept the content
#                                              version (R-W3: "takes over from a planned handover" in its log)
#   utils/node/live-d5-5.sh probe HOST[:PORT] USER PASS CHAR
#                                              a GM (status 255) plays in ZONE (default qeynos2): every 2 s a message
#                                              to itself through world (#emote CHAR 15 ..., world's client list routes
#                                              it, as a tell); the handover runs once the 5th is sent. PASS when: the
#                                              handover is done in under 5 s; the probe's session lives through it
#                                              (QUEST SUMMARY, every step run); every message from the 20th on arrives
#                                              (those during the gap may fail cleanly: "World server disconnected", or
#                                              arrive late from the zone's hold); the player zones to qeynos and back
#                                              afterwards (zoning through the new world); the zone hosts' pids are
#                                              unchanged. This is W5-1b's handover case too (players in zones keep
#                                              playing)
#   utils/node/live-d5-5.sh start              world-b stopped by hand (hsctl proc stop world-b): the handover starts
#                                              it (standby_started hst/world-b), waits for its row, then hands over
#   utils/node/live-d5-5.sh refuse             refusals leave the leader alone: --standby with an unknown entry;
#                                              --standby naming the leader's own entry
#   utils/node/live-d5-5.sh named              --standby naming the standby entry: that entry leads (new_leader ends
#                                              in its name), nothing else stopped or started
#   utils/node/live-d5-5.sh force              the standby entry stopped by hand, then --force: world hands over with
#                                              no standby, hs-node restarts its entry, and it leads again under the
#                                              same holder id in a new process (done; another pid, world_epoch +1;
#                                              leader_ms is noted, not held to 5 s); then the stopped entry is started
#   utils/node/live-d5-5.sh crash              (4.5 point 5(b)) the leading world is killed (SIGKILL): the standby
#                                              takes over; with cluster.warm_boot true it logs "a warm takeover: N
#                                              zone hosts are live; the current version stays", with it false "a cold
#                                              boot (cluster.warm_boot is false)" and withdraws. One counted crash of
#                                              that entry in hs-node
#   utils/node/live-d5-5.sh ucs                a handover with --ucs --login: ucs and login restarted after it
#   utils/node/live-d5-5.sh release REL        (optional; REL a release folder under /server/releases made by
#                                              hs-release, for example a --dev one of this build) the deploy's world
#                                              phase by hand: world-<sha7> started from REL, world-b stopped, the new
#                                              leader is REL's (new_build); when REL's build differs, a plain handover
#                                              back to the old build's standby is refused; then handed back with
#                                              --any-build to the hailstorm.json worlds (world leads or stands by
#                                              again, world-<sha7> stopped, world-b started)
#   utils/node/live-d5-5.sh all HOST[:PORT] USER PASS CHAR    standby, handover, start, refuse, named, force, ucs,
#                                              crash, probe
#
# Environment as live-d5-4b.sh: C (default hailstorm-server), DB_CONTAINER (hailstorm-db), TS (the test-server
# folder beside eqemu), HSCTL_URL, OWNER, SCRATCH (default ../scratch-d5-5 beside test-server: the API token, a mode
# 0600 file, and the probe logs), PLAYPROBE (default playprobe on PATH, EQ_GAME_DIR set as for live_smoke.sh), ZONE.
# No password or token is printed. Exit 0 when every check passed.
set -uo pipefail

here=$(cd "$(dirname "$0")" && pwd -P)
eqemu=$(cd "$here/../.." && pwd -P)
case "$eqemu" in */.worktrees/*) eqemu=${eqemu%%/.worktrees/*} ;; esac
top=$(cd "$eqemu/.." && pwd -P)
TS=${TS:-$top/test-server}
SCRATCH=${SCRATCH:-$top/scratch-d5-5}
C=${C:-hailstorm-server}
DB_CONTAINER=${DB_CONTAINER:-hailstorm-db}
ZONE=${ZONE:-qeynos2}
TARGET_MS=5000

failures=0
say() { echo "== $*"; }
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; failures=$((failures + 1)); }
note() { echo "NOTE: $*"; }
die() { echo "live-d5-5: $*" >&2; exit 1; }
command -v jq >/dev/null || die "needs jq"

in_c() { docker exec "$C" sh -c "$1"; }
node_status() { docker exec "$C" /server/bin/hs-node status 2>/dev/null; }
proc_field() { node_status | jq -r --arg n "$1" --arg f "$2" '.processes[] | select(.spec.name == $n) | .[$f]'; }
running() { [ "$(proc_field "$1" state)" = running ] && [ "$(proc_field "$1" pid)" != 0 ]; }
host_pids() { node_status | jq -c '[.processes[] | select(.spec.kind == "zonehost") | {key: .spec.name, value: .pid}] | from_entries'; }
wait_for() { # seconds, what, command...
	local secs=$1 what=$2; shift 2
	for _ in $(seq 1 "$secs"); do
		if "$@" >/dev/null 2>&1; then return 0; fi
		sleep 1
	done
	echo "timed out waiting for $what" >&2
	return 1
}
dbq() {
	docker exec "$DB_CONTAINER" sh -c 'mariadb -N -u"$MARIADB_USER" -p"$MARIADB_PASSWORD" "$MARIADB_DATABASE" -e "$1"' sh "$1"
}
epoch() { dbq "SELECT value FROM hs_counters WHERE name = 'world_epoch'"; }
# "holder role age_ms pid build" per world row
world_rows() { dbq "SELECT holder_id, role, TIMESTAMPDIFF(MICROSECOND, heartbeat_at, NOW(3)) DIV 1000, pid, build FROM hs_holders WHERE kind = 1 ORDER BY holder_id"; }
leader() { world_rows | awk '$2 == 1 && $3 <= 5000 {print $1; exit}'; }
standbys() { world_rows | awk '$2 == 2 && $3 <= 5000 {print $1}'; }
one_leader_one_standby() { [ -n "$(leader)" ] && [ "$(standbys | wc -l)" -ge 1 ]; }
no_standby() { [ -z "$(standbys)" ]; }
both_worlds() { running world && running world-b; }

token() {
	mkdir -p "$SCRATCH" && chmod 700 "$SCRATCH"
	if [ ! -s "$SCRATCH/.token" ]; then
		local owner=${OWNER:-}
		[ -n "$owner" ] || owner=$(dbq "SELECT name FROM hs_admin_accounts WHERE role='owner' AND disabled=0 ORDER BY id LIMIT 1" 2>/dev/null)
		[ -n "$owner" ] || die "no owner account found: set OWNER"
		(umask 077; docker exec -w /server "$C" /server/bin/hs-control admin:token "$owner" --name d5-5-live --expires 1d 2>/dev/null \
			| sed -n 's/^Token: //p' > "$SCRATCH/.token")
		[ -s "$SCRATCH/.token" ] || die "no API token made (hs-control admin:token)"
	fi
}
hsctl_url() { [ -n "${HSCTL_URL:-}" ] && echo "$HSCTL_URL" || echo "http://$(docker exec "$C" hostname -i | awk '{print $1}'):3010"; }
hsctl() { docker exec -e HSCTL_TOKEN="$(cat "$SCRATCH/.token")" -e HSCTL_URL="$(hsctl_url)" -w /server "$C" /server/bin/hsctl "$@"; }

# the old leader's entry (world or world-b) by the leader row's pid
entry_of_pid() { node_status | jq -r --argjson p "$1" '.processes[] | select(.pid == $p) | .spec.name'; }

# world logs its boot's content decision before its own file log (world_<pid>.log) starts: only hs-node's copy of its
# output has it (logs/node/<entry>.log, no timestamps). wlog_mark: those files' sizes now; wlog_since MARKS: what was
# written to them since (wave 14 live run: the crash check read world_<pid>.log and never found the line)
wlog_mark() { in_c "stat -c %s /server/logs/node/world.log /server/logs/node/world-b.log 2>/dev/null" | tr '\n' ' '; }
wlog_since() {
	local a b; read -r a b <<< "$1"
	in_c "tail -c +$((${a:-0} + 1)) /server/logs/node/world.log 2>/dev/null; tail -c +$((${b:-0} + 1)) /server/logs/node/world-b.log 2>/dev/null"
}

# one handover through hsctl; sets $result (its JSON) and checks the common things. $1: a label; the rest: hsctl flags
handover() {
	local label=$1; shift
	local e0 e1 old_pid old_entry hp0 hp1 ms new t0
	token
	e0=$(epoch)
	old_pid=$(world_rows | awk '$2 == 1 && $3 <= 5000 {print $4; exit}')
	old_entry=$(entry_of_pid "${old_pid:-0}")
	hp0=$(host_pids)
	t0=$(date +%s)
	local wm; wm=$(wlog_mark)
	result=$(hsctl --json world handover "$@")
	local rc=$?
	echo "$result" | jq -c '{result, stage, old_leader, new_leader, new_build, standby_started, standbys_stopped, standby_ready_ms, handover_reply_ms, leader_ms, serving_ms, hosts, restarted, errors}' 2>/dev/null \
		|| echo "$result"
	[ "$rc" = 0 ] && [ "$(jq -r .result <<< "$result")" = done ] && pass "$label: done" || { fail "$label: rc $rc, $(jq -r '.result + " at " + .stage + ": " + .message' <<< "$result" 2>/dev/null)"; return 1; }
	ms=$(jq -r '.leader_ms // empty' <<< "$result")
	[ -n "$ms" ] && [ "$ms" -lt "$TARGET_MS" ] && pass "$label: the new leader led ${ms} ms after the handover (under 5 s)" || fail "$label: leader_ms ${ms:-none} (target under 5 s)"
	note "$label: serving after $(jq -r '.serving_ms // "-"' <<< "$result") ms (hs-control's link back)"
	e1=$(epoch)
	[ "$e1" = $((e0 + 1)) ] && pass "$label: world_epoch $e0 -> $e1" || fail "$label: world_epoch $e0 -> $e1"
	new=$(jq -r .new_leader <<< "$result")
	[ "$(leader)" = "$new" ] && pass "$label: hs_holders: $new leads" || fail "$label: hs_holders' leader is $(leader), not $new"
	if [ -n "$old_entry" ]; then
		wait_for 60 "$old_entry back" running "$old_entry" || true
		local ex; ex=$(node_status | jq -c --arg n "$old_entry" '.processes[] | select(.spec.name == $n) | .last_exit | {pid, status, reason, counted}')
		[ "$(jq -r .pid <<< "$ex")" = "$old_pid" ] && [ "$(jq -r .status <<< "$ex")" = 0 ] && [ "$(jq -r .counted <<< "$ex")" != true ] \
			&& pass "$label: the old leader ($old_entry, pid $old_pid) exited 0, not counted" || fail "$label: $old_entry's last exit: $ex"
		local back=no
		for _ in $(seq 1 60); do
			if [ "$(standbys | wc -l)" -ge 1 ] && running "$old_entry"; then back=yes; break; fi
			sleep 1
		done
		[ "$back" = yes ] && pass "$label: $old_entry runs again as a standby" || fail "$label: $old_entry is not a standby within 60 s"
	fi
	hp1=$(host_pids)
	[ "$hp0" = "$hp1" ] && pass "$label: the zone hosts kept running ($hp1)" || fail "$label: zone host pids $hp0 -> $hp1"
	# R-W3: the new leader kept the content version (its log; world logs to logs/node/<entry>.log and world_<pid>.log)
	local new_pid; new_pid=$(world_rows | awk -v h="$new" '$1 == h {print $4}')
	# grep without -q: an early exit would SIGPIPE the docker exec and, with pipefail, fail the check (wave 14 live run)
	planned_line() { wlog_since "$wm" | grep 'takes over from a planned handover; the current version stays' >/dev/null; }
	if wait_for 20 "the new leader's planned handover line" planned_line; then
		pass "$label: the new leader withdrew no content version (R-W3)"
	else
		fail "$label: no 'takes over from a planned handover' line from the new leader (pid $new_pid)"
	fi
	in_c "find /server/logs/zone /server/logs/node -name '*.log' -newermt @$t0 -print0 | xargs -0 -r grep -h 'refused: world_epoch'" | head -3 | grep -q . \
		&& fail "$label: a zone refused the new world's epoch" || true
	return 0
}

do_setup() {
	local f=$TS/runtime/hailstorm.json
	[ -f "$f" ] || die "$f is missing (set TS)"
	if jq -e '.node.processes[] | select(.name == "world-b")' "$f" >/dev/null; then
		pass "hailstorm.json has world-b already"
		return
	fi
	jq -e '.node.processes[] | select(.name == "world")' "$f" >/dev/null || die "hailstorm.json has no node.processes world entry (is the server cut over? hs-cutover status)"
	mkdir -p "$SCRATCH" && chmod 700 "$SCRATCH"
	cp -p "$f" "$SCRATCH/hailstorm.json.before-d5-5"
	local tmp; tmp=$(mktemp)
	jq '.node.processes |= (map(.) as $p | ($p | map(.name) | index("world")) as $i
		| $p[:$i + 1] + [{"name": "world-b", "bin": "bin/world", "ready_tcp": "127.0.0.1:9001", "stop_timeout_s": 30}] + $p[$i + 1:])' \
		"$f" > "$tmp" && cat "$tmp" > "$f" && rm -f "$tmp" || die "could not write $f"
	pass "world-b added to $f (the file before: $SCRATCH/hailstorm.json.before-d5-5; hs-cutover back still restores the saved copy)"
	say "docker compose restart server (hs-node reads its table at start)"
	(cd "$TS" && docker compose restart server) || fail "restart failed"
	wait_for 120 "world and world-b running" both_worlds \
		&& pass "world and world-b run" || fail "world and world-b do not both run"
}

do_standby() {
	running world && running world-b && pass "both world entries run" || fail "world: $(proc_field world state), world-b: $(proc_field world-b state)"
	wait_for 60 "a leader and a standby" one_leader_one_standby || true
	world_rows | sed 's/^/  hs_holders: /'
	local l s; l=$(leader); s=$(standbys | head -1)
	[ -n "$l" ] && [ -n "$s" ] && pass "leader $l, standby $s" || fail "leader '${l}', standby '${s}'"
	case "$l $s" in
		*-world-b*) pass "the standby entry has its own holder id (-world-b, from HS_NODE_NAME)" ;;
		*) fail "no holder id ends in -world-b" ;;
	esac
}

do_handover() {
	local n=${1:-3} i
	for i in $(seq 1 "$n"); do
		say "handover $i of $n (no player)"
		wait_for 60 "a leader and a standby" one_leader_one_standby || { fail "no ready standby before handover $i"; continue; }
		handover "handover $i" || true
		sleep 5
	done
}

do_start() {
	token
	say "world-b stopped by hand; the handover starts a standby"
	wait_for 60 "a leader and a standby" one_leader_one_standby || true
	# stop whichever entry stands by (the other leads)
	local standby_pid entry; standby_pid=$(world_rows | awk '$2 == 2 && $3 <= 5000 {print $4; exit}')
	entry=$(entry_of_pid "${standby_pid:-0}")
	[ -n "$entry" ] || { fail "no standby entry to stop"; return; }
	hsctl proc stop "$entry" >/dev/null || { fail "hsctl proc stop $entry"; return; }
	wait_for 15 "no standby row" no_standby || true
	handover "start" || return
	[ "$(jq -r .standby_started <<< "$result")" = "hst/$entry" ] && pass "start: hs-control started $entry first ($(jq -r .standby_ready_ms <<< "$result") ms to its standby row)" \
		|| fail "start: standby_started is $(jq -r .standby_started <<< "$result"), not hst/$entry"
}

do_refuse() {
	token
	local l0 out rc lead_entry
	wait_for 60 "a leader and a standby" one_leader_one_standby || true
	l0=$(leader)
	out=$(hsctl --json world handover --standby no-such-world); rc=$?
	[ "$rc" != 0 ] && [ "$(jq -r .result <<< "$out")" = refused ] && [ "$(leader)" = "$l0" ] \
		&& pass "refuse: an unknown --standby is refused, $l0 still leads" \
		|| fail "refuse: --standby no-such-world: rc $rc $(jq -c '{result, stage, message}' <<< "$out" 2>/dev/null)"
	lead_entry=$(entry_of_pid "$(world_rows | awk '$2 == 1 {print $4; exit}')")
	out=$(hsctl --json world handover --standby "$lead_entry"); rc=$?
	[ "$rc" != 0 ] && [ "$(jq -r .result <<< "$out")" = refused ] && [ "$(leader)" = "$l0" ] \
		&& pass "refuse: --standby naming the leader's own entry ($lead_entry) is refused, $l0 still leads" \
		|| fail "refuse: --standby $lead_entry: rc $rc $(jq -c '{result, stage, message}' <<< "$out" 2>/dev/null)"
}

do_named() {
	token
	wait_for 60 "a leader and a standby" one_leader_one_standby || { fail "named: no ready standby"; return; }
	local standby_pid entry; standby_pid=$(world_rows | awk '$2 == 2 && $3 <= 5000 {print $4; exit}')
	entry=$(entry_of_pid "${standby_pid:-0}")
	[ -n "$entry" ] || { fail "named: the standby row's pid is no hs-node process"; return; }
	handover "named" --standby "$entry" || return
	[ "$(world_rows | awk '$2 == 1 && $3 <= 5000 {print $4; exit}')" = "$standby_pid" ] \
		&& pass "named: $entry (pid $standby_pid, $(jq -r .new_leader <<< "$result")) leads" || fail "named: the leader's pid is not $entry's ($standby_pid)"
	[ "$(jq -r '.standbys_stopped | length' <<< "$result")" = 0 ] && [ "$(jq -r .standby_started <<< "$result")" = null ] \
		&& pass "named: nothing else stopped or started" || fail "named: stopped $(jq -c .standbys_stopped <<< "$result"), started $(jq -r .standby_started <<< "$result")"
}

do_force() {
	token
	say "the standby stopped by hand; a forced handover with no standby"
	wait_for 60 "a leader and a standby" one_leader_one_standby || true
	local standby_pid entry e0 e1 l0 p0 p1 out rc
	standby_pid=$(world_rows | awk '$2 == 2 && $3 <= 5000 {print $4; exit}')
	entry=$(entry_of_pid "${standby_pid:-0}")
	[ -n "$entry" ] || { fail "force: no standby entry to stop"; return; }
	hsctl proc stop "$entry" >/dev/null || { fail "force: hsctl proc stop $entry"; return; }
	wait_for 15 "no standby row" no_standby || true
	e0=$(epoch); l0=$(leader); p0=$(world_rows | awk '$2 == 1 && $3 <= 5000 {print $4; exit}')
	out=$(hsctl --json world handover --force --leader-wait 90); rc=$?
	echo "$out" | jq -c '{result, stage, message, old_leader, new_leader, leader_ms, serving_ms, errors}' 2>/dev/null || echo "$out"
	[ "$rc" = 0 ] && [ "$(jq -r .result <<< "$out")" = done ] && pass "force: done (rc 0)" || fail "force: rc $rc, $(jq -r '.result + " at " + .stage + ": " + .message' <<< "$out" 2>/dev/null)"
	[ "$(jq -r .new_leader <<< "$out")" = "$l0" ] && pass "force: $l0 leads again (the same holder id)" || fail "force: new_leader $(jq -r .new_leader <<< "$out"), not $l0"
	p1=$(world_rows | awk '$2 == 1 && $3 <= 5000 {print $4; exit}')
	[ -n "$p1" ] && [ "$p1" != "$p0" ] && pass "force: in a new process (pid $p0 -> $p1)" || fail "force: leader pid $p0 -> ${p1:-none}"
	e1=$(epoch)
	[ "$e1" = $((e0 + 1)) ] && pass "force: world_epoch $e0 -> $e1" || fail "force: world_epoch $e0 -> $e1"
	note "force: the new leader after $(jq -r '.leader_ms // "-"' <<< "$out") ms (hs-node's restart included; not held to 5 s)"
	hsctl proc start "$entry" >/dev/null || fail "force: hsctl proc start $entry"
	wait_for 60 "a leader and a standby" one_leader_one_standby && pass "force: $entry stands by again" || fail "force: $entry is not a standby again"
}

do_crash() {
	wait_for 60 "a leader and a standby" one_leader_one_standby || { fail "crash: no ready standby"; return; }
	local warm l0 p0 new new_pid t0 line
	warm=$(jq -r '.cluster.warm_boot // false' "$TS/runtime/hailstorm.json" 2>/dev/null)
	l0=$(leader); p0=$(world_rows | awk '$2 == 1 && $3 <= 5000 {print $4; exit}')
	[ -n "$p0" ] || { fail "crash: no leader pid"; return; }
	say "SIGKILL to the leading world ($l0, pid $p0); cluster.warm_boot is $warm"
	t0=$(date +%s)
	local wm; wm=$(wlog_mark)
	in_c "kill -9 $p0" || { fail "crash: kill -9 $p0"; return; }
	leader_moved() { local l; l=$(leader); [ -n "$l" ] && [ "$l" != "$l0" ]; }
	wait_for 60 "another leader" leader_moved && pass "crash: $(leader) leads after $(( $(date +%s) - t0 )) s" || { fail "crash: no other leader within 60 s"; return; }
	new=$(leader); new_pid=$(world_rows | awk -v h="$new" '$1 == h {print $4}')
	decision() { wlog_since "$wm" | grep -E 'Content registry: .*(the current version stays|withdraws the last boot)' | tail -1; }
	has_decision() { [ -n "$(decision)" ]; }
	wait_for 30 "the new leader's withdraw line" has_decision || true
	line=$(decision)
	note "crash: $line"
	if [ "$warm" = true ]; then
		echo "$line" | grep -q 'a warm takeover: [1-9][0-9]* zone hosts are live; the current version stays' \
			&& pass "crash: a warm takeover withdrew no content version (4.5 point 5(b))" || fail "crash: no warm-takeover line from $new (pid $new_pid)"
	else
		echo "$line" | grep -q 'cluster.warm_boot is false' \
			&& pass "crash: cluster.warm_boot is false, so the takeover is cold and withdraws" || fail "crash: expected a cold boot line from $new (pid $new_pid)"
	fi
	wait_for 60 "a leader and a standby" one_leader_one_standby && pass "crash: the killed entry stands by again" || fail "crash: no standby again within 60 s"
}

do_ucs() {
	wait_for 60 "a leader and a standby" one_leader_one_standby || true
	local u0 l0; u0=$(proc_field ucs pid); l0=$(proc_field login pid)
	handover "ucs" --ucs --login || return
	[ "$(jq -r '.restarted | length' <<< "$result")" = 2 ] && pass "ucs: $(jq -c .restarted <<< "$result") restarted" || fail "ucs: restarted $(jq -c .restarted <<< "$result")"
	wait_for 30 "ucs running" running ucs || true
	[ "$(proc_field ucs pid)" != "$u0" ] && [ "$(proc_field login pid)" != "$l0" ] && pass "ucs and login have new pids" || fail "ucs or login kept its pid"
}

do_release() {
	[ $# -eq 1 ] || die "release REL (a folder under /server/releases)"
	local rel=$1 name
	in_c "test -x /server/releases/$rel/bin/world" || die "/server/releases/$rel/bin/world is missing"
	case "$rel" in
		[0-9a-f]*) [ ${#rel} = 40 ] && name=world-${rel:0:7} || name=world-$(echo "${rel:0:32}" | tr 'A-Z' 'a-z') ;;
		*) name=world-$(echo "${rel:0:32}" | tr 'A-Z' 'a-z') ;;
	esac
	wait_for 60 "a leader and a standby" one_leader_one_standby || true
	local b0; b0=$(world_rows | awk '$2 == 1 && $3 <= 5000 {print $5; exit}')
	handover "release" --release "$rel" || return
	[ "$(jq -r .standby_started <<< "$result")" = "hst/$name" ] && pass "release: $name started from $rel" || fail "release: standby_started $(jq -r .standby_started <<< "$result")"
	# the holder id ends in -<name>; a name over 31 characters ends in its first 22, '-' and 8 hex (HolderIdTest)
	local pat="*-$name"; [ $((${#name} + 1)) -gt 32 ] && pat="*-${name:0:22}-????????"
	case "$(jq -r .new_leader <<< "$result")" in $pat) pass "release: $name leads (build $(jq -r .new_build <<< "$result"))" ;; *) fail "release: $(jq -r .new_leader <<< "$result") leads, not $name" ;; esac
	jq -e '.standbys_stopped | length >= 1' <<< "$result" >/dev/null && pass "release: the other standby was stopped first ($(jq -c .standbys_stopped <<< "$result"))" || note "release: no other standby was running"
	say "hand back to the hailstorm.json worlds"
	wait_for 60 "a standby" one_leader_one_standby || true
	if [ "$(jq -r .new_build <<< "$result")" != "$b0" ]; then
		local l0 out rc; l0=$(leader)
		out=$(hsctl --json world handover); rc=$?
		[ "$rc" != 0 ] && [ "$(jq -r .result <<< "$out")" = refused ] && [ "$(leader)" = "$l0" ] \
			&& pass "back: a plain handover to the old build's standby is refused ($(jq -r .message <<< "$out"))" \
			|| fail "back: a plain handover across builds: rc $rc $(jq -c '{result, stage, message}' <<< "$out" 2>/dev/null)"
	else
		note "back: $rel runs the installed build ($b0): no cross-build refusal to check"
	fi
	handover "back" --any-build || true
	hsctl proc stop "$name" >/dev/null && pass "back: $name stopped" || fail "back: hsctl proc stop $name"
	for e in world world-b; do running "$e" || hsctl proc start "$e" >/dev/null; done
	wait_for 60 "a leader and a standby" one_leader_one_standby && pass "back: world and world-b lead and stand by" || fail "back: not a leader and a standby"
}

do_probe() {
	[ $# -eq 4 ] || die "probe HOST[:PORT] USER PASS CHAR"
	local probe=${PLAYPROBE:-playprobe} quest log hp0 hp1 i n=40 sum failed_tells late
	mkdir -p "$SCRATCH" && chmod 700 "$SCRATCH"
	quest=$SCRATCH/d5_5_handover.quest log=$SCRATCH/d5_5_probe.log
	{
		echo "# D5-5 live (generated by live-d5-5.sh): messages to self through world every 2 s across a handover"
		echo "zone $ZONE"
		for i in $(seq -w 1 $n); do
			echo "say #emote $4 15 d55t${i}z"
			echo "wait 2"
			echo "expect-chat d55t${i}z"
		done
		echo "zone qeynos"
		echo "say #rules current"
		echo "wait 1"
		echo "expect-chat currently running rule set"
		echo "zone $ZONE"
		echo "say #rules current"
		echo "wait 1"
		echo "expect-chat currently running rule set"
	} > "$quest"
	wait_for 60 "a leader and a standby" one_leader_one_standby || { fail "probe: no ready standby"; return; }
	hp0=$(host_pids)
	say "playprobe in $ZONE; the handover runs after the 5th message"
	# right after a world restart (the crash part) the login server can list no world yet: the probe then exits with
	# "No servers" at once; try again for up to a minute (wave 14 live run)
	local ppid try
	for try in $(seq 1 20); do
		timeout 900 stdbuf -oL "$probe" "$1" "$2" "$3" --char "$4" --seconds 400 --quest "$quest" > "$log" 2>&1 &
		ppid=$!
		sleep 3
		if ! kill -0 "$ppid" 2>/dev/null && grep -qi '^no servers' "$log"; then
			note "probe: the login server lists no world yet (try $try)"
			continue
		fi
		break
	done
	wait_for 240 "the probe's 5th message" grep -q "QUEST \[[0-9]*\] say #emote .* d55t05z" "$log" || { fail "probe: never reached the 5th message (log $log)"; kill "$ppid" 2>/dev/null; return; }
	handover "probe" || true
	wait "$ppid"
	local rc=$?
	sum=$(grep -o 'QUEST SUMMARY: .*' "$log" | tail -1)
	[ -n "$sum" ] && pass "probe: the session lived through the handover: $sum (rc $rc)" || fail "probe: no QUEST SUMMARY (rc $rc, log $log)"
	local steps; steps=$(grep -vc '^#' "$quest")
	echo "$sum" | grep -q " $steps of $steps steps" && pass "probe: every step ran" || fail "probe: not every step ran: $sum"
	failed_tells=$(grep -o 'QUEST FAIL \[[0-9]*\]: chat "d55t[0-9]*z"' "$log" | grep -o 'd55t[0-9]*z' | tr '\n' ' ')
	note "probe: messages that did not arrive within 2 s: ${failed_tells:-none} (during the gap they fail cleanly or arrive late from the zone's hold)"
	late=$(for t in $failed_tells; do i=${t#d55t}; i=${i%z}; [ "$((10#$i))" -ge 20 ] && echo "$t"; done | tr '\n' ' ')
	[ -z "$late" ] && pass "probe: every message from the 20th on arrived" || fail "probe: after the handover these did not arrive: $late"
	[ "$(grep -c 'QUEST PASS \[[0-9]*\]: chat "currently running rule set"' "$log")" = 2 ] \
		&& pass "probe: zoned to qeynos and back through the new world, the zone answers" || fail "probe: the zoning after the handover failed (log $log)"
	hp1=$(host_pids)
	[ "$hp0" = "$hp1" ] && pass "probe: the zone hosts kept running" || fail "probe: zone host pids $hp0 -> $hp1"
}

cmd=${1:-}
[ -n "$cmd" ] || { sed -n '2,57p' "$0"; exit 2; }
shift
case "$cmd" in
	setup) do_setup ;;
	standby) do_standby ;;
	handover) do_handover "$@" ;;
	start) do_start ;;
	refuse) do_refuse ;;
	named) do_named ;;
	force) do_force ;;
	crash) do_crash ;;
	ucs) do_ucs ;;
	release) do_release "$@" ;;
	probe) do_probe "$@" ;;
	all)
		[ $# -eq 4 ] || die "all HOST[:PORT] USER PASS CHAR"
		do_standby; do_handover 3; do_start; do_refuse; do_named; do_force; do_ucs; do_crash; do_probe "$@" ;;
	*) sed -n '2,57p' "$0"; exit 2 ;;
esac
echo
[ "$failures" = 0 ] && echo "live-d5-5: all checks passed" || echo "live-d5-5: $failures check(s) failed"
[ "$failures" = 0 ]
