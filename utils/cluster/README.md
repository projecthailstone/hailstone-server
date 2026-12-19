# Hailstone Server cluster test harness

Run this on the local Hailstone Server test machine only. The harness shares the test database and
runtime. The original server is stopped for the duration. Back up the three schemas, rule
values, server configuration and binary target first. Finish any active deployment before
switching stacks. Disable `Analytics:CrashReporting` in the test ruleset before deliberately
faulting any process. Restore its previous value before restarting the original server.
`stack.sh` checks the DB container identity before stopping either stack.

From the server worktree, set `TEST_SERVER` to the absolute test-server directory. Export `SERVER_ADDRESS`
with the test world IPv4 address from your private configuration. The build
must contain hs-node, hs-control, hsctl, world, loginserver, ucs and zonehost. Use the same
source tree the test machine mounts at /src.

```sh
scripts="$PWD/utils/cluster"
python3 "$scripts/harness.py" "$TEST_SERVER" build/bin
(cd "$TEST_SERVER" && "$scripts/stack.sh" up)
```

The generated configuration lives under test-server/cluster. Treat it as private. The
two zone nodes use UDP 7000–7099 and 7100–7199 at `$SERVER_ADDRESS`. Each has an optional
one-zone isolation process. Control and the state links use the internal bridge.
`--fast-watchdog` shortens the zone watchdog to four seconds. `--release SHA` starts
game services on an existing signed release and sets a zero-minute canary and a three-minute
observation period. Install its matching public key before starting the nodes.

For active bazaar takeover tests, add `--warm-boot` and use lease mode 2 and unit mode 3.
Without warm boot, world can clear listings when it loses the bazaar link. Start a seller
on a stall with a priced satchel item. Record its character, item, serial and price. After
takeover, verify the listing serial matches the new inventory GUID and the entity ID
matches the resumed seller. Use a second client with `--shop-trader NAME` and no money
to check the item and price. Confirm the row disappears on camp and the seller retains
the item. A surviving row alone does not prove the shop is usable.

Use a local test token in HSCTL_TOKEN. Set OUT to a new private directory per invocation.
For takeover.sh set EQ_GAME_DIR, PLAYPROBE and PROBES (a private TSV with login, character
and password for each local fixture). Its default is ten wsevqa accounts together in qcat
on a dedicated host. For the interrupted cast set COUNT=1 and CR6_QUEST to the zone-resume
client's tests/live/step5/cr6_takeover.quest. Memorize a long cast in gem one first.

For chaos.sh pass one case number and keep two players in different zones on opposite
hosts, with a healthy backup on the other node. Re-establish that placement after each
takeover. Wait for a previous move to finish releasing its source. Case 8 accepts a local
CRASH_FIXTURE executable to drive the fault. Use FAULT_ZONE and POISON_LOAD=1 for a
separate crashing zone with a fault injected into the isolation build during loading.
An ordinary build contains no such fault. Clearing a placement releases its hold.
The incident history still counts until the window expires, including after a control restart.
Use separate zones for independent ladder checks. Before another crash, verify the
backup node's isolation host is empty. An idle zone can still occupy its single slot
after a clear. When that slot is busy the next attributed crash goes down with the
incident note `no isolation host`. Case 10 uses world-b and world, with ten free
zone slots. Cases 11 and 12 take FROM and RELEASE. For case 12, set `INJECT_T_EXIT=1` to kill one
occupied target host after a minute in observation. Otherwise supply a target that
crashes on its own. The script checks the release, node, PID and process name.

After testing, stop the two zone nodes and control, remove only the fixture data, restore
the saved rules, release pointers and public key, then run the following command.

```sh
(cd "$TEST_SERVER" && "$scripts/stack.sh" back)
```

Check the original server's process table and login. The incident and deployment records
are retained. Migration 39 adds the logs table and remains applied.

## Wave 17 live results, December 17, 2026

- Ten idle clients recovered in 2225–2248 ms. A separate interruption of Gate passed
  all 16 CR6 checks in 2225 ms. With three fighters and one player looting, ten clients
  recovered in 2213–2243 ms. The client reported clearing the loot window, showed one
  summoned pet before and after, and the DB contained one Iron Ration. The mixed run
  used a local probe copy with additional combat, loot and pet assertions.
- North Qeynos had four attributed crashes. The first restored the latest copy, the
  second loaded full 8222, the third loaded fresh and the fourth blocked the zone.
  The first three resyncs took 2419, 2486 and 1644 ms. A separate test crashed the
  isolation process while loading Qeynos Hills. Both other zones survived, and the
  failed sequence was recorded. A game-thread hang in South Qeynos went to iso1.
