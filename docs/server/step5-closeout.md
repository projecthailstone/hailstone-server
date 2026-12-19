# Step 5 integration audit, 2026-12-18

The final scheduled server wave is integrated locally. Wave 17 merged at
`1227ace46` and Wave 18 at `24e6daba9` on `phase2/step5-zone-hosts`.
The latter tree matches `phase2/wave18` at `ae2d023da`. The client remains on
`zone-resume` at `b00cc8d5d` for separate review under [the owner's decision](step5-plan.md#4-questions-for-the-owner).

The owner waived the two-week all-host stability run on 2026-12-18. The original single-container
stack used Wave 16 with lease and unit modes 0, resume off and 9000 ms keepalive. The recovery tests
use a temporary cluster with two zone hosts on one physical computer, strict leases, resume enabled
and 500 ms keepalive. These tests cannot establish physical machine redundancy or long-term stability.

## Installed release

Hailstone Server runs signed build `2d35702a3` in the original single-container topology. The signature
verified. The supervisor reported login, world, UCS, control, two zone hosts and Spire running.
No eqlaunch or standalone zone process ran. Spire rewrote its minimum pool size to ten despite
the zero in setup. Its launcher remains disabled. The normal rules are restored, including
resume off, lease and unit modes 0 and fault commands off. A fresh login confirmed resume was
not granted, booted qcat on host 2 and camped. The two hosts share one machine.

The original database counts returned to 12 login accounts, 12 game accounts and 14 characters.
The cleanup matched all 300 temporary identities before deleting their data. A follow-up scan
found no rows for those IDs in the checked gameplay tables. The temporary quest script, test corpse
and summoned GM pet were removed. Deployment history and diagnostic logs remain.

## Host-only closeout

- Removed eqlaunch and sleeping zone boots. Kept named single-zone debugging. All 1,740 standard
  server tests passed after retirement. Cutover tests passed 92 checks. Release tooling passed 97,
  including rejection of missing and stale GUI manifests. Live Chromium loaded Cluster and Deploy
  with a test API token and displayed the running host and deployment planning controls.
- The GM booted qcat using server number 999. A second request using 0 reported the active zone.
  The local world console booted bazaar with the static argument.
- A host crash with three clients resumed all three on the backup in 2,223–2,228 ms. Both group
  members still saw each other and the same leader. A one-sided accepted trade was gone on recovery.
  The trade carried no currency or items. This does not prove recovery of an item transfer.
- Bazaar moved in shadow mode from host 1 to host 2. The sections matched, the freeze lasted 95 ms
  and the player resumed in 222 ms. After killing host 2, the same player resumed on host 1 after
  1,817 ms of silence. Both resyncs merged 55 records with no zone reload. The test involved
  one idle player, without an active trader or buyer.
- The DB-only partition used a temporary TCP proxy in host 1's namespace. The proxy closed
  existing DB connections and refused new ones for ten seconds. World, control and the backup
  stayed connected. Qcat lost epoch 38 after 1,763 ms without renewal (lease 1,750 ms). Host 2
  acquired epoch 39, and the probe resumed after 2,212 ms of silence without reloading the zone.
  A skeleton subsequently killed the level-one fixture during camp. It returned to its bind point
  and camped there. This test did not inject a stale write after reconnect.
- Deploys 18 and 19 used signed builds with content build hashes `cc355541b1ba3d07` and
  `6fce4f351fcb9461`. The test target changed the layout identifier only. The underlying
  structures stayed identical. Both runs built separate segments, held publishes and
  removed the hold on rollback. Deploy 18 stopped during the initial host roll. The
  controller adopted the original host, retried the move after a stale placement report
  and rolled back. Deploy 19 needed no manual host cleanup. It moved both occupied zones,
  handed over world in 909 ms and reached observation. On rollback world switched back
  in 924 ms. The North Qeynos move had a 1,018 ms freeze and a 1,614 ms client resume.
  Both clients completed their ten steps with seven passing assertions each.
- On the separate stock server the final client passed CR1, CR2, CR4, CR5 and CR6. Combining scripts
  initially made CR5 count the two preceding CR2 zone loads. Running CR5 alone passed all 11 checks.

## Copy performance with 300 players

**The 2 ms average capture target failed.** These are wall times on the zone thread for
fingerprinting and snapshot capture, ending before submission to the worker. Encoding time
is reported separately. Each window begins with a counter reset after the refresh setting
takes effect. The source and backup containers and all clients shared one machine. No
concurrent build ran during the timed windows. There was no Tracy capture.

| NPC records | Refresh | Deltas | Mean capture | Max capture | Mean encode | Sent B/s | Raw B/s |
|---|---:|---:|---:|---:|---:|---:|---:|
| 159 | 5 s | 87 | 3.351 ms | 4.543 ms | 4.590 ms | 30,824 | 116,275 |
| 159 | 1 s | 87 | 4.204 ms | 8.584 ms | 4.865 ms | 62,180 | 294,847 |
| 1,025 | 5 s | 108 | 7.916 ms | 10.947 ms | 5.762 ms | 33,034 | 145,737 |
| 1,025 | 1 s | 109 | 9.481 ms | 14.032 ms | 7.262 ms | 85,124 | 492,970 |

The initial ramp stopped at 174 probes on a memory limit. For both measured runs the GM
used the normal game directory. The other 299 headless clients used an empty game directory,
no native plugins and the live server's content feed. They logged in through the normal
loginserver. NPC counts come from the snapshot before the timed pair and can vary as mobs
spawn and die. Control reported 300 players and the snapshot contained 300 player records.

On build `325e75150` an additional stress case spawned 830 NPCs at once around the GM
using the S5-19 roaming and combat fixture. A subsequent snapshot contained 986 NPCs.
All 299 probes detected silence and heard their existing session again. Later 78 reported
that the server closed the session and 221 camped normally. This is a failed stress case.
Delayed commands mixed the refresh windows, so those figures are excluded from the table.

On build `2d35702a3` the GM spawned 875 additional NPCs before the ramp, without scripted
roaming or forced combat. Each synthetic character had a starter item. The earlier minimal
characters had empty inventory. These changes isolate sustained load from the burst but
cannot establish a cause for the disconnects. The final snapshot still had 300 players and
1,035 NPC records. All 299 load clients finished five steps and camped normally without
silence recovery. The GM finished all 26 steps and cleared all 875 test NPCs. The backup
reported 1,085 matching digests, zero mismatches and zero resync requests after camp.
Both measured windows lasted 24.5 s. The worker reported zero waits.

### December 18 follow-up on the local performance branch

The code at `1ce1823af` builds the live and quiet NPC lookup tables on the copy worker.
The zone skips a second buff scan for quiet NPCs when there are no retired spells.
Reliable UDP uses each packet's retry delay, a 128-packet send window per stream, a
shared retry budget, a requested 4 MiB socket receive buffer and immediate sends when
possible. Linux hosts with more than 32 connections read a bounded batch of replies
before retransmitting. The 30-second timeout starts at the first transmission. Queued
packets occupy the existing sequence map and the sender closes at the 10,000-sequence
comparison limit.

One early ramp dropped 40,810 datagrams under compiler contention. In later burst
experiments, all 300 sessions still closed even with zero receive drops. A 13-packet
window first charged queue time to the transmission deadline, then hit the sequence
limit after the deadline was corrected. The final run used a wider window and filled
it on the retry tick. These runs changed several variables and do not isolate the cause
of the original 78 disconnects.

The final tests used worktree binaries on Hailstone Server. Their embedded build ID still
identified the previous release. The online lease count and snapshot each reached 300.
The burst script waited 12 seconds after spawning 830 NPCs, checked the snapshot, reset
the counters and sampled combat at five-second refresh. It kept the NPCs active beyond
the 30-second timeout. The GM received both confirmations and completed 21 steps.
The snapshot counted 988 NPC records during combat and 158 after removal. All 299
probes passed their three assertions, reported no silence recovery and camped normally.
The GM camped too. The backup reported 1,136 matching digests, zero mismatches and
zero resync requests at the post-run check. The active socket showed zero receive drops
after NPC removal. The full suite passed 1,742 tests, including the corrected check
that the host-only cutover omits the retired boot order setting.

| NPC records | Refresh | Deltas | Mean capture | Max capture | Mean encode | Sent B/s | Raw B/s |
|---|---:|---:|---:|---:|---:|---:|---:|
| 988, combat | 5 s | 86 | 8.357 ms | 10.321 ms | 10.702 ms | 131,317 | 576,993 |
| 1,032, steady | 5 s | 109 | 5.476 ms | 12.522 ms | 4.977 ms | 34,155 | 151,886 |
| 1,032, steady | 1 s | 107 | 6.978 ms | 9.632 ms | 6.467 ms | 85,007 | 490,753 |

The steady run used 875 extra NPCs before login. The two windows lasted 24.5 and
24.4 seconds. The GM cleared all 875 NPCs and completed all 26 steps. All 299 probes
passed their assertions and camped without silence recovery. The backup reported 1,063
matching digests, no mismatches and no resync requests. Neither run recorded worker
waits. The server and clients shared the same machine. These are individual runs,
with no long-duration stability test or Tracy trace. **Capture still exceeds 2 ms.**
The candidate remains on the local performance branch for further work.

Afterward the test stack returned to signed release `2d35702a3`. The cleanup matched
all 300 temporary identities. Counts returned to 12 login accounts, 12 accounts and
14 characters. The checked tables had no remaining fixture rows. The temporary script
and pet were removed and the test rules restored. A normal login, zone entry, resume
capability check and camp passed on the restored server.

### December 18 follow-up on capture cost and acknowledgments

At `f8d31d5d8`, the gather uses a zone-local bitset keyed by entity ID while the worker
still receives stable UIDs. The zone prefetches upcoming NPC and client fields, reserves
player timer storage and constructs records directly in the output maps. The fingerprint
now lives alongside the AI timer lookup. The rolling refresh, fingerprint fields, thread
ownership and wire format are unchanged. A cumulative acknowledgment outside the current
modular queue span can no longer retire sent packets. Tests cover wraparound, a hole
left by a selective acknowledgment, queued packets and the 10,000-sequence limit.

Temporary timers sampled every eighth capture before the changes. With 300 players and
roughly 1,040 NPCs, typical fingerprint loop times were 1.8–2.0 ms, player capture
1.3–1.4 ms, and Lua capture varied from under 0.1 ms to about 0.9 ms. At one-second
refresh, gathering zone and NPC core records took about 1.4 ms and combat about 0.9 ms.
These are elapsed times, including allocation and memory access, from steady-clock
instrumentation. There was no Tracy trace or independent allocation count.

| Workload | Refresh | Deltas | Mean capture | Max capture | Mean encode |
|---|---:|---:|---:|---:|---:|
| Profile, 1,040 NPC records | 5 s | 108 | 5.485 ms | 6.961 ms | 4.975 ms |
| Profile, 1,040 NPC records | 1 s | 108 | 7.140 ms | 10.643 ms | 6.327 ms |
| Optimized, 1,032 NPC records | 5 s | 108 | 4.973 ms | 7.167 ms | 4.869 ms |
| Optimized, 1,032 NPC records | 1 s | 108 | 6.688 ms | 9.304 ms | 6.357 ms |
| Optimized combat, 990 NPC records | 5 s | 86 | 8.335 ms | 9.976 ms | 10.613 ms |

The timed runs used Hailstone Server worktree binaries. Both optimized workloads had 300
player records, no worker waits, 299 successful probe scripts and a clean GM camp.
No probe reported silence recovery. The steady and combat checks respectively saw
1,060 and 1,122 matching backup digests with no resync requests or mismatches.
The GM confirmed 830 NPCs spawned and cleared during the burst. The clients and hosts
shared one machine. Four profiling characters died and were reset before the optimized
runs, which used deity 212 instead of 201. Only the profiling build included the stage
timers. Differences between runs are indicative. **The 2 ms average remains unmet.**

All 1,742 server tests passed. After the load tests, the GM requested a dropped
delta, a corrupt digest and a forced full. The backup reported one base refusal,
one digest failure, two resync requests, four fulls including the initial one, and a
healthy map. The 18-step GM script passed. Cleanup matched 300 temporary identities.
The checked tables contained no remaining rows for those IDs. The original rules and
signed release `2d35702a3` were restored. Login, zone entry, the disabled resume
capability and camp passed on that release.

### December 18 recovery and concurrency follow-up

- The isolated MariaDB 11.8 run passed all 1,756 tests, including the live fence and
  world-clear tests with empty character and bind tables. The new fence case drops the
  writer's SQL connection, transfers ownership and reconnects. A stale full save leaves
  no test row, sequence change or commit callback. The replacement owner advances both
  sequences. This tests reconnect after session loss separately from the earlier
  ten-second proxy partition.
- Two clients opened a trade with a Cloth Cap. The database showed the sender holding
  it in slot 3000 before host loss. Both clients cleared the trade and resumed after
  2,233 and 2,243 ms. Strict unit mode exposed a rollback on the next login. The cap
  appeared in the client but remained in slot 3000 in storage. The lease callback now
  opens a fenced unit for inventory recovery. With the fix, the database showed one
  cap in the original owner's slot 23 after login and camp.
- Two temporary GMs on the same ThreadSanitizer host ran the H5-5b pathfinding script
  concurrently in North and South Qeynos. Each got five path answers and passed seven
  assertions across 17 steps. The running host mapped libtsan. The report directory
  and captured console had zero warnings and zero fatal reports after shutdown.
  This run included the trade-slot fix and preceded the seller changes.
- Without warm boot the source link loss cleared the active bazaar listing. With warm
  boot the row stayed, but the replacement host had lost seller mode and the listing
  remained after logout. During reattachment the server now checks the old inventory
  GUID, item, charges and augments, then updates the listing with the new serial and
  entity ID in the inventory transaction. Restoring the saved position happens before
  advertising the seller. In the repeat, the seller resumed in 2,215 ms. The Cloth
  Veil changed from serial 28 to 27. An independent shopper saw the trader flag,
  opened the shop and received exactly one item, serial 27 at 700 copper. The shopper
  held no funds. No purchase completed. After camp the row was gone and the veil was
  still in the seller's satchel.
- A player timer awarded item 13073 at sequence 412 after the last backup at 344.
  The player resumed in 2,221 ms. Repeating the same timer consumed the recovery
  credit. One grant row and one item remained. The 13-step probe passed. This used
  a temporary 2,500 ms delta interval and 30-second credit lifetime to make the
  replay deterministic. The ordinary settings are 200 ms and five seconds.
- The backup container restored request 132 in its scratch database. The API
  queued the request, refused a duplicate, recorded a successful restore and
  returned healthy status. The temporary admin token was revoked.
- In Chromium, an operator drained host 1 while it had no zones, reopened it
  and reloaded the page. The controller still showed the host accepting zones.
  The temporary browser token was revoked. This did not test an occupied drain.
- The first group run exposed a stale chat assertion. The load confirmation had
  already cleared the earlier trade notice. Checking both clients' logs instead
  confirmed the reset. Both players kept their group. The inviter retained the
  buff and target, the recipient retained the 5,000 XP resurrection offer and the
  restored trade required both sides to accept again. Saving immediately after
  the in-place load produced identical bytes. A selective edit of spell 3 from
  version 409 to 410 reached both clients with exactly one row changed. The
  restore at 411 returned spell 3 to Summon Corpse. All 36 checks passed on the
  repeat with the spell-only fixture and preconfigured rules.
- The companion test now waits for the owner to camp before the other player
  loads the snapshot. Line-buffered probe logs let the runner see the load before
  the hold expires. The old default bot name contained a prohibited substring.
  The repeat held the bot and pet for the offline owner. The bot returned using
  its saved UID with entity ID 288 instead of 284. The pet was updated from its
  record. When the owner traveled elsewhere and returned, the zone explicitly
  discarded the older records.
- During the initial companion check, North Qeynos lost its lease at epoch 312
  after 1,774 ms without renewal. Both hosts logged database lock timeouts and
  world fenced itself. The clients resumed after 8,018 and 8,072 ms. MariaDB
  did not restart. This was outside the deliberate crash tests and the cause of
  the lock waits remains unknown.

### CPU affinity and Tracy follow-up

A temporary Tracy 0.11.1 build of the integration candidate put the two hosts on
CPUs 0–7 and 16–23 and the probes and recorder on 8–15 and 24–31. They still
shared one machine. The online count sampled every three seconds showed 300
players from 15:43:01 through 15:45:54 local time. The GM spawned 875 NPCs,
cleared them, then spawned 830 for the combat burst. The 175-second recording
included 606 copy calls. The table uses the inner 20 seconds beginning one
second after each reset command, aligned to the first traced copy. All times
are means in milliseconds on the zone thread. The stage columns are partial.

| Workload | Copies | Total | Fingerprints | Players | NPC core | NPC combat | Lua |
|---|---:|---:|---:|---:|---:|---:|---:|
| Steady, 5 s refresh | 89 | 5.229 | 1.888 | 1.369 | 0.669 | 0.390 | 0.430 |
| Steady, 1 s refresh | 89 | 6.624 | 1.757 | 1.272 | 1.318 | 0.888 | 0.945 |
| Combat, 5 s refresh | 38 | 11.820 | 2.332 | 1.770 | 3.908 | 2.478 | 0.612 |

The steady server counters averaged 5.469 and 6.863 ms over 109 and 110 deltas.
The 5.567 ms response at the second reset included the intervening rule change.
During combat the primary logged 52 deltas in 29 seconds averaging 12.063 ms.
NPC core and combat alone exceeded the entire 2 ms budget in the combat window.
Capture starts were up to 2.636 seconds apart despite a 200 ms interval.
The measured copy duration alone cannot explain those gaps. Profile the rest
of the zone tick and packet queue before attributing them to serialization.

All 299 non-GM probes logged silence recovery, beginning at 15:45:52. The GM
completed 42 steps and 298 probes reported a clean camp. One probe lost its
session at 15:45:55 after its character died at 15:45:48. A second character
died at 15:46:15. The server marked 42 clients linkdead during logout even
though clients reported camping. All leases cleared before shutdown. The
backup recorded 1,370 matching digests, zero mismatches and zero resync
requests. Digest agreement does not establish uninterrupted play.

The fixture reused the same NPC name beyond the 300 suffixes supported by
`MakeNameUnique`. The log recorded 1,666 name allocation errors during the
run. Use several NPC names in the next fixture and keep the repeated-name
case as a separate stress test. The trace does not establish what caused
the stalls or how much the naming fallback contributed.

Cleanup matched 300 identities. The first audit found two remaining character
corpses. Both were removed by corpse ID, owner, name, zone and death time.
No corresponding corpse items remained and the repeat audit returned no rows.
The original single-container release and rules were restored.

### Joint NPC capture and packet staging

The zone now visits each NPC once to collect its core and combat records. The
cold restore test checks that the current owner's snapshot is rejected before
trying a previous epoch. The load quest rotates NPC types to stay within the
name allocator's suffix range and checks the actual number spawned.

With 300 players and 830 extra NPCs split equally between combat and movement,
11 combat ticks averaged 1,484 ms. Mob processing averaged 969 ms, zone
processing 318 ms and capture 23 ms. The GM finished the script. Two of the
299 probes closed without a clean camp. All 299 reported silence recovery.
The backup matched 1,111 digests with no mismatches or resync requests.

For the repeat runs, 299 probes disabled content feed negotiation to fit in
memory. The GM kept the feed. The quest spawned 875 idle NPCs in the steady
windows. For the burst it spawned 200 fighting, 200 moving and 445 idle NPCs.
The table uses 20 seconds starting one second after each reset, as above.
The cluster and probes shared one machine. Concurrent compilation affected
the earlier runs. Differences between runs cannot be attributed to a single
code change.

| Build and window | Copies | Mean capture (ms) | Mean tick (ms) | Mean mob processing (ms) |
|---|---:|---:|---:|---:|
| Joint capture, steady 5 s | 82 | 13.500 | 26.379 | 22.693 |
| Joint capture, steady 1 s | 88 | 10.739 | 12.131 | 9.763 |
| Joint capture, burst 5 s | 24 | 16.129 | 676.914 | 442.816 |

In the first repeat all 299 probes recovered from silence and camped. The GM
completed all 42 steps. The backup matched 1,325 digests with no mismatches
or resync requests. The revised build stages small packets in the combined
send buffer, skips a copy for pass-through opcodes and skips empty special
ability slots during capture. A standalone randomized comparison covered
200,000 packets under AddressSanitizer and UndefinedBehaviorSanitizer.

### Interrupted packet test and recovery

The next run reached 300 players. The primary lost its 1,750 ms lease after
2,275 ms without renewal. Its supervisor reported no watchdog byte for
3,113 ms and restarted it. MariaDB logged several aborted connections
during this interval. The initial stall remains unexplained. The backup
matched 512 digests before takeover and the restarted host matched 770
afterward, with zero mismatches and zero resync requests on both streams.

The new owner restored 300 player records. Seven probes disconnected with
reason 6 (superseded), leaving 293 including the GM. All seven had an earlier
attempt logged as attached with an identical 2,783 ms hold. The acceptor
used a single clock sample for a batch of held streams. It now samples each
stream before testing its deadline. The generation checks remain in place.
292 probes and the GM camped cleanly.

The replacement host failed to reload the database quest index and switched
to disk. It could not open `quests/qeytoqrg/player.lua`. The GM's clear
assertion failed and the burst did not run. Discard the interrupted comparison.
On a failed table check or index read, the store now keeps an enabled index
from the same database connection. It still reads script bodies from the
database. Neither follow-up change has been verified in another mass takeover.

Cleanup matched 300 identities and the fixture audit returned no rows.
The database returned to 12 login accounts, 12 game accounts and 14
characters. All ten original rule values matched. Signed release `2d35702a3`
resumed in the original single container. All seven processes were running.
The baseline probe passed all three checks and camped.

### Policy-only publish

A protected test player received the temporary marker when the feed advanced
from 415 to 416 and saw it removed at 417. Both changes affected just domain
6. Registry version 411 stayed in use. All five assertions passed. This
exercised an ordinary apply without a deployment hold.

During an earlier attempt the world watchdog exited with status 75 after
observing another lock holder. World restarted. The cause is unresolved.
For the next occurrence the watchdog now reports the connection that took
the lock, the connection that checked it and the holder it observed.
The fencing decision is unchanged.

## Evidence by wave

The table reconciles earlier slice notes with later results. The live measurements
come from the [integration plan](step5-plan.md#3-slices-and-landing-order),
[zone-state tests](zone-state.md), [world checks](world-ha.md),
[host checks](zone-hosts.md), [client checks](client-resume.md),
[deployment checks](hot-patch-ops.md) and [cluster runs](../../utils/cluster/README.md).
The initial audit used local binaries, disposable build containers and a mock web API.

| Wave | Evidence and limits |
|---|---|
| 1 | Host inventory, state format, world baseline, resume protocol and signing underpin the later runs. Signed deployments exercised the release path. Connecting directly to a second loginserver does not exercise client failover. |
| 2 | Zone-level snapshots, world fencing, leases, supervisor and resume offers integrated. Later handovers and player takeovers exercised these together. |
| 3 | NPC and system records, thread-local state and save units integrated. The address takeover templates still need two machines. |
| 4 | Quest timer smoke passed 20 checks, ground items 11. Trade fencing passed with one pair. The later CR2 run covered the incarnation check. |
| 5 | CR2 resync passed 19 checks. Corpse smoke passed 20. Mercenary tables were unavailable. Manual stock resurrection remains open. Wave 6 closed the lagging replica check (6/6, `be0968d32`). |
| 6 | Warm restart, refusal, poison, encounter and save-policy checks ran. Restore tests passed disk, LAN and broken-backup cases. Request 132 passed later. Stock character-select cases remain open. |
| 7 | Same-host attach and world-container ownership integrated. The different-character container check and second-account reconnect variant lack recorded passes. |
| 8 | Resume, watchdog and player state integrated. The single-player save/load check passed eight checks. The follow-up above covered groups and absent owners. |
| 9 | Epoch ownership and the multi-zone host integrated. The real seamless move arrived in Wave 15. Verify stale epoch routing with two clients. |
| 10 | TSan unit run passed 1,456 tests after two race fixes. The follow-up above added simultaneous players on one instrumented host. The CR6 stock pass predates the final client changes. |
| 11 | World host routing and attach checks ran. The strict DB timeout test stopped the zone in 2.8 s. This covers self-stop separately from backup promotion after a partition. |
| 12 | Shared hosts under hs-node passed their live smoke. Later cluster cases used the supervisor and isolation hosts. |
| 13 | Test cutover to hs-node and the world fence ran with a fallback path. The current single-container stack is still the fallback. |
| 14 | Shadow and bytes moves passed 19 checks. UCS handover and restart passed 21. Multi-player moves, manual chat and real browser operations are separate checks. |
| 15 | Seamless moves, host roll, reload generations and copy fault tests ran. A quest publish during a move remains open. Wave 16 addressed the mean copy budget miss. |
| 16 | Five smoke scripts passed. Spell coverage lacked a caster. Off-thread copy averaged below 2 ms with 40 additional NPCs, with individual spikes. Canary rollback, grant persistence, ground pickup and link reconnect were exercised. |
| 17 | Ten clients resumed in 2,225–2,248 ms in the idle run. Mixed combat, isolation, rollback, fresh boot, quarantine, handover and chaos cases 1–10 ran. An occupied isolation slot can leave another zone down. |
| 18 | GM permission refusals and an authorized deployment ran. Cases 11–12 covered manual rollback, commit and automatic rollback. The 60.09 ms loot fault, older-copy replay and mid-fight cold restart passed. A temporary probe selected the reconstructed corpse by name. |

## Remaining verification

1. **Recovery integrity.** Reproduce the lost lease and repeat the 300-player takeover
   with the quest reload and deadline changes. Verify quest execution and every reconnect.
   The stale writer and the proxy partition passed separately.
   Repeat the stale save on the partitioned game host itself after its connection returns.
2. **Deployment compatibility.** Repeat with genuinely different structures and check
   the content references after deployment rollback.
   The selective spell edit above tested the feed separately from a build rollback.
3. **Client and group coverage.** Manually check character select and the resume UI. Exercise raids and changed player IDs. Compare both clients' final state after the move.
   Use a caster for the outstanding spell checks. Keep the stock and Hailstone Server fixtures separate.
4. **Operations.** Complete the remaining browser checks against the controller,
   including isolation and deployment. Repeat the
   burst on independent client hardware and bring mean capture within 2 ms.
5. **Later work.** W5-10 live and D5-15 need a second machine. D5-16 also needs a failover tool decision. W5-8c
   needs separate client approval. Verify the backup SSD and LAN restore before relying
   on them during a cutover.

## Step 6 handoff

On 2026-12-18 the owner deferred the outstanding checks above and continued
with [Step 6 management](step6-plan.md) from `e97dc6f69`. The failed load
and recovery checks remain open. The running release stays unchanged.

[Management](management.md) assigns live operations, rules, logs, accounts and in-game tools
to Step 6. The initial inventory below follows [the API route list](../../hs-control/web/src/lib/api-types.ts)
and [the GUI](../../hs-control/web/src/App.svelte). Keep Spire available until operators have
checked the replacement tools.

| Area | Existing interface | Next check |
|---|---|---|
| Live operations | Cluster and process endpoints, `cluster.read` and `cluster.manage` | Inventory player operations and distinguish player permissions from host management. |
| Rules | Policy uses `content.read` and the change set workflow | Identify runtime rules separately from client policy. |
| Logs | Audit read and verify, incidents and host log-level changes | Define access to runtime log records and redaction before exposing them. |
| Accounts | `admins.manage` handles controller administrators | Keep game-account actions distinct from administrator management. |

The in-game publishing
decision remains open. Carry the capture budget and burst disconnects as Step 5 issues.

## Regression results

- Server tests passed 1,741 of 1,741 using the existing build of the identical Wave 18 tree.
- Migration lint checked 362 entries with nine allowed findings. Replaced-table inventory,
  engine DDL, off-thread checks, globals and content layout passed. The ABI check against
  Wave 16 compared 207 structs with no struct or ServerOP changes.
- Python tooling passed 146 tests. The remaining test requires a real build directory
  and passed separately with `HS_GLOBALS_BUILD` set to the Wave 18 build.
- The web build and 132 Vitest tests passed. Svelte reported no errors or warnings.
  Vite warned about the size of the main bundle. Chromium passed 60 checks with
  the local mock API, including deployment planning and scope changes, permission
  gating, cancellation, pause, resume, rollback, commit, drain and isolation.
  The Cluster deadline input now uses scoped CSS under the existing content security
  policy. The browser test waits for the header to receive a new draft before checking
  its selection. Set `WALK_WAIT_SCALE` to allow longer browser waits on busy machines.
- The separate client suite passed 5,874 cases with 92 skipped. Optional vector
  fixtures were unavailable. No new stock-server session ran during this audit.
- The expanded run passed 1,756 of 1,756 server tests, including the DB suites.
  It used an isolated MariaDB with empty character_data and character_bind table
  definitions. The reconnect test now compares a five-second query before and after
  applying the existing three-second read timeout. During an eight-second DB pause
  two queries failed, the slowest call took 3.00 s and the session recovered with
  wait_timeout 10. The production timeout did not change.
- After the quest and timing changes the isolated suite reported 1,760 tests
  at 100%, including 12 script store tests. The pause case runs separately
  and the job runner was unavailable in that container. The rebuilt zone
  passed all 17 snapshot checks. The standalone Lua load fixture passed 10
  cases, including partial spawn failure.
