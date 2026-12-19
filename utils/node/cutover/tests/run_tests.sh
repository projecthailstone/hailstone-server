#!/usr/bin/env bash
# hs-cutover's tests (slice D5-4b, docs/server/hot-patch-ops.md 6.7): the cutover and the way back on a copy of the
# test server's files (fixture/: its docker-compose.yml and hst-setup as they were on 2026-12-16, and synthetic
# eqemu_config.json and hailstorm.json whose secrets are SENTINEL_* strings). No docker, no database, no network.
# Run by tests/hs_cutover_test.h (HsCutoverTest), or alone: bash utils/node/cutover/tests/run_tests.sh
set -uo pipefail

here=$(cd "$(dirname "$0")" && pwd -P)
tool=$here/../hs-cutover
fixture=$here/fixture
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

passed=0
failed=0
ok() { echo "ok: $*"; passed=$((passed + 1)); }
bad() { echo "FAILED: $*"; failed=$((failed + 1)); }
check() { local what=$1; shift; if "$@"; then ok "$what"; else bad "$what"; fi; }

# a test-server folder: the four files, a runtime/bin that links into ../hailstone-server (as /src/... does), and Spire
make_ts() {
	local top=$1
	rm -rf "$top"
	mkdir -p "$top/test-server/scripts" "$top/test-server/runtime" "$top/hailstone-server/build/bin"
	cp "$fixture/docker-compose.yml" "$top/test-server/docker-compose.yml"
	cp "$fixture/hst-setup" "$top/test-server/scripts/hst-setup"
	cp "$fixture/eqemu_config.json" "$top/test-server/runtime/eqemu_config.json"
	cp "$fixture/hailstorm.json" "$top/test-server/runtime/hailstorm.json"
	chmod 755 "$top/test-server/scripts/hst-setup"
	chmod 600 "$top/test-server/runtime/eqemu_config.json"
	chmod 644 "$top/test-server/runtime/hailstorm.json" "$top/test-server/docker-compose.yml"
	for b in hs-node world zonehost zone hs-control hsctl loginserver ucs; do
		printf '#!/bin/sh\n' > "$top/hailstone-server/build/bin/$b"
		chmod 755 "$top/hailstone-server/build/bin/$b"
	done
	ln -s /src/build/bin "$top/test-server/runtime/bin"
	printf '#!/bin/sh\n' > "$top/test-server/runtime/spire"
	chmod 755 "$top/test-server/runtime/spire"
}
snapshot() { # folder: the four files (modes, then bytes) for cmp
	local ts=$1
	for f in docker-compose.yml scripts/hst-setup runtime/eqemu_config.json runtime/hailstorm.json; do
		echo "== $f $(stat -c %a "$ts/$f")"
		cat "$ts/$f"
	done
}
# a fake docker first on PATH for every run (no real docker is ever called): it logs each call with the compose
# command it saw; `compose ps -q server` prints a container id when FAKE_DOCKER_RUNNING=1; FAKE_DOCKER_FAIL=1 fails it
fake=$work/fakebin; mkdir -p "$fake"
cat > "$fake/docker" <<'SH'
#!/bin/sh
state=before; grep -q 'exec /server/bin/hs-node' docker-compose.yml && state=cutover
echo "$* [$state] [$(pwd)]" >> "$FAKE_DOCKER_LOG"
if [ "$*" = "compose ps -q server" ]; then
	[ "${FAKE_DOCKER_FAIL:-0}" = 1 ] && { echo "no such service" >&2; exit 1; }
	[ "${FAKE_DOCKER_RUNNING:-0}" = 1 ] && echo 0123456789ab
fi
exit 0
SH
chmod 755 "$fake/docker"
export PATH="$fake:$PATH"
export FAKE_DOCKER_LOG=$work/docker.log
: > "$FAKE_DOCKER_LOG"
run() { python3 -I "$tool" "$@" 2>&1; }
no_secrets() { ! grep -q SENTINEL <<< "$1"; }
jqs() { jq -S . "$1"; }

top=$work/a
ts=$top/test-server
make_ts "$top"
orig=$(snapshot "$ts")

# --- today's state ---
out=$(run status --dir "$ts"); rc=$?
check "status before: exit 0" [ "$rc" = 0 ]
check "status says before" grep -q '^state: before' <<< "$out"
out=$(run check --dir "$ts"); rc=$?
check "check passes on today's files ($out)" [ "$rc" = 0 ]

