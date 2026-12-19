#!/usr/bin/env bash
# Client resume, slice C5-1 live checks (docs/server/client-resume.md 3.1 and 5.2, step5-plan.md C5-1): capability
# bit 3 follows World:HailstoneResume, and hailstone_session is non-zero, the same across zone changes and new after a
# camp and a login. Run on the Docker host of the test server with world and zones built from the C5-1 branch.
#
#   PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir> utils/hailstone_resume/smoke/session.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR       a GM of status 255 (the quests use #zone, #rules setdb and #reload rules global)
#   HSC_CONTAINER  the server container (default hailstorm-server); world's log is the newest /server/logs/world_*.log
#              and the zones' logs are /server/logs/zone/*.log in it
#   ZONE_A, ZONE_B  two zones (default qeynos2, qeynos)
#   NOCAP_ARGS extra playprobe arguments that leave bit 3 out of its hello (the C5-0 probe's `nocap resume`); empty:
#              that check is skipped
#
# Five probe logins, about 3 minutes:
#   1. rule_off.quest: World:HailstoneResume false (the default) in the DB and reloaded.
#   2. session.quest with the rule off: world never grants bit 3, whatever the probe asked (stock behaviour); the
#      session checks below run on this login too.
#   3. rule_on.quest: the rule on.
#   4. session.quest with the rule on: bit 3 granted when the probe asked for it (the hello's caps have 0x8; a probe
#      from before C5-0/C5-1c does not ask, and this check then says SKIP); with NOCAP_ARGS a second login
#      that leaves the bit out is not granted it.
#   5. rule_off.quest again: the rule back at its default.
# Session checks on logins 2 and 4: world logs "Hailstone session [S] ... new" once at the login with S non-zero, then
# "kept" with the same S at each zone change; every zone-in of that login logs the same S; login 4's S differs from
# login 2's (a camp and a new login draw a new one). Prints PASS/FAIL/SKIP per check, exits 1 if any failed.
set -u
[ $# -eq 4 ] || { sed -n '6,14p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
container=${HSC_CONTAINER:-hailstorm-server}
probe=${PLAYPROBE:-playprobe}
zone_a=${ZONE_A:-qeynos2}
zone_b=${ZONE_B:-qeynos}
host=$1 user=$2 passwd=$3 char=$4
work=$(mktemp -d)
# Once step 3 has started, World:HailstoneResume may be on in the DB: whatever ends the script (a failure, the probe's
# timeout, Ctrl-C) puts it back off, because the rule must stay off until C5-4c has passed (step5-plan.md 4.11).
rule_on=0
# quest_done LOG: the probe ran its quest through the rule change (every step but perhaps the closing camp) and no
# check failed
quest_done() {
	local line ran total
	line=$(grep -E '^QUEST SUMMARY: [0-9]+ passed, 0 failed, [0-9]+ of [0-9]+ steps run' "$1" | tail -1)
	[[ -n $line ]] && ! grep -q 'QUEST FAIL' "$1" || return 1
	ran=$(sed -E 's/.* ([0-9]+) of ([0-9]+) steps run.*/\1/' <<<"$line")
	total=$(sed -E 's/.* ([0-9]+) of ([0-9]+) steps run.*/\2/' <<<"$line")
	((ran >= total - 1))
}
cleanup() {
	local code=$?
	trap - EXIT INT TERM HUP
	if [[ $rule_on == 1 ]]; then
		echo "== cleanup: the script ended early with World:HailstoneResume possibly on; turning it off"
		timeout 240 "$probe" "$host" "$user" "$passwd" --char "$char" --seconds 60 --quest "$here/rule_off.quest" \
			>"$work/cleanup.log" 2>&1
		if quest_done "$work/cleanup.log"; then
			echo "   World:HailstoneResume is off again"
		else
			echo "!! WARNING: could not turn World:HailstoneResume off. Do it by hand NOW (#rules setdb World:HailstoneResume false; #reload rules global):"
			sed 's/^/   /' "$work/cleanup.log" | tail -20
			code=1
		fi
	fi
	rm -rf "$work"
	exit "$code"
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP
failed=0
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; failed=1; }
skip() { echo "SKIP $*"; }

world_log() { docker exec "$container" sh -c 'cat "$(ls -t /server/logs/world_*.log | head -1)"'; }
zone_logs() { docker exec "$container" sh -c 'cat /server/logs/zone/*.log 2>/dev/null'; }

sed -e "s/@ZONE_A@/$zone_a/g" -e "s/@ZONE_B@/$zone_b/g" "$here/session.quest" >"$work/session.quest"

# play NAME QUEST [extra probe args...]: one login; its log is $work/NAME.log, world's new lines $work/NAME.world
play() {
	local name=$1 quest=$2
	shift 2
	local before
	before=$(world_log | wc -l)
	timeout 240 stdbuf -oL "$probe" "$host" "$user" "$passwd" --char "$char" --seconds 90 --quest "$quest" "$@" \
		>"$work/$name.log" 2>&1
	sleep 2
	world_log | tail -n +"$((before + 1))" >"$work/$name.world"
	if grep -q 'QUEST FAIL' "$work/$name.log"; then
		fail "$name: the probe's quest failed:"
		grep 'QUEST FAIL' "$work/$name.log" | sed 's/^/  /'
	fi
}

# session_lines NAME: world's session lines for CHAR in that login
session_lines() { grep -F "for [$char] character" "$work/$1.world" | grep 'Hailstone session \['; }
session_of() { sed -n 's/.*Hailstone session \[\([0-9a-f]*\)\].*/\1/p' | head -1; }
caps_of() { sed -n 's/.*caps \[\(0x[0-9a-f]*\)\].*/\1/p' | tail -1; }

# check_session NAME: prints the session; PASS/FAIL lines on stderr-free stdout
check_session() {
	local name=$1 lines first s n_new n_kept others zone_hits
	lines=$(session_lines "$name")
	first=$(head -1 <<<"$lines")
	s=$(session_of <<<"$first")
	n_new=$(grep -c ': new' <<<"$lines")
	n_kept=$(grep -c ': kept' <<<"$lines")
	others=$(sed -n 's/.*Hailstone session \[\([0-9a-f]*\)\].*/\1/p' <<<"$lines" | sort -u | wc -l)
	if [[ -z $s ]]; then
		fail "$name: world logged no Hailstone session line for [$char]"
		return
	fi
	[[ $s != 0000000000000000 ]] && pass "$name: session [$s] is non-zero" || fail "$name: session is zero"
	[[ $first == *': new'* && $n_new == 1 ]] && pass "$name: world drew it once, at the login" ||
		fail "$name: $n_new 'new' lines (first: $first)"
	[[ $n_kept -ge 2 && $others == 1 ]] && pass "$name: kept across $n_kept zone changes" ||
		fail "$name: $n_kept 'kept' lines, $others distinct values: $(tr '\n' '|' <<<"$lines")"
	zone_hits=$(zone_logs | grep -F "Hailstone session [$s] for [$char] at zone-in" | wc -l)
	[[ $zone_hits -ge 3 ]] && pass "$name: $zone_hits zone-ins carried [$s]" ||
		fail "$name: only $zone_hits zone-in lines with [$s] in the zones' logs"
	echo "$s" >"$work/$name.session"
}

echo "== 1. rule off"
play rule_off1 "$here/rule_off.quest"
echo "== 2. a login with the rule off"
play off "$work/session.quest"
check_session off
caps=$(session_lines off | caps_of)
if [[ -n $caps ]] && (( (caps & 8) == 0 )); then
	pass "rule off: bit 3 not granted (caps $caps)"
else
	fail "rule off: granted caps [$caps]"
fi

echo "== 3. rule on"
rule_on=1
play rule_on "$here/rule_on.quest"
echo "== 4. a login with the rule on"
play on "$work/session.quest"
check_session on
asked=$(grep -F 'Hailstone client [' "$work/on.world" | caps_of)
caps=$(session_lines on | caps_of)
if [[ -z $asked ]]; then
	fail "rule on: world logged no Hailstone hello for the login"
elif (( (asked & 8) == 0 )); then
	skip "rule on: this probe does not ask for bit 3 (hello caps $asked; needs the C5-0/C5-1c client); granted $caps"
elif [[ -n $caps ]] && (( (caps & 8) != 0 )); then
	pass "rule on: bit 3 granted (asked $asked, granted $caps)"
else
	fail "rule on: the probe asked for bit 3 ($asked) and world granted [$caps]"
fi
if [[ -s $work/off.session && -s $work/on.session ]]; then
	[[ $(cat "$work/off.session") != $(cat "$work/on.session") ]] &&
		pass "a camp and a new login drew a new session ($(cat "$work/off.session") -> $(cat "$work/on.session"))" ||
		fail "the session did not change across a camp and a login"
fi
if [[ -n ${NOCAP_ARGS:-} ]]; then
	# shellcheck disable=SC2086
	play nocap "$work/session.quest" $NOCAP_ARGS
	caps=$(session_lines nocap | caps_of)
	[[ -n $caps ]] && (( (caps & 8) == 0 )) && pass "nocap: bit 3 not granted (caps $caps)" ||
		fail "nocap: granted caps [$caps]"
else
	skip "nocap: NOCAP_ARGS not set"
fi

echo "== 5. rule back off"
play rule_off2 "$here/rule_off.quest"
if quest_done "$work/rule_off2.log"; then
	rule_on=0
else
	fail "rule back off: the quest did not pass; the EXIT trap tries again"
fi

exit $failed
