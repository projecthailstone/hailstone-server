#!/usr/bin/env bash
# Client resume, slice C5-8 live checks (docs/server/client-resume.md 18; step5-plan.md C5-8): the resume metrics
# in hs-control match the probe's run. Run on the Docker host of the test server with world, zones, hs-control and
# hsctl built from the C5-8 branch (or later) installed (hs-control restarted, its GUI copied to /server/hs-control/web),
# hs-control's resume.key in place, and a playprobe from hailstone-client branch zone-resume (C5-0's verbs).
#
#   PLAYPROBE=<playprobe> MARIADB='<client command for the player database>' \
#       utils/hailstone_resume/smoke/metrics.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR           a GM of status 255 (#rules setdb, #resync, #resync hold: ZoneState:AllowFaultCommands must be on)
#   MARIADB        the client command for the player database, as one string (never printed); the script reads
#                  World:HailstoneResume, Network:ZoneKeepaliveMS and Zone:ResumeHoldLinkDead (ruleset RULESET, default
#                  "default") before it changes them and restores those values afterwards. Read-only: SELECTs
#   RESTORE_RESUME, RESTORE_KEEPALIVE, RESTORE_HOLD   the values to restore instead (all three or none)
#   HSC_TOKEN      an hs-control API token with cluster.read (owner, admin or gm). Without it the script mints a 1 h gm
#                  token for HSC_OWNER (default probe_owner) with `hs-control admin:token` in the container, as rotate.sh
#   HSC_URL        hs-control from the host (default http://127.0.0.1:3005)
#   HSC_CONTAINER  the server container (default hailstorm-server); zones' logs /server/logs/zone/*.log
#   ZONE           the zone (default qrg) and X Y Z a spot in it (default 0 0 3)
# Needs curl and jq on the host. Best on a quiet server: the counters and the log lines are compared over every zone,
# and a zone process that exits during the run takes its counters with it (its log lines stay): the script says so.
#
# Steps:
#   1. GET cluster/resume (before); `hsctl cluster resume` (in the container) must print a TOTAL line; a token
#      without cluster.read (read_only, when minting) gets 403.
#   2. rules on (World:HailstoneResume true, Network:ZoneKeepaliveMS 500, Zone:ResumeHoldLinkDead true).
#   3. metrics.quest: offers (zone-in, gm, backup changed, accepted), two hellos refused 1, a GM resync, a client-asked
#      one, `#resync hold` and a hello attached as A2 (reconnect resync, silence timed), then the probe's exit held
#      until the hold runs out (about 90 s).
#   4. rules restored; then, 8 s after the zone's last line (a zone reports at most every 5 s), GET cluster/resume
#      (after). Each counter's increase must equal what the zone's log lines in the same window count:
#        offers by reason      "Resume offer to [..] (REASON): generation"
#        hellos, dropped       "Resume hello from [..] attempt", "Resume hello from [..]: dropped at step 1"
#        hello flags           the hello lines' "flags [0x..]", per bit, and none
#        accepted by case      "attached case [C]" and "accepted-ready case [C]"
#        refused by reason     the hello lines' ": refused [R]" and "refused (reason 8)"
#        resyncs by reason     "Resync [N] for [..]: reason [R]", with their spawn records and bytes summed
#        holds, ran out        "Resume hold for [..] (..): held for", "Resume hold for [..] ran out"
#        silence samples       the attach lines' "silence to resync end [N] ms" (and the p50/p99 within their range)
#      and the run's own minimums (metrics.quest's header) must be reached. Buffer overflows have no log line: INFO.
# Prints PASS/FAIL/INFO per check, exits 1 if any failed.
set -u
[ $# -eq 4 ] || { sed -n '6,25p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
container=${HSC_CONTAINER:-hailstorm-server}
probe=${PLAYPROBE:-playprobe}
zone=${ZONE:-qrg}
x=${X:-0} y=${Y:-0} z=${Z:-3}
host=$1 user=$2 passwd=$3 char=$4
ruleset=${RULESET:-default}
url=${HSC_URL:-http://127.0.0.1:3005}
owner=${HSC_OWNER:-probe_owner}
for tool in curl jq; do
	command -v "$tool" >/dev/null || { echo "FAIL $tool is not installed on this host"; exit 1; }
done

restore_resume=${RESTORE_RESUME:-} restore_keepalive=${RESTORE_KEEPALIVE:-} restore_hold=${RESTORE_HOLD:-}
if [[ -n $restore_resume || -n $restore_keepalive || -n $restore_hold ]]; then
	[[ -n $restore_resume && -n $restore_keepalive && -n $restore_hold ]] ||
		{ echo "give all of RESTORE_RESUME, RESTORE_KEEPALIVE and RESTORE_HOLD, or none"; exit 2; }
	restore_from="RESTORE_*"
elif [[ -n ${MARIADB:-} ]]; then
	rule_now() { # NAME DEFAULT
		local v
		v=$($MARIADB --skip-column-names -e "SELECT v.rule_value FROM rule_values v JOIN rule_sets s ON s.ruleset_id = v.ruleset_id WHERE s.name = '$ruleset' AND v.rule_name = '$1' LIMIT 1") || return 1
		echo "${v:-$2}"
	}
	restore_resume=$(rule_now World:HailstoneResume false) && restore_keepalive=$(rule_now Network:ZoneKeepaliveMS 9000) &&
		restore_hold=$(rule_now Zone:ResumeHoldLinkDead true) ||
		{ echo "cannot read the rules through MARIADB (ruleset [$ruleset])"; exit 2; }
	restore_from="the DB (ruleset $ruleset)"
else
	echo "set MARIADB (to read the current rules) or RESTORE_RESUME, RESTORE_KEEPALIVE and RESTORE_HOLD"
	exit 2
fi
for v in "$restore_resume" "$restore_hold"; do
	case $v in true | false | 1 | 0) ;; *) echo "a boolean rule to restore is [$v]: not true/false/1/0"; exit 2 ;; esac