# --- the dry run ---
out=$(run diff --dir "$ts"); rc=$?
check "diff: exit 0" [ "$rc" = 0 ]
check "diff: the new compose command" grep -q 'exec /server/bin/hs-node' <<< "$out"
check "diff: stop_grace_period" grep -q '^+    stop_grace_period: 150s' <<< "$out"
check "diff: launcher_start false" grep -q '^+    "launcher_start": false' <<< "$out"
check "diff: minZoneProcesses 0" grep -q '^+      "minZoneProcesses": 0' <<< "$out"
check "diff: the node block" grep -q '"ports": "7000-7099"' <<< "$out"
check "diff: world.leader.fence" grep -q '"fence": true' <<< "$out"
check "diff: hst-setup launcher off" grep -q '^+.*launcher_start: false' <<< "$out"
check "diff: no secret printed" no_secrets "$out"
check "diff: secrets shown redacted" grep -q '<redacted>' <<< "$out"
check "diff wrote nothing" [ "$(snapshot "$ts")" = "$orig" ]

# --- without --restart: only while the container is stopped (a running Spire writes eqemu_config.json as it stops) ---
out=$(FAKE_DOCKER_RUNNING=1 run apply --dir "$ts"); rc=$?
check "apply while the container runs: refused" eval '[ "$rc" = 1 ] && grep -q "container is running: use --restart" <<< "$out"'
check "  nothing written, no saved copy" eval '[ "$(snapshot "$ts")" = "$orig" ] && [ ! -d "$ts/cutover" ]'
out=$(FAKE_DOCKER_FAIL=1 run apply --dir "$ts"); rc=$?
check "apply when docker cannot tell: refused" eval '[ "$rc" = 1 ] && grep -q "cannot tell whether the server container runs" <<< "$out"'
check "  nothing written" [ "$(snapshot "$ts")" = "$orig" ]
check "  no stop or up was run" eval '! grep -qE "compose (stop|up)" "$FAKE_DOCKER_LOG"'

# --- apply (the container stopped) ---
out=$(run apply --dir "$ts"); rc=$?
check "apply: exit 0" [ "$rc" = 0 ]
check "apply: no secret printed" no_secrets "$out"
check "apply: status cut over" grep -q '^state: cut over' <<< "$(run status --dir "$ts")"
check "compose: hs-node command" grep -qF 'cd /server && exec /server/bin/hs-node"]' "$ts/docker-compose.yml"
check "compose: Spire command gone" eval '! grep -q "exec /server/spire http:serve" "$ts/docker-compose.yml"' 
check "eqemu_config: launcher_start false" [ "$(jq '.spire.launcher_start' "$ts/runtime/eqemu_config.json")" = false ]
check "eqemu_config: minZoneProcesses 0" [ "$(jq '."web-admin".launcher.minZoneProcesses' "$ts/runtime/eqemu_config.json")" = 0 ]
check "eqemu_config: world's pool 7100-7109" [ "$(jq -c '.server.zones.ports' "$ts/runtime/eqemu_config.json")" = '{"low":"7100","high":"7109"}' ]
check "eqemu_config: secrets kept" grep -q SENTINEL_WORLD_KEY_q9 "$ts/runtime/eqemu_config.json"
check "eqemu_config: still 1-space indent (as Spire writes it)" grep -q '^ "server": {' "$ts/runtime/eqemu_config.json"
check "eqemu_config: mode 600 kept" [ "$(stat -c %a "$ts/runtime/eqemu_config.json")" = 600 ]
check "hailstorm.json: node pool" [ "$(jq -r '.node.ports' "$ts/runtime/hailstorm.json")" = 7000-7099 ]
check "hailstorm.json: fence true" [ "$(jq '.world.leader.fence' "$ts/runtime/hailstorm.json")" = true ]
check "hailstorm.json: host address from eqemu_config" [ "$(jq -r '.zone_host.hosts["2"].address' "$ts/runtime/hailstorm.json")" = 10.9.8.7 ]
check "hailstorm.json: earlier keys kept" [ "$(jq -r '.control.quests_git + " " + .database.logs_schema' "$ts/runtime/hailstorm.json")" = "quests-git peq_logs" ]
check "hailstorm.json: 9 processes (world-b, D5-5; zonehost-3, H5-7)" [ "$(jq '.node.processes | length' "$ts/runtime/hailstorm.json")" = 9 ]
check "hailstorm.json: zonehost-3 (the isolation host, H5-7) not started with the node" \
	[ "$(jq -c '[.node.processes[] | select(.name == "zonehost-3") | .autostart], .zone_host.hosts["3"].isolation' "$ts/runtime/hailstorm.json" | tr -d '\n')" = '[false]true' ]
