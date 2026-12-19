#!/usr/bin/env bash
# S5-20. Run on the Docker host with HSCTL_TOKEN, HSCTL_URL, and one probe already in ZONE.
# Supply the primary PID from hsctl cluster explicitly. This kills that test zone host.
# Example: s5_20_takeover.sh qeynos2 174
# Checks recovery of the zone and its player record. Client reconnect is a separate C5-6 check.
set -euo pipefail
zone=${1:?zone short name}
pid=${2:?test zone host PID}
[[ $zone =~ ^[a-zA-Z0-9_]+$ && $pid =~ ^[1-9][0-9]+$ && $pid -gt 1 ]] || exit 2
container=${HSC_CONTAINER:-hailstorm-server}
: "${HSCTL_TOKEN:?}" "${HSCTL_URL:?}"
cluster() { docker exec -e HSCTL_TOKEN -e HSCTL_URL "$container" /server/bin/hsctl --json cluster; }
before=$(cluster)
owner() {
	jq -er --arg z "$zone" --argjson p "$pid" '
	  .hosts[] | select(.connected and .pid == $p and .metrics_age_s < 10)
	  | select((.zones | length) == 1) | .host as $h | .zones[]
	  | select(.zone == $z and .instance_id == 0 and .players == 1 and (.backup | length) > 0)
	  | [$h,.backup] | @tsv'
}
read -r primary backup < <(owner <<<"$before") || { echo "Expected one zone with one player and a backup on PID $pid"; exit 1; }
backup_pid=$(jq -er --arg b "$backup" '.hosts[] | select(.connected and .host == $b) | .pid' <<<"$before")
last=$(jq '[.takeovers.recent[].id] | max // 0' <<<"$before")
# Wait for a new good frame report. Logs from a previous incarnation of a PID can survive a container restart.
log=/server/logs/zone/zone_$backup_pid.log
first=$(docker exec "$container" wc -l "$log" | awk '{print $1}')
for i in {1..20}; do
	if docker exec "$container" tail -n "+$((first+1))" "$log" |
		grep -F "HS_COPY side=backup zone=$zone@0 from=$primary " | grep ' good=1 '; then break; fi
	[ "$i" -lt 20 ] || { echo "No fresh backup"; exit 1; }
	sleep 1
done
# The grant case waits for a timer after the fresh backup. A missing grant must
# never kill the host. Recheck placement and process identity just before the kill.
if [[ -n ${S520_GRANT_LOG:-} ]]; then
	for i in {1..1500}; do
		grep -q 'chat: s520 grant issued' "$S520_GRANT_LOG" && break
		sleep .02
	done
	grep -q 'chat: s520 grant issued' "$S520_GRANT_LOG"
fi
[ "$(cluster | owner)" = "$(owner <<<"$before")" ]
docker exec "$container" sh -ec 'test "$(cat /proc/$1/comm)" = zonehost && kill -9 "$1"' sh "$pid"
for i in {1..30}; do
	after=$(cluster)
	if jq -e --arg z "$zone" --arg a "$primary" --arg b "$backup" --argjson last "$last" '
	    any(.hosts[]; .connected and .host == $b and any(.zones[]; .zone == $z and .instance_id == 0 and .state == "running"))
	    and any(.takeovers.recent[]; .id > $last and .zone == ($z+"@0") and .from == $a and .to == $b
	      and .ok and .after_ms <= 3000 and (.what | contains("[1] player(s)")))' <<<"$after" >/dev/null; then
		jq --argjson last "$last" '.takeovers.recent[] | select(.id > $last)' <<<"$after"
		exit 0
	fi
	sleep 0.25
done
jq .takeovers <<<"$after"
exit 1
