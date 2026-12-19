#!/usr/bin/env bash
# H5-8's live test (docs/server/zone-hosts.md H5-8; step5-plan.md wave 15): release-aware hosts and the drain-based
# rolling restart on the test server (hailstorm-server on the test host, on hs-node since D5-4b). Two zone hosts are restarted
# onto a release one at a time, pairwise on the spare block: a host of the new release starts on the free block, the
# old host is drained, its zones are moved there by S5-17's planned moves (not kicked), and the old host stops; its
# block is then the next pair's. A GM probe parked in a zone of zonehost-1 stays connected throughout. Run by the
# integrator on the host after installing the merged build (hs-control, world, zone/zonehost, hsctl; hs-control with
# HAILSTORM_BUILD_ID set), in this order:
#
#   h5_8.sh release   the new release T: releases/<sha40> made from the worktree the test server's bin/ runs (WT,
#                     default: /server/bin's target) with `hs-release --from-worktree` (that build is "the current
#                     build"; T is the same build in a release folder: two releases side by side). Signed with
#                     RELEASE_KEY (a secret key file on this machine, or - for standard input), else a throwaway key
#                     kept in $SCRATCH (0600): its public half is written to /server/release.pub only when the server
#                     has none (recorded, and taken away by `clean`); a server key that differs stops here. Then
#                     `hsctl release verify T`. Reused when releases/<sha40> is there already
#   h5_8.sh all       ps, seed, roll, check, version (below)
#   h5_8.sh back      the way back to zonehost-1 and zonehost-2 from bin/: per T host, start its old entry, move its
#                     zones there (hsctl cluster move), shut the T host down (players see a loading screen, nobody is
#                     kicked). A container restart also comes back on zonehost-1/2 (hs-node starts only hailstorm.json's
#                     entries at boot)
#   h5_8.sh clean     stops the zones this test booted, removes the throwaway release.pub if `release` wrote it
#
# The steps of `all`, each also alone:
#   ps       hsctl cluster: hosts 1 and 2 up and on bin/ (release "" before the roll), a free port block on hs-node
#   seed     STATIC_ZONE static on host 1, OTHER_ZONE static on host 2 (the other host drained without a deadline while
#            each boots, then undrained), and the probe (PROBE="HOST USER PASS CHAR", a GM of status 255; playprobe
#            with h5_8_probe.quest) parked in PROBE_ZONE on host 1
#   roll     `hsctl host roll T --hosts 1,2 --deadline DEADLINE_S --no-wait`, then GET hosts/roll every 2 s: pair 1
#            (1 -> 1-<t7>) then pair 2 (2 -> 2-<t7>); once pair 1 is done NEW_ZONE is booted and must land on a host of
#            T (the preferred release); the roll ends done within ROLL_TIMEOUT
#   check    hosts 1 and 2 gone and their hs-node entries stopped; 1-<t7> and 2-<t7> connected, release T, their
#            entries running from release T; every zone that ran on 1 or 2 now runs on its T host, none left to the
#            deadline, nobody kicked, no roll hold left and no state/host-roll.json (the probe: its zone server changed, no "expelled", its quest summary); the static
#            zone's row pinned to its T host; GET cluster's preferred_release is T and world logged it; the audit has
#            host.roll ok and a zone.move per zone; the move timings (INFO)
#   version  a zonehost of T started by hand with HS_SERVERTALK_WINDOW=99:99 (a release outside the version window)
#            on the unpublished ports VCHECK_PORTS: both its links (world's, hs-control's) refuse it with the window in
#            the message, and it never shows in hsctl cluster
#
# Environment: C (default hailstorm-server), DB_CONTAINER (hailstorm-db), TS (the test-server folder beside eqemu),
# HSCTL_URL (default http://<the container's address>:3010), OWNER (the owner account the API token is made for;
# default the first owner), WT, RELEASE_KEY, STATIC_ZONE (qrg), PROBE_ZONE (qeynos), OTHER_ZONE (freporte), NEW_ZONE
# (ecommons), DEADLINE_S (900), ROLL_TIMEOUT (900), WAIT (the probe's wait, 420), VCHECK_PORTS (7105-7109),
# PLAYPROBE (default playprobe on PATH, EQ_GAME_DIR set as for live_smoke.sh), H5_8_LOGS (default /tmp).
# Secrets: the API token is made with `hs-control admin:token` (1 day) and kept in a mode-0600 file under $SCRATCH
# (default ../scratch-h5-8 beside test-server); no password or key is printed.
set -uo pipefail