check "saved copy: folder mode 700" [ "$(stat -c %a "$ts/cutover/before")" = 700 ]
check "saved copy: files mode 600" [ "$(stat -c %a "$ts/cutover/before/runtime__eqemu_config.json")" = 600 ]
check "saved copy: eqemu_config is today's" cmp -s "$ts/cutover/before/runtime__eqemu_config.json" "$fixture/eqemu_config.json"
check "hst-setup: bash -n" bash -n "$ts/scripts/hst-setup"
check "hst-setup: launcher off" grep -q 'launcher_start: false' "$ts/scripts/hst-setup"
check "hst-setup: minZoneProcesses 0" grep -q 'minZoneProcesses: 0,' "$ts/scripts/hst-setup"
check "hst-setup: world pool 7100-7109" grep -q 'low: "7100", high: "7109"' "$ts/scripts/hst-setup"
check "hst-setup: no bare link to /src/build/bin" eval '! grep -q "^ln -sfn /src/build/bin bin$" "$ts/scripts/hst-setup"'

# --- hst-setup's bin link: kept when it has hs-node and zonehost, HS_BIN when set, else /src/build/bin or a failure ---
binblk=$work/binblock.sh
sed -n '/^# --- hs-node bin (D5-4b)/,/^# --- end hs-node bin (D5-4b)/p' "$ts/scripts/hst-setup" > "$work/binblock.raw"
check "hst-setup: the bin block is there" [ -s "$work/binblock.raw" ]
bb=$work/binrun; mkdir -p "$bb/srv" "$bb/full" "$bb/main"
for b in hs-node zonehost world; do printf '#!/bin/sh\n' > "$bb/full/$b"; chmod 755 "$bb/full/$b"; done
printf '#!/bin/sh\n' > "$bb/main/world"; chmod 755 "$bb/main/world" # the main checkout's build: no hs-node
sed "s|/src/build/bin|$bb/main|g" "$work/binblock.raw" > "$binblk"
binrun() { (cd "$bb/srv" && bash -c 'set -euo pipefail; source "$1"' _ "$binblk") 2>&1; }
ln -sfn "$bb/full" "$bb/srv/bin"
out=$(binrun); rc=$?
check "bin block: a link with hs-node and zonehost is kept" eval '[ "$rc" = 0 ] && [ "$(readlink "$bb/srv/bin")" = "$bb/full" ]'
rm -f "$bb/srv/bin"
out=$(binrun); rc=$?
check "bin block: no link and a build without hs-node: fails loudly" eval '[ "$rc" = 1 ] && grep -q "has no hs-node or zonehost" <<< "$out"'
ln -sfn "$bb/main" "$bb/srv/bin"
out=$(HS_BIN=$bb/full binrun); rc=$?
check "bin block: HS_BIN names the build" eval '[ "$rc" = 0 ] && [ "$(readlink "$bb/srv/bin")" = "$bb/full" ]'
for b in hs-node zonehost; do cp "$bb/full/$b" "$bb/main/$b"; done
rm -f "$bb/srv/bin"
out=$(binrun); rc=$?
check "bin block: no link, the main build has them: linked to it" eval '[ "$rc" = 0 ] && [ "$(readlink "$bb/srv/bin")" = "$bb/main" ]'

after=$(snapshot "$ts")
out=$(run apply --dir "$ts"); rc=$?
check "apply again: nothing to do" eval '[ "$rc" = 0 ] && grep -q '\''already cut over'\'' <<< "$out"'
check "apply again: unchanged" [ "$(snapshot "$ts")" = "$after" ]
out=$(run check --dir "$ts"); rc=$?
check "check refuses a cut-over server" [ "$rc" = 1 ]

# --- hst-setup's block writes the same hailstorm.json (a rebuilt container gets the same table) ---
blk=$work/block.sh
sed -n '/^# --- hs-node (D5-4b)/,/^# --- end hs-node (D5-4b)/p' "$ts/scripts/hst-setup" > "$blk"
check "hst-setup: the block is there" [ -s "$blk" ]
sb=$work/setup-run; mkdir -p "$sb"
cp "$fixture/hailstorm.json" "$sb/hailstorm.json"
(cd "$sb" && SERVER_ADDRESS=10.9.8.7 bash -c 'set -euo pipefail; say() { :; }; source "$1"' _ "$blk") >/dev/null 2>&1
check "hst-setup block: same hailstorm.json as the cutover" [ "$(jqs "$sb/hailstorm.json")" = "$(jqs "$ts/runtime/hailstorm.json")" ]
before_run=$(cat "$sb/hailstorm.json")
(cd "$sb" && SERVER_ADDRESS=10.0.0.1 bash -c 'set -euo pipefail; say() { :; }; source "$1"' _ "$blk") >/dev/null 2>&1
check "hst-setup block: a node block already there is left alone" [ "$(cat "$sb/hailstorm.json")" = "$before_run" ]
rm -f "$sb/hailstorm.json"
(cd "$sb" && SERVER_ADDRESS=10.9.8.7 bash -c 'set -euo pipefail; say() { :; }; source "$1"' _ "$blk") >/dev/null 2>&1
check "hst-setup block: no hailstorm.json yet: made with the node block" [ "$(jq -r '.node.id' "$sb/hailstorm.json" 2>/dev/null)" = hst ]

