#!/usr/bin/env bash
# Client resume, slice C5-3 live checks (docs/server/client-resume.md 2, 3.4, 4.1, 6 and 18; step5-plan.md C5-3;
# owner answer 4.31): resume offers and the 500 ms keepalive. Run on the Docker host of the test server with world and
# zones built from the C5-3 branch, and a playprobe from hailstone-client branch zone-resume (C5-0, C5-1c).
#
#   PLAYPROBE=<playprobe> utils/hailstone_resume/smoke/offers.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR           a GM of status 255 (#rules setdb, #reload rules global, #resync offer)
#   HSC_CONTAINER  the server container (default hailstorm-server); the zones' logs are /server/logs/zone/*.log in it
#   ZONE           the zone (default qrg: quiet, so the idle gaps are the keepalive's) and X Y Z a spot in it
#                  (default 0 0 3)
#   WINDOW         the offers' resume window in s (default: Zone:ClientLinkdeadMS / 1000 read through MARIADB, else 90)
#   MAXGAP         the longest gap allowed between the zone's datagrams while idle, in ms (default 600: the zone
#                  sends a keepalive within 500 ms of its last datagram; the rest is the LAN and the zone's loop)
#   MARIADB        the client command for the player database, as one string (never printed), e.g.
#                  'docker exec -i hailstorm-db mariadb -u<user> -p<pass> <player-db>': the script reads the two rules'
#                  values (rule_values, ruleset RULESET, default "default"; no row = the rule's default) before it
#                  changes them, and restores those afterwards. Read-only: two SELECTs.
#   RESTORE_RESUME, RESTORE_KEEPALIVE   the values to restore instead (true/false, and ms): both or neither. One of
#                  MARIADB or these two is required, so a server running with resume on (step5-plan.md wave 9) gets
#                  its own values back, never the stock defaults.
#
# Five probe logins, about 4 minutes. The rules are changed for the test and restored after (also from the EXIT trap):
#   1. offers_rules_off.quest: World:HailstoneResume false, Network:ZoneKeepaliveMS 9000 (the defaults), reloaded.
#   2. offers_nocap.quest: without bit 3, no offer (#resync offer refused); the idle gap with the stock keepalive is
#      printed for comparison.
#   3. offers_rules_on.quest: World:HailstoneResume true, Network:ZoneKeepaliveMS 500 (bit 3 from the next login).
#   4. offers.quest: the offers and the keepalive (checks below).
#   5. offers_rules_restore.quest: both rules back to the values read before step 1, reloaded.
# Checks on login 4, from the probe's log and the zone's lines "Resume offer to [CHAR] (why): generation [G] ...":
#   - the probe's quest passed: bit 3 granted; an offer at the zone-in; a datagram at least every MAXGAP ms over 20 s
#     of idling (twice); at least 3 offers with rising generations, and a 4th at once on #resync offer;
#   - the zone logged the reasons in order: zone-in, refresh, refresh, gm;
#   - the cadence: the two refresh offers came 30 s (29-32 s) after the one before, by their tokens' expiry (issued +
#     lifetime) as the probe decoded them;
#   - every offer named one owner target (the zone's address and port), silence 2000, window 90, refresh 30, and the
#     zone set the keepalive to 500 for it;
#   - the idle datagram rate in the 20 s window (from the probe's datagram count), and the bytes a second an idle
#     client costs (the keepalive's 4 bytes plus 28 of IP/UDP per datagram): printed for client-resume.md 17.
# Prints PASS/FAIL/INFO per check, exits 1 if any failed.
set -u
[ $# -eq 4 ] || { sed -n '5,22p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
container=${HSC_CONTAINER:-hailstorm-server}
probe=${PLAYPROBE:-playprobe}
zone=${ZONE:-qrg}
x=${X:-0} y=${Y:-0} z=${Z:-3}
maxgap=${MAXGAP:-600}
host=$1 user=$2 passwd=$3 char=$4
ruleset=${RULESET:-default}

# The values to restore: given, or read from the DB before anything changes.
restore_resume=${RESTORE_RESUME:-} restore_keepalive=${RESTORE_KEEPALIVE:-}
if [[ -n $restore_resume || -n $restore_keepalive ]]; then
	[[ -n $restore_resume && -n $restore_keepalive ]] || { echo "give both RESTORE_RESUME and RESTORE_KEEPALIVE, or neither"; exit 2; }
	restore_from="RESTORE_RESUME/RESTORE_KEEPALIVE"
elif [[ -n ${MARIADB:-} ]]; then
	rule_now() { # NAME DEFAULT: the rule's value in ruleset $ruleset, or DEFAULT without a row
		local v
		v=$($MARIADB --skip-column-names -e "SELECT v.rule_value FROM rule_values v JOIN rule_sets s ON s.ruleset_id = v.ruleset_id WHERE s.name = '$ruleset' AND v.rule_name = '$1' LIMIT 1") || return 1
		echo "${v:-$2}"
	}
	restore_resume=$(rule_now World:HailstoneResume false) && restore_keepalive=$(rule_now Network:ZoneKeepaliveMS 9000) ||
		{ echo "cannot read the rules through MARIADB (ruleset [$ruleset])"; exit 2; }
	restore_from="the DB (ruleset $ruleset)"
	# the offer's window is Zone:ClientLinkdeadMS in seconds (MakeOfferSettings); PEQ sets 60000, the rule's default 90000
	[[ -n ${WINDOW:-} ]] || WINDOW=$(( $(rule_now Zone:ClientLinkdeadMS 90000) / 1000 ))
else
	echo "set MARIADB (to read the current rules) or RESTORE_RESUME and RESTORE_KEEPALIVE: the script restores the"
	echo "rules it changes to the values they had, and will not guess them"
	exit 2
fi
case $restore_resume in true | false | 1 | 0) ;; *) echo "World:HailstoneResume to restore is [$restore_resume]: not true/false/1/0"; exit 2 ;; esac
[[ $restore_keepalive =~ ^[0-9]+$ ]] || { echo "Network:ZoneKeepaliveMS to restore is [$restore_keepalive]: not a number"; exit 2; }
echo "== the rules to restore afterwards (from $restore_from): World:HailstoneResume $restore_resume, Network:ZoneKeepaliveMS $restore_keepalive"