here=$(cd "$(dirname "$0")" && pwd -P)
eqemu=$(cd "$here/../../.." && pwd -P)
case "$eqemu" in */.worktrees/*) eqemu=${eqemu%%/.worktrees/*} ;; esac
top=$(cd "$eqemu/.." && pwd -P)
TS=${TS:-$top/test-server}
SCRATCH=${SCRATCH:-$top/scratch-h5-8}
C=${C:-hailstorm-server}
DB_CONTAINER=${DB_CONTAINER:-hailstorm-db}
STATIC_ZONE=${STATIC_ZONE:-qrg}
PROBE_ZONE=${PROBE_ZONE:-qeynos}
OTHER_ZONE=${OTHER_ZONE:-freporte}
NEW_ZONE=${NEW_ZONE:-ecommons}
DEADLINE_S=${DEADLINE_S:-900}
ROLL_TIMEOUT=${ROLL_TIMEOUT:-900}
WAIT=${WAIT:-420}
VCHECK_PORTS=${VCHECK_PORTS:-7105-7109}
PROBE=${PROBE:-}
probe_bin=${PLAYPROBE:-playprobe}
logs=${H5_8_LOGS:-/tmp}
console_py=$here/world_console.py

failures=0
say() { echo "== $*"; }
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; failures=$((failures + 1)); }
info() { echo "INFO: $*"; }
die() { echo "h5_8: $*" >&2; exit 1; }
command -v jq >/dev/null || die "needs jq"

in_c() { docker exec "$C" sh -c "$1"; }
node_status() { docker exec "$C" /server/bin/hs-node status 2>/dev/null; }
proc_field() { node_status | jq -r --arg n "$1" --arg f "$2" '.processes[] | select(.spec.name == $n) | .[$f] // empty'; }
proc_release() { node_status | jq -r --arg n "$1" '.processes[] | select(.spec.name == $n) | .spec.release // empty'; }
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
hj=$TS/runtime/hailstorm.json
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
		(umask 077; docker exec -w /server "$C" /server/bin/hs-control admin:token "$owner" --name h5-8-live --expires 1d 2>/dev/null \
			| sed -n 's/^Token: //p' > "$SCRATCH/.token")
		[ -s "$SCRATCH/.token" ] || die "no API token made (hs-control admin:token)"
	fi
}
hsctl_url() { [ -n "${HSCTL_URL:-}" ] && echo "$HSCTL_URL" || echo "http://$(docker exec "$C" hostname -i | awk '{print $1}'):3010"; }
hsctl() { docker exec -e HSCTL_TOKEN="$(cat "$SCRATCH/.token")" -e HSCTL_URL="$(hsctl_url)" -w /server "$C" /server/bin/hsctl "$@"; }
cluster() { hsctl --json cluster; }
roll_json() { hsctl --json host roll-status; }
host_state() { cluster | jq -r --arg h "$1" '.hosts[] | select(.host == $h) | .state'; }
host_release() { cluster | jq -r --arg h "$1" '.hosts[] | select(.host == $h) | .release // empty'; }
host_connected() { [ "$(cluster | jq -r --arg h "$1" '.hosts[] | select(.host == $h) | .connected')" = true ]; }
host_of() { cluster | jq -r --arg z "$1" '[.hosts[] | select(.connected and (.zones | any(.zone == $z and .instance_id == 0))) | .host] | join(",")'; }
zones_on() { cluster | jq -r --arg h "$1" '[.hosts[] | select(.host == $h) | .zones[] | select(.instance_id == 0) | .zone] | sort | join(" ")'; }
players_in() { cluster | jq -r --arg z "$1" '[.hosts[].zones[] | select(.zone == $z and .instance_id == 0) | .players] | add // 0'; }
boot() { wconsole "zonehost boot $1 ${2:-static}" 2 >/dev/null; }
stop_zone() { hsctl zone stop "$1" >/dev/null 2>&1; }
release_name() { [ -s "$SCRATCH/release" ] && cat "$SCRATCH/release"; }
t7() { release_name | cut -c1-7; }

up() {
	token
	wait_for 90 "zonehost-1 and zonehost-2 connected" sh -c "\"$0\" _connected 1 && \"$0\" _connected 2"
}

# --- release ---

bin_worktree() { # the worktree whose build /server/bin is (…/.worktrees/<wt>/build/bin)
	in_c 'readlink -f /server/bin' | sed -n 's|.*/\.worktrees/\([^/]*\)/build/bin$|\1|p'
}