# --- the way back ---
cut_snap=$(snapshot "$ts")
out=$(FAKE_DOCKER_RUNNING=1 run back --dir "$ts"); rc=$?
check "back while the container runs: refused, nothing written" eval '[ "$rc" = 1 ] && grep -q "use --restart" <<< "$out" && [ "$(snapshot "$ts")" = "$cut_snap" ]'
out=$(run diff --dir "$ts" --back); rc=$?
check "diff --back: exit 0, no secret" eval '[ "$rc" = 0 ] && no_secrets "$out"'
check "diff --back: Spire's command again" grep -q '^+.*exec /server/spire http:serve' <<< "$out"
# Spire flips its own state key while cut over: not a later change (the cutover set it)
jq '."web-admin".launcher.isRunning = true' "$ts/runtime/eqemu_config.json" > "$work/e" && cat "$work/e" > "$ts/runtime/eqemu_config.json"
out=$(run back --dir "$ts"); rc=$?
check "back: exit 0" [ "$rc" = 0 ]
check "back: no secret printed" no_secrets "$out"
check "back: today's files byte for byte, modes too" [ "$(snapshot "$ts")" = "$orig" ]
out=$(run back --dir "$ts"); rc=$?
check "back again: nothing to do" eval '[ "$rc" = 0 ] && grep -q '\''not cut over'\'' <<< "$out"'

# --- a change made while cut over ---
run apply --dir "$ts" >/dev/null
jq '.testing = {"content_apply_hold_ms": 1}' "$ts/runtime/hailstorm.json" > "$work/h" && cat "$work/h" > "$ts/runtime/hailstorm.json"
out=$(run back --dir "$ts"); rc=$?
check "back refuses over a later change" [ "$rc" = 1 ]
check "back shows the later change" grep -q content_apply_hold_ms <<< "$out"
check "back refused: no secret printed" no_secrets "$out"
check "back refused: nothing written" grep -q '"node"' "$ts/runtime/hailstorm.json"
out=$(run back --dir "$ts" --from-current); rc=$?
check "back --from-current: exit 0" [ "$rc" = 0 ]
check "back --from-current: the later key kept" [ "$(jq '.testing.content_apply_hold_ms' "$ts/runtime/hailstorm.json")" = 1 ]
check "back --from-current: the cutover's keys gone" [ "$(jq -S 'del(.testing)' "$ts/runtime/hailstorm.json")" = "$(jqs "$fixture/hailstorm.json")" ]
check "back --from-current: eqemu_config as today" [ "$(jqs "$ts/runtime/eqemu_config.json")" = "$(jqs "$fixture/eqemu_config.json")" ]
check "back --from-current: compose byte for byte" cmp -s "$ts/docker-compose.yml" "$fixture/docker-compose.yml"
check "back --from-current: hst-setup byte for byte" cmp -s "$ts/scripts/hst-setup" "$fixture/hst-setup"

# --discard: the saved files over a later change
run apply --dir "$ts" >/dev/null
saved_now=$(cat "$ts/cutover/before/runtime__hailstorm.json")
jq '.later = 2' "$ts/runtime/hailstorm.json" > "$work/h" && cat "$work/h" > "$ts/runtime/hailstorm.json"
out=$(run back --dir "$ts" --discard); rc=$?
check "back --discard: exit 0" [ "$rc" = 0 ]
check "back --discard: the saved hailstorm.json" [ "$(cat "$ts/runtime/hailstorm.json")" = "$saved_now" ]

