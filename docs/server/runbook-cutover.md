# Runbook: the test server's cutover to hs-node, and the way back

Slice D5-4b (hot-patch-ops.md 6.7; step5-plan.md section 4, approved 2026-12-16). The test server (`test-server/`,
container `hailstorm-server` on 192.0.2.10) stops running Spire's launcher and runs hs-node as its main process.
The test-server folder is not in git, so the change is made by one script in this repository,
`utils/node/cutover/hs-cutover`, and undone by the same script.

## What changes

| File (under `test-server/`) | Today (before) | After the cutover |
|---|---|---|
| `docker-compose.yml`, the server's `command:` | `... (while true; do /server/bin/hs-control --listen "$$(hostname -i ...)"; sleep 5; done) & exec /server/spire http:serve --port 3000` | `... cd /server && exec /server/bin/hs-node`, plus `stop_grace_period: 150s` (a zone host's `stop_timeout_s` is 120 s: hs-node's own SIGKILL comes first and is logged) |
| `runtime/eqemu_config.json` | `spire.launcher_start` true, `web-admin.launcher.minZoneProcesses` 5, `server.zones.ports` 7000-7049 | `launcher_start` false, `isRunning` false, `minZoneProcesses` 0, `server.zones.ports` 7100-7109 |
| `runtime/hailstorm.json` | no `node` block; `world.leader.fence` absent (false) | `node` (9 processes with D5-5's standby `world-b`, pool 7000-7099), `zone_host` (hosts 1 and 2, `hosts_first`; host 3 the isolation host), `control.host_port` 3011, `world.leader.fence` true |
| `scripts/hst-setup` | links `bin` to `/src/build/bin`; writes a config with the launcher on and 5 idle zones | keeps a `bin` link that has `hs-node` and `zonehost` (else `HS_BIN`, else `/src/build/bin`, and stops with an error when that has neither); writes the launcher off, 0 idle zones, pool 7100-7109, and hailstorm.json's node block when it has none |

The exact values are `utils/node/cutover/cutover.json` (hailstorm.json and eqemu_config.json) and the replacements in
`hs-cutover` (the two text files). hs-node's table:

| Entry | Runs | Notes |
|---|---|---|
| `login` | `bin/loginserver` | |
| `world` | `bin/world` | ready when 127.0.0.1:9001 accepts; exit 75 (fenced) restarted, not counted |
| `world-b` | `bin/world` | the standby world (D5-5): holder id `world-<host>-world-b`; ready on 9001 like `world` (whichever leads); `hsctl world handover` moves the lead between the two |
| `ucs` | `bin/ucs` | after world |
| `hs-control` | `/bin/sh -c 'exec bin/hs-control --listen <container address>'` | as before, published on the host's 127.0.0.1:3005 |
| `zonehost-1`, `zonehost-2` | `bin/zonehost --host N --ports {ports}` | a block of 25 from 7000-7099 each, the watchdog, after world, 120 s to stop |
| `zonehost-3` | `bin/zonehost --host 3 --ports {ports}` | the isolation host (slice H5-7, `zone_host.hosts.3.isolation`): `autostart` false; hs-control starts it when a zone is isolated and stops it when it has been idle 2 minutes; it takes the free block |
| `spire` | `spire http:serve --port 3000` | Spire's UI only (owner answer 4.6); its launcher stays off. It forks a child that holds :3000; when the entry ends, hs-node SIGKILLs what is left in its process group, so the restart can bind |

Ports: 7000-7099 (published as before) is hs-node's pool, four blocks: the two hosts, one free (the isolation host's
when it runs), one spare. World's own
pool, used only by a `zone` started by hand for debugging, moves to 7100-7109, which is not published.

## Before

1. The step5 build that `runtime/bin` points to has `hs-node`, `zonehost`, `world`, `hs-control`, `hsctl`,
   `loginserver` and `ucs` (`hs-cutover check` says so), and hs-control's GUI is installed.
2. Players are told: the cutover restarts the container, and everyone logged in is disconnected.

## Cut over

```sh
cd eqemu/.worktrees/step5                       # or the main checkout once merged
utils/node/cutover/hs-cutover check             # today's setup, the binaries there
utils/node/cutover/hs-cutover diff              # the dry run: every change, secrets shown as <redacted>
utils/node/cutover/hs-cutover apply --restart   # docker compose stop server; save; write; up -d --no-deps server
utils/node/live-d5-4b.sh ps                     # all 7 running, one UDP 9000, no launcher, both hosts up
```

`apply` first saves today's four files in `test-server/cutover/before/` (mode 0700, files 0600, with a manifest of
their hashes and the values it replaced). Always use `--restart`. Without it, `apply` and `back` refuse while the
server container runs (`docker compose ps -q server`): a running Spire writes its eqemu_config.json back as it stops,
over the new file (the launcher on again and the old port pool). With the container already stopped they write the
files, and `docker compose up -d --no-deps server` starts it (never the db service: its settings come from
`docker-compose.override.yml`) (a plain `restart` would keep the old command).

## Operating it

- Start, stop, restart a process: `hsctl proc ls|start|stop|restart NAME`, the GUI's processes view, or without
  hs-control `docker exec hailstorm-server /server/bin/hs-node start|stop|restart NAME`.
- Spire's start/stop buttons for the server and its zone kill button no longer apply. Do not start Spire's launcher
  from its UI: it would set `launcher_start` again and start its own world and zone processes beside hs-node's (W5-1b
  refuses a second world with the same holder id, but its idle zones would still connect and take world's pool).
- Logs: `runtime/logs/node/<name>.log` (each child's output), hs-node's own lines in `docker logs hailstorm-server`.
- A process that crashes 3 times in 300 s is left stopped (`state failed`); start it by hand after a look.
- Rerunning `hst-setup` keeps the `bin` link while it has `hs-node` and `zonehost`; to point it at another build, run
  it with `HS_BIN=/src/.worktrees/<name>/build/bin`. It stops with an error, before its database steps, when `bin`
  would have no `hs-node` (the container would otherwise restart in a loop on `exec /server/bin/hs-node`).

## The way back

```sh
utils/node/cutover/hs-cutover diff --back       # what the way back changes
utils/node/cutover/hs-cutover back --restart    # stop; today's four files byte for byte; up -d --no-deps server
```

`back` refuses when a file was changed after the cutover in a way the saved copy would lose (it shows that change);
then `back --from-current` undoes only the cutover's own changes and keeps the later ones, and `back --discard`
restores the saved files anyway. With no saved copy, `back --from-current` puts today's values back from
`cutover.json` (`launcher_start` true, `minZoneProcesses` 5, ports 7000-7049, the hailstorm.json keys removed).
The state hs-node left (`runtime/state/node.json`, `runtime/logs/node/`) is harmless to Spire and stays.

## Checks

`utils/node/live-d5-4b.sh` (its header lists the order): `pre`, `cutover`, `all` (each process killed in turn, a
world exit 75, the crash-loop stop, the drain timing), `probe`, `restart`, `back`, then `cutover` again. The unit
tests are `HsCutoverTest` (tests/hs_cutover_test.h) and `utils/node/cutover/tests/run_tests.sh`.