done
[[ $restore_keepalive =~ ^[0-9]+$ ]] || { echo "Network:ZoneKeepaliveMS to restore is [$restore_keepalive]: not a number"; exit 2; }
echo "== the rules to restore afterwards (from $restore_from): World:HailstoneResume $restore_resume," \
	"Network:ZoneKeepaliveMS $restore_keepalive, Zone:ResumeHoldLinkDead $restore_hold"

work=$(mktemp -d)
rules_on=0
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
wait_zone() { # MARKS PATTERN SECONDS
	local i
	for ((i = 0; i < $3; i += 2)); do
		zone_since "$1" | grep -qE "$2" && return 0
		sleep 2
	done
	return 1
}
fill() { # QUEST OUT [extra sed args...]
	local in=$1 out=$2
	shift 2
	sed -e "s/@ZONE@/$zone/g" -e "s/@X@/$x/g" -e "s/@Y@/$y/g" -e "s/@Z@/$z/g" "$@" "$in" >"$out"
}
quest_done() {
	local line ran total
	line=$(grep -E '^QUEST SUMMARY: [0-9]+ passed, 0 failed, [0-9]+ of [0-9]+ steps run' "$1" | tail -1)
	[[ -n $line ]] && ! grep -q 'QUEST FAIL' "$1" || return 1
	ran=$(sed -E 's/.* ([0-9]+) of ([0-9]+) steps run.*/\1/' <<<"$line")
	total=$(sed -E 's/.* ([0-9]+) of ([0-9]+) steps run.*/\2/' <<<"$line")
	((ran >= total - 1))
}
rules() { # LOG RESUME KEEPALIVE HOLD (reconnect.sh's quest)
	fill "$here/reconnect_rules.quest" "$work/rules.quest" -e "s/@RESUME@/$2/g" -e "s/@KEEPALIVE@/$3/g" -e "s/@HOLD@/$4/g"
	timeout 240 "$probe" "$host" "$user" "$passwd" --char "$char" --seconds 60 --quest "$work/rules.quest" >"$1" 2>&1
	quest_done "$1"
}
cleanup() {
	local code=$?
	trap - EXIT INT TERM HUP
	if [[ $rules_on == 1 ]]; then
		echo "== cleanup: restoring the rules"
		if rules "$work/cleanup.log" "$restore_resume" "$restore_keepalive" "$restore_hold"; then
			echo "   restored"
		else
			echo "!! WARNING: could not restore the rules. Do it by hand NOW (#rules setdb World:HailstoneResume $restore_resume;"
			echo "   #rules setdb Network:ZoneKeepaliveMS $restore_keepalive; #rules setdb Zone:ResumeHoldLinkDead $restore_hold;"
			echo "   #reload rules global)"
			code=1
		fi
	fi
	if [[ -n ${KEEP_WORK:-} ]]; then echo "work files kept in $work"; else rm -rf "$work"; fi
	exit "$code"
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP

mint() { # ROLE
	docker exec "$container" /server/bin/hs-control admin:token "$owner" --role "$1" --expires 1h --name "c58-$1" \
		2>/dev/null | sed -n 's/^Token: //p'
}
get_resume() { # TOKEN OUT: sets $status
	status=$(curl -s -o "$2" -w '%{http_code}' -H "Authorization: Bearer $1" "$url/api/v1/cluster/resume")
}
token=${HSC_TOKEN:-}
if [[ -z $token ]]; then
	token=$(mint gm)
	[[ -n $token ]] || { fail "no HSC_TOKEN and no gm token minted for $owner (hs-control admin:token)"; exit 1; }
	info "a 1 h gm token minted for $owner"
	ro=$(mint read_only)
	if [[ -n $ro ]]; then
		get_resume "$ro" "$work/ro.json"
		[[ $status == 403 ]] && pass "GET cluster/resume refused to read_only (403: cluster.read)" || fail "read_only got $status, expected 403"
	fi
fi

echo "== 1. before"
get_resume "$token" "$work/before.json"
[[ $status == 200 ]] || { fail "GET cluster/resume answered $status: $(head -c 300 "$work/before.json")"; exit 1; }
pass "GET cluster/resume: $(jq '.zones | length' "$work/before.json") zones reporting"
servers_before=$(jq -c '[.zones[].zone_server_id] | sort' "$work/before.json")
# hsctl runs in the container against the bridge address (hs-control answers only Host 127.0.0.1/localhost from the
# host side), as rotate.sh does
bridge=$(docker exec "$container" sh -c "hostname -i | awk '{print \$1}'")
if docker exec -e HSCTL_TOKEN="$token" "$container" /server/bin/hsctl --url "http://$bridge:3010" cluster resume \
	>"$work/hsctl.out" 2>&1 && grep -q '^TOTAL' "$work/hsctl.out"; then
	pass "hsctl cluster resume prints the table"
	sed -n '1,3p' "$work/hsctl.out" | sed 's/^/  /'
else
	fail "hsctl cluster resume did not print a TOTAL line:"
	head -3 "$work/hsctl.out" | sed 's/^/  /'
fi

echo "== 2. rules on"
zone_marks >"$work/run.marks"
rules_on=1
rules "$work/rules_on.log" true 500 true && pass "rules on: World:HailstoneResume true, Network:ZoneKeepaliveMS 500, Zone:ResumeHoldLinkDead true" ||
	{ fail "rules on: the quest did not finish"; exit 1; }

echo "== 3. the probe's run (about a minute, then the 90 s hold of its lost link)"
fill "$here/metrics.quest" "$work/metrics.quest"
timeout 400 stdbuf -oL "$probe" "$host" "$user" "$passwd" --char "$char" --seconds 300 --quest "$work/metrics.quest" \
	</dev/null >"$work/probe.log" 2>&1
# the A2 attach closes the parked game session as it answers on the hello's; a probe from client commit 877a030ad on
# waits for the hello's answer when the close comes first, so the run must pass
if quest_done "$work/probe.log"; then
	pass "the probe's run passed"
else
	fail "the probe's run:"
	grep 'QUEST FAIL' "$work/probe.log" | sed 's/^/  /'
fi
wait_zone "$work/run.marks" "Resume hold for \[$char\] ran out" 150 && pass "the probe's last hold ran out" ||
	fail "no \"Resume hold for [$char] ran out\" within 150 s"

echo "== 4. rules restored, then after"
if rules "$work/rules_restore.log" "$restore_resume" "$restore_keepalive" "$restore_hold"; then
	rules_on=0
	pass "rules restored"
else
	fail "rules restore: the quest did not finish (the EXIT trap tries once more)"
fi
sleep 8
zone_since "$work/run.marks" >"$work/run.zone"
get_resume "$token" "$work/after.json"
[[ $status == 200 ]] || { fail "GET cluster/resume (after) answered $status"; exit 1; }
servers_after=$(jq -c '[.zones[].zone_server_id] | sort' "$work/after.json")
[[ $servers_before == "$servers_after" ]] ||
	info "the zone servers reporting changed ($servers_before -> $servers_after): a gone zone takes its counters along"
# a zone counts from its boot: a zone server that kept reporting but booted another zone (or the same one again) in
# between started from zero, and the totals' increases do not compare
rebooted=$(jq -n --slurpfile b "$work/before.json" --slurpfile a "$work/after.json" \
	'[$a[0].zones[] as $z | $b[0].zones[] | select(.zone_server_id == $z.zone_server_id and .since != $z.since) |
	 "\(.zone_server_id) \(.zone)->\($z.zone)"] | join(", ")')
[[ $rebooted == '""' ]] || fail "zone servers booted a zone during the run (since changed: $rebooted); run again on a quiet server"
Z=$work/run.zone

# delta PATH: after - before of the total's counter at jq PATH
delta() { echo $(($(jq "(.total$1) // 0" "$work/after.json") - $(jq "(.total$1) // 0" "$work/before.json"))); }
lines() { grep -cE "$1" "$Z"; }
check() { # NAME JQ-PATH EXPECTED [MIN]
	local d
	d=$(delta "$2")
	[[ $d == "$3" ]] && pass "$1: +$d, as the zone logged" || fail "$1: +$d in hs-control, the zone logged $3"
	if [[ -n ${4:-} ]]; then
		((d >= $4)) || fail "$1: +$d, the run alone makes at least $4"
	fi
}
for r in "zone_in:zone-in:1" "refresh:refresh:" "backup_changed:backup changed:1" "accepted:accepted:1" "gm:gm:1"; do
	IFS=: read -r key name min <<<"$r"
	check "offers $key" ".offers.$key" "$(lines "Resume offer to \[[^]]*\] \($name\): generation")" "$min"