# --- no saved copy: --from-current with today's values from cutover.json ---
top2=$work/b; ts2=$top2/test-server
make_ts "$top2"
run apply --dir "$ts2" >/dev/null
rm -rf "$ts2/cutover"
out=$(run back --dir "$ts2"); rc=$?
check "back without a saved copy: refused" eval '[ "$rc" = 1 ] && grep -q '\''no saved copy'\'' <<< "$out"'
out=$(run back --dir "$ts2" --from-current); rc=$?
check "back --from-current without a saved copy: exit 0" [ "$rc" = 0 ]
check "  eqemu_config as today" [ "$(jqs "$ts2/runtime/eqemu_config.json")" = "$(jqs "$fixture/eqemu_config.json")" ]
check "  hailstorm.json as today" [ "$(jqs "$ts2/runtime/hailstorm.json")" = "$(jqs "$fixture/hailstorm.json")" ]
check "  compose and hst-setup byte for byte" cmp -s "$ts2/docker-compose.yml" "$fixture/docker-compose.yml"

# --- refusals ---
top3=$work/c; ts3=$top3/test-server
make_ts "$top3"
sed -i 's|exec /server/spire http:serve --port 3000|exec /server/spire http:serve --port 3001|' "$ts3/docker-compose.yml"
before3=$(snapshot "$ts3")
out=$(run check --dir "$ts3"); rc=$?
check "an unknown compose command: check fails" eval '[ "$rc" = 1 ] && grep -q "not today'\''s Spire command" <<< "$out"'
out=$(run apply --dir "$ts3"); rc=$?
check "an unknown compose command: apply refused, nothing written" eval '[ "$rc" = 1 ] && [ "$(snapshot "$ts3")" = "$before3" ] && [ ! -d "$ts3/cutover" ]'
make_ts "$top3"
rm "$top3/hailstone-server/build/bin/hs-node"
out=$(run apply --dir "$ts3"); rc=$?
check "no hs-node built: apply refused" eval '[ "$rc" = 1 ] && grep -q '\''no hs-node'\'' <<< "$out"'
make_ts "$top3"
jq '.node = {"ports": "7000-7099"}' "$ts3/runtime/hailstorm.json" > "$work/h" && cat "$work/h" > "$ts3/runtime/hailstorm.json"
out=$(run check --dir "$ts3"); rc=$?
check "a node block already there: check fails" [ "$rc" = 1 ]
out=$(run status --dir "$ts3"); rc=$?
check "mixed files: status says mixed, exit 1" eval '[ "$rc" = 1 ] && grep -q '\''^state: mixed'\'' <<< "$out"'
out=$(run frobnicate --dir "$ts3"); rc=$?
check "an unknown command: usage, exit 2" [ "$rc" = 2 ]

# --- --restart: stop, write, up (a fake docker on PATH logs each call with the compose command it saw) ---
top4=$work/d; ts4=$top4/test-server
make_ts "$top4"
# --restart runs regardless of the container's state: it never asks `ps -q`
: > "$FAKE_DOCKER_LOG"
FAKE_DOCKER_RUNNING=1 python3 -I "$tool" apply --dir "$ts4" --restart > /dev/null 2>&1; rc=$?
check "apply --restart: exit 0" [ "$rc" = 0 ]
check "apply --restart: stop before the write, up after it, in the test-server folder" [ "$(sed 's/ \[[^]]*\]$//' "$FAKE_DOCKER_LOG" | tr '\n' '|')" = "compose stop server [before]|compose up -d --no-deps server [cutover]|compose ps server [cutover]|" ]
check "  docker ran in the test-server folder" grep -q "\[$ts4\]" "$FAKE_DOCKER_LOG"
: > "$FAKE_DOCKER_LOG"
FAKE_DOCKER_RUNNING=1 python3 -I "$tool" back --dir "$ts4" --restart > /dev/null 2>&1; rc=$?
check "back --restart: exit 0, stop then up on today's files" eval '[ "$rc" = 0 ] && [ "$(cut -d" " -f1-6 "$FAKE_DOCKER_LOG" | tr "\n" "|")" = "compose stop server [cutover] [$ts4]|compose up -d --no-deps server [before]|compose ps server [before] [$ts4]|" ]'
# a refusal after the stop still starts the server again, on the files as they were
run apply --dir "$ts4" >/dev/null
jq '.later = 3' "$ts4/runtime/hailstorm.json" > "$work/h" && cat "$work/h" > "$ts4/runtime/hailstorm.json"
: > "$FAKE_DOCKER_LOG"
FAKE_DOCKER_RUNNING=1 python3 -I "$tool" back --dir "$ts4" --restart > /dev/null 2>&1; rc=$?
check "back --restart refused: exit 1, nothing written" eval '[ "$rc" = 1 ] && grep -q "\"later\"" "$ts4/runtime/hailstorm.json" && grep -q "\"node\"" "$ts4/runtime/hailstorm.json"'
check "back --restart refused before the stop: docker not called" [ ! -s "$FAKE_DOCKER_LOG" ]

echo "$passed passed, $failed failed"
[ "$failed" = 0 ]
