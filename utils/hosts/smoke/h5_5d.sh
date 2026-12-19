#!/usr/bin/env bash
# Slice H5-5d, live checks (docs/server/zone-hosts.md 4.11 and H5-5d; client-resume.md 7.2): the zone host's resume
# endpoint and RelayedStream. A probe in a zone of a hand-started host says hello to the host's resume port (the
# block's first port), not to its zone's port; the endpoint's thread (h:resume) routes it by the token's zone to that
# zone's thread, which attaches it to the player's Client as case A1 (client-resume.md 7.3) over a RelayedStream. Run
# on the Docker host of the test server with world and zones built from the H5-5d branch (or later), bin/zonehost
# installed (a link to zone), world's zone ports below the block (7000-7049, as for h5_5a.sh), hs-control's
# resume.key in place, and a playprobe from hailstone-client branch zone-resume (C5-0's `hello ... to HOST:PORT`).
#
#   MARIADB='<client command for the player database>' PLAYPROBE=<playprobe> \
#       utils/hosts/smoke/h5_5d.sh HOST[:PORT] USER PASS CHAR
#
#   CHAR          a GM of status 255 (#rules setdb, #reload rules global, #zone)
#   CONTAINER     the server container (default hailstorm-server)
#   ZONEHOST_BIN  the host binary inside the container (default /server/bin/zonehost)
#   HOST_NAME     the host's name (default t5d); HOST_PORTS its block (default 7050-7074: the resume port is 7050)
#   HOST_ZONES    two zones for the host, comma separated (default qeynos2,qeynos); neither may run elsewhere
#   OTHER_ZONE    a zone NOT on the host (default qrg: world boots it in a legacy process) for the not-owner check
#   RESUME_ADDR   the address the probe reaches the host's resume port at (default HOST's address part)
#   CTL           the host's control FIFO inside the container (default /tmp/hs_h5_5d.ctl)
#   BOOT_WAIT     seconds for the host's zones to boot (default 180)
#   MARIADB       the client command for the player database, as one string (never printed): the script reads
#                 World:HailstoneResume and Network:ZoneKeepaliveMS (ruleset RULESET, default "default") before it
#                 changes them, and restores them afterwards. Read-only: SELECTs
#   RESTORE_RESUME, RESTORE_KEEPALIVE   the values to restore instead (both or neither; one of the two ways is required)
#   H5_5D_LOGS    where the quests' and the host's logs are copied (default /tmp)
#
# Steps (PASS/FAIL/INFO per check; exit 1 if any failed):
#   0. preflight: the binary; the host's zones not running elsewhere; nothing listens on the block.
#   1. the host starts with its two zones: its output has "Resume endpoint: listening on UDP port [LOW]" and a thread
#      named h:resume, and no "No resume endpoint" line (the endpoint refuses a port another socket holds); UDP LOW is
#      open (the endpoint) and the zones are on LOW+1, LOW+2.
#   2. the rules on (World:HailstoneResume true, Network:ZoneKeepaliveMS 500; offers_rules_on.quest).
#   3. h5_5d_notowner.quest in OTHER_ZONE (not on the host): a hello to RESUME_ADDR:LOW is refused 3 (not owner) by
#      the endpoint, and a tampered one refused 1 (the MAC is checked before the zone: 5.4's order); the game session
#      lives on. The host's output has the endpoint's "refused [3]" and "refused [1]" lines.
#   4. h5_5d_attach.quest in Z1 (on the host): a hello to RESUME_ADDR:LOW (not Z1's port) is accepted: the endpoint
#      logs "routed" and "relayed to zone [Z1's id/0]"; Z1's zone log has "Resume stream from [..] relayed by the
#      host's resume endpoint" and "attached case [A1]" with a resync of every scope (0x3ff), and no "New client from"
#      for that stream. The probe's old game session is closed by the attach (no resume engine before CR3), so the
#      relayed session is the player's until the probe goes; then the zone holds the link death (C5-4b) through the
#      relay ("Resume hold for [CHAR] (stream lost): held") and the endpoint logs the relay's end.
#   5. a stock zone-in on the resume port is closed there: soe_zone_entry.py (python3 on this machine) opens an SOE
#      session to RESUME_ADDR:LOW and sends a RoF2 OP_ZoneEntry; the endpoint logs "closed a [RoF2_zone] stream ...
#      only resume hellos are taken here" and the session gets a SessionDisconnect.
#   6. SIGTERM: the host's zones end, the endpoint logs "Resume endpoint: stopped" with its counts, the host ends, no
#      "[Crash]" line.
#   7. the rules restored (also from the EXIT trap).
set -u
[ $# -eq 4 ] || { sed -n '9,26p' "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
resume_smoke=$(cd "$here/../../hailstone_resume/smoke" && pwd)
host=$1 user=$2 pass=$3 char=$4
probe=${PLAYPROBE:-playprobe}
ct=${CONTAINER:-hailstorm-server}
bin=${ZONEHOST_BIN:-/server/bin/zonehost}
hname=${HOST_NAME:-t5d}
ports=${HOST_PORTS:-7050-7074}
zones=${HOST_ZONES:-qeynos2,qeynos}
other=${OTHER_ZONE:-qrg}
ctl=${CTL:-/tmp/hs_h5_5d.ctl}
boot_wait=${BOOT_WAIT:-180}
logs=${H5_5D_LOGS:-/tmp}
mkdir -p "$logs"
ruleset=${RULESET:-default}
z1=${zones%%,*} z2=${zones#*,}
low=${ports%-*} hi=${ports#*-}
resume_addr=${RESUME_ADDR:-${host%%:*}}

restore_resume=${RESTORE_RESUME:-} restore_keepalive=${RESTORE_KEEPALIVE:-}
if [[ -n $restore_resume || -n $restore_keepalive ]]; then
	[[ -n $restore_resume && -n $restore_keepalive ]] || { echo "give both RESTORE_RESUME and RESTORE_KEEPALIVE, or neither"; exit 2; }
elif [[ -n ${MARIADB:-} ]]; then
	rule_now() { # NAME DEFAULT
		local v
		v=$($MARIADB --skip-column-names -e "SELECT v.rule_value FROM rule_values v JOIN rule_sets s ON s.ruleset_id = v.ruleset_id WHERE s.name = '$ruleset' AND v.rule_name = '$1' LIMIT 1") || return 1
		echo "${v:-$2}"
	}
	restore_resume=$(rule_now World:HailstoneResume false) && restore_keepalive=$(rule_now Network:ZoneKeepaliveMS 9000) ||
		{ echo "cannot read the rules through MARIADB (ruleset [$ruleset])"; exit 2; }
else
	echo "set MARIADB (to read the current rules) or RESTORE_RESUME and RESTORE_KEEPALIVE"
	exit 2
fi
case $restore_resume in true | false | 1 | 0) ;; *) echo "World:HailstoneResume to restore is [$restore_resume]"; exit 2 ;; esac
[[ $restore_keepalive =~ ^[0-9]+$ ]] || { echo "Network:ZoneKeepaliveMS to restore is [$restore_keepalive]"; exit 2; }
echo "== the rules to restore afterwards: World:HailstoneResume $restore_resume, Network:ZoneKeepaliveMS $restore_keepalive"

work=$(mktemp -d)
hpid=
rules_on=0
failed=0
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; failed=1; }
info() { echo "INFO $*"; }
inct() { docker exec "$ct" sh -c "$1"; }

