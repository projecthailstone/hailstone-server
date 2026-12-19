#!/usr/bin/env bash
# H5-7's live test (docs/server/zone-hosts.md 6.3, 6.4, 12 "H5-7"; step5-plan.md wave 14): placement on the test
# server (hailstorm-server on the test host, on hs-node since D5-4b): the two runtime tables, zones spread over zonehost-1 and
# zonehost-2, a drain with a deadline and its warnings, an isolation host started on demand and stopped when idle,
# GET cluster / hsctl cluster. Run by the integrator on the host after installing the s5-h5-7 build, in this order:
#
#   h5_7.sh config      adds the isolation host to the test server's runtime/hailstorm.json (the same two paths as
#                       utils/node/cutover/cutover.json: zone_host.hosts.3 with "isolation": true, and hs-node's entry
#                       zonehost-3 with autostart false), the file before it kept as $SCRATCH/hailstorm.json.pre-h5-7;
#                       then `docker compose restart server` and waits for hs-node's entries and both hosts' hellos
#   h5_7.sh all         ps, tables, spread, drain, isolate (below)
#   h5_7.sh unconfig    puts hailstorm.json back as it was before `config` and restarts (only if the isolation host
#                       is not wanted any more; cutover.json keeps it for the next cutover)
#
# The steps of `all`, each also alone:
#   ps        hsctl cluster: placement loaded, hosts 1 and 2 up, host 3 configured as an isolation host and not
#             running (hs-node's zonehost-3 stopped, autostart false); GET cluster's JSON has hosts, placement,
#             rebalance, rules
#   tables    hs_zone_hosts and hs_zone_placement exist in the runtime schema (database.runtime_schema, else the player
#             schema) with custom migrations 35 and 36 applied; on a split server not in the player schema; the hosts'
#             rows say up
#   spread    every zone running on the hosts is stopped (hsctl zone stop), then SPREAD_ZONES (default 10) are booted
#             static one by one on world's console (`zonehost boot Z static`): they end 5/5 (+-1) over hosts 1 and 2;
#             hs_zone_placement has a row for each, primary = the host it runs on, backup the other host, pinned and
#             static (a static zone is pinned)
#   drain     the deadline: an idle probe (PROBE="HOST USER PASS CHAR", optional, playprobe with h5_7_idle.quest) parks
#             in PROBE_ZONE on host 1 (host 2 is drained without a deadline while it boots, then undrained); then
#             `hsctl host drain zonehost-1 --deadline DRAIN_S` (default 120): host 1 says draining with the seconds
#             left (hsctl cluster, the hs_zone_hosts row state draining with a deadline); a new zone boots on host 2;
#             the probe is warned ("being emptied for maintenance", the probe's log); at the deadline every zone on
#             host 1 stops (shutdown) and host 1 ends with no zones; the probe is saved and kicked (stock WorldKick:
#             disconnected; before H5-8 nothing zones it back by itself); logged in again its zone runs on host 2;
#             then undrain: host 1 up again
#   isolate   ISO_ZONE (default qeynos2) booted static, then `hsctl zone isolate ISO_ZONE --stop`: hs-node starts
#             zonehost-3 (hs-control's proc.start); while it starts the zone keeps running where it is (GET
#             cluster's pending_stops), then it stops there at host 3's hello; its row is isolated with primary 3;
#             booted again it runs on host 3 and on no other host; another zone booted meanwhile never goes to host 3;
#             host 3 is nobody's backup; `hsctl proc stop zonehost-3`: hs-control starts it again (the isolated row
#             names it) and the zone boots there again; `hsctl zone clear ISO_ZONE`, stopped and booted again: back on host 1 or 2;
#             host 3, idle and named by no isolated zone, is stopped by hs-control within ~3 minutes (hs-node: stopped)
#   clean     stops the zones this test booted (they are static, so their rows stay pinned until hs-control's next
#             start: the row of a stopped static zone keeps its primary; harmless, it only prefers that host)
#
# Environment: C (default hailstorm-server), DB_CONTAINER (hailstorm-db), TS (the test-server folder beside eqemu),
# HSCTL_URL (default http://<the container's address>:3010), OWNER (the owner account the API token is made for;
# default the first owner), SPREAD_ZONES, PROBE_ZONE (default qeynos), ISO_ZONE, OTHER_ZONE (default freporte),
# DRAIN_S, PLAYPROBE (default playprobe on PATH, EQ_GAME_DIR set as for live_smoke.sh), H5_7_LOGS (default /tmp).
# Secrets: the API token is made with `hs-control admin:token` (1 day) and kept in a mode-0600 file under $SCRATCH
# (default ../scratch-h5-7 beside test-server); no password is printed.
set -uo pipefail