- In Blackburrow the second crash restored snapshot 1434 from before the player arrived.
  The server sent the own spawn and placement. The updated client matched the server's
  id hash on both takeovers (2447 and 1807 ms). All ten checks passed. Client mock tests
  cover a changed player id and a reused id.
- In Erudin the backup started after Wave Prize spawned with a ration and water.
  The first takeover exposed a reassigned player id without a placement. After
  reconnecting, a second crash rolled back to full 912 with two effect notes.
  The probe found only the corpse, and SQL confirmed one ration with one charge.
  The server now marks a reassigned id as placed even on the latest copy.
- After the placement fix, Erudin Palace passed all 13 checks with a 2437 ms resume
  and unchanged player id. A further West Freeport attempt hit the occupied isolation
  slot and went down. The changed-id path has automated coverage on both sides.
- Cases 1–10 were exercised individually. The control restart took 1384 ms. The final
  churn run killed twenty standbys during ten zone boots with an unchanged registry
  checksum. On the target release a DB restart preserved fixture inventory and currency,
  and both players could speak afterward. A churn run during heavy compilation caused
  the leader to fence and zones to time out. Avoid concurrent builds for timing runs.
- Deployment 12 moved both player zones from cab000faf to 585ed2e86, handed over world
  in 858 ms and restarted login and UCS on the target. The two moves froze for 150 and
  71 ms. An early commit during observation completed contract and switched current.
  The releases used matching content layouts. The control and supervisor binaries
  included the service restart fix after 585ed2e86.
- Coverage limits include a live rollback across different content layouts, a new
  stock run on the updated client, and an active trade during a crash. The stock check
  from wave 10 stands. Cases 11 and 12 ran with D5-7 in Wave 18, as described below.

### Wave 18 checks on Hailstone Server

Deploy is opt-in in game. Enable `Deploy:HotpatchInGame` on the test ruleset.
`Deploy:HotpatchMinStatus` defaults to 255. Link a test administrator with
deploy.run to the GM's game account. Rollback also needs deploy.rollback.
Use `#hotpatch status`, `#hotpatch <sha> [--zones-only]`, then
`#hotpatch pause|resume|rollback|commit`. The Deploy page uses the same
controller. See `utils/control/smoke/gui.md` for the browser checklist.

With two players in different zones, signed releases FROM and RELEASE, a
zero-minute canary and three-minute observation, run case 12 with
`INJECT_T_EXIT=1` first. The script stops one occupied target host 60 seconds
into observation. Return one occupied zone to node A if needed before case 11.
Both cases compare currency and inventory. Hailstone Server recorded an automatic
rollback on host restart (15), manual rollback (16) and commit (17). Earlier,
the in-game GM started and reversed 13. The status gate, missing link and
insufficient role all refused the command. An interrupted drain exposed a
duplicate replacement on the next attempt (14). HostRollTest covers reusing
the surviving original host on reversal.

For W5-7 use an empty test inventory for 13005 and 13006. Install
`utils/zone_state/smoke/w18_loot.lua` as `qeytoqrg/player.lua` only if that
path is free. Boot the zone with Hailtest, verify a backup and start
`utils/cluster/loot-window.sh` with HSCTL_TOKEN exported. After it reports
the PID, use the probe to kill a test NPC carrying both items and loot
13005. Check for one inventory entry, loot 13006 after takeover, then
verify the corpse disappears. Remove the fixture and both test items.

On Hailstone Server the watcher measured 60.09 ms from reading the EVENT_LOOT
line to SIGKILL. The backup took 335 ms to promote, loaded seq 49512 and
applied the item removal at 49516. Both item rows named the same corpse.

For the older-copy test we used Erudin, full copies every five seconds,
a 22-second rollback age and two attributed crashes. The first takeover
used seq 8089. The second used 6612, before the death (7499) and loot
(7607). The GM retained one ration. Replay rebuilt one corpse with one
item. The standard probe's loot selector requires both NPC and corpse
flags, while a reconstructed corpse arrives with only the corpse flag.
A temporary probe restricted to the named test corpse retrieved the
water flask and the empty corpse disappeared. No client change ships here.

For S5-22 enable Zone:StateSavingOnShutdown, install the zs_zone door
fixture and the zs_enc named-handler encounter in Qeynos Hills. Stop
both zone hosts during combat, then stop control. Start control and
both hosts again. Compare the shutdown file with the restored zone and
check that the file was consumed. Hailstone Server restored a 22,668-byte file
with door 4 held, zone variable zs_zone, Sarri Modav at 98% HP and the
Frost_Prize corpse with its water flask. The encounter retained phase 1,
one hit and both registrations, then advanced to phase 2 on signal.
The legacy zone_state_spawns count stayed at zero.