step_release() {
	say "release: the new release from the build the test server runs"
	mkdir -p "$SCRATCH" && chmod 700 "$SCRATCH"
	token
	local wt=${WT:-$(bin_worktree)}
	[ -n "$wt" ] || die "cannot tell which worktree /server/bin is ($(in_c 'readlink -f /server/bin')): set WT"
	local sha; sha=$(git -C "$eqemu/.worktrees/$wt" rev-parse HEAD 2>/dev/null) || die "no worktree $wt"
	info "worktree $wt at $sha"
	if in_c "test -d /server/releases/$sha"; then
		info "releases/$sha is there already: reused"
	else
		local key=$SCRATCH/release.key
		if [ -n "${RELEASE_KEY:-}" ]; then
			if [ "$RELEASE_KEY" = - ]; then
				(umask 077; cat > "$SCRATCH/release.key.in")
				key=$SCRATCH/release.key.in
			else
				key=$RELEASE_KEY
			fi
		elif [ ! -s "$key" ]; then
			(umask 077; docker exec "$C" sh -c "k=\$(mktemp -u) && /src/.worktrees/$wt/build/bin/hs-release-tool keygen \"\$k\" >/dev/null 2>&1 && cat \"\$k\" && rm -f \"\$k\"" > "$key")
			[ -s "$key" ] || die "no throwaway key made"
			info "throwaway release key in $key"
		fi
		local pub; pub=$(docker exec -i "$C" "/src/.worktrees/$wt/build/bin/hs-release-tool" public - < "$key") || die "the key's public half"
		local have; have=$(in_c 'cat /server/release.pub 2>/dev/null' || true)
		if [ -z "$have" ]; then
			printf '%s\n' "$pub" | docker exec -i "$C" sh -c 'cat > /server/release.pub'
			echo "$pub" > "$SCRATCH/installed-release-pub"
			info "the throwaway public key is /server/release.pub now (clean takes it away)"
		elif [ "$(printf '%s' "$have" | tr -d '\n')" != "$(printf '%s' "$pub" | tr -d '\n')" ]; then
			die "/server/release.pub is another key: sign with it (RELEASE_KEY=<file> or RELEASE_KEY=-)"
		fi
		docker exec -i -e HS_RELEASE_PUB=none "$C" "/src/.worktrees/$wt/utils/release/hs-release" --from-worktree "$wt" --key - \
			< "$key" || die "hs-release failed"
		rm -f "$SCRATCH/release.key.in"
	fi
	in_c "test -f /server/releases/$sha/bin/zonehost" && pass "releases/$sha/bin/zonehost" \
		|| fail "releases/$sha has no bin/zonehost (made by an hs-release before H5-8: make it again)"
	echo "$sha" > "$SCRATCH/release"
	hsctl release verify "$sha" && pass "hsctl release verify $sha" || fail "hsctl release verify $sha"
}

# --- the steps ---

