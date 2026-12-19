#!/usr/bin/env bash
# Run from the Hailstorm test-server directory after harness.py.
set -euo pipefail
test -f cluster/compose.json
test "$(docker compose ps -q db)" = "$(docker inspect -f '{{.Id}}' hailstorm-db)"
cluster() { docker compose -f cluster/compose.json "$@"; }
attached() { docker network inspect hailstorm-cluster_lan --format '{{range .Containers}}{{println .Name}}{{end}}' 2>/dev/null | grep -Fxq hailstorm-db; }
case "${1:-}" in
  up)
    cluster config -q
    docker compose stop server
    cluster create
    if ! attached; then
      docker network connect --alias db --ip 10.77.0.2 hailstorm-cluster_lan hailstorm-db
    fi
    cluster start control
    cluster start zonehost-a zonehost-b
    ;;
  back)
    cluster stop zonehost-a zonehost-b
    cluster stop control
    if attached; then docker network disconnect hailstorm-cluster_lan hailstorm-db; fi
    cluster down
    docker compose start server
    ;;
  *) echo "usage: $0 up|back" >&2; exit 2;;
esac
