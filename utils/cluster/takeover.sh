#!/usr/bin/env bash
# Local cluster only. Credentials TSV contains login, character and password.
set -euo pipefail
umask 077
: "${PLAYPROBE:?}" "${EQ_GAME_DIR:?}" "${HSCTL_TOKEN:?}" "${PROBES:?}" "${OUT:?}"
mkdir -p "$OUT"
export HSCTL_URL=http://10.78.0.10:3010
cluster() { docker exec -e HSCTL_TOKEN -e HSCTL_URL hailstorm-control /server/wave-bin/hsctl --json cluster; }
zone=${ZONE:-qcat}
n=${COUNT:-10}
[[ "$zone" =~ ^[a-z0-9_]+$ && "$n" =~ ^([1-9]|10)$ ]]
pids=()
cleanup() {
    local p
    for p in "${pids[@]}"; do kill "$p" 2>/dev/null || true; done
}
trap cleanup EXIT
cat >"$OUT/recover.quest" <<'QUEST'
stop-on-fail
resume status granted
resume status offered
wait 4
spawn-mark
expect-no-zone-load
resume status takeovers 1
resume status resumed 1
resume status merged
expect-no-zone-load
expect-state InZone
resume status offered
wait 4
expect-state InZone
resume status takeovers 1
camp
QUEST
if [[ -n ${CR6_QUEST:-} ]]; then
    # A single caster with a long cast in gem one. Wait for the backup
    # assignment before starting the cast, then kill on the probe marker.
    (( n == 1 ))
    sed 's/^wait 4$/wait 10/' "$CR6_QUEST" >"$OUT/recover.quest"
    printf '\ncamp\n' >>"$OUT/recover.quest"
fi
while read -r login character password; do
    [[ "$login" =~ ^wsevqa[a-j]$ && "$character" =~ ^Sevqa[a-j]rin$ ]]
    timeout 115 stdbuf -oL -eL "$PLAYPROBE" "${SERVER_ADDRESS:?set the test world address}:5999" "$login" "$password" --char "$character" \
        --seconds 95 --quest "$OUT/recover.quest" >"$OUT/$login.log" 2>&1 &
    pids+=("$!")
    if (( ${#pids[@]} == n )); then break; fi
    sleep .2
done <"$PROBES"
(( ${#pids[@]} == n ))
owner() {
    jq -er --arg z "$zone" --argjson n "$n" '.hosts[] | select(.connected and .metrics_age_s < 10 and
        (.zones|length)==1 and .zones[0].zone==$z and .zones[0].players==$n and (.zones[0].backup|length)>0)
        | [.node,.pid,.host,.zones[0].backup] | @tsv'
}
for i in {1..60}; do
    cluster >"$OUT/before.json"
    if owner <"$OUT/before.json" >"$OUT/owner" && [[ $(grep -l 'QUEST .*resume status takeovers 1' "$OUT"/wsevqa*.log | wc -l) == "$n" ]]; then break; fi
    sleep 1
done
[[ $(grep -l 'QUEST .*resume status takeovers 1' "$OUT"/wsevqa*.log | wc -l) == "$n" ]]
read -r node pid host backup <"$OUT/owner"
[[ "$node" =~ ^zonehost-[ab]$ && "$pid" =~ ^[0-9]+$ && "$pid" -gt 1 ]]
[[ $(cluster | owner) == "$(cat "$OUT/owner")" ]]
if [[ -n ${CR6_QUEST:-} ]]; then
    grep -q 'RESUME: casting .*from gem 1' "$OUT"/wsevqa*.log
fi
date +%s%3N >"$OUT/killed-ms"
docker exec "hailstorm-$node" sh -ec 'test "$(cat /proc/$1/comm)" = zonehost && kill -KILL "$1"' sh "$pid"
fail=0
for p in "${pids[@]}"; do wait "$p" || fail=1; done
pids=()
cluster >"$OUT/after.json"
python3 - "$OUT" "$n" <<'PY'
from pathlib import Path
import re, sys
times = []
for path in Path(sys.argv[1]).glob("wsevqa*.log"):
    data = path.read_text(errors="replace")
    assert "refused reason 7" not in data, path
    match = re.search(r"resumed after (\d+) ms of silence .*accepted flags 0x1,", data)
    assert match, path
    times.append(int(match[1]))
print("silence to resync (ms)", sorted(times))
assert len(times) == int(sys.argv[2]) and max(times) <= 3000
PY
grep -h 'QUEST SUMMARY' "$OUT"/wsevqa*.log || true
[[ $(grep -l 'QUEST SUMMARY: .* 0 failed' "$OUT"/wsevqa*.log | wc -l) == "$n" ]]
exit "$fail"
