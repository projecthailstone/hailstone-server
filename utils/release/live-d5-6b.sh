#!/usr/bin/env bash
# D5-6b's live test on the test server (hot-patch-ops.md 7.2 phases 3-6, 7.6, 4.5; step5-plan.md wave 16): a deploy
# through the canary. `hsctl deploy start` runs T's expand (a world one-shot of T), holds content publishes, starts a
# zone host of T on the spare block, moves the canary zone there (S5-17) and watches it; a forced canary failure rolls
# back on its own, a clean canary waits at the roll (D5-6c) and a manual rollback takes it back. Publishes that make a
# registry version are refused while the hold is there. Run by the integrator on the host after installing the merged
# build (hs-control with HAILSTORM_BUILD_ID set, world, zonehost, hsctl; custom migration 38 applied: world's boot
# migration or `world database:updates` makes hs_content_holds), in this order:
#
#   live-d5-6b.sh ps        the zone hosts run one release R (a host on bin/ has none: run H5-8's live test first,
#                           h5_8.sh release + all, so they run releases/<sha>); a free port block; the canary zone
#                           (CANARY, default qeynos) runs on a host of R (booted when it does not)
#   live-d5-6b.sh release   T: a dev release of the same worktree (`hs-release --dev WT`), signed as h5_8.sh signs
#                           (RELEASE_KEY, else H5-8's throwaway key in ../scratch-h5-8, else a new throwaway one whose
#                           public half is installed only when the server has none). deploy.allow_dev is set in
#                           hailstorm.json (hs-control reads it at each plan; `clean` puts the file back). TO=<release>
#                           uses an existing release instead
#   live-d5-6b.sh fail      a canary failure: deploy start with --hold-publishes --canary-minutes 10; at canary/watch
#                           the hold is there, then the T host is killed (kill -9): the deploy rolls back on its own
#                           (rolled_back, the reason names the canary), the hold is gone, the T host is stopped, the
#                           canary zone is running on R, the audit has deploy.rollback
#   live-d5-6b.sh ok        a clean canary: deploy start --hold-publishes --canary-minutes CANARY_MIN (2); at
#                           canary/watch the hold is there and (HOLD_SPELL set) a spell edit is refused by `hsctl content
#                           apply` with "held by deploy"; hs-control is restarted during the canary (kill -TERM; hs-node
#                           brings it back): the deploy goes on from its steps (same T host pid, the hold kept, no
#                           second start); the canary passes and waits at the roll (paused, "waiting": "roll"; resume
#                           answers 501); then `hsctl deploy rollback`: the zone back on R, the T host stopped, the hold
#                           gone, (HOLD_SPELL) the edit applies now and is put back
#   live-d5-6b.sh policy    (POLICY_EDIT and POLICY_UNDO set: SQL on the content database that changes one
#                           hs_client_policy row and puts it back) a policy-only publish goes through while a deploy
#                           holds publishes (hot-patch-ops.md 4.5 question 10: policy rows make no registry version)
#   live-d5-6b.sh clean     an active deploy of this test aborted; hailstorm.json put back; the throwaway
#                           /server/release.pub removed when this script installed it
#   live-d5-6b.sh all       ps, release, fail, ok, policy
#
# Environment: C (default hailstorm-server), DB_CONTAINER (hailstorm-db), TS (the test-server folder beside eqemu),
# HSCTL_URL (default http://<the container's address>:3010), OWNER (the owner the API token is made for), WT (the
# worktree of /server/bin), RELEASE_KEY, TO, CANARY (qeynos), CANARY_MIN (2), PLAN_ARGS (extra deploy flags, default
# --cold-ok: zones outside zone hosts only matter at the roll, D5-6c), HOLD_SPELL (a spells_new id whose name gets
# " d5-6b" for the held-publish check, put back after; unset: that check is skipped), POLICY_EDIT / POLICY_UNDO (for
# `policy`; unset: skipped), TIMEOUT (600 s per wait).
# Secrets: the API token is made with `hs-control admin:token` (1 day) and kept in a mode-0600 file under $SCRATCH
# (default ../scratch-d5-6b beside test-server); no password or key is printed.
set -uo pipefail

