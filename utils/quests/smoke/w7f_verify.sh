#!/bin/sh
# Step 4 wave 8 slice W7F, live (docs/server/quest-data.md 11.9): wave 7's loose ends on the fully converted test
# server (all 16 Q8 batches imported and applied). Needs the zone built from this branch (the GetItemAt binding and
# the death experience fix).
#   1. char_check.py CHAR: the test character is at level 100, its experience inside level 100, its gear usable, no
#      corpse holding items (a WARN names any);
#   2. data_live.sh (Q6/Q7) and data_npcs.sh (Q10) again, now that QUESTS holds every batch;
#   3. w7f_rehail.quest: the NPCs whose Q8 smoke check flipped from pass to fail answer, and Harbinger Glosk's
#      proximity no longer raises "attempt to call a nil value (method 'GetItemAt')";
#   4. only with DEATH_CHAR (a throwaway GM character, not CHAR: it dies, anything it wears stays on its corpse):
#      w7f_death.quest kills it at level 100 by an NPC; char_check.py DEATH_CHAR --died-at=100 (the level the
#      server's death rules give: 99 with the stock rules, 100 with Character:DeathKeepLevel, 2-100 with a percentage
#      loss; never level 1 as before the fix); w7f_restore.quest puts it back at 100;
#   5. char_check.py CHAR again: steps 2 and 3 left the character as it was.
# Every step runs (a failed one does not stop the others). The usual smoke suites (utils/content_feed/smoke,
# utils/quests/smoke store_v1/v2, utils/addons/smoke) run as every wave runs them, beside this script.
#
# Usage: w7f_verify.sh HOST[:PORT] USER PASS CHAR
#   QUESTS      the quests repository the server's quest_scripts came from (the test server's runtime/quests-git);
#               required, as for data_live.sh
#   MARIADB     the client command for the database holding the player and content tables (one schema on the test
#               server), as one string (default: mariadb). Never printed.
#   PLAYPROBE   the playprobe binary with the N0 verbs (default: playprobe on PATH); EQ_GAME_DIR as for live_smoke.sh
#   DEATH_CHAR  optional: a throwaway GM character of USER for step 4 (skipped when unset)
#   RULESET     the rule set char_check.py reads (default 1)
#   W7F_LOGS    where the probe logs are copied (default /tmp); data_live.sh and data_npcs.sh use Q6_LOGS and
#               Q10_LOGS as before
# CHAR is a GM (status 255). Never commit an address, an account or a password.
set -u
[ $# -eq 4 ] || { sed -n '2,28p' "$0"; exit 2; }
[ -n "${QUESTS:-}" ] && [ -d "$QUESTS" ] || { echo "FAIL set QUESTS to the quests repository"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
probe=${PLAYPROBE:-playprobe}
host=$1 user=$2 pass=$3 char=$4
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fail=0

pass() { echo "PASS $1"; }
bad() { fail=1; echo "FAIL $1"; }
# sub NAME COMMAND...: runs a sub-script whose last output line is "PASS ..." or "FAIL ..."
sub() {
	name=$1
	shift
	echo "== $name"
	"$@" > "$work/$name.out" 2>&1
	rc=$?
	sed 's/^/  /' "$work/$name.out"
	[ "$rc" = 0 ] && pass "$name" || bad "$name (exit $rc)"
}
# run NAME SECONDS FILE [CHAR]: plays FILE
run() {
	rc=0
	timeout $(($2 + 60)) "$probe" "$host" "$user" "$pass" --char "${4:-$char}" --seconds "$2" --quest "$3" \
		> "$work/$1.log" 2>&1 || rc=$?
	summary=$(grep -o 'QUEST SUMMARY: .*' "$work/$1.log" | tail -1 || true)
	cp "$work/$1.log" "${W7F_LOGS:-/tmp}/w7f_$1.log" 2>/dev/null || true
	if [ "$rc" = 0 ]; then
		pass "$1: ${summary#QUEST SUMMARY: }"
	else
		bad "$1: ${summary:-no summary (exit $rc)}"
		grep 'QUEST FAIL' "$work/$1.log" | sed 's/^/  /' || true
		return 1
	fi
}

sub char_before python3 "$here/char_check.py" "$char" --level=100
sub data_live "$here/data_live.sh" "$host" "$user" "$pass" "$char"
sub data_npcs "$here/data_npcs.sh" "$host" "$user" "$pass" "$char"
echo "== w7f_rehail"
run w7f_rehail 300 "$here/w7f_rehail.quest"
if [ -n "${DEATH_CHAR:-}" ]; then
	echo "== death (DEATH_CHAR)"
	sed -e "s/@CHAR@/$DEATH_CHAR/g" "$here/w7f_death.quest.in" > "$work/w7f_death.quest"
	run w7f_death 90 "$work/w7f_death.quest" "$DEATH_CHAR"
	# the character's row is saved at the death; the client is at its bind point by now
	sub death_level python3 "$here/char_check.py" "$DEATH_CHAR" --died-at=100 --worn=0
	run w7f_restore 60 "$here/w7f_restore.quest" "$DEATH_CHAR"
else
	echo "== death: skipped (set DEATH_CHAR to a throwaway GM character to run it)"
fi
sub char_after python3 "$here/char_check.py" "$char" --level=100

[ "$fail" = 0 ] && echo "PASS w7f_verify.sh" || echo "FAIL w7f_verify.sh"
exit "$fail"