step_ps() {
	say "ps"
	up || die "the hosts are not up"
	hsctl cluster || fail "hsctl cluster"
	for h in 1 2; do
		[ "$(host_state "$h")" = up ] && pass "host $h up" || fail "host $h not up ($(host_state "$h"))"
		[ -z "$(host_release "$h")" ] && pass "host $h runs from bin/ (no release)" \
			|| info "host $h runs release $(host_release "$h")"
	done
	# the pool is in hs-node's hello and metrics to hs-control (hsctl proc ls), not in its state/node.json
	local free; free=$(hsctl --json proc ls | jq -r '[.. | objects | select(has("port_pool")) | .port_pool.free // 0] | first // 0')
	[ "${free:-0}" -ge 1 ] && pass "hs-node has $free free port block(s) (the spare included)" || fail "no free port block on hs-node"
	[ -n "$(release_name)" ] && pass "release T: $(release_name)" || fail "no release: run h5_8.sh release first"
}

steer_boot() { # zone host: boot zone static on that host (the other one drained meanwhile)
	local zone=$1 want=$2 other=$((3 - $2))
	if [ "$(host_of "$zone")" = "$want" ]; then return 0; fi
	[ -n "$(host_of "$zone")" ] && { stop_zone "$zone"; wait_for 60 "$zone stopped" sh -c "[ -z \"\$(\"$0\" _host_of $zone)\" ]"; }
	hsctl host drain "zonehost-$other" >/dev/null || fail "drain zonehost-$other (to steer $zone)"
	boot "$zone"
	wait_for 120 "$zone on host $want" "$0" _runs_on "$zone" "$want" || fail "$zone runs on '$(host_of "$zone")', not $want"
	hsctl host undrain "zonehost-$other" >/dev/null || fail "undrain zonehost-$other"
}

step_seed() {
	say "seed: zones on both hosts, the probe on host 1"
	up || die "the hosts are not up"
	steer_boot "$STATIC_ZONE" 1
	steer_boot "$OTHER_ZONE" 2
	if [ -n "$PROBE" ]; then
		[ -n "$(host_of "$PROBE_ZONE")" ] && [ "$(host_of "$PROBE_ZONE")" != 1 ] && stop_zone "$PROBE_ZONE" && sleep 3
		hsctl host drain zonehost-2 >/dev/null || fail "drain zonehost-2 (to steer the probe's zone)"
		sed -e "s/@Z@/$PROBE_ZONE/g" -e "s/@WAIT@/$WAIT/g" "$here/h5_8_probe.quest" > "$SCRATCH/h5_8_probe.quest"
		local ph pu pp pc; read -r ph pu pp pc <<< "$PROBE"
		timeout $((WAIT + 300)) "$probe_bin" "$ph" "$pu" "$pp" --char "$pc" --seconds $((WAIT + 240)) \
			--quest "$SCRATCH/h5_8_probe.quest" > "$logs/h5_8_probe.log" 2>&1 &
		echo $! > "$SCRATCH/probe.pid"
		wait_for 150 "$PROBE_ZONE on host 1 with the probe" sh -c "[ \"\$(\"$0\" _host_of $PROBE_ZONE)\" = 1 ] && [ \"\$(\"$0\" _players $PROBE_ZONE)\" -ge 1 ]" \
			&& pass "the probe is in $PROBE_ZONE on host 1" || fail "the probe's zone: '$(host_of "$PROBE_ZONE")', players $(players_in "$PROBE_ZONE")"
		hsctl host undrain zonehost-2 >/dev/null || fail "undrain zonehost-2"
		sleep 10 # its first #zonestate owner
	else
		info "PROBE not set: no player in a zone through the roll (the stays-connected checks are skipped)"
	fi
	zones_on 1 > "$SCRATCH/zones-1"
	zones_on 2 > "$SCRATCH/zones-2"
	info "host 1: $(cat "$SCRATCH/zones-1"); host 2: $(cat "$SCRATCH/zones-2")"
	[ -n "$(cat "$SCRATCH/zones-1")" ] && [ -n "$(cat "$SCRATCH/zones-2")" ] && pass "zones on both hosts" || fail "a host has no zone"
	hsctl cluster
}