here=$(cd "$(dirname "$0")" && pwd -P)
eqemu=$(cd "$here/../.." && pwd -P)
case "$eqemu" in */.worktrees/*) eqemu=${eqemu%%/.worktrees/*} ;; esac
top=$(cd "$eqemu/.." && pwd -P)
TS=${TS:-$top/test-server}
SCRATCH=${SCRATCH:-$top/scratch-d5-6b}
C=${C:-hailstorm-server}
DB_CONTAINER=${DB_CONTAINER:-hailstorm-db}
CANARY=${CANARY:-qeynos}
CANARY_MIN=${CANARY_MIN:-2}
PLAN_ARGS=${PLAN_ARGS:---cold-ok}
TIMEOUT=${TIMEOUT:-600}
console_py=$eqemu/utils/hosts/smoke/world_console.py
[ -f "$console_py" ] || console_py=$here/../hosts/smoke/world_console.py
hj=$TS/runtime/hailstorm.json

failures=0
say() { echo "== $*"; }
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; failures=$((failures + 1)); }
info() { echo "INFO: $*"; }
die() { echo "live-d5-6b: $*" >&2; exit 2; }
command -v jq >/dev/null || die "needs jq"

in_c() { docker exec "$C" sh -c "$1"; }
node_status() { docker exec "$C" /server/bin/hs-node status 2>/dev/null; }
proc_field() { node_status | jq -r --arg n "$1" --arg f "$2" '.processes[] | select(.spec.name == $n) | .[$f] // empty'; }
wconsole() { docker exec -i "$C" python3 - "$1" --port 9000 --wait "${2:-2}" < "$console_py"; }
dbq() { docker exec "$DB_CONTAINER" sh -c 'mariadb -N -u"$MARIADB_USER" -p"$MARIADB_PASSWORD" "$MARIADB_DATABASE" -e "$1"' sh "$1"; }
content_schema() {
	local s; s=$(jq -r '.server.content_database.db // empty' "$TS/runtime/eqemu_config.json")
	[ -n "$s" ] || s=$(jq -r '.server.database.db' "$TS/runtime/eqemu_config.json")
	echo "$s"
}
cq() { dbq "USE \`$(content_schema)\`; $1"; }

token() {
	mkdir -p "$SCRATCH" && chmod 700 "$SCRATCH"
	if [ ! -s "$SCRATCH/.token" ]; then
		local owner=${OWNER:-}
		[ -n "$owner" ] || owner=$(dbq "SELECT name FROM hs_admin_accounts WHERE role='owner' AND disabled=0 ORDER BY id LIMIT 1" 2>/dev/null)
		[ -n "$owner" ] || die "no owner account found: set OWNER"
		(umask 077; docker exec -w /server "$C" /server/bin/hs-control admin:token "$owner" --name d5-6b-live --expires 1d 2>/dev/null \
			| sed -n 's/^Token: //p' > "$SCRATCH/.token")
		[ -s "$SCRATCH/.token" ] || die "no API token made (hs-control admin:token)"
	fi
}
hsctl_url() { [ -n "${HSCTL_URL:-}" ] && echo "$HSCTL_URL" || echo "http://$(docker exec "$C" hostname -i | awk '{print $1}'):3010"; }
hsctl() { docker exec -e HSCTL_TOKEN="$(cat "$SCRATCH/.token")" -e HSCTL_URL="$(hsctl_url)" -w /server "$C" /server/bin/hsctl "$@"; }
cluster() { hsctl --json cluster; }
host_of() { cluster | jq -r --arg z "$1" '[.hosts[] | select(.connected and (.zones | any(.zone == $z and .instance_id == 0 and .state == "running"))) | .host] | join(",")'; }
only_on() { [ -n "$2" ] && [ "$(host_of "$1")" = "$2" ]; }
r_release() { cluster | jq -r '[.hosts[] | select(.connected and (.isolation | not)) | .release // ""] | unique | if length == 1 then .[0] else "" end'; }
status() { hsctl --json deploy status "$1"; }
live() { status "$1" | jq -r "$2"; }
holds() { status "$1" | jq -r '[.publish_holds[]? | .deploy_id] | map(tostring) | join(",")'; }
wait_for() { # seconds, what, command...
	local secs=$1 what=$2; shift 2
	for _ in $(seq 1 "$secs"); do
		if "$@" >/dev/null 2>&1; then return 0; fi
		sleep 1
	done
	echo "timed out waiting for $what" >&2
	return 1
}
at_step() { [ "$(live "$1" '.live.current | if . then "\(.phase)/\(.target)" else "" end')" = "$2" ]; }
in_state() { [ "$(live "$1" '.live.state // .state')" = "$2" ]; }
t_release() { [ -s "$SCRATCH/to" ] && cat "$SCRATCH/to"; }
active_id() { hsctl --json deploy ls --limit 5 | jq -r '[.deploys[] | select(.active == true or .state == "running" or .state == "paused" or .state == "rolling_back") | select(.dry_run | not) | .id] | first // empty'; }

# --- ps ---

step_ps() {
	say "ps"
	token
	hsctl cluster || fail "hsctl cluster"
	local r; r=$(r_release)
	[ -n "$r" ] || die "the zone hosts do not run one release (a host on bin/ has none): run utils/hosts/smoke/h5_8.sh release and all first"
	pass "the zone hosts run release R = $r"
	echo "$r" > "$SCRATCH/from"
	local free; free=$(hsctl --json proc ls | jq -r '[.. | objects | select(has("port_pool")) | .port_pool.free // 0] | first // 0')
	[ "${free:-0}" -ge 1 ] && pass "hs-node has $free free port block(s)" || fail "no free port block on hs-node (the T host needs one)"
	if [ -z "$(host_of "$CANARY")" ]; then
		info "$CANARY is not running: booting it static"
		wconsole "zonehost boot $CANARY static" 2 >/dev/null || true
		wait_for 120 "$CANARY to boot" sh -c "[ -n \"\$(\"$0\" _host_of $CANARY)\" ]" || true
	fi
	local h; h=$(host_of "$CANARY")
	[ -n "$h" ] && pass "the canary $CANARY runs on $h" || fail "$CANARY does not run on a zone host"
	dbq "SELECT 1" >/dev/null 2>&1 || info "the database container answers no query (DB_CONTAINER=$DB_CONTAINER)"
	[ "$(cq "SHOW TABLES LIKE 'hs_content_holds'")" = hs_content_holds ] && pass "migration 38: hs_content_holds is in the content database" \
		|| fail "no hs_content_holds in $(content_schema): world database:updates (custom migration 38)"
}

# --- release T ---

bin_worktree() { in_c 'readlink -f /server/bin' | sed -n 's|.*/\.worktrees/\([^/]*\)/build/bin$|\1|p'; }