work=$(mktemp -d)
rules_on=0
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
	if [[ $rules_on == 1 ]]; then
		echo "== cleanup: the script ended early with the rules possibly changed; restoring them"
		timeout 240 "$probe" "$host" "$user" "$passwd" --char "$char" --seconds 60 --quest "$work/offers_rules_restore.quest" \
			>"$work/cleanup.log" 2>&1
		if quest_done "$work/cleanup.log"; then
			echo "   World:HailstoneResume $restore_resume and Network:ZoneKeepaliveMS $restore_keepalive again"
		else
			echo "!! WARNING: could not restore the rules. Do it by hand NOW (#rules setdb World:HailstoneResume $restore_resume;"
			echo "   #rules setdb Network:ZoneKeepaliveMS $restore_keepalive; #reload rules global):"
			sed 's/^/   /' "$work/cleanup.log" | tail -20
			code=1
		fi
	fi
	if [[ -n ${KEEP_WORK:-} ]]; then echo "work files kept in $work"; else rm -rf "$work"; fi
	exit "$code"
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP
failed=0
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; failed=1; }
info() { echo "INFO $*"; }

zone_marks() { docker exec "$container" sh -c 'for f in /server/logs/zone/*.log; do [ -f "$f" ] && echo "$(wc -l <"$f") $f"; done' 2>/dev/null; }
zone_since() { # MARKS-FILE
	docker exec -i "$container" sh -c '
		marks=$(cat)
		for f in /server/logs/zone/*.log; do
			[ -f "$f" ] || continue
			n=$(printf "%s\n" "$marks" | awk -v f="$f" "\$2 == f { print \$1 }")
			tail -n +"$(( ${n:-0} + 1 ))" "$f"
		done' <"$1"
}

fill() { # QUEST OUT
	sed -e "s/@ZONE@/$zone/g" -e "s/@X@/$x/g" -e "s/@Y@/$y/g" -e "s/@Z@/$z/g" -e "s/@MAXGAP@/$maxgap/g" \
		-e "s/@RESUME@/$restore_resume/g" -e "s/@KEEPALIVE@/$restore_keepalive/g" "$1" >"$2"
}

# play NAME QUEST [extra probe args...]: one login; its log is $work/NAME.log, the zones' new lines $work/NAME.zone
play() {
	local name=$1 quest=$2
	shift 2
	zone_marks >"$work/$name.marks"
	timeout 300 stdbuf -oL "$probe" "$host" "$user" "$passwd" --char "$char" --seconds 200 --quest "$quest" "$@" \
		>"$work/$name.log" 2>&1
	sleep 2
	zone_since "$work/$name.marks" >"$work/$name.zone"
	if grep -q 'QUEST FAIL' "$work/$name.log"; then
		fail "$name: the probe's quest failed:"
		grep 'QUEST FAIL' "$work/$name.log" | sed 's/^/  /'
	fi
}

# The datagram counts of the probe's status prints, in order ("zone session up, N datagrams in; longest gap ...").
datagrams() { sed -nE 's/.*RESUME: zone session (up|gone), ([0-9]+) datagrams in; longest gap between them ([0-9]+) ms since the zone-in, ([0-9]+) ms since the last status.*/\2 \4/p' "$1"; }

fill "$here/offers.quest" "$work/offers.quest"
fill "$here/offers_nocap.quest" "$work/offers_nocap.quest"
fill "$here/offers_rules_restore.quest" "$work/offers_rules_restore.quest"

echo "== 1. rules off"
rules_on=1 # from here on the EXIT trap restores them, whatever happens
play rules_off1 "$here/offers_rules_off.quest"
quest_done "$work/rules_off1.log" && pass "rules off: World:HailstoneResume false, Network:ZoneKeepaliveMS 9000" ||
	fail "rules off: the quest did not finish"

echo "== 2. without bit 3"
play nocap "$work/offers_nocap.quest"
if grep -q 'RESUME: zone sent' "$work/nocap.log"; then
	fail "nocap: the probe got OP_HailstoneResume: $(grep 'RESUME: zone sent' "$work/nocap.log" | head -3 | tr '\n' '|')"
else
	pass "nocap: no OP_HailstoneResume reached a client without bit 3"
fi
grep -q "Resume offer to \[$char\]" "$work/nocap.zone" &&
	fail "nocap: the zone logged an offer for [$char]: $(grep "Resume offer to \[$char\]" "$work/nocap.zone" | head -1)" ||
	pass "nocap: the zone logged no offer"
stock_gap=$(datagrams "$work/nocap.log" | sed -n 3p | cut -d' ' -f2)
info "nocap: longest gap over 20 s idle with the stock keepalive: ${stock_gap:-?} ms (for comparison)"

echo "== 3. rules on"
play rules_on "$here/offers_rules_on.quest"
quest_done "$work/rules_on.log" && pass "rules on: World:HailstoneResume true, Network:ZoneKeepaliveMS 500" ||
	fail "rules on: the quest did not finish"

echo "== 4. offers and the keepalive"
play offers "$work/offers.quest"
L=$work/offers.log Zl=$work/offers.zone
quest_done "$L" && pass "offers: the probe's quest passed (granted, offered, max-gap $maxgap ms twice, offers 2, 3, 4)" ||
	fail "offers: the probe's quest did not pass"

# the zone's reasons, in order
reasons=$(grep -oE "Resume offer to \[$char\] \(([a-z -]+)\)" "$Zl" | sed -E 's/.*\(([a-z -]+)\)/\1/' | tr '\n' ',' | sed 's/,$//')
[[ $reasons == "zone-in,refresh,refresh,gm"* ]] && pass "offers: the zone's reasons in order: $reasons" ||
	fail "offers: the zone's reasons [$reasons], expected zone-in,refresh,refresh,gm"

# every offer: keepalive 500, silence 2000, window Zone:ClientLinkdeadMS / 1000 (WINDOW, default 90), refresh 30
window=${WINDOW:-90}
bad=$(grep -E "Resume offer to \[$char\] " "$Zl" | grep -vE "silence \[2000\] window \[$window\] refresh \[30\] keepalive \[500\]")
nz=$(grep -cE "Resume offer to \[$char\] " "$Zl")
[[ $nz -ge 4 && -z $bad ]] && pass "offers: all $nz zone lines say silence 2000, window $window, refresh 30, keepalive 500" ||
	fail "offers: $nz zone lines; not as expected: $(head -2 <<<"$bad" | tr '\n' '|')"
grep -q "Resume offer to \[$char\] .*not sent" "$Zl" && fail "offers: the zone logged an offer not sent: $(grep "not sent" "$Zl" | head -1)"

# the cadence, by the tokens' expiry as the probe decoded them (issued_at + 120 s)
mapfile -t exp < <(sed -nE 's/.*RESUME: zone sent offer: .*token generation ([0-9]+) key ([0-9]+) expires ([0-9]+).*/\3/p' "$L")
mapfile -t gen < <(sed -nE 's/.*RESUME: zone sent offer: .*token generation ([0-9]+) key ([0-9]+) expires ([0-9]+).*/\1/p' "$L")
if ((${#exp[@]} >= 3)); then
	d1=$((exp[1] - exp[0])) d2=$((exp[2] - exp[1]))
	((d1 >= 29 && d1 <= 32 && d2 >= 29 && d2 <= 32)) &&
		pass "offers: refresh cadence ${d1} s and ${d2} s (generations ${gen[*]})" ||
		fail "offers: refresh cadence ${d1} s and ${d2} s, expected 30 (expiries ${exp[*]})"
else
	fail "offers: the probe decoded ${#exp[@]} offers, expected at least 3"
fi
target=$(sed -nE 's/.*RESUME: zone sent offer: .*expires [0-9]+, (.*)$/\1/p' "$L" | sort -u | tr '\n' '|')
info "offers: target(s) named: $target"

# the idle window: status 3 (before wait 20) and status 4 (after); the datagrams the zone sent in between
mapfile -t dg < <(datagrams "$L")
if ((${#dg[@]} >= 4)); then
	n1=${dg[2]%% *} n2=${dg[3]%% *} gap=${dg[3]##* }
	rate=$(awk -v a="$n1" -v b="$n2" 'BEGIN { printf "%.1f", (b - a) / 20 }')
	info "offers: idle 20 s: longest gap $gap ms (stock keepalive: ${stock_gap:-?} ms); $((n2 - n1)) datagrams from the zone, about $rate a second"
	info "offers: an idle client's keepalive cost at 500 ms: 2 datagrams/s x 32 bytes = 64 B/s (client-resume.md 3.4, 17); measured all datagrams: about $(awk -v r="$rate" 'BEGIN { printf "%.0f", r * 32 }') B/s at 32 bytes each (keepalives; larger packets count more)"
else
	fail "offers: the probe printed ${#dg[@]} status lines with datagram counts, expected 4 or more"
fi

echo "== 5. rules restored"
play rules_restore "$work/offers_rules_restore.quest"
if quest_done "$work/rules_restore.log"; then
	rules_on=0
	pass "rules restored: World:HailstoneResume $restore_resume, Network:ZoneKeepaliveMS $restore_keepalive"
else
	fail "rules restore: the quest did not finish (the EXIT trap tries once more)"
fi
exit $failed
