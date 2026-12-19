#!/usr/bin/env bash
# Client resume, slice C5-4b (docs/server/client-resume.md 7.3 A1 and A2, 7.5): the zone CLI test
# `tests:client-resume-attach` (zone/cli/tests/cli_client_resume_attach.cpp). It boots qrg as a shell zone in a process
# of its own and checks, with no client and no network: the hold of a lost link (and its refusals), the attach of
# cases A1 and A2 with the burst of 7.5 (accepted naming the resync id, the buffer, the bracket of every scope, a fresh
# offer), the hold undone, `#resync hold`'s parked stream.
#
#   utils/hailstone_resume/smoke/resume_attach_cli.sh [WORKTREE]
#
# Run on the Docker host of the test server. WORKTREE (default s5-c5-4b) is the worktree whose build is used
# (/src/.worktrees/WORKTREE/build/bin/zone in the container); use "-" for the installed /server/bin/zone.
#   HSC_CONTAINER  the server container (default hailstorm-server)
# The zone reads the content and player databases at its boot, as every zone CLI test does, and writes nothing (no
# client has character data, none is saved). It does not touch the running zones. Exits non-zero on a failed check.
set -u
container=${HSC_CONTAINER:-hailstorm-server}
wt=${1:-s5-c5-4b}
if [ "$wt" = "-" ]; then
	zone=/server/bin/zone
else
	zone=/src/.worktrees/$wt/build/bin/zone
fi
docker exec "$container" test -x "$zone" || { echo "FAIL no zone binary at $zone"; exit 1; }
out=$(docker exec "$container" sh -c "cd /server && $zone tests:client-resume-attach" 2>&1)
rc=$?
echo "$out" | grep -E 'PASSED|FAILED|Expected|Got|Completed|❌'
if [ $rc -ne 0 ] || ! echo "$out" | grep -q 'All Client Resume Attach Tests Completed'; then
	echo "FAIL tests:client-resume-attach (exit $rc)"
	exit 1
fi
echo "PASS tests:client-resume-attach"