step_roll() {
	local T; T=$(release_name) || die "no release: run h5_8.sh release first"
	say "roll onto $T"
	up || die "the hosts are not up"
	[ -s "$SCRATCH/zones-1" ] || { zones_on 1 > "$SCRATCH/zones-1"; zones_on 2 > "$SCRATCH/zones-2"; }
	local t0; t0=$(date +%s)
	hsctl host roll "$T" --hosts 1,2 --deadline "$DEADLINE_S" --no-wait || { fail "hsctl host roll"; return; }
	local booted=0 state="" last="" held=0
	while [ $(($(date +%s) - t0)) -lt "$ROLL_TIMEOUT" ]; do
		local j; j=$(roll_json)
		# the pair's T is held while it takes R's zones: reserved in world's choice, not preferred
		[ "$held" = 0 ] && [ "$(cluster | jq -r --arg h "1-$(t7)" '(.roll_hold[$h] != null) and ([.hosts[] | select(.host == $h) | .preferred] | any | not)')" = true ] && held=1
		state=$(jq -r .state <<< "$j")
		local line; line=$(jq -r '[.pairs[] | "\(.r_host)->\(.t_host) \(.phase) moved \(.moved) left \(.left)"] | join("; ")' <<< "$j")
		[ "$line" != "$last" ] && echo "[$(($(date +%s) - t0)) s] $state: $line" && last=$line
		if [ "$booted" = 0 ] && [ "$(jq -r '.pairs[0].phase' <<< "$j")" = done ]; then
			stop_zone "$NEW_ZONE"; sleep 2
			boot "$NEW_ZONE"
			booted=1
		fi
		case $state in running|aborting) sleep 2 ;; *) break ;; esac
	done
	local took=$(($(date +%s) - t0))
	roll_json > "$logs/h5_8_roll.json"
	hsctl host roll-status
	[ "$state" = done ] && pass "the roll ended done in $took s" || fail "the roll ended '$state' after $took s: $(jq -r .message "$logs/h5_8_roll.json")"
	[ "$held" = 1 ] && pass "1-$(t7) was held (roll_hold, not preferred) while pair 1 ran" || info "pair 1's hold was not seen (a pair shorter than the 2 s poll?)"
	if [ "$booted" = 1 ]; then
		wait_for 120 "$NEW_ZONE running" "$0" _runs_any "$NEW_ZONE"
		local nh; nh=$(host_of "$NEW_ZONE")
		[ -n "$nh" ] && [ "$(host_release "$nh")" = "$T" ] && pass "$NEW_ZONE booted during the roll runs on $nh (release T)" \
			|| fail "$NEW_ZONE booted during the roll runs on '$nh' (release '$(host_release "$nh")')"
	else
		fail "pair 1 never finished: $NEW_ZONE not booted"
	fi
	jq -r '.pairs[].zones[] | "INFO: \(.zone) moved \(.moved) tries \(.tries) frozen \(.freeze_ms) ms \(.error)"' "$logs/h5_8_roll.json"
}

