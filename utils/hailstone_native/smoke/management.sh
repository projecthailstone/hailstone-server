#!/bin/bash
# The in-game Server Management window answered natively, live (docs/server/hailstone-native.md "Server
# Management", slice N8c). Run on the Docker host of the test server, hs-control running and connected to world,
# with ../../control/smoke/m3_env.sh's settings (HSC_CONTAINER, HSC_OWNER, needs jq). There is no playprobe verb for
# the window, so its opens and saves are made by hand in Hailstone; this script links the accounts and checks what
# each save left in hs_change_sets and hs_audit_log.
#
#   management.sh link ADMIN GAME_ACCOUNT   hs-control admin:link (GAME_ACCOUNT: login name or #ID; --none unlinks)
#   management.sh check published|submitted|denied|refused
#       published  the newest ingame.policy.save audit row (10 min) is ok, "published change set #N", and change set
#                  N is published (an owner or admin saved; the window shows "Policy saved")
#       submitted  ... ok, "submitted change set #N", N is submitted (a content developer saved; the window says
#                  "Submitted for review as change set #N" and asks for a reload; the live policy is unchanged)
#       denied     the newest ingame.policy.* row is denied (no linked admin, a gm or read_only role saving, or a
#                  status below [management] min_status)
#       refused    the newest ingame.policy.save row failed (a bad value, a stale revision)
#
# The hand steps, a GM (status 255) in qeynos2 with a Hailstone client (the window is offered from status
# [management] min_status, default 200):
#   1. not linked: open the window -> "access denied: no admin account is linked"; `check denied`.
#   2. `link <owner> <the GM's game account>`; open: the policy as hs_client_policy holds it ([client] min_build
#      included); change [qol] npc_level, save -> "Policy saved"; `check published`; the change set is #N in
#      `hsctl cs show N`, its rows audited changeset.row with source ingame; the fed policy follows (expect-policy).
#   3. open the window, change a row of hs_client_policy with SQL, then save an edit -> "The server configuration
#      changed. Reload before saving."; `check refused`.
#   4. `link <a content_developer admin> <the GM's game account>` (unlink the owner first: `link <owner> --none`);
#      save a change -> "Submitted for review"; `check submitted`; approve and publish it as the owner
#      (`hsctl cs approve N --publish`); the policy follows.
#   5. `link <a gm-role admin> ...`: open works, save -> "the gm role cannot change the policy"; `check denied`.
#   6. stop hs-control: open -> "Server Management is unavailable: hs-control is not connected."
#   7. put the policy back (`hsctl cs revert N` and publish, or policy_restore.sql and #content apply), unlink.
# Deploy world, the zones and hs-control from one build: an hs-control older than N8c never answers; world then
# answers the first open after 30 s (the window has given up: "did not answer") and logs "may be older than world",
# and every later open at once with "hs-control does not answer it", until hs-control is replaced.
set -u
smoke=$(cd "$(dirname "$0")/../../control/smoke" && pwd)
# shellcheck source=/dev/null
. "$smoke/m3_env.sh"

case "${1:-}" in
link)
	[ $# -eq 3 ] || { sed -n '8p' "$0"; exit 2; }
	docker exec "$container" /server/bin/hs-control admin:link "$2" "$3"
	exit $?
	;;
check)
	[ $# -eq 2 ] || { sed -n '9,16p' "$0"; exit 2; }
	mode=$2
	;;
*)
	sed -n '2,34p' "$0"
	exit 2
	;;
esac

row=$(last_audit 'ingame.policy.*')
if [ -z "$row" ] || [ "$row" = null ]; then
	fail "no ingame.policy audit row in the last 10 minutes"
	exit 1
fi
action=$(jq -r '.action' <<<"$row")
result=$(jq -r '.result' <<<"$row")
message=$(jq -r '.message' <<<"$row")
case "$mode" in
published | submitted)
	if [ "$action" != ingame.policy.save ] || [ "$result" != ok ]; then
		fail "the newest row is $action $result: $message"
		exit 1
	fi
	set_id=$(sed -n "s/^$mode change set #\([0-9]*\).*/\1/p" <<<"$message")
	[ -n "$set_id" ] || { fail "the newest save was not $mode: $message"; exit 1; }
	state=$(hsctl --json cs show "$set_id" 2>/dev/null | jq -r '.state')
	if [ "$state" = "$mode" ]; then
		pass "change set #$set_id is $state ($message)"
	else
		fail "change set #$set_id is $state, not $mode"
	fi
	;;
denied)
	[ "$result" = denied ] && pass "$action denied: $message" || fail "the newest row is $action $result: $message"
	;;
refused)
	[ "$action" = ingame.policy.save ] && [ "$result" = failed ] && pass "save refused: $message" ||
		fail "the newest row is $action $result: $message"
	;;
*)
	sed -n '9,16p' "$0"
	exit 2
	;;
esac
exit $failed