quest_done() {
	local line ran total
	line=$(grep -E '^QUEST SUMMARY: [0-9]+ passed, 0 failed, [0-9]+ of [0-9]+ steps run' "$1" | tail -1)
	[[ -n $line ]] && ! grep -q 'QUEST FAIL' "$1" || return 1
	ran=$(sed -E 's/.* ([0-9]+) of ([0-9]+) steps run.*/\1/' <<<"$line")
	total=$(sed -E 's/.* ([0-9]+) of ([0-9]+) steps run.*/\2/' <<<"$line")
	((ran >= total - 1))
}
fill() { # QUEST OUT
	sed -e "s/@Z1@/$z1/g" -e "s/@OTHER@/$other/g" -e "s/@RESUME_ADDR@/$resume_addr/g" -e "s/@RESUME_PORT@/$low/g" \
		-e "s/@RESUME@/$restore_resume/g" -e "s/@KEEPALIVE@/$restore_keepalive/g" "$1" >"$2"
}
play() { # NAME QUEST-FILE: one login of CHAR; its log $work/NAME.log
	timeout 400 stdbuf -oL "$probe" "$host" "$user" "$pass" --char "$char" --seconds 300 --quest "$2" \
		</dev/null >"$work/$1.log" 2>&1
}
rules() { # LOG QUEST-SOURCE
	fill "$2" "$work/rules.quest"
	timeout 240 "$probe" "$host" "$user" "$pass" --char "$char" --seconds 60 --quest "$work/rules.quest" >"$1" 2>&1
	quest_done "$1"
}
zone_marks() { inct 'for f in /server/logs/zone/*.log; do [ -f "$f" ] && echo "$(wc -l <"$f") $f"; done' 2>/dev/null; }
zone_since() { # MARKS-FILE
	docker exec -i "$ct" sh -c '
		marks=$(cat)
		for f in /server/logs/zone/*.log; do
			[ -f "$f" ] || continue
			n=$(printf "%s\n" "$marks" | awk -v f="$f" "\$2 == f { print \$1 }")
			tail -n +"$(( ${n:-0} + 1 ))" "$f"
		done' <"$1"
}
host_out_lines() { inct "wc -l < /tmp/h5_5d_host.out" 2>/dev/null || echo 0; }
host_since() { inct "tail -n +$(($1 + 1)) /tmp/h5_5d_host.out"; }
status() { inct "cat '$ctl.status' 2>/dev/null" | tail -n +2; }
state_of() { status | awk -v z="$1" '$1 == z { print $4 }'; }
port_of() { status | awk -v z="$1" '$1 == z { print $3 }'; }
udp_open() { # PORT: a UDP listener on it inside the container
	local h
	h=$(printf '%04X' "$1")
	inct "cat /proc/net/udp /proc/net/udp6 2>/dev/null" | awk -v h=":$h" 'NR > 1 && index($2, h) == length($2) - 4 { f = 1 } END { exit !f }'
}

cleanup() {
	local code=$?
	trap - EXIT INT TERM HUP
	if [[ $rules_on == 1 ]]; then
		echo "== cleanup: restoring the rules"
		if rules "$work/cleanup.log" "$resume_smoke/offers_rules_restore.quest"; then
			echo "   restored"
		else
			echo "!! WARNING: could not restore the rules. Do it by hand NOW (#rules setdb World:HailstoneResume $restore_resume;"
			echo "   #rules setdb Network:ZoneKeepaliveMS $restore_keepalive; #reload rules global)"
			code=1
		fi
	fi
	if [[ -n $hpid ]] && inct "kill -0 $hpid" 2>/dev/null; then
		echo "  (stopping the host $hpid)"
		inct "kill -TERM $hpid" 2>/dev/null
	fi
	inct "cat /tmp/h5_5d_host.out" >"$work/h5_5d_host.log" 2>/dev/null
	cp "$work"/*.log "$logs"/ 2>/dev/null
	rm -rf "$work"
	exit "$code"
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP

# 0. preflight
inct "[ -x '$bin' ]" || { fail "no $bin in $ct (install the build's bin/zonehost)"; exit 1; }
for z in $z1 $z2; do
	if inct "for f in /proc/[0-9]*/task/[0-9]*/comm; do [ \"\$(cat \$f 2>/dev/null)\" = 'z:$z' ] && echo x; done" | grep -q x; then
		fail "zone $z already runs: stop it first (or set HOST_ZONES)"; exit 1
	fi
done
for p in $(seq "$low" "$hi"); do
	udp_open "$p" && { fail "UDP $p of the block is in use (world's pool must end below $low)"; exit 1; }
done
pass "preflight: $bin, zones $zones not running, block $ports free"

# 1. the host and its endpoint
inct "rm -f '$ctl.status'; cd /server && nohup '$bin' --host '$hname' --ports '$ports' --zones '$zones' --control '$ctl' \
	> /tmp/h5_5d_host.out 2>&1 &"
for ((i = 0; i < boot_wait; i++)); do
	[[ $(state_of "$z1") == running && $(state_of "$z2") == running ]] && break
	sleep 1
done
hpid=$(inct "pgrep -n -f -- '^$bin --host $hname '")
[[ -n $hpid && $(state_of "$z1") == running && $(state_of "$z2") == running ]] ||
	{ fail "boot: the host's zones are not running (status: $(status | tr '\n' ';'))"; inct "tail -30 /tmp/h5_5d_host.out"; exit 1; }
pass "boot: host $hpid runs $z1 on $(port_of "$z1") and $z2 on $(port_of "$z2")"
inct "grep -q 'Resume endpoint: listening on UDP port \[$low\]' /tmp/h5_5d_host.out" &&
	pass "endpoint: listening on UDP $low" || fail "endpoint: no 'Resume endpoint: listening on UDP port [$low]' line"
inct "grep -q 'No resume endpoint' /tmp/h5_5d_host.out" &&
	fail "endpoint: $(inct "grep -m1 'No resume endpoint' /tmp/h5_5d_host.out")"
inct "grep -qx 'h:resume' /proc/$hpid/task/*/comm" && pass "endpoint: thread h:resume in the host" ||
	fail "endpoint: no thread named h:resume in $hpid"
udp_open "$low" && pass "endpoint: UDP $low is open" || fail "endpoint: nothing listens on UDP $low"
[[ $(port_of "$z1") == $((low + 1)) ]] && pass "ports: $z1 on $((low + 1)) (above the resume port)" ||
	fail "ports: $z1 on $(port_of "$z1")"

# 2. the rules
rules_on=1
rules "$work/rules_on.log" "$resume_smoke/offers_rules_on.quest" &&
	pass "rules on: World:HailstoneResume true, Network:ZoneKeepaliveMS 500" || { fail "rules on: the quest did not finish"; exit 1; }

# 3. not owner, from the endpoint
fill "$here/h5_5d_notowner.quest" "$work/notowner.quest"
mark=$(host_out_lines)
play notowner "$work/notowner.quest"
quest_done "$work/notowner.log" && pass "not owner: the probe's checks (refused 3, refused 1, the game session on)" ||
	{ fail "not owner: the probe's checks:"; grep -E 'QUEST FAIL' "$work/notowner.log" | sed 's/^/  /'; }
host_since "$mark" >"$work/notowner.host"
grep -qE "Resume endpoint: hello from .*refused \[3\] \(not owner\) at step \[5\]" "$work/notowner.host" &&
	pass "not owner: the endpoint refused 3 at step 5" || fail "not owner: no endpoint 'refused [3]' line"
grep -qE "Resume endpoint: hello from .*refused \[1\] \(bad token\) at step \[3\]" "$work/notowner.host" &&
	pass "not owner: the tampered token refused 1 at step 3 (before the zone)" || fail "not owner: no endpoint 'refused [1]' line"
grep -q "routed" "$work/notowner.host" && fail "not owner: the endpoint routed a hello for $other"

# 4. attached through the host
fill "$here/h5_5d_attach.quest" "$work/attach.quest"
zone_marks >"$work/attach.marks"
mark=$(host_out_lines)
play attach "$work/attach.quest"
sleep 5
zone_since "$work/attach.marks" >"$work/attach.zone"
host_since "$mark" >"$work/attach.host"
quest_done "$work/attach.log" && pass "attach: the probe's hello to $resume_addr:$low was accepted" ||
	{ fail "attach: the probe's checks:"; grep -E 'QUEST FAIL' "$work/attach.log" | sed 's/^/  /'; }
grep -qE "Resume endpoint: hello from .*routed, zone \[$z1\]" "$work/attach.host" &&
	pass "attach: the endpoint routed the hello to $z1" || fail "attach: no endpoint 'routed, zone [$z1]' line"
grep -qE "Resume endpoint: the stream from .* relayed to zone" "$work/attach.host" &&
	pass "attach: the endpoint relayed the stream" || fail "attach: no 'relayed to zone' line"
grep -q "relayed by the host's resume endpoint" "$work/attach.zone" &&
	pass "attach: $z1 took the relayed stream" || fail "attach: no 'relayed by the host's resume endpoint' line in a zone log"
line=$(grep -E "attached case \[A1\]" "$work/attach.zone" | head -1)
[[ -n $line ]] && pass "attach: $z1 attached the relayed stream as case A1" || fail "attach: no 'attached case [A1]' line"
grep -qE "resync \[[1-9][0-9]*\] scope \[0x3ff\]" <<<"$line" && pass "attach: a resync of every scope followed" ||
	fail "attach: no resync of scope 0x3ff on the attach line"
where=$(sed -nE "s/.*Resume stream from \[([^]]+)\] relayed.*/\1/p" "$work/attach.zone" | head -1)
if [[ -n $where ]] && grep -q "New client from \[${where%:*}\]:\[${where##*:}\]" "$work/attach.zone"; then
	fail "attach: the zone made a Client for the relayed stream $where"
else
	pass "attach: no new Client for the relayed stream"
fi
for ((i = 0; i < 120; i += 5)); do
	zone_since "$work/attach.marks" | grep -qE "Resume hold for \[$char\] \(stream lost\): held" && break
	sleep 5
done
zone_since "$work/attach.marks" | grep -qE "Resume hold for \[$char\] \(stream lost\): held" &&
	pass "attach: the relayed stream's loss was held (C5-4b) once the probe went" ||
	info "attach: no hold line within 120 s of the probe's end (the relay may still be up: see the host log)"
host_since "$mark" | grep -E "Resume endpoint: relay for .* ended" | head -1 | sed 's/^/INFO attach: /'

# 5. a stock zone-in on the resume port
mark=$(host_out_lines)
python3 -I "$here/soe_zone_entry.py" "$resume_addr" "$low" Zoneinprobe 5 >"$work/zonein.log" 2>&1 &&
	pass "zone-in: the SOE session to $resume_addr:$low was closed by the endpoint" ||
	{ fail "zone-in: the session was not closed:"; sed 's/^/  /' "$work/zonein.log"; }
sleep 1
host_since "$mark" | grep -qE "Resume endpoint: closed a \[RoF2_zone\] stream from .*only resume hellos are taken here" &&
	pass "zone-in: the endpoint closed the RoF2_zone stream" || fail "zone-in: no 'closed a [RoF2_zone] stream' line"

# 6. SIGTERM
mark=$(host_out_lines)
inct "kill -TERM $hpid"
for ((i = 0; i < 60; i++)); do inct "kill -0 $hpid" 2>/dev/null || break; sleep 1; done
if inct "kill -0 $hpid" 2>/dev/null; then
	fail "shutdown: the host still runs 60 s after SIGTERM"
else
	pass "shutdown: the host ended after SIGTERM in ${i} s"
	hpid=
fi
host_since "$mark" >"$work/stop.host"
line=$(grep -E "Resume endpoint: stopped" "$work/stop.host" | head -1)
[[ -n $line ]] && pass "shutdown: ${line#*Resume endpoint: }" || fail "shutdown: no 'Resume endpoint: stopped' line"
grep -q "\[Crash\]" "$work/stop.host" && fail "shutdown: a [Crash] line in the host's output" || pass "shutdown: no crash line"

# 7. the rules back
if rules "$work/rules_restore.log" "$resume_smoke/offers_rules_restore.quest"; then
	rules_on=0
	pass "rules restored: World:HailstoneResume $restore_resume, Network:ZoneKeepaliveMS $restore_keepalive"
else
	fail "rules restore: the quest did not finish (the EXIT trap tries again)"
fi
exit "$failed"
