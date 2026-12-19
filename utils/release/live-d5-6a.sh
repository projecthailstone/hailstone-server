#!/usr/bin/env bash
# D5-6a's live test on the test server (hot-patch-ops.md 15, D5-6a "Live"): `hsctl deploy plan` between two releases
# shows the compatibility table (4.7), and its dry run stages the target release on every supervisor (release.fetch:
# files and signature checked there) and records the dry run in hs_deploys / hs_deploy_steps. Nothing is switched:
# no process is started or stopped, <server>/current is not touched (the script checks both).
#
# Run by the integrator on the host once world and hs-control run a build with D5-6a (custom migration 20 applied:
# world's boot migration does it, or `world database:updates`). Until D5-4b the test server has no hs-node, so the
# script starts a scratch one inside the container that runs nothing: its table is empty, its port pool (7400-7449)
# only leases numbers and binds nothing, and it reaches hs-control's listener on 127.0.0.1:3011 (control.host_port).
# That node is "every supervisor" for the stage.
#
#   live-d5-6a.sh releases       the release folders in the container; picks FROM and TO (below)
#   live-d5-6a.sh node-up        the scratch hs-node (/tmp/d5-6a-node in the container), and waits for its link
#   live-d5-6a.sh verify         hsctl release verify TO: every node checks TO's files and signature
#   live-d5-6a.sh plan           hsctl deploy plan TO --from FROM: the table has all 12 rows, the dry run is recorded
#                                (deploy status shows the plan step and a stage step per node, stage ok), and nothing
#                                was switched (world's and hs-control's pids, <server>/current unchanged)
#   live-d5-6a.sh refusals       a plan of FROM onto itself is refused (release row) and hsctl exits 1; hsctl deploy
#                                start (POST deploys without dry_run) answers 501: starting comes with D5-6b
#   live-d5-6a.sh caps           world answers caps.held (client_caps is not "unknown" in the plan)
#   live-d5-6a.sh node-down      stops and removes the scratch hs-node
#   live-d5-6a.sh all            releases, node-up, verify, plan, caps, refusals, node-down
#
# Environment: C (container, default hailstorm-server), BIN (the bin folder in the container, default /server/bin),
# HSCTL_URL (hs-control's address; default http://<the container's address>:3010), FROM and TO (release folder names or 7+ hex prefixes; default: /server/current or the second newest release as FROM,
# the newest other release as TO), PLAN_ARGS (extra hsctl deploy plan flags, default --cold-ok: today's zones run
# outside zone hosts, so without it the zones row refuses), RELEASE_PUB (the scratch node's key: an absolute key file
# path inside the container, or "none" to skip signatures of unsigned test releases; default /server/release.pub), OWNER (the owner account the API token is made for; default the first owner in
# hs_admin_accounts), DB_CONTAINER (default hailstorm-db).
#
# Secrets: the API token is made with `hs-control admin:token` (1 day), kept in a mode-0600 file under
# $SCRATCH (default ../scratch-d5-6a beside test-server) and never printed.
#
# Making two releases when the test server has fewer than two (D5-1, hot-patch-ops.md 3.6): build a worktree with
# HAILSTORM_BUILD_ID=<sha12> and run, in the container, `utils/release/hs-release --from-worktree <wt>` for two commits
# (or `hs-release <ref>`); sign them with the release key, or use RELEASE_PUB=none for unsigned ones.
set -uo pipefail