done
check "hellos" ".hellos.total" "$(lines 'Resume hello from \[[^]]*\] attempt')" 3
check "hellos dropped at step 1" ".hellos.dropped" "$(lines 'Resume hello from \[[^]]*\]: dropped at step 1')"
declare -A bits=([move]=1 [silence]=2 [out_of_session]=4 [socket_error]=8)
flags=$(grep -E 'Resume hello from \[[^]]*\] attempt' "$Z" | sed -nE 's/.* flags \[(0x[0-9a-f]+)\].*/\1/p')
for b in "${!bits[@]}"; do
	n=0
	for f in $flags; do (((f & ${bits[$b]}) != 0)) && n=$((n + 1)); done
	check "hello flag $b" ".hellos.flags.$b" "$n"
done
n=0
for f in $flags; do (((f & 15) == 0)) && n=$((n + 1)); done
check "hello flag none" ".hellos.flags.none" "$n"
for c in "A1:" "A2:1" "placeholder:" "D:"; do
	IFS=: read -r kase min <<<"$c"
	check "accepted $kase" ".accepted.$kase" "$(lines "(attached|accepted-ready) case \[$kase\]")" "$min"
done
i=0
for key in other bad_token expired not_owner loading not_here superseded rate_limited unknown_format; do
	if ((i == 8)); then
		n=$(($(lines ': refused \[8\] ') + $(lines 'refused \(reason 8\)')))
	elif ((i > 0)); then
		n=$(lines ": refused \[$i\] ")
	fi
	if ((i > 0)); then
		min=
		((i == 1)) && min=2
		check "refused $key" ".refused.$key" "$n" "$min"
	fi
	i=$((i + 1))