allow_dev() {
	if [ "$(jq -r '.deploy.allow_dev // false' "$hj")" = true ]; then
		return 0
	fi
	[ -s "$SCRATCH/hailstorm.json.orig" ] || cp -p "$hj" "$SCRATCH/hailstorm.json.orig"
	local tmp; tmp=$(mktemp "$SCRATCH/hj.XXXXXX")
	jq '.deploy = ((.deploy // {}) + {allow_dev: true})' "$hj" > "$tmp" && cat "$tmp" > "$hj" && rm -f "$tmp"
	info "deploy.allow_dev set in $hj (clean puts the file back)"
}

step_release() {
	say "release: T"
	token
	if [ -n "${TO:-}" ]; then
		echo "$TO" > "$SCRATCH/to"
	else
		local wt=${WT:-$(bin_worktree)}
		[ -n "$wt" ] || die "cannot tell which worktree /server/bin is: set WT"
		local key=$SCRATCH/release.key
		if [ -n "${RELEASE_KEY:-}" ]; then
			if [ "$RELEASE_KEY" = - ]; then (umask 077; cat > "$SCRATCH/release.key.in"); key=$SCRATCH/release.key.in; else key=$RELEASE_KEY; fi
		elif [ -s "$top/scratch-h5-8/release.key" ]; then
			key=$top/scratch-h5-8/release.key
		elif [ ! -s "$key" ]; then
			(umask 077; docker exec "$C" sh -c "k=\$(mktemp -u) && /src/.worktrees/$wt/build/bin/hs-release-tool keygen \"\$k\" >/dev/null 2>&1 && cat \"\$k\" && rm -f \"\$k\"" > "$key")
			[ -s "$key" ] || die "no throwaway key made"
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
		local before after
		before=$(in_c 'ls -1 /server/releases' | sort)
		docker exec -i -e HS_RELEASE_PUB=none "$C" "/src/.worktrees/$wt/utils/release/hs-release" --dev "$wt" --key - < "$key" \
			|| die "hs-release --dev failed"
		rm -f "$SCRATCH/release.key.in"
		after=$(in_c 'ls -1 /server/releases' | sort)
		comm -13 <(echo "$before") <(echo "$after") | grep -- '-dev-' | tail -1 > "$SCRATCH/to"
		[ -s "$SCRATCH/to" ] || die "no new dev release in /server/releases"
		allow_dev
	fi
	local t; t=$(t_release)
	pass "release T: $t"
	in_c "test -x /server/releases/$t/bin/world && test -x /server/releases/$t/bin/zonehost" && pass "T has bin/world and bin/zonehost" \
		|| fail "releases/$t lacks bin/world or bin/zonehost"
	hsctl release verify "$t" && pass "hsctl release verify $t" || fail "hsctl release verify $t"
}

