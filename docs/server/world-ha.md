# World, characters and saves under failover (phase two, step 5, area W)

Step 5 makes zones move between hosts and survive a host crash. This design covers what has to hold around the zones
while that happens:

- **World:** two world processes run, and only one of them is active.
- **World restarts:** the new world rebuilds its state from the zone hosts instead of wiping it.
- **Characters:** a character is loaded by one process at a time.
- **Saves:** item and money changes are all or nothing, and they reach the database before anything else can see them.
- **Login and chat:** both can be reached when one address is down.

It sits beside four sibling designs, named by their slice prefixes below:

| Prefix | Design | What it owns that this design uses |
|---|---|---|
| Z (slices `H5-`) | [zone-hosts.md](zone-hosts.md) | zone hosts, zone threads, placement (`hs_zone_placement`), its ops on this design's `ServerOP_HsCluster` link |
| S | [zone-state.md](zone-state.md) | snapshots, the crash ladder, `hs_ground_items`, `hs_zone_effects`, the per-zone ownership epoch (`hs_zone_owner`) |
| D | [hot-patch-ops.md](hot-patch-ops.md) | hs-node (the process parent), the one-machine cluster harness, the deploy's use of the world handover (`world.handover` op), hung-leader handling |
| M | [management.md](management.md) | hs-control, its link to world, `hs_audit_log` |

Section 2.6 lists every point where this design and its siblings overlapped, and which design now owns it. Every
number this design proposes (ServerOPs, tables, rules) is in section 2 for step5-plan.md to reconcile, the way
step4-plan.md did for step 4.

Status: design, wave 1 merged. Built: W5-0's measuring scripts and (wave 2, W5-0L) the setup of its throwaway
accounts and characters (1.8, not yet run), **W5-1a** (section 16 has what it
delivers and how it differs) and **W5-2** (`hs_counters`, group and raid ids from the DB; section 4.4 step 2 says how
it was built). **W5-1b** (wave 2: standby, leader lock, epoch, world `hs_holders` rows, same-machine kill, bind retry,
the fence behind `world.leader.fence`) is built, unit-tested, live test not yet run (section 16, "W5-1b as built").
**W5-4a** (wave 2: zone holder rows and character online leases behind `Hailstorm:LeaseMode`; section 5.9 says how it
was built and where it differs). **W5-10** (wave 3, templates only: `hs-node leader-check world`, the keepalived
templates and [runbook-world-ha.md](runbook-world-ha.md); section 16, "W5-10 as built"; the live test needs a second
machine). **W5-3** (wave 4: the HsCluster envelope, `world.hello` and the hosts' epoch check, both sides of
`world.handover`, `zone.resync` and `world.resync_done`; section 16, "W5-3 as built"; live test not yet run).
**W5-9** (wave 14: world's relay hold for UCS-bound messages, the `hs-ucs-probe` chat probe and the live chat check;
section 16, "W5-9 as built"; live run by the integrator). Nothing else here is built.

## Contents

1. Today: what the code does
2. Numbers this design proposes, and what the siblings own
3. World leader lock
4. World restarts without wiping state (warm takeover)
5. Holders and character online leases
6. Units: all-or-nothing writes with fencing
7. Save policy
8. The crash window: what protects items
9. Login address list
10. Chat reconnect
11. Machines, the floating IP and the one-machine test
12. Failure cases
13. Timings
14. Risks
15. Not verified
16. Slices
17. Questions for the owner

---

## 1. Today: what the code does

Every statement here comes from the files cited (branch `phase2/step5-zone-hosts`, which holds all of step 4).

### 1.1 World-side wipes

`world/main.cpp` and `world/world_boot.cpp` do the following at boot, in this order. Each step that would harm a
running cluster if a second world did it is marked. The last row is not at boot: it runs whenever a zone's link to
world goes away.

| Step | Where | Harmful from a second world? |
|---|---|---|
| Withdraw the last boot's content version (removes `current` and every version-0 manifest) | `world/main.cpp:239`, `common/content_build.cpp:1160-1182` | **yes**: zones that start afterwards wait for a build the running world never makes |
| Register login servers | `world/main.cpp:263` | yes: a login server replaces a world that has the same name (`loginserver/world_server.cpp:405-413`) |
| Database migrations | `world/world_boot.cpp:345` (`CheckDbUpdates`) | yes: two migration runs at once |
| `ClearGroup`, `ClearRaid`, `ClearRaidDetails`, `ClearRaidLeader` | `world/world_boot.cpp:371-376` | **yes**: deletes every group and raid row while the zones still hold those groups |
| `ClearGuildOnlineStatus` | `world/world_boot.cpp:378`, `common/repositories/guild_members_repository.h:215` | **yes**: all guild members show offline |
| `ClearTraderDetails` (truncates `trader`), `ClearBuyerDetails` | `world/world_boot.cpp:382-383`, `common/database.cpp:2269-2274` | **yes**: removes every bazaar listing of traders still in the bazaar |
| Rules loaded from the DB (`rule_values` rows win over `ruletypes.h` defaults) | `world/world_boot.cpp:396-417` | no |
| `ClearMerchantTemp` when `World:ClearTempMerchantlist` (default true, `common/ruletypes.h:343`) | `world/world_boot.cpp:428-431` | **yes**: merchants in running zones lose their sold-item stock |
| EQ time of day loaded from the DB | `world/world_boot.cpp:433-437` | **yes** on a restart: the saved time can be 10 minutes of real time old (1.2) |
| Port check: if the servertalk TCP port is taken, `return 1` | `world/main.cpp:284-287` | a second world exits with a failure code |
| The servertalk listener and the client UDP listener on 9000 (hard-coded) | `world/main.cpp:324`, `:477` | the UDP bind uses `UV_UDP_REUSEADDR` (`common/net/reliable_stream_connection.cpp:77`), so a second process in the same network namespace **can** bind 9000/udp as well; the TCP bind has no such flag (`common/net/tcp_server.cpp:66`) |
| **Not at boot:** a zone's servertalk link goes away → `ZSList::Remove` → `CheckToClearTraderAndBuyerTables` deletes every `trader` and `buyer` row of that zone and instance when it is the bazaar | `world/main.cpp:341-345`, `world/zonelist.cpp:80-86`, `world/zoneserver.cpp:1940-1953` | **yes**, and not only from a second world: one servertalk client runs per zone (zone-hosts.md, "World link"), so when the bazaar moves to another host or its host crashes, the source link goes away and world deletes every bazaar listing while the traders carry on in the target |

So a world restarted while zones keep running wipes groups, raids, guild online flags, bazaar listings and merchant
stock, and the zones keep in-memory objects that no longer match the database. A bazaar move or crash wipes the
bazaar listings even with no world restart.

### 1.2 World restart with zones running

Zones survive a world restart already:

- The zone's servertalk client reconnects by itself (`common/net/servertalk_client_connection.cpp:74-103`). On
  reconnect the zone sends `ServerOP_SetConnectInfo` and `ServerOP_SetZone` (`zone/worldserver.cpp:179-240`) and, on
  the next process pass, `entity_list.UpdateWho(true)`, a full `ServerClientList_Struct` per player
  (`zone/worldserver.cpp:90-105`, `zone/entity.cpp:3114-3153`).
- World makes a new client list entry for each report and tells the zone the new id (`world/clientlist.cpp:421-513`,
  `ChangeWID` at `:513`). `/who`, tells and the online checks then work again.
- Petitions are re-read by the zone (`zone/worldserver.cpp:226-230`).
- Dynamic zone (expedition) member status is computed from the client list (`world/dynamic_zone.cpp:59-60`,
  `:238-254`), and shared tasks are loaded from the database at boot (`world/shared_task_manager.cpp:317-345`).
- While world is away, everything a zone sends to world is dropped: `InternalSend` returns when there is no
  connection (`common/net/servertalk_client_connection.cpp:120-123`). Players get "WARNING: World server connection
  lost" (`zone/main.cpp:576-586`).

What breaks besides the wipes in 1.1:

- **Group and raid ids repeat.** World hands out group ids 1,000 at a time from an in-memory counter that starts at
  1 (`world/zonelist.cpp:51`, `:603-611`). Raids take ids from the same counter (`zone/entity.cpp:630`, `:656`;
  `zone/worldserver.cpp:4451-4469`). A new world starts again at 1, so new groups collide with live ones.