done
i=1
for key in planned_move failover reconnect afk_return client_asked gm; do
	min=
	case $key in reconnect | client_asked | gm) min=1 ;; esac
	check "resyncs $key" ".resyncs.$key" "$(lines "Resync \[[0-9]+\] for \[[^]]*\]: reason \[$i\]")" "$min"
	i=$((i + 1))
done
rl=$(grep -E 'Resync \[[0-9]+\] for \[[^]]*\]: reason \[' "$Z")
check "resync records" ".resyncs.records" "$(sed -nE 's/.*\[([0-9]+)\] spawn records.*/\1/p' <<<"$rl" | awk '{s += $1} END {print s + 0}')"
check "resync bytes" ".resyncs.bytes" "$(sed -nE 's/.*\], \[([0-9]+)\] bytes, \[.*/\1/p' <<<"$rl" | awk '{s += $1} END {print s + 0}')"
check "holds" ".holds.started" "$(lines 'Resume hold for \[[^]]*\] \([^)]*\): held for')" 2
check "holds ran out" ".holds.ran_out" "$(lines 'Resume hold for \[[^]]*\] ran out')" 1
silences=$(sed -nE 's/.*silence to resync end \[([0-9]+)\] ms.*/\1/p' "$Z")
check "silence samples" ".silence_to_resync_end.count" "$(grep -c . <<<"$silences")" 1
if [[ -n $silences ]]; then
	lo=$(sort -n <<<"$silences" | head -1) hi=$(sort -n <<<"$silences" | tail -1)
	p50=$(jq '.total.silence_to_resync_end.p50_ms' "$work/after.json")
	p99=$(jq '.total.silence_to_resync_end.p99_ms' "$work/after.json")
	info "silence to resync end this run: $lo-$hi ms; the totals' p50 $p50 ms, p99 $p99 ms"
	if [[ $(jq '.silence_to_resync_end.count // 0' <<<"$(jq '.total' "$work/before.json")") == 0 ]]; then
		((p50 >= lo && p50 <= hi && p99 >= lo && p99 <= hi)) && pass "p50 and p99 within this run's samples" ||
			fail "p50 $p50 / p99 $p99 outside this run's samples $lo-$hi"
	fi
fi
info "buffer: overflows +$(delta .buffer.overflows), trims +$(delta .buffer.trims) (no log line to compare)"
exit $failed
