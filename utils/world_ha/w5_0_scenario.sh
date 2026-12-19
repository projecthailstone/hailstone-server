#!/usr/bin/env bash
# Step 5 slice W5-0 (docs/server/world-ha.md 1.8): sets up the scenario that w5_0_world_restart.sh measures, with
# hailstone-client's playprobe, so the run needs no person at a client. Run on the Docker host of the test server.
#
#   utils/world_ha/w5_0_scenario.sh start      # probes log in and stay W50_HOLD seconds; returns once the scenario
#                                              # is in the database (or after 120 s, with what is missing)
#   utils/world_ha/w5_0_scenario.sh newgroup   # after the restart: two more characters form a new group
#   utils/world_ha/w5_0_scenario.sh bootzone   # after the restart: W50_CLOCK #zones into W50_CLOCK_ZONE, so a zone
#                                              # boots and logs the new world's clock
#   utils/world_ha/w5_0_scenario.sh after      # newgroup and bootzone together (w5_0_world_restart.sh's
#                                              # W50_AFTER_CMD)
#   utils/world_ha/w5_0_scenario.sh stop       # ends the probes and prints what the clients saw
#
# Characters, each "account:password:character" (never printed). Each needs its own account, or a login kicks the
# other session:
#   W50_LEADER   GM (status 80 or more, for #zone and #time); invites W50_MEMBER to a group; says #time every 60 s
#   W50_MEMBER   GM as well (its quest also says #time every 60 s, and #zone when W50_ZONE_B is set; both are GM
#                commands, and a refused #zone leaves the quest waiting forever); accepts the invite; must end in
#                another zone than the leader (camp it there, or set W50_ZONE_B)
#   W50_TRADER   camped in the bazaar with priced items in a Trader's Satchel; starts trader mode
#   W50_SELLER   camped beside a merchant with an item whose name contains W50_SELL_ITEM; sells one, then camps
#   W50_GUILD    a guild member; just stays online
#   W50_NEW_A, W50_NEW_B   (newgroup) two more characters; A invites B after the restart
#   W50_CLOCK    (bootzone) a GM, for #zone; after the restart it #zones into W50_CLOCK_ZONE
#   W50_CLOCK_ZONE  (bootzone) a zone that is not running when world is killed (nobody in it, not a static zone), so
#                it boots after the restart and asks the new world for the time; zones that stayed up never ask
#                again (Zone::GetTimeSync), so only a newly booted zone shows the new world's clock
# Other settings:
#   W50_HOST      the login address (default 127.0.0.1:5999)
#   W50_ZONE_A, W50_ZONE_B   zones the leader and member move to with #zone first (default: stay where they are)
#   W50_SELL_ITEM item name text to sell (required for the seller)
#   W50_HOLD      seconds the probes stay in game (default 900)
#   W50_PROBES    directory for the probe logs and pids (default /tmp/w5_0_probes)
#   PLAYPROBE     the playprobe binary (default: playprobe on PATH); EQ_GAME_DIR as for tools/live_smoke.sh
set -u

probe=${PLAYPROBE:-playprobe}
host=${W50_HOST:-127.0.0.1:5999}
hold=${W50_HOLD:-900}
dir=${W50_PROBES:-/tmp/w5_0_probes}
here=$(cd "$(dirname "$0")" && pwd)