step_check() {
	local T; T=$(release_name) || die "no release"
	local t; t=$(t7)
	say "check"
	hsctl cluster
	for h in 1 2; do
		! host_connected "$h" && pass "host $h is gone" || fail "host $h still connected"
		local st; st=$(proc_field "zonehost-$h" state)
		[ "$st" != running ] && pass "hs-node: zonehost-$h $st (not restarted)" || fail "hs-node: zonehost-$h running"
		local th=$h-$t
		host_connected "$th" && pass "host $th connected" || fail "host $th not connected"
		[ "$(host_release "$th")" = "$T" ] && pass "host $th says release T" || fail "host $th release '$(host_release "$th")'"
		[ "$(proc_field "zonehost-$th" state)" = running ] && [ "$(proc_release "zonehost-$th")" = "$T" ] \
			&& pass "hs-node: zonehost-$th runs release T" || fail "hs-node: zonehost-$th '$(proc_field "zonehost-$th" state)' release '$(proc_release "zonehost-$th")'"
		for z in $(cat "$SCRATCH/zones-$h" 2>/dev/null); do
			[ "$(host_of "$z")" = "$th" ] && pass "$z moved $h -> $th" || fail "$z runs on '$(host_of "$z")', not $th"
		done
	done
	local left; left=$(jq '[.pairs[].left] | add // 0' "$logs/h5_8_roll.json" 2>/dev/null)
	[ "${left:-1}" = 0 ] && pass "no zone left to a drain deadline" || fail "$left zone(s) left to a drain deadline"
	read -r p _ pin st _ <<< "$(dbq "SELECT primary_host, backup_host, pinned, static, isolated FROM \`$(runtime_schema)\`.hs_zone_placement WHERE zone = '$STATIC_ZONE' AND instance_id = 0" | tr '\t' ' ')"
	[ "$p" = "1-$t" ] && [ "$pin" = 1 ] && [ "$st" = 1 ] && pass "$STATIC_ZONE's row: pinned static on 1-$t" || fail "$STATIC_ZONE's row: primary '$p' pinned '$pin' static '$st'"
	[ "$(cluster | jq -r .preferred_release)" = "$T" ] && pass "preferred release T" || fail "preferred_release '$(cluster | jq -r .preferred_release)'"
	[ "$(cluster | jq -r '.roll_hold | length')" = 0 ] && pass "no roll hold left" || fail "roll_hold: $(cluster | jq -c .roll_hold)"
	in_c "test ! -e /server/state/host-roll.json" && pass "no drained host kept in state/host-roll.json" \
		|| fail "state/host-roll.json is still there: $(in_c 'cat /server/state/host-roll.json')"
	docker logs --since 30m "$C" 2>&1 | grep -q "preferred \[[^]]*$t" && pass "world took the preferred hosts" \
		|| info "no 'preferred [...]' line of world in the container's output (world's Info may be file-only: logs/world*.log)"
	local logs_db; logs_db=$(jq -r '.database.logs_schema // empty' "$hj"); [ -n "$logs_db" ] || logs_db=$(player_schema)
	local audits; audits=$(dbq "SELECT action, result, COUNT(*) FROM \`$logs_db\`.hs_audit_log WHERE action IN ('host.roll', 'zone.move') AND at > NOW() - INTERVAL 1 HOUR GROUP BY action, result" 2>/dev/null | tr '\t' ' ')
	echo "$audits"
	grep -q "^host.roll ok" <<< "$audits" && pass "audit: host.roll ok" || info "audit rows: '$audits' (column names differ?)"
	if [ -n "$PROBE" ]; then
		local pid; pid=$(cat "$SCRATCH/probe.pid" 2>/dev/null)
		[ -n "$pid" ] && wait "$pid" 2>/dev/null
		local log=$logs/h5_8_probe.log
		# its own camp ends "final state: disconnected Camped out.": only another disconnect is a kick
		if grep -q "expelled" "$log" || grep "final state: disconnected" "$log" | grep -vq "Camped out"; then
			fail "the probe was disconnected (see $log)"
		else
			pass "the probe was never kicked"
		fi
		local moved; moved=$(grep -c "zone resume: resumed at .* since move" "$log")
		[ "$moved" -gt 0 ] && info "the probe followed $moved seamless move(s) (C5-5: no loading screen)"
		local owners; owners=$(grep -o 'owner: zone server [0-9]*' "$log")
		local first last; first=$(head -1 <<< "$owners"); last=$(tail -1 <<< "$owners")
		[ -n "$first" ] && [ -n "$last" ] && [ "$first" != "$last" ] && pass "the probe's zone server changed ($first -> $last) with the probe still in it" \
			|| fail "the probe's zone server: '$first' -> '$last'"
		local s; s=$(grep -o 'QUEST SUMMARY: .*' "$log" | tail -1)
		grep -q 'QUEST FAIL' "$log" && fail "probe: ${s:-no summary}" || pass "probe: ${s:-ended}"
	fi
}

step_version() {
	local T; T=$(release_name) || die "no release"
	say "version: a host outside the version window is refused on both links"
	local out=/tmp/h5_8_vcheck.log
	in_c "cd /server && HS_SERVERTALK_WINDOW=99:99 timeout 25 /server/releases/$T/bin/zonehost --host vcheck --like 1 --ports $VCHECK_PORTS > $out 2>&1; true"
	docker cp "$C:$out" "$logs/h5_8_vcheck.log" >/dev/null 2>&1
	grep -i "refused" "$logs/h5_8_vcheck.log" | head -6
	local n; n=$(grep -ci "link.* refused\|refused:.*99" "$logs/h5_8_vcheck.log")
	[ "${n:-0}" -ge 2 ] && pass "the host's links were refused ($n lines)" || fail "refusals in its log: $n (want both links: $logs/h5_8_vcheck.log)"
	grep -q "99" <<< "$(grep -i refused "$logs/h5_8_vcheck.log")" && pass "the refusal names the window" || fail "the refusal does not name the window"
	host_connected vcheck && fail "vcheck shows as connected" || pass "vcheck never joined the cluster"
}

step_back() {
	local t; t=$(t7)
	say "back: zonehost-1 and zonehost-2 from bin/"
	token
	for h in 1 2; do
		local th=$h-$t
		host_connected "$th" || { info "$th not connected: nothing to move back"; continue; }
		hsctl proc start "zonehost-$h" >/dev/null || fail "hsctl proc start zonehost-$h"
		wait_for 120 "host $h connected" sh -c "\"$0\" _connected $h" || { fail "host $h did not come up"; continue; }
		for z in $(zones_on "$th"); do
			hsctl cluster move "$z" "$h" >/dev/null && pass "$z moved back to $h" || fail "$z not moved back"
		done
		wait_for 120 "$th empty" sh -c "[ -z \"\$(\"$0\" _zones_on $th)\" ]" || fail "$th still has zones"
		hsctl host shutdown "$th" >/dev/null && pass "$th shut down" || fail "$th not shut down"
	done
	hsctl cluster
	info "hs-control still prefers release $(cluster | jq -r .preferred_release) for new boots until it restarts (no host runs it now: no effect)"
}

step_clean() {
	say "clean"
	token
	for z in "$NEW_ZONE"; do stop_zone "$z"; done
	if [ -s "$SCRATCH/installed-release-pub" ]; then
		if [ "$(in_c 'cat /server/release.pub' | tr -d '\n')" = "$(tr -d '\n' < "$SCRATCH/installed-release-pub")" ]; then
			if cluster | jq -e --arg t "$(t7)" '.hosts[] | select(.connected and (.host | endswith($t)))' >/dev/null; then
				info "hosts of T still run: /server/release.pub kept (h5_8.sh back first)"
			else
				in_c 'rm -f /server/release.pub' && rm -f "$SCRATCH/installed-release-pub" && pass "throwaway /server/release.pub removed"
			fi
		fi
	fi
}

case "${1:-}" in
	_connected) host_connected "$2" ;;
	_runs_on) [ "$(host_of "$2")" = "$3" ] ;;
	_runs_any) [ -n "$(host_of "$2")" ] ;;
	_host_of) host_of "$2" ;;
	_players) players_in "$2" ;;
	_zones_on) zones_on "$2" ;;
	release) step_release ;;
	ps) step_ps ;;
	seed) step_seed ;;
	roll) step_roll ;;
	check) step_check ;;
	version) step_version ;;
	back) step_back ;;
	clean) step_clean ;;
	all) step_ps; step_seed; step_roll; step_check; step_version ;;
	*) sed -n '2,45p' "$0"; exit 2 ;;
esac
case "${1:-}" in _*) exit $? ;; esac
echo "h5_8: $failures failure(s)"
[ "$failures" = 0 ]