start_deploy() { # extra flags...; prints the id
	local from to out id
	from=$(cat "$SCRATCH/from"); to=$(t_release)
	[ -n "$to" ] || die "no T: run release first"
	# shellcheck disable=SC2086
	out=$(hsctl --json deploy start "$to" --from "$from" --canary "$CANARY" $PLAN_ARGS "$@" 2>&1)
	id=$(echo "$out" | jq -r '.id // empty' 2>/dev/null)
	if [ -z "$id" ]; then
		echo "$out" >&2
		return 1
	fi
	echo "$id" > "$SCRATCH/deploy"
	echo "$id"
}

t_pid() { proc_field "zonehost-$1" pid; }

# --- the canary fails ---

step_fail() {
	say "fail: a canary failure rolls back on its own"
	token
	local id t_host pid
	id=$(start_deploy --hold-publishes --canary-minutes 10) || { fail "deploy start refused"; return; }
	pass "deploy $id started"
	wait_for "$TIMEOUT" "deploy $id at canary/watch" at_step "$id" canary/watch \
		|| { fail "deploy $id never reached the canary: $(live "$id" '.live.message')"; hsctl deploy status "$id"; return; }
	hsctl deploy status "$id" || fail "cannot display deploy $id"
	t_host=$(live "$id" '.live.t_host')
	# Metrics from the old host can still list the source until its next report.
	wait_for 30 "$CANARY only on $t_host" only_on "$CANARY" "$t_host" ||
		{ fail "$CANARY on $(host_of "$CANARY"), expected only $t_host"; return; }
	pass "$CANARY runs on the T host $t_host"
	[ "$(holds "$id")" = "$id" ] && pass "publishes held by deploy $id" || fail "no publish hold of deploy $id ($(holds "$id"))"
	status "$id" | jq -e '.steps[] | select(.phase == "expand" and .state == "done")' >/dev/null \
		&& pass "expand ran (a world one-shot of T)" || fail "no expand step done"
	# A host can finish moving before placement has assigned a backup. Exercise the failure
	# after the new stream opens, and confirm the process still belongs to this canary.
	local backup_pid log first attempt
	for attempt in {1..30}; do
		backup_pid=$(cluster | jq -er --arg z "$CANARY" --arg h "$t_host" '
		[.hosts[] | select(.connected and .host == $h) | .zones[]
		 | select(.zone == $z and .instance_id == 0) | .backup][0] as $b |
		.hosts[] | select(.connected and .host == $b) | .pid') || backup_pid=
		[[ "$backup_pid" =~ ^[1-9][0-9]+$ ]] && break
		[ "$attempt" != 30 ] || { fail "no backup for the canary"; return; }
		sleep 1
	done
	log=/server/logs/zone/zone_$backup_pid.log
	first=$(docker exec "$C" wc -l "$log" | awk '{print $1}') || { fail "cannot read $log"; return; }
	for attempt in {1..25}; do
		if docker exec "$C" tail -n "+$((first+1))" "$log" |
			grep -F "HS_COPY side=backup zone=$CANARY@0 from=$t_host " | grep ' good=1 '; then break; fi
		[ "$attempt" != 25 ] || { fail "no fresh backup for the canary"; return; }
		sleep 1
	done
	[ -n "$t_host" ] && [ "$(host_of "$CANARY")" = "$t_host" ] && at_step "$id" canary/watch ||
		{ fail "the canary is no longer on T"; return; }
	pid=$(t_pid "$t_host")
	[[ "$pid" =~ ^[1-9][0-9]+$ ]] || { fail "no pid of zonehost-$t_host"; return; }
	info "kill -9 zonehost-$t_host (pid $pid)"
	in_c "test \"\$(cat /proc/$pid/comm)\" = zonehost && kill -9 $pid" || { fail "could not stop the test host"; return; }
	wait_for 180 "deploy $id rolled back" in_state "$id" rolled_back \
		|| { fail "deploy $id did not roll back: $(live "$id" '.live.state // .state') $(live "$id" '.live.message')"; hsctl deploy status "$id"; return; }
	hsctl deploy status "$id" || fail "cannot display deploy $id"
	pass "deploy $id rolled back on its own"
	live "$id" '.live.rollback_reason // ""' | grep -q 'canary failed' && pass "the reason names the canary: $(live "$id" '.live.rollback_reason')" \
		|| fail "rollback reason: $(live "$id" '.live.rollback_reason')"
	[ -z "$(holds "$id")" ] && pass "the publish hold is gone" || fail "a hold is left: $(holds "$id")"
	[ "$(cq "SELECT COUNT(*) FROM hs_content_holds")" = 0 ] && pass "hs_content_holds is empty" || fail "hs_content_holds has rows"
	local st; st=$(proc_field "zonehost-$t_host" state)
	[ "$st" != running ] && pass "zonehost-$t_host is $st" || fail "zonehost-$t_host still runs"
	cluster | jq -e --arg z "$CANARY" --arg r "$(cat "$SCRATCH/from")" '
		any(.hosts[]; .connected and .release == $r and any(.zones[];
			.zone == $z and .instance_id == 0 and .state == "running"))' >/dev/null &&
		pass "$CANARY running on R" || fail "$CANARY did not recover on R"
	local logs_db
	logs_db=$(jq -r '.database.logs_schema // empty' "$hj")
	[ -n "$logs_db" ] || logs_db=$(jq -r '.server.database.db' "$TS/runtime/eqemu_config.json")
	[ "$(dbq "SELECT COUNT(*) FROM \`$logs_db\`.hs_audit_log WHERE action='deploy.rollback' AND target_key='$id' AND result='ok'")" -ge 1 ] \
		&& pass "audit: deploy.rollback" || fail "no successful deploy.rollback audit row for $id"
	[ -z "$(active_id)" ] && pass "no deploy active" || fail "deploy $(active_id) still active"
}

held_edit() { # set|put: HOLD_SPELL's name with " d5-6b" appended, or put back
	[ -n "${HOLD_SPELL:-}" ] || return 0
	if [ "$1" = set ]; then
		cq "UPDATE spells_new SET name = CONCAT(name, ' d5-6b') WHERE id = $HOLD_SPELL AND name NOT LIKE '% d5-6b'"
	else
		cq "UPDATE spells_new SET name = LEFT(name, CHAR_LENGTH(name) - 6) WHERE id = $HOLD_SPELL AND name LIKE '% d5-6b'"
	fi
}

# --- a clean canary, a restart, the wait at the roll, the manual rollback ---

step_ok() {
	say "ok: a clean canary, hs-control restarted during it, waits at the roll, rolled back by hand"
	token
	local id t_host pid out
	id=$(start_deploy --hold-publishes --canary-minutes "$CANARY_MIN") || { fail "deploy start refused"; return; }
	pass "deploy $id started"
	wait_for "$TIMEOUT" "deploy $id at canary/watch" at_step "$id" canary/watch \
		|| { fail "deploy $id never reached the canary: $(live "$id" '.live.message')"; hsctl deploy status "$id"; return; }
	t_host=$(live "$id" '.live.t_host')
	pid=$(t_pid "$t_host")
	[ "$(holds "$id")" = "$id" ] && pass "publishes held by deploy $id" || fail "no publish hold ($(holds "$id"))"
	if [ -n "${HOLD_SPELL:-}" ]; then
		held_edit set
		out=$(hsctl content apply -m "d5-6b held" 2>&1)
		echo "$out" | grep -q "held by deploy $id" && pass "a spell edit is refused: $(echo "$out" | grep -o 'content publishes are held[^"]*' | head -1)" \
			|| fail "content apply during the hold: $out"
	else
		info "HOLD_SPELL unset: the refused publish is not tried (the unit tests cover it)"
	fi
	# hs-control restarted during the canary
	local hc; hc=$(in_c 'pgrep -x hs-control' | head -1)
	info "kill -TERM hs-control (pid $hc)"
	in_c "kill -TERM $hc"
	sleep 3
	wait_for 90 "hs-control back" sh -c "\"$0\" _health" || { fail "hs-control did not come back (start it the way the test server does)"; return; }
	pass "hs-control is back (pid $(in_c 'pgrep -x hs-control' | head -1))"
	wait_for 30 "the deploy resumed" sh -c "\"$0\" _live $id" || fail "GET deploys/$id has no live run after the restart"
	[ "$(live "$id" '.live.state')" = running ] && at_step "$id" canary/watch && pass "deploy $id goes on at canary/watch" \
		|| fail "after the restart: $(live "$id" '.live.state') at $(live "$id" '.live.current')"
	[ "$(t_pid "$t_host")" = "$pid" ] && pass "the T host was not restarted (pid $pid)" || fail "T host pid $pid -> $(t_pid "$t_host")"
	[ "$(holds "$id")" = "$id" ] && pass "the hold is kept across the restart" || fail "hold after restart: $(holds "$id")"
	[ "$(node_status | jq -r --arg n "zonehost-$t_host" '[.processes[] | select(.spec.name == $n)] | length')" = 1 ] \
		&& pass "one T host entry (nothing started twice)" || fail "T host entries: $(node_status | jq -c '[.processes[].spec.name]')"
	wait_for $((CANARY_MIN * 60 + 120)) "the canary to pass" sh -c "[ \"\$(\"$0\" _waiting $id)\" = roll ]" \
		|| { fail "the canary did not pass: $(live "$id" '.live.message')"; hsctl deploy status "$id"; return; }
	hsctl deploy status "$id" || fail "cannot display deploy $id"
	pass "the canary passed: waiting at the roll ($(live "$id" '.live.state'))"
	[ "$(host_of "$CANARY")" = "$t_host" ] && pass "$CANARY still on $t_host" || fail "$CANARY on $(host_of "$CANARY")"
	out=$(hsctl deploy resume "$id" 2>&1)
	echo "$out" | grep -q 501 && pass "resume at the roll: 501 (D5-6c)" || fail "resume: $out"
	out=$(hsctl host roll "$(t_release)" --hosts 1 --no-wait 2>&1)
	echo "$out" | grep -q 409 && pass "a host roll is refused while the deploy runs" || info "host roll: $out"
	hsctl deploy rollback "$id" --reason "d5-6b live test" || fail "deploy rollback $id"
	wait_for 300 "deploy $id rolled back" in_state "$id" rolled_back \
		|| { fail "deploy $id did not roll back: $(live "$id" '.live.message')"; hsctl deploy status "$id"; return; }
	hsctl deploy status "$id" || fail "cannot display deploy $id"
	pass "deploy $id rolled back"
	local back; back=$(host_of "$CANARY")
	[ -n "$back" ] && [ "$back" != "$t_host" ] && pass "$CANARY back on $back (R)" || fail "$CANARY on '$back'"
	[ "$(proc_field "zonehost-$t_host" state)" != running ] && pass "zonehost-$t_host stopped" || fail "zonehost-$t_host still runs"
	status "$id" | jq -e '.steps[] | select(.phase == "rollback" and .target == "retire" and .state == "skipped")' >/dev/null \
		&& pass "retire skipped (R and T have one content layout: nothing was built)" || info "retire: $(status "$id" | jq -c '.steps[] | select(.target == "retire")')"
	[ -z "$(holds "$id")" ] && pass "the hold is gone" || fail "a hold is left"
	if [ -n "${HOLD_SPELL:-}" ]; then
		out=$(hsctl content apply -m "d5-6b after the hold" 2>&1) && pass "the spell edit applies now" || fail "content apply after the hold: $out"
		held_edit put
		hsctl content apply -m "d5-6b put back" >/dev/null 2>&1 && pass "the spell edit is put back" || fail "put back: apply failed"
	fi
}

# --- policy-only publishes are not held ---

step_policy() {
	say "policy: a policy-only publish goes through during a hold"
	token
	if [ -z "${POLICY_EDIT:-}" ] || [ -z "${POLICY_UNDO:-}" ]; then
		info "POLICY_EDIT / POLICY_UNDO unset: skipped (the unit tests cover MakesRegistryVersion)"
		return
	fi
	local id out
	id=$(start_deploy --hold-publishes --canary-minutes 30) || { fail "deploy start refused"; return; }
	wait_for "$TIMEOUT" "the hold" sh -c "[ \"\$(\"$0\" _holds $id)\" = $id ]" || { fail "no hold"; hsctl deploy abort "$id"; return; }
	cq "$POLICY_EDIT" || fail "POLICY_EDIT failed"
	out=$(hsctl content apply -m "d5-6b policy" 2>&1) && pass "a policy-only apply goes through during the hold" || fail "policy apply: $out"
	cq "$POLICY_UNDO" || fail "POLICY_UNDO failed"
	hsctl content apply -m "d5-6b policy put back" >/dev/null 2>&1 && pass "the policy edit is put back" || fail "put back: apply failed"
	hsctl deploy rollback "$id" --reason "d5-6b policy check" >/dev/null || fail "rollback $id"
	wait_for 300 "deploy $id rolled back" in_state "$id" rolled_back || fail "deploy $id did not roll back"
}

step_clean() {
	say "clean"
	token
	local id; id=$(active_id)
	if [ -n "$id" ]; then
		hsctl deploy rollback "$id" --reason "d5-6b clean" >/dev/null 2>&1 || true
		wait_for 300 "deploy $id rolled back" in_state "$id" rolled_back || hsctl deploy abort "$id" || true
	fi
	held_edit put
	if [ -s "$SCRATCH/hailstorm.json.orig" ]; then
		cat "$SCRATCH/hailstorm.json.orig" > "$hj" && rm -f "$SCRATCH/hailstorm.json.orig" && pass "hailstorm.json put back"
	fi
	if [ -s "$SCRATCH/installed-release-pub" ] \
		&& [ "$(in_c 'cat /server/release.pub' | tr -d '\n')" = "$(tr -d '\n' < "$SCRATCH/installed-release-pub")" ]; then
		in_c 'rm -f /server/release.pub' && rm -f "$SCRATCH/installed-release-pub" && pass "throwaway /server/release.pub removed"
	fi
	info "T ($(t_release)) stays in /server/releases (rm -rf it by hand when no process runs it)"
}

case "${1:-}" in
	_host_of) host_of "$2" ;;
	_health) hsctl --json health >/dev/null 2>&1 || hsctl --json cluster >/dev/null 2>&1 ;;
	_live) status "$2" | jq -e '.live | type == "object"' >/dev/null ;;
	_waiting) live "$2" '.live.waiting // ""' ;;
	_holds) holds "$2" ;;
	ps) step_ps ;;
	release) step_release ;;
	fail) step_fail ;;
	ok) step_ok ;;
	policy) step_policy ;;
	clean) step_clean ;;
	all) step_ps; step_release; step_fail; step_ok; step_policy ;;
	*) sed -n '2,45p' "$0"; exit 2 ;;
esac
case "${1:-}" in _*) exit $? ;; esac
echo "live-d5-6b: $failures failure(s)"
[ "$failures" = 0 ]