# launch ROLE SPEC SECONDS ARGS...: one probe in the background; log $dir/ROLE.log, pid $dir/ROLE.pid
launch() {
	local role=$1 spec=$2 secs=$3 user pass char
	shift 3
	[ -n "$spec" ] || { echo "W50_$(echo "$role" | tr a-z A-Z) is not set"; return 1; }
	user=${spec%%:*}
	pass=${spec#*:}
	char=${pass#*:}
	pass=${pass%%:*}
	timeout $((secs + 120)) stdbuf -oL "$probe" "$host" "$user" "$pass" --char "$char" --seconds "$secs" "$@" \
		>"$dir/$role.log" 2>&1 &
	echo $! >"$dir/$role.pid"
	echo "started $role ($char), log $dir/$role.log"
}

charname() { local s=${1#*:}; echo "${s#*:}"; }

# a quest that optionally moves to ZONE, then says #time every 60 s for SECONDS (a --quest run camps when its steps
# are done, so the waits keep it in game)
time_quest() {
	local f=$1 zone=$2 secs=$3 i
	{
		echo "# W5-0: stay in game, note the EQ time every minute (the chat lines \"It is currently ...\")"
		[ -n "$zone" ] && echo "zone $zone"
		for ((i = 0; i < secs / 60; i++)); do
			echo "say #time"
			echo "wait 58"
		done
	} >"$f"
}

start() {
	mkdir -p "$dir"
	command -v "$probe" >/dev/null || [ -x "$probe" ] || { echo "playprobe not found (set PLAYPROBE)"; return 1; }
	[ -n "${W50_SELL_ITEM:-}" ] || { echo "W50_SELL_ITEM is not set"; return 1; }

	# the sale first: it ends by itself
	launch seller "${W50_SELLER:-}" 90 --shop any --shop-fallback 0 --sell "$W50_SELL_ITEM" || return 1
	launch guild "${W50_GUILD:-}" "$hold" || return 1
	launch trader "${W50_TRADER:-}" "$hold" --market-zone bazaar --trader 100 --market-seconds "$hold" || return 1
	time_quest "$dir/member.quest" "${W50_ZONE_B:-}" "$hold"
	launch member "${W50_MEMBER:-}" "$hold" --quest "$dir/member.quest" --group-accept 1 || return 1
	sleep 10
	time_quest "$dir/leader.quest" "${W50_ZONE_A:-}" "$hold"
	launch leader "${W50_LEADER:-}" "$hold" --quest "$dir/leader.quest" --group-invite "$(charname "${W50_MEMBER:-}")" ||
		return 1

	local end=$(($(date +%s) + 120)) missing snap
	snap=$(mktemp -d)
	while [ "$(date +%s)" -lt "$end" ]; do
		sleep 10
		# a failed check (a query error) is never "nothing missing"
		if ! missing=$("$here/w5_0_world_restart.sh" check "$snap" 2>&1); then
			echo "the scenario check failed:"
			echo "$missing" | sed 's/^/  /'
			rm -rf "$snap"
			return 1
		fi
		[ -z "$missing" ] && { echo "scenario in place"; rm -rf "$snap"; return 0; }
	done
	rm -rf "$snap"
	echo "after 120 s the scenario still lacks:"
	echo "$missing" | sed 's/^/  - /'
	echo "see the probe logs in $dir"
	return 1
}

newgroup() {
	mkdir -p "$dir"
	launch new_b "${W50_NEW_B:-}" 90 --group-accept 1 || return 1
	sleep 8
	launch new_a "${W50_NEW_A:-}" 90 --group-invite "$(charname "${W50_NEW_B:-}")" || return 1
	wait
}

# a probe that #zones into W50_CLOCK_ZONE and says #time there (the answer is that new zone's clock, as world gave it)
bootzone() {
	mkdir -p "$dir"
	[ -n "${W50_CLOCK_ZONE:-}" ] || { echo "W50_CLOCK_ZONE is not set"; return 1; }
	{
		echo "# W5-0: boot a zone after the restart, so it asks the new world for the time"
		echo "zone $W50_CLOCK_ZONE"
		echo "say #time"
		echo "wait 20"
	} >"$dir/clock.quest"
	launch clock "${W50_CLOCK:-}" 90 --quest "$dir/clock.quest" || return 1
	wait
}

# both after-restart steps, side by side
after() {
	newgroup &
	bootzone &
	wait
}

stop() {
	local f role
	for f in "$dir"/*.pid; do
		[ -e "$f" ] || continue
		kill "$(cat "$f")" 2>/dev/null
		rm -f "$f"
	done
	sleep 2
	for role in leader member trader seller guild new_a new_b clock; do
		[ -s "$dir/$role.log" ] || continue
		echo "== $role ($dir/$role.log)"
		# what the client saw: the clock, the group, the trader, the world link
		grep -aiE 'It is currently|group|trader|world server|disconnect|zon(e|ing)|QUEST (FAIL|SUMMARY)' "$dir/$role.log" |
			tail -40
	done
}

case ${1:-} in
start) start ;;
newgroup) newgroup ;;
bootzone) bootzone ;;
after) after ;;
stop) stop ;;
*) sed -n '2,13p' "$0"; exit 2 ;;
esac