here=$(cd "$(dirname "$0")" && pwd -P)
eqemu=$(cd "$here/../.." && pwd -P)
case "$eqemu" in */.worktrees/*) eqemu=${eqemu%%/.worktrees/*} ;; esac
top=$(cd "$eqemu/.." && pwd -P)
C=${C:-hailstorm-server}
BIN=${BIN:-/server/bin}
SCRATCH=${SCRATCH:-$top/scratch-d5-6a}
PLAN_ARGS=${PLAN_ARGS:---cold-ok}
DB_CONTAINER=${DB_CONTAINER:-hailstorm-db}
NODE_DIR=/tmp/d5-6a-node
failed=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; failed=1; }
die() { echo "live-d5-6a: $*" >&2; exit 2; }
say() { echo "== $*"; }
dx() { docker exec "$C" sh -c "$1"; }
command -v jq >/dev/null || die "needs jq"

token() {
	mkdir -p "$SCRATCH" && chmod 700 "$SCRATCH"
	if [ ! -s "$SCRATCH/.token" ]; then
		local owner=${OWNER:-}
		if [ -z "$owner" ]; then
			local db
			db=$(jq -r '.server.database.db' "$top/test-server/runtime/eqemu_config.json")
			owner=$(docker exec "$DB_CONTAINER" sh -c "mariadb -N -u\"\$MARIADB_USER\" -p\"\$MARIADB_PASSWORD\" $db -e \"SELECT name FROM hs_admin_accounts WHERE role='owner' AND disabled=0 ORDER BY id LIMIT 1\"" 2>/dev/null)
		fi
		[ -n "$owner" ] || die "no owner account found: set OWNER"
		(umask 077; docker exec -w /server "$C" "$BIN/hs-control" admin:token "$owner" --name d5-6a-live --expires 1d 2>/dev/null \
			| sed -n 's/^Token: //p' > "$SCRATCH/.token")
		[ -s "$SCRATCH/.token" ] || die "no API token made (hs-control admin:token)"
	fi
}
# hs-control's address: HSCTL_URL, else the container's own address (the test server's compose starts hs-control with
# --listen "$(hostname -i)", which hailstorm.json does not name, so hsctl's default 127.0.0.1:3010 finds nobody)
[ -n "${HSCTL_URL:-}" ] || HSCTL_URL="http://$(docker exec "$C" hostname -i | awk '{print $1}'):3010"
hsctl() { docker exec -e HSCTL_TOKEN="$(cat "$SCRATCH/.token")" -e HSCTL_URL="$HSCTL_URL" -w /server "$C" "$BIN/hsctl" "$@"; }

releases() { dx 'ls -1 /server/releases 2>/dev/null' | grep -E '^[0-9a-f]{40}(-dev-[0-9a-z-]+)?$'; }
current() { dx 'readlink /server/current 2>/dev/null' | xargs -r basename; }
pick() {
	local all cur
	all=$(releases)
	cur=$(current)
	if [ -z "${FROM:-}" ]; then
		if [ -n "$cur" ]; then FROM=$cur; else FROM=$(dx 'ls -1t /server/releases' | grep -E '^[0-9a-f]{40}' | sed -n 2p); fi
	fi
	if [ -z "${TO:-}" ]; then
		TO=$(dx 'ls -1t /server/releases' | grep -E '^[0-9a-f]{40}' | grep -v "^$FROM\$" | head -1)
	fi
	[ -n "$FROM" ] && [ -n "$TO" ] || die "needs two releases in /server/releases (have: $(echo "$all" | wc -l)); see the header"
}

pids() { dx 'pgrep -x world; pgrep -x hs-control' | sort | tr '\n' ' '; }

node_up() {
	dx "[ -x '$BIN/hs-node' ]" || die "no $BIN/hs-node in $C"
	if dx "[ -f $NODE_DIR/pid ] && kill -0 \$(cat $NODE_DIR/pid) 2>/dev/null"; then
		say "scratch hs-node already running"
	else
		local key_json=""
		[ -n "${RELEASE_PUB:-}" ] && [ "$RELEASE_PUB" != none ] && key_json=", \"deploy\": {\"release_key\": \"$RELEASE_PUB\"}"
		dx "rm -rf $NODE_DIR && mkdir -p $NODE_DIR/logs $NODE_DIR/state && cd $NODE_DIR &&
			ln -s /server/eqemu_config.json eqemu_config.json && ln -s /server/releases releases &&
			{ [ ! -e /server/release.pub ] || ln -s /server/release.pub release.pub; }" || die "cannot make $NODE_DIR"
		printf '{"node": {"id": "d5-6a-stage", "machine": "d5-6a", "control": ["127.0.0.1:3011"], "ports": "7400-7449", "block": 25, "spare_blocks": 1, "processes": []}%s}\n' "$key_json" \
			| docker exec -i "$C" sh -c "cat > $NODE_DIR/hailstorm.json"
		local env_pub=""
		[ -n "${RELEASE_PUB:-}" ] && [ "$RELEASE_PUB" = none ] && env_pub="HS_RELEASE_PUB=none"
		docker exec -d -w "$NODE_DIR" "$C" sh -c "echo \$\$ > $NODE_DIR/pid; exec env $env_pub '$BIN/hs-node' --state $NODE_DIR/state > $NODE_DIR/node.log 2>&1"
	fi
	for _ in $(seq 1 30); do
		if hsctl --json proc ls 2>/dev/null | jq -e '.nodes[] | select(.node == "d5-6a-stage" and .connected)' >/dev/null; then
			pass "scratch hs-node d5-6a-stage is linked to hs-control"
			return 0
		fi
		sleep 1
	done
	fail "the scratch hs-node did not link (is hs-control's listener on 127.0.0.1:3011? see $NODE_DIR/node.log)"
	dx "tail -20 $NODE_DIR/node.log" || true
	return 1
}

node_down() {
	dx "[ -f $NODE_DIR/pid ] && kill \$(cat $NODE_DIR/pid) 2>/dev/null; sleep 1; rm -rf $NODE_DIR" || true
	say "scratch hs-node stopped and removed"
}

do_verify() {
	pick
	say "hsctl release verify $TO"
	if hsctl release verify "$TO"; then pass "release verify: every node checked $TO"; else fail "release verify $TO"; fi
	hsctl --json release ls | jq -e --arg t "$TO" '.releases[] | select(.release == $t) | .verified_at != null' >/dev/null \
		&& pass "GET releases shows $TO verified" || fail "GET releases: $TO not verified"
}

do_plan() {
	pick
	local before after cur_before cur_after out id
	before=$(pids); cur_before=$(current)
	say "hsctl deploy plan $TO --from $FROM $PLAN_ARGS"
	# shellcheck disable=SC2086
	hsctl deploy plan "$TO" --from "$FROM" $PLAN_ARGS
	# shellcheck disable=SC2086
	out=$(hsctl --json deploy plan "$TO" --from "$FROM" $PLAN_ARGS)
	echo "$out" | jq '.plan | {verdict, startable, refusals}'
	local checks
	checks=$(echo "$out" | jq -r '[.plan.rows[].check] | join(",")')
	[ "$checks" = "release,servertalk,zone_state_forward,zone_state_back,client_minimum,client_caps,content_layout,db,ports,zones,canary,control" ] \
		&& pass "the plan has every row of 4.7 (and release, zones, canary)" || fail "plan rows: $checks"
	id=$(echo "$out" | jq -r '.id')
	[ "$id" != null ] && pass "dry run recorded as deploy $id" || fail "dry run not recorded: $(echo "$out" | jq -r '.warning')"
	echo "$out" | jq -e '.stage.ok and (.stage.nodes | map(select(.node == "d5-6a-stage" and .ok)) | length == 1)' >/dev/null \
		&& pass "staged on the scratch supervisor" || fail "stage: $(echo "$out" | jq -c '.stage')"
	if [ "$id" != null ]; then
		hsctl deploy status "$id"
		local st
		st=$(hsctl --json deploy status "$id")
		echo "$st" | jq -e '.state == "planned" and .dry_run and (.active | not) and (.steps[0].phase == "plan") and ([.steps[] | select(.phase == "stage")] | length >= 1)' >/dev/null \
			&& pass "deploy $id: planned, dry run, not active, plan and stage steps" || fail "deploy $id record: $(echo "$st" | jq -c '{state, dry_run, active, steps: [.steps[] | {phase, target, state}]}')"
		hsctl deploy ls --limit 3
	fi
	after=$(pids); cur_after=$(current)
	[ "$before" = "$after" ] && pass "no switch: world and hs-control pids unchanged ($after)" || fail "pids changed: [$before] -> [$after]"
	[ "$cur_before" = "$cur_after" ] && pass "no switch: /server/current unchanged (${cur_after:-none})" || fail "/server/current changed"
}

do_caps() {
	pick
	local out
	# shellcheck disable=SC2086
	out=$(hsctl --json deploy plan "$TO" --from "$FROM" $PLAN_ARGS)
	echo "$out" | jq '.plan.rows[] | select(.check == "client_caps")'
	echo "$out" | jq -e '.plan.rows[] | select(.check == "client_caps") | .result != "unknown" and (.data.sessions | type == "number")' >/dev/null \
		&& pass "world answered caps.held" || fail "client_caps unknown: is world connected to hs-control?"
}

do_refusals() {
	pick
	local out rc
	out=$(hsctl --json deploy plan "$FROM" --from "$FROM" $PLAN_ARGS); rc=$?
	echo "$out" | jq -e '.plan.rows[] | select(.check == "release") | .result == "refused"' >/dev/null && [ "$rc" = 1 ] \
		&& pass "a plan of $FROM onto itself is refused (exit $rc)" || fail "self plan: exit $rc, $(echo "$out" | jq -c '.plan.rows[0]')"
	out=$(hsctl deploy start "$TO" --from "$FROM" 2>&1); rc=$?
	echo "$out" | grep -q '501' && [ "$rc" = 1 ] \
		&& pass "hsctl deploy start (POST deploys without dry_run): 501, starting comes with D5-6b" || fail "deploy start: exit $rc: $out"
}

cmd=${1:-}; shift || true
case "$cmd" in
	releases) pick; releases; echo "FROM=$FROM"; echo "TO=$TO"; echo "current=$(current)" ;;
	node-up) token; node_up ;;
	verify) token; do_verify ;;
	plan) token; do_plan ;;
	caps) token; do_caps ;;
	refusals) token; do_refusals ;;
	node-down) node_down ;;
	all)
		token; pick; say "FROM $FROM, TO $TO"
		node_up && { do_verify; do_plan; do_caps; do_refusals; }
		node_down
		;;
	*) sed -n '2,40p' "$0"; exit 2 ;;
esac
[ "$failed" = 0 ] && echo "live-d5-6a: all passed" || echo "live-d5-6a: FAILED"
exit "$failed"
