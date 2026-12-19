#!/usr/bin/env bash
# Hailstorm W5-7. Start after Hailtest enters qeytoqrg, before the loot step.
set -euo pipefail
: "${HSCTL_TOKEN:?}"
export HSCTL_URL=http://10.78.0.10:3010
read -r node host pid < <(docker exec -e HSCTL_URL -e HSCTL_TOKEN hailstorm-control /server/wave-bin/hsctl --json cluster |
    jq -er 'first(.hosts[] | select(.connected and (.isolation|not) and any(.zones[];
        .zone=="qeytoqrg" and .players==1 and .state=="running" and (.backup|length)>0))) |
        [.node,.host,.pid] | @tsv')
[[ $node == zonehost-a || $node == zonehost-b ]]
[[ $host =~ ^[12](-[a-f0-9]{7})?$ && $pid =~ ^[0-9]+$ && $pid -gt 1 ]]
[[ $(docker inspect -f '{{index .Config.Labels "com.docker.compose.project"}}' "hailstorm-$node") == hailstorm-cluster ]]
docker exec -i "hailstorm-$node" python3 - "$host" "$pid" <<'PY'
import os, signal, sys, time
from pathlib import Path
host, pid = sys.argv[1], int(sys.argv[2])
proc = Path(f'/proc/{pid}')
if (proc / 'comm').read_text().strip() != 'zonehost':
    sys.exit('wrong process')
fd = os.pidfd_open(pid)
with open(f'/server/logs/node/zonehost-{host}.log', 'rb') as log:
    log.seek(0, 2)
    print(f'watching host {host} pid {pid}', flush=True)
    deadline = time.monotonic() + 150
    while time.monotonic() < deadline:
        if b'W18_LOOT_13005' in log.readline():
            start = time.monotonic()
            time.sleep(.060)  # EVENT_LOOT precedes the inventory unit commit
            signal.pidfd_send_signal(fd, signal.SIGKILL)
            ms = (time.monotonic() - start) * 1000
            print(f'marker observed to SIGKILL {ms:.2f} ms')
            sys.exit(int(ms > 200))
        time.sleep(.001)
    sys.exit('loot marker timeout')
PY