here=$(cd "$(dirname "$0")" && pwd -P)
eqemu=$(cd "$here/../../.." && pwd -P)
case "$eqemu" in */.worktrees/*) eqemu=${eqemu%%/.worktrees/*} ;; esac
top=$(cd "$eqemu/.." && pwd -P)
TS=${TS:-$top/test-server}
SCRATCH=${SCRATCH:-$top/scratch-h5-7}
C=${C:-hailstorm-server}
DB_CONTAINER=${DB_CONTAINER:-hailstorm-db}
SPREAD_ZONES=${SPREAD_ZONES:-"qrg qeytoqrg highkeep freportn freportw ecommons nro oasis gfaydark akanon"}
PROBE_ZONE=${PROBE_ZONE:-qeynos}
ISO_ZONE=${ISO_ZONE:-qeynos2}
OTHER_ZONE=${OTHER_ZONE:-freporte}
DRAIN_S=${DRAIN_S:-120}
PROBE=${PROBE:-}
probe_bin=${PLAYPROBE:-playprobe}
logs=${H5_7_LOGS:-/tmp}
ENTRIES="login world ucs hs-control zonehost-1 zonehost-2 spire"
console_py=$here/world_console.py
hj=$TS/runtime/hailstorm.json

failures=0
say() { echo "== $*"; }
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; failures=$((failures + 1)); }
info() { echo "INFO: $*"; }
die() { echo "h5_7: $*" >&2; exit 1; }
command -v jq >/dev/null || die "needs jq"

in_c() { docker exec "$C" sh -c "$1"; }
node_status() { docker exec "$C" /server/bin/hs-node status 2>/dev/null; }
proc_field() { node_status | jq -r --arg n "$1" --arg f "$2" '.processes[] | select(.spec.name == $n) | .[$f]'; }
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
dbq() { docker exec "$DB_CONTAINER" sh -c 'mariadb -N -u"$MARIADB_USER" -p"$MARIADB_PASSWORD" "$MARIADB_DATABASE" -e "$1"' sh "$1"; }
player_schema() { jq -r '.server.database.db' "$TS/runtime/eqemu_config.json"; }
runtime_schema() {
	local s; s=$(jq -r '.database.runtime_schema // empty' "$hj")
	[ -n "$s" ] || s=$(jq -r '.server.database.runtime_schema // empty' "$TS/runtime/eqemu_config.json")
	[ -n "$s" ] || s=$(player_schema)
	echo "$s"
}

token() {
	mkdir -p "$SCRATCH" && chmod 700 "$SCRATCH"
	if [ ! -s "$SCRATCH/.token" ]; then
		local owner=${OWNER:-}
		[ -n "$owner" ] || owner=$(dbq "SELECT name FROM hs_admin_accounts WHERE role='owner' AND disabled=0 ORDER BY id LIMIT 1" 2>/dev/null)
		[ -n "$owner" ] || die "no owner account found: set OWNER"
		(umask 077; docker exec -w /server "$C" /server/bin/hs-control admin:token "$owner" --name h5-7-live --expires 1d 2>/dev/null \
			| sed -n 's/^Token: //p' > "$SCRATCH/.token")
		[ -s "$SCRATCH/.token" ] || die "no API token made (hs-control admin:token)"
	fi
}
hsctl_url() { [ -n "${HSCTL_URL:-}" ] && echo "$HSCTL_URL" || echo "http://$(docker exec "$C" hostname -i | awk '{print $1}'):3010"; }
hsctl() { docker exec -e HSCTL_TOKEN="$(cat "$SCRATCH/.token")" -e HSCTL_URL="$(hsctl_url)" -w /server "$C" /server/bin/hsctl "$@"; }
cluster() { hsctl --json cluster; }
host_state() { cluster | jq -r --arg h "$1" '.hosts[] | select(.host == $h) | .state'; }
host_count() { cluster | jq -r --arg h "$1" '[.hosts[] | select(.host == $h) | .zones | length] | add // 0'; }
host_of() { cluster | jq -r --arg z "$1" '[.hosts[] | select(.zones | any(.zone == $z and .instance_id == 0)) | .host] | join(",")'; }
host_connected() { [ "$(cluster | jq -r --arg h "$1" '.hosts[] | select(.host == $h) | .connected')" = true ]; }
row() { # zone: "primary backup pinned static isolated" from hs_zone_placement
	dbq "SELECT primary_host, backup_host, pinned, static, isolated FROM \`$(runtime_schema)\`.hs_zone_placement WHERE zone = '$1' AND instance_id = 0" | tr '\t' ' '
}
boot() { wconsole "zonehost boot $1 ${2:-static}" 2 >/dev/null; }
runs_on() { [ "$(host_of "$1")" = "$2" ]; }
runs_on_any() { [ -n "$(host_of "$1")" ]; }
stop_zone() { hsctl zone stop "$1" >/dev/null 2>&1; }

up() {
	wait_for 240 "every entry running" all_running || return 1
	wait_for 60 "hs-control's API" docker exec "$C" bash -c "exec 3<>/dev/tcp/$(docker exec "$C" hostname -i | awk '{print $1}')/3010" || return 1
	token
	wait_for 90 "zonehost-1 and zonehost-2 connected" sh -c "\"$0\" _connected 1 && \"$0\" _connected 2"
	wait_for 30 "placement loaded" sh -c "[ \"\$(\"$0\" _loaded)\" = true ]"
}

step_config() {
	say "config: the isolation host in $hj"
	[ -f "$hj" ] || die "no $hj"
	mkdir -p "$SCRATCH" && chmod 700 "$SCRATCH"
	[ -f "$SCRATCH/hailstorm.json.pre-h5-7" ] || cp -p "$hj" "$SCRATCH/hailstorm.json.pre-h5-7"
	jq -e '.node.processes' "$hj" >/dev/null || die "$hj has no node block: the test server is not on hs-node (D5-4b)"
	local tmp; tmp=$(mktemp)
	jq --tab '
		.zone_host.hosts["3"] = ((.zone_host.hosts["2"] // {}) + {"isolation": true})
		| if any(.node.processes[]; .name == "zonehost-3") then .
		  else .node.processes += [(.node.processes[] | select(.name == "zonehost-2")
		       | .name = "zonehost-3" | .args = ["--host", "3", "--ports", "{ports}"] | .autostart = false)] end
	' "$hj" > "$tmp" || die "jq failed"
	cat "$tmp" > "$hj" && rm -f "$tmp"
	jq -c '{h3: .zone_host.hosts["3"].isolation, p3: [.node.processes[] | select(.name == "zonehost-3") | {name, args, autostart}]}' "$hj"
	say "restarting the server (players are disconnected)"
	(cd "$TS" && docker compose restart server) || die "restart failed"
	up || die "the server did not come back"
	pass "config: isolation host 3 configured, server back"
}

step_unconfig() {
	[ -f "$SCRATCH/hailstorm.json.pre-h5-7" ] || die "no $SCRATCH/hailstorm.json.pre-h5-7"
	cat "$SCRATCH/hailstorm.json.pre-h5-7" > "$hj"
	(cd "$TS" && docker compose restart server) || die "restart failed"
	up && pass "unconfig: hailstorm.json as before, server back"
}

step_ps() {
	say "ps"
	hsctl cluster || fail "hsctl cluster"
	local j; j=$(cluster)
	[ "$(jq -r '.loaded' <<< "$j")" = true ] && pass "placement loaded" || fail "placement not loaded"
	for h in 1 2; do
		[ "$(jq -r --arg h "$h" '.hosts[] | select(.host == $h) | .state' <<< "$j")" = up ] && pass "host $h up" || fail "host $h not up"
	done
	jq -e '.isolation_hosts | any(.host == "3" and .process == "zonehost-3")' <<< "$j" >/dev/null \
		&& pass "host 3 is a configured isolation host" || fail "host 3 not in isolation_hosts: $(jq -c .isolation_hosts <<< "$j")"
	local st; st=$(proc_field zonehost-3 state)
	[ "$st" != running ] && pass "zonehost-3 not running (state $st, autostart $(node_status | jq -r '.processes[] | select(.spec.name == "zonehost-3") | .spec.autostart'))" \
		|| info "zonehost-3 runs (an earlier isolate; it stops when idle)"
	jq -e 'has("hosts") and has("placement") and has("rebalance") and has("rules")' <<< "$j" >/dev/null \
		&& pass "GET cluster's body" || fail "GET cluster's body lacks keys"
}

step_tables() {
	say "tables in $(runtime_schema)"
	local rs ps; rs=$(runtime_schema); ps=$(player_schema)
	for t in hs_zone_hosts hs_zone_placement; do
		[ "$(dbq "SELECT COUNT(*) FROM information_schema.tables WHERE table_schema = '$rs' AND table_name = '$t'")" = 1 ] \
			&& pass "$t in $rs" || fail "$t not in $rs"
		if [ "$rs" != "$ps" ]; then
			[ "$(dbq "SELECT COUNT(*) FROM information_schema.tables WHERE table_schema = '$ps' AND table_name = '$t'")" = 0 ] \
				&& pass "$t not in the player schema $ps" || fail "$t in the player schema $ps"
		fi
	done
	local v; v=$(dbq "SELECT custom_version FROM db_version" 2>/dev/null | head -1)
	[ -n "$v" ] && [ "$v" -ge 36 ] && pass "custom migrations at $v (35, 36 applied)" || info "db_version.custom_version: $v (renumbered at the merge?)"
	dbq "SELECT name, state, isolation, max_zones, IFNULL(drain_deadline, ''), process FROM \`$rs\`.hs_zone_hosts ORDER BY name"
	for h in 1 2; do
		[ "$(dbq "SELECT state FROM \`$rs\`.hs_zone_hosts WHERE name = '$h'")" = up ] && pass "hs_zone_hosts: $h up" || fail "hs_zone_hosts: $h not up"
	done
}

step_spread() {
	say "spread: stopping the zones on the hosts, then $(echo "$SPREAD_ZONES" | wc -w) static boots"
	for z in $(cluster | jq -r '.hosts[] | select(.isolation | not) | .zones[] | select(.instance_id == 0) | .zone'); do
		stop_zone "$z"
	done
	wait_for 150 "no zones on hosts 1 and 2" sh -c "[ \"\$(\"$0\" _count 1)\" = 0 ] && [ \"\$(\"$0\" _count 2)\" = 0 ]" \
		|| fail "zones left on the hosts"
	for z in $SPREAD_ZONES; do
		boot "$z"
		wait_for 120 "$z running" "$0" _runs_any "$z" || fail "$z did not boot"
	done
	local a b; a=$(host_count 1); b=$(host_count 2)
	echo "host 1: $a zones, host 2: $b zones"
	local d=$((a > b ? a - b : b - a))
	[ "$d" -le 2 ] && pass "spread $a/$b" || fail "spread $a/$b (more than 1 off even)"
	sleep 6 # hs-control's recompute (every 5 s)
	for z in $SPREAD_ZONES; do
		local h r; h=$(host_of "$z"); r=$(row "$z")
		read -r p bk pin st iso <<< "$r"
		if [ "$p" = "$h" ] && [ -n "$bk" ] && [ "$bk" != "$p" ] && [ "$pin" = 1 ] && [ "$st" = 1 ] && [ "$iso" = 0 ]; then
			pass "row $z: primary $p, backup $bk, pinned static"
		else
			fail "row $z: '$r' (runs on '$h')"
		fi
	done
	hsctl cluster
}

step_drain() {
	say "drain: zonehost-1 with a ${DRAIN_S} s deadline"
	[ "$(host_count 1)" -gt 0 ] || { boot "$OTHER_ZONE"; wait_for 120 "$OTHER_ZONE running" "$0" _runs_any "$OTHER_ZONE"; }
	local static_on1; static_on1=$(cluster | jq -r '[.hosts[] | select(.host == "1") | .zones[] | select(.static) | .zone][0] // empty')
	[ -n "$static_on1" ] && info "a static zone on host 1: $static_on1" || info "no static zone on host 1"
	local probe_pid=""
	if [ -n "$PROBE" ]; then
		# the probe's zone on host 1: host 2 takes nothing while it boots
		hsctl host drain zonehost-2 >/dev/null || fail "drain zonehost-2 (to steer the probe's zone)"
		stop_zone "$PROBE_ZONE"; sleep 3
		sed "s/@Z@/$PROBE_ZONE/g" "$here/h5_7_idle.quest" > "$SCRATCH/h5_7_idle.quest"
		local ph pu pp pc; read -r ph pu pp pc <<< "$PROBE"
		timeout $((DRAIN_S + 420)) "$probe_bin" "$ph" "$pu" "$pp" --char "$pc" --seconds $((DRAIN_S + 360)) \
			--quest "$SCRATCH/h5_7_idle.quest" > "$logs/h5_7_probe.log" 2>&1 &
		probe_pid=$!
		wait_for 120 "$PROBE_ZONE running on host 1" "$0" _runs_on "$PROBE_ZONE" 1 || fail "the probe's zone is not on host 1 ($(host_of "$PROBE_ZONE"))"
		hsctl host undrain zonehost-2 >/dev/null || fail "undrain zonehost-2"
		wait_for 15 "host 2 up" sh -c "[ \"\$(\"$0\" _state 2)\" = up ]"
		sleep 10 # the probe settles in
	else
		info "PROBE not set: no player parked on host 1 (the warning and the zone-back-in checks are skipped)"
	fi
	local t0; t0=$(date +%s)
	hsctl host drain zonehost-1 --deadline "$DRAIN_S" || fail "hsctl host drain"
	wait_for 15 "host 1 draining" sh -c "[ \"\$(\"$0\" _state 1)\" = draining ]" && pass "host 1 draining" || fail "host 1 not draining"
	local left; left=$(cluster | jq -r '.hosts[] | select(.host == "1") | .drain_left_s')
	[ "$left" -gt 0 ] && [ "$left" -le "$DRAIN_S" ] && pass "drain_left_s $left" || fail "drain_left_s '$left'"
	local r; r=$(dbq "SELECT state, drain_deadline IS NOT NULL FROM \`$(runtime_schema)\`.hs_zone_hosts WHERE name = '1'" | tr '\t' ' ')
	[ "$r" = "draining 1" ] && pass "hs_zone_hosts row 1: draining with a deadline" || fail "hs_zone_hosts row 1: '$r'"
	hsctl cluster
	stop_zone "$OTHER_ZONE"; sleep 3
	boot "$OTHER_ZONE"
	wait_for 120 "$OTHER_ZONE running" "$0" _runs_any "$OTHER_ZONE"
	[ "$(host_of "$OTHER_ZONE")" = 2 ] && pass "a new boot during the drain goes to host 2" || fail "$OTHER_ZONE booted on '$(host_of "$OTHER_ZONE")'"
	# the deadline: every zone on host 1 stops
	local until=$((t0 + DRAIN_S + 90))
	while [ "$(date +%s)" -lt "$until" ] && [ "$(host_count 1)" != 0 ]; do sleep 2; done
	local took=$(($(date +%s) - t0))
	[ "$(host_count 1)" = 0 ] && pass "host 1 has no zones $took s after the drain (deadline $DRAIN_S s)" || fail "host 1 still has $(host_count 1) zones after $took s"
	[ "$took" -ge $((DRAIN_S - 5)) ] || [ -z "$PROBE" ] || fail "zones left host 1 before the deadline ($took s)"
	if [ -n "$PROBE" ]; then
		grep -q "being emptied for maintenance" "$logs/h5_7_probe.log" && pass "the probe was warned" || fail "no warning in $logs/h5_7_probe.log"
		# Stop{shutdown} saves and kicks (Client::WorldKick: OP_GMKick, the client is disconnected, "expelled"; wave 14
		# live run). The player is not zoned back in by itself before H5-8 (drains by S5-17's moves): logging in again
		# puts it in its saved zone, which now boots on host 2.
		wait_for 30 "the probe kicked" grep -q "expelled\|final state: disconnected" "$logs/h5_7_probe.log" \
			&& pass "the probe was saved and kicked at the deadline" || fail "the probe was not kicked at the deadline"
		wait "$probe_pid" 2>/dev/null
		local ph pu pp pc; read -r ph pu pp pc <<< "$PROBE"
		printf 'wait 30\n' > "$SCRATCH/h5_7_relog.quest"
		timeout 120 "$probe_bin" "$ph" "$pu" "$pp" --char "$pc" --seconds 60 --quest "$SCRATCH/h5_7_relog.quest" \
			> "$logs/h5_7_probe_relog.log" 2>&1 &
		local relog_pid=$!
		wait_for 90 "$PROBE_ZONE back on host 2" "$0" _runs_on "$PROBE_ZONE" 2 \
			&& pass "the probe, logged in again, is in $PROBE_ZONE on host 2" || fail "$PROBE_ZONE runs on '$(host_of "$PROBE_ZONE")' after the relog"
		wait "$relog_pid" 2>/dev/null
	fi
	docker logs --since "$((took + 30))s" "$C" 2>&1 | grep -E "Drain: |draining" | tail -8
	hsctl host undrain zonehost-1 || fail "undrain"
	wait_for 15 "host 1 up" sh -c "[ \"\$(\"$0\" _state 1)\" = up ]" && pass "host 1 up after undrain" || fail "host 1 not up after undrain"
}

step_isolate() {
	say "isolate $ISO_ZONE"
	runs_on_any "$ISO_ZONE" || { boot "$ISO_ZONE"; wait_for 120 "$ISO_ZONE running" "$0" _runs_any "$ISO_ZONE"; }
	local was; was=$(host_of "$ISO_ZONE")
	info "$ISO_ZONE runs on host $was"
	local iso_up=0; host_connected 3 && iso_up=1
	local iso_out; iso_out=$(hsctl zone isolate "$ISO_ZONE" --stop) || fail "hsctl zone isolate"
	echo "$iso_out"
	if [ "$iso_up" = 0 ]; then
		# host 3 is being started: the stop waits for its hello (players would get "zone unavailable" before it)
		local pend; pend=$(cluster | jq '.pending_stops | length')
		[ "$(host_of "$ISO_ZONE")" = "$was" ] && pass "$ISO_ZONE keeps running on $was while host 3 starts" \
			|| fail "$ISO_ZONE stopped before host 3 was up (runs on '$(host_of "$ISO_ZONE")')"
		# host 3 can say hello within a second (wave 14: 1 s), which runs the pending stop before this GET: the
		# isolate reply's "the stop waits for it" is the deterministic sign, GET cluster's entry the one it shows
		if [ "$pend" = 1 ]; then
			pass "GET cluster shows the pending stop"
		elif grep -q "the stop waits for it" <<< "$iso_out"; then
			pass "the isolate reply says the stop waits for host 3 (already run at its hello: pending_stops $pend)"
		else
			fail "no pending stop"
		fi
	fi
	wait_for 90 "zonehost-3 running and connected" sh -c "\"$0\" _connected 3" \
		&& pass "hs-node started zonehost-3 for the isolation" || fail "zonehost-3 did not come up"
	wait_for 150 "$ISO_ZONE stopped on $was" sh -c "[ -z \"\$(\"$0\" _host_of \"$ISO_ZONE\")\" ]" || fail "$ISO_ZONE still runs on $(host_of "$ISO_ZONE")"
	read -r p _ _ _ iso <<< "$(row "$ISO_ZONE")"
	[ "$p" = 3 ] && [ "$iso" = 1 ] && pass "row: isolated, primary 3" || fail "row: '$(row "$ISO_ZONE")'"
	boot "$ISO_ZONE"
	wait_for 120 "$ISO_ZONE on host 3" "$0" _runs_on "$ISO_ZONE" 3 && pass "$ISO_ZONE boots on the isolation host" \
		|| fail "$ISO_ZONE runs on '$(host_of "$ISO_ZONE")'"
	stop_zone "$OTHER_ZONE"; sleep 3; boot "$OTHER_ZONE"
	wait_for 120 "$OTHER_ZONE running" "$0" _runs_any "$OTHER_ZONE"
	[ "$(host_of "$OTHER_ZONE")" != 3 ] && pass "another zone stays off the isolation host ($(host_of "$OTHER_ZONE"))" || fail "$OTHER_ZONE on host 3"
	[ "$(host_count 3)" = 1 ] && pass "host 3 runs one zone" || fail "host 3 runs $(host_count 3) zones"
	local backups; backups=$(dbq "SELECT COUNT(*) FROM \`$(runtime_schema)\`.hs_zone_placement WHERE backup_host = '3'")
	[ "$backups" = 0 ] && pass "host 3 is nobody's backup" || fail "host 3 is the backup of $backups zones"
	hsctl cluster
	say "the isolation host goes down while $ISO_ZONE is isolated: hs-control starts it again"
	hsctl proc stop zonehost-3 >/dev/null || fail "hsctl proc stop zonehost-3"
	wait_for 30 "zonehost-3 down" sh -c "! \"$0\" _connected 3"
	wait_for 120 "zonehost-3 started again" sh -c "\"$0\" _connected 3" \
		&& pass "hs-control started the isolation host again for the isolated zone" || fail "zonehost-3 stays down"
	boot "$ISO_ZONE"
	wait_for 120 "$ISO_ZONE on host 3" "$0" _runs_on "$ISO_ZONE" 3 && pass "$ISO_ZONE boots on host 3 again" \
		|| fail "$ISO_ZONE runs on '$(host_of "$ISO_ZONE")'"
	say "clear $ISO_ZONE"
	hsctl zone clear "$ISO_ZONE" || fail "hsctl zone clear"
	stop_zone "$ISO_ZONE"
	wait_for 150 "$ISO_ZONE stopped" sh -c "[ -z \"\$(\"$0\" _host_of \"$ISO_ZONE\")\" ]"
	boot "$ISO_ZONE"
	wait_for 120 "$ISO_ZONE running" "$0" _runs_any "$ISO_ZONE"
	local now; now=$(host_of "$ISO_ZONE")
	[ "$now" = 1 ] || [ "$now" = 2 ] && pass "after clear $ISO_ZONE boots on host $now" || fail "after clear $ISO_ZONE runs on '$now'"
	say "the idle isolation host is stopped (2 minutes idle, checked every 60 s)"
	wait_for 300 "zonehost-3 stopped" sh -c "! \"$0\" _running zonehost-3" \
		&& pass "hs-control stopped the idle isolation host" || fail "zonehost-3 still runs"
	proc_field zonehost-3 last_exit 2>/dev/null | head -c 300; echo
}

step_clean() {
	say "clean: stopping the zones this test booted"
	for z in $SPREAD_ZONES $OTHER_ZONE $ISO_ZONE $PROBE_ZONE; do stop_zone "$z"; done
	hsctl cluster
}

cmd=${1:-}; shift || true
# the internal helpers (wait_for's checks) print only their answer and keep their exit status: no summary line
case "$cmd" in
	_connected) host_connected "$1"; exit ;;
	_loaded) cluster | jq -r .loaded; exit ;;
	_count) host_count "$1"; exit ;;
	_state) host_state "$1"; exit ;;
	_host_of) host_of "$1"; exit ;;
	_runs_on) runs_on "$1" "$2"; exit ;;
	_runs_any) runs_on_any "$1"; exit ;;
	_running) running "$1"; exit ;;
esac
case "$cmd" in
	config) step_config ;;
	unconfig) step_unconfig ;;
	ps|tables|spread|drain|isolate|clean)
		token
		"step_$cmd"
		;;
	all)
		up || die "the server is not up"
		step_ps; step_tables; step_spread; step_drain; step_isolate
		;;
	*) sed -n '2,45p' "$0"; exit 2 ;;
esac
echo
[ "$failures" = 0 ] && echo "h5_7 $cmd: all passed" || echo "h5_7 $cmd: $failures failed"
[ "$failures" = 0 ]
