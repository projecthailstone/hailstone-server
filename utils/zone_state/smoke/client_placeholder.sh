#!/usr/bin/env bash
# Zone state, slice S5-15 (docs/server/zone-state.md 12, client-resume.md 7.3): client_placeholder_test, the zone
# CLI test `tests:client-placeholder` (zone/cli/tests/cli_client_placeholder.cpp). It boots qrg as a shell zone in a
# process of its own and checks, with no client and no network:
#   - a placeholder Client (Client::MakePlaceholder) is CLIENT_CONNECTED on a BufferedStream that reports ESTABLISHED;
#   - a group update (Group::SendUpdate) and a buff fade (Mob::BuffFadeBySlot) sent to it do not crash and are kept;
#   - Client::AttachStream: its before_flush packet goes first, then every buffered packet, then sending reaches the
#     new stream; a second attach (case A1) replaces a live stream; HoldOnBuffer (case A2) buffers again;
#   - a placeholder whose wait runs out reports a dead stream (the stock lost-link branch takes it link dead), and a
#     wait of 0 never runs out.
#
#   utils/zone_state/smoke/client_placeholder.sh [WORKTREE]
#
# Run on the Docker host of the test server. WORKTREE (default s5-s5-15) is the worktree whose build is used
# (/src/.worktrees/WORKTREE/build/bin/zone in the container); use "-" for the installed /server/bin/zone.
#   HSC_CONTAINER  the server container (default hailstorm-server)
# The zone reads the content and player databases at its boot, as every zone CLI test does, and writes nothing the
# test makes (no client has character data, none is saved). It does not touch the running zones. Exits non-zero on a
# failed check.
set -u
container=${HSC_CONTAINER:-hailstorm-server}
wt=${1:-s5-s5-15}
if [ "$wt" = "-" ]; then
	zone=/server/bin/zone
else
	zone=/src/.worktrees/$wt/build/bin/zone
fi
docker exec "$container" test -x "$zone" || { echo "FAIL no zone binary at $zone"; exit 1; }
out=$(docker exec "$container" sh -c "cd /server && $zone tests:client-placeholder" 2>&1)
rc=$?
echo "$out" | grep -E 'PASSED|FAILED|Expected|Got|Completed|❌'
if [ $rc -ne 0 ] || ! echo "$out" | grep -q 'All Client Placeholder Tests Completed'; then
	echo "FAIL tests:client-placeholder (exit $rc)"
	exit 1
fi
echo "PASS tests:client-placeholder"
