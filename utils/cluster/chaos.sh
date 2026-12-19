#!/usr/bin/env bash
# Destructive fault injection, scoped to the local Hailstorm cluster.
# Requires two live fixture players in separate zones. A failed assertion exits nonzero.
set -euo pipefail
umask 077
export HSCTL_URL=http://10.78.0.10:3010
: "${HSCTL_TOKEN:?}" "${OUT:?}"
case_id=${1:?case 1-12}
[[ "$case_id" =~ ^([1-9]|1[012])$ ]]
mkdir -p "$OUT"
control=hailstorm-control
a=hailstorm-zonehost-a
lan=hailstorm-cluster_lan
for c in "$control" "$a" hailstorm-zonehost-b; do
    [[ $(docker inspect -f '{{index .Config.Labels "com.docker.compose.project"}}' "$c") == hailstorm-cluster ]]
done
[[ $(docker inspect -f '{{index .Config.Labels "com.docker.compose.project"}}' hailstorm-db) == hailstorm-test ]]
ctl() { docker exec -e HSCTL_URL -e HSCTL_TOKEN "$control" /server/wave-bin/hsctl --json "$@"; }
sql() { docker exec hailstorm-db sh -ec 'MYSQL_PWD="$MARIADB_ROOT_PASSWORD" exec mariadb -N -uroot "$MARIADB_DATABASE" -e "$1"' sh "$1"; }
world_pid() {
    sql "SELECT pid FROM hs_holders WHERE kind=1 AND role=$1 AND heartbeat_at>NOW(3)-INTERVAL 5 SECOND ORDER BY heartbeat_at DESC LIMIT 1"
}
signal_child() {
    [[ "$2" =~ ^[0-9]+$ && $2 -gt 1 ]]
    docker exec "$1" sh -ec 'test "$(cat /proc/$1/comm)" = "$2" && kill -"$3" "$1"' sh "$2" "$3" "$4"
}
healthy() {
    [[ -n $(world_pid 1) ]] &&
    ctl cluster | jq -e '[.hosts[] | select(.connected and (.isolation|not) and .metrics_age_s < 15)] | length >= 2' >/dev/null
}
eventually() {
    local attempts=$1; shift
    for ((i=0; i<attempts; ++i)); do
        if "$@" 2>/dev/null; then return 0; fi
        sleep .25
    done
    echo "timeout waiting for $*" >&2
    return 1
}
snapshot() {
    sql "SELECT i.character_id,i.slot_id,i.item_id,i.charges FROM inventory i JOIN character_data c ON c.id=i.character_id
         WHERE c.name REGEXP '^(Sevqa[a-j]|Eight[ab])rin$' ORDER BY 1,2,3,4;
         SELECT m.* FROM character_currency m JOIN character_data c ON c.id=m.id
         WHERE c.name REGEXP '^(Sevqa[a-j]|Eight[ab])rin$' ORDER BY m.id"
}
restore() {
    case "$1" in
        drain) ctl host undrain 1 >/dev/null;;
        pause) docker unpause "$a";;
        split) docker network connect --ip 10.77.0.11 "$lan" "$a";;
        world) signal_child "$control" "$leader" world CONT || true;;
        host) signal_child "$a" "$pid" zonehost CONT || true;;
        start) docker start "$a";;
    esac
}
fix=""
trap 'restore "$fix"' EXIT
eventually 160 healthy
ctl cluster > "$OUT/start.json"
jq -e '[.hosts[] | select(.connected) | .zones[] | select(.players>0)] | length>=2' "$OUT/start.json" >/dev/null
snapshot > "$OUT/before"
test -s "$OUT/before"
leader=$(world_pid 1)
read -r pid zone backup < <(jq -er '.hosts[] | select(.node=="zonehost-a" and .connected and (.isolation|not)) |
    .pid as $p | .zones[] | select(.players>0 and (.backup|length)>0) | [$p,.zone,.backup]|@tsv' "$OUT/start.json")
promoted() {
    ctl cluster | jq -e --arg z "$zone" --arg b "$backup" 'any(.hosts[]; .connected and .host==$b and any(.zones[]; .zone==$z and .state=="running"))' >/dev/null
}
new_leader() { local current; current=$(world_pid 1); [[ -n "$current" && "$current" != "$leader" ]]; }
standby_ready() { [[ -n $(world_pid 2) ]]; }
ready_control() { ctl cluster >/dev/null; }
start=$(date +%s%3N)
case "$case_id" in
    1) fix=start; docker kill "$a";;
    2) fix=pause; docker pause "$a";;
    3) fix=split; docker network disconnect "$lan" "$a";;
    4) fix=host; signal_child "$a" "$pid" zonehost STOP;;
    5) signal_child "$control" "$leader" world KILL; eventually 100 new_leader;;
    6) fix=world; signal_child "$control" "$leader" world STOP; eventually 120 new_leader;;
    7)
        ctl deploy ls >"$OUT/deploys-before.json"
        signal_child "$control" "$(docker exec "$control" pgrep -x hs-control)" hs-control KILL
        eventually 30 ready_control
        elapsed=$(( $(date +%s%3N) - start ))
        echo "control restart ${elapsed}ms"
        ctl deploy ls >"$OUT/deploys-after.json"
        diff "$OUT/deploys-before.json" "$OUT/deploys-after.json"
        (( elapsed <= 2000 ))
        # Wait until the restarted controller has rediscovered backup assignments.
        rediscovered() { ctl cluster | jq -e '.takeovers.known >= 2' >/dev/null; }
        eventually 120 rediscovered
        signal_child "$a" "$(docker exec "$a" pgrep -x hs-node)" hs-node KILL
        ;;
    8)
        # The fixture drives the crash-on-boot zone. Check only new rows.
        before=$(sql "SELECT COALESCE(MAX(id),0) FROM peq_logs.hs_zone_incidents")
        : "${CRASH_FIXTURE:?path to the crash-on-boot fixture}"
        "$CRASH_FIXTURE" "${FAULT_ZONE:-$zone}"
        sql "SELECT zone_id,instance_id,GROUP_CONCAT(kind ORDER BY id) FROM peq_logs.hs_zone_incidents
             WHERE id>$before GROUP BY zone_id,instance_id" >"$OUT/incidents"
        [[ $(wc -l <"$OUT/incidents") == 1 ]]
        if [[ ${POISON_LOAD:-0} == 1 ]]; then
            grep -E 'crash.*isolated.*load-failed' "$OUT/incidents"
            # The two ordinary player zones must continue despite the bad load.
            survivors() {
                ctl cluster | jq -e --slurpfile original "$OUT/start.json" '
                    [.hosts[] | select(.connected and (.isolation|not)) |
                        .zones[] | select(.players>0) | .zone] as $live |
                    [$original[0].hosts[].zones[] | select(.players>0) | .zone] - $live == []' >/dev/null
            }
            eventually 120 survivors
        else
            grep -E 'takeover.*(rollback|fresh).*down' "$OUT/incidents"
        fi
        ;;
    9) docker restart hailstorm-db; eventually 200 healthy;;
    10)
        registry() { docker exec "$control" sh -ec 'find /server/shared/content -name current -type f -exec sha256sum {} + | sort'; }
        registry > "$OUT/registry-before"
        test -s "$OUT/registry-before"
        console=$(dirname "$0")/../hosts/smoke/world_console.py
        standby_replaced() {
            local next
            next=$(world_pid 2)
            [[ -n "$next" && "$next" != "$old" ]] &&
                docker exec "$control" test -d "/proc/$next"
        }
        fix=drain
        ctl host drain 1 --deadline 900 >/dev/null
        sleep 2
        zones=(qeynos qrg blackburrow qey2hh1 highpass highkeep freportw freporte freportn nro)
        for round in {1..20}; do
            [[ $(world_pid 1) == "$leader" ]]
            old=$(world_pid 2)
            standby=$(docker exec "$control" cat state/node.json | jq -er --argjson pid "$old" '
                .processes[] | select(.pid==$pid and (.spec.name=="world" or .spec.name=="world-b")) | .spec.name')
            signal_child "$control" "$old" world KILL
            if (( round % 2 )); then
                boot=${zones[round/2]}
                docker exec -i "$control" python3 - "zonehost boot $boot" --port 9000 --wait 1 < "$console" >>"$OUT/boots"
            fi
            # Re-arm a standby stopped by the normal crash-loop policy.
            sleep 1
            docker exec "$control" /server/wave-bin/hs-node start "$standby" >>"$OUT/starts" 2>&1 || true
            eventually 120 standby_replaced
        done
        ctl cluster > "$OUT/booted.json"
        for boot in "${zones[@]}"; do
            jq -e --arg z "$boot" 'any(.hosts[]; .host=="2" and any(.zones[]; .zone==$z and .state=="running"))' "$OUT/booted.json" >/dev/null
        done
        registry > "$OUT/registry-after"
        diff "$OUT/registry-before" "$OUT/registry-after"
        ;;
    11|12)
        : "${RELEASE:?signed T release}" "${FROM:?signed R release}"
        launch() {
            ctl deploy start "$RELEASE" --from "$FROM" --canary "$zone" >"$OUT/$1.json"
            id=$(jq -er '.id // .deploy.id' "$OUT/$1.json")
        }
        phase() {
            local status
            status=$(ctl deploy status "$id") || return 1
            if jq -e --arg t "$1" '(.live.state // .state)==$t or
                (.live.current.phase==$t and .live.current.state=="running")' <<<"$status" >/dev/null; then
                return 0
            fi
            if jq -e '.active==false' <<<"$status" >/dev/null; then
                printf '%s\n' "$status" >"$OUT/unexpected-end.json"
                exit 1
            fi
            return 1
        }
        all_on() {
            ctl cluster | jq -e --arg r "$1" '
                [.hosts[] | select(.connected and (.isolation|not)) | .zones[] as $z |
                    select($z.state=="running") | .release] | length>=2 and all(.==$r)' >/dev/null
        }
        launch deploy
        if [[ $case_id == 11 ]]; then
            eventually 3000 phase observe
            all_on "$RELEASE"
            ctl deploy rollback "$id"
        elif [[ ${INJECT_T_EXIT:-0} == 1 ]]; then
            # Use a normal signed target. Keep the fault outside its binaries.
            eventually 3000 phase observe
            all_on "$RELEASE"
            sleep 60
            phase observe
            read -r victim pid < <(ctl cluster | jq -er --arg r "$RELEASE" '
                first(.hosts[] | select(.connected and .release==$r and (.isolation|not)
                    and any(.zones[]; .players>0))) | [.node,.pid] | @tsv')
            [[ $victim == zonehost-a || $victim == zonehost-b ]]
            signal_child "hailstorm-$victim" "$pid" zonehost KILL
        fi
        eventually 3000 phase rolled_back
        eventually 160 all_on "$FROM"
        if [[ $case_id == 11 ]]; then
            launch commit
            eventually 3000 phase observe
            all_on "$RELEASE"
            ctl deploy commit "$id"
            eventually 3000 phase committed
            all_on "$RELEASE"
        else
            ctl deploy status "$id" >"$OUT/rollback.json"
            jq -e '(.live.rollback_reason // .rollback_reason // "") | length>0' "$OUT/rollback.json" >/dev/null
        fi
        ;;
esac
if [[ $case_id =~ ^[12347]$ ]]; then
    # Docker kill waits for container teardown and the metrics snapshot can lag by
    # five seconds. Check the actual interval from fault detection to zone resume.
    baseline=$(jq '[.takeovers.recent[].id] | max // 0' "$OUT/start.json")
    # Case 7 restarts the control process and resets its counter.
    if [[ $case_id == 7 ]]; then baseline=0; fi
    completion() { ctl cluster | jq -er --arg z "$zone@0" --arg b "$backup" --argjson base "$baseline" '
        first(.takeovers.recent[] | select(.ok and .zone==$z and .to==$b and .id>$base)) | .after_ms'; }
    eventually 120 promoted
    eventually 40 completion > "$OUT/elapsed"
    elapsed=$(cat "$OUT/elapsed")
    echo "promotion ${elapsed}ms"
    (( elapsed <= 3000 ))
    if [[ $case_id == 4 ]]; then
        watchdog_exit() { ! docker exec "$a" test -e "/proc/$pid"; }
        eventually 48 watchdog_exit
        fix=""
    fi
    if [[ $case_id == 2 ]]; then sleep "$((30 - elapsed/1000 > 0 ? 30 - elapsed/1000 : 0))"; fi
fi
restore "$fix"
fix=""
eventually 200 healthy
ctl cluster > "$OUT/end.json"
snapshot > "$OUT/after"
diff "$OUT/before" "$OUT/after"
if [[ $case_id == 1 ]]; then (( elapsed <= 3000 )); fi
echo "case $case_id completed"