- **The EQ clock jumps back.** World saves the time of day only every 10 minutes (`EQTimeTimer`,
  `world/main.cpp:594-608`) and loads it at boot (`world/world_boot.cpp:433-437`). A zone asks for the time when it
  connects (`zone->GetTimeSync()`, `zone/worldserver.cpp:224`) and world answers with its own clock
  (`ServerOP_GetWorldTime`, `world/zoneserver.cpp:1192-1205`). After a restart, game time and day/night can go back
  by up to 10 real minutes. (Code reading in 1.8 suggests the saved real time makes the clock run on; W5-0 measures
  it. Note that a zone that stays up through the restart never asks again: `Zone::GetTimeSync`
  (`zone/zone.cpp:2037-2045`) only asks while `zone_has_current_time` is false, which is set at the first sync
  (`zone/worldserver.cpp:1081`) and cleared only at zone shutdown (`zone/zone.cpp:931`). So the reconnect at
  `zone/worldserver.cpp:224` does not resync; the restarted world's clock reaches only zones booted after it.)
- **Double login after a restart.** At `Client::EnterWorld`, world sends `ServerOP_DropClient` for the login-server
  account to every connected zone except the target (`world/client.cpp:1503-1505`, `world/zonelist.cpp:841-851`),
  and each zone kicks a client with that lsid (`zone/worldserver.cpp:707-719`). That also means a second character of
  the same account drops the first unless both are in the same zone process. The other check,
  `ClientList::IsAccountInGame` (`world/clientlist.cpp:1402-1413`), is in memory and runs only when
  `World:EnforceCharacterLimitAtLogin` is on (default false, `common/ruletypes.h:357`;
  `world/login_server.cpp:204-211`). In the seconds after a world restart, before the zones have reconnected and
  reported, neither guard reaches the zone that still has the character.

Other world memory that a restart loses today (read, not tested):

| State | Where | Lost on restart |
|---|---|---|
| Pending cross-zone guild invites, 30 s each | `world/world_guild_invites.h:3-6` | yes |
| Achievement state update retry queue | `world/achievement_state_update_manager.h:49` (`m_retry_requests`) | yes; the zone comment says completions are durable and reward delivery is recoverable from the ledger at the next login (`zone/client_process.cpp:754-757`) |
| GM zone locks (`pLockedZones`) | `world/zonelist.cpp:51-53` | yes |
| Player event logs not yet flushed | `world/main.cpp:619-622` (`PlayerEventLogs::Instance()->Process()`) | the unflushed batch, on `_exit` |
| LFP list, tell queues, character select sessions | hot-patch-ops.md 8.1 | yes |

### 1.3 Character load and the in-zone guard

A zone authenticates the client (`Client::Handle_Connect_OP_ZoneEntry`, `zone/client_packet.cpp:1374`, auth at
`:1390`). It then finds a client of the same name in the *same* zone process (the "ghost" check, `:1401-1413`), calls
`client->Save()` and `client->Disconnect()` on it, and loads the character from the database (`:1418-1491`). The old
`Client` object is destroyed later, and its destructor runs another `Save(2)` (`zone/client.cpp:795`). Nothing stops
another zone or host from loading the same character at the same time.

### 1.4 Saves

| What | When it reaches the DB today | Where |
|---|---|---|
| Inventory | at each change, one statement per slot | `SharedDatabase::SaveInventory`, `common/shareddb.cpp:223`; 35 direct `database.SaveInventory(` calls, 42 `PutItemInInventory(`, 124 `DeleteItemInInventory(` in zone/*.cpp |
| Carried and banked money | at each change | `Client::SaveCurrency`, `zone/client.h:693`; 17 call sites; `AddMoneyToPP`/`TakeMoneyFromPP` save (`zone/client.cpp:2848-2905`) |
| AA ranks | at purchase | `Client::SaveAA`, `zone/client.cpp:938-978`; `zone/aa.cpp:1182-1186` |
| Unspent AA points, exp, position, HP/mana, hunger, the chat mail key, and everything else in `character_data` | only in `Client::Save`, as one `REPLACE` of the whole row | `zone/zonedb.cpp:1060-1179` (`aa_points` at `:1167`, `mailkey` at `:1176`, `ReplaceOne` at `:1179`) |
| Pet state and pet inventory | only in `Client::Save` | `database.SavePetInfo(this)`, `zone/client.cpp:1062-1073` |
| Merc state | in `Client::Save` and at disconnect | `zone/client.cpp:1046-1056`; `GetMerc()->Save()`, `zone/client_process.cpp:708` |
| Bots | every `Bots:AutosaveIntervalSeconds` (300, `common/ruletypes.h:841`) and at camp | `Bot::Save`, `zone/bot.cpp:1400` |
| `Client::Save` | every `Character:AutosaveIntervalS` (300 s, `common/ruletypes.h:76`), on level change (`zone/exp.cpp:1019`), on logout or zoning (`~Client`, `zone/client.cpp:795`) and a few other places | `zone/client.cpp:997-1124`: 14 separate save calls, each its own statement or statements, no transaction |

Counts are from `grep -rnF '<pattern>' zone --include='*.cpp' | wc -l` on this branch.

**Found while reading: an AA purchase can be refunded by a crash.** The purchase subtracts the points in memory and
writes only the rank (`zone/aa.cpp:1182-1186`). The unspent points live in `character_data.aa_points` and reach the DB
only at the next `Save`. A crash before then reloads the old point total with the new rank.

### 1.5 The item paths

| Path | What it writes, in order | Where |
|---|---|---|
| Player trade | the receiver's money, then each item put and each item delete, each its own statement | `zone/trading.cpp:319-505` |
| NPC hand-in | each trade slot deleted (one statement each), then `EVENT_TRADE` runs, and each reward saves by itself | `zone/trading.cpp:515-521`, `:644` |
| Buy from a merchant | money taken, then the item, then the merchant's stock | `zone/client_packet.cpp:16984`, `:17030`, `:17040` |
| Sell to a merchant | money paid, the merchant stock, `EVENT_MERCHANT_SELL`, *then* the item removed | `zone/client_packet.cpp:17199`, `:17216`, `:17292` |
| Loot | the item put in the inventory, then the corpse row deleted (player corpses) and the item removed from the corpse in memory | `zone/corpse.cpp:1720-1747`, `:908-944` |
| Disconnect | `OnDisconnect`: leave group, save and depop the merc, return both traders' items (`FinishTrade` on both sides), `SetIngame`, `EVENT_DISCONNECT` (quests can give items or money), achievement flush | `zone/client_process.cpp:697-760` (`FinishTrade` at `:728`, `SetIngame` at `:739`, `EVENT_DISCONNECT` at `:749-750`, flush at `:757`); reached from a kick at `:567-569` |
| World drops a client | `Kick(...)` then `Save()` | `zone/worldserver.cpp:716-719` |

**Found while reading: buying with a full inventory loses the money.** The money is taken at `:16984` before the room
checks, and the two "You do not have room" returns (`:17014`, `:17022`) return without paying it back. The code's
own comment says so (`:16981-16982`).

The pattern for doing this right exists already. Phase one put moving items in one strict transaction and
disconnects the client when the commit fails, so the client reloads what the DB holds (`zone/client_packet.cpp:
11613-11650`). Strict transactions (`common/dbcore.cpp:222-264`) matter because `DBcore` reconnects and retries a
failed query once (`common/dbcore.cpp:98-129`). Without strict mode, the rest of a transaction cut by a reconnect
would run in autocommit. Seven places in zone/ use strict transactions today.

Other code uses the **non-strict** calls. Inside a strict transaction, `TransactionBegin()` and
`TransactionCommit()` don't nest: they set `m_strict_transaction_failed` and do nothing
(`common/dbcore.cpp:195-210`), so the outer strict commit rolls back. Callers today: player corpse creation
(`zone/corpse.cpp:376`, `:409`) and three fellowship operations (`zone/fellowship.cpp:267/298`, `:779/786`,
`:903/917`).

One thing that is already safe: items left in trade slots by a crash come back to the inventory at the next login
(`zone/client_process.cpp:764-777`).

### 1.6 Login and chat

- The loginserver keeps no state that outlives a connection. Its world list is the worlds connected to it, and a
  world that logs in with a name already listed replaces the old entry unless `reject_duplicate_servers` is set
  (default false, `loginserver/options.h:29`, `loginserver/world_server.cpp:405-413`). World can register with several
  login servers (`WorldBoot::RegisterLoginservers`, `world/world_boot.cpp:281`, the `loginlist`).
- Hailstone keeps one login host and port per server profile (`src/core/server_profile.h:51-55`, client repo), and
  its session token is keyed by host and port (`src/app/client_app_login.cpp:73`).
- UCS connects to world like a zone (`ucs/worldserver.cpp:49`) and checks a chat login against
  `character_data.mailkey` in the DB (`ucs/database.cpp:128-132`). Any UCS process can therefore take a reconnecting
  client. World writes a new mail key at every `EnterWorld` (`world/client.cpp:1035`); a zone's `Client::Save`
  writes the key it holds back with the whole row (`zone/zonedb.cpp:1176`).
- Hailstone's chat link reconnects by itself: first retry after 5 s, doubling to 60 s, up to 5 attempts without an
  accepted login (`src/net/chat_server.h:97-99`, `src/net/chat_server.cpp:295-300`). A close after the login was sent
  counts as a refusal and is not retried (`:345-346`).

### 1.7 The DB connection

Zone code uses one global `ZoneDatabase database` (`zone/zonedb.cpp:78`): 1,351 `database.` uses in 139 zone .cpp
files, plus 284 `Repository::X(database...` calls (`grep -rhoE '\bdatabase\.' zone --include='*.cpp' | wc -l`, and
the same for `Repository::[A-Za-z]+\(\s*database`). When the player and content DBs are on one server they share a
connection guarded by a recursive mutex (`world/world_boot.cpp:233-238`, `common/dbcore.h:39`). Several zone threads
in one host process can't share that connection for transactions (section 6.6).

`DBcore` sets no read or write timeout and no init command on its connection (only SSL options before
`mysql_real_connect`, `common/dbcore.cpp:340-347`), so a hung DB blocks the caller indefinitely. When a query fails
with a lost connection, `DBcore` reconnects with `Open()` and runs the query again once (`:98-129`). The reconnect
makes a new DB session, so any `SET SESSION` made earlier is gone.

Add-ons may run `CREATE`/`DROP TABLE`, `CREATE`/`DROP INDEX` and `ALTER TABLE` (`zone/addon_sql.cpp:180-189`), through
the global `database` (`zone/addon_host.cpp:619`, `:1055-1069`, `:1187`). In MariaDB a DDL statement commits any open
transaction first.

### 1.8 Measured: world restart with zones up (W5-0)

Status: **run 2026-12-14 (wave 6)** on the test server (192.0.2.10). The numbers below are from that run. This closes the plan's open item "test what world already rebuilds from reconnecting zones".

**Tools** (`utils/world_ha/`):

- `w5_0_world_restart.sh run` snapshots the tables of 1.1, checks the scenario is in place, sends `pkill -9 -x world`
  in the server container, waits for the new world (Spire's launcher; after 30 s the script starts it and says so),
  times the boot from the new world's log, snapshots again and compares. `merchantlist_temp` is read from the
  runtime schema named in `/server/hailstorm.json` (else `eqemu_config.json`, else the player database), and a
  failed snapshot query stops the run instead of counting as zero rows.
  - *EQ clock.* A zone logs `Time Broadcast Packet: EQTime [hh:mm]` when world answers its time request
    (`zone/worldserver.cpp:1056-1080`). It asks only while it has no time yet, that is when it boots a zone; a zone
    that stays up through the kill does not ask again when it reconnects (1.2). The players' `#time` is no help
    either: it prints the zone's own clock (`zone/gm_commands/set/set_time.cpp:26`). So the script reads the new
    world's clock from zones booted *after* the restart: `W50_AFTER_CMD` (`w5_0_scenario.sh after`) `#zone`s a
    probe into `W50_CLOCK_ZONE`, a zone that was not running. Its first broadcast is set against the last broadcast
    before the kill (any zone), carried forward by the real time between them at 3 real seconds per EQ minute; the
    difference is the jump. Surviving zones keep the old world's clock, so a jump means zones disagree until they
    reboot.
  - *Group ids.* World hands group ids to each zone in blocks of 1000, one block per zone connection
    (`world/zonelist.cpp:51`, `:77`, `:603-611`), and the zone replaces its range with the new block
    (`zone/worldserver.cpp:1129-1133`). A restarted world starts at 1 again. So the new group's id (from
    `W50_AFTER_CMD`) is set against the blocks the old world had handed out, counted from the zone connections in
    its log (a lower bound: `ServerOP_GroupIDReq` refills are not logged), not against the group rows still alive.
    The report names the block and which of the new world's zone connections got it.

  The report goes to stdout and `$W50_OUT/report.md`, with every snapshot beside it. `w5_0_world_restart.sh
  self-test` checks the parsing and arithmetic, and runs the whole `run` against a fake docker and database
  (`utils/world_ha/test/w5_0_mock_run.sh`), which behaves as the code above does: surviving zones log no new
  broadcast, and the new group's id lands in a block the old world had handed out.
- `w5_0_scenario.sh start | newgroup | bootzone | after | stop` sets the scenario up with hailstone-client's
  `playprobe` (five characters, plus three for `after`; see the script's header; the leader, the member and the
  clock character must be GMs), and afterwards prints what the clients saw (`#time` answers, group packets, trader
  and world-link lines).

- `w5_0_setup.sh` (wave 2, slice W5-0L) makes and removes the eight throwaway accounts and characters the scenario
  needs, so no one's own characters are used; see "Accounts and characters" below.

**Scenario:** two characters grouped, in two different zones (the group invite crosses zones through world); a
trader in the bazaar with items listed; an item sold to a merchant (a `merchantlist_temp` row); a guild member
online; `#time` noted by a GM before and after (it shows that zone's own clock, which the restart does not touch);
after the restart, a new group formed and a zone booted that was not running before.

**Accounts and characters** (`utils/world_ha/w5_0_setup.sh`, with `w5_0_setup.sql`). All throwaway, made for the
run and removed after it:

| Role | Account | Character | Set up as |
|---|---|---|---|
| leader | `w50leader` | `Wfzleader` | GM (status 255), in `qeytoqrg` at the safe point |
| member | `w50member` | `Wfzmember` | GM, in `qeynos` (another zone than the leader, so the invite crosses zones) |
| trader | `w50trader` | `Wfztrader` | in the `bazaar`, a Trader's Satchel (bag type 51) in general slot 10 holding up to three stackable, tradeable items (Bone Chips, Iron Ration, Water Flask where they exist) |
| seller | `w50seller` | `Wfzseller` | on the spawn point of a merchant in `qeynos2` that keeps sold items and does not stock the item, with one `Bone Chips` (`W50_SELL_ITEM`) in general slot 10. The merchant is one that always stands there: the only NPC of its spawngroup, no grid, no roam box, no spawn condition or time of day, no expansion or content flag, not in `spawn2_disabled`, so the seller's `--shop any` (the nearest merchant) finds it |
| guild | `w50guild` | `Wfzguild` | member (rank 5) of the lowest guild id (`W50_GUILD_ID`); a guild "W50 throwaway" is made only if none exists |
| new_a, new_b | `w50newa`, `w50newb` | `Wfznewa`, `Wfznewb` | where character creation put them (the same start zone) |
| clock | `w50clock` | `Wfzclock` | GM; `#zone`s into `qrg` (`W50_CLOCK_ZONE`) after the restart, a zone no role uses |

Every character is a human warrior made by `playprobe --create`. The passwords are random (20 letters and digits)
and live only in the secrets file `~/.config/hailstorm-w5_0/w50.env` (mode 600), which also holds the `W50_*`
settings the two scripts read, and what cleanup needs (the item and zone ids, and `prepare`'s snapshot of the
item's `merchantlist_temp` rows in the sell zone). The zones, the item and the prefixes can be changed (the script's
header). `cleanup` deletes the characters from the tables `Database::DeleteCharacter` covers when soft deletes are
off, each by its character column: the table list is read from `common/database_schema.h` at run time, but
`character_corpses` and `instance_list_player` are deleted by `charid` (their `id` is the corpse's and the
instance's, which upstream's list gets wrong), a corpse's items and a parcel's containers by their corpse and parcel,
and `guilds` not at all. It refuses while a listed table deleted by `id` also has a character column, so a new table
in the list cannot delete other rows. It also removes their group, raid and buyer rows, the accounts and their
account rows, the login accounts, and the guild if the script made it. Of `merchantlist_temp` it undoes only what the
sale added against `prepare`'s snapshot (a new row is deleted, a row whose charges grew is set back), so stock other
players sold before stays, whichever merchant the seller sold to. `prepare` and `cleanup` wait until no character
can still be link-dead in a zone: `w5_0_scenario.sh stop` kills the probes, which then do not camp, and the zone
saves a link-dead character when Zone:ClientLinkdeadMS runs out, which would write over `prepare`'s rows or bring back
rows of deleted characters. The wait is Zone:ClientLinkdeadMS plus 60 s after the newest probe log was written
(`W50_SETTLE_MARGIN`; more than `W50_SETTLE_MAX`, 600 s, refuses instead). `cleanup --dry-run` prints the statements
first and does not wait. `self-test` runs the pure parts and accounts, prepare, check and cleanup against a fake
docker and database (`test/w5_0_setup_mock.sh`).

**How it was run:** 2026-12-14 23:24 UTC, the step 5 integration build (wave 6, `phase2/step5-zone-hosts` at `be0968d32`), world
killed by `w5_0_world_restart.sh run` (kill -9; Spire's launcher started the new world), the wave 6 integrator.
`cluster.warm_boot` false and `Hailstorm:LeaseMode` 0, so world ran today's boot-time clears (this measures the
stock behaviour that W5-4b's warm boot replaces). The seller sold to the nearest merchant only (`--shop-fallback 0`),
after `prepare` seeded it ally with that merchant's primary faction.

```sh
cd ~/Documents/github/hailstone-server      # on the Docker host of the test host, the step 5 checkout
export EQ_GAME_DIR=... PLAYPROBE=...              # as for hailstone-client's tools/live_smoke.sh
utils/world_ha/w5_0_setup.sh all                  # accounts, chars, prepare (after the link-dead wait), check: ends "setup in place"
set -a; . ~/.config/hailstorm-w5_0/w50.env; set +a
utils/world_ha/w5_0_scenario.sh start             # ends "scenario in place"
W50_AFTER_CMD='utils/world_ha/w5_0_scenario.sh after' \
  W50_OUT=/tmp/w5_0 utils/world_ha/w5_0_world_restart.sh run
utils/world_ha/w5_0_scenario.sh stop
utils/world_ha/w5_0_setup.sh cleanup --dry-run    # read it, then (waits out the link-dead window, about 2.5 min)
utils/world_ha/w5_0_setup.sh cleanup
```

**World boot** (seconds after the kill, from the report):

| Step | Seconds |
|---|---|
| new world process (launcher delay) | 0.6 |
| servertalk listener (`Server (TCP) listener started`) | 4.0 |
| accepting clients | 4.0 |
| login server connected | 4.1 |
| every zone reconnected (10 of 10) | 4.1 |
| of which the content registry (`ready in [n] ms`) | 3.1 (3,130 ms) |

**What survives** (DB rows from the report; "in game" from the probes' logs or a client):

| Item (1.1, 1.2) | DB before → after | In game after the restart | Notes |
|---|---|---|---|
| Groups (`group_id`, `group_leaders`) | 2 → 0, 1 → 0: wiped | both clients still show the group (leader in `qeytoqrg`, member in `qeynos`) for the rest of the run; the zones keep their in-memory groups. `/gsay` across zones not tried | rows gone while the group lives in the zones: a zone that boots later, or a member zoning, finds no group |
| Raids (`raid_members`, `raid_details`, `raid_leaders`) | *(not in the scenario unless a raid is formed)* | | |
| Guild online (`guild_members.online`) | 1 → 1: kept | not checked in game (the probe has no `/guild` list) | |
| Bazaar (`trader`, `buyer`) | trader 3 → 0: wiped; buyer 0 → 0 (no buyer in the scenario) | the trader's client stays in Trader Mode (no packet ends it), but its rows are gone, so a bazaar search cannot find it | the clear at boot (`Clearing trader table details`) |
| Merchant stock (`merchantlist_temp`) | 1 → 0: wiped | not checked in game | `World:ClearTempMerchantlist` true (the default) clears it at every world boot |
| Group id reuse | new group 713001, in block 714 (713001-714000), above the 37 blocks the old world's log shows | | no reuse: W5-2's `hs_counters` carries the block counter across the restart |
| EQ clock (jump in the zone booted after the restart, EQ minutes) | `eqtime` row `44 4 9 5 4010` → `48 4 9 5 4010` (saved again at boot) | jump 0 in `qrg`, booted after the restart (03:52 am against the reference carried forward); the five surviving zones synced again at the reconnect (W5-3's resync) and show jump 0 too | the clock runs on from the saved real time, as the code reading below expected |
| Zones kept running (same pids) | | 10 of 10 (same pids), each saw "World server connection lost" and reconnected within 4.1 s | |
| Players re-listed by world (`/who all`, tells) | | not measured (the probes have no `/who all` or tell step in this scenario) | |

**Code reading to confirm (EQ clock).** 1.2 says the clock can go back by up to 10 real minutes. The code suggests
otherwise: `Database::LoadTime` returns the saved time *with* the real time it was saved at (`eqtime.realtime`,
`common/database.cpp:1758-1792`), and `EQTime::GetCurrentEQTimeOfDay` counts forward from that real time
(`common/eqtime.cpp:60-80`), so a restarted world should run on from the last save with at most one EQ minute lost
to rounding. Only `World:BootHour` (`common/ruletypes.h:361`, default 0) resets it. The measured jump in a zone
booted after the restart decides (zones that stay up cannot show it, see Tools); 1.2 and W5-3's held
`GetWorldTime` are corrected after the run if it is about 0.

**Conclusions:** world is back in about 4 s and every zone process lives through the kill. What a cold boot loses is
exactly its own boot-time clears: group and raid rows, trader and buyer rows, and `merchantlist_temp`, while the zones
still hold the groups and the trader in memory. So W5-4b's warm boot (no clears when `cluster.warm_boot` is on,
precise clears for characters with no live lease) is what keeps them; W5-2's counter already prevents group id reuse;
the EQ clock does not jump (1.2's "back by up to 10 real minutes" is not seen: jump 0, so W5-3's held `GetWorldTime`
is not needed for the clock); guild online survives. Not expected from 1.1: nothing.

---

## 2. Numbers this design proposes, and what the siblings own

These are proposals for step5-plan.md to reconcile.

### 2.1 ServerOP

| Value | Name | Direction | Slice |
|---|---|---|---|
| 0x47C8 | `ServerOP_HsCluster` | both (world ↔ zone hosts) | W5-3 |

0x47B4 and 0x47B6 are hot-patch-ops.md's; zone-hosts.md adds its ops to this link and takes no ServerOP
(step5-plan.md). The planned world handover is an op, not a ServerOP: `world.handover` from hs-control to world on the
existing `HsControl` link (with a reply, hot-patch-ops.md R-W1), and from world to every host on this link.

One opcode with a JSON body, using the same envelope as management.md's hs-control packets:

| Offset | Field | |
|---|---|---|
| 0 | `u32 magic` | `0x4c435348` (`HSCL`; distinct from every magic in step4-plan.md and the step 5 siblings) |
| 4 | `u16 format` | 1 |
| 6 | `u16 status` | 0 |
| 8 | `u32 request_id` | 0 unless a reply is expected |
| 12 | `u32 json_len` | at most 1 MiB |
| 16 | JSON | `{"op": "...", ...}` |

The ops are in sections 3.6 and 4.4. JSON is used, not a struct, because world and zone hosts run different builds
during a rolling hot patch (the same reason management.md gives).

### 2.2 Tables (all in the player DB)

| Table | What | Made by | Slice |
|---|---|---|---|
| `hs_holders` | one row per world or zone host process: epoch, heartbeat, the leader's connection ids | rows written by world and zone hosts **at process start**; the table is W5-1a's migration | W5-1a (table), W5-1b (world rows), W5-4a (zone rows) |
| `hs_counters` | named counters: `group_id`, `world_epoch`, `holder_epoch` | world at start, seeded from the live tables | W5-2 |
| `hs_character_online` | the online lease per character, with a per-acquire token and the `unit_seq`/`save_seq` counters | zone hosts at start | W5-4a |

They are custom expand migrations (step5-plan.md's rule for every new step 5 table), so they exist before any process
of the release starts and never come from zone code: a `CREATE TABLE` inside an open unit would commit it (section
6.3). They go in the player DB because they guard items, following the rule in databases.md, and because they must
commit in the same transaction as the character writes they fence. "Made by" above is the slice whose migration
creates them.

This design adds **no** item tables. Items in the crash window are zone-state.md's (`hs_ground_items`,
`hs_zone_effects`, `hs_zone_owner`; section 8).

### 2.3 Rules and configuration

| Name | Default | Where | Slice |
|---|---|---|---|
| `Character:AutosaveIntervalS` | 300 → **45** | rule default, **plus a migration** that sets `rule_values` rows still at the stock `300` to `45` (world loads `rule_values` at boot and those rows win, `world/world_boot.cpp:396-417`) | W5-6 |
| `Character:SaveOnQuestReward` | true | rule | W5-6 |
| `Hailstorm:LeaseMode` | 0 | rule: 0 off, 1 shadow (acquire and log, never refuse), 2 enforce | W5-4a |
| `Hailstorm:UnitMode` | 0 | rule: 0 off, 1 units (begin and commit, no fence), 2 fence (tests only: no poison, memory can diverge after a fenced rollback, 6.10), 3 fence and poison | W5-5b-d |
| `Hailstorm:BusyRefusal` | true | rule: while the lease worker's last heartbeat failed, refuse trades, looting and merchants with "The server is busy, try again in a moment" (question 4, owner answer 4.24, 6.12); only acts with `LeaseMode` 1 or 2 (no worker, no heartbeat otherwise) | W5-5d |
| `world.leader` block (`holder_id`, `fence` false (3.3), `ping_ms` 1000, `fence_ms` 5000, `kill_after_ms` 8000, `lock_session_timeout_s` 10, `try_ms` 1000, `bind_retry_s` 30) | | `hailstorm.json` | W5-1b |
| `cluster.holder_heartbeat_ms` 2000, `cluster.holder_dead_s` 15, `cluster.zone_in_wait_ms` 5000, `cluster.lease_reconcile_ms` 10000, `cluster.transit_s` 60 | | `hailstorm.json` | W5-4a |
| `cluster.warm_boot` | false | `hailstorm.json`: false keeps today's clears at every world boot; true turns on 4.1 (step5-plan.md question 4.25) | W5-4b |
| `[login] addresses` | empty | client policy (domain 6) | W5-8 |

World timing settings go in `hailstorm.json`, not in rules: world reads rules from the DB only after it is leader.
Every enforcement in this design has a switch that turns it back to logging only (a rule, or for world, which reads
rules only once it leads, a `hailstorm.json` key), so each slice can land in shadow mode and be switched on after a
live run.

### 2.4 Locks

| Lock | Holder |
|---|---|
| `GET_LOCK('hs_world_leader', 0)` | the active world (W5-1b) |

The existing locks `hs_content_publish` and `hs_control_instance` (step4-plan.md) are unchanged.

### 2.5 Exit codes and the fenced marker

| Code | Meaning | hs-control's reaction |
|---|---|---|
| 75 | world fenced itself (lost the leader lock or the DB) | restart as standby; not counted as a crash |
| 76 | zone host fenced itself (its holder row was taken over) | restart; not counted as a crash |

hs-node is the parent of every game process (step5-plan.md, hot-patch-ops.md 6.1), so it always reads the exit code
with `waitpid` and reports it in `proc.exit`. Before `_exit`, the fencing process also writes `run/<name>.fenced`
(one line: pid, process start time from `/proc/self/stat`, code, reason) with `open`/`write`/`close`, no DB, so the
reason is on record; hs-node attaches it to `proc.exit` and deletes it when it starts the replacement.

### 2.6 Overlaps with the sibling designs, and who owns each

| Topic | Before this revision | Now |
|---|---|---|
| Item durability in the crash window | this design's `hs_zone_effects` vs zone-state's ground items and item ledger | **zone-state.md** owns `hs_zone_effects` (kinds 1-7, its 10.1, built in S5-12) and `hs_ground_items`; there is no separate ledger table. This design states three requirements on `hs_zone_effects` (8.3) |
| Fencing key | this design's per-character lease vs zone-state's per-zone ownership epoch | **both, with separate roles** (6.4): the lease says which process may write a *character*; the zone epoch says which process may write a *zone's* items (corpses, ground items). The lease is still needed because the zone epoch does not stop one character being loaded in two different zones. Both checks run in the same pre-commit hook |
| Save sequence | lease `unit_seq` / `save_seq` vs `hs_character_save_seq` | **the lease** (5.2): `unit_seq` and `save_seq` on `hs_character_online`, bumped by the fence update at commit (6.4). There is no `hs_character_save_seq` table (step5-plan.md) |
| Players on a planned move | 8.1 here said items always come from the DB | **zone-state.md 7.5**: the frozen source carries the whole in-memory player when the save sequences match. 8.1 here covers only crash takeover |
| Dropped items | kind 3 here re-created objects | **zone-state.md**: dropped items are rows in `hs_ground_items` |
| ServerOP numbers | 0x47C0 was in both designs | this design moves to 0x47C8 |
| World handover | `world.handover` and an op of its own here | the op `world.handover` (hs-control → world on the `HsControl` link, with a reply; world → hosts on `HsCluster`, zoning held up to 10 s), no ServerOP; this design handles it in world and on hosts (W5-3); hot-patch-ops.md D5-5 runs it (`hsctl world handover`, `POST world/handover`) |
| A standby's listeners | "opens no listener" here vs "refuses servertalk peers" there | **no listener** (3.1). A refused TCP connect moves a host to its next address as fast as a refusal message does, and a standby that binds nothing can't block the leader's ports. hot-patch-ops.md's text changes to match |
| A hung (stopped) leader | wait for the 10 s session timeout here vs `KILL CONNECTION` from the standby there | **both** (3.4): the standby kills the leader's connections after `kill_after_ms`, and the session timeout is the backstop |
| Login address list | client change C-W1 here vs "not needed with a floating IP" there (hot-patch-ops.md question 11) | **one owner question** (17, question 2) with both views |

---

## 3. World leader lock

### 3.1 What runs

Two world processes run with the same configuration (except `holder_id`), on two machines when there are two, or in
the one control container on one machine (11.2). Each starts as a **standby**. A standby connects to the DB, then tries
to take the leader lock once a second. It runs nothing that touches shared state and binds no port.

The process that takes the lock becomes the **leader** and runs the normal world boot.

### 3.2 Boot order

Today's order (1.1) is changed so nothing shared is touched before the lock is taken:

| # | Step | Before or after the lock |
|---|---|---|
| 1 | Load config, logging to file only | before |
| 2 | Start the **watchdog thread**. It opens the **lock connection** (its own `Database`, as hs-control does at `hs-control/main.cpp:680-688`) with connect, read and write timeouts (`MYSQL_OPT_*_TIMEOUT`, 3 s read and write, 3 s connect; 1 s before wave 14, see section 13), `MYSQL_INIT_COMMAND = "SET SESSION wait_timeout = 10"`, and DBcore's retry-once **off** (a new `DBcore` option) | before |
| 3 | Watchdog loop: `SELECT GET_LOCK('hs_world_leader', 0), CONNECTION_ID()` every `try_ms`. Write the `hs_holders` row (`role = 2` standby) and heartbeat it | before |
| 4 | Lock taken: `world_epoch = hs_counters.world_epoch + 1` (3.5); `hs_holders.role = 1`, with `lock_conn_id` and, once the main connection is open, `main_conn_id` | after |
| 5 | Bind the servertalk TCP port and UDP 9000. If the TCP bind fails, retry every 500 ms for up to `bind_retry_s` (30 s), then fence (exit 75). Today's `IsPortInUse` → `return 1` (`world/main.cpp:284-287`) goes | after |
| 6 | `WithdrawBootVersion`, migrations, `DatabaseLoadRoutines`, with the clears replaced by section 4.3 | after |
| 7 | Accept connections: servertalk, client UDP, login servers, `WorldControlLink` | after |

Moving steps 5 to 7 after the lock is the fix for the "harmful" rows of the table in 1.1. A standby uses one DB
connection and some memory, and does nothing else.

Binding before the boot work (step 5 before 6) means a world that cannot get its ports leaves without having touched
anything. Retrying the bind instead of exiting covers the seconds a killed leader's socket takes to go away.

### 3.3 Keeping and losing the lock: the watchdog and the write gate

Every part of the fence is driven by one value, `last_ok`: the monotonic clock (`CLOCK_MONOTONIC`) at the moment the
watchdog **sent** its last ping that then succeeded. It is an atomic, written only by the watchdog.

**The ping.** Every `ping_ms` (1 s), the watchdog checks ownership on the lock connection before and after writing on a separate heartbeat connection:

```sql
SELECT IS_USED_LOCK('hs_world_leader') = CONNECTION_ID();
UPDATE hs_holders SET heartbeat_at = NOW(3) WHERE holder_id = ? AND epoch = ?;
```

Once the holder row exists, both ownership checks must succeed and the update must match one row.
Allow one extra database connection per world process, including standbys. Both sessions use the same bounded
timeouts and disable automatic retry. A slow heartbeat commit can drop the writer without dropping the named lock.
A failed write earns no deadline extension. A successful ping uses its original send time.

When the deadline expires, the log and fence marker include the pinger's latest stage.
This is a snapshot taken by the detecting thread. A write still in progress, a failed
write, a lock check and a gap between pings point to different places to investigate.
Compare the timestamp with database and host I/O logs before attributing a cause.

**Three checks, all against the same deadline `last_ok + fence_ms`** (5 s):

| Check | Where | Catches |
|---|---|---|
| The watchdog compares `now` with the deadline every 100 ms, on its own, without waiting for any query to return | watchdog thread | a ping that hangs (the DB is slow or gone), and a main thread stuck in a query on a connection without a timeout |
| The main loop checks the deadline at the top of every iteration, before any processing | `world/main.cpp` main loop | a process resumed after a freeze (SIGSTOP, swap storm): the first thing it does is notice the time |
| The **write gate**: in world, `DBcore::QueryDatabase` checks the deadline before **every** statement on **every** connection, including the reconnect-and-retry path (`common/dbcore.cpp:98-129`) | `DBcore`, a world-only hook | a resumed process that is in the middle of an iteration: it can't send another statement, so the `SaveTime`, player event logs, group and guild writes after a freeze (`world/main.cpp:594-622`) never reach the DB |

Any check that fails, and any ping that returns "not 1", means **fence**: write `run/<name>.fenced` (2.5), log one
line, `_exit(75)`. There is no orderly shutdown, because an orderly shutdown writes to the DB.

**The fence is off by default.** With `world.leader.fence` false (`hailstorm.json`, W5-1b's default) every check
still runs, but a failed one logs "would fence" with the reason and the process runs on. Under Spire's launcher an
exit 75 would be an ordinary crash, so the fence is switched on by D5-4b, together with the move to hs-node, which
restarts a 75 without counting it. Live tests of the fence set it true for the test.

The fence does not depend on the ping ever returning, on the read timeout, or on the retry inside the client
library: the watchdog fences on elapsed time alone.

hs-control's `InstanceLock::Check` took the lock again when it found it free (`hs-control/instance_lock.cpp:
64-82`, before W5-1a). **World must not do that.** A free lock on world's connection means the session was lost, so another world
may have led in between. The helper moves to `common/hs_named_lock.{h,cpp}` with a `retake_when_free` flag: true for
hs-control, false for world. (Built in W5-1a: `hs::db::NamedLock`; a free lock with the flag off is `LockResult::Lost`
when this lock had taken it, and is never taken again; a free lock it never took, or released, is `LockResult::Free`
(a standby's answer: try `Take`, never fence); hs-control uses it with the flag on.)

World's main `database` connection also gets read and write timeouts (10 s) so a hung DB shows up as a failed query
rather than a thread blocked forever. The fence never relies on them.

### 3.4 Why a new leader never overlaps the old one

The standby takes over in one of two ways:

1. **The lock is free.** The DB frees a `GET_LOCK` when its session ends: at once when the leader's process dies
   (the kernel closes its socket), or after `wait_timeout` (10 s) of idleness on the lock connection.
2. **The leader's heartbeat is stale.** A standby that sees `NOW(3) - heartbeat_at > kill_after_ms` (8 s, by the DB
   clock) for the leader's row runs `KILL CONNECTION` on the leader's `lock_conn_id` and `main_conn_id` (MariaDB lets a
   user kill its own user's connections), then takes the lock. This is hot-patch-ops.md 8.2 item 3, with the margin
   set against `fence_ms`.

In both cases the old leader is already fenced:

- Its heartbeat row is written by the same ping that sets `last_ok`, and `heartbeat_at` is the DB time at which that
  ping ran, which is after the ping was sent. So when the DB clock says the heartbeat is 8 s old, at least 8 s have
  passed on the leader's monotonic clock since `last_ok` (clock rate differences over seconds are negligible). Its
  gate closed at 5 s. A 3 s margin is left for scheduling.
- The session timeout is 10 s of idleness after the last query, which is no earlier than `last_ok`.
- A statement whose bytes left the old leader before it froze is processed by the DB at once, long before either
  takeover path can fire.

Each new leader also gets a world epoch (3.5), so a zone host can refuse an old leader that reaches it.

### 3.5 World epoch

Right after taking the lock, the leader runs:

```sql
UPDATE hs_counters SET value = LAST_INSERT_ID(value + 1) WHERE name = 'world_epoch';
SELECT LAST_INSERT_ID();
```

The world epoch goes in the `world.hello` it sends every zone host on connect (3.6). A zone host keeps the highest
epoch it has seen and **reads `hs_counters.world_epoch` at its own start**, so a restarted host does not accept a
lower-epoch world either. If a world with a lower epoch connects, the host closes that connection and logs it.

### 3.6 Ops

| `op` | Direction | Fields | Meaning |
|---|---|---|---|
| `world.hello` | world → host, first thing on connect | `world_epoch`, `holder_id`, `build`, `warm`, `zone_server_id` (W5-3), `resume_metrics` (C5-8: world takes the zones' `resume.metrics`; absent from an older world, which a zone then sends none) | a host with a higher epoch on record closes the link |
| `world.handover` | world → host (and hs-control → world on `HsControl`, with a reply) | `world_epoch`, `holder_id`, `hold_ms` | the host holds world-bound messages until the next accepted `world.hello` (W5-3) |

The planned handover (world hot patch) is hot-patch-ops.md 8.2. This design supplies to it: the standby binds
nothing until it holds the lock, the old leader releases the lock with `RELEASE_LOCK` and exits 0 after it has sent
`world.handover` to every host on `HsCluster`, and the new leader boots warm (section 4).

---

## 4. World restarts without wiping state (warm takeover)

### 4.1 Warm is the default

This section is behind `cluster.warm_boot` (`hailstorm.json`, default false, W5-4b). While it is false every world
boot is cold and clears what today's world clears. With it true, a new leader boots **warm** unless one of these
holds:

- it was started with `--cold-start` (`hsctl cluster cold-start`, which stops every zone host first), or
- `hs_character_online` is empty **and** no zone host row in `hs_holders` has a heartbeat in the last 5 minutes.

Liveness of individual leases is not used for this decision. After a DB outage longer than about 13 s every
heartbeat is older than `holder_dead_s` by the DB clock, though every host is still running; deciding cold from that
would wipe a live cluster.

A warm boot whose zones turn out to be gone costs nothing: the precise clears (4.3) run after the grace period and
then clear what the dead holders left.

### 4.2 The online set

The clears and housekeeping use one definition. A character is **online** when any of these holds:

1. it has an `hs_character_online` row in state `held` whose holder is live (5.3);
2. it has a row in state `transit` whose `transit_until` is in the future (5.2: it is zoning);
3. a zone reported it in `zone.resync` (4.4) since this world became leader.

Liveness (1) is judged only after the **grace period**: `holder_dead_s` (15 s) after the leader's first successful
DB contact, so every host whose DB connection was down has had time to heartbeat again.

### 4.3 The clears, made precise

Each wipe from 1.1 becomes "clear only what belongs to characters who are not online". They run **once**, at the end
of the resync wait (4.4 step 4) and not earlier than the grace period, in one transaction, never at boot.

| Today | Replacement (one statement each, in one transaction) |
|---|---|
| `ClearGroup()` (`group_id`, `group_leaders`) | delete every `group_id` row of a group none of whose player members (`character_id > 0`) is online; then `group_leaders` rows whose `gid` has no `group_id` rows |
| `ClearRaid()`, `ClearRaidDetails()`, `ClearRaidLeader()` | the same for `raid_members` by `raidid` (members with `charid > 0`), then `raid_details` and the raid leader rows with no members left |
| `ClearGuildOnlineStatus()` | `UPDATE guild_members SET online = 0 WHERE online = 1 AND char_id NOT IN (online)` |
| `ClearTraderDetails()`, `ClearBuyerDetails()` | delete `trader` and `buyer` rows whose `char_id` is not online |
| `ClearMerchantTemp()` (rule) | cold start only |
| `ClearInvSnapshots`, stale corpses, expired instances, DZ and task purges | unchanged (time-based, harmless); these may run at boot |

On a cold start every character is offline, which is exactly today's behaviour.

**The bazaar on link loss.** `ZSList::Remove` → `CheckToClearTraderAndBuyerTables` (1.1, last row) changes to: delete
the zone's `trader` and `buyer` rows only for characters that have **no** `hs_character_online` row at all, in any
state, live or not. A planned move or a crash takeover moves the leases (5.5) but never deletes them, so the
listings survive both. Listings of traders who really logged out were already removed by their own logout. Rows of a
dead host's characters are left until housekeeping (5.8) deletes those leases.

### 4.4 Rebuild from the zone hosts

A warm leader then rebuilds what it holds in memory:

1. **Client list.** No change needed: each zone's `UpdateWho(true)` on reconnect already rebuilds it (1.2).
2. **Group ids.** `ZSList::NextGroupIDs` takes its ranges from the DB, so they never repeat:

   ```sql
   UPDATE hs_counters SET value = LAST_INSERT_ID(value + 1000) WHERE name = 'group_id';
   SELECT LAST_INSERT_ID();   -- the range is [result - 1000, result - 1]
   ```

   The row is seeded at creation with `GREATEST(MAX(group_id.group_id), MAX(raid_members.raidid)) + 1`. A zone's
   ranges from an old world stay valid, because the counter only moves up. This change is needed on cold starts
   too and lands first (W5-2).

   **Built (W5-2).** `common/hs_counters.{h,cpp}`; custom migration 17 (`2026_12_13_hs_counters`, numbered at
   the wave 1 merge, after W5-1a's 16) makes the table (`name` varchar(32) primary key, `value` bigint
   unsigned, `updated_at`) with the rows `group_id` (the seed), `world_epoch` 0 and `holder_epoch` 0. Where it differs
   from the text above:
   - The seed reads four tables: `group_id.group_id`, `group_leaders.gid`, `raid_members.raidid` and
     `raid_details.raidid`. It also runs at **every world start**, before the boot clears, as
     `INSERT ... ON DUPLICATE KEY UPDATE value = GREATEST(value, seed)` together with an `INSERT IGNORE` of the two
     epoch rows: a stock world or a hand edit that used ids the counter did not hand out cannot make it repeat one,
     and a missing row comes back. A take that finds no row seeds once and retries.
   - The take is one statement, and wraps like stock world: `value = LAST_INSERT_ID(IF(GREATEST(value, 1) + 1000 >
     2147483647, 1001, GREATEST(value, 1) + 1000))`. Past 2^31 - 1 the range is [1, 1000] again (the one case where
     the value goes down; about 2.1 million ranges away). Stock wrapped at 2^32 but started again at 1 on every world
     boot; this counter never does, and `group_leaders.gid`, `raid_members.raidid` and `raid_details.raidid` are
     signed 32-bit columns, so it wraps before an id stops fitting them. The new value is read as the
     statement's insert id on the same connection, not with a second `SELECT LAST_INSERT_ID()`, so no other
     thread's query can come between. `MySQLRequestResult::LastInsertedID` is 32-bit, which bounds the group
     counter (above) and the epochs (4 billion starts) alike.
   - When the DB gives no range, world sends the zone nothing (`ZoneServer::SendGroupIDs`). The zone asks again
     (`ServerOP_GroupIDReq`) from its once-a-second `WorldServer::Process`, at most every 5 s, while it has no ids
     or is below stock's low-water mark (`hs::counters::GroupIdRetryDue`; the connect counts as the first ask, as
     world sends a range when it adds the zone), and also at once from `NextGroupID` when it runs out. So a range
     that failed at connect is back before the first group needs it; before, a zone that never got a range never
     asked, and the group that found it empty was lost (`EntityList::AddGroup` / `AddRaid` refuse id 0).
   - `hs::counters::NextEpoch(store, "world_epoch" | "holder_epoch")` is there for W5-1b and W5-4a (3.5, 5.1).
   - Tests: `tests/hs_counters_test.h`. Live: `utils/world_ha/smoke/group_ids.sh` (two characters group, world is
     killed, they group again; the second id is at or above the counter read before the kill).
3. **Resync.** Each zone host sends one `zone.resync` per running zone after `world.hello`:

   | Field | |
   |---|---|
   | `zone_id`, `instance_id`, `holder_id`, `holder_epoch` | |
   | `eq_clock` | `{start_eqtime, start_realtime}`, the zone's current clock |
   | `players` | `[{char_id, account_id, lsid, group_id, raid_id, guild_id, trader, buyer, lfp, afk}]` |
   | `groups` | `[{id, leader_char_id, members: [char_id]}]` with members in this zone |
   | `raids` | `[{id, leader_char_id, members: [char_id]}]` with members in this zone |
   | `group_id_range` | `{next, last}` (logged; the DB counter is authoritative) |

   300 players at about 120 bytes each is about 36 KB per zone, well under the 1 MiB limit.
4. **Waiting.** World reads the zones it should hear from out of zone-hosts.md's `hs_zone_placement` (running zones
   whose `primary_host` is a live holder). It waits until each has sent `zone.resync`, or for 10 s, and at least
   until the grace period (4.2) is over. Then it:
   - runs the precise clears (4.3),
   - recomputes dynamic zone member status (`DynamicZone::CacheMemberStatuses`, `world/dynamic_zone.cpp:238`),
   - marks `guild_members.online = 1` for every reported player (only rows that were 0),
   - sends `world.resync_done` to every host.
5. **Clock.** During the wait, world holds its answer to `ServerOP_GetWorldTime` (the zones' `GetTimeSync` on
   connect, 1.2). It adopts the `eq_clock` that most zones reported (they all got it from the old world) and then
   answers. World also saves the time every 60 s instead of every 10 minutes, so a cold start loses at most a minute.
6. **Zones refresh.** On `world.resync_done` each zone re-reads, from the DB, the groups and raids that have members
   outside the zone, and re-sends its LFP entries. Cross-zone messages dropped while world was away (1.2) are not
   replayed. The state they carried is in the DB or comes back with the resync. Tells sent in that gap were already
   answered with "not online".

During the wait world accepts logins. Double logins are stopped by the leases (section 5), not by the client list.

World memory that is **not** rebuilt, accepted as lost on a world failover (1.2 table): pending cross-zone guild
invites (the inviter invites again), the achievement retry queue (recovered at the invitee's next login, per the
zone's own comment), GM zone locks (re-lock), the unflushed player event log batch, tell queues, character select
sessions (players there log in again).

---

## 5. Holders and character online leases

### 5.1 Holders

A **holder** is a process that can own characters: a zone host (in step 5; each zone process until zone hosts land)
or a world.

```sql
CREATE TABLE hs_holders (
  holder_id    VARCHAR(64)      NOT NULL,           -- stable name from config, e.g. 'zonehost-a', 'world-b'
  kind         TINYINT UNSIGNED NOT NULL,           -- 1 world, 2 zone host
  epoch        BIGINT UNSIGNED  NOT NULL,           -- new at each process start, from hs_counters 'holder_epoch'
  role         TINYINT UNSIGNED NOT NULL DEFAULT 0, -- world: 1 leader, 2 standby
  lock_conn_id BIGINT UNSIGNED  NOT NULL DEFAULT 0, -- world leader: for KILL CONNECTION (3.4)
  main_conn_id BIGINT UNSIGNED  NOT NULL DEFAULT 0,
  machine      VARCHAR(64)      NOT NULL,
  pid          INT UNSIGNED     NOT NULL,
  proc_start   BIGINT UNSIGNED  NOT NULL DEFAULT 0, -- field 22 of /proc/self/stat, so a pid is never mistaken (11.2)
  build        VARCHAR(64)      NOT NULL,
  started_at   DATETIME(3)      NOT NULL,
  heartbeat_at DATETIME(3)      NOT NULL,
  PRIMARY KEY (holder_id)
);
```

- **At start:** the process takes a new epoch and writes its row
  (`INSERT ... ON DUPLICATE KEY UPDATE epoch = VALUES(epoch), ...`). Any lease naming the old epoch is now dead.
- **Heartbeat:** every `holder_heartbeat_ms` (2 s), on the host's control thread with its own connection, not a zone
  thread:

  ```sql
  UPDATE hs_holders SET heartbeat_at = NOW(3) WHERE holder_id = ? AND epoch = ?
  ```

  0 rows means another process with this `holder_id` has started, so this one writes its fenced marker and exits 76.
- **One clock:** every time comparison uses the DB server's `NOW(3)`, never a machine clock.

If the zone host design's `hs_zone_hosts` table takes these columns, the two merge. This design needs only
`holder_id`, `epoch`, `heartbeat_at` and the two connection ids.

### 5.2 The lease

```sql
CREATE TABLE hs_character_online (
  character_id  INT UNSIGNED     NOT NULL,
  account_id    INT UNSIGNED     NOT NULL,
  state         TINYINT UNSIGNED NOT NULL,           -- 1 held, 2 transit (zoning)
  holder_id     VARCHAR(64)      NOT NULL,
  holder_epoch  BIGINT UNSIGNED  NOT NULL,
  lease_token   BIGINT UNSIGNED  NOT NULL,           -- random, new at every acquire; kept on the Client
  zone_id       INT UNSIGNED     NOT NULL,           -- held: where it is; transit: where it is going
  instance_id   INT UNSIGNED     NOT NULL,
  session_id    BIGINT UNSIGNED  NOT NULL,           -- random per world login, kept across zoning; the resume token's session
  unit_seq      BIGINT UNSIGNED  NOT NULL DEFAULT 0, -- +1 by every committed unit with this character (6.4)
  save_seq      BIGINT UNSIGNED  NOT NULL DEFAULT 0, -- +1 by every committed full Save (6.4); zone-state.md 7.5, 9.4
  transit_until DATETIME(3)      NULL,
  acquired_at   DATETIME(3)      NOT NULL,
  updated_at    DATETIME(3)      NOT NULL,
  PRIMARY KEY (character_id),
  KEY by_holder (holder_id, holder_epoch),
  KEY by_zone (zone_id, instance_id),
  KEY by_account (account_id)
);
```

- **held:** exactly one process has the character loaded. Only the holder with this `lease_token` may write for it.
- **transit:** the character left a zone by zoning (`bZoning`, `zone/client_process.cpp:719`) and has not arrived.
  The row keeps it in the online set (4.2) so a world takeover during the zone change doesn't delete its group. It
  does **not** block an acquire. It expires after `transit_s` (60 s).
- **no row:** at character select or logged out.

Every write that names a lease (release, fence, move) includes `lease_token`. A token is a random 64-bit number made
by the acquiring process; it is the only thing that tells two sessions of one character on one holder apart.

### 5.3 Live

A `held` lease is **live** when its holder row has the same epoch and a recent heartbeat:

```sql
h.epoch = c.holder_epoch AND h.heartbeat_at > NOW(3) - INTERVAL 15 SECOND   -- holder_dead_s
```

For acquire, a lease whose holder is dead counts as no lease. For world's clears, see the grace period in 4.2.

### 5.4 Acquire at zone-in

The acquire is **not** done inside the zone-entry packet's unit, and it never blocks the zone thread.

1. `Handle_Connect_OP_ZoneEntry` (`zone/client_packet.cpp:1374`) is split after the auth check (`:1390`) and the
   ghost check (`:1401-1413`). The first half sets the new client state `CLIENT_LEASE_PENDING`, makes a new
   `lease_token`, and posts an acquire request to the host's **lease worker** (one thread per host with its own DB
   connection; not a unit). The handler returns. Packets from a pending client other than keepalives are dropped,
   as for a client before load today.
2. The lease worker runs one short transaction and commits it for real:

   ```sql
   START TRANSACTION;
   SELECT c.state, c.holder_id, c.holder_epoch, c.lease_token, c.zone_id, c.instance_id,
          (h.epoch = c.holder_epoch AND h.heartbeat_at > NOW(3) - INTERVAL 15 SECOND) AS live
     FROM hs_character_online c LEFT JOIN hs_holders h ON h.holder_id = c.holder_id
    WHERE c.character_id = ? FOR UPDATE;
   -- no row, state = transit, or live = 0        : write (held, me, my epoch, new token, this zone), COMMIT → granted
   -- live = 1, token = the token handed over by the ghost step below : the same, COMMIT → granted
   -- live = 1, otherwise                          : ROLLBACK → busy
   ```

3. The zone thread's tick picks up the result. **granted:** run the second half of the handler (the load,
   `:1418-1491`), then apply any world intent (5.6). **busy:** post again after 100 ms, until `zone_in_wait_ms` (5 s)
   has passed, then refuse entry with "This character is still logged in elsewhere. Try again in a few seconds." No
   unit is opened for a pending client, so a busy answer never poisons or kicks it.

**The ghost case** (a client of the same name already in this zone process). Today's `client->Save()` and
`client->Disconnect()` stay, with two changes: the old client's save runs in an explicit unit of its own that commits
before the acquire is posted, and the old client is then marked **retired** (its `Save` is a no-op and the unit layer
refuses its writes, as for a poisoned client, 6.5). Its lease token is handed to the acquire as the one it may
replace. When the old `Client` is destroyed later, its release (5.5) names the old token, matches no row, and does
nothing. The new session's lease survives.

**Waiting for another holder.** World has already sent `ServerOP_DropClient` for this account to every other zone
(1.2). The old holder handles it by kicking and saving (`zone/worldserver.cpp:707-722`), and that frees the row
(5.5). If the old holder can't be reached (for example a host that lost its world link while world was failing
over), the row stays held for up to `holder_dead_s`, and the player gets the refusal and tries again.

The load happens only **after** the acquire. That fixes today's race for free: the target zone can no longer load a
character before the previous zone's final save has landed.

### 5.5 Release, reconcile and move

- **Logout.** `~Client`'s final `Save(2)` (`zone/client.cpp:795`) runs in its own unit (6.2) whose last statement is
  `DELETE FROM hs_character_online WHERE character_id = ? AND holder_id = ? AND holder_epoch = ? AND lease_token = ?`.
  The save and the release commit together.
- **Zoning out.** The same unit, but the last statement turns the row into `transit` (`state = 2`,
  `zone_id`/`instance_id` = the target, `transit_until = NOW(3) + INTERVAL 60 SECOND`), with the same `WHERE`.
- **Kicked while poisoned** (6.5): the release runs in a statement of its own on the lease worker, with no other
  writes.
- **Reconcile.** A release can fail (the DB is down, a lock timeout, a crash in `~Client`). The client is then gone,
  a later `ServerOP_DropClient` finds nothing to kick (`zone/worldserver.cpp:707-722` acts only when
  `GetClientByLSID` finds a client), and nothing else would free the row while the holder lives. So the lease worker
  reconciles every `lease_reconcile_ms` (10 s), and at once when a `DropClient` names an lsid the zone does not have:

  ```sql
  DELETE FROM hs_character_online
   WHERE holder_id = ? AND holder_epoch = ? AND state = 1
     AND acquired_at < NOW(3) - INTERVAL 5 SECOND
     AND (character_id, lease_token) NOT IN ( (?, ?), ... )   -- every loaded and pending client of this host
  ```

  and `DELETE ... WHERE state = 2 AND transit_until < NOW(3)` for expired transit rows.
- **Planned move and crash takeover.** The target host moves the leases in bulk, after the zone host protocol has
  paused or fenced the source:

  ```sql
  UPDATE hs_character_online SET holder_id = ?, holder_epoch = ?, updated_at = NOW(3)
   WHERE zone_id = ? AND instance_id = ? AND state = 1 AND holder_id = ? AND holder_epoch = ?;
  SELECT character_id, lease_token FROM hs_character_online
   WHERE zone_id = ? AND instance_id = ? AND state = 1 AND holder_id = ? AND holder_epoch = ?;   -- the new holder
  ```

  in one transaction. The token does not change, because the restored `Client` keeps it. This is the one call the
  zone host design makes into this one: `hs::cluster::MoveLeases(zone, from, to)` returns the
  `(character_id, lease_token)` pairs now held. **The target drops every restored client that is not in that set**
  ("Please log in again"), without saving. That happens when, for example, hs-control restarted the crashed host
  before the takeover (its new epoch made the old leases dead) and the player logged in elsewhere meanwhile.

### 5.6 World's own writes for a character

World writes character data at character select and at `EnterWorld`. While the old session's lease is live, these
writes would race with that session's final `Save`, which rewrites the whole `character_data` row (1.4).

| Write | Where | Change |
|---|---|---|
| Delete a character | `Client::HandleDeleteCharacterPacket`, `world/client.cpp:1088` | in a transaction with `SELECT ... FOR UPDATE` on the lease row; refused while a `held` lease is live |
| `MoveCharacterToBind` ("go home") | `world/client.cpp:931` | not written by world. Sent as an **intent** in the zone auth (`ServerOP_ZoneIncomingClient`) and applied by the zone right after the acquire, before the load, in the same transaction as the acquire |
| `MoveCharacterToZone` (tutorial, invalid zone → arena) | `world/client.cpp:958`, `:971` | the same: an intent |
| `MoveCharacterToInstanceSafeReturn` | `world/client.cpp:980`, `:1489` | the same: an intent |
| `GroupIdRepository::DeleteWhere` for this character, `SetLoginFlags` | `world/client.cpp:986-994` | the same: done by the zone after the acquire |
| `SetMailKey` | `world/client.cpp:1035` | kept in world (UCS needs it before the zone loads), but the zone's `Client::Save` stops writing `mailkey` (`zone/zonedb.cpp:1176`); the column is written only by world. Today an old session's final save can overwrite the new key and break chat login |
| `UpdateLiveChar` | `world/client.cpp:1546` | account table only; unchanged |

There is no rename handler in `world/client.cpp` today (searched for `rename`). Title set grants and revocations
in hs-control follow the delete rule; the other character and inventory edits (management step 6) will too.

### 5.7 Account-level checks

A second character of the same account is dropped by `ServerOP_DropClient` today unless both are in the same zone
process (1.2). In one zone process both run on one zone thread, and each shared bank write is in that thread's units,
so they are serialized. Nothing more is needed.

### 5.8 Housekeeping

Every minute world deletes `held` leases whose holder has been dead for more than 5 minutes and `transit` leases past
`transit_until`. In the same transaction it sets `guild_members.online = 0` and removes `trader` and `buyer` rows for
those characters. That fixes today's "online forever after a zone crash" leftover without waiting for a world boot.

### 5.9 Built (W5-4a)

`common/hs_lease.{h,cpp}` (decision, SQL, `DbStore`, `MemoryStore`), `zone/zone_leases.{h,cpp}` (the lease worker),
the zone-in split in `zone/client_packet.cpp`, release and transit in `~Client`, custom migration 18
(`2026_12_13_hs_character_online`, numbered at the wave 2 merge), rule `Hailstorm:LeaseMode` (new category
`Hailstone Server`), `hailstorm.json` `cluster.holder_heartbeat_ms`, `holder_dead_s`, `zone_in_wait_ms`,
`lease_reconcile_ms`, `transit_s` (`EQEmuConfig::ClusterLease`). Tests: `tests/character_lease_test.h`. Live:
`utils/world_ha/smoke/leases.sh` (parts `session`, `second`, `paused`, `dbpause`). Where it differs from 5.1-5.5:

- **The holder is the zone process** until zone hosts exist: holder id `zone-<machine>-<pid>-<8 random hex>`, so a
  restarted zone never shares a row (or an epoch) with the process it replaced, and two processes with the same
  hostname and pid (containers in other pid namespaces) never share one either. The row is written when the worker
  starts (at boot with the mode on, else at the first tick after it is turned on), deleted at a clean exit, and rows
  of zone processes dead for a day that no lease names are pruned at each start. The worker connects in the
  background; one that can't (no DB, no epoch, the row write failed) tries again every 30 s, and meanwhile zone-ins
  enter without a lease (one error line per zone per 30 s). Zone hosts (H5-5c, H5-6) give it the host's configured
  name.
- **One worker per holder, shared by its zones** (process-wide, under its own lock; `zone/zone_leases.cpp`). Each
  zone has its own side (class Z, `thread_local` from H5-3a): an id the worker routes its answers by, and an
  `hs::lease::ZoneGate` with its waiting clients. **Reconcile runs in rounds** (`hs::lease::ReconcileRounds`): a round
  opens every `lease_reconcile_ms` (or soon after a `DropClient`, at most once a second), every zone of the holder
  answers with its (character, token) list on its next tick, and the merged list is reconciled; a round a zone does
  not answer in 2 s is dropped (nothing deleted). So one zone never deletes another zone's leases in a zone host.
- **The heartbeat has its own thread and connection** (2 s read and write timeouts), so a queue of contended
  acquires (each waits at most 2 s on a row lock: `innodb_lock_wait_timeout` 2) never delays it past `holder_dead_s`.
  The lease connection fails a query that gets no answer in 5 s. A heartbeat that finds the row **missing** inserts it
  again with the same epoch (a plain `INSERT`: a row another process wrote meanwhile is never overwritten, and that
  beat counts as superseded); one that finds **another epoch** writes `run/<holder>.fenced` and exits 76 only with
  `LeaseMode` 2, and logs "would fence" below that.
- **`CLIENT_LEASE_PENDING`** is `Client::LeasePending()` (a flag beside `client_state`, which stays
  `CLIENT_CONNECTING`), so no switch on `CLIENT_CONN_STATUS` changes. Packets other than acks are dropped while it is
  set. An answer loads only a client that is still connecting and waiting on that token, in a zone that is still
  loaded (`Zone::Shutdown` clears the zone's waiting list). The client's `lsaccountid` comes from the zone auth, so a
  `DropClient` for a second login finds and drops a client still waiting for its lease.
- **The deadline holds while an acquire is in flight** (a hung connection): mode 2 refuses 1 s after
  `zone_in_wait_ms` and posts a release of that token behind the acquire (a late write is undone); mode 1 lets the
  player in 2 s after it, keeping the token (a late write is the session's own lease, released at logout).
- **No units yet** (W5-5b): the logout and zoning statements run on the lease worker right after `~Client`'s final
  `Save(2)` returns, not in the same unit; the ghost's save is the plain `Save()` it was. The worker runs statements in
  the order they were posted, so a client's release always follows its acquire. A retired ghost posts no release
  (equivalent to the "release that matches nothing" above), and with `LeaseMode` 2 its later `Save` is a no-op.
- **Shadow (`LeaseMode` 1)** waits like 2, then takes a still-busy lease anyway with a "would be refused" line; if the
  DB never answered it lets the player in without a lease. With no lease worker at all (no DB connection or no epoch),
  both modes let players in without leases and log it: the gate fails open, never locking every player out.
- **The refusal** (owner answer 4.23) sends "This character is still logged in elsewhere. Try again in a few
  seconds." and closes the connection; the client is still at the loading screen, so a stock RoF2 client shows a lost
  connection rather than the line. The refusal lasts at most `holder_dead_s` (15 s). **Open, for the owner:** showing
  the line needs the refusal to go through world (back to character select with the message), which is world's side
  of leases; proposed for W5-4b (its `EnterWorld` check can refuse at character select before the zone-in).
- **Reconcile on `ServerOP_DropClient`** for a login the process does not have runs at most once a second: world sends
  that drop to every zone process at every login.
- **The acquire's liveness read** is a scalar subquery on `hs_holders`, so the locking read locks the lease row only
  and never waits on (or blocks) a heartbeat.
- **Not here:** `MoveLeases` is built and tested (`hs::lease::Store::MoveLeases`) but has no caller until zone-state's
  planned move and takeover (S5-17, S5-20); world's side (5.6-5.8: intents, delete check, housekeeping, `mailkey`) is
  W5-4b's.

### 5.10 Built (W5-4b)

Status: built and unit-tested on branch `phase2/s5-w5-4b` (wave 6); the live runs below are written, not run yet.

`common/hs_world_warm.{h,cpp}` (the boot decision, `ClearsSchedule`, `DbWatch`, the clears', bazaar and housekeeping
SQL, the enter-world and delete decisions, intents), `world/world_warm.{h,cpp}` (boot, grace, clears, housekeeping),
`world/world_boot.cpp` (the stock clears only on a cold boot), `world/client.cpp` (the `EnterWorld` hold, intents,
delete check), `zone/worldserver.cpp` and `zone/client_packet.cpp` (intents applied after the lease),
`hs-control/cold_start.{h,cpp}` and `api/cluster.cpp` (`POST cluster/cold-start`), `hsctl cluster cold-start --yes
[--no-restart]`, `hailstorm.json` `cluster.warm_boot` (default false). Tests: `tests/world_clears_test.h`
(`WorldClearsTest`, and `WorldClearsLiveTest` in a test schema: `utils/world_ha/smoke/w5_4b_db.sh`). Live:
`utils/world_ha/smoke/w5_4b_warm.sh` (parts `warm` (a), `dbpause` (b), `refuse` and `rof2refuse` (the refused second
login, with playprobe and with a stock RoF2 client), `delete` (d), `gohome` (e), `flagoff`; (c) is S5-20's). Where it
differs from 4.1-4.3 and 5.4-5.8:

- **The refused second login** (owner answer 2026-12-14) is refused at character select: world holds the
  `OP_EnterWorld` of a character whose lease is live, drops the old session (`DropClient`), looks again every 250 ms,
  and refuses at `zone_in_wait_ms` (5 s) with `LeaseMode` 2 (mode 1 logs and lets it in). A stock RoF2 client shows
  only fixed strings at character select, so no packet carries the sentence: world sends `OP_ZoneUnavail` (the
  client's own "zone unavailable" popup; the player stays at character select) and logs "refused at character
  select: This character is still logged in elsewhere. Try again in a few seconds.". No client change. Zoning
  (`is_player_zoning`) is not held: the zone's acquire covers it. **This substitutes the client's generic popup for
  the sentence the owner asked for: it needs the owner's sign-off before merge** (or a stock packet that shows text
  at character select, or a Hailstone-native message, which is a client change). **Settled 2026-12-14:** the owner
  chose the Hailstone-native message (5.11, slice W5-4n); stock RoF2 keeps the popup.
- **Intents** go to the zone as a new HsCluster op `client.intent` (world→zone, sent just before
  `ServerOP_ZoneIncClient`) rather than as fields of `ServerZoneIncomingClient_Struct` (no struct grows). Kinds: `bind`
  (go home, slot 4), `zone` (tutorial; a zone that is gone: arena), `place` (instance safe return), `login` (out of any
  group, login flags). The zone keeps them by character for that login's session (10 minutes at most) and runs them
  as one unit right after the lease, before the load. They are used only with `LeaseMode` 2; with 0 or 1 (shadow)
  world writes as before. A zone lists the optional ops its build takes in its `zone.resync` (`"takes":
  ["client.intent"]`); world sends the op only to a zone server whose last resync listed it, and otherwise (a zone
  built before W5-4b during a rolling patch, or one that has not resynced yet) runs the same statements itself just
  before `ServerOP_ZoneIncClient`, as stock did. The safe-return write inside world's `EnterWorld()` (a dead
  instance found there) stays a direct write. "Go home" now also sets `zone_instance` from the bind row.
- **The mail key:** `SetMailKey` writes the `mailkey` column only (it read and wrote back the whole row), and the
  zone's `SaveCharacterData` uses `CharacterDataRepository::SaveKeepingMailKey` (an `INSERT ... ON DUPLICATE KEY
  UPDATE` of every column but `id` and `mailkey`), so an old session's last save no longer puts back the old key.
- **The cold-start request** is the `hs_counters` row `cold_start` (1 while pending, taken by the next leader within
  10 minutes; an older one is dropped with a log line). No migration. `POST cluster/cold-start` (`cluster.manage`,
  body `{"yes": true, "restart": true, "force": false}`) writes it and then, unless `restart` is false, stops the
  running zone processes, restarts the world processes and starts the zones again through hs-node; `world
  --cold-start` does the same for one boot. World restarts only when every zone is known stopped: a node that is not
  connected (or not compatible) and whose last known processes include a zone (or that never reported any) refuses
  the request before anything is written (409 `unreachable`), and a failed zone stop aborts (the request is withdrawn,
  the zones that stopped start again, world is not touched). `force` (`hsctl ... --force`) skips both checks.
- **The empty-cluster test** is "no lease row and no zone holder heartbeat in 300 s" (a read that fails counts as not
  empty); single leases' liveness is not looked at, since after a DB outage every heartbeat looks old. A warm boot
  with lease rows but no zone holder heartbeat in 300 s (a full outage leaves its lease rows) still clears the temp
  merchant lists (`World:ClearTempMerchantlist`): no running zone holds them.
- **LeaseMode 0** makes every boot cold (logged as a warning when `cluster.warm_boot` is true), and the bazaar
  link-loss rule and housekeeping's clean-up (guild flag, bazaar rows) do not run: "no lease" would mean "offline" for
  players who are in game. The precise clears' online set and housekeeping's clean-up also keep every character
  world's own client list shows in a zone or zoning, lease or not (mode 1 lets a character in without one).
- **Grace:** the clears run once, when the W5-3 resync wait is over and `holder_dead_s` after this world's first pass
  (so stale leases inside the grace count as online); a failed run is retried every 5 s. `World:ClearTempMerchantlist`
  runs on a cold boot only (and on the warm boot after a full outage, above). Stock clears (groups, raids, guild online, trader/buyer) run unchanged on a cold boot.
- **The bazaar link-loss rule** applies only with `cluster.warm_boot` true and `LeaseMode` 1 or 2 (it lives in
  `ZoneServer::CheckToClearTraderAndBuyerTables`, called when the zone's link goes, not in `ZSList::Remove`); with
  the flag false the stock clear of the whole zone runs.
- **Housekeeping** runs every 60 s on the leader whatever the flag. It expires transit rows always, and held leases
  of dead holders (gone, silent 300 s, or restarted with another epoch 300 s ago) only once world's own DB probe
  (`SELECT 1` every 5 s) has succeeded for `holder_dead_s`, so after an outage the hosts heartbeat again before
  anything looks dead. Each delete matches the exact lease (token, state, holder, epoch); the guild flag and bazaar
  rows go only for characters with no lease left.
- **The delete check** is world's: a plain read of the lease; live with mode 2 (or an unreadable lease) refuses, mode
  1 logs "would refuse". The delete itself is stock's, outside any transaction (a failed statement does not undo the
  rest). Holding the lease row locked over it would not close more: world routes logins on the same thread, and a
  zone acquiring after the commit would load the deleted character either way. The client sees the stock delete
  failure.
- **The enter-world hold's flag** (the re-run of the held packet skips the check) is cleared on every entry to
  `HandleEnterWorldPacket`, so an early return of the re-run leaves nothing for the next `OP_EnterWorld`.

### 5.11 The refusal's sentence for Hailstone clients (W5-4n)

Owner answer 2026-12-14 (step5-plan.md 4, wave 6 follow-ups): a Hailstone client refused at character select by
5.10's enter-world check is shown the sentence "This character is still logged in elsewhere. Try again in a few
seconds."; a stock RoF2 client keeps the generic `OP_ZoneUnavail` popup.

- A new capability bit 4, `HAILSTONE_CAP_SELECT_MESSAGE`, and a new world-to-client opcode 0x1446,
  `OP_HailstoneSelectMessage` (magic HSSM, format 1: a reason code, flags and UTF-8 text). The layout is in
  hailstone-native.md section 7; the numbers in step5-plan.md section 1.
- In `Client::ProcessLeaseWait`'s refusal, world sends 0x1446 (reason 1, flag `REPLACES_NEXT`, `kRefusalText`)
  **just before** `OP_ZoneUnavail`, and only when bit 4 was negotiated (`GetHailstoneCaps()`: the client advertised
  it, world offered it and hs-control's `release.caps` mask kept it). `OP_ZoneUnavail` is still sent to every
  client, so the player's state (back at character select) is the same either way; the Hailstone client shows the
  sentence in place of the generic popup.
- The log line "refused at character select" gains which way the player was told (`select message sent` or
  `stock popup only`), which the live test reads.
- Client half: W5-4nc (approved client change, branch `zone-resume`).

**Status:** built and unit-tested on branch `phase2/s5-rn` (wave 7): `common/hailstone/select_message.{h,cpp}`
(`Sends`, `Clip`, `Encode`, `Decode`), the numbers in `common/hailstone_protocol.h`, `OP_HailstoneSelectMessage` in
`patch_RoF2.conf` and `emu_oplist.h`, `Client::SendHailstoneSelectMessage` and its call in `ProcessLeaseWait`
(`world/client.cpp`). Tests: `tests/hailstone_select_message_test.h` (`HailstoneSelectMessageTest`). Live:
`utils/world_ha/smoke/w5_4b_warm.sh` parts `refuse` (`SELECT_MESSAGE=1` with a W5-4nc playprobe), `rof2refuse`
("stock popup only") and the new `hsrefuse` (a tester at the Hailstone client). Not live-run yet; the client half
(W5-4nc) is needed for the sentence to show. Where it differs from the paragraph above: nothing; the text is clipped to
480 bytes at a UTF-8 boundary (`Clip`), and `Decode` is in `common` only so the tests pin the client's reading rules.
After review: bit 4 is left out of `caps.held` and ignored by the deploy plan (a character-select-only bit,
hot-patch-ops.md 4.1 rule 6); the negotiation is one shared function (`common/hailstone/caps.h`); the opcode is
appended at the end of `emu_oplist.h` so no `EmuOpcode` number moves (hot-patch-ops.md 4.2.2).

---

## 6. Units: all-or-nothing writes with fencing

### 6.1 The idea

Every DB write a zone thread makes belongs to a **unit**. A unit is one strict transaction that commits at the end
of one action. A trade's accept click, a hand-in with its whole `EVENT_TRADE`, a merchant buy or sell, and a loot click
are each one packet, so each is all or nothing **without changing the game code**. That covers the paths in 1.5 and
the quest rewards given inside them.

### 6.2 Where units open: one per action

| Unit opens around | Participant added at open | Code |
|---|---|---|
| one client packet | that client | `Client::HandlePacket` (zone/client_packet.cpp) |
| one world message | the client it names, if any | `WorldServer::HandleMessage` (zone/worldserver.cpp) |
| one quest timer, signal or other event raised outside a packet | the client it runs for, if any | the event bus dispatch (`zone/event_bus.h`) |
| one client's autosave | that client | `Client::Process` autosave |
| one client's `~Client` (final save and release, 5.5) | that client | `zone/client.cpp:795` |
| one client's `OnDisconnect` | that client | `zone/client_process.cpp:697` |
| one bot's or merc's save | the owner's character | `Bot::Save` (`zone/bot.cpp:1400`), `Merc::Save` (`zone/merc.cpp:4281`) |
| everything else a tick writes with no character in it (spawn timers, NPC state, zone data buckets) | none | one catch-all unit per tick |

One action's failure therefore rolls back that action only. A tick with five autosaves runs five units; a fence
failure for one character leaves the other four committed. **The catch-all unit never poisons anyone**: if it fails,
it is logged and rolled back. A character write that reaches the catch-all (a `Touch`, 6.3, with no unit of its own
open) is a bug: it is logged with its call site, and in mode 3 the catch-all rolls back.

### 6.3 Mechanics (in DBcore)

- **Lazy begin.** A unit is a flag on the connection. The first write statement (first keyword `INSERT`, `UPDATE`,
  `DELETE`, `REPLACE` or `CALL`, after leading comments and whitespace) issues `TransactionBeginStrict` first. Reads
  before that run as today. An action that writes nothing costs nothing.
- **Nesting, strict and non-strict.** Inside a unit:

  | Call | Becomes |
  |---|---|
  | `TransactionBeginStrict`, `TransactionBegin` | a no-op that succeeds |
  | `TransactionCommitStrict`, `TransactionCommit` | a no-op that returns success |
  | `TransactionRollbackStrict`, `TransactionRollback` | marks the whole unit failed |

  Today a nested strict begin returns an empty result (`common/dbcore.cpp:222-226`) and the non-strict calls fail the
  strict transaction (`:195-210`, 1.5), so player corpse creation and the three fellowship operations would fail
  every unit they run in. This change is needed for both.
- **DDL.** A statement whose first keyword is `CREATE`, `ALTER`, `DROP`, `TRUNCATE`, `RENAME`, `LOCK`, `UNLOCK`,
  `GRANT` or `REVOKE` commits the open transaction in MariaDB. In a unit that has begun, `DBcore` **refuses** it
  (returns failure, logs the call site) and marks the unit failed. In a unit that has not begun (no write yet), it
  runs as today. Engine tables are made at process start (2.2). Add-on migrations run in `on_load`; the add-on host
  runs `on_load` outside any unit. An add-on event handler that runs DDL gets the refusal as an SQL error.
- **Session settings that survive a reconnect.** Zone connections set `innodb_lock_wait_timeout = 2` and world's lock
  connection `wait_timeout = 10` through `MYSQL_INIT_COMMAND` in `DBcore::Open`, so every reconnect (`:98-129`) gets
  them again. A `SET SESSION` after connect would be lost at the first reconnect, and a zone would wait the server
  default of 50 s on a lock, frozen.
- **Participants and `Touch`.** The unit knows the characters it writes for: the one added at open (6.2), the other
  trader (`FinishTrade` adds it), and as a safety net every call of `SharedDatabase::SaveInventory`,
  `DeleteInventorySlot`, `UpdateInventorySlot`, `ZoneDatabase::SaveCharacterCurrency`, `SaveCharacterData`,
  `SavePetInfo`, `Bot::Save`, `Merc::Save` and the corpse writes calls `hs::db::Unit::Touch(character_id)` before it
  writes. `Touch` returns false for a poisoned or retired character (6.5), and the caller then writes nothing.
- **Add-on and quest time.** Add-on calls have a time budget (`Addons:AddonCallBudgetMS`, 50 ms, addons.md:65-66,
  :167). A call stopped by its budget **marks the unit failed**: what it wrote before it was stopped is rolled back.
  Lua and Perl quests have no budget, so a slow quest holds the unit's row locks for as long as it runs. W5-5b
  measures the quest time spent inside units in the 300-bot test.

### 6.4 Fencing at commit

Just before `COMMIT`, the unit runs this for each character participant held by this zone:

```sql
UPDATE hs_character_online SET updated_at = NOW(3)
 WHERE character_id = ? AND state = 1 AND holder_id = ? AND holder_epoch = ? AND lease_token = ?
```

The same update also sets `unit_seq = unit_seq + 1`, and `save_seq = save_seq + 1` when the unit ran a full `Save`. It must
touch exactly one row. The row lock it takes also blocks a concurrent `MoveLeases` until the commit. The zone keeps
the new values on the `Client`, and its copy carries them (zone-state.md 7.5, 9.4).

A participant that this zone does **not** hold (a write for an offline character) instead gets:

```sql
SELECT holder_id FROM hs_character_online WHERE character_id = ? AND state = 1 FOR UPDATE
```

The result must be empty or a dead holder. The lock this read takes also blocks a concurrent acquire until the commit.

A unit that wrote a zone-owned table (`hs_zone_effects`, `hs_ground_items`, `object_contents`, the others in
zone-state.md 9.2) also runs zone-state.md's check of `hs_zone_owner` for
that zone's epoch, in the same hook. The two fences have different jobs:

| Fence | Stops |
|---|---|
| lease (this design) | a process writing for a character it no longer has loaded: a zombie host after takeover, a ghost session, a second login in another zone |
| zone epoch (zone-state.md) | a process writing for a zone it no longer owns: a corpse looted on a zombie, a ground item picked up there |

Any check that fails means **rollback**. Both checks are in the same transaction as the writes, so no timing
assumption is needed.

### 6.5 When a unit fails: poisoning

A failed unit is a lost DB connection, a lock timeout, a deadlock, a refused DDL, a stopped add-on call or a failed
fence. Then:

1. `ROLLBACK`.
2. Each character participant is **poisoned**. Poison is a DB-layer state: a per-host set of character ids, kept by
   the unit layer, until the character's lease is released.
   - `Touch` refuses every later write for a poisoned character, so the save functions write nothing for it.
   - `Client::Save` is a no-op for a poisoned client.
   - A unit opened **for** a poisoned client (its `OnDisconnect`, its `~Client`) does not add it as a participant.
     Writes for **other** characters in that unit go through: the trade partner's `FinishTrade` returns the
     partner's items to the partner and commits. The poisoned client's side of the same call is refused at `Touch`.
     `EVENT_DISCONNECT` may still give items in memory; they are refused at `Touch` and gone with the client.
   - The client is kicked with "Your last action could not be saved. Please log in again." `ServerOP_DropClient`'s
     `Save()` after `Kick()` (`zone/worldserver.cpp:716-719`) is a no-op for it, like every other save.
   - The lease is released by the lease worker in a statement of its own (5.5), and the character leaves the set.
3. One audit row in **`hs_audit_log`** (the logs schema, management.md; databases.md:72) records the unit's label and
   every item id, slot and amount it tried to move. It is written **after** the rollback, on the lease worker's
   connection, outside any unit. That is enough for a GM to restore an item lost from an NPC corpse in memory.

The deadlock or lock timeout is not retried: the game logic that made the writes has already changed memory and
can't be run twice.

Writes that bypass `Touch` (raw SQL naming a character) are not refused for a poisoned character. W5-5d lists them
with a grep of `character_id`/`charid` in zone write statements and adds `Touch` to each that writes player state
(done: 6.12, "The raw-write audit").

### 6.6 Several zone threads in one process

A unit is a transaction on one connection, so each zone thread needs its own connection. zone-hosts.md H5-3c
provides it (step5-plan.md merged this design's former W5-5a into it): `database` and `content_db` become
`thread_local`, so code keeps calling the global `database` (1,351 uses, 1.7) unchanged and each zone thread gets its
own `DBcore`, session, transaction and unit flag. Worker threads (the threading model's DB write queue, the lease
worker) own `Database` objects of their own.

### 6.7 Which schemas a unit covers

A unit is one transaction on one connection. Today all four schemas are on one MariaDB server and every process uses
one connection (databases.md, "Today: four schemas on one server"), so a buy or sell unit covers both the player's
money and item (player schema) and `merchantlist_temp` (runtime schema), and zone-state.md's takeover reads merchant
stock back from `merchantlist_temp`.

**Units assume the player and runtime schemas are reached through one connection.** If the runtime schema moves to
its own MariaDB instance (databases.md, "Later"), that stops holding. Before that move, merchant stock changes must
also be recorded in the player DB (an `hs_zone_effects` row, kind 5, with the stock change in its data), and the
takeover must repair `merchantlist_temp` from it. Section 11.3's relaxed durability for runtime
applies only after that.

### 6.8 Later: the async write queue

The threading model moves DB writes off the zone thread. A unit then becomes one batch on the write queue, and the
zone waits for the batch's ack before the next snapshot (8.2). Until a measurement shows the synchronous commit is
too slow, units commit synchronously. Section 13 has the numbers to measure.

### 6.9 Built (W5-5b)

`common/hs_db_unit.{h,cpp}` (statement kinds, `UnitScope`, `Touch`, `FailCurrentUnit`, `QuestTime`, `OutsideUnit`,
the outcome log and counters), the unit state and nesting in `common/dbcore.{h,cpp}`, `zone/hs_units.h` (`HS_UNIT`),
rule `Hailstorm:UnitMode` (0). Tests: `tests/db_unit_test.h` (`DbUnitTest` on a scripted connection,
`DbUnitLiveTest` against MariaDB in a test schema). Live: `utils/cluster/smoke/w5_5b_db_unit.sh` (the live suite in
a schema it makes and drops) and `utils/world_ha/smoke/w5_5b_units.sh` (30 playprobe sessions for an hour with
`UnitMode` 1, then back to 0). Where it differs from 6.2-6.3:

- **Where units open.** As 6.2, with these choices: a packet's unit is labelled with its opcode name; the world
  message's unit adds no participant at open (the characters join through `Touch`); a quest event (`EventNPC`,
  `EventPlayer`, `EventItem`, `EventSpell`, `EventEncounter`, `EventBot`, `EventMerc`, `EventZone` in
  `zone/quest_parser_collection.cpp`) opens one with its client (or the client that is its other party, or the bot's
  or merc's owner), which joins the packet's unit when there is one. **`Client::Process` is a unit for its character
  ("client tick")** rather than the autosave alone: its camp, link-dead and logout saves and its timers write in it
  too. It ends before the packet loop (each packet has its own) and a second one covers the rest of the tick.
- **The catch-all** is a unit of kind `CatchAll` around each zone tick (`zone/main.cpp`). An action unit opened
  while it is open first **commits what the catch-all wrote so far**, takes the connection, and hands it back to a
  fresh catch-all when it closes; so the catch-all is the writes between action units, committed at each boundary
  and at the tick's end. A catch-all failure is logged and rolled back, never more. Writes from network callbacks
  outside the tick (other than world messages) are in no unit and autocommit as before.
- **Which errors fail a unit**: a lost connection (2006, 2013, 2014), a lock wait timeout (1205), a deadlock (1213),
  an interrupted query (1317), a failed commit (1180) and 1290 (a read-only server); a refused DDL, a rollback asked
  for by the code, an add-on call stopped by its budget; and **any error inside a strict section** (between a nested
  `TransactionBeginStrict` and its commit), as a strict transaction latched it before. Other errors (a duplicate
  key) undo that statement only, as without units. After a failure, writes and DDL are refused (not sent) and reads
  still run; nothing in a begun unit is retried on a new session.
- **A nested commit** (strict or not) returns failure when the unit has already failed, so the code's own
  rollback-in-memory paths still run.
- **A unit does not open** on a connection that is inside a strict transaction not of a unit (a scope then joins
  nothing and the old transaction runs as before), and only the thread that opened a unit has its statements in it
  (until H5-3c, another thread on the shared connection would still write inside the session's open transaction, as
  with today's strict transactions).
- **`content_db` shares the unit** when it shares the player connection's handle (`SetMySQL`), since it shares the
  session. On a separate content server it has no units.
- **`Touch`** is called by `SaveInventory`, `UpdateInventorySlot`, `DeleteInventorySlot`, `SaveCharacterData`,
  `SaveCharacterCurrency`, `SavePetInfo`, `SaveCharacterCorpse` and `UpdateCharacterCorpse`; `Bot::Save` and
  `Merc::Save` open a unit for the owner. It always returns true until W5-5d. A `Touch` with only the catch-all open
  is logged once per call site (`std::source_location`) and counted.
- **Add-ons.** Confirmed in `zone/addon_host.cpp`: `on_load` runs at zone boot (outside every unit) and from
  `#addon reload`/enable (inside the command packet's unit). `OutsideUnit` now wraps `LoadAll`, `Reload`, `Enable`,
  `EnsureTables`, `ApplyMigrations` and `CallLifecycle`: what the unit wrote commits first, the add-on's statements
  and DDL then run without a unit, and the unit carries on after. The budget stop (`AddonSandbox::Call`) calls
  `FailCurrentUnit`.
- **Quest time** is measured per unit (the outermost quest event inside an action unit) and reported in a
  `[units] last 60s:` line per zone each minute (units opened, begun, committed, failed; catch-all; DDL refused;
  character writes outside an action unit; quest time inside begun units, total and the longest; the longest
  transaction hold). A unit that held its transaction 250 ms or more gets a line of its own.
- **The zone's 2 s lock wait** (`DBcoreOptions::ZoneUnits`) is set at zone boot when `UnitMode` is 1 or more. Units
  themselves follow the rule as it is reloaded; the lock wait needs a zone restart.
- **Prepared statements** (`mysql::PreparedStmt`, used only by quest Lua's own `Database` objects) do not begin a
  unit. "The step 5 tables as migrations" needed nothing here: every step 5 table is already a custom migration
  (step5-plan.md 1.6), made before any process starts.
- **A locking read begins the unit** (`SELECT ... FOR UPDATE`, `FOR SHARE`, `LOCK IN SHARE MODE`, outside quotes and
  comments; statement kind `LockingRead`). With the lazy begin it would run in autocommit and lose its row lock at
  once, and the read-modify-write sections that lock a row first (fellowship rosters, shroud monster assignments and
  state) would no longer serialize zones. It is not counted as a write and still runs after a failure.
- **A death is a unit for the dying character** (`Client::Death`, label "death"): an NPC's melee or spell kills in
  the NPC's process, where only the catch-all is open, so the corpse, its inventory, the exp loss and the move to the
  bind point were catch-all writes. A death inside a packet joins the packet's unit.
- **A unit opened inside `OutsideUnit` is a unit of its own** (not a join of the suspended one), and the suspended
  unit resumes after it; a `FailCurrentUnit` while suspended (an add-on budget stop on `#addon reload`) does not fail
  the suspended unit. Used by:
  - **quest reloads**: `QuestParserCollection::ReloadQuests` and `ScriptStore::Load` run outside any unit. A load
    makes and alters `quest_scripts` (DDL) and fills the attach cache under a named lock; inside the zone boot's
    world-message unit, `Zone::Shutdown`'s unit or the tick's catch-all, the DDL was refused and failed the unit
    (the quests then loaded from disk, and the shutdown's final saves were rolled back). What the action wrote before
    the reload commits first;
  - **`Zone::Shutdown`**: each client's final save is a unit of its own ("zone shutdown save"), so one character's
    lock wait does not roll back the others' saves;
  - **`~Client`**: its unit is its own and is closed (committed) right after the final `Save(2)`, before the lease
    transit or release is posted (5.5), so the next zone cannot load the character before the save commits. A failed
    final save is logged and the release still goes (the fence is W5-5c).
- **The live check** (`w5_5b_units.sh`) fails when an inventory, shared bank or corpse write ran with only the
  catch-all open; other catch-all character-write sites are reported.

### 6.10 Built (W5-5c)

The fence at commit in `common/hs_db_unit.{h,cpp}` (`hs::db::Fence`, `RunFence`, `FenceHeldSql`, `FenceSeqSql`,
`FenceOfflineSql`, `MarkFullSave`, `AddZoneParticipant`, `TouchCorpse`) and `DBcore::UnitEndSegmentLocked` (the
checks run on the unit's own connection, inside its transaction, just before `COMMIT`); the zone's side in
`zone/zone_fence.{h,cpp}` (class Z, `thread_local`). Rule `Hailstorm:UnitMode` 2 (and 3), read at each commit.
The zone's lease book is `common/hs_fence_book.{h,cpp}` (`hs::db::FenceBook`; the zone only gives it its hooks).
Tests: `tests/db_unit_fence_test.h` (`DbUnitFenceTest` on a scripted connection, `FenceBookTest` for the book and the
ghost hand-over order, `DbUnitFenceLiveTest` against MariaDB in a test schema). Live: `utils/cluster/smoke/w5_5c_db_fence.sh` (the live suite) and
`utils/world_ha/smoke/w5_5c_trades.sh` (1,000 trades with a kill -9 of the zone, then `UnitMode` back to 0). Where it
differs from 6.4:

- **Which leases are this zone's.** The zone keeps the (character, token) pairs its clients hold:
  `Client::OnLeaseGranted` adds one when the worker confirmed the lease (a forced shadow take included), `~Client`
  drops it right after its final unit commits (fenced, so a final save of a session whose lease moved is rolled back),
  and `RetireLease` drops the ghost's. The holder and epoch are the lease worker's. A character loaded here with no
  confirmed lease (`LeaseMode` 0, the gate failed open, shadow with no answer) is **not fenced**, as the lease gate
  fails open; so `UnitMode` 2 fences only with `LeaseMode` 1 or 2. A retired ghost or a client still waiting for its
  lease counts as not loaded here.
- **The sequences.** After the fenced update the unit reads `unit_seq` and `save_seq` back (same transaction, the row
  is locked), and the zone keeps them per held lease once the commit succeeded (`ZoneFence::Get`; for S5-16). "Ran a
  full `Save`" is `Client::Save` reaching its end (`MarkFullSave`), at most one bump per unit and character.
- **The offline check** treats a live lease of this very holder whose token this zone gave up within the last 60 s as
  released (the lease worker runs the logout's `DELETE` a moment after `~Client`).
- **Corpses.** `SaveCharacterCorpse` and `UpdateCharacterCorpse` call `TouchCorpse`: the corpse's **zone** becomes a
  zone participant, not its owner. A player corpse is written by the zone it lies in while its owner is usually loaded
  elsewhere (a rez, a consent, a drag, a decay), so the offline check would refuse every such write; a corpse on a
  zombie is the zone fence's case (6.4's table). The catch-all collects zone participants too.
- **The zone-epoch hook** for zone-state (zone-state.md 9.2, S5-13): `hs::db::AddZoneParticipant(zone, instance)`
  records the zone in the unit (or the catch-all), and `Fence::CheckZone` (every zone passes until S5-13) runs at
  commit after the characters, in the same transaction.
- **A failed fence** rolls the unit back and logs `[units] Unit [...] failed (fence: ...)`; nobody is poisoned or
  kicked yet (W5-5d). The `[units] last 60s:` line ends with `fence checks N, rolled back by the fence M`, and a zone
  that boots with `UnitMode` 2 or more logs `[units] Fence on`.
- **`UnitMode` 2 is a test mode, not a setting to leave on.** A fenced rollback undoes the DB writes of every
  participant, but nothing resets their memory, so a participant whose lease is still this zone's (a trade partner)
  keeps in memory what the rollback undid, and its next save (its own lease, which passes) writes it: with `LeaseMode`
  1, where a second login takes a live session's lease by force, a trade by the old session then duplicates the item
  (fenced out for the old session, kept by the partner). Kicking the participants alone would make it worse (their
  `OnDisconnect` saves the diverged memory); W5-5d's poison (`Touch` refusal, `Save` no-op, then the kick) is the fix,
  at `UnitMode` 3. So production goes from 0 or 1 straight to 3; `UnitMode` 2 is set only for W5-5c's live tests (both
  scripts set it back), and a zone that boots with it logs a warning.
- **The ghost's save** (5.4) is now a unit of its own (`OutsideUnit` and a "ghost save" unit in
  `Handle_Connect_OP_ZoneEntry`), committed and fenced on the old token before `RetireLease` hands that token over; in
  the zone-entry packet's unit it would have been fenced after the hand-over and rolled back.
- **Ghost writes** after a ghost hand-over are fenced with the character's current lease: once the new session holds
  it, a late write of the retired session passes the fence (it names the same character). W5-5d's retire refusal
  stops them, as 5.4 and 6.5 say.
- **Zone hosts:** `ZoneFence::Install()` puts the fence on the calling thread; each zone thread of a host calls it
  when it starts (H5-5a). Today the zone's main thread does, at boot.
- **Cost:** two statements per held character participant per committed unit (the update and the read back), one
  locking read per participant not loaded here; none for a unit that wrote nothing.

### 6.12 Built (W5-5d)

Poison in `common/hs_db_unit.{h,cpp}` (`Poison`, `IsPoisoned`, `ClearPoison`, `PoisonedCount`, `PoisonedHere`,
`RefuseInUnit`, `NoteItem`, `NoteCoin`, `PoisonAuditJson`, `kPoisonKickMessage`) and `common/dbcore.{h,cpp}`
(`UnitRefuse`, `UnitNoteItem`, `UnitNoteCoin`, `UnitNoteCorpse`, `AnyPoisonedHere`, participants that skip poisoned and refused characters, the unit's
`attempted` flag); the zone's side in `zone/zone_fence.{h,cpp}` (`PoisonOn`, `RefuseRetired`, `KickPoisoned`,
`RefuseBusy`, the `Poisoned` and `StaleCorpses` hooks; `Corpse::MarkStale`) and `zone/zone_leases.{h,cpp}` (`PostAudit`, `DbUnhealthy`). Rule
`Hailstorm:UnitMode` 3 and `Hailstorm:BusyRefusal` (true). Tests: `tests/db_unit_poison_test.h` (`DbUnitPoisonTest`
on a scripted connection). Live: `utils/world_ha/smoke/w5_5d_poison.sh` (a trade with the DB paused, then the busy
refusal) and `utils/world_ha/smoke/w5_5b_units.sh UNIT_MODE=2` (the corpse fix). Where it differs from 6.5:

- **When a unit poisons.** An action unit (or an action's segment ended by `OutsideUnit`) that failed and wrote, or
  tried to (a unit whose `START TRANSACTION` failed has refused every write but its memory moved on: it poisons
  too). A failed unit that never tried to write (an add-on stopped by its budget before any write) poisons nobody.
  The catch-all never poisons. Only participants **loaded here** are poisoned (`Fence::LoadedHere`: held, or loaded
  without a lease); a parcel's or mail's offline receiver has no memory here to diverge, and its id would otherwise
  stay in the set for ever.
- **The set** is per process (one per host, all zone threads), under a mutex, with an atomic count so `Touch` costs one
  load while nobody is poisoned. A character leaves it when its session ends (`~Client`, after the final unit, before
  the release is posted) or is retired by a ghost hand-over (`RetireLease`: the new session loads what the DB has).
  Not at a new session's load: with `LeaseMode` below 2 a second session elsewhere on the host could clear it while
  the poisoned one is still loaded; so the production pairing is `UnitMode` 3 with `LeaseMode` 2.
- **Refusals.** `Touch` and `TouchCorpse` return false for a poisoned character everywhere (in a unit, in the
  catch-all, with no unit). A unit opened for a poisoned client puts it in the unit's `refused` list instead of its
  participants, and `MarkFullSave` skips it; the partner's writes in that unit commit. `UpdateCharacterCorpse`
  refused now returns the corpse's id, not 0 (0 made `Corpse::Save` insert the corpse again at its next save).
- **The kick.** `Client::Process` begins with `ZoneFence::KickPoisoned`: the client gets "Your last action could not
  be saved. Please log in again.", is kicked, its `OnDisconnect(true)` runs and `Process` returns false, so nothing
  else of its tick runs. `Client::HandlePacket` drops a poisoned client's packets (the rest of the tick's packets
  after the failed one). `Client::Save` is a no-op for it.
- **The retire refusal (ghosts).** With poison on, a session retired by a ghost hand-over saves nothing
  (`Client::Save`, whatever `LeaseMode`), and its client tick, `OnDisconnect` and `~Client` units refuse its
  character's writes (`RefuseInUnit`: the character leaves the participants and every `Touch` for it in that unit is
  refused). The new session's units are not affected.
- **The catch-all in mode 3.** A `Touch` with only the catch-all open is refused and fails the catch-all (logged with
  the site, as before); nobody is poisoned.
- **The audit row.** `Fence::Poisoned` gets the outcome (after the rollback, with the connection still locked, so it
  sends nothing itself); the zone posts one `hs_audit_log` row to the lease worker (`ZoneLeases::PostAudit`), which
  writes it on its own connection, outside any unit, and tries again every second for 10 minutes while the DB
  refuses it (it was down: that is why the unit failed). Columns: `source` system, `admin_name` "zone <short>
  <instance>", `action` unit.poison, `result` failed, `target_type` character, `target_key` the poisoned ids,
  `before` `PoisonAuditJson` (the unit's label and reason, the characters, every item slot it tried to write with
  its item id and charges, item 0 a delete, and the coin it tried to save: carried, bank and cursor), `message` a
  sentence. The notes come from `SaveInventory`, `UpdateInventorySlot`, `DeleteInventorySlot` and
  `SaveCharacterCurrency` after their `Touch` passed (a slot's last content counts; at most 128 per unit, more are
  counted in `notes_dropped`). Without a lease worker (`LeaseMode` 0) the row is logged instead.
- **The zone connection's timeouts.** A paused or frozen DB never answers, and without a read timeout the zone's
  statement waits until it answers and then commits: nothing fails. `DBcoreOptions::ZoneUnits` (set at zone boot
  with `UnitMode` 1 or more) now has a 10 s read and write timeout and a 5 s connect timeout. The library reads the
  timeouts only at connect, so `hs::zone_db::ApplyUnitOptions` replaces the open session (`DBcore::Reconnect`,
  between statements), and the rules reload runs it too: units turned on with `#reload rules` get the timeouts
  without a zone restart (found in the wave 6 live run). Only the zone connection has them: a zone held in a read on
  another connection (content, logs) still waits for the DB, and the actions after it run once the DB answers, as
  if they came later.
- **The busy refusal** (question 4, owner answer 4.24). `ZoneLeases::DbUnhealthy()` is true while the heartbeat
  thread's last beat failed (or the worker could not start). With `Hailstorm:BusyRefusal` (true) the zone then
  refuses, with "The server is busy, try again in a moment." and a `[units] Refused [...]` log line: a trade request
  (`OP_TradeRequest`: nothing opens), opening a corpse (`OP_LootRequest`, with the loot error packet), opening a
  merchant (`OP_ShopRequest`, answered with a close), a merchant buy (`SendMerchantEnd`) and sell (itemslot -1, as
  the shroud refusal: the client keeps its item). A click inside a window already open (trade accept, loot item) is
  not refused: the unit is the backstop there.
- **The raw-write audit.** A grep of the zone's and `common/`'s repository writes naming a character
  (`Character*Repository`, `InventoryRepository`, `SharedbankRepository`, `TraderRepository`,
  `CharacterParcelsRepository`, ...): item and coin writes (inventory, shared bank, cursor, corpses, currency) go
  through `Touch` already (W5-5b), alternate currency (`ZoneDatabase::UpdateAltCurrencyValue`) now does too. The
  rest (spells, skills, AAs, buffs, bind, tasks, factions, lockouts, evolving items, trader and parcel rows, the
  inspect message) are written by the client's own actions, which stop when it is poisoned (its packets are dropped
  and it is kicked at its next tick), or by `OnDisconnect`/`~Client`, where they write state that is not an item or
  coin (group, guild online, buckets). Parcels and trader sales move items through the inventory functions on the
  sender's side.
- **Stale corpses (review fix).** A failed **death** unit left the new corpse in memory holding the items its
  rollback left in the inventory rows (its `SaveCharacterCorpse` rolled back or refused); once the poison cleared,
  its next save or a loot made every item twice. Now every failed action unit (mode 3) that poisoned anyone or wrote
  a player corpse (`TouchCorpse` records the owner in the outcome's `corpse_owners`) goes to `Fence::StaleCorpses`;
  the zone marks stale (`Corpse::MarkStale`) its player corpses of the poisoned characters and of those owners, and
  any corpse a poisoned client is looting. A stale corpse is never saved (`Corpse::Save`, `~Corpse`), looted
  (`MakeLootRequestPackets`, `LootCorpseItem`) or rezzed (`CastRezz`); `Corpse::Process` checks its row (retried
  each second while the DB fails): no row here (the failed unit's insert, rolled back) drops it, the items are where
  the rollback left them; a row (the corpse was committed before) drops the memory and `EntityList::CorpseProcess`
  loads it again from the row (`LoadCharacterCorpse`, `Spawn`). Modes 1 and 2 are unchanged.
- **Two-party transfers with a poisoned side (review fix).** A poisoned character is kicked only at its next tick;
  until then its partner's unit refuses its writes while committing the partner's. A trade accept, a bazaar buy
  (`BuyTraderItem`) and a barter sale (`SellToBuyer`) check both sides first (`hs::db::AnyPoisonedHere`): the trade
  is cancelled (each side's items back, the poisoned side's return refused, its rows still hold them), the bazaar
  buy and the barter sale fail. Cross-zone bazaar buys go through parcels to a receiver that is not loaded here.
- **The wave 5 bug: a corpse saved by the tick.** `Corpse::Save` (rez timer, decay, bury, all from `Corpse::Process`)
  wrote `UpdateCharacterCorpse` with only the catch-all open (three `written with no action unit open` lines in the
  W5-5b and W5-5c runs, character 26). It now opens a unit of its own, "corpse save" (no character participant; the
  corpse's zone through `TouchCorpse`), which joins the action's unit when there is one (a loot click, a rez, a
  death). So `UnitMode` 2 no longer depends on the catch-all for corpses, and mode 3 does not refuse them.

### 6.11 Load accounts for the live runs (LOAD, wave 5)

W5-5b's 30-bot hour and W5-5c's 1,000 trades with 10 pairs need 30 and 20 characters of their own.
`utils/world_ha/load_setup.sh` (with `load_setup.sql`) makes and removes them, as `w5_0_setup.sh` does for W5-0, and
reuses that script's helpers (it sources it; its cleanup is the same one):

- **Accounts:** `w5load01`..`w5load30` (characters `Wloadaa`..`Wloadbd`, letters only as `w5_5c_trades.sh` wants)
  and a GM `w5loadgm` (`Wldgm`, status 255, no bot), each made with `loginserver login-user:create` and a random
  20-character password; every character is a human warrior made by `playprobe --create`. The GM is always
  `w5loadgm`: a `GM` of another account left in the environment (W5-0's runs) is ignored and reported, never saved.
- **Secrets:** `~/.config/hailstorm-load/bots.txt` (the `BOTS_FILE` of both scripts, one `account:password:Character`
  line per bot) and `load.env` (`GM`, `BOTS_FILE`, `MERCHANT`, `BUY_ITEM`, `ZONE`), mode 600 in a mode 700
  directory, never printed.
- **Place (`prepare`):** every bot on the spawn point of one merchant of `qeynos2` that always stands there (the
  W5-0 conditions), spread over a 9 by 9 square, with 100 platinum and 50 copper; general slots, bags and cursor
  emptied, then general1 a one-of-a-kind tradeable item (not stackable, no charges, no lore, not food or drink) and
  general8 a plain bag holding a food stack and a drink stack. playprobe's `--trade-with` offers the first droppable
  non-bag item of the general slots and never a bag's contents, and its hunger eats from bags, so no trade moves
  food or drink (not even a retry after a trade whose commit went uncounted at the kill). `MERCHANT=any` (the nearest
  merchant is the one they stand on) and `BUY_ITEM` its cheapest item that it always stocks for a level-1 warrior of
  status 0 (`merchantlist` probability 100, level, class, status, faction, bucket, alternate currency and
  expansion/content-flag columns, as `Client::BulkSendMerchantInventory` filters them). W5-5c's pairs are lines 2i
  and 2i+1 (the first 20), W5-5b's trade pairs lines 6k+1 and 6k+2. `prepare` waits out the link-dead window first
  and is **required before each live run**: W5-5b leaves its traders without the trade item, its
  fighters with loot or on corpses, and food eaten.
- **Check (`check`):** read only and waits for nothing: lease rows, the link-dead window, the GM, zone, coin, the
  trade item, the bag with food and drink, and no other rows in the general slots, bags and cursor. After a live run
  it always reports something; `prepare` puts it right.
- **Cleanup:** W5-0's statement list (every table `Database::DeleteCharacter` covers, by its character column, and
  the corpses the fighters leave), plus the bots' `hs_character_online` rows, the accounts and the login accounts,
  in one transaction, after the link-dead wait over the setup's and both live scripts' probe logs.
- **`w5_5c_trades.sh` check 5** no longer counts food and drink eaten by hunger as lost: playprobe eats and drinks
  when its character is hungry (an eaten charge, or the row when the stack's last goes), so items of
  `itemtype` 14 and 15 may fall (reported as eaten) but never grow, and every other item must match exactly. The
  script reads `items` through `SQL` (`CONTENT_DB` names its schema when it is not the player DB). Because that rule
  is only sound when no trade moves food or drink, the script refuses to start (exit 2) when a trader has food or
  drink directly in a general slot. The one-of-a-kind trade item keeps a received item from merging into a stack
  (which would change the row count).

Tests: `load_setup.sh self-test` (names, and accounts, chars, prepare, check and cleanup against a fake docker,
database and playprobe: `test/load_setup_mock.sh`); `w5_5c_trades.sh self-test` (check 5's comparison).

---

## 7. Save policy

| Event | Today | Proposed |
|---|---|---|
| Loot | separate statements (1.5) | one unit, with its `hs_zone_effects` row (zone-state.md 10.1) |
| Player trade | separate statements per item and money | one unit, both traders fenced |
| NPC hand-in and its rewards | separate statements; exp waits for autosave | one unit including `EVENT_TRADE`; full `Save` at the end of the unit when the quest gave exp, AA exp or a level (`Character:SaveOnQuestReward`) |
| Buy | money before the room checks (money lost when full) | one unit; the room checks move before `TakeMoneyFromPP` |
| Sell | money before the item removal, with a quest event between | one unit |
| Quest reward outside a hand-in (say, timer) | each call saves alone; exp waits for autosave | the action's unit; full `Save` at the end as above |
| Give an item to a pet | the player's side saved; the pet's inventory only at the next `Save` | one unit, with `SavePetInfo` |
| Level change | `Save` (`zone/exp.cpp:1019`) | the same, inside its unit |
| AA purchase and refund | rank saved, unspent points not (1.4) | `SaveAA` and `Save` in one unit |
| Everything else in `character_data` (position, HP, exp from kills, buffs, timers) | every 300 s | every **45 s**, the first at a random time within the first 45 s after zone-in, so saves spread over the interval; each its own unit (6.2) |

"Full `Save` at the end of the unit" means a dirty flag: `Client::MarkSaveNow(reason)` sets it, and the unit runs
`Save` once before its fence and commit. Several rewards in one hand-in cost one save.

**Why 45 s is enough.** After a crash takeover, the restored zone uses the snapshot's soft fields (position, HP,
exp; section 8.1), which are at most about 200 ms old. The autosave interval only matters when there is no usable
snapshot: the backup is gone too, or the crash ladder loads the zone fresh. In those cases a player loses at most
45 s of exp and position, and never an item or coin, since those are written per unit.

**Existing servers.** Changing the default in `ruletypes.h` does not reach a server whose `rule_values` already has
a `Character:AutosaveIntervalS` row. W5-6 ships a migration that updates rows still at `300` to `45` and leaves other
values alone (an operator chose them).

**Cost.** `Client::Save` makes 14 save calls (`zone/client.cpp:997-1124`), and it already logs its own duration
(`:1123`). Rough estimate, to be measured: 300 players in one zone at a 45 s interval is 6.7 saves a second. At
5 ms each that is about 33 ms of zone-thread time a second (3%). W5-6's live test reads the logged durations, and
section 13 gives the ceiling that moves autosave to the write queue.

### 7.1 Built (W5-6)

`common/hs_save_policy.{h,cpp}` (the batch: `Request`, `NoteSaved`, `BatchScope`, `ActionScope`; the pure decisions
`FirstAutosaveDelayMs`, `BuyHasRoom`, `MeasureBuyRoom`, `BuyRefund`, `IsQuestRewardSource`; the migration text;
`SaveNowScope` and `FinalScope` for the final saves), `Client::MarkSaveNow`,
`SaveNowFromBatch` and `StartAutosaveTimer` (`zone/client.cpp`), `HS_ACTION_UNIT` (`zone/hs_units.h`), the saver set at
zone boot beside the fence (`zone/main.cpp`), rules `Character:AutosaveIntervalS` 45 and `Character:SaveOnQuestReward`
(true), custom migration 31 (`2026_12_14_autosave_interval_45s`, phase data: `rule_values` rows still at `300` go to
`45`). Test: `tests/save_policy_test.h` (`SavePolicyTest`, on a scripted connection). Live:
`utils/world_ha/smoke/w5_6_save_policy.sh` (hand-in and AA buy with a kill -9 of the zone, a buy with full bags, save
durations with 30 bots; `self-test` for its statistics). Where it differs from section 7:

- **The dirty flag is a batch, not a unit field.** It is kept whatever `Hailstorm:UnitMode` is (with units off an
  action still saves once instead of once per reward). `HS_ACTION_UNIT` opens it with the unit at the actions that can
  reward or buy: a client packet, a world message, every quest event and the client's tick. A batch is the action's
  own when its unit is (`Owner()`), and joins the open one otherwise, so a quest event inside a packet saves at the
  packet's end. The batch flushes before the unit's commit (and so before its fence). The final saves (`~Client`,
  `OnDisconnect`, zone shutdown, ghost save), a death and bot or merc saves keep `HS_UNIT`, which is now a
  `FinalScope`: the unit plus a `SaveNowScope`, inside which nothing is batched. A request there saves at once, inside
  that site's own unit, **even when the site runs inside an action's batch** (a death inside a packet or the tick, the
  zone shutdown inside a world message, the ghost save inside `OP_ZoneEntry`); a quest event raised inside it gets a
  batch of its own. `Zone::Shutdown` also batches nothing for its whole run, and opens a batch of its own around
  `HOOK_ZONE_SHUTDOWN`, the add-ons' unload and the final-save loop: the loop's saves cover what the hook asked for,
  and the batch ends before `ZoneLeases::ZoneShutdown`, so no save waits for the world message's end, which comes
  after the leases are gone and the zone is deleted. A full `Save` that runs after a request (a level-up's own `Save`) satisfies it (`NoteSaved`); one before it
  does not.
- **What asks for a save.** Quest rewards: experience set with source `Quest` **or `Task`** (a task reward is a quest
  reward too) that changed exp, AA exp or unspent points (`Client::SetEXP`), and `SetAAPoints`, `AddAAPoints` and
  `RemoveAAPoints` (only quests and reward selection call them), all behind `Character:SaveOnQuestReward`. Always: an
  AA purchase (`FinishAlternateAdvancementPurchase` when it saves) and a refund (`RefundAA`, which saved at once
  before), and an item given to the player's own pet (not a charmed one: it has no saved state). A level change keeps
  its own `Save`.
- **Merchant buy.** The room check (the stack `TryStacking` would use takes the whole quantity, else a free slot, the
  cursor only when empty) runs before `TakeMoneyFromPP`; a buy that does not fit is refused with the stock message and
  the coin kept. It is measured by `hs::save::MeasureBuyRoom` on the inventory (TryStacking's search order, and the
  same `FindFreeSlot(false, true, Size)` the placement uses), unit-tested on a real `InventoryProfile` (a partial stack
  with no free slot, with an empty cursor, with one free slot, a stack in a bag). Should the old checks after the
  payment still fail, the money is paid back only when none of the charges were placed (`BuyRefund`: the item's
  charges unchanged by `TryStacking`); after a partial merge the price stays paid, as stock kept it, and the case is
  logged, so a refund never comes with free charges. An item that could
  not be made (`CreateItem` failed) is refused before the payment too (stock took the money).
- **Autosave.** The first save after a zone-in is at a random time in (0, 45 s], then every 45 s. An interval of `0` now
  turns the timer off (stock started a 0 ms timer at zone-in, which saved every tick).
- **The save log line** gives milliseconds and the reasons: `Save for [Name] took [2.418] ms [autosave]` (or `quest
  exp`, `aa purchase`, `pet give`, `save` for the other callers). The live test's durations come from it.
- **The migration is phase data**, as the 90-day event retention's (custom 29): a cluster boot runs expand entries
  only, so on a cluster it is applied by the release's migration step, not at world boot.

---

## 8. The crash window: what protects items

A crash takeover restores a zone from a copy up to about 200 ms old (zone-state.md). The player DB has every unit
committed up to the crash. zone-state.md owns how the two agree for zone-owned items (`hs_ground_items` and
`hs_zone_effects`, its section 10). This section gives the player side and the rules units must keep for it.

### 8.1 Players after a crash takeover

When the backup rebuilds a player from the copy plus a DB load:

| Field group | Source |
|---|---|
| Inventory, money, bank, shared bank, AA ranks, scribed spells, corpses, **pet, bot and merc inventories and merc state** | the **DB**, always. Units write them before any copy can contain them (8.2), so the DB is never older |
| Soft fields: position, heading, HP/mana/endurance, buffs, exp, AA exp, unspent AA points, pet vitals and buffs, timers, hunger (zone-state.md 3.11 adds skills and faction) | the **copy** if its `save_seq` equals the lease's; else the **DB** (a full save committed after the copy) |

On a planned move zone-state.md 7.5 applies instead: the frozen source carries the whole in-memory player, and the
target uses it when the save sequences match.

The restored client keeps its `lease_token`, and only clients whose leases `MoveLeases` moved are kept (5.5).

### 8.2 The ordering rule

**A copy never contains an uncommitted unit.** Units commit at the end of their action, and the copy is taken at the
end of the tick (threading model). With the async write queue (6.8), the copy waits for the ack of every unit
dispatched before it. zone-state.md must keep this rule.

### 8.3 Requirements on zone-state.md's `hs_zone_effects`

| # | Requirement | Why |
|---|---|---|
| R-W1 | `hs_zone_effects` rows and `hs_ground_items` changes are written **inside the unit** of the action that caused them, through the same `database` connection | so the item change and its `hs_zone_effects` row commit or roll back together, and the lease and zone fences cover both |
| R-W2 | Rows are kept back to the **oldest copy the crash ladder may load** (zone-state.md 11.3: the 2nd rung loads a copy at least 120 s older than the first crash, within a 30-minute window). Prune only below the oldest copy the backup still retains (met by zone-state.md 10.1, "Retention") | a second crash 25 minutes after the first restores a copy older than 10 minutes; with those rows gone, loot that players already hold reappears on corpses: an item duplicate |
| R-W3 | An NPC death in the window is recorded (kind 4, with the NPC's uid, in the unit that commits the death), so a restored zone keeps the NPC dead and makes its corpse with the recorded loot (met by zone-state.md 10.1 kind 4) | otherwise a rare kill and its loot roll repeat (question 5) |

Together with zone-state.md this gives the plan's promise: "at most the last ~200 ms of NPC actions repeat", and
never a trade or a loot.

---

## 9. Login address list

**Server.** A new client policy key `[login] addresses = host:port, host:port` (domain 6, hailstone-native.md). It
is set in the content DB and fed to the client live. Validation: at most 8 entries, each `host:port` with a port of
1-65535, the same 8 KiB line limit. Run two loginserver processes. They share nothing but the DB (1.6), so both are
active, and the world leader registers with both through its `loginlist`.

**Client change C-W1 (needs the owner's approval; see question 2 for the alternative of a floating IP only).**

- The profile keeps an ordered `alt_hosts` list in `server.ini` (`[Server] alt_hosts = ...`). The user can type
  entries there. Entries from the server's policy are added only when they pass the limits below.
- **Limits, because the client sends the account password (possibly from the keyring) to these hosts.** An
  alternate from the policy is accepted only when its host is in the same registered domain as the profile's host
  (for a name), or the user confirms it once in a dialog that names the host ("This server lists another login
  address: X. Use it?"). Confirmed and typed entries are kept; others are dropped when the policy changes.
- Login tries the profile's host first, then each alternate, each with a 5 s connect timeout.
- The session token cache (`login_token_session_`, keyed by host and port, `src/app/client_app_login.cpp:73`)
  treats the alternates as the same server.
- **The first-login gap.** The policy reaches the client only after a successful login and zone connection. A new
  install, or a profile that never connected, has no alternates exactly when the first login host is down, unless
  the user typed them.
- **Against stock EQEmu servers nothing changes.** They send no Hailstone policy, so `alt_hosts` holds only what the
  user typed (empty by default) and login uses the one host as today.

Decision: policy, not a new login opcode. The loginserver has no Hailstone handshake to hang a new packet on, and the
policy is already versioned, validated, audited and live.

**Status: W5-8 built (server side); C-W1 (W5-8c) is not.** As built:

- `[login] addresses` is a known key (kind `login_addresses`) of a new known section `login`, rendered last in the
  client form, after `[web]`, and not a server key. `hs::policy::ParseLoginAddresses` (`common/hailstone/
  client_policy.h`) is the check and the reader W5-8c's server side can use: at most `kMaxLoginAddresses` (8)
  entries split by `,` with optional blanks; a host is a name (labels of `a-z0-9-_`, 1-63 bytes, no `-` at either
  end, at most 253 bytes), an IPv4 address (a host of only digits and dots must be one), or an IPv6 address in
  brackets (`[fd00::1]:5999`); a port is 1-65535 without a leading zero; no entry twice (host without case, same
  port). Empty is a valid list. A bad list fails `#content apply` naming `login.addresses` and the entry. Since the key
  is in the schema, hs-control's Policy page and the in-game Server Management editor accept it too.
- Tests: `client_policy_test` `LoginAddressesTest`, fixtures `27_login_addresses` and `28_bad_login_addresses`.
  The client copy of `tests/fixtures/policy/` gets them with W5-8c (a client change).
- The second loginserver is the same binary with `HS_LOGIN_CONFIG=login2.json` (new: a config path, absolute or
  relative to the server folder; a missing file is an error). `utils/world_ha/login2/` holds `login2.sh` (in the
  container: `setup` writes `login2.json` with world listener 5996/tcp, client 5997/udp, web API 6001 and adds
  `loginserver2` = 127.0.0.1:5996 to `eqemu_config.json`; `run`, `stop`, `status`), `login2_check.sh` (the live
  test) and a README with the compose change. Deviation: only 5997/udp (the client port) needs publishing; 5996 is
  world's TCP listener, used inside the container.
- `login2.sh run` runs a copy of `bin/loginserver` named `bin/hs-login2`, made afresh before every start: Spire's
  launcher finds its loginserver in the process list, and a second process named `loginserver` would be taken for
  the first (never started or restarted, or killed with it). The compose line calls `login2.sh run`, so `stop` and
  `status` always apply.
- IPv6 entries follow RFC 4291's text form (eight groups, or fewer with one `::`, an IPv4 tail allowed) and are
  compared by value, so `[fd00::1]` and `[fd00:0::1]` are one entry and `[::ffff:a.b.c.d]` is `a.b.c.d`.
- `login2_check.sh` copies `hs_client_policy` to a backup table before changing it and puts it back on every exit
  after that (an EXIT trap, the restore in one transaction); step 3 stops if a backup table from an earlier run is
  still there.

---

## 10. Chat reconnect

- UCS runs with the control stack (world, login); hs-node is its parent and hs-control commands it. Zones hand out the control
  address (the floating IP, section 11) as the chat server, so a UCS on another machine is reachable at the same
  address.
- A UCS restart: the client's existing retries (1.6) reconnect within 5-15 s, and the mail key check reads the DB,
  so any UCS accepts it. The mail key stays right because only world writes it (5.6).
- **No client change.** W5-9 is mostly a live test. It also checks the one thing not verified (section 15): whether
  chat channels are joined again after a reconnect.
- **A world handover does not touch chat** (traced from the code in W5-9; to be confirmed by the live run, pending).
  The clients' links go to UCS, not world, and hs-node's `after: world` only orders the first start: UCS keeps running and its servertalk client reconnects to the new leader (retried
  every 100 ms). What crosses world is UCS-bound traffic from the zones (quest mail, relayed chat lines, Discord
  events) and the zones' `UCS available` flag. W5-9 adds one server change for the first (section 16, "W5-9 as
  built"): a zone's held mail that reached the new world before UCS did was dropped.

---

## 11. Machines, the floating IP and the one-machine test

### 11.1 Several machines

- **Control stack per control machine:** world (leader or standby), loginserver, UCS, hs-control, under keepalived.
- **One floating IP** (keepalived VRRP) for world, login and UCS.
  - `track_script`: `hs-node leader-check world`, which exits 0 only when the local world's `hs_holders` row has
    `role = 1` and a heartbeat under 3 s old.
  - `nopreempt`, so the address doesn't move back when an old leader's machine recovers.
  - Check every 1 s, `fall 2`, so the address follows the leader within about 3 s of the lock moving.
- **While the address is on the wrong machine** (for those 3 s), clients and zones reach a standby that listens on
  nothing. They are refused and retry, which is safe.

### 11.2 One machine (today, and the test server)

**Proposed in step5-plan.md, owner question 4.9: both worlds run in the one control container** (hot-patch-ops.md 11.1). Two worlds in
two network namespaces would each need 9000/udp published on the machine's one address, which Docker can't do twice,
and the test machine has no second free address. The zone hosts are still on two networks (`m1`, `m2`), as the plan
asks; a world failover between two namespaces is tested when a second machine or address exists (D5-15).

One network namespace needs one extra rule, because:

- The UDP bind uses `UV_UDP_REUSEADDR` (`common/net/reliable_stream_connection.cpp:77`), so a frozen old leader and
  the new one could both hold 9000/udp and split the traffic.
- A frozen leader keeps its servertalk TCP port, so the new leader's bind fails (today it exits with 1 from
  `IsPortInUse`, `world/main.cpp:284-287`; with 3.2 step 5 it retries for 30 s, then fences).

**The rule:** a new leader, after taking the lock and before binding (3.2 between steps 4 and 5), reads the previous
leader's `hs_holders` row. If its `machine` is this machine, it sends `SIGKILL` to that `pid` when
`/proc/<pid>/stat` field 22 equals the row's `proc_start` (so a reused pid is never hit), and waits for the process
to be gone before it binds. The old leader is already fenced (3.4), so killing it loses nothing. On several machines
the rows' machines differ and nothing is killed; the floating IP (11.1) separates them.

### 11.3 Player DB durability (input to the DB protection work)

Units are only as safe as the commit. The test server runs MariaDB with `innodb_flush_log_at_trx_commit=2`
(`test-server/docker-compose.yml`, db command). That loses up to a second of commits when the DB *machine* crashes,
though not when the mariadbd process alone crashes. Production should use `=1` with `sync_binlog=1` for the player
DB. With one MariaDB instance for all four schemas, that setting applies to all of them. Relaxing it for the runtime
schema on its own instance is possible only after 6.7's merchant change.

---

## 12. Failure cases

| # | Failure | What happens | Players see |
|---|---|---|---|
| 1 | World leader crashes (process dies) | The DB frees the lock at once. The standby takes it within 1 s and boots warm (section 4). Zones reconnect through the same address | "World server connection lost"; tells, zoning and `/who all` fail until the boot ends; character select drops to login |
| 2 | World leader's machine dies or is partitioned | The leader's watchdog fences at 5 s. The standby kills its connections at 8 s (or the DB frees the lock by 10 s). Then as row 1, and the floating IP follows within about 4-5 s (the check, then keepalived's master-down wait; section 16, "W5-10 as built"). With the standby on another machine a plain crash (row 1) takes as long: it cannot see the old process die | as row 1, about 8-10 s longer |
| 3 | World leader frozen (SIGSTOP, swap storm) | The standby kills its connections at 8 s and leads. When the old leader wakes, the main loop's deadline check or the write gate fences it before any statement; a zone it reaches first rejects its lower epoch | as row 2 |
| 4 | Both worlds start at once | `GET_LOCK` picks one | nothing |
| 5 | DB down briefly (under 15 s) | World fences and restarts as standby once the DB is back. Units fail, poisoning only the players who acted. Holders' heartbeats fail, but no one can take over without the DB | the players who acted are kicked; the rest keep playing |
| 6 | DB down longer | as row 5. When it is back, each host's first heartbeat finds its row still current. The new world boots **warm** (4.1) and judges leases only after the 15 s grace (4.2), by which time every host has heartbeated, so groups, raids and bazaar listings survive | as row 5 |
| 7 | Zone host crashes | The zone host design restores each zone on its backup, moves the leases (5.5) and keeps only the clients they cover, and applies `hs_zone_effects` (zone-state.md) | a 2-3 s freeze; items exact; under 200 ms of NPC actions repeat |
| 8 | Zone host cut off but running (zombie) | The backup takes over and moves the leases. The zombie's next unit fails both fences and rolls back, so it writes nothing | clients resume on the backup |
| 9 | Character logs in again while its old session is in a zone that world can't reach (world just failed over) | Zone-in waits 5 s for the lease without blocking the zone, then refuses | "still logged in elsewhere, try again"; succeeds once world reaches the host and drops the old session, or the host is declared dead (15 s) |
| 10 | Trade or hand-in unit fails at commit | Rollback, both traders poisoned, an audit row. Their `OnDisconnect` writes nothing for them | both traders kicked; their inventories as before the trade |
| 11 | Crash between commit and copy | `hs_zone_effects` replays the zone side (zone-state.md) | nothing lost, nothing duplicated |
| 12 | Crash before commit | Nothing reached the DB; the restored zone has the item on the corpse | the loot window shows the item again |
| 13 | Zoning from A to B | A's final save and the lease's change to `transit` commit together; B acquires, then loads | as today, without today's race |
| 14 | World takeover while players zone | Their `transit` leases keep them in the online set, so their groups survive | nothing beyond row 1 |
| 15 | Ghost: the same character enters the same zone process again | the old client's save commits, it is retired, the acquire replaces its token; its later release matches nothing | as today |
| 16 | A release fails (DB paused at logout) | The lease worker's reconcile deletes the row within 10 s of the DB returning | a login in that window is refused, then works |
| 17 | Loginserver down | The client tries the next address in the list (C-W1), or the floating IP has moved | a few seconds' delay at login |
| 18 | UCS down | The client reconnects with its backoff | chat back within 5-15 s of UCS returning |
| 19 | World handover for a patch | hot-patch-ops.md 8.2; the standby on the new build takes over warm | as row 1, shorter |
| 20 | Lock contention between zones (deadlock or lock wait over 2 s) | The unit fails, no retry | the player who acted is kicked |
| 21 | The bazaar moves or its host crashes | The listings stay: the link-loss clear skips characters with a lease row (4.3) | nothing |

---

## 13. Timings

| Setting | Value | Why |
|---|---|---|
| Leader ping | 1 s, from the watchdog thread | |
| Leader fences after no successful ping for | 5 s (monotonic, checked every 100 ms) | must be below the kill and session timeouts |
| Standby kills a stale leader's connections after | 8 s (DB clock) | 3 s above the fence |
| Lock session `wait_timeout` | 10 s | the backstop: the DB frees a dead leader's lock |
| Lock connection read/write/connect timeouts | 3 / 3 / 3 s, retry-once off | a hung DB fails the ping fast; the fence does not depend on them. 1 s until wave 14: the heartbeat's commit took 1-2 s on a loaded host, the timeout dropped the lock session and world fenced ("held by another connection") every few minutes |
| World main connection read/write timeouts | 10 s | liveness only |
| Standby lock attempt | every 1 s | |
| Bind retry after taking the lock | every 500 ms, up to 30 s | |
| Holder heartbeat | 2 s | |
| Holder dead after | 15 s (DB clock) | longer than a crash takeover's 2-3 s plus a slow DB moment |
| World's grace before judging leases | 15 s after first DB contact | every host heartbeats after a DB outage |
| Zone-in waits for a lease | 5 s, retried every 100 ms on the lease worker | |
| Lease reconcile | 10 s | |
| Transit lease | 60 s | |
| Warm rebuild wait | until every placed zone has reported, at most 10 s, at least the grace | |
| `innodb_lock_wait_timeout` on zone connections | 2 s, via `MYSQL_INIT_COMMAND` | |
| Zone connection read/write/connect timeouts (`DBcoreOptions::ZoneUnits`, `UnitMode` 1 or more, at zone boot) | 10 / 10 / 5 s (W5-5d) | a DB that stops answering fails the statement, so the unit fails and poisons instead of committing after the stall; above the 2 s lock wait and any normal statement |
| Poison audit row retry (lease worker) | every 1 s, for 10 min | the row is written after the DB answers again |
| Autosave | 45 s, first one random within the interval | |
| EQ time save | 60 s | |

**To measure** (slices name where):

| Measure | Expected | Ceiling that triggers a change |
|---|---|---|
| World boot from lock to listening | not measured yet | over 10 s: preload static data in the standby |
| `Client::Save` duration (logged at `zone/client.cpp:1123`) | a few ms | p99 over 20 ms: autosave moves to the write queue |
| Unit commit, p99 | about 1 ms | over 5 ms on the zone thread: units go to the write queue (6.8) |
| Quest time inside units, p99 | | over 50 ms: discuss a quest budget |
| Units with writes per second, 300-player zone | | |

---

## 14. Risks

| Risk | Mitigation |
|---|---|
| A unit that kicks players on every DB hiccup is worse than today's partial writes for casual play | Kicks happen only to players whose action failed, and units are per action (6.2). Track the count on the dashboard; if it is not rare, find the cause before step 5 ships. Question 4 adds a refusal before the unit |
| Lazy-begin by statement keyword misses a write (a stored procedure call, `INSERT` hidden after a comment) | `DBcore` strips leading comments and whitespace before the check, and treats `CALL` as a write. A unit test runs every repository write through it |
| Quests running inside an open transaction hold row locks while they run | Quests have no time budget (only add-ons do, addons.md:65-66). The 2 s lock wait bounds the damage to other zones. W5-5b measures quest time inside units |
| Writes that bypass `Touch` are not refused for a poisoned character | W5-5d's audit of raw character writes (6.12): a poisoned client's packets are dropped and it is kicked at its next tick, so what is left is its `OnDisconnect` and `~Client`; item and coin writes there go through `Touch` |
| One connection per zone thread multiplies connections (30 zones × hosts) | 30 per host plus workers is well under MariaDB's default `max_connections` of 151; the host's limit goes in its config |
| Group and raid state in the DB can drift from zones during a long world outage | `world.resync_done` makes zones re-read the cross-zone groups (4.4) |
| A stale `hs_holders` row of a machine that never comes back | Its leases count as dead after 15 s; world's housekeeping removes them after 5 min |
| The content registry's boot apply on a warm takeover publishes a new version and makes every client refetch | W5-1b checks it, and asks the registry owner for an "adopt current" boot (section 15) |
| `KILL CONNECTION` of a leader that was only slow, not frozen | Its gate closed 3 s earlier, so nothing it does after the kill reaches the DB; it fences and restarts as standby |

---

## 15. Not verified

- **World boot time.** W5-0 measures today's restart with zones up (1.8); W5-1b measures the standby takeover.
- **`WorldContentFeed::Boot` on a warm takeover.** Whether it reuses the published segments without moving the
  version clients see. Read `world/main.cpp:300-312` and content-registry.md 7.4 for this. They say the segments are
  "reused when they are published already"; not tried with running zones.
- **Shared tasks.** Whether every in-memory change in `SharedTaskManager` is written to the DB as it happens. Only
  the boot load was read (`world/shared_task_manager.cpp:317-345`).
- **Adventures.** `AdventureManager` loads entries at boot (`world/world_boot.cpp:441-449`); its in-memory state
  between saves was not read.
- **Chat channels after a reconnect.** Traced from the code in W5-9; **not yet confirmed** (the live run records what
  the game shows, `w5_9_chat.sh manual`, and replaces this line with the result). Expected: after a UCS restart Hailstone reconnects by itself and sends `join` for its auto-join list only
  (`ChatManager/ChannelAutoJoin`, `GameConnection::autojoin_channels`, as the original client); a channel joined by
  hand is not joined again, because UCS keeps no membership across its own restart (only `chatchannels`' permanent
  channels are loaded). Expected across a world handover: every channel kept, the client's UCS link not touched. The
  probes cannot show this part: UCS joining the new world makes each zone send `OP_SetChatServer`/`OP_SetChatServer2`
  to its clients again (`Client::ReconnectUCS`), which the probes never receive; Hailstone reconnects only when the
  details differ from its link's (`GameConnection::update_chat_server`, `ChatServer::matches`). The manual step's
  record is required: no "chat server: connecting" line in the client log after the handover.
- **Deadlock frequency between zones under units.** Unknown until the 300-bot test.
- **Repository writes.** Whether every repository write passes through `DBcore::QueryDatabase` (the lazy-begin and
  gate hooks). Prepared statements (databases.md mentions them) need the same hooks.
- **The client library's read timeout.** Whether the MariaDB connector retries a timed-out read internally (and so
  multiplies `MYSQL_OPT_READ_TIMEOUT`). The watchdog fences on elapsed time and does not depend on it.
- ~~**Add-on `on_load` outside units.**~~ Confirmed and enforced in W5-5b (6.9).

---

## 16. Slices

Ids W5-n. A slice is ready when everything in "Needs" has merged. "Live" means the test server at 192.0.2.10,
with hs-control supervising (management step 5) and, where two worlds or hosts are needed, hot-patch-ops.md's
cluster harness (`control-a`/`control-b`). Unit tests go in `tests/` like step 4's. Each enforcement lands behind its
rule (2.3) in shadow mode first, and is switched on after its live test.

| Id | Delivers | Needs | Side | Tests |
|---|---|---|---|---|
| W5-0 | Live measurement of today's world restart with zones up: what breaks (groups, raids, guild online, bazaar, merchant stock, group id reuse, EQ clock), world boot time | - | test only | Live: two players grouped in two zones, a trader in the bazaar, a sold item at a merchant, a guildmate online, `#time` noted; `docker compose exec server pkill -9 world`; restart; record each item from 1.1/1.2. Closes the plan's open item "test what world already rebuilds". **Built:** `utils/world_ha/w5_0_world_restart.sh` and `w5_0_scenario.sh`, report skeleton in 1.8; the run's throwaway accounts and characters by `w5_0_setup.sh` (W5-0L, wave 2); numbers filled in by the first live run |
| W5-1a | `common/hs_named_lock` (from hs-control, with `retake_when_free`); `DBcore` options: connect/read/write timeouts, `MYSQL_INIT_COMMAND`, retry-once off; the `hs_holders` migration (2.2), so W5-1b and W5-4a only write rows | - | common, server | `hs_named_lock_test` (taken, held elsewhere, free-after-reconnect is a loss when retake is off). `dbcore_session_test` against a test schema: `KILL` the connection, run a query, `@@innodb_lock_wait_timeout` is still 2. Live: `hs_holders` exists after a boot with the migration |
| W5-1b | World standby and boot reorder (3.2), watchdog thread, main-loop deadline check, write gate, all behind `world.leader.fence` (false: log only, 3.3), world `hs_holders` rows with connection ids, standby `KILL CONNECTION` after 8 s, the world epoch increment in `hs_counters` (3.5), the same-machine kill of an old leader (11.2), bind retry, fenced marker, `EQTime` save every 60 s, world main connection timeouts. **Not here:** `world.hello` and `world.handover` travel on HsCluster, so they are W5-3's | W5-1a, W5-2 | server | `world_leader_test` with a fake monotonic clock (gate closes at 5 s; kill never before 8 s; main-loop check fences before processing; with `fence` false the same cases log and do not exit). Live, with `world.leader.fence` set true for the test: two worlds in the control container started by hand; kill -9 the leader → standby leads in under 2 s + boot, with `world_epoch` one higher; `kill -STOP` the leader for 30 s with the `EQTime` save and a player event log flush due, `kill -CONT` → it is already gone (killed by the new leader, 11.2) or exits 75, and no row in `eqtime` or `player_event_logs` has a write time after the new leader's lock time from the old pid (general log on the test DB). With `fence` false: `docker pause` the DB for 6 s → one "would fence" line and world keeps running. **Re-run later:** the epoch in `world.hello` by W5-3; `proc.exit` code 75 under hs-node by D5-4b; handover with players in zones by D5-5 |
| W5-2 | `hs_counters`, group and raid ids from the DB (4.4 step 2), seeding | - | server | `hs_counters_test` (ranges never overlap across two simulated worlds; seed from existing rows). Live: group in a zone, restart world, form a second group, ids differ |
| W5-4a | `hs_character_online` (token, transit, `session_id`, `unit_seq`, `save_seq`), zone `hs_holders` rows and heartbeat, async acquire on the lease worker with `CLIENT_LEASE_PENDING`, the ghost hand-over, release and transit, reconcile, `MoveLeases` returning the moved set, the lease's `session_id` taken from C5-1's `hailstone_session` in `ServerZoneIncomingClient_Struct` (world draws it per world login, client-resume.md 5.2). The table `hs_holders` is W5-1a's. `Hailstorm:LeaseMode` 1 (shadow) then 2 | W5-1a, C5-1 | server | `character_lease_test` (acquire free/dead/live/transit; ghost re-entry in the same zone, then the old `~Client` release runs, and the new lease survives; release with a wrong token is a no-op; reconcile removes a lease of an unloaded character and keeps a pending one; `MoveLeases` returns exactly the moved pairs). Live: world log shows `hailstone_session` equal to the lease's `session_id` for each zone-in; (a) log in from a second client while the first is in game → the first is dropped, the second enters; (b) a contended acquire (old session held by a paused host) does not stall the zone tick (tick time in the log stays flat) and the entering player is refused after 5 s, not kicked; (c) `docker pause` the DB during a logout, unpause → the character can log in within 10 s **Built** (5.9): live checks `utils/world_ha/smoke/leases.sh`, run by the integrator |
| W5-3 | `ServerOP_HsCluster` and its envelope; `world.hello` (world sends it first on every host connection with the epoch from W5-1b; hosts keep the highest epoch, read `hs_counters.world_epoch` at start, and close a lower one); both sides of `world.handover` (world: on hs-control's `world.handover`, send it to every host, `RELEASE_LOCK`, exit 0; host: hold world-bound messages until the next `world.hello`); `zone.resync` with `eq_clock`, `world.resync_done`, zone refresh of cross-zone groups and raids, DZ status recompute, guild online re-mark, held `GetWorldTime` | W5-1b, W5-2, W5-4a | server | `hs_cluster_protocol_test` (envelope, size checks, lower epoch rejected, handover order). Live: W5-0's scenario: everything in it still works after a world kill, and `#time` did not go back; a world started with a hand-lowered epoch is refused by the zones (log line) |
| W5-4b | World side of leases: `cluster.warm_boot` (false keeps today's clears) and the warm/cold decision (4.1), grace and online set (4.2), precise clears at the end of the resync wait, the bazaar link-loss rule, `EnterWorld` intents applied by the zone and the `mailkey` change (5.6), delete check, housekeeping | W5-3, W5-4a | server | `world_clears_test` against a test schema (stale leases inside the grace are kept; transit counts; cold only on the flag or an empty cluster). Live, with `cluster.warm_boot` true: (a) zone with 2 grouped players, kill world → groups and bazaar listing survive; (b) `docker pause` the DB for 20 s, unpause → world restarts warm, groups and bazaar listings survive; (c) **re-run by S5-20**, which brings planned moves and takeover: trader in the bazaar, planned move of the bazaar, then kill -9 of its host → the listing is still there; (d) delete at character select a character that is in game → refused; (e) "go home" at character select while the old session is still saving → the character lands at bind and its chat works; with the flag false, a world restart clears as today |
| W5-5a | **Merged into zone-hosts.md H5-3c** (step5-plan.md): per-thread connections come from `thread_local` `database` objects; the init command is W5-1a's. `dbcore_thread_test` moves to H5-3c | - | - | - |
| W5-5b | **Built (6.9).** Units, `Hailstorm:UnitMode` 1: lazy begin, per-action dispatch points (6.2), nesting for strict and non-strict calls, DDL refusal, the step 5 tables as migrations, add-on budget stop fails the unit, quest-time measurement | W5-1b | server | `db_unit_test` against a test schema: lazy begin; nothing begun for read-only units; nested strict and non-strict begin/commit become no-ops; corpse creation (`zone/corpse.cpp:376-409`) and the three fellowship operations commit inside a unit; an add-on `CREATE TABLE` inside a begun unit is refused and the unit rolls back; `CALL` and comment-prefixed writes detected. Live: 30 bots for an hour, no unit failures in the log; quest time inside units reported |
| W5-5c | **Built (6.10).** Fence at commit on leases with tokens (6.4), the zone-epoch hook for zone-state, `UnitMode` 2 | W5-5b, W5-4a | server | `db_unit_fence_test`: a fence failure rolls back every write of that unit; in a tick with five autosaves where one character's lease was moved away, the other four commit. Live: 1,000 scripted trades with a kill -9 of the zone at a random moment → item count over both characters constant |
| LOAD | **Built (6.11).** 30 throwaway load accounts and characters and a GM (`utils/world_ha/load_setup.sh`), placed for W5-5b's hour and W5-5c's trades; W5-5c's item check counts food and drink eaten by hunger as eaten, not lost | W5-0 (its setup helpers) | test only | `load_setup.sh self-test`, `w5_5c_trades.sh self-test`. Live: the integrator's W5-5b hour (`UnitMode` 1) and W5-5c run (`UnitMode` 2, kill -9), `UnitMode` back to 0 |
| W5-5d | Poison (DB-layer set, `Touch` refusal, `Save` no-op, retire for ghosts), audit to `hs_audit_log` after rollback, the raw-write audit (6.5), `UnitMode` 3; the busy refusal (question 4); the corpse-save unit (wave 5's bug). **Built (6.12)** | W5-5c, M2 (`hs_audit_log`) | server | `db_unit_poison_test`: after poison, `SaveInventory` and `SaveCharacterCurrency` for that character write nothing; the partner's writes in the same unit commit. Live: a trade with the DB paused mid-click (`docker pause hailstorm-db` in the trade window), unpause → both kicked, their `OnDisconnect` runs, and neither inventory nor the money changed from before the trade; one `hs_audit_log` row |
| W5-6 | **Built (7.1).** Save policy: autosave 45 s with jitter and the `rule_values` migration, `MarkSaveNow`, `Character:SaveOnQuestReward`, AA purchase and refund save, pet give in one unit, merchant buy room check before payment | W5-5b | server | `save_policy_test` (dirty flag runs one save per unit). Live: buy with full bags keeps the money; buy an AA and kill -9 the zone at once → points spent after login; hand-in reward exp present after kill -9; save durations from the log with 30 bots |
| W5-7 | **Built (Wave 18).** Crash-window integration with zone-state: R-W1-R-W3 checked on `hs_zone_effects`, retention to the oldest kept copy | W5-5d, S5-12, S5-20, S5-21 | server + test | Live: loot an item, kill -9 the host within 200 ms (the probe's existing `loot` verb; a test quest's `EVENT_LOOT` handler writes a marker line to the zone log and the test script runs `kill -9` when it sees it, so no new probe verb is needed), backup restores → the corpse does not have the item, the player does. Live: loot, let two full copies be taken, crash twice so the ladder restores the older copy → the item is not on the corpse |
| W5-8 (built) | `[login] addresses` policy key and validation; two loginservers on the test server | N8a (policy) | server | `client_policy_test` fixtures for the key. Live: second loginserver with world listener 5996/tcp (inside the container) and client port 5997/udp (published in compose); a client whose profile points at 5997 logs in through it (`utils/world_ha/login2/login2_check.sh`). **Re-run by W5-8c:** with C-W1, stop the first loginserver → login succeeds through the second |
| W5-8c | Client C-W1: `alt_hosts` from the policy with the domain limit and the confirm dialog, typed entries, tried in order; token cache across them | owner approval (question 2), W5-8 | client | client unit tests (profile round trip, order, a policy entry outside the domain needs confirmation, empty on a stock server); live against the hts stock server (192.0.2.11): login unchanged |
| W5-9 | **Built (wave 14; "W5-9 as built").** Chat check: UCS under hs-node, its address the control address; world's relay hold for UCS-bound messages; `hs-ucs-probe` | D5-4b | test + config | `hs_ucs_relay_test`. Live (`utils/world_ha/smoke/w5_9_chat.sh`): chat across a world handover (needs D5-5's `hsctl world handover`); restart UCS → chat back within 15 s; record whether channels are joined again (section 15) |
| W5-10 | keepalived templates and `hs-node leader-check world`; the runbook | W5-1b, D5-4a | ops | Script tests for `leader-check` (exit codes from the holder row). Live: needs a second machine, so deferred until one exists; the harness (11.2) is what W5-1b tests |

**W5-1a as built.**

- `common/hs_named_lock.{h,cpp}`: `hs::db::NamedLock(db, name, retake_when_free)` with `Take` (`GET_LOCK(name, 0),
  CONNECTION_ID()`, keeping the session id for `hs_holders.lock_conn_id`), `Check`, `Release`; results `Taken`,
  `HeldElsewhere`, `Lost` (free, flag off, and this lock had taken it since its last `Release`; sticky until a new
  `Take`), `Free` (free, flag off, never taken or released: a standby's answer, `Take` decides) and `Error` (a failed
  query, the flag-on retake's `GET_LOCK` included, changes nothing; the caller's deadline decides). Lock names are checked (letters, digits, `_`) before they reach SQL. hs-control's
  `hs-control/instance_lock.{h,cpp}` are gone; hs-control uses `NamedLock` with the flag on.
- `DBcoreOptions` (`common/dbcore.h`), set with `DBcore::SetOptions` before connecting: connect, read and write
  timeouts, `init_command` and `retry_once`. They are applied in `DBcore::Open` before every `mysql_real_connect`, so
  a reconnect gets them again. Three presets carry section 13's numbers: `LockConnection()` (3/3/3 s since wave 14, 3/1/1 s before,
  `wait_timeout = 10`, no retry), `WorldMain()` (10 s read and write), `ZoneUnits()`
  (`innodb_lock_wait_timeout = 2`). **Deviation:** W5-1a wires none of them into a process. Every connection runs as
  before until its owner sets a preset: W5-1b the world ones, W5-5b/H5-3c the zone one. Setting the zone's 2 s lock
  wait now would change behaviour by default, before units exist.
- `DBcore`'s `MYSQL` handle is now DBcore's own block (`new MYSQL` + `mysql_init`, `delete` after `mysql_close` in
  the destructor). Before, `mysql_init(nullptr)` let the library own it, so the reconnect after an error
  (`mysql_close` then `mysql_init` on the same pointer) freed the handle and went on using the freed block. That was
  an old bug, but W5-1a's reconnects (1 s read timeout, `wait_timeout` 10, the watchdog of W5-1b) make the path
  routine. `SetMySQL` now releases the sharer's own unused handle instead of leaking it.
- Custom migration `2026_12_13_hs_holders` (custom version 16, fixed at the wave 1 merge), player DB, as 5.1.
- Tests: `tests/hs_named_lock_test.h` (scripted connection: taken, held elsewhere, error, `Lost` without a retake
  when the flag is off, `Free` for a lock never held or released, a failed retake changes nothing, retake when on,
  release, names; the presets; the migration entry; the handle's address and ownership across failed reconnects to a
  closed port). `tests/dbcore_session_test.h` is the design's `dbcore_session_test`; it needs a DB, so it is added
  to the run only with `HS_TEST_DB=1` (the normal unit run prints "skipped" and does not count it). It connects to
  eqemu_config.json's DB server with no default schema, since it uses no table; `HS_TEST_DB_SCHEMA` selects a test
  schema instead. Its `PauseTest` is added only under the smoke script. Live: `utils/cluster/smoke/w5_1a_db_pause.sh`
  (the session tests, then a paused DB container: each call returns within 7 s and the connection comes back with
  its init command) and `utils/cluster/smoke/w5_1a_holders.sh` (the table after a boot, in the player schema only).
- The reconnect after a killed session: DBcore's retry-once reopens only on "gone away" (2006). On "lost" (2013) the
  retried query runs on the same dead handle and fails, and the next query reopens. That is today's behaviour and is
  kept (a retried write whose answer was lost may already have committed); the tests allow that one failed query.

**W5-1b as built.**

- `common/hs_world_leader.{h,cpp}`: the logic without threads, clocks or SQL. `Config` / `ParseConfig` (the
  `world.leader` block of 2.3; a key of the wrong type or range keeps its default with a warning, and `kill_after_ms`
  and `lock_session_timeout_s` must both be above `fence_ms`, else the three keep their defaults). `Deadline` holds
  `last_ok` (atomic) and makes the decision: `Check(where)` for the watchdog thread, the main loop and the write gate,
  `Fail(reason)` for the other reasons; with the fence off, one "would fence" line per episode (until the next good
  ping). `Watchdog::Step` is the pinger thread's work (3.2 steps 3-4, 3.3's ping, 3.4's stale-heartbeat kill, 3.5,
  11.2). `DbStore` uses the lock session for leadership operations and a separate session for heartbeat writes. `KillSameMachineLeader`, `ParseProcStat` (field 22 counted after
  the last `)`), `WaitForPort`, the fenced marker.
- `world/world_leader.{h,cpp}`: the lock connection (its own `Database`, `DBcoreOptions::LockConnection()` with
  `wait_timeout` from `lock_session_timeout_s`), the pinger thread and the deadline thread (it never queries), the
  write gate, and the fencer (marker `run/<holder_id>.fenced` under the server folder, one stderr line, `_exit(75)`).
  `world/main.cpp`: `Start`, then `WaitForLeadership` before anything shared (`WithdrawBootVersion`, login servers,
  DB connections, migrations, ports all moved after it); the port wait; `CheckMainLoop` at the top of every
  iteration; `EQTime` saved every 60 s; `Stop` (release, role 0) after an orderly shutdown and on every early exit
  after the lock (boot failure, port still taken with the fence off), so no thread outlives `main`.
  Both watchdog threads call `EQEmuLogSys::MarkWorkerThread()`: their log lines go to the console and the file only,
  never through the GMSay, Discord or console hooks, which reach the zone list and servertalk connections of the
  main thread.
- **The dispatch gate** (`common/event/event_loop.{h,cpp}`, `EQ::SetDispatchGate` / `EQ::DispatchAllowed`): libuv
  runs a resumed process's I/O callbacks in its poll phase, before any timer, so a check in the main loop's timer
  alone comes after the first zone or client packets. World sets the same deadline check as a gate asked at the
  start of every event-loop callback that can make the process act: `EQ::Timer`, the TCP read callback (servertalk,
  console, login), the UDP receive and timer callbacks of the reliable stream (clients), and the end of a queued
  `EQ::Task`. This is 3.3's "top of every iteration, before any processing", for packets as well as statements.
- **A refused check waits for the exit:** once one thread has started to fence, the write gate, the dispatch gate
  and the main-loop check on any other thread do not return; they sleep until the fencing thread's `_exit(75)` (and
  make that exit themselves after 10 s). A refused statement is never turned into a query error or, for a prepared
  statement, a throw that could abort the process before the exit 75.
- `common/dbcore.{h,cpp}`: `DBcore::SetQueryGate` / `GateAllows`, asked under the connection's mutex right before
  `mysql_real_query` (so the reconnect-and-retry path is gated too), in `QueryDatabaseMulti`, and in prepared
  statements' execute (`common/mysql_stmt.cpp`, which throws when refused). Re-entry from the gate's own log line is
  not gated again.
- World's main connection gets `DBcoreOptions::WorldMain()` (10 s read and write).
- Tests: `tests/world_leader_test.h` (fake monotonic clock, an in-memory DB two worlds share): the gate closes at
  exactly 5 s; kill -9 of the leader → the standby leads within 1 s with `world_epoch` + 1; a stopped leader is
  killed only after its heartbeat is over 8 s old (its gate closed at least 3 s earlier), then SIGKILLed on the same
  machine; on wake the main-loop check fences before any processing and its pinger sends nothing; a 6 s DB pause with
  the fence off gives one "would fence" line and the world still leads; with it on, fenced at 5 s by the watchdog's
  own check; a holder row taken over fences; tables missing at a first boot; a stale row whose connection does not
  hold the lock is never killed; config, holder ids, `/proc` parsing, the bind wait, the marker, the SQL, the gate.
  Added in review: the leader's lock session ends once with a standby present (one machine: the leader is fenced
  before the standby leads, no kill; two machines with the old pinger stuck: the standby leads only after 8 s, the
  old gate closed 3 s before; fence off: the leader takes the lock back, the standby never leads or kills); kill -9
  on another machine (taken over after 8 s); a second world with the same holder id (refused on one machine, the
  row untouched; taken over after a crash; waited for from another machine); `ProbeHolderProcess`; the dispatch
  gate.
- Live (not yet run): `utils/world_ha/smoke/w5_1b_leader.sh` (`kill`, `stop`, `cont`, `pause`, `clash`; sets
  `world.leader.fence` true from a copy of `hailstorm.json` and restores the file at exit).

Deviations and additions:

- **Holder id per process:** both worlds of the one control container read the same `hailstorm.json`, so the
  environment variable `HS_WORLD_HOLDER_ID` overrides `world.leader.holder_id`; without either it is
  `world-<hostname>`. (D5-5: without the variable, a world that hs-node runs under an entry other than `world` adds
  `-<entry>` from `HS_NODE_NAME`, so the test server's `world-b` is `world-<hostname>-world-b`; a suffix over 32
  characters keeps its first 23 and adds `-` and 8 hex of a hash of the whole name, so two long dev releases' entries
  never share an id; hot-patch-ops.md 8.5.)
- **Step 5 checks the port instead of holding it:** after the lock, world waits (500 ms steps, up to `bind_retry_s`)
  for the servertalk TCP port to be free (`IpUtil::IsPortInUse`), then boots; the listeners themselves still open
  where they did, after the boot work (moving `Listen` before `WorldContentFeed::Boot` would accept zones before world
  can serve them). UDP 9000 is not checked (`UV_UDP_REUSEADDR` binds it anyway); the same-machine kill is what keeps
  two worlds off it. A port still taken after the wait fences (exit 75); with the fence off world exits 1 as before.
- **A free lock is not enough to lead (3.4 path 1, changed in review).** The lock connection's 1 s read timeout
  (W5-1a), a TCP reset or a DB restart can end the leader's lock session while the leader runs on with its gate open
  until `last_ok + fence_ms`. So a standby does not even try `GET_LOCK` while another world's leader row has
  heartbeated within `kill_after_ms` (by the DB clock), unless `/proc` shows that process gone (same machine: no
  such pid, a zombie, or another start time). The leader whose session ended finds the lock `Lost` at its next ping
  and fences (fence on), so on one machine the standby leads right after that exit; across machines it waits until
  the old row is `kill_after_ms` old, by when the old gate has been closed for 3 s (the same rule as path 2). Cost: a
  kill -9 of a leader on another machine is taken over after about `kill_after_ms` (8 s) instead of at once; on the
  same machine, and after an orderly shutdown (role 0), nothing changes. The heartbeat is written only by a ping that
  found the lock ours, so a leader whose lock is gone does not look alive. If the standby's own row is written and
  the leader query fails, it waits for the next try; before its row exists (a first boot before the migrations) no
  leader row can exist either and it goes on.
- **Fence off and a free lock:** the leader logs "would fence" and takes the lock again at its next ping, so a
  standby cannot lead beside it: the standby holds back while the leader's row is fresh (above), so a one-off end of
  the lock session neither moves the lead nor gets a healthy leader SIGKILLed. A lock held by another world is logged
  and the process runs on, as the fence-off setting says.
- **One holder id, one process:** before its first `hs_holders` write a standby reads the row of its own holder id.
  A row (role 1 or 2) whose process runs on this machine (same pid and start time, or a live pid with no start time)
  makes it refuse: it logs why and world exits 1, and the running world's row is left alone (before this, a second
  `./bin/world` on one host overwrote the leader's row and got the leader fenced for "row taken over"). A row from
  another machine whose heartbeat is within `kill_after_ms` makes it wait (logged once) until it is older; a row of
  a process gone is taken over as before.
- **Which leader a standby may KILL:** only the role-1 row whose `lock_conn_id` is the lock's current holder
  (`IS_USED_LOCK`), and only when that row's heartbeat is over `kill_after_ms` old. A stale row of a world long gone
  names connection ids that may be reused, and a new leader whose row is not written yet is not judged.
- **Rows:** the new leader sets other world rows with role 1 to role 0 after the same-machine kill. An orderly
  shutdown releases the lock and sets role 0. `hs_holders.epoch` is the `holder_epoch` counter (5.1); `world_epoch` is
  logged and kept in memory for W5-3's `world.hello`. On a first boot whose migrations have not made `hs_holders` and
  `hs_counters` yet, the lock still works; the row and the epoch are written by the first ping after the migrations.
- **Migrations** run on a connection of their own without the main connection's 10 s timeouts (a long `ALTER` sends
  nothing back for longer than that).
- **The main connection's id** is refreshed every `INTERSERVER_TIMER` (a reconnect changes it).
- **A standby logs to the console only:** file logs start with the boot (`DatabaseLoadRoutines` reads the log
  settings from the DB), which is after the lock. The live script keeps each world's output.
- Not done here: section 14's check that `WorldContentFeed::Boot` on a takeover reuses the published version (needs
  the live run with zones up); the measured takeover boot time (the live script reports it, 13's "to measure").

**W5-3 as built (live test not yet run).**

- `common/hs_cluster.{h,cpp}`: the HSCL envelope (2.1; the same layout as THSC, its own magic, exact size and 1 MiB
  checks), `ServerOP_HsCluster` 0x47C8, and the ops' JSON: `world.hello`, `zone.resync` (4.4 step 3, with limits:
  4000 players, 4000 groups or raids, 6 group and 72 raid members), `world.resync_done`, `world.handover`. The pure
  `zone.reload.result` is also an HSCL op: a direct zone-server receipt with epoch, assigned server id, type, exact
  covered generations and outcome. World validates the current epoch and source connection, then logs the receipt; it
  does not yet persist or aggregate outcomes for hs-control. The pure parts: `EpochRecord` (the host's highest world
  epoch, one per process, atomic), `HandoverHold`, `ResyncWait`,
  `ClockVote`, the guild online SQL, `DecideHandover` and `RunHandover` (the steps' order).
- World (`world/world_cluster.{h,cpp}`): `ZSList::Add` sends `world.hello` before anything else (before the group
  ids). `zone.resync` is kept per zone server (for W5-4b's online set). The resync wait starts at world's first main
  loop pass as leader and ends when every connected zone server that runs a zone has resynced and 3 s have passed,
  or at 10 s. Until then `ServerOP_GetWorldTime` is held; at the end world adopts the clock most zones reported
  (`ClockVote`: one vote per zone and instance, so a zone that reconnects under a new zone server id counts once; a
  tie to the first reported) if it differs from its own and saves it. When it adopted a clock, or the zones reported
  more than one, it sends `ServerOP_SyncWorldTime` to every zone (which also answers the held requests; a zone with
  a localized time ignores it as it ignores every sync); otherwise it answers the held requests only. It marks
  `guild_members.online = 1` for every reported player with a guild (rows that were 0), recomputes every DZ's member
  statuses, and sends `world.resync_done` to each resynced zone. A resync after the wait is answered at once (its
  players re-marked and DZs recomputed when it reports players).
- `world.handover` on the HsControl link (`world/world_control_link.cpp` passes it on): refused (status 1,
  `"result": "refused"`) when this world does not lead, a handover runs already, or no standby world row
  (`hs_holders`, role 2) heartbeated within 5 s, unless the request has `"force": true`. Otherwise, in this order
  (`RunHandover`): `world.handover` goes to every zone server (and, after its hello, to one that connects
  meanwhile), and world keeps running and taking the zones' messages for 250 ms, so what a zone sent before it read
  `world.handover` (a zoning request, a tell, a player event) is handled rather than lost (R-W4); then world's main
  loop stops and zone and hs-control messages are ignored; the EQ time is saved and the queued player event logs are
  written (`PlayerEventLogs::Flush`, whatever the batch timer says; skipped when QS records them);
  `WorldLeader::Stop` (`RELEASE_LOCK`, role 0) and the reply `"result": "done"` with the host count; after 100 ms
  more `_exit(0)`. There is no orderly shutdown: `ZSList::KillAll` would stop the zones. `ZSList::Remove` does not
  clear the bazaar's rows once the handover has begun.
- Zone (`zone/worldserver.cpp`): `hs_counters.world_epoch` seeds the record at start. A `world.hello` below the record
  (or with epoch 0 once the record is above 0) is refused: logged, every later message on that connection ignored, the
  link closed and tried again after 5 s (`ServertalkClient::Close`, the D5-2a refusal delay). An accepted hello sets
  the zone server id (below), then the zone sends `zone.resync` if it runs a zone; a zone process that loads its zone
  after the hello (a launcher boot, a player's zone-in) sends it once the zone is up, so world's wait does not run to
  10 s for a zone that could not answer. The clock goes in only when the zone has world's time (none while it waits
  for it, none while its time is localized by `#time` without updating world). On `world.handover` the zone holds
  every message `WorldServer::SendPacket` would send (in order, up to 4 MiB; more is dropped and logged) until the next
  accepted hello, then sends them after the who list; with no accepted hello within `hold_ms` (10 s) they are dropped
  and logged. The new connection's registration (`OnConnected`), the who list and the resync are never held. On
  `world.resync_done` the zone reads again from the DB each group and raid with a member outside the zone that still
  has rows (a group's main tank, assist and puller roles are set again from their names afterwards, since
  `Group::LearnMembers` clears every member's role bits), and sends its LFP entries again.
- **The zone server id (the wave 3 finding).** A zone learnt world's id for its connection only from
  `ServerOP_ZoneBootup`, so a zone that outlived a world restart kept the old world's id and its local `#reload quest`
  named a zone server the new world did not have (or another zone): the reload went nowhere and the quest store
  suites failed until the zones restarted. `world.hello` and `world.resync_done` now carry `zone_server_id`, and
  `WorldServer::SendReload` uses it. Zones booted by a player's zone-in (no `ZoneBootup`) had id 0, which made a
  local reload global; they now name themselves too.
- Tests: `tests/hs_cluster_protocol_test.h` (envelope and size checks, hello, lower and zero epochs refused, a
  restarted host seeded, the record from several threads, the hold's order, cap and deadline, resync round trip and
  limits, the wait, the clock vote (one vote per zone), the guild SQL, the handover's refusals and its order: hosts
  told first and world still running until 250 ms later, then stop, save, release, the reply after the release, exit
  0 last). Live: `utils/world_ha/smoke/w5_3_cluster.sh` (`restart`,
  `store`, `lowepoch`).

Deviations and additions:

- `zone_server_id` in `world.hello` and `world.resync_done` (above). `warm` is always false until W5-4b (W5-4b: it is
  this boot's decision).
- **Which zones world waits for:** until H5-7's `hs_zone_placement`, the zone servers connected at the time that run
  a zone, with a 3 s minimum so reconnecting zones show up. The grace period of 4.2 is W5-4b's, which also runs the
  precise clears at the end of this wait.
- **Groups and raids without rows are kept as they are.** While `cluster.warm_boot` is false (W5-4b) world's boot
  still clears the group and raid tables; reading them again would empty every cross-zone group, so the refresh
  skips a group or raid that has no rows. The guild online re-mark runs on every boot: it repairs today's
  `ClearGuildOnlineStatus` for the players the zones report.
- **Epoch 0** (a world whose `hs_counters` row was not taken yet): accepted only by a host whose record is still 0.
- **A world without `world.hello`** (a build before W5-3) is talked to as before; a hold then runs out after 10 s.
- `SERVERTALK_VERSION` is not bumped: `ServerOP_HsCluster` is a new opcode that an older peer ignores, and no struct
  changed.
- The live handover needs hs-control's side (`POST world/handover`, `hsctl world handover`, D5-5, built: hot-patch-ops.md
  8.5, live test `utils/node/live-d5-5.sh`); here it is unit-tested only. D5-5 adds the `world_handover` mark to the
  handover's `SaveState` (R-W3). Each zone process is its own host until zone hosts (H5-5c adds H's ops and the `ZoneHost`
  identity on this link).

**W5-9 as built (live run by the integrator).**

- **The gap found.** After a handover (or any world start) the zones reconnect and send what they held for the old
  world (W5-3's hold). A quest's `eq.send_mail` (`ServerOP_UCSMailMessage`), a relayed chat line
  (`ChatChannel_UCSRelay`) or a Discord player event that reached the new world before UCS had reconnected was
  dropped (`UCSConnection::SendPacket` with no connection); the zones and UCS reconnect in no set order.
- **World's relay hold** (`common/hs_ucs.{h,cpp}` `RelayHold`, used by `world/ucs.cpp`): opened when world's
  servertalk listener starts and again when its UCS link is lost; UCS-bound messages with no link are kept in order,
  at most 10 s from the opening and 1 MiB (past either they are dropped and counted); when UCS identifies, they are
  sent before anything else and world logs `UCS link up [N] ms after the hold opened; sent [M] message(s) held for
  it`. With no link and no open hold a message is dropped as before, with one warning a minute at most (a server with
  no UCS at all). Also: `UCSConnection::IsConnected` and the UCS link-removed handler no longer dereference a null
  connection (a Discord message, or a second UCS dropping first, crashed world).
- **UCS** logs `Connected to world at [host:port]` on every link-up (the line the check times).
- **`hs-ucs-probe`** (`ucs/probe/`, a test tool built with the server): a headless chat client. It logs in to UCS as
  a character (the `SOE.EQ.<short>.<name>` mailbox, connection type `G`, an 8-digit key), then runs `join`, `say`,
  `mail`, `cmd` and `wait` lines from stdin and prints `UP`, `LOGIN ok`, `SENT`, `RECV channel= from= text=`,
  `DOWN` and a `SUMMARY`; it never reconnects, so a `DOWN` is what a check sees. `--db-key IP KEY` prints the
  `character_data.mailkey` value for `Chat:EnableMailKeyIPVerification`; `--self-test MAIL_OPCODES_CONF` runs it
  against a chat stream set up as UCS's on a loopback port (no UCS, no DB).
- **The wiring** (`hs::ucs::UcsLink`, which `UCSConnection` drives): `Listening` right after world's listener starts,
  `LinkUp` in `SetConnection` (held messages sent in order before it returns, so before `UpdateUCSServerAvailable`
  and before any later message), `LinkLost` on the lost link (the hold opens again), `Offer` in `SendPacket`. The link
  and its hold are main-thread only; `SendPacket` refuses (and logs) a message from a marked worker thread. None
  sends today: the Discord log hook runs for zones only and skips worker threads (`EQEmuLogSys`).
- **Live** (`utils/world_ha/smoke/w5_9_chat.sh`, parts `config handover restart manual`): the config checks; two
  probes on the load characters across `hsctl world handover` (4 channel lines and a UCS mail, the links never down,
  UCS on the new leader within 15 s, target 5 s; the new leader's `UCS link up ... held for it` line and no
  `Dropped ... for UCS` line are required; with `ZONE_UCS` a zone's world-routed mail sent during the handover must
  be stored). Channel lines and the probes' mail go client to UCS and never through world, so only `ZONE_UCS` sends
  through the hold end to end. UCS restarted in place (links down, UCS back on world, world's hold opened again on the
  lost link, a fresh pair chats within 15 s); the in-game steps for the client's own retry and channel rejoin.
- **Deviations.** (1) A server change and a test tool where the design planned a live test only (above). (2) Tells
  are not part of this check: a `/tell` travels zone→world→zone and is D5-5's live case. (3) The zones' `UCS
  available` broadcast when UCS joins the new world is left as stock: each zone sends `OP_SetChatServer` again to its
  clients, which a connected Hailstone client ignores (`GameConnection::update_chat_server` reconnects only when the
  details differ or it has no link).
- Tests: `tests/hs_ucs_relay_test.h` (a linked offer sends; no hold drops and counts; the handover order kept, binary
  bodies whole; the 10 s deadline, also at a late release and a late reopen; reopening keeps the held and moves the
  deadline; the 1 MiB cap; `UcsLink`: listen then link up sends the held ones in order before later ones, a lost link
  holds again and sends nothing to the old link, no hold drops as before, a link later than the hold sends nothing
  stale; the login body read as UCS reads it; the key prefix of an address; the channel and general message decode).

**W5-10 as built (templates; live test later).**

- `hs-node leader-check world` (`hs-node/leader_check.{h,cpp}`, in `hs_node_lib`): reads every world row
  (`kind = 1`) with its heartbeat age by the DB clock, on a connection of its own with 1 s connect, read and write
  timeouts and no retry, from `eqemu_config.json`'s player DB (`--server DIR`, default the current folder; `--db
  HOST[:PORT]` overrides the address). Exit 0 only when a local row has role 1, a heartbeat under `--max-age-ms`
  (3000) old and, where `/proc` can see it, a live process with the row's start time (`ProbeHolderProcess`, so a
  kill -9 shows at once instead of 3 s later). Otherwise 1 (local rows, none leading), 3 (a local leader row stale or
  its process gone), 4 (no local row), 5 (cannot check), 2 (usage); step5-plan.md 1.10. One line to stdout, no log
  lines, no password.
- **"Local"** is decided by the rows' `machine` (world writes `gethostname()`), default this host's name, or
  `--machine NAME`; `--holder ID` (repeatable) picks rows by holder id instead. `--proc auto` (default) probes
  `/proc` only for rows whose machine is this host (the check runs in the world's container), `on` always, `off`
  never (the keepalived container, which does not share the control container's pid namespace: a SIGKILL of that
  namespace would leave the address behind).
- Templates in `utils/world_ha/keepalived/`: `keepalived.conf.in` (11.1: `BACKUP` + `nopreempt` everywhere,
  `interval 1`, `fall 2`, `rise 1`, plus `init_fail`, gratuitous ARP, optional unicast peers), the track script
  `hs-leader-check` (runs hs-node directly or through `docker exec` into the control container; settings from
  `leader-check.env`, read as data; `timeout` 2 s), the notify script `hs-keepalived-notify` (syslog and
  `/run/hs-keepalived/state`), `compose-keepalived.yml.in` (keepalived as a control-stack container, own pid
  namespace, removes a leftover address before it starts), `hs-vip-cleanup.conf.in` (the same for keepalived on the
  host, a systemd drop-in), `render.sh` (checks every value, renders one machine's files; no address label for
  interface names over 12 characters, as a label must fit 15) and `keepalived.env.example`. The runbook is
  [runbook-world-ha.md](runbook-world-ha.md).
- Tests: `tests/leader_check_test.h` (arguments, the query, every exit code from rows: role, age at the 3 s edge,
  `/proc` gone, reused pid, zombie, stopped, the takeover moment with two role-1 rows, holder and machine filters; the
  real binary without a DB: usage, no config, a refused DB with the password kept out of the output, `--db`);
  `utils/world_ha/keepalived/test-keepalived.sh` (offline: rendering and its refusals, exit codes through the check
  script with stubs, its timeout, the notify script, `keepalived -t` when installed). Live on one machine, not yet
  run: `utils/world_ha/smoke/w5_10_leader_check.sh` (`leader`, `kill`, `stop`, `db`, `wrapper`). The address move
  itself waits for a second machine (D5-15).
- Deviations: none from 11.1. Added: the process probe (a dead leader fails the check before its heartbeat ages),
  `--holder`/`--machine`/`--db`/`--proc` for a keepalived outside the control container, and `init_fail`. Not
  verified: keepalived in a container with host networking (way B of the runbook, not to be used before D5-15), and
  which of hot-patch-ops.md 10.3's two publishing choices works (D5-15).
- **Timings with two machines differ from section 12.** A standby on another machine cannot probe the old leader's
  `/proc`, so `LiveLeaderBlocks` holds it back until the old row is `kill_after_ms` (8 s) old even after a plain
  crash (row 1's "within 1 s" is the same-machine case). keepalived then waits `master_down_interval` (about 3.6 s at
  `advert_int 1`) after the new machine's check passes, as that machine was in FAULT when the old one's priority-0
  advert came. The address moves about 12-14 s after the failure, so D5-15's "within 10 s" target cannot be met as
  designed; D5-15 measures it and tries a shorter `advert_int` (VRRPv3) and `kill_after_ms`
  (runbook-world-ha.md 1).

**Order** (step5-plan.md section 3 is the landing order). W5-0 first. W5-1a, W5-2 in parallel (W5-1a also makes
`hs_holders`). Then W5-1b and W5-4a in parallel (world, zone leases); W5-4a also needs C5-1's struct field. W5-5b
after W5-1b (both touch `DBcore::QueryDatabase`). W5-3 after W5-1b, W5-2 and W5-4a, then W5-4b. W5-5c after W5-5b
and W5-4a, then W5-5d. W5-6 after W5-5b. W5-7 waits for zone-state's `hs_zone_effects` and takeover. There is no
cycle: the lease table (W5-4a) comes before the fence that uses it (W5-5c), and the release is a plain statement
until units exist.

**Append-only hot spots:** `common/servertalk.h`, `common/ruletypes.h`, `tests/main.cpp`, `tests/CMakeLists.txt`.
**Real hot spots** (step5-plan.md 3.1 lists every editor and keeps one heavy edit per wave):
`zone/client_packet.cpp` (W5-4a the zone-in split, W5-5b units in `Client::HandlePacket`, W5-6 the merchant fix),
`zone/worldserver.cpp` (W5-5b units around `HandleMessage`, W5-3 `world.hello` and `zone.resync`),
`world/zonelist.cpp` (W5-4b in `ZSList::Remove`), `common/dbcore.{h,cpp}` (W5-1a options, W5-1b gate, W5-5b units,
W5-5c fence, and zone-hosts.md H5-3c and H5-4c).

---

## 17. Questions for the owner

1. **Autosave interval.** 45 s (proposed), or another value in your 30-60 s range? Items and coin are saved per
   action whatever this is. The interval only bounds exp and position lost when no copy can be used.
   *Recommendation: 45 s.*
2. **Login when the login address is down: a client list (C-W1), or the floating IP only?** Two views.
   - This design: a login address list from the server's policy, tried in order (the plan's line "a list of login
     addresses the client tries in order"). It helps when a login host is down and no floating IP covers it. Costs: a
     client change; a server could point the client's password at another host, so policy entries are limited to the
     profile's domain or confirmed by the user once; and a profile that never connected has no list yet, so the
     first login after an install gets no help unless the user types the addresses. No change against stock servers.
   - hot-patch-ops.md 8.3: with a floating IP for login, the client needs no list at all.
   *Recommendation: floating IP first (no client change, covers every profile); approve C-W1 with the limits above
   for later, so a server without a floating IP or with login in two places can use it.*
3. **A second login while the old session can't be reached:** wait 5 s, then refuse with "still logged in
   elsewhere" (proposed), or let the new login win after the wait? Letting it win means the old session could still
   be saving somewhere unknown. *Recommendation: refuse; the fence makes waiting safe, and it lasts at most until
   the holder is declared dead (15 s).*
4. **A failed save kicks the player who acted** (trade, loot, buy at the moment the DB fails). Accept, or would you
   rather refuse item actions with a message while the DB is unhealthy, and kick only if a unit fails anyway?
   *Recommendation: add the refusal. When the last heartbeat failed, zones refuse loot, trade and merchants with
   "The server is busy, try again in a moment", and units are the backstop.*
5. **NPC deaths in the crash window.** *Settled, not asked* (step5-plan.md): both designs record them, as
   `hs_zone_effects` kind 4 in the unit that commits the death (zone-state.md 10.1).
6. **World failover time:** 5 s fence and 8 s kill give about 8 s plus boot of world outage after a machine dies or
   freezes (about 1 s plus boot after a plain crash). Shorter settings (3 s and 5 s) risk fencing on a slow DB
   moment. Keep 5/8? *Recommendation: keep 5/8 until the DB replica is in place.*
7. **Cold start only on command.** A world boots warm unless started with `hsctl cluster cold-start` or the cluster
   is empty (4.1), so world never again clears merchant stock, groups and bazaar listings by itself. Today's
   `World:ClearTempMerchantlist` then applies only to a cold start. Accept? *Recommendation: yes; a world restart
   should never wipe state that running zones hold.*
