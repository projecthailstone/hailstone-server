# Zone state: saving, loading and moving a running zone

Phase two step 5, area S. This design covers the versioned saving and loading of a running zone's whole state, and
the three kinds of move built on it: planned moves (hot patch, rebalancing, maintenance), continuous copies to the
backup, and crash takeover, with crash-loop protection.

Related designs:

| Doc | What it owns that this design uses |
|---|---|
| [zone-object.md](zone-object.md) | the `Zone` object; per-zone members instead of process globals |
| [zone-hosts.md](zone-hosts.md) | the host process, one thread per zone, the zone inbox and pause (4.3-4.4), crash records and the watchdog (4.7), placement of primaries and backups (6.3), isolation hosts |
| [client-resume.md](client-resume.md) | the player's network session: resume token, reconnect, carry-over, resync and merge in the client. Section 12 is the interface |
| [world-ha.md](world-ha.md) | character online leases (5), units: all-or-nothing writes fenced at commit (6), the save policy (7), `hs_zone_effects` (8.3) |
| [hot-patch-ops.md](hot-patch-ops.md) | releases, the compatibility check (4.4 is this design's format), hs-node, the deploy engine |
| [management.md](management.md) | hs-control: who decides moves, takeovers and crash counts |
| [content-registry.md](content-registry.md) section 15 | the content version a zone runs at, and running buffs' pinned spell data |
| [addons.md](addons.md) | `hs.state` and add-on timers |
| [databases.md](databases.md) | which database each table goes in |

**Status:** S5-1 built (the container library, `common/zone_state/format.{h,cpp}` and `schema.h`, with
`tests/zone_state/tags.lock` and `ZoneStateFormatTest`). S5-2 built (zone-level state; section 16.1 lists what it does
differently from this design). S5-3 built and live-tested (NPC core state; section 16.2).
S5-4 built and unit-tested (NPC combat and AI state; section 16.4; its live test is written, not yet run).
S5-15 built (section 12, "As built in S5-15"). S5-10 built and live-tested (the phase-one systems in section 21, the doors' runtime
changes and the singleton decisions; section 16.3). S5-7 built (quest timers keyed by entity uid, section 18; section
16.5), its live test written and not yet run. S5-11 built, live test written, not yet run (dropped items in
`hs_ground_items`, behind `ZoneState:PersistGroundItems`; section 16.6). S5-5 built and unit-tested (pets, swarm
pets, bots, mercs and bot heal rotations; section 16.7), its live test written and not yet run. S5-6 built and
unit-tested (corpses, beacons, auras, encounters: sections 9 and 12 at 1.2; section 16.8), its live test written and
not yet run. S5-8 built (quest scripts' file-level state; section 16.9). S5-14 built, live test written, not yet run
(world routing per zone owner and epoch; section 16.10). S5-9 built and unit-tested, live test written and not yet
run (encounters carried by function name, section 19 at 1.1; add-on `hs.state` and timers in section 20; section
16.11). S5-12 built and unit-tested (`hs_zone_effects` kinds 1-7; section 16.12), its live tests written. WC built
and unit-tested (world containers' last user by character id: `object_contents.hs_last_user`, custom migration 32,
and section 11 kind 3 at objects 1.2; section 16.13), `zs_effects.sh` extended. S5-16 built and unit-tested (players:
sections 13-17 at 1.0, the `Client` member checklist, players' companions held for their arrival; section 16.14), its
live test written and not yet run. S5-13 built and unit-tested (zone ownership: `hs_zone_owner`, the epoch and the
lease, the self-stop at `Hailstorm:UnitMode` 2 or more, the zone participant's fence; section 16.15), its live tests
written and not yet run. S5-13b built and unit-tested (a lapsed lease is taken again when nobody took the zone; only a
moved row stops it; section 16.16), its live test written and not yet run. DBT built and unit-tested (strict DB
timeouts on a running zone's connections at `Hailstorm:UnitMode` 2 or more, so a zone cut from the DB stops within
about 3 s; section 16.17), its live test written and not yet run. S5-17 built and unit-tested (a planned move between
zone hosts: the state link, a shadow target, the freeze and final, the epoch take, forwarding, the loading-screen
fallback with re-keying by character id, `hsctl cluster move`; section 16.18), its live test written (one account)
and not yet run. Everything else is design.

Plan targets this design must meet (phase two plan, step 5): a planned move is a hitch under a second with the zone
staying loaded; a crash is a 2-3 s freeze where at most the last ~200 ms of NPC actions repeat; a crash costs at most
a few seconds of progress and never a trade or loot; a zone never bounces between hosts.

## 1. Summary

1. One binary format, **HSZS**, holds a zone's whole state as sections of records. Every section has its own schema
   version. Records are tagged fields, so the next build reads the last one and skips what it does not know.
2. Every piece of state is saved in a form that does not depend on the process: timers as their full state with
   milliseconds remaining, other entities as entity id plus a 64-bit uid, content as ids plus the content version. No
   pointer and no process clock value is ever saved.
3. The same stream serves all three moves. A zone sends a full copy once, then a delta every ~200 ms. Every record
   is also re-sent in the background every 5 s, together with each section's list of live uids ("rolling refresh"),
   so a lost update or a lost removal heals. **Departure from the plan:** the plan says "full snapshot every few
   seconds"; this design replaces that periodic full with the rolling refresh (the same freshness, no tick ever pays
   for a whole full) and writes a full to disk on the backup every 30 s. Question 8.
4. **Recovery point.** State the delta producer watches (section 8.2) is at most ~200 ms old in the copy. State it
   does not watch is at most 5 s old (the refresh period). Section 8.3 lists both. Question 8.
5. The backup keeps the records as bytes. A planned move goes to a **shadow zone** on the target: a zone built and
   kept current from the same stream but never ticked, so the freeze only applies one last delta (section 7).
6. Items, money and progress never depend on the copy alone. Every write a zone makes runs in one of world-ha.md's
   units, fenced at commit by the character's online lease and, for zone-owned tables, by the zone's ownership epoch.
   Effects a committed unit had on zone state (loot taken, NPC died, item dropped, a script's reward) are rows in
   `hs_zone_effects` (this design's table, section 10; world-ha.md 8.3 states the rules units keep for it). A takeover applies them, and a
   replayed reward is skipped, so nothing is lost or doubled in the window the copy is behind.
7. Two hosts never run one zone: the zone's ownership row has an epoch and a lease the owner renews; an owner that
   cannot renew stops the zone; every zone-table write checks the epoch.
8. Crashes are counted per zone, from a crash record the crashing or stuck thread leaves. The second crash in a window
   restores an older full copy with the database's facts applied on top, the third loads the zone fresh, the fourth
   keeps it down; bad copies are kept for debugging. Kept copies follow the zone to its new backup.

Nothing here needs the multi-zone host first: saving, loading, planned moves and takeover all work between two of
today's one-zone processes, given the zone inbox and pause from zone-hosts.md H5-4 and world-ha.md's units and
leases. Zone hosts make it denser and faster.

## 2. What exists today

Facts from the code on `phase2/step5-zone-hosts` (which holds all of step 4).

### 2.1 EQEmu's zone suspend state

EQEmu already saves part of a zone at shutdown and loads it at boot:

- `Zone::SaveZoneState` (`zone/zone_save_state.cpp:716-836`) writes rows to `zone_state_spawns` (runtime DB) when
  the rule `Zone:StateSavingOnShutdown` is on (`common/ruletypes.h:420`, default true), from `Zone::Shutdown`
  (`zone/zone.cpp:886-888`). It loads them in the spawn path (`zone/spawn2.cpp:543`).
- Per spawn point it keeps the spawn2 fields, and for a live NPC: HP, mana, endurance, grid and waypoint, position,
  heading, loot (cereal JSON, `zone_save_state.cpp:118-152`), entity variables and buffs (cereal JSON of
  `Buffs_Struct`, `:676-699`).
- It also keeps dynamically spawned NPCs, NPC corpses with their loot and decay time, and zone variables
  (`:755-812`).
- It **skips** pets, swarm pets, bots, mercs, auras, traps and NPC type ids under 100 or 500 (`:758-767`), and keeps
  no hate lists, timers, AI state, doors, objects, ground spawns, trades or Lua state.
- Loading marks NPCs `ResumedFromZoneSuspend` (`:540-543`, `:636`), which keeps their loot from being rolled again
  and their spawn events quiet for 10 s (`zone/npc.cpp:613-615`, `zone/loot.cpp:43`, `zone/loot.cpp:325`).
- The format is one row per spawn with JSON blobs in columns; it has no version and is written with a delete and an
  insert of the whole zone (`:814-833`).

It is a cold-restart feature: good for keeping named mobs and corpses across a restart, not for moving a live zone.
This design keeps it working until slice S5-22 replaces it.

### 2.2 The tick, the clock and world messages

- The zone loop runs every 32 ms (`zone/main.cpp:640`). Each pass sets the clock (`Timer::SetCurrentTime`,
  `zone/main.cpp:513`), calls `worldserver.Process()` once a second (`zone/main.cpp:590-592`), then
  `ZoneContentRegistry::SwapIfPrepared()` (`zone/main.cpp:595`) before any entity runs, then processes groups, doors,
  objects, corpses, traps, raids, clients, mobs, beacons and encounters (`zone/main.cpp:599-608`), the zone
  (`:613-616`) and quest timers every 100 ms (`:619-621`, `:503`).
- **World messages are not read in the tick.** `WorldServer::Process()` only refreshes deferred who registrations
  (`zone/worldserver.cpp:88-103`). Messages are handled by a servertalk `OnMessage` callback
  (`zone/worldserver.cpp:143`) straight from the event loop, between ticks. The websocket and sidecar API callbacks
  run the same way. So freezing the tick does not by itself stop changes to the zone: zone-hosts.md 4.3 queues world
  messages while a zone is paused, and section 7.3 extends that to every outside input and forwards what arrives
  during a move.
- The content registry's swap point is already a tick boundary. A zone is frozen and saved at the same place.
- Every `Timer` keeps `start_time` against one process-wide counter, `current_time` (`common/timer.cpp:29`), which
  counts milliseconds since the process started (`common/timer.cpp:177-197`). A saved `start_time` means nothing in
  another process. The other fields a load needs are `timer_time` (the period, changed at runtime by haste and procs),
  `set_at_trigger`, `enabled` and `pUseAcurateTiming`. A `Timer` built with a non-zero period starts **enabled**
  (`common/timer.cpp:40-51`), so "not written" cannot mean "disabled" (rule 2).

Measured timer members, by
`grep -cE '^\s*(std::unique_ptr<)?Timer\b[ *>]' zone/*.h` (several are arrays, such as `aa_timers[aaTimerMax]` at
`zone/mob.h:1931` and the proc limit arrays at `:1718-1725`):

| Header | Timers | Header | Timers |
|---|---|---|---|
| `client.h` | 63 | `aura.h` | 4 |
| `mob.h` | 46 | `reward_selection.h` | 3 |
| `zone.h` | 14 | `questmgr.h`, `object.h`, `cheat_manager.h`, `bot_structs.h`, `beacon.h` | 2 each |
| `corpse.h`, `bot.h` | 7 each | `task_client_state.h`, `spawn2.h`, `doors.h`, `client_achievements.h`, `aa.h` | 1 each |
| `entity.h` | 6 | | |
| `merc.h` | 5 | | |
| `npc.h` | 4 | | |

One more `Timer` lives outside every object: the function-static `mob_settle_timer` (`zone/entity.cpp:471`). It
moves into `Zone` (S5-2).

### 2.3 Absolute clock values outside a `Timer`

Found with `grep -rn "= Timer::GetCurrentTime()\|Timer::GetCurrentTime() +" zone/` (83 lines; the ones that only set
a local `now` are left out) and `grep -rln steady_clock zone/`. Each must be saved as "ms remaining" or "age in ms".

| Field | Set at | Clock | Treatment |
|---|---|---|---|
| `struct_HateList::last_modified` | `zone/hate_list.cpp:103,224,242` | process | age |
| `AISpells_Struct::time_cancast` (NPC) | `zone/mob_ai.cpp:1850,1853` | process | remaining |
| `time_until_can_move` (`zone/mob.h:1851`) | `zone/mob_ai.cpp:429,1804`, `zone/npc.cpp:3759,3884` | process | remaining |
| `m_dont_buff_me_before` (`zone/mob.h:1896`), and the merc "don't cure before" | `zone/mob_ai.cpp:394`, `zone/bot.cpp:3692`, `zone/merc.cpp:2007,2015` | process | remaining |
| bot `AIBot_spells[].time_cancast`, `bot_timers[].timer_value` | `zone/botspellsai.cpp:2699,2703`, `zone/bot.cpp:8920-9153` | process | remaining |
| merc `merc_spells[].time_cancast` and timers | `zone/merc.cpp:3608,3641,3682` | process | remaining |
| heal rotation `m_next_cast_time_ms`, `m_last_heal_time_ms`, `m_creation_time_ms` | `zone/heal_rotation.cpp:36,309,391` | process | remaining / age |
| housing `g_pending_transfers[].expires` | `zone/housing.cpp:1992` | process | remaining |
| merc transfer and upgrade `expires` | `zone/merc_transfer.cpp:232,387` | process | remaining |
| `Client::m_pvp_prompt_sent_ms` (`zone/client.h:366`) | `zone/client_hailstone_notices.cpp:126` | process | age |
| trophy tribute `received_ms` (`zone/trophy_tribute.h:47`) | `zone/trophy_tribute.cpp:220` | process | age |
| `tmHidden`, `tmSitting` | `zone/client_packet.cpp:9575,17648` | process | age |
| cheat manager memorization and position-check times | `zone/cheat_manager.cpp:327,373,390` | process | age |
| `guild_banner` `g_last_plant_ms` | `zone/guild_banner.cpp:374` | process | age |
| add-on timers' `due_ms` (`zone/addon_host.h:63`) | `AddonHost::NowMs` (`zone/addon_host.cpp:1036-1038`) | **`steady_clock`**, per machine | remaining |
| guild invites in flight | `InviteNowMs` (`zone/guild_mgr.cpp:279-284`), `zone/client_packet.cpp:8870` | `steady_clock` | age |
| `Client::m_last_moved` (`zone/client.h:2582`) | `zone/client.h:717` | `steady_clock` | age |

`steady_clock` is not the process counter, but it has the same problem: its base differs between machines. A lint
test (S5-2) fails when a new member is assigned from `Timer::GetCurrentTime()` or `steady_clock::now()` and has no
save entry; the table above is its starting allow list.

### 2.4 Entity ids

- Ids are 16-bit. `EntityList` starts with ids 1-1500 in a FIFO queue (`zone/entity.cpp:279-283`) and hands out the
  front (`zone/entity.cpp:1307-1323`); freed ids go to the back (`:335`, `:413`, `:431`, `:450`, `:600`, `:616`).
- The client knows every entity by this id: spawns, targets, the group window, extended targets, pet window, buff
  casters (`Buffs_Struct::casterid`, `zone/common.h:229`), corpses. So a seamless move must keep every id, and the
  free queue's order, or the client would point at the wrong thing.

### 2.5 State outside the zone object

Uses of each global, counted recursively over `zone/` including its subdirectories (`gm_commands`, `bot_commands`,
`lua`, `cli`, `sidecar_api`): `find zone -name '*.cpp' -o -name '*.h' | xargs cat | grep -oE '\bzone->' | wc -l`,
and the same for each pattern. Comments are included. zone-hosts.md 3.2 uses the same method and gets the same
`zone->` count.

| Global | Uses now (recursive) | Top-level `zone/*.cpp` and `*.h` only |
|---|---|---|
| `zone->` | 1,992 | 1,713 |
| `entity_list.` | 1,546 | 1,364 |
| `parse->` | 533 | 528 |
| `worldserver.` | 405 | 334 |
| `quest_manager.` | 1,136 | 1,128 |
| `database.` | 1,358 | 1,163 |
| `content_db.` | 197 | 141 |

zone-object.md's starting numbers (`zone->` 1,944, `entity_list.` 1,609) do not state their method; the recursive
count today is higher for `zone->`, so no progress can be read from comparing them.

`quest_manager` (`zone/questmgr.cpp:55`) holds quest timers keyed by `Mob*` (`zone/questmgr.h:395-412`); it is game
state and has to become per zone. zone-hosts.md does that with `thread_local` (one zone per thread, step5-plan.md
question 4.2), not by moving it into `Zone`; this design only needs one instance per zone. The Lua parser is a process singleton (`LuaParser::Instance`,
`zone/lua_parser.h:255-256`) with one `lua_State` (`:376`), and the encounter registry is three file-scope maps
(`zone/lua_parser.cpp:230-232`).

A grep for file-scope non-const variables in `zone/*.cpp` (lines at column 0 of the form `type name [= ...];`, minus
`const`, `constexpr`, `extern`, `using`, `class`) finds 83 lines. That grep cannot see function-local statics or
singletons; those were found by reading the files below and by `grep -rhoE 'Name::Instance\(\)' zone/`. Most are
process-wide tables rebuilt at start (opcode tables, command maps, caches). The ones that hold **game state of one
zone**:

| File | Variables | How it moves |
|---|---|---|
| `zone/zone.h:589` | `client_auth_list`: zone-in authorizations world sent for players on their way in | carried; a player zoning in during a move or takeover keeps their authorization |
| `zone/zone.h:592,594,596` | `Instance_Shutdown_Timer`, `Instance_Warning_timer`, `autoshutdown_timer` | carried as timers |
| `zone/zone.h:292-293` | `fellowship_timer`, `fellowship_buff_timer` | carried as timers |
| `zone/entity.cpp:471` | function-static `mob_settle_timer` | moved into `Zone`, then carried |
| `zone/fellowship.cpp:63,74` | `s_pending_invites`, `s_campfires` | carried |
| `zone/housing.cpp:55,73,76,470-472,1156,1278,1360,3334` | pending transfers, occupancy, travel times, plots, NPC spawns per house object, feeds sent, pending placements, anchor offers | carried, except the plot list (`470-472`): a cache of `house_plot`, read again (S5-10) |
| `zone/housing.cpp:383-400` | function statics `cached_hood`, `cached_zone`, `cached_instance`, `NeighborhoodName`'s cache | not carried: caches, rebuilt from the DB |
| `zone/guild_war.cpp:61` | `g_offers` | carried |
| `zone/guild_banner.cpp:39` | `g_last_plant_ms` | carried as age |
| `zone/marketplace.cpp:55` | `s_parked` | carried |
| `zone/merc_transfer.cpp:77,86` | pending transfers and upgrades | carried |
| `zone/trophy_tribute.cpp:56-57` | `benefit_ids`, `guild_states` | `guild_states` carried (age); `benefit_ids` not carried: it is content, read at boot (S5-10) |
| `zone/addon_host.cpp:53` | `g_graveyard`: add-ons removed while one of their calls may still be running | not carried: empty at a tick boundary (`zone/addon_host.cpp:1030-1032` clears it when no call is running) |

Singletons that hold state a zone uses (uses by `grep -rhoE 'X::Instance\(\)' zone/`):

| Singleton | Uses | How it moves |
|---|---|---|
| `ZoneStore` | 319 | rebuilt: zone definitions from content |
| `WorldContentService` | 136 | rebuilt: content flags and expansion, from world and the DB |
| `TaskManager` | 86 | rebuilt: task definitions from content; players' task state is in 3.8 |
| `PetitionList` | 31 | rebuilt: petitions are rows in `petitions` (`zone/petitions.cpp:288,352`) |
| `ZoneEventScheduler` | 3 | rebuilt: scheduled events loaded from the DB (`zone/main.cpp:410`) |

### 2.6 What is already durable

| State | Where it is written, and when |
|---|---|
| Merchants' temporary stock | runtime DB `merchantlist_temp`, on every sale and buy-back (`zone/zone.cpp:461`, `:464`, `:521`) |
| Respawn timers | runtime DB `respawn_times`, when a spawn's NPC dies (`zone/spawn2.cpp:473`) |
| Player corpses | player DB `character_corpses`, when changed (`zone/corpse.cpp:659-767`); loaded at zone boot (`zone/zone.cpp:1219`) |
| World containers' contents | player DB `object_contents`, keyed by zone and object id, by `ZoneDatabase::SaveWorldContainer` (`zone/zonedb.cpp:269-312`), called from `zone/object.cpp:427` in a write separate from the player's inventory save |
| Characters | player DB, by `Client::Save`; periodic save every `Character:AutosaveIntervalS` (300 s, `common/ruletypes.h:76`) until world-ha.md's save policy (45 s and saves per action) lands |
| Persistent timers (recasts, disciplines) | `Client::p_timers` (`zone/client.h:2505`), saved with the character |
| Add-on `hs.state` | runtime DB `hailstone_addon_state`, at shutdown, disable and `hs.save_state()` (addons.md) |

**Dropped items are not durable.** `Client::DropItem` makes an `Object` in zone memory only (`zone/inventory.cpp:885-887`);
it is gone when the zone stops, and nothing saves objects in `SaveZoneState`. Section 10 fixes that.

**Most saves are not transactional today.** Only a few writes run in a transaction (`zone/corpse.cpp:376`,
`zone/inventory.cpp:3184`, `zone/client.cpp:3454`, `zone/fellowship.cpp:267,779,903`, achievements). The item and
coin paths are spread over many call sites (measured in `zone/**/*.cpp` with `grep -oF`): `DeleteItemInInventory(`
124, `SummonItem(` 57, `PutItemInInventory(` 42, `SaveInventory(` 35, `AddMoneyToPP(` 35, `PushItemOnCursor(` 30,
`TakeMoneyFromPP(` 20, `SaveCurrency(` 17, `SaveCursor(` 13, `SaveWorldContainer(` 4. This design does not add a
check at each site: world-ha.md's units wrap every write of a dispatch in one transaction and fence it at commit in
`DBcore`, the one choke point every write already passes. That work (W5-4a, W5-5b, W5-5c) is a prerequisite (section 16).

## 3. Inventory of zone state

Each row: what the state is, where it lives, and how it moves. "Carried" means it is in the HSZS snapshot. "Rebuilt"
means the target builds it from content or other carried state. "DB wins" means that on a crash takeover the database
is the source of truth, not the copy.

### 3.1 The zone itself

| State | Code | How it moves |
|---|---|---|
| Identity: zone id, instance id and version, `zone_type`, instance time remaining | `zone/zone.h:576-582`, `Instance_Timer` (`:593`) | carried (header + zone section) |
| Zone variables | `m_zone_variables` (`zone/zone.h:287`) | carried |
| Zone timers, paused zone timers, queued signals | `zone_timers`, `paused_zone_timers`, `m_zone_signals` (`zone/zone.h:626-628`) | carried as timers (rule 2) |
| Zone clock and weather | `zone_time` (`zone/zone.h:198`), `zone_weather`, `weather_intensity`, `weather_timer` (`:289-296`) | carried |
| Zone-level timers in 2.5 (instance, shutdown, fellowship) and `client_auth_list` | `zone/zone.h` | carried |
| Spawn condition values and events | `spawn_conditions` (`zone/zone.h:254`); also in runtime DB | carried; DB rows written as today |
| Discovered items this session, hot zone flag | `discovered_items` (`zone/zone.h:285`), `is_hotzone` | carried |
| Global loot, factions, loot tables, base data, merchants, NPC types, grids, emotes, zone points | `zone/zone.h` lists | rebuilt from content at the snapshot's content version |
| Temporary merchant stock | `tmpmerchanttable` (`zone/zone.h:268`) | carried; on takeover DB wins (`merchantlist_temp` is written per sale) |
| Dynamic zone cache | `dynamic_zone_cache` (`zone/zone.h:280`) | rebuilt from world (it is a copy of world's) |
| Map, water map, nav mesh, pathfinder | `zonemap`, `watermap`, `pathing` | rebuilt (shared map files; zone-hosts.md H5-9) |
| Content version and pinned spell records | `ZoneContentRegistry`, `RetiredSpells` (`common/retired_spells.h`) | carried: `set_id`, `version`, `build_hash`, the retired records (content-registry.md 15) |

### 3.2 NPCs

| State | Code | How it moves |
|---|---|---|
| Type, spawn link, uid, entity id | `NPC`, `Spawn2` | carried |
| HP, mana, endurance; max values only if changed at runtime | `Mob` | carried |
| Position, heading, appearance, animation, size, texture changes made at runtime | `Mob` | carried |
| Buffs, all fields, including caster id and name, `spell_version` | `Buffs_Struct` (`zone/common.h:226-251`), `Mob::buffs` (`zone/mob.h:1600`) | carried; the buff keeps the spell data it was cast with (retired records are in 3.1) |
| Hate list: entity, damage, hate, frenzy, out-of-range count, last change | `struct_HateList` (`zone/hate_list.h:31-38`), `Mob::hate_list` (`zone/mob.h:1852`) | carried; `last_modified` as age in ms; a player entry also carries the character id (7.6) |
| Feign memory | `feign_memory_list` (`zone/mob.h:1853`) | carried (character ids) |
| Target, assist and follow ids, owner and pet ids | `Mob::target` (`zone/mob.h:1948`), `petid`, `ownerid` (`:1604-1605`) | carried as entity id + uid |
| Casting in progress: spell, target, slot, time left, mana | `casting_spell_*` (`zone/mob.h:1740-1753`), `spellend_timer` (`:1739`) | carried; the cast finishes on the target |
| Combat and AI timers | `attack_timer` … `AI_*_timer` (`zone/mob.h:1706-1850`), `aa_timers`, proc limit timers | carried as timers (rule 2), including a changed period |
| AI spells and their next cast time, can-move time, don't-buff time | `AIspells` (`zone/npc.h:689`), `time_cancast` (`:50`), 2.3 | carried as remaining ms |
| Waypoints, current waypoint, pause, guard point, roambox, flee and fear state | `Waypoints`, `m_GuardPoint`, `m_roambox` (`zone/npc.h:744-751`), `flee_mode`, `currently_fleeing`, `m_FearWalkTarget` (`zone/mob.h:1866-1891`) | carried |
| Movement in progress | `MobMovementManager` entries keyed by `Mob*` (`zone/mob_movement_manager.cpp:685`) | not carried as commands: the record keeps the goal (destination, speed, mode) and the target asks the pathfinder again on load, on the job pool |
| Close-mob lists, scan timers | `m_close_mobs` (`zone/mob.h:206`) | rebuilt at the first scan |
| Loot: coin, items, lootdrop ids, charges | `m_loot_*` (`zone/npc.h:652-656`) | carried |
| Entity variables | `m_EntityVariables` (`zone/mob.h:1549`) | carried |
| Special abilities and stats changed by quests at runtime | `NPC` setters | carried as a list of overrides against the NPC type |
| Swarm pet info | `swarmInfoPtr` (`zone/npc.h:766`) | carried (owner id, duration left) |

### 3.3 Pets, bots and mercenaries

| State | How it moves |
|---|---|
| Client and NPC pets | carried as NPC records with owner id, pet stance, taunt, hold and focus flags. Today the client's pet is saved with the character at zoning; a moved zone keeps the pet entity itself |
| Swarm pets | carried (3.2) |
| Bots | carried as NPC-like records with their owner, with the bot timers of 2.3; on takeover the bot's saved data in the player DB wins for items, the copy for vitals and buffs |
| Mercenaries | the same as bots |

As built in S5-5 (16.7): bots and mercs are not made by a load; the player brings them back from the player DB and
the load updates them in place (vitals, place, flags, timers, buffs, hate and AI). A player's pet keeps its entity id.
**Approved by the owner (question 17.13, 2026-12-14): made at the owner's resume.** A load with no owner present (a planned move's shadow, a crash
takeover) makes no bot, merc or player pet; S5-16 must make them for a resuming owner (`Bot::Spawn` and
`Merc::LoadMercenary` need the owner's `Client`) and then apply the held S5-5 records, before S5-17 and S5-20 can
claim 3.3.

### 3.4 Corpses

| State | How it moves |
|---|---|
| NPC corpses: loot, coin, decay time left, who may loot, loot lock, the looter in progress, **the uid of the NPC that died** | carried; on takeover `hs_zone_effects` (section 10) removes what was taken and adds corpses of NPCs that died in the lost window |
| Player corpses | player DB wins (`character_corpses`); the copy keeps only runtime fields (decay and rez timers, looter in progress) and re-attaches them by corpse DB id |

### 3.5 Doors, objects, traps and short-lived entities

| State | Code | How it moves |
|---|---|---|
| Doors: open, close timer, triggered | `m_is_open`, `m_close_timer`, `triggered` (`zone/doors.h:40`, `:122-123`) | carried by door id |
| Doors: runtime changes by quests (name, position, heading, size, incline, open type, invert state, lockpick, key item, no-keyring) and doors quests made (`EntityList::CreateDoor`) | `Doors` setters, `Doors::m_original`, `m_made` | carried: the fields that differ from the door's content row; a made door with all of them, made again on load (S5-10, 16.3) |
| Ground spawns: current item, respawn timer, position | `Object` (`zone/object.h:228-251`) | carried |
| Dropped items | `Object` with `m_inst` | player DB wins (`hs_ground_items`, section 10); the copy keeps entity id and position |
| Tradeskill containers in use | `Object::user`, `m_last_user_id` (`zone/object.h`) | the last user is a character id since WC (16.13), carried in section 11 kind 3 and stamped on `object_contents`; the user of an open one carried as an entity id (S5-16). The **contents** are in `object_contents` (player DB), keyed by zone and object id, not in the player's inventory; DB wins. Moving an item into or out of one is two writes (inventory, then `object_contents`, `zone/object.cpp:427`); both run in the packet's unit (world-ha.md 6.1), so they commit together, and the unit's zone fence (9.2) covers `object_contents` |
| Traps: armed state, respawn | `trap_list` | carried |
| Beacons, auras | `beacon_list`, `zone/aura.h` | carried with time left (they live seconds to minutes) |
| Encounters | `encounter_list`, `lua_encounters` | carried by name (3.9) |
| Areas and proximities | `area_list`, `proximity_list` (`zone/entity.h:614-617`) | carried (quest-made) |

### 3.6 Spawns

| State | Code | How it moves |
|---|---|---|
| Spawn points: enabled, condition, the NPC up or the time left before respawn, variance, grid | `Spawn2` (`zone/spawn2.h:85-106`), `spawn2_list` (`zone/zone.h:241`) | carried. On a takeover the snapshot's timers are used; on a rollback load (11.3) `respawn_times` wins for any spawn whose NPC died after the snapshot |
| Spawn groups changed at runtime | `spawn_group_list` | carried as overrides |
| Spawn queue to clients | `SpawnQueue` (`zone/entity.h:601`) | not carried: client-resume resends spawns |

### 3.7 Trades, merchants and other sessions

| State | Code | How it moves |
|---|---|---|
| Player-player trade: who, state, coin, items in trade slots | `Trade` (`zone/common.h:813-848`), states at `:140-145` | planned move: carried, both accept flags cleared (question 2). Takeover: trade cancelled; items stay where the player DB has them |
| NPC hand-ins | momentary (one event) | never open across a tick boundary |
| Merchant window open | `m_merchant_session_entity_id` (`zone/mob.h:1945`) | carried; the client keeps its window (client-resume) |
| Looting in progress | `entity_id_being_looted` (`zone/mob.h:1558`), corpse looter | planned move: carried. Takeover: loot window closed; the client asks again |
| Bazaar, parcels, marketplace parking | player DB + `s_parked` | carried / DB wins |

### 3.8 Tasks, expeditions, shared tasks

| State | How it moves |
|---|---|
| A player's tasks (`TaskClientState`) | player DB wins; per-task timers carried with the player record |
| Task manager (definitions) | rebuilt from content |
| Shared tasks, expeditions, dynamic zones, lockouts | owned by world and the DB; the zone keeps copies. Rebuilt from world after a move; the snapshot keeps the zone's last known ids so events in flight are not lost |
| Instance timers | carried (3.1) |

### 3.9 Lua quest state

There is one Lua state per process today (2.5). What a quest holds:

| Kind | Where | Measured in the quest tree (`test-server/runtime/quests`, 7,966 `.lua`, 0 `.pl`) | How it moves |
|---|---|---|---|
| Timers (`eq.set_timer`) | `QuestManager::QTimerList`, `STimerList`, `PTimerList` (`zone/questmgr.h:410-412`), keyed by `Mob*` | 1,033 files call `set_timer`/`SetTimer` | carried: owner entity id + uid, name, remaining ms |
| Item timers | `ItemInstance::m_timers` (`common/item_instance.h:377`) | | carried with the player record (by item slot and serial) |
| Entity variables, zone variables, data buckets, qglobals | Mob, Zone, DB | 29, -, 35, 277 files | carried / DB as today |
| File-level `local`s and globals changed by handlers | upvalues and globals of the script's chunk | 397 files assign, inside a function, to a name declared at file level (script in section 15) | carried by **upvalue capture** (below) |
| Encounter registrations (`eq.register_*_event`) | `lua_encounter_events_registered` (`zone/lua_parser.cpp:230`) | 144 encounter files; 1,770 registrations name a function, 63 (in 15 files) pass something else | carried by encounter name, event, NPC id and **function name** |

An example of file-level state: `anguish/encounters/omm.lua` keeps `event_started`, `banished_raid`, the lieutenants
`CL1`, `CL2` (NPC objects) and more as file-level locals. Reset, a raid fight in progress would break.

**Upvalue capture.** It runs on the quest `LuaParser`'s `lua_State` (`zone/lua_parser.h:376`), which once zone
hosts land is one per zone (zone-hosts.md 3.7); the add-on sandbox has its own state and its own path (3.10). On
save, for each loaded script the zone walks the upvalues of its top-level functions with `lua_getupvalue`, counts
each shared upvalue once (`lua_upvalueid`), and writes each one by (script name, function name, upvalue name).

The serializer is the add-on one (`SerializeValue`, `zone/addon_sandbox.h:94-97`) with two extensions for quest state:

1. **Table identity.** Today it refuses any table reachable twice ("without a table twice"). Quest scripts keep
   shared tables (a list and an index into the same entries), so the quest variant writes each table once with an
   id and later occurrences as a back-reference, which also covers cycles. The add-on format is unchanged.
2. **Quest objects.** A `Lua_Mob`, `Lua_NPC`, `Lua_Client`, `Lua_Corpse`, … is written as entity id + uid and read
   back as the object for that entity, or nil if it is gone.

Globals the chunk set are written the same way. Not captured: modules reached through `require` (their tables live in
`package.loaded`, shared by every script that requires them) and metatables. A script whose checksum changed between
the two builds, or whose state holds something the serializer refuses (a function value, a coroutine, an item
instance, a userdata other than a quest object), loses its file-level state, as `#reloadquests` does today, and the
zone logs which script, which value and why. S5-8 reports these refusals **by cause** over the whole quest tree on
real saves, so question 1 rests on measured numbers. *As built (S5-8, 16.9):* a function value the script's own load
made, a module and a value of the global table are carried by name, and a table's metatable is carried when it is one
of those or a table the script holds; the quest-object classes are Mob, Client, NPC, Corpse, Bot, Merc and the entity
list.

Encounters: the registry is saved as (encounter, event, NPC id, function name). On load the target loads the
encounter's chunk without running `event_encounter_load`, restores its upvalues, and registers each function again by
looking up its name in the chunk's environment. The 15 files whose registrations pass an inline function are listed
in the slice; they are rewritten to named functions (a script change in the content DB, through the quest data
review path).

### 3.10 Add-on state

| State | Code | How it moves |
|---|---|---|
| `hs.state` | serialized by `AddonHost::SaveState` (`zone/addon_host.h:150`) | carried in the add-on section, per add-on |
| Timers | `Addon::timers`: `interval_ms`, `due_ms`, `repeat`, `data` (`zone/addon_host.h:61-67`) | carried as remaining ms; `due_ms` is on `steady_clock` (2.3) |
| Handlers, commands, exports | registered by running the add-on | rebuilt: the target loads the add-on and calls `on_reload(old_state)` (addons.md, Lifecycle), the path reloads use today |
| Errors, disabled flag | `Addon::errors`, policy | carried |

### 3.11 Players

A player has three parts, owned by three designs:

| Part | Owner | In this design |
|---|---|---|
| Network session: UDP stream, sequence numbers, resume token, reconnect, carry-over, resync and merge | client-resume.md | an opaque session blob in the player record (section 12) |
| Items and money: inventory, bank, coin, AA ranks, scribed spells, corpses | player DB, written in units (world-ha.md 6) | DB always wins; on a planned move the in-memory copy is carried when its save sequence matches (7.5) |
| Soft progress and volatile state: position, vitals, buffs, exp, AA exp, unspent AA points, skills, faction, timers, and the rest of 3.11.1 | the zone | carried in every delta; on takeover the copy wins over the DB when the copy's `save_seq` equals the lease's (world-ha.md 8.1), else the DB |

world-ha.md 8.1 lists exp, AA exp and unspent AA points as soft fields. This design adds skills and faction to that
list under the same rule: they are changed by play every few seconds, saved only with the character, and the copy is
at most ~200 ms old where the DB can be up to the autosave interval old.

#### 3.11.1 The `Client` record

`Client` members by group (from `zone/client.h`), with the treatment on a planned move and on a takeover:

| Group | Members | Planned move | Takeover |
|---|---|---|---|
| Identity and entity | entity id, character id, account, name, GM flags | carried | carried |
| Position and vitals | position, heading, HP, mana, endurance, appearance, AFK, anon, LFG, sitting (`tmSitting`), hidden (`tmHidden`), `m_last_moved` (age) | carried | carried (soft rule above) |
| Buffs and casting | buffs (as 3.2), casting in progress | carried | buffs carried; the cast is cleared (client-resume.md 9 clears it on the client too) |
| Timers | the 63 `Timer` members (rule 2); `p_timers` | carried | carried; `p_timers` from the DB |
| Combat | target, extended targets, auto attack, feign state | carried | carried |
| Pet | the pet entity (3.3) | carried | carried |
| Group and raid | membership by character id | carried; world unchanged | carried; checked against world (world-ha.md 4.3) |
| Trade, merchant, loot | 3.7 | 3.7 | 3.7 |
| Rez offer | `PendingRezzXP`, `PendingRezzDBID`, `PendingRezzSpellID`, `PendingRezzCorpseName` (`zone/client.h:2663-2666`) | carried | carried: the corpse is in the DB and the offer is worth exp |
| Translocate and sacrifice offers | `PendingTranslocate`, `TranslocateTime`, `PendingTranslocateData`, `PendingSacrifice`, `sacrifice_caster_id` (`zone/client.h:1511-1515`) | carried | cancelled (short-lived; the caster can cast again) |
| Duel | `duel_target`, `duel_challenger`, `duelaccepted` (`zone/client.h:2351-2353`) | carried | an accepted duel carried; a pending challenge cancelled |
| Guild invitation | `PendingGuildInvitation` (`zone/client.h:2662`), the zone guild manager's invite records (`steady_clock`, 2.3) | carried (age) | cancelled |
| Group and raid invitations in flight | world messages | carried (world holds or forwards them, 7.3) | cancelled; the inviter asks again |
| Zone request in progress | `m_ZoneSummonLocation`, `zonesummon_id`, `zonesummon_ignorerestrictions`, `zone_mode` (`zone/client.h:2498-2501`) | a move does not start while a zone-in or zone-out is in flight (client-resume.md 8 step 0); a pending summon is carried | cleared; the player's next zone line or a GM re-issues it |
| Achievements | `m_achievement_*_pending*` flags (`zone/client.h:2737-2741`) | rebuilt: the target sets "state load pending" and reloads from the DB | rebuilt the same way |
| Hailstone handshake | `m_hailstone_protocol`, `m_hailstone_caps`, `m_hailstone_content`, `m_hailstone_zoning` (`zone/client.h:2358-2361`) | carried (the handshake is not repeated) | carried |
| Content-feed token | `m_content_feed_token` (`zone/client.h:2362`), `m_content_feed_gate` | **not carried.** The token comes from a function-static counter (`zone/client.cpp:13392`), so a carried token can equal another client's on the target, and world's answers would go to the wrong connection. The target issues a new token from its own counter; requests in flight under the old token are dropped and the client must ask again (S5-16 checks content-feed.md's client retry behaviour) | the same |
| Guild names sent, settings window, keyring, `tellsoff`, `GuildBanker` | `zone/client.h:2349-2350`, `:2354-2355`, `:2364` | carried / keyring from the DB | the same |
| PvP prompt | `m_pvp_prompt_sent_ms` (`zone/client.h:366`) | carried as age | carried as age |
| Tasks, item timers | 3.8, 3.9 | carried | DB, item timers carried |
| Network stream, packet queues, caches | `eqs`, spawn queue, packet caches | not carried (client-resume) | not carried |

S5-16's checklist test lists every data member of `Client` (by the same member-line grep as 8.2) and fails when a
member has no row in this table's code twin (`zone/zone_state_client.cpp`'s member list).

### 3.12 Not carried

Rebuilt on the target: content (NPC types, loot, merchants, factions, spells, items through the registry), maps and
paths, close-mob lists and spatial grids, movement command queues, the client spawn queue, packet caches, DB
connections, logs, caches such as `s_first_use`, `s_find_locations`, `g_cache` (zone links), the housing function
statics and the policy readers (`zone/hailstone_*.cpp`), which re-read their domain on the next version notice.

## 4. Rules every saved field follows

1. **No pointers.** Another entity is saved as entity id (u16) plus uid (u64). The uid is new: every entity gets one
   at creation, `(uid_era << 32) | counter`. `uid_era` (u32) comes from `hs_zone_owner.uid_era` (section 14), which
   the zone increments in the DB at every boot, every takeover and whenever its 32-bit counter wraps. A planned move
   carries the era and the counter. A takeover always takes a new era, because the copy's counter can be behind
   uids the crashed owner had already handed out (and written into `hs_zone_effects`). At 1,000 new entities a
   second a counter lasts 49 days before it wraps. A uid is never reused, so `hs_zone_effects` and Lua references can
   tell a reused entity id from the original.
2. **Timers whole, no absolute clock values.** Every `Timer` is saved as `(enabled, remaining_ms, period_ms,
   set_at_trigger_ms, accurate)`, measured at the snapshot's tick. The "default" a field may be left out against
   (rule 4) is the timer's state **right after its owner's constructor**, not "disabled": a constructor-enabled timer
   that was disabled at runtime writes `enabled = 0`, and a period changed at runtime (haste, procs) writes the new
   period. Each class's constructor defaults are read by a test that builds a default object, so they cannot drift.
   The loader sets the period and restarts the timer with the remaining time against its own clock. The fields in 2.3
   are saved as "ms remaining" or "age in ms". Wall-clock values (`time(nullptr)`, Unix seconds in the DB) are saved
   as they are.
3. **Content by id and version.** A record names NPC type, item, spell and loot ids; the header names the content
   version. A running buff's `spell_version` is carried with the retired records it needs.
4. **Defaults are not written.** A field equal to its default (the value right after construction, or the NPC
   type's value) is left out. This keeps idle NPCs small and makes added fields free for old snapshots.
5. **Deterministic output.** Records are written in uid order, fields in tag order, maps sorted by key. The same state
   gives the same bytes, so tests can compare bytes.
6. **Load is quiet.** Loading raises no quest or add-on events (no spawn, no enter-zone, no timer start), rolls no
   loot and sends no packets to clients. It reuses and extends `SetResumedFromZoneSuspend` (2.1). The zone raises one
   `zone.resumed` hook when the whole state is in.

## 5. The format: HSZS

### 5.1 File and message layout

All integers little-endian. One HSZS blob is a full snapshot; an HSZD blob is a delta. Both use the same sections.

| Offset | Field | Type | Meaning |
|---|---|---|---|
| 0 | magic | u32 | `HSZS` 0x535A5348 (full) or `HSZD` 0x445A5348 (delta) |
| 4 | format | u16 | container version, 1 |
| 6 | flags | u16 | bit 0 compressed (zlib, already a dependency in `vcpkg.json`), bit 1 move (a planned move's final copy), bit 2 cold (written at shutdown), bit 3 resync (a full sent because the backup asked for one) |
| 8 | zone_id | u32 | |
| 12 | instance_id | u32 | |
| 16 | instance_version | u16 | |
| 18 | reserved | u16 | 0 |
| 20 | epoch | u64 | ownership epoch the writer held (section 9.2) |
| 28 | seq | u64 | the zone tick this state is at; a delta applies to a state at `base_seq` |
| 36 | base_seq | u64 | deltas: the seq they follow; full: 0 |
| 44 | content_set_id | u64 | content registry set |
| 52 | content_version | u32 | |
| 56 | content_build_hash | u64 | |
| 64 | build_sha | 20 bytes | git sha of the writer |
| 84 | wall_ms | u64 | Unix ms when taken |
| 92 | state_digest | u64 | digest of the **whole** state at `seq` (5.3), in a delta too |
| 100 | record_count | u32 | live records in the whole state at `seq`, in a delta too |
| 104 | section_count | u16 | sections in this blob |
| 106 | body | | sections, then a u32 CRC32 of everything before it (`common/crc32.h`) |

Each section:

| Field | Type | Meaning |
|---|---|---|
| id | u16 | section id (5.2) |
| major | u8 | schema major; a reader refuses a major it does not know unless the section is droppable |
| minor | u8 | schema minor; any minor of a known major is read |
| flags | u8 | bit 0 droppable (the loader may skip it with a log line), bit 1 replace (deltas: the section replaces the whole list, for small lists), bit 2 gone (deltas, S5-19: the section leaves the state with its records; no record follows) |
| count | varint | records |
| length | u32 | bytes of the records, so an unknown section is skipped |
| records | | |

Each record:

| Field | Type | Meaning |
|---|---|---|
| op | u8 | 1 upsert (whole record), 2 remove (no fields), 3 uid set (8.1: the section's live uids; no uid, no kind; fields: a packed sorted list) |
| uid | u64 | |
| kind | varint | record kind inside the section (for example NPC vs pet vs bot) |
| length | varint | bytes of the fields |
| fields | | `tag varint` (tag << 3 \| wire type), then the value |

Wire types: 0 varint, 1 zigzag varint (signed), 2 fixed32 (float), 3 fixed64, 4 bytes (varint length), 5 nested
record list (varint count, then records without op and uid). A reader skips any tag it does not know; a tag that is
missing takes its default. Tags are never reused: `tests/zone_state/tags.lock` lists every tag ever assigned, and a
test fails if a tag changes type or is reused.

Details fixed by S5-1 (`common/zone_state/format.h` has the full layout):

- **Compressed body.** With flag bit 0 the bytes between the header and the CRC are a u32 raw body length, then one
  zlib stream of the sections. The CRC covers the compressed bytes. A reader refuses a stated length over 256 MB
  (`kMaxBodyBytes`) or one above 1032 times the compressed size plus 4 KB (more than deflate can reach), both before
  it allocates, then a stream that inflates to any other length, and bytes after the stream.
- **Remove and uid set records.** A remove (op 2) keeps the uid and kind fields (kind 0, any other kind is refused) and has length 0. A uid set
  (op 3) is `op, length, fields`; its one field is tag 1 (bytes): the live uids ascending, as varint deltas (the first
  from 0). A repeated uid is refused.
- **Canonical order is checked.** Writer and reader both require sections in ascending id, records in ascending uid
  within a section (a uid set may sit anywhere, once), and fields in ascending tag order with no repeat. A blob that
  breaks this (a descending or repeated uid, a second uid set), or whose section count, section lengths or record lengths disagree with its bytes, is refused. Nested
  lists deeper than 8 are refused.
- **The tag lock** is one line per tag, `<section> <kind> <tag> <wire> <name>`, section 0 for the container's own
  records. `schema.h` holds the live tags (`kTags`) and the retired ones (`kRetiredTags`); the test fails when a live
  tag is missing from the lock, changes wire type or name, reuses a retired tag, or when a lock line is neither live
  nor retired.

### 5.2 Sections

| Id | Section | Records | Droppable |
|---|---|---|---|
| 1 | zone | 1: variables, timers, signals, clock, weather, instance timers, `client_auth_list`, spawn condition values | no |
| 2 | content | 1: retired spell records the buffs need | no |
| 3 | ids | 1: the free-id queue in order, recently freed ids with their age, `uid_era` and the uid counter | no |
| 4 | spawns | one per spawn point | no |
| 5 | npcs | NPCs, pets, swarm pets, bots, mercs (by `kind`); sub-records 6-8 are split out so a move does not resend all of an NPC for one change | no |
| 6 | buffs | one per mob with buffs, uid = the mob's | no |
| 7 | hate | one per mob with a hate list | no |
| 8 | ai | one per mob with running AI timers, AI spells' next casts, movement goal | no |
| 9 | corpses | NPC corpses; runtime fields of player corpses | no |
| 10 | doors | one per door whose state differs from content | no |
| 11 | objects | ground spawns, dropped items (reference to `hs_ground_items`), world containers' last users (kind 3, WC), containers in use | no |
| 12 | traps, beacons, auras, areas, proximities, encounters | by kind | no |
| 13 | players | volatile record (3.11.1) | no |
| 14 | player_full | inventory and profile copy, with the lease's `save_seq` and `unit_seq` (7.5) | yes |
| 15 | sessions | client-resume's opaque session blob per player | no |
| 16 | groups | groups and raids in the zone, by character ids | no |
| 17 | trades | open trades | yes |
| 18 | quest | quest timers, signal timers, paused timers | no |
| 19 | lua | upvalues and globals per script, encounter registrations | yes |
| 20 | addons | per add-on: name, version, `hs.state`, timers | yes |
| 21 | systems | phase-one systems (2.5 table), one record kind each (16.3) | per kind: kinds 1-63 are required, 64 and up droppable (the section flag is off; S5-10) |
| 22-63 | free | | |

### 5.3 The state digest

Each live record has a 64-bit FNV-1a hash over its section id, uid and canonical record bytes (rule 5). Exactly
(S5-1, `RecordHash`): FNV-1a 64 over u16 section and u64 uid (little-endian), the kind as a varint, then the field
bytes. The **state digest** is the sum, modulo 2^64, of the hashes of every live record. A sum can be kept
incrementally: an upsert subtracts the record's old hash and adds the new one, a removal subtracts. The writer keeps
these hashes anyway (8.2 step 3), so the digest costs one add per changed record.

- Every full and every delta carries the digest and record count of the whole state at its `seq`.
- The backup applies a delta to its record map, recomputes the digest the same way, and compares. A mismatch means
  its map is wrong: it asks for a full (8.1). So a backup's map turned into a full (8.4, 11) has a digest the writer
  vouched for. A map that failed a check (or was never loaded) refuses to be written out as a full (`ToFull` returns
  no blob) until a full from the writer reloads it.
- `Verify` (6.2 step 9) re-serializes the loaded zone, computes the digest and count, and compares them with the
  header's.

### 5.4 Versions across builds

- **Minor** bump: fields added, with defaults that are right for old data. An old build that reads a newer minor skips
  the new tags. Allowed in any release. Skipped tags change the re-serialized bytes, so across builds `Verify`
  compares only sections whose minor is equal on both sides, and the rest by record count.
- **Major** bump: a field's meaning or type changed. The new build carries a converter from the previous major (and
  only that one). An old build cannot read it.
- The build answers `zone --state-caps` with the majors it reads per section. hs-control compares the source's
  written majors with the target's readable ones **before** a move starts; a move the target cannot read is refused,
  never half-done. Rollback to an older build is refused for a non-droppable section with a newer major
  (question 6).
- CI keeps a corpus: `tests/zone_state/corpus/<release>.hszs`, a snapshot of a scripted test zone written by each
  release. A build must load every corpus file of the last three releases and save them again without loss of known
  fields.

### 5.5 Size

Estimated from the field lists above (to be measured by `#zonestate size` in S5-3 and S5-4; the slices report real
numbers in this table):

| Case | Raw | Compressed (zlib 1, about 3:1 expected) |
|---|---|---|
| Idle NPC (no buffs, no hate, standing) | ~150-250 bytes; S5-3 core record measured 60 bytes (unit test: id, type, spawn link, name, position, one loot item, coin); S5-4 adds nothing for an NPC at rest (no buffs, hate or AI record; checked live by `#zonestate combat idle` in `zs_ai.sh`) | 300 such NPCs: 21.3 KB raw, 2.9 KB at zlib 1 (unit test, similar names); live `#zonestate size` (qeytoqrg, wave 3 integration, `zs_npc.sh`): 170 NPCs 39,873 bytes (~235 bytes each), whole state 53,915 bytes raw, 14,615 compressed (380 records) |
| Quest-touched NPC (3 loot items, 3 entity variables, an override, an ability changed, hurt) | S5-3 core record measured 145 bytes | |
| Engaged raid NPC (40 haters, 10 buffs) | ~1.5-2 KB; S5-4 measured 1,908 bytes (unit test: buffs record 407 bytes for 10 buffs with casters and names, hate record 1,104 bytes for 40 players, AI record 397 bytes with a cast, timers, waypoints, roambox and a movement goal), plus the S5-3 core record | |
| Pet, bot, merc (S5-5) | unit test: pet record 106 bytes (core of 31 bytes nested, owner, power, spell, flags, target lock), swarm pet 104, bot 149 (3 timers, 2 next casts, an entity variable), merc 59, heal rotation 161 (two members, two targets, 5 armor types' ratios); plus their buffs, hate and AI records as an NPC's (S5-4) | |
| Player volatile record | ~0.5-1 KB | |
| Zone with 1,000 NPCs, 300 players, a 200-NPC raid fight | ~1 MB | ~350 KB |
| One delta in that fight (moving NPCs, changed HP, hate, buffs) | ~20-60 KB; S5-19's live test (`s5_19_copy.sh`, written, not yet run) reports bytes per second and zone-thread time per delta for one GM's load (16.19) | ~10-20 KB |
| Uid sets of all sections, once per refresh period | ~10 KB (1,300 uids × 8 bytes) | |

## 6. Saving and loading in code

### 6.1 Code

| Piece | Where | What |
|---|---|---|
| Writer and reader | `common/zone_state/format.{h,cpp}` | container, sections, varints, tags, CRC, compression, digest; no zone code, unit-tested alone. Built (S5-1): `BlobWriter`, `Fields`/`NestedList`, `ParseBlob`, `FieldView`, `CheckSections` (5.4's major rule), `StateDigest`, and `RecordMap`, the backup's map of 8.1 (applies fulls and deltas with the `base_seq`, replace, uid set and digest checks, and writes itself out as a full) |
| Schema | `common/zone_state/schema.h` | section ids, majors and minors, tag numbers per record kind |
| Per-class save and load | `zone/zone_state_*.cpp` | `SaveState(Writer&)` / `LoadState(Reader&, LoadContext&)` / `ApplyState(Reader&, LoadContext&)` (update a live object from a record, for the shadow zone) on `Zone`, `Spawn2`, `NPC`, `Mob` parts, `Client`, `Corpse`, `Doors`, `Object`, `Trap`, `Aura`, `Beacon`, `QuestManager`, `LuaParser`, `AddonHost` and each phase-one system |
| Driver | `zone/zone_state.{h,cpp}` | `TakeFull`, `TakeDelta`, `LoadFull`, `ApplyDelta` (to bytes or to a shadow zone), `Verify` |
| GM command | `zone/gm_commands/zonestate.cpp` | `#zonestate save|load|diff|size|digest|verify` (section 14) |

`LoadContext` holds the entity map (id → new object) and the clock rebase, so references are fixed up after all
entities exist.

### 6.2 Load order

1. Check the header: magic, CRC, zone, epoch, content version (map that version, or take the current one and run the
   swap follow-ups, content-registry.md 15). Check every section's major.
2. Build the zone shell: content, maps, grids (as boot does, without spawning).
3. Ids: set the free queue, `uid_era` and uid counter (section 3); a takeover then takes a new era (rule 1).
4. Create every entity with its saved id, quietly (rule 6): spawns, NPCs, pets, corpses, doors, objects, traps and
   the rest; players as placeholders waiting for their session (section 12).
5. Fix references: targets, owners, hate lists, buff casters, followers, containers' users, quest timer owners.
6. Load sub-records: buffs (with retired records), AI state, timers rebased.
7. Quest state: quest timers, Lua upvalues, encounters; then add-ons (`on_reload(old_state)`).
8. Phase-one systems.
9. `Verify` (5.3): digest and record count equal the header's; every reference resolved or cleared with a log line.
10. Raise `zone.resumed`; start ticking at `seq + 1`.

A failure in steps 1-9 abandons the load: the zone is not started and the snapshot is marked failed (section 11).

### 6.3 Round trip

The main test of the whole design: save a zone, load it into a fresh zone, save again, and compare the bytes (rule
5). It runs in unit tests on a scripted zone and live on the test server with `#zonestate verify` (which does the
round trip into a scratch zone that never ticks and prints the first differing field).

## 7. Planned moves

### 7.1 Before the freeze: the shadow zone

hs-control asks the target host to prepare the zone and opens the state link from the source. The target does not
keep bytes, as a backup does: it builds a **shadow zone**, a full `LoadFull` (6.2 steps 1-9) into a zone that never
ticks, raises no events and has no clients, and then applies every delta to the live objects with `ApplyState`
(create, update, remove by uid). So when the freeze comes, the shadow is one delta behind.

Why: without a shadow, step 4 below would have to do the whole load (create ~1,300 entities, fix references, restore
buffs and AI, load the Lua chunks and set the upvalues of up to 397 scripts, reload add-ons, verify), which 9.5
budgets at about a second. That cannot fit a hitch under a second with the reconnect on top.

Cost: a shadow costs the memory of a loaded zone (less than ~170 MB a zone process uses today, plan baseline, once
maps are shared), only while the move is prepared, and the CPU of applying deltas on the target's job pool. A host
prepares at most `ZoneState:ShadowsPerHost` (2) at once. If the target is already this zone's backup, it builds the
shadow from its record map. Question 12.

### 7.2 The move

| Step | Who | What | Budget |
|---|---|---|---|
| 0 | source | Wait until no zone-in or zone-out is in flight (client-resume.md 8 step 0); world holds new zone-ins for this zone | ≤ 10 s, else abort |
| 1 | source zone thread | At the tick boundary (after `SwapIfPrepared`), pause (zone-hosts.md 4.3): no game logic runs, no timer advances; client packets, world, websocket and API messages are queued (7.3) | 0 |
| 2 | source | Take the final delta at seq S (flag "move"), including every player's full record (7.5) | ≤ 20 ms |
| 3 | link | Send it (same machine: loopback; LAN: one TCP stream) | ≤ 10 ms |
| 4 | target | Apply it to the shadow, check the digest (5.3), answer "ready" with the digest | ≤ 100 ms, **to be measured** |
| 5 | target | Take ownership: epoch E → E+1 for this zone (9.2), `MoveLeases` (world-ha.md 5.5), tell world the new owner (S5-14) | ≤ 20 ms |
| 6 | source | Tell each client to move (client-resume's `move`, or the fallback of 7.6); forward queued messages (7.3) | ≤ 10 ms |
| 7 | target | Start ticking at S+1; NPCs move again | |
| 8 | clients | Reconnect to the target; carry-over, resync and merge (client-resume) | ≤ 500 ms |
| 9 | source | Keep the frozen zone for `ZoneState:SourceHoldSeconds` (10), forwarding late messages; then free it | |

NPCs stand still for steps 1-7. With the shadow that is about 150 ms if step 4 meets its budget. A player sees the
world stop until their client is on the target: the plan's "hitch under a second". **The step 4 budget is an
estimate:** S5-17 measures it on a busy zone, both with the shadow and with a load from bytes, and reports each step's
time before the budgets here are taken as met. If the shadow cannot meet it, the honest budget is about 1-1.5 s of
NPC stop (a load from bytes) and the owner is told before seamless moves are built on it.

client-resume.md 8 (steps 2-4) agrees: the target applies the final delta to its shadow, verifies it and builds the
placeholders; the load itself happens before the freeze.

### 7.3 Messages during a move

The tick boundary is not the only way state changes (2.2). During a move:

1. At step 1 the source queues every outside input per zone: world messages (zone-hosts.md 4.3 already queues them
   at the top of `WorldServer::HandleMessage` while paused), and websocket and sidecar API calls (the same check at
   their entry points). Client packets wait in the streams (zone-hosts.md 4.3).
2. Messages that were handled before step 1 are in the snapshot. Messages queued after step 1 are not.
3. After step 5, the source sends its queue over the state link to the target, in arrival order, followed by an
   "end of forward" marker once world has acknowledged the new owner. Until the source frees the zone (step 9) it
   forwards anything world still sends it.
4. The target handles forwarded messages in its first ticks, in order, and holds messages world sends it directly
   until the "end of forward" marker, so order is kept.
5. If the move aborts, the source handles its queue itself when it resumes, as zone-hosts.md 4.3 does after a pause.

So a cross-zone signal or a tell sent during the freeze arrives exactly once.

### 7.4 Abort

- Any failure before step 5 (target refuses the format, the digest does not match, link drops, step 4 takes longer
  than `ZoneState:MoveFreezeBudgetMS`, 750) aborts: the source resumes and runs on. Players saw a short stop.
- After step 5 the target owns the zone. If it then fails, it is a crash on the target (section 9), with the source's
  held copy as a fresher snapshot than the backup's.

### 7.5 Players in a planned move

The source is paused and its memory is the newest state, so the move carries each player's whole in-memory character
(section 5.2, `player_full`): the target does not load 300 characters from the DB. Every item and coin change has
already been committed by its unit (world-ha.md 6), so the in-memory items equal the DB's. The record carries the
lease's `unit_seq` and `save_seq` (world-ha.md 5.2); the target uses the carried copy only when both equal the
lease's at step 5, and otherwise loads that character from the DB. The source never saves a moved character after
step 1 (client-resume.md 8 step 4).

### 7.6 Without the client changes: a move with a loading screen

Until the client-resume client changes are approved and built (and for clients without the resume bit), a move can
still keep the zone running; only the players reload. Two facts shape this fallback:

- A RoF2 client does not send `OP_ZoneChange` for a zone request into the zone it is in; the server does a local move
  instead (`zone/zoning.cpp:1053-1055`).
- But the code already has a way round it, used by evacuation: the server asks the client to zone to a **decoy**
  zone id (1, or 2 when the player is in zone 1) and keeps the real target in `zonesummon_id`; the client answers
  with `OP_ZoneChange` and the server routes the player to the real zone (`zone/zoning.cpp:996-1024`, and
  `EvacToSafeCoords` setting the target to the current zone in `Handle_OP_ZoneChange`).

The fallback:

1. Steps 0-5 of 7.2 as above, so the target zone runs from the shadow at S+1 with NPCs, corpses, quests and add-ons
   intact. In fallback mode the target makes **no placeholders**: players arrive as fresh `Client`s.
2. Before step 1 the source saves every client (a full `Save` in a unit), so the DB holds position, buffs, vitals and
   exp. The lease stays with the source until the client zones out.
3. World routes zone-ins for this zone to the target from step 5 on. Today it cannot: `ZSList::FindByZoneID` returns
   the first server with that zone id and instance 0 (`world/zonelist.cpp:219-229`), and the zone-to-zone path uses
   it to pick the ingress server (`world/zoneserver.cpp:851-855`). With two processes registered for one zone the
   answer is ambiguous. S5-14 makes world register zone ownership per host and epoch, so the lookup returns the owner.
4. Step 6 sends each client the decoy zone request with a new zone mode, `ZoneMoveOut`, which sets the target to the
   current zone and position. The paused source answers only `OP_ZoneChange` from these clients: no save (step 2 did
   it), lease released in a unit, `ServerOP_ZoneToZone` to world, which sends the client to the target.
5. On the target the player zones in as today: a new `Client`, a **new entity id**, loaded from the DB.
6. References to players in the zone are kept by **character id** (3.2: hate entries and feign memory already carry
   it; buff caster and target records carry it in fallback mode). When a character zones in, every parked reference
   to that character id is re-keyed to the new entity: NPC hate (the NPC stays engaged), buffs it cast on NPCs, NPC
   targets, its pet's owner id, group membership. Until it arrives, a parked hate entry does not count for target
   choice and the NPC holds its place instead of resetting. After `ZoneState:ResumeWaitSeconds` (30) the parked
   references of characters that did not arrive are dropped.
7. Lost in the fallback: a cast in progress, open trades (cancelled), open loot and merchant windows, the player's
   entity id. Kept: items, coin, position, buffs, exp, the zone's NPCs and their fights.

What the player sees: a loading screen into the same zone, at the same place, with the fight still going. It works
with stock-protocol clients because nothing in the client changes. Question 5.

### 7.7 Hot patch

A hot patch is a planned move of every zone to a host on the new build, a few zones at a time (hot-patch-ops.md 7
decides how many). The only difference from a rebalancing move is that source and target builds differ, so 5.4's
compatibility check runs first.

## 8. Continuous copies

### 8.1 The stream

Every zone with a backup sends its backup host, over the **state link** (step5-plan.md: a servertalk connection from
the source host to the target host's TCP port with the same number as its UDP resume port, identity `"ZoneState"`,
one ServerOP `ServerOP_HsZoneState` 0x47C9 whose body is an HSZS or HSZD blob, a forwarded message, a session chunk or
a JSON control message; S5-17 builds it, S5-19 adds the stream):

- once, a full copy (HSZS);
- every `ZoneState:DeltaIntervalMS` (200), at a tick boundary, one delta (HSZD) with every record that changed since
  the last delta (8.2), plus 1/N of all records (the **rolling refresh**), so every record is sent again at least
  every `ZoneState:RefreshSeconds` (5);
- once per refresh period, per section, a **uid set** record (op 3): the sorted list of live uids. The backup drops
  every record in that section whose uid is not in the set. So a lost or mis-applied removal heals within 5 s, like a
  lost upsert;
- a heartbeat every 100 ms when there is nothing else.

The backup keeps the records as bytes in a map by (section, uid). It applies a delta only if the delta's `base_seq`
equals the seq its map is at; otherwise it refuses the delta and asks for a full (flag "resync"). After each delta it
checks the digest and record count (5.3) and asks for a full on a mismatch. The zone sends a requested full from its
job pool after serializing on the zone thread (about the cost of one `#zonestate save`; measured in S5-19). The backup
never runs the zone.

Every `ZoneState:FullEverySeconds` (30) the backup also writes its map as an HSZS file to local disk
(`<state dir>/<zone>-<instance>/<seq>.hszs`) and keeps `ZoneState:KeepFulls` (5) of them, aged at least 30 s, 2 min,
5 min, 10 min and 30 min apart, for crash-loop protection (section 11). Section 11.4 says how these files follow the
zone when it changes host.

### 8.2 How a delta is made

On the zone thread, at the tick boundary, for each record:

1. **Quiet check.** A cheap fingerprint per entity (HP, mana, quantized position, buff count and first-slot spell,
   hate list size and top entry, running-timer count, flags, and the entity's **generation**) is compared with the
   last one sent. Unchanged and not due for refresh: skip without serializing. Most idle NPCs stop here.
2. **Serialize** the record into a per-zone scratch buffer.
3. **Hash** it (64-bit FNV-1a); if it equals the last sent hash, drop it. This catches fingerprint false alarms.
4. Otherwise add it to the delta, and keep the new hash and fingerprint.

The **generation** is a per-entity counter, bumped by the mutators the fingerprint does not see: NPC loot
(`AddItem`, `RemoveItem`, coin changes), entity variables, special abilities and runtime stat overrides, waypoint and
grid changes, roambox, and door and object state. Zone-level records have one generation for the zone section. The
**Lua and add-on sections** use a "ran" flag instead: a script chunk or add-on that ran any handler since the last
delta is captured again; one that did not is skipped (its state cannot change without running).

Removals are recorded when an entity is removed from the entity list (one hook in `EntityList`'s remove paths), and
the uid sets of 8.1 heal any removal that is missed.

Reading live objects can only happen on the zone thread (plan, "Threading model"); compression and sending run on
the job pool. Budget: ≤ 2 ms of zone-thread time per delta for 1,000 NPCs and 300 players, measured with Tracy in
the 300-bot test; if over, step 2 moves to copying the plain fields into a buffer and serializing on the job pool.
(Wave 15 measured 3.4-4.3 ms with about 200 NPCs; S5-19b builds that step 2, with a worker per stream: 16.19b.)

Why not dirty flags set by every setter: there are hundreds of setters across 46 + 63 timers and ~370 data members
each in `Mob` and `Client` (approximate count of member lines in `zone/mob.h`, `zone/client.h`), and one missed setter
means a silently stale backup. The hash compare cannot miss a change it looks at; the fingerprint and the generation
decide how often to look, and the rolling refresh bounds any miss to 5 s.

### 8.3 Recovery point by kind of state

| State | How a change reaches the backup | Age in the copy at a crash |
|---|---|---|
| HP, mana, endurance, position, buffs (count, first slot), hate (size, top), running timers, flags | fingerprint | ≤ 200 ms |
| NPC loot, entity variables, special abilities, overrides, waypoints, doors, objects | generation | ≤ 200 ms |
| Quest Lua state and add-on state | "ran" flag | ≤ 200 ms |
| Anything else that changes without touching the above (for example a buff's later slot changed in place, a hate entry below the top changed without the size changing, a timer's period changed) | rolling refresh | **≤ 5 s** |
| Items, coin, ground items, world containers, player corpses | the DB, per unit | none lost (section 10) |

The fourth row is a real departure from the plan's "~200 ms": for that state the recovery point is the refresh
period. Shortening `RefreshSeconds` lowers it at the cost of bandwidth and zone-thread time (S5-19 measures both at
5 s and 1 s). Question 8.

### 8.4 Cost on the backup

Memory per zone: the record map (about the compressed full size, ~350 KB for a busy zone, 5.5) plus the files on
disk. A host backing up 30 zones holds about 10-20 MB, against ~170 MB for a loaded zone process today (plan,
baseline).

## 9. Crash takeover

### 9.1 Detection

| Event | Who sees it | Time |
|---|---|---|
| Host process exits (segfault, abort, kill) | hs-node (`waitpid`) tells hs-control | at once |
| One zone thread stuck (an endless Lua loop, a deadlock) on a host whose other zones run | the host's watchdog (zone-hosts.md 4.7) | `zone_host.stuck_abort_seconds` |
| Whole host hangs | hs-node's watchdog; hs-control loses the host link; the zone's owner lease stops being renewed (9.2) | ~3 s |
| Machine dies | hs-control loses hs-node and the hosts; owner leases lapse | ~3 s |
| State link lost, everything else up | the backup misses heartbeats | not a takeover (9.3) |

hs-control decides (it alone, so two backups never both take over), runs the crash-loop check (section 11), and tells
the backup host to take over the zone. A takeover always waits for one of: the old host's process has exited
(hs-node), or the zone's owner lease has expired in the DB (9.2). Never on a missed heartbeat alone.

**A stuck zone thread.** The process cannot kill one thread, and a hung thread could wake up after its zone was
taken over. So a stuck zone is never taken over while its host lives:

1. Each zone thread writes the start and end of every tick to an atomic (zone-hosts.md 4.3 phase 8). The atomics
   live in a small **tick page**: a file in the state dir that the host maps shared, one slot per zone (zone key,
   last tick start, last tick end). It survives the host's death.
2. The host's watchdog sees a zone whose tick has not ended for `stuck_abort_seconds` and aborts the host with
   `SIGABRT` (zone-hosts.md 4.7). The crash handler writes the crash record naming the stuck zone as the cause
   (11.1). Every zone on the host is then taken over; only the stuck zone's count rises.
3. If the whole host is hung, hs-node sends `SIGABRT` first and `SIGKILL` 5 s later. After a `SIGKILL` no handler
   ran, so hs-node reads the tick page: a zone whose tick started and did not end more than `stuck_abort_seconds`
   ago is named as the cause. If none is, the hang counts against the host.

zone-hosts.md question 3 decides `stuck_abort_seconds` (60 proposed there). For zones with a backup this design
recommends 10 s, because the zone's players are frozen until it fires.

### 9.2 One owner: the epoch and the lease

`hs_zone_owner` (player DB, section 14) holds each running zone's owner host, epoch, uid era and lease:

- **Take:** `UPDATE ... SET epoch = E+1, host = ?, lease_until = NOW(3) + INTERVAL ? MICROSECOND WHERE zone_id = ?
  AND instance_id = ? AND epoch = E` (one row changed, or the take fails).
- **Renew:** the host's control thread (not the zone thread), every `ZoneState:OwnerRenewMS` (1,000), for each zone
  it owns: `UPDATE ... SET lease_until = NOW(3) + OwnerLeaseMS WHERE ... AND epoch = mine AND host = me`. It renews a
  zone only if that zone's tick page slot shows a tick ended in the last `OwnerLeaseMS`. One clock: the DB's.
- **Self-stop:** a host that cannot renew a zone's lease (DB unreachable, or 0 rows because the epoch moved) for
  `ZoneState:OwnerLeaseMS` (3,000) stops ticking that zone and drops its clients, **whatever its world link does**.
  0 rows (the epoch moved) stops it at once. The self-stop acts only when `Hailstorm:UnitMode` is 2 or more (the
  fence is on, world-ha.md); below that the host logs "would stop" and keeps the zone running, so S5-13 changes
  nothing on a server that has not switched the fence on.
- **Takeover order:** hs-control waits until the old host has exited or `lease_until` has passed, then takes the
  epoch, then `MoveLeases` (world-ha.md 5.5), then tells the backup to load. (A zone's own boot takes the epoch at
  once, also from a live owner; the renewer is one thread per process; 16.15 has the details as built.)

**Fencing every write.** Every DB write a zone makes runs in a world-ha.md unit (6.1), fenced at commit:

| Writes | Fence | Where |
|---|---|---|
| For a character: `character_data`, currency (the 17 `SaveCurrency` paths, `zone/client.cpp:1031`, `:2848-3010`, `zone/client_process.cpp:1666`), inventory, buffs, tasks, faction, AAs | the character's online lease (`holder_id`, `holder_epoch`), which `MoveLeases` moves to the new owner | world-ha.md 6.3 |
| For the zone: `hs_zone_effects`, `hs_ground_items`, `object_contents`, `respawn_times`, `merchantlist_temp`, spawn conditions, `zone_state_spawns` | **zone participant**: `SELECT epoch FROM hs_zone_owner WHERE zone_id = ? AND instance_id = ? LOCK IN SHARE MODE` must equal the zone's own epoch | added to world-ha.md's unit by S5-13: a unit that touches a zone-owned table adds the zone as a participant |

So a cut-off old owner can write nothing after the takeover, for characters or for the zone, with no timing
assumption. `hs_zone_owner` is in the player DB because it must be in the same transaction as the items when the
schemas move to separate servers (databases.md, "Today: four schemas on one server").

### 9.3 Partial partitions

| Cut | What happens |
|---|---|
| State link only (owner and backup cannot talk; both reach world, the DB and hs-control) | no takeover: the owner renews its lease. The link is reopened; the backup asks for a full. hs-control alerts "zone without backup" after `ZoneState:LinkTimeoutMS` (1,000) |
| Owner cut from the DB | the owner cannot renew and stops its zones after `OwnerLeaseMS`; its unit commits fail (poison, world-ha.md 6.4); hs-control takes over once the lease has passed |
| Owner cut from hs-control and world, DB still reachable | the owner keeps renewing and the zone runs on for its connected clients; no takeover. hs-control alerts. (Zones without a world link already lose cross-zone traffic today.) |
| Owner cut from everything | lease lapses after `OwnerLeaseMS`; the owner stops itself; takeover |

### 9.4 Load

The backup host loads its record map as a full snapshot (section 6.2), with a new uid era (rule 1), then:

1. Applies `hs_zone_effects` rows newer than the snapshot (section 10) and reads `hs_ground_items`.
2. Players: for each player in the copy, loads items and money from the DB, and takes soft fields from the copy when
   the copy's `save_seq` equals the lease's, else from the DB (3.11, world-ha.md 8.1). So progress lost is at most the
   ~200 ms window (or 5 s for 8.3's fourth row); only when no copy is usable is it the autosave interval (45 s after
   W5-6).
3. Trades open in the copy are cancelled. Loot windows are closed. Offers are kept or cancelled as 3.11.1 says.
4. Reward credits from `hs_zone_effects` (10.3) are armed for the replayed ticks.
5. Raises `zone.resumed` with "takeover" in its data, so add-ons and scripts can tell.

### 9.5 Timeline

| t | What |
|---|---|
| 0 | crash |
| 0-3 s | detection (9.1) and hs-control's decision; for a hung host, the lease expiry |
| +0.1 s | epoch taken, leases moved |
| +~1 s | zone built from shared maps and the record map (plan: "about a second"; measured in S5-20) |
| 2-4 s | clients, silent for ~2 s, reconnect to the backup's address they got at zone-in (client-resume) |

NPC actions in the last ≤ 200 ms before the crash happen again. Anything with items, money or a script's reward is
already in the DB and is not repeated (section 10). A host that crashed outright is seen at once by `waitpid`, so the
2-3 s target holds for crashes; a hang adds the lease or abort time.

### 9.6 After a takeover: the new backup

The zone now runs on its old backup host B and has no backup. hs-control picks a new one by zone-hosts.md 6.3's rule
(the lowest-load host other than B, on another machine when there is one). With two hosts the only choice is the old
primary's host A, once hs-node has restarted it; until then the zone runs without a backup and the Cluster page shows
it. B sends the new backup a full copy, then the stream, and **the kept fulls** (11.4).

## 10. Items, money and rewards across a takeover

The copy can be behind the DB. Items, money and rewards must not be lost or doubled in that window, so none depends on
the copy.

### 10.1 Units and effects

Every DB write a zone makes runs in a world-ha.md unit, fenced as in 9.2. This design owns `hs_zone_effects` (player
DB, built whole in S5-12; step5-plan.md settled that world-ha.md does not build a table of its own): rows that record
what a committed unit did to zone state, with the zone's seq at commit and the uid of the entity it touched, written
inside that unit (world-ha.md 8.3, R-W1). On restore, rows with `zone_seq` above the snapshot's seq are applied in
`id` order before the first tick. The kinds:

| Kind | Written in | On restore | Note |
|---|---|---|---|
| 1 `corpse_item_taken` | the loot unit | remove that loot entry from the corpse | none |
| 2 `object_taken` | the pickup unit | remove the object, or decrement a ground spawn | none |
| 3 `object_dropped` | the drop unit | create the object (from `hs_ground_items`, 10.2) | none |
| 4 `npc_died` | the unit that commits the death (the tick's catch-all unit when no packet caused it), with the dying NPC's uid, the corpse's uid and its rolled loot | the NPC stays dead, its spawn's timer comes from `respawn_times`, and its corpse is made with the recorded loot (minus kind 1 rows for that corpse uid) | **always written** (world-ha.md R-W3): without it the NPC dies again in the replayed window and rolls its loot again |
| 5 `merchant_stock` | buy and sell units | reload that NPC's stock from `merchantlist_temp` | none |
| 6 `grant` | any unit **not** opened by a client packet (quest timer, signal, event bus dispatch, NPC death handler) that gives a player an item, coin, exp or AA exp | becomes a reward credit (10.3) | new kind; columns used: `entity_uid` = the source's uid (the NPC, or 0 for the zone), `slot` = a 32-bit event key (hash of event type and timer or signal name), `character_id`, `item_id`, `charges`, plus a coin and exp amount |
| 7 `container_changed` | a unit that writes `object_contents` | reload that container's contents from `object_contents` | new kind |

**Retention** (world-ha.md R-W2). The rollback load (11.3) needs rows back to the oldest kept full, so a zone deletes
its rows only below the seq of the **oldest** full its backup still keeps (at most about 30 minutes of rows), and
world's hourly sweep keeps rows newer than `ZoneState:CrashWindowMinutes` + the oldest full's age. (As built, 16.12: the sweep runs every 60 s in batches.)

### 10.2 Ground items

Dropping an item writes a row to `hs_ground_items` in the unit that removes it from the inventory; picking it up
deletes the row in the unit that adds it to the inventory. Decay deletes the row. A zone loads its ground items at
boot and at takeover; the copy only maps rows to entity ids. Today dropped items vanish when the zone stops (2.6);
with this they last until they decay (question 3).

### 10.3 Rewards in the replayed window

A quest timer, a signal or an NPC's death handler that fired in the lost window gave its reward in a committed unit.
The copy does not know, so after a takeover the same timer fires again (timers are carried as remaining ms, 3.9) and
would give it again. Kind 6 rows prevent that:

1. At restore, every kind 6 row with `zone_seq` above the snapshot's seq becomes a **credit**: (source uid, event key,
   character id, what was given).
2. While credits remain, a grant made in a unit not opened by a client packet looks for a credit with the same source
   uid, event key, character and item or amount. If one exists, the grant is skipped (the player already has it), the
   credit is used up, and a log line is written. Exp and AA exp grants are matched the same way.
3. Credits left after `ZoneState:ReplayCreditSeconds` (5) are dropped: the replay took a different path (random
   rolls differ), and the player keeps what the first run gave.

Grants opened by a client packet (hand-ins, merchants, loot) need no credit: the client does not send the packet
again, and the unit committed. An NPC that died in the window stays dead (kind 4), so its death handler does not run
again.

### 10.4 Merchants and trades

Merchants: the temporary stock is written per sale already (`zone/zone.cpp:461-521`), so on takeover it is read from
`merchantlist_temp`. The player's side of a sale is in the same unit (world-ha.md 7).

Trades: all or nothing in one unit (world-ha.md 7). A crash before the commit leaves both inventories as they were;
after the commit, both are saved. The copy never decides a trade.

## 11. Crash-loop protection

### 11.1 Which zone crashed

A host runs many zones, and a segfault takes them all down. The crash is counted only against the zone that caused
it:

- Each zone thread sets a `thread_local` zone key before it ticks (zone-hosts.md 4.7).
- The host's crash handler writes that key, the signal and the thread kind (zone, network, database, job) with
  `write(2)` to the crash record (zone-hosts.md 4.7), async-signal-safe, then dies as before. A watchdog abort writes
  the stuck zone's key instead (9.1).
- hs-node reads the crash record, or after a `SIGKILL` the tick page (9.1), and reports it with the exit. A crash on a
  zone thread, a job-pool task tagged with a zone, or a stuck zone counts against that zone. A crash elsewhere counts
  against the host only; its zones are taken over normally and their counts do not change.
- A crash while **loading** a snapshot counts against that zone and marks that snapshot bad at once.

### 11.2 Where a takeover loads

A snapshot that made its zone crash once may crash again when loaded, and on a shared backup host that would take
down every other zone there (a "poison" snapshot). So:

| Cause of the crash | Where the takeover loads the zone |
|---|---|
| a crash against the host, or another zone on it | the backup host, as normal |
| a crash against this zone | an **isolation host**: a fresh one-zone host process that hs-node starts on the backup's machine (zone-hosts.md 6.3, `max_zones` 1), loaded from the backup's record map, which the backup hands over the state link. The zone stays isolated until the crash window ends without another crash, then moves back by a planned move |

Cost: one more process per zone-attributed crash, for at most the crash window. Question 11.

### 11.3 The ladder

Counts are per zone and instance, within `ZoneState:CrashWindowMinutes` (30), kept by hs-control and written to
`hs_zone_incidents` (logs DB) so they survive an hs-control restart.

| Crash in the window | What the takeover loads | The copy |
|---|---|---|
| 1st | the backup's latest state (section 9) | |
| 2nd | a **rollback load**: the newest kept full that is at least `ZoneState:CrashRollbackSeconds` (120) older than the first crash, with the DB's facts applied on top (below) | the latest copy is quarantined |
| 3rd | the zone fresh, as a cold boot with no state (players reconnect into it; items are safe in the DB) | all copies quarantined |
| 4th | nothing: the zone stays down and the admins are alerted (dashboard, audit). Players who reconnect are sent to their bind point | |

**DB facts on a rollback load.** The player DB is current; the snapshot is minutes old. Loading it as it is would
bring back NPCs killed and looted since, with their loot already rolled, to die and drop it again. So after loading
the older full and before the first tick:

1. Every `hs_zone_effects` row with `zone_seq` above the snapshot's seq is applied (10.1), which is why retention
   keeps them back to the oldest kept full. Kind 4 rows kill NPCs that died since and make their corpses with the
   recorded loot; kind 1 rows then remove what was looted from them, by the corpse uid that kind 4 recorded.
2. `respawn_times` wins for every spawn point: a spawn whose row shows a death after the snapshot's `wall_ms` has its
   NPC removed (if kind 4 did not already) and its timer set from the row.
3. `hs_ground_items`, `object_contents`, `merchantlist_temp` and player corpses are read from the DB as at every load.
4. Players: items from the DB; soft fields from the DB (the old snapshot's `save_seq` is behind).
5. Reward credits are not armed: the replayed window is minutes long and its events will not repeat in order. Quest
   and Lua state is from the old snapshot, so a scripted event can run again from an earlier phase; its rewards are
   the one remaining duplicate risk, and question 9 offers the alternative that has none.

### 11.4 Kept fulls follow the zone

The kept fulls are written on the backup's disk (8.1). After the first takeover the zone runs on that host, and its
new backup (9.6) has none of them; if the host then dies, they are gone, and rung 2 has nothing to load. So:

- At takeover, the zone's new owner keeps the fulls it already holds and sends them to the new backup over the state
  link, after the first full. The new backup stores them as its own kept fulls, with their original seq and
  `wall_ms`.
- Each kept full is a few hundred KB compressed (5.5), so five cost about 2 MB to send.
- If no kept full older than the first crash reaches a live host, rung 2 is skipped and the second crash loads fresh
  (rung 3). The incident row says so.

### 11.5 Never bounce

After a takeover the zone stays on its new host. It moves again only by the ladder or by a planned move that an admin
or the balancer starts, and the balancer leaves a zone that crashed in the window alone (pinned) until the window ends.

With several hosts, a takeover never goes back to the host the zone came from within the window. With **two hosts**
that cannot hold: a second crash on B can only go to A. So "never bounce" is defined as:

- **the same snapshot is never loaded twice**: each rung loads something different, so a crash can never loop on one
  copy between hosts;
- no automatic move of the zone in the window except a ladder step;
- with N ≥ 3, the ladder also prefers a host the zone has not crashed on in the window.

Question 10.

Quarantine: the snapshot files and the crash record go to `<state dir>/quarantine/<zone>-<time>/` with a short
`incident.txt` (build, seq, signal, thread), kept for `ZoneState:QuarantineDays` (7). `#zonestate load <file>` on a
test server loads one for debugging.

## 12. Players: the interface with client-resume

| This design gives | Client-resume gives |
|---|---|
| The player's record (section 13 of the snapshot) with its entity id, kept on the target | The session blob (section 15): resume token check data, stream state it needs, input queued during the freeze. Opaque here; at most `ZoneState:SessionBlobMax` (4 KB) per player |
| On the target, a **placeholder** `Client` with the old entity id, waiting `ZoneState:ResumeWaitSeconds` (30) for its session, after which it goes link-dead as today | The reconnect that binds a new session to the placeholder by token (client-resume.md 7.3) |
| The move signal at step 6 of 7.2 and the takeover signal at 9.4 | The client messages (move, resend, merge) and the client changes |
| The free-id queue with recently freed ids and their age: on the target, an id freed less than `ZoneState:IdCooldownSeconds` (10) before the snapshot is not handed out again until the cooldown passes | The merge rules in the client: spawns not in the resend are removed; a spawn whose id the client knew as something else is replaced |
| The backup host's address for each zone, from hs-control, to put in the zone-in message | The zone-in field and the client's 2 s silence rule |

**Placeholders without a stream.** A `Client` is built around its `EQStreamInterface` (`Client(EQStreamInterface*)`,
`zone/client.h:259`; `eqs` is used directly, for example `Disconnect()` at `:700`). The only stream-less constructor is
for tests and mocks (`zone/client.cpp:87-89`, used by `zone/cli/tests`). A placeholder has no stream yet. S5-15 adds
client-resume.md 7.3's `BufferedStream`: it reports `ESTABLISHED`, yields no input and keeps every packet queued to
it, in order, up to `Zone:ResumeBufferKB` (256 KB), so game code that sends to a placeholder (a group update, a buff
fade) is safe and the player gets those packets at attach; and `AttachStream`, which swaps in the real stream when
the session binds. What a full buffer drops is covered by the resync the client gets on attach (client-resume.md
10).

**As built in S5-15.** `BufferedStream` is `common/net/buffered_stream.{h,cpp}` (unit test `BufferedStreamTest`). Each
packet counts its payload, its 2-byte opcode and 16 bytes of overhead against `Zone:ResumeBufferKB`. The overflow rule:
a packet that does not fit first drops every buffered packet the resync replaces (`OP_NewSpawn`, `OP_ZoneSpawns`,
`OP_DeleteSpawn`, and `OP_ClientUpdate`, `OP_NPCMoveUpdate`, `OP_MobUpdate`, `OP_MobHealth` of other spawns than the
player's own), and itself if it is one of those ("trimmed"); if it still does not fit, everything buffered and the
new packet go ("overflowed": the attach uses the full resync scope and logs the loss). Packets after an overflow are
buffered again under the same rule. The buffer counts its replaceable packets as they come and go (judged again
when the own spawn id changes), so a full buffer holding nothing replaceable drops a replaceable newcomer without
scanning itself. The placeholder side is `zone/client_placeholder.cpp`:
`Client::MakePlaceholder(version, ip, port, wait_ms)` (a `CLIENT_CONNECTED` `Client` on a `BufferedStream`; the
loader, S5-16, sets its old entity id and fills it from the record), `Client::AttachStream(stream, before_flush)`
(swap; `before_flush` sends `accepted` first, client-resume.md 7.5; then the buffer in order; then the old stream or
buffer is closed and deleted; returns `overflowed`/`trimmed` for the resync scope; refused, with `attached` false and the stream left to the
caller, when the client is not `CLIENT_CONNECTED` or its buffer has expired or closed: the caller answers reason 5),
`Client::HoldOnBuffer` (the
dead stream swapped for a buffer, for C5-4b's case A2) and `Client::PlaceholderWaitMs`. The wait is
`ZoneState:ResumeWaitSeconds` (30; S5-15 adds the rule): when it runs out the buffer expires and reports `CLOSED`, so
`Client::Process`'s stock lost-link branch takes the player link dead as today. `client_placeholder_test` is the zone
CLI test `tests:client-placeholder` (`utils/zone_state/smoke/client_placeholder.sh`).

The fallback of 7.6 uses no placeholders: players arrive as new `Client`s and references are re-keyed by character
id.

Open point for both designs: whether queued input from the freeze is replayed on the target (here: carried in the
blob, step 6) or dropped and resent by the client. client-resume.md 8 step 4 carries it as a carry-over; this design
carries it either way.

## 13. Interfaces with the other step 5 designs

| With | This design needs | This design provides |
|---|---|---|
| Zone hosts | one `quest_manager`, one Lua parser and one set of phase-one globals per zone (2.5), through zone-hosts.md's `thread_local` globals (zone-hosts.md 4.1); a per-zone clock base; the job pool; the inbox and pause with world messages queued (4.3-4.4), extended to websocket and API calls; the watchdog and crash record (4.7) with the tick page (9.1); placement and backup choice (6.3); isolation hosts; the state link (TCP, one stream per zone pair) | `TakeDelta`, `LoadFull`, `ApplyDelta` and `ApplyState` that run on the zone thread with no globals |
| World-ha | units with fencing (W5-5b, W5-5c), leases with `unit_seq`/`save_seq` and `MoveLeases` (W5-4a), the save policy (W5-6), the rules R-W1-R-W3 that `hs_zone_effects` (this design, 10.1) keeps; the zone participant in a unit (9.2) | the entity uid (rule 1), the snapshot seq for `zone_seq`, the soft-field list additions (skills, faction) |
| Client-resume | the session blob, placeholders' attach, the move and takeover signals, the client's retry of content-feed requests | the player record, placeholders, `IdCooldownSeconds`; agreement on where the target's load happens in a move (7.2) |
| World | **zone ownership per host and epoch** (S5-14): `ZSList` registers the owner of each zone and instance with its epoch, `FindByZoneID` and the instance lookup return the owner, cross-zone messages go to the owner, and a second registration for a zone is a shadow or a held source, never routed to; rebuilding groups, raids and shared tasks after a takeover | the zone's group, raid and expedition ids in the copy; "owner changed" at step 5 of a move and at takeover |
| hs-control / hs-node | move, take-over and prepare commands; crash records and the tick page; owner leases; isolation hosts; backup reassignment | step timings, digests, failures for the Cluster and Dashboard pages |
| Content registry | the content version mapped at load, or a swap to the current one | header's set, version, build hash; retired records |

## 14. Numbers and names proposed

The step 5 plan file is the list of record; these are this design's proposals.

**Magics:** `HSZS` 0x535A5348 (full), `HSZD` 0x445A5348 (delta). Distinct from the step 4 list
(step4-plan.md, "Magics") and from the other step 5 magics (step5-plan.md).

**Tables:**

| Table | DB | Columns | Made by (step5-plan.md: custom expand migrations) | Slice |
|---|---|---|---|---|
| `hs_ground_items` | player | `id`, `zone_id`, `instance_id`, `uid`, `x`, `y`, `z`, `heading`, `item_id` (for admins; S5-11 added it), `item_data` (serialized instance with augments and charges), `dropped_by`, `dropped_at`, `decay_at` | migration | S5-11 (built, 16.4) |
| `hs_zone_owner` | player | `zone_id`, `instance_id` (key), `epoch`, `host`, `uid_era`, `lease_until` (DB clock), `updated_at` | migration | S5-13 |
| `hs_zone_effects` | player | `id`, `zone_id`, `instance_id`, `zone_seq`, `kind` (1-7, 10.1), `entity_uid`, `slot`, `character_id`, `item_id`, `charges`, `coin` (BIGINT), `exp` (BIGINT), `aa_exp` (BIGINT), `data` (loot list for kind 4), `created_at` | migration | S5-12 |
| `hs_zone_incidents` | logs | `id`, `zone_id`, `instance_id`, `at`, `host`, `kind` (crash, stuck, load-failed, takeover, rollback, fresh, down, isolated), `seq`, `signal`, `thread`, `build_sha`, `note` | migration | S5-21 |

The earlier proposals `hs_zone_item_ledger` and `hs_character_save_seq` are dropped: `hs_zone_effects` and the lease's
`save_seq` (world-ha.md) do the same jobs. `db_roles.{h,cpp}` and databases.md get the new tables.

**Rules (category ZoneState):**

| Rule | Default | Meaning |
|---|---|---|
| `DeltaIntervalMS` | 200 | delta period |
| `RefreshSeconds` | 5 | every record and every uid set re-sent within this |
| `FullEverySeconds` | 30 | on-disk full copies on the backup |
| `KeepFulls` | 5 | how many, spaced as in 8.1 |
| `LinkTimeoutMS` | 1000 | heartbeat loss on the state link that counts as a lost link (not a takeover) |
|  |  | (S5-19: the five rules above are in `ruletypes.h`, read on each use; clamped to 50-10000 ms, 1-300 s, 5-3600 s, 1-10 and 200-60000 ms; at most `KeepFulls` + 1 files are kept, 16.19) |
| `OwnerRenewMS` | 1000 | owner lease renewal period |
| `OwnerLeaseMS` | 3000 | owner lease length; an owner that cannot renew for this long stops the zone |
| `MoveFreezeBudgetMS` | 750 | a move that takes longer to reach step 5 aborts |
| `ShadowsPerHost` | 2 | shadow zones a host prepares at once |
| `SourceHoldSeconds` | 10 | source keeps its frozen copy and forwards messages |
| `ResumeWaitSeconds` | 30 | placeholder (or parked reference, 7.6) waits for its player |
| `IdCooldownSeconds` | 10 | recently freed ids are not reused after a load |
| `SessionBlobMax` | 4096 | bytes per player for client-resume |
| `ReplayCreditSeconds` | 5 | reward credits kept after a takeover |
| `CrashWindowMinutes` | 30 | crash counting window |
| `CrashRollbackSeconds` | 120 | the second rung's snapshot predates the first crash by this |
| `QuarantineDays` | 7 | bad copies kept |
| `AllowLoadCommand` | false | `#zonestate load` (test servers only) |
| `AllowFaultCommands` | false | `#zonestate crash` and `#zonestate hang` (test servers only; S5-2) |
| `PersistGroundItems` | false | dropped items go through `hs_ground_items` and survive a zone restart (S5-11; step5-plan.md question 4.16) |

**GM command** `#zonestate` (GM lead admin, as `#addon`): `size` (bytes per section and per record kind), `digest`
(the state digest, for tests to compare across a move), `verify` (round trip into a scratch zone), `save <file>`,
`load <file>` (rule `ZoneState:AllowLoadCommand`), `diff <a> <b>`, `crash` and `hang` (test only, rule
`ZoneState:AllowFaultCommands`: crash or spin the zone thread in game code). All of them are built in S5-2.

**hsctl / API** (management.md's Cluster section; paths in step5-plan.md): `hsctl cluster move <zone> <host>`
(`POST zones/{zone}/{instance}/move`, S5-17), `hsctl cluster incidents` (`GET cluster/incidents`, S5-21),
`hsctl cluster pin|unpin <zone>` (`POST zones/{zone}/{instance}/pin|unpin`, S5-21), all `cluster.manage` except the
read, which is `cluster.read`.

## 15. Risks and what could not be verified

| Item | Status |
|---|---|
| Snapshot sizes and the 2 ms delta budget (5.5, 8.2) | estimated from field lists; NPC core records measured in S5-3 (unit test; live `#zonestate size` by `zs_npc.sh`); NPC combat records measured in S5-4 (unit test); S5-19's live test (`s5_19_copy.sh`, 16.19) measures bytes per second and zone-thread time per delta at `RefreshSeconds` 5 and 1 with one GM account's load (the GM, its pet, 40 quest NPCs), not the 300-bot load: run in wave 15 (2026-12-16) on qeytoqrg: 34 KB/s sent at `RefreshSeconds` 5 and 51 KB/s at 1, zone-thread time per delta avg 3.4 ms and 4.3 ms (max 6.5 ms), over the 2 ms budget with about 200 NPCs: 8.2's step 2 (serializing on the job pool) is needed; no Tracy capture |
| "A backup builds a zone in about a second" (plan) | not measured here; it decides the 2-3 s takeover. Measured in S5-20 |
| The planned move's step 4 budget with a shadow zone (7.2) | estimated; measured in S5-17 against a load from bytes |
| Lua upvalue capture covers most of the 397 scripts | the count is from a script (below) that finds file-level names assigned inside indented code; it can miss state kept in `require`d modules, and it counts read-only tables changed once at load. **S5-8 measured (16.9):** every one of the 7,847 scripts loads and is captured at load; of the 384 stateful scripts 381 carry fully by the static scan of handler assignments; real saves are counted live by `#zonestate lua report` |
| Every grant outside a packet goes through a few calls that can write a kind 6 row | `SummonItem(` has 57 call sites in `zone/**/*.cpp`; the row is written in the few functions that put items and coin on a player (`PutItemInInventory`, `PushItemOnCursor`, `AddMoneyToPP`, `AddEXP` and `SetEXP`, `zone/client.h:975,981`), which the call sites reach, when the current unit was not opened by a packet. S5-12 verifies that every grant path reaches one of them. **S5-12:** the item hook is `Client::SummonItem` (every quest item grant goes through it; `PutItemInInventory` and `PushItemOnCursor` also serve moves and are not grants), coin is both `AddMoneyToPP`, exp is `AddEXP` and `SetEXP` with `ExpSource::Quest` (16.12) |
| The decoy-zone fallback (7.6) behaves for a same-zone move as it does for evacuation | the code comment says it was tested on older clients (`zone/zoning.cpp:1006`); S5-17 tests it on RoF2 |
| Content-feed requests lost at a move are retried by the client | not read in the client; checked in S5-16 |
| Two quest copies | the measurements used the test server's quest folder copy in `hailstorm-server/test-server/runtime/quests`; the content DB's `quest_scripts` is the live copy and was not read (no DB access in this task) |
| Hot patch with a C++ struct change in a section | covered by majors and converters; each converter is code to write and test |

The quest measurements were made with grep and this script, run over the quest folder:

```python
# a file "keeps state" when a name declared at file level ("local x =" or "x =" at column 0)
# is assigned, indexed-assigned or table.insert'ed inside indented code
dec  = r'^local ([A-Za-z_][A-Za-z_0-9]*(?:\s*,\s*[A-Za-z_][A-Za-z_0-9]*)*)\s*='
glob = r'^([A-Za-z_][A-Za-z_0-9]*)\s*=[^=]'
use  = r'^\s+NAME(\s*\[[^\]]*\])?\s*=[^=]|^\s+NAME\.[A-Za-z_]+\s*=[^=]|table\.insert\(\s*NAME\b'
```

## 16. Slices

A slice is ready when everything in "Needs" has merged. Unit tests go in `tests/` (`tests/zone_state_*_test.h`,
registered in `tests/main.cpp`). Live tests run on the test server (192.0.2.10) with hailstone-client's
`tools/live_smoke.sh` and playprobe quests, reading state through `#zonestate digest` and existing verbs
(`expect-chat`, `expect-spawn`, `expect-no-spawn`, `expect-buff`, `expect-item`, `expect-stat-delta`); no new client
verb is needed except where a slice says so. Two zone processes on the test server stand in for two hosts until the
zone-host slices land.

Prerequisites from the sibling designs: **H5-4b/H5-4c** (zone inbox, pause, world-message queue, watchdog, crash
record, tick page), **H5-6** and **H5-7** (hosts linked to hs-control, placement, backups, isolation hosts), **W5-4a**
(leases with `unit_seq`/`save_seq`, `MoveLeases`), **W5-5b/W5-5c** (units with fencing), **D5-4a** (hs-node's exit
reports). Client-resume's C5-5 and C5-6 build on S5-17 and S5-20, not the other way round.

| Id | Delivers | Needs | Side | Tests |
|---|---|---|---|---|
| S5-1 | `common/zone_state/format` and `schema.h`: container, sections, tags, varints, CRC, zlib, state digest (5.3), uid set records; `tags.lock` | - | server (library) | `zone_state_format_test`: byte round trip; unknown tag and unknown droppable section skipped; unknown non-droppable major refused; missing tag gives default; truncated, bad CRC and oversized length refused without reading past the end; incremental digest equals a recomputed one after random upserts and removes; tag lock test |
| S5-2 | Zone-level state: zone section (incl. `client_auth_list`, instance and fellowship timers, `mob_settle_timer` moved into `Zone`), ids section (free queue, uid era and counter, entity uids), spawns, doors, objects (ground spawns), traps, areas; the timer rule (enabled, remaining, period, set-at-trigger, accurate) with constructor defaults; the absolute-clock fields of 2.3 that belong to these classes; the clock-field lint; `#zonestate size|digest|verify|save|load|diff` and the test-only `crash` and `hang` with `ZoneState:AllowFaultCommands` (false); quiet load | S5-1 | server | `zone_state_zone_test` (scripted zone: save, load into a fresh zone, save, bytes equal; timer rebase across a clock offset; id queue order kept); `zone_state_timer_test`: a constructor-enabled timer disabled at runtime comes back disabled, `attack_timer`'s period changed comes back changed, an accurate timer stays accurate; `zone_state_clock_lint` fails on a new unlisted `GetCurrentTime`/`steady_clock` member. Live: `zs_zone.quest` opens a door, sets zone timers and variables, picks a ground spawn; `#zonestate verify` passes; save, restart the zone process, load: same digest; `#zonestate crash` and `hang` are refused with the rule off, and with it on `crash` leaves a core and `hang` spins the zone thread |
| S5-3 | NPC core: vitals, position, appearance, loot, entity variables, special abilities and runtime overrides, spawn link, the generation counter and its bumps | S5-2 | server | `zone_state_npc_core_test`: each field survives; a quest `AddItem` bumps the generation. Live: `zs_npc.quest` changes an NPC's loot and an entity variable, `#zonestate verify`; save, restart, load: loot unchanged. Reports measured sizes for 5.5 |
| S5-4 | NPC combat and AI: buffs with `spell_version` and retired records, hate lists (with character ids), AI timers and AI spells, can-move and don't-buff times, casting, waypoints, roambox, flee and fear, movement goal | S5-3 | server | `zone_state_npc_ai_test`: a hate list referencing a player placeholder resolves; a buff at an older spell version keeps its record; a cast in progress finishes after load. Live: engage an NPC, buff and debuff it; save, restart, load; still engaged on the player with the same buffs (`expect-buff`) |
| S5-5 | Pets, swarm pets, bots and mercs as records, with bot and merc timers (2.3) and heal rotations (**built**, 16.7; live test `zs_pets.sh` written, not yet run) | S5-4 | server | `zone_state_pet_test`. Live: a pet and a bot in a fight; save, restart, load; both still fighting, bot spell timers not reset |
| S5-6 | Corpses and short-lived entities: NPC corpses (with the dead NPC's uid), player corpse runtime fields, auras, beacons, encounters (C++ side) | S5-4 | server | `zone_state_corpse_test`. Live: kill an NPC, leave its corpse, cast a rain spell (beacon); save, restart, load; corpse loot and decay time kept |
| S5-7 | Quest timers: `QuestManager` per zone, timers and signals keyed by owner uid instead of `Mob*`, carried | S5-3 | server | `zone_state_quest_timer_test`. Live: a quest timer with 20 s left; save, restart, load; it fires once at about the right time (`expect-chat`) |
| S5-8 | **Built (16.9).** Lua upvalue capture on the quest `LuaParser` state: table identity (back-references, cycles), quest objects, globals; refusal report by cause | S5-7 | server | `zone_state_lua_test` (numbers, strings, nested and shared tables, a cycle, mob references, a refused function value logged and dropped; checksum mismatch resets). Live: `zs_quest.quest` with file-level counters and a shared list/index survives a save and load. Report: of the 397 stateful scripts, how many carry fully, and refusals by cause |
| S5-9 (**built**, 16.11; no file needed a rewrite) | Encounters by function name, the 15 inline-registration files rewritten; add-on `hs.state` and timers through `on_reload` (steady-clock base) | S5-8, S5-6 | server; quest content | Live: a scripted mini-encounter continues where it was after save and load (`expect-chat` on the next phase line); the add-on smoke's `hs.state` and a running timer survive |
| S5-10 | Phase-one systems' records (2.5 table) and the singleton decisions; runtime door changes by quests (3.5) | S5-2 | server | one test per system record. Live: a door moved by a quest keeps its place across a save, a restart and a load; a fellowship invite survives a save and load (a pending housing transfer: unit test only, 16.3) |
| S5-11 | **Built (16.4).** `hs_ground_items`: drop, pickup and decay through the table, in units, behind `ZoneState:PersistGroundItems` (false: today's behaviour) | W5-5b | server | `ground_items_test`. Live, with the rule on: `zs_items.quest` drops an item, restarts the zone, the item is still there and can be picked up once (`expect-item`), and a pickup whose row is gone is refused; with it off, the item is gone after the restart, as today |
| S5-12 | **Built (16.12).** `hs_zone_effects` (the table, kinds 1-7, migration): kind 4 always written (with corpse uid and loot), kind 6 grants and reward credits, kind 7 containers, retention to the oldest kept full; world container moves in one unit | W5-5c, S5-6 | server | `zone_effects_ext_test`: credits match and expire; a grant in a packet unit writes no kind 6. Live at merge: an item moved into a world container before a `kill -9` of the zone process is in exactly one place after the restart. **Re-run by S5-20:** a quest timer that summons an item fires 50 ms before `kill -9`; after the takeover the item exists exactly once |
| S5-13 | Zone ownership: `hs_zone_owner` with epoch, uid era and lease; renewal from the tick page; self-stop (acts only at `Hailstorm:UnitMode` ≥ 2, logs below); the zone participant in units | W5-5c, H5-4c (tick page) | server | `zone_owner_test` (take, renew, stale epoch fails the unit, lapse stops the zone) against a test schema. Live, with `UnitMode` 2: two zone processes, take the zone from the first by hand; the first stops its zone within 3 s and a write from it (a `SaveCurrency`, a `character_data` save, a ground item) is refused; with `UnitMode` 1 the same take only logs "would stop". Also re-runs S5-14's older-epoch case with real epochs |
| S5-13b | A lapsed lease (a long tick of the zone's own code) no longer stops the zone by itself (owner answer 2026-12-15): at `Hailstorm:UnitMode` ≥ 2 the zone re-reads its row; epoch and host unchanged: it re-takes the lease (UPDATE on epoch and host) and runs on, logging the tick length; a moved row (or gone) stops it with abandon. Writes stay fenced | S5-13 | server | `zone_owner_test`: expired and unmoved re-takes, expired and moved stops, a re-take racing a real take loses cleanly. Live at `UnitMode` 2 (`AllowFaultCommands` on for the run only): a 5 s `#zonestate hang` keeps the zone running; an epoch moved in SQL still stops it; `UnitMode` back to 0 |
| S5-14 | World routing per owner and epoch: `ZSList` owner registry, `FindByZoneID` and instance lookup return the owner, cross-zone messages to the owner, "owner changed" message; shadows and held sources never routed to. Registrations carry an epoch; until S5-13 every zone sends 0, and on equal epochs the newest registration wins | W5-3 | server | `zonelist_owner_test`: two registrations for one zone, lookups return the owner; an older epoch's registration is ignored (synthetic epochs in the unit test; live with real epochs in S5-13). Live: two processes registered for one zone; a tell and a cross-zone signal reach the owner only; zone-ins land on the owner |
| S5-15 | `Client` placeholders: `BufferedStream` (client-resume.md 7.3, with its overflow rule and `Zone:ResumeBufferKB`), `AttachStream`, link-dead after the wait | C5-1 | server | `client_placeholder_test`: a group update and a buff fade sent to a placeholder do not crash; attach then send works. Live: none at merge (no resume path yet). **Re-run by C5-4b:** with C5-4's probe, a placeholder binds and the player sees the resync (as built: `reconnect.sh` part `a2`, a buffer from `#resync hold` binds the probe's hello session, delivers what it kept, then the resync; true placeholders come with S5-16 and C5-5) |
| S5-16 | Players: the `Client` record (3.11.1) with its checklist test, `player_full` with `save_seq`/`unit_seq`, session blob hook, groups and raids, trades (accept flags cleared), item timers, offers kept or cancelled, the new content-feed token; bots, mercs and player pets made at their owner's resume from S5-5's held records (3.3, 16.7, question 17.13) | S5-4, S5-5, S5-15, W5-5c | server | `zone_state_player_test`; the `Client` member checklist test. Live: two playprobe clients in a group, a trade and a pending rez offer: save and load in place keeps group, buffs, target, trade window (both must accept again) and the rez offer; a content-feed request after the load gets its answer |
| S5-17 | Planned move between two zone processes: prepare, shadow zone with `ApplyState`, state link, pause, final delta, digest check, epoch take and `MoveLeases`, message queue and forwarding (7.3), source hold, abort; the loading-screen fallback (7.6) with the decoy zone change and re-keying by character id; `hsctl cluster move`; step timings logged | S5-5, S5-9, S5-10, S5-12, S5-13, S5-14, S5-16; H5-4b, H5-6 (host link to hs-control), D5-4b (the live test runs on the cut-over test server) | server, hs-control | Live on the test host: two zone processes for one zone; three playprobe clients fighting an NPC with a pet; `hsctl cluster move`; clients go through a loading screen into the same zone on the other process at the same place; NPC still engaged on them (re-keyed); zone digest equal to before the move (minus player records); a tell and a cross-zone signal sent during the freeze arrive exactly once; a timer disabled before the move stays disabled; abort test (target refuses the format) leaves the zone running on the source. Timings per step, with the shadow and with a load from bytes |
| S5-18 | **Merged into client-resume.md C5-5** (step5-plan.md): the move signal and session blob wired to S5-17's move, placeholders bound, no loading screen; its live test is C5-5's | - | - | - |
| S5-19 | **Built (16.19); merged and live-tested in wave 15: digests, faults, kept fulls and kept maps PASS; the 2 ms zone-thread budget missed (3.4-4.3 ms avg).** Continuous copies: delta producer (fingerprint, generation, "ran" flags, hash, rolling refresh, removals, uid sets), backup record map with `base_seq` and digest checks and resync, on-disk fulls and spacing, heartbeats, metrics | S5-17 | server | `zone_state_delta_test`: applying all deltas to the first full equals a fresh full at the same tick (byte compare), with randomized changes; **a dropped removal record heals at the next uid set**; a dropped delta is refused by `base_seq` and a resync follows; a corrupted map is caught by the digest. Live: 300-bot load test reports zone-thread time per delta (≤ 2 ms target) and bytes per second at `RefreshSeconds` 5 and 1; Tracy capture attached |
| S5-20 | Crash takeover: detection through hs-node, the owner lease and the tick page; hs-control's decision; epoch take and `MoveLeases`; load from the record map with a new uid era; effects apply and reward credits; players from DB plus copy by `save_seq`; trades cancelled; `zone.resumed`; backup reassignment and sending the kept fulls (9.6, 11.4) | S5-19, S5-11, S5-12, S5-13, S5-16; H5-7, D5-4a; H5-9m if H5-1's boot timings need it | server, hs-control | Live: `kill -9` the primary in a fight; the backup runs the zone within 3 s (measured); the NPC is still engaged; a loot taken 50 ms before the kill is in the bag and not on the corpse; a dropped item is still on the ground once; a quest loot change (`AddItem`) 500 ms before the kill is in the copy; the new backup is chosen and holds the kept fulls. **Partial partition:** cut only the state link (Docker network) with world up: no takeover, the owner keeps running, the link heals with a resync. **Owner cut from the DB:** the owner stops its zone after 3 s, the takeover follows, and a stale `character_data` write from it is refused. **Also re-runs** S5-12's summon-before-kill case and world-ha.md W5-4b's case (c) (bazaar planned move, then kill -9 of its host) |
| S5-21 | Crash-loop protection: crash records and tick-page attribution, counts and `hs_zone_incidents` (logs DB: migration plus `kLogs` entry and databases.md line, step5-plan.md 1.6), the ladder with the rollback load and DB facts, the automatic trigger of H5-7's isolation hosts for zone-attributed takeovers, kept fulls following the zone, quarantine, pinning, alerts; `hsctl cluster incidents|pin|unpin` | S5-20; H5-7 (isolation hosts) | server, hs-control | `crash_ladder_test` (counts, window, attribution of a non-zone thread, never the same snapshot twice). Live: `#zonestate crash` on one zone of a two-zone host: only that zone's count rises; it loads in an isolation host and the other zone on the backup host keeps running (**cascade**: a snapshot that crashes on load takes down only the isolation host); second crash loads an older full with an NPC killed and looted since staying dead and its loot not dropped again (**rollback with DB facts**); stop the host that holds the kept fulls before the second crash: rung 2 loads them from the new backup, or the incident says rung 2 was skipped; third loads fresh, fourth keeps the zone down; quarantine files exist. `#zonestate hang` (a Lua `while true`) in one zone of a two-zone host: the watchdog aborts the host, the hang is counted against that zone only, the other zone is taken over with count 0 |
| S5-22 | **Built (Wave 18).** Cold shutdown and boot through HSZS, replacing `zone_state_spawns` (hate lists and casting dropped on a cold boot) | S5-9 (question 4) | server | Live: restart the whole server mid-fight; named NPCs, corpses, doors and quest encounters are where they were; `zone_state_spawns` no longer written |

The landing order, with the sibling designs' slices, is step5-plan.md section 3.

#### S5-22 operator notes

With `Zone:StateSavingOnShutdown` on, a saving teardown writes a compressed cold HSZS to
`zone_state/cold-<zone_id>-<instance_id>.hszs` before unloading add-ons. Hosts that can boot the
same zone need access to that directory. A moved-out or abandoned owner does not save. The
snapshot excludes player sessions and companions and clears NPC targets, hate, aggression and
in-flight casts. Keep the legacy table for compatibility with older builds. This path ignores its rows.

A normal boot claims the file as `.loading` before reading it. Successful loads consume the file.
Disabling the rule or exceeding `Zone:StateSaveClearDays` discards it. Incompatible snapshots are
renamed to `.refused`. Check the zone log for the reason. With ownership enabled the previous
epoch must match. A shadow boot leaves the file alone.

### 16.1 S5-2 as built

- **Code.** `Timer::SaveState`/`LoadState`/`DefaultState` (`common/timer.h`): remaining ms is signed, so a timer past
  due (or `Trigger()`ed) but not checked is still due after a load. `common/zone_state/zone_records.{h,cpp}`: the
  zone-level records as plain structs, their encoders and decoders, `StateBuilder` (records to a full with its digest),
  `SizeReport`, `DiffBlobs`. `zone/zone_state.{h,cpp}`: `ZoneAccess` (the one friend of `Zone`, `EntityList`, `Entity`,
  `Spawn2`, `SpawnConditionManager`, `Doors`, `Object`, `Trap`) gathers and applies them; `TakeFull`, `Verify`,
  `LoadInPlace`. `zone/gm_commands/zonestate.cpp`. Rules `ZoneState:AllowLoadCommand` and `AllowFaultCommands` (false).
  Tags: section 0 kind 1 is the timer record (nested in any section); the zone section's nested kinds are 10-16.
  The sections keep schema 1.0: these are their first fields, and no blob with them was written before.
- **Uids.** Every `Entity` takes `(uid_era << 32) | counter` at construction from `EntityList::NextEntityUid`. Until
  `hs_zone_owner` (S5-13, 16.15: done) keeps the era in the DB, the era is the boot's Unix seconds (31 bits), new at each
  `Zone::Bootup`; a wrapped counter starts the next era in memory. A load never winds the generator back
  (`UidCursorAfterLoad`): a state of this zone's era sets the larger of the two counters; a state of another era (a
  restart, or the file of a process that went on handing out uids after the save) leaves this boot's era and counter.
  Restored entities keep their saved uids, so the ids section's era and counter after a load across a restart are
  this boot's, not the file's.
- **Record uids.** Doors, ground spawns and traps use the entity's uid; records that are not entities use
  `ContentUid(kind, id)` (top bit set): spawn points by spawn2 id, areas by area id.
- **Every door is written**, not only those that differ from content, because the record carries the door's entity
  id. Fields carried: entity id, door id, db id, open, close timer, triggered, disable-timer. Runtime changes to a
  door's position, size or name are carried since S5-10 (16.3).
- **Ids section.** The free queue in order, the uid era and counter, and the entity list's six process timers. The
  recently freed ids with their age are left to S5-17, which reads `ZoneState:IdCooldownSeconds`.
- **Not carried by S5-2:** a spawn point's link to its NPC (only whether one is up; S5-3 added it, 16.2), a trap's
  hidden trigger NPC (S5-3 added it), the users of containers (S5-16), dropped items (S5-11), proximities (S5-3 added
  them) and spawn
  events (they are DB rows). The header's `epoch` is 0 until `hs_zone_owner` (S5-13); `content_build_hash` is the
  content version's build hash the zone plays by.
- **Load in place, not into a fresh shell.** While zone state is process-global (until the H5-3 slices) there is no
  second zone to load into. `#zonestate load` applies the file to the running zone of the same zone and instance,
  quietly (no event, no packet): doors are matched by door id, traps by trap id, ground spawns by model, item and order;
  each takes its saved uid and, when that id is free here, its saved entity id; the free queue is rebuilt with the
  saved order first (`IdRekeyPlan` in `zone_records.h`, unit-tested). The clients in the zone are then sent what
  they were shown that changed: a re-keyed, moved, picked or restored ground spawn is removed under its old drop id
  and sent again; a door that changed open state is moved. A real load into a fresh zone has no clients and stays
  quiet. It then compares each section with the file. Players are not carried yet (NPCs are since S5-3,
  16.2), so the ids and spawns sections can differ after a restart; the others must be equal. `zone.resumed` is raised by the real
  loads (S5-17, S5-22), not by this test command.
- **Verify** has no scratch zone either: it saves, decodes the records into plain state and writes them again (equal
  bytes), checks the digest, then applies that state to the zone itself and saves again at the same tick (equal
  bytes: loading a zone's own state changes nothing). The first differing fields are printed. That second half is a
  load into the live zone, and `Timer::LoadState` restarts a disabled timer from now (a later `Enable()` then waits a
  full period rather than firing at once), so it runs only with `ZoneState:AllowLoadCommand` on; with it off, verify
  is the save, decode and re-encode check alone and says the second half was skipped. A real load restarts disabled
  timers the same way: the saved timer has no remaining time while disabled (rule 2).
- **Timer defaults** are written down in `zone_records.cpp` (`timer_default::`), not read from a built object: zone
  objects cannot be built in a unit test. The two whose constructor period is a rule (autoshutdown, fellowship buff)
  default to disabled 0, so they are always written. `ZoneStateTimerTest` checks the timer rule with `Timer` itself.
- **The clock lint** (`ZoneStateClockLintTest`, `tests/zone_state/clock_fields.list`) sees assignments from
  `Timer::GetCurrentTime()` and `steady_clock::now()`; values read through helpers (`AddonHost::NowMs`,
  `InviteNowMs`) are in 2.3's table but not seen by it.
- **Files.** `#zonestate save|load|diff` use `<server>/zone_state/<name>` (names of `[A-Za-z0-9_.-]`, at most 64);
  saves are zlib-compressed. `diff <a>` with one file compares it with the zone now. `hang [seconds]` spins for that
  long (0 or none: until killed); `crash` writes through a null pointer on the zone thread.
- **Live test:** `utils/zone_state/smoke/zs_zone.sh` (quests, the test player script and its SQL beside it).

### 16.2 S5-3 as built

- **Records.** Section 5 kind 1 is an NPC's core (`NpcRecord`, uid = the NPC's entity uid): entity id, NPC type,
  spawn point and spawn group, name, last name, position and heading, hp and mana, level, race, gender, texture, helm
  texture, size, appearance, invulnerable, targetable, coin, loot items (every `LootItem` field, nested kind 20),
  entity variables (kind 21) and special abilities (kind 22). Rule 4 is kept against the NPC type, not against zero: a
  field equal to the type's (`NPCTypedata_ours` if the NPC has one) is left out, and the load puts the type's back; hp
  and mana are left out at max. Special abilities are written as the difference from the type's `special_abilities`
  string as `Mob::ProcessSpecialAbilities` parses it (`ParseSpecialAbilities`; a removed one is an all-zero entry);
  their parameters are one bytes field of zigzag varints, trailing zeros cut. Endurance is not carried: NPCs have none.
- **Level roll** (review). An NPC type with a `maxlevel` rolls its level in `NPC::LevelScale`, and its max hp, base hp,
  damage and scaled stats come from that roll. The record carries the roll (`rolled_level`, written only when it is
  not the type's level; `NPC::GetRolledLevel`), not those stats: a load makes an NPC with `NPC::forced_level_roll` set
  to the saved roll (the type's level when absent), so `LevelScale` and then `ScaleNPC` give the same stats again, and
  a live NPC of another roll is not reused (below). Auto-scaled stats were carried already, as `ScaleNPC` writes them
  through `ModifyNPCStat`. A saved hp or mana above the maximum here (the content changed) is held to it, with a note.
- **NPCs on their own type data** (review): `NPCTypedata_ours`, as `eq.create_npc`, `#npc create`-style commands, the
  zone controller, fellowship campfires and trap triggers have. Their record is written against that data and carries
  `type_hash` (`NpcTypeHash`, FNV-1a over the type fields the NPC is built from). Such a record pairs only with a live
  NPC on the same data (the zone controller a fresh zone made itself, an in-place load of this boot), never with a
  content NPC of the same type id; one that pairs with nothing is not made (its type data is not carried), with a
  note. Carrying the type data itself, so a quest-made NPC survives a restart, is left for later (S5-9 with the
  quest-state work, or S5-22).
- **Runtime overrides** travel as entity variables: `NPC::ModifyNPCStat` already keeps each as `modify_stat_<stat>`.
  Its stat chain is now `NPC::ApplyNPCStat`, which a load replays on every NPC it makes. Stats are not written
  separately: a live NPC whose overrides differ from the record's is not reused (below), so none lingers.
- **Proximities** (`EntityList::proximity_list`) are section 12 kind 5, uid = the NPC's uid. **A spawn point's NPC**
  is two new fields of the spawn record (entity id and uid; spawns schema 1.1). **A trap's hidden trigger** is an
  ordinary NPC record with `trap_trigger` set, named by two new fields of the trap record (traps schema 1.1); a load
  pairs it through its trap (`Trap::MakeHiddenTrigger` makes one when the trap has none here).
- **Carried NPCs** are every NPC but pets, swarm pets, horses, auras, bots and mercenaries (S5-5), NPCs queued for
  depop or a corpse, and NPCs with no type data. Bots and mercenaries keep their ids, as players do.
- **Generation counter** (8.2): `Entity::GetStateGeneration`/`BumpStateGeneration`. Bumped by every mutator of the
  NPC state this slice carries that the delta fingerprint will not see: loot (`AddLootDrop`, so a quest `AddItem`;
  `RemoveItem`, `ClearLootItems`, `CheckTrivialMinMaxLevelDrop`, `AddLootTable`, cash), coin setters, entity
  variables, special abilities, `ModifyNPCStat`, `SetLevel`, `SetInvul`, `SetTargetable`, `ChangeSize`, illusions,
  `TempName`, roambox and waypoint assignment. `ZoneStateGenerationLintTest` checks that every function in `zone/`
  that writes loot, coin, entity variables or special abilities bumps it (constructors and destructors left out).
  Doors and objects get no bumps yet (S5-19 makes deltas); waypoints, grids, roambox and movement state are S5-4's.
- **Load in place** (16.1) now matches NPCs too (`MatchNpcs`, unit-tested): the same uid first (a load of this boot's
  own state, as verify does); then a spawn-linked record to the NPC its spawn point holds; then unlinked records to
  unlinked NPCs of the same type and type hash, both in entity id order. A pair of another type, type hash, level
  roll or other overrides is broken. Live
  NPCs left over are removed quietly (spawn point unlinked, off hate lists, no depop event, no corpse); records left
  over are made (`new NPC` from the type, at the saved spawn point, not spawned through it). Every carried entity
  then gets its id at once (`IdRekeyPlan::Assign`): all current ids are given back, each takes its saved id if free,
  else keeps its own, else the first free one (a note names each). A name taken here is made unique, with a note.
  Equipment worn from loot is unequipped and equipped again when the loot list changes, and what `AddLootDrop` sets
  from it is set again (two-hander, bow, arrow, facestab, the weapon player states). The ids other entities hold of a
  moved or removed NPC follow (`EntityIdRemap`, unit-tested): buffs' caster ids, pets' owner ids, follow ids, swarm
  pets' owner and target, players' extended targets (sent again). A removed NPC's own pets and swarm pets are let go
  by `~Mob` as on any despawn. Clients in the zone are sent each NPC's delete under its old id and a new spawn packet,
  and a findable NPC's Find window entry is taken out under the old id and put back under the new one (a removed
  NPC's is taken out); the guard point animation `AddNPC` sends is left out on purpose, as the spawn packet carries
  the saved appearance. A real load into a fresh zone has no clients.
- **Differences from the design.** The live test is `zs_npc.sh` (it drives `zs_npc.quest` and `zs_npc_load.quest`,
  not one quest). The spawns section can still differ after a load across a restart (timers run on), and the ids
  section does (this boot's uid era, 16.1). A player holding a saved NPC's entity id (the GM zoning in first) makes
  that NPC keep another id, noted; S5-16 carries players.
- **GM command.** `#zonestate npc [id|name|var <name>]`: an NPC's uid, state generation, record size, loot, coin,
  variables, overrides, abilities, proximity, level and level roll, hp and max hp, damage range, whether it runs on
  its own type data and whether a two-hander is equipped (the target when no argument).
- **Live test:** `utils/zone_state/smoke/zs_npc.sh` (quests, the two test scripts and their SQL beside it).
### 16.3 S5-10 as built

- **Code.** `common/zone_state/system_records.{h,cpp}`: the systems' records as plain structs (`SystemsState`),
  `AddSystems`, `ReadSystems`, `kSystemKinds`. `zone/zone_state_systems.{h,cpp}`: `GatherSystems`/`ApplySystems`, which
  call one gather and one apply per system; each system defines its two at the end of its own `.cpp`, so its maps
  stay private to it. `TakeFull`, `Verify` and `LoadInPlace` carry section 21; a load applies it after the entities
  (6.2 step 8). `#zonestate diff` names the kind of a record only one side has.
- **Records.** One record per map entry, uid `ContentUid(kind, key)`, the key repeated as tag 1. Process-clock
  deadlines are "remaining ms" (signed; a passed one stays passed, and one that passed before the new process's clock
  began becomes 0, never a deadline 49 days away); process-clock stamps are "age ms", subtracted back modulo 2^32 as
  the cooldown checks do; Unix seconds as they are; NPCs by entity id and uid.

  | Kind | Name | System, map | Key | Droppable |
  |---|---|---|---|---|
  | 1 | `housing_npc` | housing `g_npc_spawns` | house_object id | no |
  | 2 | `campfire` | fellowship `s_campfires` | fellowship id | no |
  | 64 | `fellowship_invite` | fellowship `s_pending_invites` | invitee | yes |
  | 65 | `housing_transfer` | housing `g_pending_transfers` (remaining) | plot id | yes |
  | 66 | `housing_occupancy` | housing `g_occupancy` | character | yes |
  | 67 | `housing_travel` | housing `g_last_travel_ms` (age) | character | yes |
  | 68 | `housing_feeds` | housing `g_feeds_sent` | character | yes |
  | 69 | `housing_placement` | housing `g_pending` | character | yes |
  | 70 | `housing_anchor` | housing `g_anchor_offers` | target | yes |
  | 71 | `guild_war_offer` | guild war `g_offers` | leader | yes |
  | 72 | `banner_plant` | guild banner `g_last_plant_ms` (age) | character | yes |
  | 73 | `market_parked` | marketplace `s_parked` | character | yes |
  | 74 | `merc_transfer` | merc transfer `s_pending_transfers` (remaining) | recipient | yes |
  | 75 | `merc_upgrade` | merc transfer `s_pending_upgrades` (remaining) | character | yes |
  | 76 | `trophy_guild` | trophy tribute `guild_states` (age) | guild id | yes |

- **Droppable per kind.** A section flag cannot say it per record, so the kind number does: a reader drops an unknown
  kind of 64 or more with a line and refuses an unknown kind below 64. The two required kinds tie a carried NPC to its
  system: without the record the system would spawn the campfire or the housing NPC a second time. The others are
  offers, cooldowns and per-session bookkeeping a player redoes.
- **Entity references on load.** A campfire or housing NPC is found by its uid (at its id, else anywhere). The saved
  entity id is never written as it is: it means nothing in the loading process, and a uid of 0 (the NPC was already
  gone at the save, as after a `#repop` or a kill the system had not yet seen) means it named no NPC even then. One that
  is not found leaves the zone's own entry for that key, if the zone spawned one (with a note unless the uid was 0);
  with no own entry, a housing entry is left out (EnsureNpc spawns the NPC again) and a campfire is kept with no fire
  (its member list, so the buff fades, and the next pulse raises the fire). `DecideSavedRef` in
  `common/zone_state/system_records.h` is the rule. A live entry the state lacks stays. Merc transfer offers keep their players' entity ids and take the current ones of players who are here.
- **Doors.** `Doors` keeps `m_original` (what the content row, or the making, set) and `m_made`. The door record gains
  tags 8-20 (section 10 minor 1): `made`, then each quest-settable field present only when it differs from
  `m_original` (all present for a made door). A load sets every door to its record's fields over `m_original`, so a
  change made after the save is undone. Made doors pair up by door id in entity id order; a made door of the state
  the zone lacks is made again, one the state lacks is removed, both before the id plan (`PlanMadeDoors` in
  `common/zone_state/zone_records.h`). `#door save` (`Doors::CreateDatabaseEntry`) writes a made door to the content
  database, so it stops being made there: `m_made` is cleared and `m_original` becomes its new row. A saved made door
  whose door id is a content door in the loading zone, when the state has no content door of that id (saved before the
  `#door save`), is not made again: it pairs with that content door, whose look it sets, with a note. When any door's look changed
  the clients get the whole door list again (`DespawnAllDoors`, `RespawnAllDoors`, as the setters do).
- **Singleton decisions.** `tests/zone_state/zone_globals.list` gives every class Z and V object of H5-1's
  `utils/scripts/hs_globals_allow.txt` (129 today) its treatment: carried (by which section or slice), rebuilt, or
  not carried. `ZoneStateGlobalsTest` fails on a Z or V object without one, so a new per-zone global needs a decision
  when the scanner lists it. The 2.5 tables match it.
- **Deviations.** `benefit_ids` (trophy tribute) and the housing plot list are not carried: both are read from the
  database (2.5 said carried). Fellowship's kit list and its read state are not carried either (read again at the next
  version notice).
- **Tests.** `ZoneStateSystemsTest` (one test per system with a clock that starts again, every kind named and tagged,
  the droppable rule, malformed records, door changes, made doors, the made-door plan, the saved-reference rule);
  `ZoneStateGlobalsTest`.
- **Live test:** `utils/zone_state/smoke/zs_systems.sh`: a door moved by a quest keeps its place across a save, a
  zone restart and a load, and a door the quest made (`eq.create_door`) is gone in the fresh zone and made again by
  the load, once, where it was made; a fellowship invitation survives a save and load in place (a second character). A pending
  housing transfer has no live check: playprobe has no transfer verb; the unit test covers its record.

### 16.4 S5-4 as built

- **Code.** `common/zone_state/npc_ai_records.{h,cpp}`: the records as plain structs (`NpcCombatState`: buffs, hate
  and AI by NPC uid, and the retired spell records by hash), `AddNpcCombat`, `ReadNpcCombat`, `ResolveRef`,
  `PlanHateList`. `zone/zone_state_npc_ai.cpp`: the gather (`ZoneAccess::GatherNpcCombat`) and the apply
  (`ApplyNpcBuffs`, `ApplyNpcCombat`), and `#zonestate combat`. `TakeFull`, `Verify` and `LoadInPlace` carry sections 2,
  6, 7 and 8. `RetiredSpells::Adopt` (common/retired_spells.h) takes in a retired record from a state.
  `MobMovementManager::NavigationGoal` reads the movement goal and `QueueNavigateTo` queues a re-path for it.
- **Records.** Section 2 kind 0 (uid 0): the retired spell records the carried buffs read, each the whole
  `SPDat_Spell_Struct` as bytes with its hash and the content layout hash (`kContentLayoutHash`). Section 6 kind 1: a
  mob's buffs (kind 20 each, ascending slot) and its buff tic timer. Section 7 kind 1: the hate list in list order
  (kind 20 each) and the feign memory. Section 8 kind 1: target, follow, the carried timers (kind 20, by id, only those
  not at their default), special ability timers (21), proc limit timers (22), AI spells' next casts (23), a cast in
  progress (24), can-move and don't-heal/buff/dot/root/snare/cure deadlines (remaining ms, only while ahead), the grid
  and waypoint position, guard point, roambox, flee and fear, the movement goal, and the combat flags. Every record has
  the NPC's uid (as S5-3's record) and is left out when nothing in it differs from its default (rule 4): an idle NPC
  writes none. The defaults are an NPC's state once its constructor ran (AI_Init and AI_Start included: follow
  distance 100 and run, the roambox at 0 with 2.5 s delays, standing at its guard point); the carried timers are
  compared with the NPC's own idle state (`ZoneAccess::IdleAiTimers`: the attack timers as `SetAttackTimer` sets them
  for this NPC, due; the timers only a fight checks, due; the rest as the constructor leaves them). A guard point within
  0.1 (x, y), 5 (z) and 0.01 (heading) of the NPC's position is not written (`ai.guard_own` false): a load puts it at
  the NPC's position. `ai.guard_anim` is carried relative to the NPC's spawn point (0: the appearance its spawn point
  gives it, which an NPC with none has as standing; else the appearance plus 1), so an NPC that sits at its spawn
  point writes nothing at rest (found live in wave 4). A writer that speaks for sections 6, 7 and 8 writes them even with no record; a state without
  one of them (from before S5-4) leaves the loading NPCs' own buffs, hate or AI alone (rule 4), where an empty section
  clears them. All four sections are at schema 1.0 (these are their first fields).
- **Other mobs** are a `MobRef`: entity id, uid and the character id of a player. A load finds the mob by uid first
  (the same process), then the player by character id (a restart, or an S5-15 placeholder), else none. A hate entry
  that is not found, or a second entry for one mob, is dropped with a note; a buff's caster that is not found leaves
  the buff with no caster id (its name stays).
- **Max-hp buffs.** Buffs are put in (and `CalcBonuses` run) before S5-3's vitals, so a saved hp above the unbuffed
  max hp is not held down.
- **Load.** A buff slot list is replaced whole (each slot emptied quietly, no fade event or packet). The hate list is
  replaced directly (no hate list events); a player who comes onto or leaves it has the aggro count kept right. The
  target is set directly; clients' target-of-target is updated by the in-place load's refresh. Feign memory starts or
  stops the remember timer as `AddFeignMemory` and `ClearFeignMemory` do. All carried AI timers are loaded (a timer the
  state leaves out goes to the NPC's idle state). An AI spell's next cast is put back only when the NPC's spell list
  has the same spell at that index; a cast in progress keeps its AI spell index on the same rule (else the index says
  "not an AI spell", with a note, so its end sets no recast delay on another spell). A grid that differs is assigned
  again (`AssignWaypoints`); the waypoint index, pause and position are then the saved ones. A movement goal is queued
  (`QueueNavigateTo`): `MobMovementManager::Process` asks the pathfinder for at most 8 queued mobs a call, so the load
  runs no path search; a mob moving now that was not at the save stops. The NPC's state generation goes up.
- **Deviations from the design.**
  - Buffs name their retired record by the hash of its bytes, not by `spell_version`: a generation means nothing in
    another process. The loader adopts the record (`RetiredSpells::Adopt`): a kept record with the same bytes is
    reused, otherwise it is kept under a new generation of its own that no buff the zone already holds reads. A record
    of another layout is not read: that buff reads the current record, with a note. A buff whose spell id the current
    version lacks still loads when its retired record can be read.
  - Feign memory holds entity ids in the code; it is carried as the character ids of the players in it (3.2 says
    character ids) and put back as the ids of those players here.
  - The periodic timers whose phase means nothing to play are not carried, and the loading NPC keeps its own: AI think,
    movement, target check, scan area, feign remember, check signal, scan door open, hp and mana regen, gravity, flee
    check, hate list cleanup, assist, taunt, bard song, and the 1 s enrage poll (timer id 14 stays reserved and is
    ignored when read). The buff tic timer is carried only with buffs.
  - A non-accurate timer past due is carried as remaining -1 (`Settled`): it fires once at its next check however late,
    so every overdue value is one state, and a timer a fight alone checks does not write a new value every save. A due
    attacked, monk, class or knight attack timer is in its idle state (each is restarted before its next use).
  - The re-path of a carried movement goal runs on the zone thread from `MobMovementManager::Process`, 8 mobs a call,
    not on the job pool 3.2 names (no job pool exists yet; it comes with zone hosts); the load itself runs none. Its
    cost after a large takeover is not measured yet (the takeover budget, S5-20).
  - A buff's caster id that names no mob at the save is carried as none.
  - Not carried: the shield (`/shield`) state and bard song state (a song stops at a load); pets, bots and mercs on a
    hate list are dropped after a restart until S5-5 carries them (found by uid in a load in place).
  - Movement is a goal (x, y, z, heading) and not the speed or mode: the AI sets those again on its next think.
    Waypoints are built again from the grid (they are content), not carried.
  - Clients in the zone are not sent the NPC's buff window again after an in-place load (they see it at the next
    target).
  - Only the NPCs S5-3 carries get these records (not pets, bots, mercs: S5-5; not players: S5-16).
  - The live test reads `#zonestate combat`, not playprobe's `expect-buff` (which reads the player's own buffs).
- **Clock fields.** The fields in `tests/zone_state/clock_fields.list` for S5-4 are carried as rule 2 says: timers as
  timer records, deadlines as remaining ms, `last_modified` as age ms.
- **GM command.** `#zonestate combat [id|name|var <name>]`: engaged, target, the hate list by name, feign memory
  count, buffs with their casters (and whether each reads a retired record), the cast and its target, hp and max hp,
  and the AI record's size. `#zonestate combat idle`: how many carried NPCs are at rest, how many of those write a
  combat record (the first five with the fields that make them), and how many changed since the last `combat idle`.
- **Tests.** `ZoneStateNpcAiTest`: all records through bytes and back, byte for byte; defaults left out (the AI
  record's defaults are a constructed NPC's, a guard point at the NPC's position is not written); overdue timers
  settled (two saves a second apart byte-equal); sections 6-8 written empty when spoken for and told from absent ones
  (a wave-3 state leaves NPCs alone); a hate list
  naming a player placeholder resolves by character id (an NPC by uid, a pet not found and a second entry dropped); a
  buff at an older spell version keeps its record across processes (`Adopt`, reuse, a later swap and a sweep); a cast
  in progress finishes after a load (the spell end timer counts the time left on another clock, the target found by
  character id); deadlines; malformed records refused; an unknown timer id skipped; sizes (5.5).
- **Live test:** `utils/zone_state/smoke/zs_ai.sh` (it drives `zs_ai.quest` and `zs_ai_load.quest`; the test script
  `zs_ai_player.lua` and its SQL beside it): first `#zonestate combat idle` twice, 4 s apart (the zone's NPCs at rest
  write no combat record, and none changes by itself); then a quest NPC engaged on the GM, buffed (max hp) and snared by the GM, casting
  at the GM; verify mid-fight; save, restart, load: still engaged on the GM, the same buffs and casters, max hp kept,
  the cast still running and then finishing; the buffs, hate, ai and npcs sections equal the file but for the GM's new
  entity id and uid.

### 16.5 S5-7 as built

- **Per zone.** `quest_manager` is already one per zone thread (`thread_local`, H5-3a), so nothing moved; this slice
  rekeys its lists. `QuestTimer` and `PausedTimer` (`zone/questmgr.h`) are keyed by the owner's entity uid
  (`owner_uid`); every lookup (`settimer`, `stoptimer`, `pausetimer`, `hastimer`, `GetTimers`, ...) compares uids.
  A running timer keeps its `Mob*` only to fire on; `~Mob` calls `QuestManager::OwnerGone`, which stops the running
  timers as stock did (`EVENT_TIMER_STOP` each) and also drops the owner's paused ones (stock left them behind, keyed
  by an address another mob could get). Signal timers have no owner (NPC type id and signal id) and are carried as
  they are. `QuestManager::GetStateGeneration` is bumped by every change to the three lists, for S5-19's deltas.
- **Records** (`common/zone_state/quest_records.{h,cpp}`, section 18, schema 1.0). Kind 1 `quest_owner`, uid = the
  owner's entity uid: entity id, character id (a player), encounter name (an encounter), the running timers in the
  order the manager checks them (nested kind 10: name and the whole timer, rule 2) and the paused ones in order
  (nested kind 11: name and the frozen ms). Kind 2 `quest_signals`, uid `ContentUid(2, 0)`: the queued signals in
  queue order (nested kind 12: NPC type id, signal id, timer). An owner with nothing running or paused is not
  written, nor is an empty signal queue.
- **Load** (`zone/zone_state_quest.cpp`, 6.2 step 7, after the entities). `PlanQuestOwners` (pure, unit-tested) pairs
  each record with a live mob: by uid first (the same boot, or an NPC the entity load gave its saved uid), then a
  player's record by character id, then an encounter's by name (a new boot gives both new uids); each pass runs over
  all records before the next, and a mob pairs once. A paired owner's timers become the record's. A record nobody
  here is (a pet, a player not zoned in) is dropped with a note. A live owner with timers the state does not name
  loses them when the state carries its kind (encounters, and the NPCs the entity load carries: the same
  `ZoneAccess::CarriedNpc`, so the state had none) and keeps them otherwise (players until S5-16; pets, swarm pets,
  bots, mercs and horses until S5-5; auras until S5-6, carried since (16.8); an NPC with no type or on its way out, which the entity load
  leaves alone too). A live NPC the entity load re-keyed first has its running timers follow it to the new uid, and a
  paused timer under a uid no live owner holds goes. That list surgery is `PlanQuestLists` (pure, unit-tested);
  `ApplyZoneState` only carries it out. The load is quiet: no `EVENT_TIMER_START`, and `QuestManager::SetQuiet` holds
  back the `EVENT_TIMER_STOP` of NPCs the entity load removes (rule 6). `TakeFull`, `Verify` and `LoadInPlace` carry
  the section.
- **GM command.** `#zonestate timers`: the quest section as it would be saved now, one line per running timer, paused
  timer and signal, with the time left.
- **Stock fixes on the way.** `pausetimer(name, mob)` filed the paused timer under the quest's owner instead of the
  mob named, so `mob:PauseTimer` from a player script could never be resumed or seen as paused; `resumetimer` restarted
  a copy of a still-running timer. Both now act on the mob named.
- **Tests.** `ZoneStateQuestTimerTest` (`zone_state_quest_timer_test`): round trip with equal bytes across another
  clock; a timer with 20 s left fires once on time across a clock that wraps, a past-due one at the first check;
  order kept; nothing written when idle; the pairing (uid, character id, encounter name, a uid match never taken by a
  weaker one, the rule for owners the state does not name); the list surgery (an NPC re-keyed by the entity load
  with running and paused timers and a record; carried owners with no record cleared, uncarried ones kept with their
  paused timers; a player by character id and an encounter by name replacing the timers they had; a timer whose mob
  is gone); malformed records refused; the schema names. The two stock fixes and `OwnerGone` need a zone (a `Mob`) and
  are checked by the live test.
- **Live test:** `utils/zone_state/smoke/zs_quest_timer.sh` (quests, the two test scripts and their SQL beside it): a
  quest NPC with a 60 s quest timer, a paused 30 s one and a signal queued for 10 minutes; save, zone restart, load:
  the timer fires once at about the saved time left, the paused one still has its 30 s, the signal is queued, the
  quest section equals the file's. Before the restart, in the same boot: `PauseTimer` from player.lua on the NPC is
  filed under the NPC; `ResumeTimer` while a timer of that name runs restarts it with the paused time; timers set
  after the save on the quest NPC and on a second (plain) NPC, then a load in place: the quest NPC holds the file's
  timers only and the plain NPC, in the file with none, loses its running and paused ones.

### 16.6 S5-11 as built

- **Code.** `common/hs_ground_items.{h,cpp}`: the table (`kCreateSql`, custom migration 19, numbered at merge), the
  item format of `item_data`, the SQL text and the `Db*` calls. `Object::PersistDrop` (called by `Client::DropItem`
  and `Client::DropInst`, so inside the drop's unit, after the inventory write) inserts the row; `Object::HandleClick`
  locks it first and deletes it before the item goes to the cursor, in the pickup's unit; `Object::Process` (decay) and `Object::Depop`
  (a quest's or GM's removal) delete it. `Zone::LoadGroundItems` runs at boot after the zone's objects and again after
  `ReloadStaticData` (whose `RemoveAllObjects` takes dropped items off the ground). Rule `ZoneState:PersistGroundItems`
  (false). With it off nothing is written or read; rows written while it was on stay until a load with it on purges
  them once decayed, or world's sweep (below) does (a rule turned off and on again within the decay time brings those
  items back).
- **The table.** As in 14, plus `item_id` (the top item, for admins and the live test). `id` is `int unsigned`
  (`MySQLRequestResult::LastInsertedID` is 32 bits). Positions are `DOUBLE`, so a float comes back exactly. Both
  times are the DB server's `NOW(3)`: `decay_at` is the drop's decay timer from now, and a load asks the DB for the
  ms left (at least 1), so a row read on another host decays at the same moment. A load first deletes the zone's
  decayed rows. An instance is told apart by its id alone: there is no time bound, since `instance_list.start_time`
  moves (`SetInstanceDuration`: quest `UpdateInstanceTimer`, every LDoN adventure state change). Instead an
  instance's rows end with it: `Database::GetUnusedInstanceID` and `CreateInstance` (an id handed out again, however
  the earlier instance was deleted) and `DeleteInstance` and `PurgeExpiredInstances` delete every row of that id
  (`ForgetInstancesSql`). World's 450 s instance purge also sweeps rows decayed more than a day ago, 10,000 at a time
  (`SweepSql`): those of a zone or instance that never boots again, or written before the rule was turned off.
- **Item format** (`item_data`): a format byte (1), then zone-state record fields (`format.h` `Fields`): item id,
  charges, color, attuned, custom data, ornament icon, id file and hero model, the six augment ids, the serial number,
  the slot inside its bag and the bag's contents (nested, at most three bags deep; deeper or over 60,000 bytes is not
  persisted and is logged). Evolving item progress stays in `character_evolving_items` by serial number; recast
  timestamps are the picker's (read at pickup, as today).
- **Pickup once.** The pickup first locks the row (`SELECT ... FOR UPDATE`, `DbLock`; inside the packet's unit the
  lock is held to its end), before anything else happens: before a lore copy in the bank is deleted, the
  `GROUNDSPAWN_PICKUP` event is logged, or `EVENT_PLAYER_PICKUP` fires. No row (`Taken::Gone`: another owner of the
  zone, a decay or an admin took it) means the item is not handed out, the client is told "That item is no longer
  there.", and the object leaves the ground at the next tick; a failed read refuses the pickup and leaves the object,
  with nothing done (a retry fires no quest event twice). A quest that cancels the pickup leaves the row. Just before
  the hand-out the row is deleted; outside a unit (no lock) another owner may still have taken it in between, and the
  same refusal follows, after those effects. The zone-epoch fence on this table is S5-13's (9.2).
- **Which drops.** A player's drops (`DropItem`, and `DropInst` for trade items that did not fit back). Ground
  objects made by quests (`CreateGroundObject`) and an NPC's dropped weapon are not persisted (no inventory write to
  share a unit with); they vanish at a restart as today.
- **Zone state.** Section 11 kind 2, `dropped_item` (objects at 1.1): entity id, ground item id, item id, position,
  decay timer; a dropped item without a row (rule off, a quest's ground object) also carries the item itself
  (`item_data`, same format), so a load into a fresh zone (S5-17) can make it. A record with both is refused. The load
  in place pairs by ground item id, else by item id in entity id order (`PairDroppedItems`), re-keys ids and uids
  like ground spawns and resends what moved. It neither makes nor removes a dropped item (the player DB holds the
  persisted ones): one only the state or only the zone has is named in the notes.
- **Tests.** `tests/ground_items_test.h`: `GroundItemsTest` (item format, SQL, row parser, migration entry, record
  round trip, pairing) and `GroundItemsLiveTest` (a test schema; `utils/zone_state/smoke/s5_11_ground_items_db.sh`).
  Live: `utils/zone_state/smoke/zs_items.sh` (the quests `zs_items_drop.quest` and `zs_items_after.quest`, the player
  script `zs_items_player.lua` and its SQL beside it): with the rule on, drop, restart, the item is there, pick up
  once, a second restart shows nothing; with the row deleted while the zone is up and holds the item
  (`zs_items_take_row.sql`, `zs_items_gone.quest`; a zone that boots after the row went does not load the item), the pickup is refused and nothing reaches the bags; with it off, the item is gone after the
  restart and no row is written. The rule is left off unless `FINAL_RULE=on`, also by a run that stops early. The
  test counts only rows that have not decayed, so a row an interrupted run left behind stops blocking it once it
  decays.

### 16.7 S5-5 as built

- **Records** (`common/zone_state/companion_records.{h,cpp}`, section 5 kinds 2-6, section `npcs` schema 1.1). Kind 2
  `pet` and kind 3 `swarm_pet` are NPCs: each nests S5-3's NPC record as its core (tag 1, one kind-1 record, left out
  against the pet's own type data with `type_hash`), and their buffs, hate lists and AI are S5-4's sections 6-8 under
  the pet's uid. A pet adds its owner (entity id, uid, character id: a `MobRef`) and owner kind (NPC, client, bot,
  merc), pet type, power, spell, order and previous order, taunt, hold, ghold, no-cast, focus, stop, regroup and the
  target lock. A swarm pet adds its owner, its target, its duration timer and `NPC::swarm_timer` (left out at their
  idle states) and the target lock. Kind 4 `bot` and kind 5 `merc` share a small core (tags 3-13: entity id, name,
  place, hp, mana, endurance, appearance, entity variables): their items and stats are the player DB's. A bot adds its
  flags (guard, hold, attack, pull, pulling, returning, AI paused), `bot_timers` while still ahead (nested kind 23:
  timer id, remaining ms, recast, spell, discipline or item) and its AI spells' next casts (nested kind 24: index,
  spell id, remaining ms); a merc its spells' next casts and its shared spell timers (nested kind 25). Kind 6
  `heal_rotation`, uid `ContentUid(6, first member's bot id)`: members and the casting cycle by bot id (packed
  varints), the target pool and the HoT target as `MobRef`s (nested kind 26), the settings, its clock values as ages
  (creation, last heal, healing stats begin) and remaining ms (next cast, next poke), and the safe and critical HP
  ratios of every armor type (nested kind 27). `ReadZoneLevel` leaves kinds 2-6 to `ReadCompanions`, which refuses a
  bot or merc id twice and a heal rotation under another uid than its first member's.
- **What is carried.** `ZoneAccess::CompanionNpc`: an NPC in the NPC list with an owner or swarm info (not a bot,
  merc, aura or horse, nor one on its way out). It and `CarriedNpc` both read `ClassifyCarried`
  (`companion_records.h`), so an NPC is one or the other, never both: a swarm pet with no owner (one a load could not
  tie to its owner) is a swarm pet record only. `CarriedMob` (NPCs, those, bots, and mercs not suspended) is what the
  quest timers' load (S5-7) and the spawn link of a charmed NPC now use. `GatherNpcCombat` covers pets, swarm pets,
  bots and mercs.
- **Load** (`zone/zone_state_companions.cpp`, called by `ZoneAccess::Apply`). (1) After the NPC load pairs its NPCs and
  before it removes any: bots are paired by bot id and mercs by merc id (`MatchById`); each takes its saved uid at
  once, so hate lists, buffs and pets that name it find it. Pets and swarm pets are paired by `MatchCompanions`: by
  uid (this boot's own state), then a pet record to the pet its owner has here (the owner found by the NPC load's
  pairing, a player by character id, a bot or merc by its saved uid), on the same side (a player's summoned pet does
  not pair with a charmed record). NPC-side pets are let go of their owners directly before any owner is removed
  (`~Mob` would take them along); live pets and swarm pets the state lacks are removed quietly, but a player's own pet
  stays. (2) After the NPCs are made: the records with no live pet are made: a swarm pet, a charmed NPC (with its spawn
  point and level roll, then `ModifyStatsOnCharm`) and an NPC's pet from the content type; a player's pet by its owner
  through `Mob::BuildPoweredPet` (`MakePoweredPet` split in two: build, then add), added quietly. (3) Pets and swarm
  pets go through S5-3's places (entity ids, uids, core records, buffs), except that a player's pet keeps its entity
  id, as its player does. (4) After the spawn links: owners, pet fields, swarm info and the temp-pet flags are set
  directly (no `SetOwnerID`, which would depop a pet with its events; an owner that has another live pet keeps
  it, and the record's pet is left with no owner; a charmed record whose owner has a pet here is not made); bots and mercs take their core, buffs (before
  the vitals), vitals (held to their max), flags, timers and next casts (the state's replace the ones the bot loaded
  from the player DB); then the heal rotations are rebuilt (a lead's rotation made with the record's settings if it has
  none, members joined in the record's order, the cycle, targets, clock values and ratios set). Old targets leave
  through `Mob::LeaveHealRotationTargetPool` (over a copy of the pool: the stock `ClearTargetPool` erases from the list
  it walks) and the record's join through `Mob::JoinHealRotationTargetPool` (leaving another rotation first), so each
  target knows its rotation and `~Mob` takes it out; the HoT target only when it is in the pool. A bot's cast in
  progress keeps its AI index into `AIBot_spells` (S5-4's cast record, matched against the bot's list). (5) Hate lists and AI
  for every companion with the NPCs' (S5-4).
- **`#zonestate pets [target|id|name]`**: one line per pet, swarm pet, bot and merc (engaged, target, hate entries,
  buffs, hp, record size; a bot's timers and next casts as `spell:ms`) and one per heal rotation. **`#zonestate
  hiremerc <template>`** (test servers: `ZoneState:AllowLoadCommand` and `Mercs:AllowMercs`) hires a merc with no
  merchant and no cost, for the live test.
- **Tests.** `ZoneStateCompanionTest` (`zone_state_pet_test`, `tests/zone_state_companion_test.h`): every kind and
  field round trips byte for byte, deterministic bytes, defaults left out, malformed records refused, section 5's
  zone-level reader not reporting kinds 2-6 as skipped, `MatchById` and `MatchCompanions`, sizes (5.5). Live:
  `utils/zone_state/smoke/zs_pets.sh` (written, not yet run): a pet, a bot and a merc fight an invulnerable quest NPC;
  a bot spell timer set to 10 minutes; verify mid-fight; save, restart, load; each engaged on the NPC again and 8 s
  later, the NPC hating each, the bot timer not reset. Then (`zs_pets_extra.quest`) a heal rotation with a second bot
  as its target: verify, the target camps, the rotation runs on with 0 targets and the zone answers; and the bot's
  swarm pets saved, the bot camped, the file loaded (swarm pets with no owner), a save and verify still pass.
  `ClassifyCarriedTest` checks that no NPC is both an NPC and a companion record.
- **Deviations from 3.3.** Bots and mercs are not made by a load (their owner spawns them from the player DB; a record
  with no live bot or merc is a note), so "the player DB wins for items, the copy for vitals and buffs" holds by
  construction. A player's pet keeps its entity id (players are not re-keyed until S5-16). A heal rotation's healing
  statistics are not carried (they reset every 60 s anyway). An NPC's pet and a swarm pet made by a load run on a copy
  of their content type with the record's name (their own type data is not carried; the core record puts the rest
  back). Suspended mercs are not carried (they are in the player DB). **The first of these is answered (17.13: at the owner's resume):** S5-16,
  S5-17 and S5-20 depend on its answer.
### 16.8 S5-6 as built

- **Code.** `common/zone_state/corpse_records.{h,cpp}`: the records, their reader and `PairShortLived` (pure, no zone
  code). `zone/zone_state_corpses.cpp`: gather, the load in place and `#zonestate corpses [npc|player|beacon|aura|
  encounter]`. `Corpse`, `Aura`, `Beacon` and `Encounter` name `ZoneAccess` a friend; `Corpse` gained a load
  constructor (an empty NPC corpse with every timer off) and `m_npc_uid` (set from the NPC at its death), `Aura` a
  constructor taking its `auras` row, which the stock one now calls.
- **Records.** Section 9 (corpses, 1.0), uid = the corpse's entity uid. Kind 1 `npc_corpse`: entity id, NPC type, the
  dead NPC's uid, `corpse_name`, place, look (race, gender, class, deity, level, textures, size, model), the loot
  (nested kind 20, the NPC loot item tags), coin, decay and unlock timers, the looter slots (packed varints, trailing
  empty slots cut), lock, player-kill item, the looter now (a `MobRef`) and its request type, entity variables
  (nested 21). Kind 2 `player_corpse`: the runtime fields only (corpse DB id, character id, decay, rez, graveyard
  and unlock timers, looters, lock, looter, rezzed, remaining rez time, owner online, consent group, raid, guild and
  names (nested 22)); items, coin and place stay the player DB's. Section 12 (traps) goes to 1.2: kind 2 `beacon`
  (place, remove and spell timers, spell, resist adjust, waves left, max targets, caster), kind 3 `aura` (aura spell,
  cast spell, owner, trap list or aura list, place, remove and cast timers, the mobs it cast on (nested 23), name,
  icon; type, distance, movement and pulse come again from its `auras` row), kind 6 `encounter` (entity id, name).
  Section 9 is written even when empty and section 12 at 1.2, so a state from before S5-6 (no section 9, traps 1.1)
  leaves the zone's corpses, beacons, auras and encounters alone, with a note. 110 tags, in `tags.lock`.
- **Load in place.** Before the id plan (`PrepareShortLived`): NPC corpses, beacons, auras and encounters pair by uid,
  then by key in entity id order on both sides (NPC type and corpse name; spell; the owner's entity id here and the
  aura spell, an aura with no owner here pairing by uid only; name). Unpaired live ones go quietly (each client
  looting a removed corpse gets its loot window closed and stops looting); unpaired records are made (encounters
  excepted, below). A player corpse record whose corpse DB id another record has is refused by `ReadShortLived` (two
  would put the one live corpse under two ids) and skipped with a note by the load. Their ids join the NPCs' in `IdRekeyPlan` (a corpse's
  entity name is made again from `corpse_name` and its new id), so held ids follow through `EntityIdRemap`. After
  the plan and the combat state (`ApplyShortLived`) the fields are set: references resolve with `MobLookup` (a
  looter not here: nobody loots; a beacon's caster not here: it stops at its next wave); an aura moves to its owner's
  aura or trap list; an aura whose owner is not here or whose list is full is left ownerless and goes at its next
  tick. A carried corpse's open loot windows name its old id: re-keyed, every one closes (and the corpse's lock goes
  when its looter was one of them); kept, all but the looter the state names close. The clients get the old ids'
  deletes first (every corpse sent again, its id kept or not, as for NPCs), then the corpses and the owners' aura
  windows (reset, then each aura). `corpse_timer` is started again when the state had it off (saved with no corpses)
  and corpses are here after the load. A rez finds its corpse by corpse DB id before its name (the name ends in the
  entity id, which the load may change): `OP_RezzComplete` now carries the DB id through world, and the hover rez
  looks it up the same way.
- **Deviations.** Player corpses pair by corpse DB id and are neither made nor removed (the player DB holds them and
  the zone loads them at boot); one only the state or only the zone has is named in the notes. Encounters carry the
  C++ entity only: one the zone and the state both have is kept (re-keyed), one only the zone has is removed with its
  registrations, and one only the state has was **not made** before S5-9 (a note): made without its Lua side it would
  be marked loaded with nothing registered, and the script's own `eq.load_encounter` would then return early.
  S5-9 makes it here and the Lua step removes it again when its Lua side does not carry (16.11).
  An aura removed by a load leaves the buffs it cast to run out (no fade packets in a quiet load). The quest load now
  counts auras as carried (`CarriedKind`), so an aura not in the state loses its quest timers. Stock fix on the way:
  `SendLoadRefresh` returned after resending the doors and so skipped the NPC spawns of that load.
- **Tests.** `ZoneStateCorpseTest` (`tests/zone_state_corpse_test.h`): every kind round trips with equal bytes;
  defaults left out and both sections stated when empty; the "speaks for" rule (no section 9, traps 1.1 or 1.2);
  `ReadZoneLevel` leaves the S5-6 kinds to `ReadShortLived`; looter packing; a decay time kept across another clock;
  a past-due beacon wave settled (two saves equal); the pairing; malformed records refused (two player corpses with one corpse DB id among them); an unknown section 9 kind
  skipped. Record sizes: an NPC corpse with 2 items, 2 variables, looters and a looter 214 bytes, a player corpse
  116, a beacon 73, an aura with 2 targets 118.
- **Live test:** `utils/zone_state/smoke/zs_corpse.sh` (quests, the player script and its SQL beside it): a quest NPC
  with an item and coin killed by the GM, its corpse given a variable, the GM as looter and locked; the GM's aura and a
  rain spell's beacon; verify; save, zone restart, load: the corpse line equals the saved one but for its entity id
  and timers, its decay time kept, one aura (the one the GM brought back as it zoned in, paired with the saved one)
  with the saved uid and remaining time, the beacon back with its caster if it was still up, sections corpses and
  traps equal the file's, verify passes.
### 16.9 S5-8 as built

- **Code.** `zone/zone_state_lua_capture.{h,cpp}` (Lua C API only, so the unit tests and the report run it on a bare
  state): `LuaTakeBaseline` runs in `LuaParser::LoadScript` right after a chunk ran and remembers, in the registry,
  every function the script reaches (its globals, their upvalues, the tables they hold, metatables) under a path
  (`g:event_say`, `g:event_say^helper`, `g:handlers.add`; a string key that is not an identifier is quoted,
  `g:handlers["on.say"]`, so two places never give one path; a path two functions still share, as two unnamed
  upvalues of stripped code do, refuses whatever names it: `ambiguous function`). `LuaCapture::Capture` writes the script's globals (its
  environment table, by name) and the upvalues of those functions (by function path and upvalue name, a shared cell
  once by `lua_upvalueid`, `_ENV` skipped); a global or upvalue still holding the function its load put there is code
  and is not written, and a global that was one of the script's functions and that a handler removed
  (`event_say = nil`) is written as nil, so a load does not bring the handler back. `LuaCapture::Apply` reads every value first and changes nothing when one does not read or names a
  function, module or upvalue that is not there; then it sets the globals (removing those the record does not name
  that a capture would write) and the upvalues (`lua_setupvalue`). `zone/zone_state_lua.cpp` gives it the quest
  objects (luabind class name, the entity's id, uid and a player's character id; an object whose mob is gone, never
  read through, is written as a null object of its class; at a load a uid not here gives nil) and runs it over
  `LuaParser`'s loaded scripts (`GatherZoneState`, `ApplyZoneState`). `LoadScript` keeps each package's file and the
  checksum of its bytes (`LuaChecksum`, FNV-1a 64). Records: `common/zone_state/lua_records.{h,cpp}`.
- **Section 19** (schema 1.0, droppable): kind 1 `lua_script`, uid `ContentUid(1, low 32 bits of FNV-1a of the
  package)` (next free id on a collision, packages in name order): package, file name, checksum, then `entries`
  (nested kind 10: kind 1 global / 2 upvalue, function path, name, value) or `refused` (nested kind 11: cause,
  where), never both. A script with nothing of its own (no entry, no refusal) is not written. The value format is in
  `lua_records.h`: nil, booleans, integers, doubles, strings, tables with keys sorted (booleans, numbers, strings:
  rule 5) and numbered once per script so shared tables and cycles are back-references, a table with its metatable,
  quest objects, the script's own functions by path, modules by name (`package.loaded`), values of the global table by
  name, and the tables inside modules and global-table values by their key path (up to 4 levels, 8,192 tables;
  `module:raid_util.registry`), so a table a script keeps from a module stays the module's table, shared with the
  other scripts, and is not copied (the module's own state is still not carried, 3.9). Values nest at most 64 deep, at most 4 MB per script.
- **Refusals** (one line per value, the whole script refused): `function` (made at runtime), `coroutine`,
  `userdata:<class>` (not a quest object), `lightuserdata`, `key:<type>` (a table key that is not a boolean, number or
  string), `too deep`, `too large`, `upvalue name`, `ambiguous function`. At a save they are logged at debug; when a
  load resets a refused script, every refused value is logged at info (4.14: which script, which value, why).
- **Load** (6.2 step 7, after the quest timers): a script the state names that is not loaded is loaded first; then
  `DecideLuaLoad`: its checksum differs (the file changed) or its record is refused, it is reset: a script just loaded
  is already fresh; in place (`#zonestate load`) it is loaded again, except a lua_mods script (its hooks hold its
  functions; kept, with a note); `#zonestate verify`'s load in place leaves it as it is. Loading again
  (`LuaParser::ReloadForZoneState`) happens only when the script's file (script store or disk) still has the checksum
  this zone loaded: a newer file is `#reloadquests`' to load, and the script is kept with a note. When the load fails
  (an error in the chunk, quest data refusing it), the environment and baseline that ran are put back
  (`LuaKeepScript` / `LuaRestoreScript`), so the script goes on answering events; the note says why. Otherwise
  `Apply`; its failure leaves the script as it was (then reset as above), with a note. A load in place also loads
  again every loaded script the state does not name (it had nothing of its own at the save, or was not loaded yet)
  that has state of its own now, so the whole zone goes back to the save. Encounter scripts (`encounter_*`) are not
  carried before S5-9 (their registrations and Encounter entity are S5-9's): a save leaves them out, a load leaves
  them as they are, so a load gives a fresh encounter rather than saved flags without registrations. S5-9 carries
  them with their encounter (16.11). `TakeFull`,
  `Verify` and `LoadInPlace` carry the section.
- **Deviations from 3.9.** The serializer is a quest variant of its own, not the add-on one: the add-on format is not
  deterministic (it writes in `lua_next` order) and has no back-references; the add-on format is unchanged. Function
  values of the script's own load, modules and globals' values are carried by name rather than refused (without that
  every helper and `local x = require(...)` would refuse its script), and so are metatables that are one of those or a
  table the script carries (`local b = box()` of `lua_modules/aa_box`, a class in the script); the entity list is a
  quest object class (9 scripts keep `eq.get_entity_list()` at file level).
- **GM command.** `#zonestate lua`: one line per script as it would be saved now (entries, or refused with the first
  cause); `#zonestate lua <package>`: its values as text; `#zonestate lua report`: the refusal report over the scripts
  loaded now (real saves) and every refused value.
- **Report over the PEQ quests** (the test server's `runtime/quests` copy, 7,847 scripts outside `lua_modules/` and
  `plugins/`). `tests/zone_state_lua_report.cpp` (`zone_state_lua_report`, built with the tests) loads every script
  as the zone does, in one state, with the quest API stubbed, and captures it at load: all 7,847 load; 2 refuse, both
  `key:table` from the stub (`Class.WARRIOR` is a table there, a number in a zone): `global/global_player.lua`
  (`test_items`), `stillmoonb/encounters/Mask_of_the_Hidden.lua` (`loot_table`). So at load, 0 real refusals.
  `utils/zone_state/lua_refusal_report.py` adds a static scan of what handlers assign: 384 scripts are stateful by
  section 15's patterns (397 in section 15, whose count took in other files: lua_modules, plugins, script_init); **381 carry fully**; refused: `corathus/#Sporilok.lua`
  (`hate_list = P.entries(e.self:GetHateList())`: HateEntry userdata, while it holds them),
  `sebilis/An_Undead_Bard.lua` (flagged `function`, but it is a handler table field, `spawn = function(e)`, a false
  hit); and outside the stateful set two scripts keep an Expedition at file level (`ikkinz/#Malevolent_Priest.lua`,
  `#Malevolent_Priest_.lua`: `userdata:Expedition` at every save). The static part is a heuristic; the live
  `#zonestate lua report` counts real saves.
- **Tests.** `ZoneStateLuaTest` (`tests/zone_state_lua_test.h`): a round trip through a blob into a second state that
  loaded the same script (numbers, a string, a list and an index sharing entries, a cycle, nested tables, a global, a
  quest object, a dispatch table of the script's own functions), the handlers going on from the carried state, and a
  capture of the loaded state equal to the record; shared tables and the cycle written once; deterministic bytes; a
  quest object here and gone (nil); a module, a library table and a class instance with a module metatable; code not
  written; globals removed; a runtime closure, a coroutine and a foreign userdata refused with their cause and place;
  an apply that fails changes nothing; the checksum decision; malformed records refused; uids; the report; the schema;
  after review: keys that look like path steps (`"on.say"`, `"x^y"`) give their own paths, a path two functions share
  (stripped code) refuses, a handler that removed itself stays removed, a table kept from a module stays shared by two
  scripts, and a script's environment and baseline kept aside and put back.
- **Live test:** `utils/zone_state/smoke/zs_lua.sh` (quests, the two test scripts and their SQL beside it): a
  player.lua with a counter, a list and an index sharing entries, a cycle, a quest NPC object, an `aa_box` instance and
  a global; the quest NPC's script keeps a closure made at runtime. `#zonestate lua` lists player carried and the NPC
  script refused (`function`, `upvalue g:event_signal^cb`); verify passes; save; two more bumps; load in place: the
  counter is back to 3 with the list and index still sharing, the NPC script reset; the zone restarted fresh: load
  brings counter, list, cycle, NPC object, box and global back, a bump goes on to 4, the NPC script starts fresh,
  verify passes.
### 16.10 S5-14 as built

- **Code.** `common/hs_zone_routing.{h,cpp}`: the owner registry (`Registry`, no sockets, clocks or SQL) and the JSON
  of two new HsCluster ops. World: `ZSList` holds the registry (`world/zonelist.{h,cpp}`); `ZoneServer::SetZone`
  registers the zone server for its zone (or unregisters it on `SetZone(0)`), `ZSList::Remove` unregisters it; the
  `zone.owner` op is taken in `world/world_cluster.cpp`. Zone: `WorldServer::SendZoneOwner` and the two answers in
  `WorldServer::HandleCluster`; `#zonestate owner` (below).
- **The rules.** A registration is a zone server, its zone (zone id and instance id), an epoch and a role (owner,
  shadow, held). `SetZone` registers with the zone server's `zone.owner` claim for that zone when it sent one since
  its boot (a claim lasts one run of its zone: `SetZone(0)`, `SetZone` for another zone and `TriggerBootup` drop it,
  so a later boot of the same zone never re-registers an old held, shadow or high-epoch claim). With no claim (every
  zone until S5-13) it registers as owner at epoch 0 when the zone has an owner, and at the zone's highest epoch when
  it has none, so it becomes the owner: a zone left with only stale, shadow or held registrations (a hand-made test
  epoch, a dead epoch-E owner beside an older process, a dead move target beside its held source) is taken by the
  next process a zone-in boots for it instead of stranding every zone-in. Among the owner claims at the zone's highest epoch the newest registration
  is the owner and the others are **standbys**; an owner claim below the highest epoch is **stale**; shadows and held
  sources are never the owner. When the owner goes, the newest standby takes over (so two stock processes for one
  zone behave as before once the newer one stops); stale, shadow and held registrations are never promoted. The same
  registration again (same zone, epoch and role, or a `SetZone` again with no claim) changes nothing and does not
  become newer. The zone's highest epoch is kept for world's life, also once nobody runs the zone: an older-epoch
  process that registers after the newer owner went (a partitioned one reconnecting with its claim) is still stale.
  **For S5-13 (blocking; done in S5-13, 16.15: world seeds it from `hs_zone_owner` and every zone claims its taken
  epoch):** world keeps the highest epoch only in memory, so after a world restart the first claim
  sets it again; S5-13 must either seed it from `hs_zone_owner` or have every zone claim from its row (and refuse to
  run when its claim is below the row's epoch), and its DB fence (9.2) stays what stops an old owner's writes.
  Unclaimed adoption must be gone for good once every zone claims (S5-13): a zone that cannot take the epoch must
  not register unclaimed.
- **Lookups.** `FindByZoneID`, `FindByInstanceID`, `SendPacket(zone, instance)`, `SendPacket(zone)` and
  `TriggerBootup` give the owner. A zone with no registered owner gives a zone server booting it (ids set by
  `TriggerBootup`, not yet registered), as before, else nothing (a zone-in then boots it). `FindByName` prefers a
  routable server. **Character-targeted messages:** `ClientListEntry::Server()` returns the owner when the character's
  zone server is a non-owner registration of its zone (`ZSList::RouteFrom`), so every tell, group, guild, raid, task
  or expedition message world sends through a character goes to the owner (client-resume.md 7.6: world routes a
  zone, not a character); `RawServer()` is the unrouted pointer (used only to clear references to a server that left).
  **Cross-zone broadcasts:** the CZ and WW ops and the other game ops world relays to every zone
  (`world/zoneserver.cpp`, the block with `ServerOP_CZSignal`), broadcast channel messages and world's emote and
  channel broadcasts go to `SendPacketToOwners`: every zone server except non-owner registrations. Process-wide
  messages still go to every zone server, a non-owner too, so it has them when it is promoted or runs another zone:
  reloads, shutdown, time, `ServerOP_DropClient`, HsCluster, and three ops a zone keeps process-wide state from
  (`ServerOP_OOCMute`: the OOC mute flag; `ServerOP_RefreshCensorship`: the profanity list; `ServerOP_Petition`: the
  petition list). A new op world relays to every zone goes to `SendPacket` when the zone keeps anything from it beyond
  its clients and zone. Ops aimed at a character by name (`ServerOP_KickPlayer`, `ServerOP_KillPlayer`, the CZ and
  WW ops by name) reach owners only, like tells: a character on a non-owner (a standby today, a held source during
  S5-17's hold) does not get them until S5-17's queue and forwarding (7.3). **The zone-to-zone
  egress:** world forwards the ingress's answer to the zone server the character is on when that server runs the zone
  being left, else to the owner as before; this is the same server in every case today, and for the loading-screen
  move (7.6, source and target registered for one zone) it is the source. **Not done here, for S5-17:** in 7.6's
  zone-to-zone request the ingress (the target) runs the requested zone, which is also the current zone, so world's
  "is this the egress asking" test (`GetZoneID() == current_zone_id`) also matches the target's answer; S5-17 has to
  tell the two apart (by `response`, or by the character's zone server).
- **"Owner changed".** On every change of a zone's owner world logs `ZoneRouting: owner changed: zone [..] (id)
  instance [..] owner [old] -> [new] epoch [..]: reason` and sends `zone.owner_changed` to every zone server registered
  for the zone and to the old owner if it is still connected. A zone with no owner left is logged as a warning. The
  zone logs it (`ZoneRouting:`) and keeps it for `#zonestate owner`. S5-17 and S5-20 act on it.
- **The ops** (HsCluster envelope, common/hs_cluster.h; step5-plan.md 1.3): `zone.owner` host -> world
  `{zone_id, instance_id, epoch, role}`; the claim is kept on the zone server, and registered at once when the server
  runs that zone already (otherwise at its `SetZone`). With a `request_id` world answers with the same op and request
  id: `{accepted, state (owner, standby, shadow, held, stale), owner (zone server id), epoch (the zone's highest),
  reason}`. `zone.owner_changed` world -> host `{zone_id, instance_id, epoch, owner, previous, reason}` (owner 0: none).
  For S5-13: send `zone.owner` with the taken epoch **before** `SetZone` on every boot and every new connection
  (a `SetZone` alone registers unclaimed: epoch 0, stale beside an owner with a real epoch, or the adopted highest
  epoch when the zone has no owner); S5-17's shadow sends
  `zone.owner` with role shadow before its `SetZone`, the target sends role owner with E+1 at step 5, the source
  sends role held after it.
- **`#zonestate owner`** shows world's last word on this zone (its answer to `zone.owner`, or the last
  `zone.owner_changed`: whether this zone server is the owner). `#zonestate owner <epoch> [owner|shadow|held]` sends
  a claim by hand, for tests until S5-13 makes real epochs; refused unless `ZoneState:AllowFaultCommands` is on.
- **`#zonestatus`** shows `state@epoch` after the zone name of a registration with a non-zero epoch or with other
  registrations for the same zone.
- **Tests.** `tests/zonelist_owner_test.h` (`ZonelistOwnerTest`, synthetic epochs): two registrations for one zone and
  the lookups return the owner; the newest wins at equal epochs; the owner leaving promotes the newest standby; an
  older epoch's registration is ignored and never promoted, also after everyone left; a registration with no claim
  (epoch 0 beside an owner; with none it adopts the highest epoch and owns the zone, stale and held registrations
  staying as they are); a higher epoch takes the zone from a newer registration;
  shadows and held sources are never routed to; the same registration again; a server moving to another zone;
  instances; the JSON through the HSCL envelope and its errors. Live: `utils/zone_state/smoke/s5_14_routing.sh` (the
  quests `s5_14_a.quest` and `s5_14_b.quest`, the player script `s5_14_player.lua` and its SQL beside it): A stays on
  the zone's first process; a second process for the same zone is started by hand and becomes the owner; B's zone-in
  lands on it, B's own tell and cross-zone signal reach B, B's tell and signal to A do not reach A (A's process is a
  standby, never routed to); the second process is stopped, world logs the owner change back, and A's own tell and
  signal reach A again. The older-epoch case is live in S5-13 with real epochs (`#zonestate owner` can make one by
  hand).

### 16.11 S5-9 as built

- **Code.** Records: `common/zone_state/lua_records.{h,cpp}` (section 19 at 1.1: kind 2 `lua_encounter` with nested
  kind 12 `lua_registration`) and the new `common/zone_state/addon_records.{h,cpp}` (section 20 at 1.0: kind 1
  `addon` with nested kind 10 `addon_timer`); tags in `schema.h` and `tests/zone_state/tags.lock`. Capture:
  `LuaCapture::NameFunction` and `PushFunction` (`zone/zone_state_lua_capture.{h,cpp}`) name a function value and find
  it again by the S5-8 names (`F` a path in the script's own load, `G`/`M` a global or module). Zone:
  `LuaParser::SetUpEncounter` and the encounter step of `LuaParser::ApplyZoneState` (`zone/zone_state_lua.cpp`);
  `ZoneAccess::RemoveEncounterQuietly` (`zone/zone_state_corpses.cpp`); `AddonHost::GatherZoneState`,
  `ApplyZoneState` and `ReloadWith` (`zone/addon_host.{h,cpp}`); `TakeFull`, `Verify` and `LoadInPlace` carry section
  20 after section 19 (6.2's order: entities, quest timers, Lua, add-ons).
- **Encounter record.** One per loaded encounter: its name, the script's filename and checksum, and its registrations
  in registration order (target: the NPC id or the registry key the stock code uses; the event id; the function by
  name; its index in its target's list, every encounter's entries counted, so encounters sharing a target dispatch in
  their saved order after a load: `LoadedRegistrationOrder`). The script's file-level state is the package's ordinary `lua_script` record (`encounter_<name>`), now saved
  for encounter scripts too. A registration whose function has no name (an inline function, a function kept only in a
  table) refuses the whole encounter: the record keeps the first refusal and no registrations, so a load never makes
  half an encounter. A record with both, with no name, a registration without target, or a function that is not an
  F/G/M value is malformed and refused.
- **Load rules.** S5-6's entity step makes an Encounter the state has and the zone does not (`made_by_load`). The Lua
  step then, per saved encounter: a refused record is not carried; a script not loaded here is loaded (its chunk only,
  `event_encounter_load` does not run); `DecideEncounterLoad` checks the checksum as 3.9 does for scripts; with no
  script record and state of its own now, the script is loaded again in place first (reset_in_place only); every
  function is found before anything changes; the script record is applied; the encounter's registrations are
  replaced by the saved ones. An encounter that does not carry is removed again if this load made it ("encounter X of
  the state is not made: why; the script loads it again": `eq.load_encounter` makes it fresh) and kept as it is here
  otherwise. An encounter script is reset in place only when its encounter is not live here (its registrations hold
  its functions). The script of an encounter that does not carry (no entity here, or its Lua side refused) is not
  left with the locals it has here when the state has a record of its own state (`DecideUncarriedEncounterScript`):
  with the encounter still live here it goes back to the saved state as any script does (or is kept, as above, when
  that record does not apply); with the encounter not live (removed, or never made) it is loaded again, so the next
  `eq.load_encounter` starts from a fresh script, not from mid-fight locals. Once all are set up, each target's list
  is put in the saved order.
- **Add-on record.** Per add-on that runs: its version text, its `hs.state` in a canonical form of the add-on
  serializer (tables written in key-byte order; the format is unchanged, only the order fixed, so save, load, save
  gives equal bytes) or the reason it could not be saved, its timers with time remaining on the steady clock (rebased
  on the loading host's clock), interval, repeat and data, and its error count. A disabled add-on is a record with its
  reason and its kept state. On load an add-on whose record equals what runs here is left alone; one that differs is
  reloaded with `ReloadWith` (all or nothing, as `#addon reload`: `on_reload(saved_state)` in a fresh sandbox, then
  the saved timers); one not running is enabled with the saved state; a record marked disabled disables it. An add-on
  running here that the state does not name is left as it is. The choice is `DecideAddonLoad`
  (`addon_records.h`): a record whose state the save refused enables the add-on fresh (`on_load`), dropping a kept
  state an earlier `#addon disable` left here; a record saved disabled with no state drops it too; a record saved
  disabled for an add-on this host does not have (not running, not disabled or refused, not in its folder) is a note
  only, not a phantom disabled add-on that later saves would carry.
- **Deviations from 3.9, 3.10 and the slice.**
  - **No file rewritten.** The 15 files (63 registrations) of 3.9 were a static count of registrations that pass
    something other than a bare name. Run against the test server's quests,
    `zone_state_lua_report --encounters /server/quests` loads all 144 encounter files, runs `event_encounter_load`
    with a recorder and names every function: 2,068 of 2,068 registrations are named (the local functions passed are
    upvalues of `event_encounter_load` and get an `F` name), 4 register a non-function (ignored by the zone as well),
    one file's load ran too long on the stub's entity list (`delvea/encounters/forbins_elixir.lua`; its two
    registrations are local functions, named the same way). Nothing goes through the review step; the report is the
    check to run again when encounter files change.
  - **Functions inside module tables are not named.** S5-8's names reach top-level functions and tables of `_G` and
    `package.loaded`, not functions inside those tables, so a registration of, say, `string.format` refuses its
    encounter. Naming them could give a script's own function kept in a global table the name of another; no
    encounter does this.
  - **The entity is made by S5-6's step, removed by the Lua step** when its Lua side does not carry, rather than made
    by the Lua step: the id plan and re-keying stay in one place.
  - **Add-ons are compared, then reloaded.** 3.10 has every add-on go through `on_reload`; an add-on whose record is
    unchanged is not reloaded, so `Verify`'s load in place does not reload every add-on.
- **Commands.** `#zonestate lua` adds `lua encounters N`, `lua encounter <name> registrations K checksum H` (or
  `refused ...`) and `lua registration <name> <target> event <id> <function>`; `#zonestate lua <encounter>` shows one.
  `#zonestate addons`: `addon <name> version V state Nb timers T errors E [disabled: why]` and one line per timer.
  The smoke add-on's `#smoke timer [seconds]` takes a time, and its tell finds the player by character id.
- **Tests.** `ZoneStateEncounterTest` (`tests/zone_state_encounter_test.h`): an encounter with six registrations
  (globals, local functions and a function in a local table reached through `event_encounter_load`'s upvalues,
  `_G.print`) and phase 3 in its file-level
  state round trips with equal bytes, its registrations found again and the next call says phase 4; an inline
  function refuses the encounter; `DecideEncounterLoad`; malformed records refused; uids; the canonical add-on value
  (order, nil/NaN/table keys, duplicates, trailing bytes); add-on records round trip and malformed ones are refused;
  the schema (lua 1.1, 13 addon tags); the registration order after a load (`LoadedRegistrationOrder`, with the
  position through the codec); the uncarried encounter script's choice; `DecideAddonLoad`. `ZoneStateLuaTest`'s
  unknown-kind test now uses kind 3. Review fix: the tests' `LuaCapture` now goes out of scope before `lua_close` (its
  destructor unrefs in the state; it crashed about one run in twelve), in S5-8's tests as well. The zone-side paths
  (`SetUpEncounter`, the encounter step, `RemoveEncounterQuietly`, `AddonHost::ApplyZoneState`) are not linked into
  `tests` (they need the zone's entity list, quest manager and add-on host); their decisions are the pure functions
  above, and the paths themselves are what `zs_encounter.sh` checks live.
- **Live test:** `utils/zone_state/smoke/zs_encounter.sh` (its quests, player script, encounter scripts and SQL beside
  it): a boss and the encounter `zs_enc` at phase 2, the smoke add-on at count 2 with a 90 s timer; verify; save;
  phase 3, count 3; load in place: phase 2 again, the next hit says the phase 3 line again, count 2; the zone shut
  down and booted, the file loaded: `zs_enc` made at phase 2 with its 2 registrations, `zs_enc_inline` (an inline
  registration) not made, with its note; the timer fires about 75 s after the load.
### 16.12 S5-12 as built

- **Code.** `common/hs_zone_effects.{h,cpp}`: the table (`kCreateSql`, custom migration 30), the
  kinds, the kind 4 data format, the kind 6 fields, the reward credits (`CreditBook`) and the grant decision
  (`GrantContext`), the restore plan (`PlanRestore`), the SQL text and the `Db*` calls (`DbWrite` makes the zone a
  participant of its unit, `AddZoneParticipant`). `zone/zone_effects.{h,cpp}`: the writers, the grant hooks and
  scopes, `Restore` and `Process`; `ZoneAccess::ApplyEffects` applies a plan. Rules `ZoneState:ReplayCreditSeconds`
  (5) and `ZoneState:CrashWindowMinutes` (30). `LootItemFields` (corpse_records) is shared with kind 4's loot list.
- **The rows.** Written on the zone's connection, inside the current unit (R-W1); a failed insert is logged and the
  action goes on. Kind 1: an item (and each bag item) looted from an NPC corpse (`slot` = equip slot), and the coin
  (`item_id` 0, `coin`); player corpses are not written (their items are in the DB). Kind 2: a ground spawn or a
  dropped item picked up (`slot` = the `hs_ground_items` id, 0 for a ground spawn). Kind 3: only a
  drop that wrote an `hs_ground_items` row (S5-11's rule on). Kind 4: in `NPC::Death` before the death handler, every
  NPC except bots, mercs, swarm pets and owned non-charmed pets, after the looters are set; `slot` = spawn2 id;
  `data` = format byte 1, corpse uid, NPC type id, the corpse's loot, who may loot it (the killer and their group or
  raid), its look and place as it lay, the wall-clock time of death and its decay and unlock timers then (zone-state
  Fields, `ZoneAccess::CorpseDeathData`); `coin` = the corpse's coin. Kind 5: both
  `merchantlist_temp` save paths of `Zone::SaveTempItem` (`slot` = the merchant id). Kind 7: `DeleteWorldContainer`
  (also the first step of `SaveWorldContainer`), `slot` = the container's object id.
- **Seq.** A row carries `Zone::GetEffectsSeq()`: the zone's seq, plus one if a snapshot was taken at this seq (the
  snapshot already holds what happened before it in the tick). A zone's boot raises its seq above the highest row of
  its zone and instance (`DbMaxSeq`, `RaiseStateSeq`), and so does a restore, so a restarted zone never writes a seq
  an older snapshot would skip.
- **Restore.** `PlanRestore` takes rows above the snapshot's seq in id order: kind 1 rows of a corpse made by a kind 4
  row in the plan are folded into its loot and coin; kinds 5 and 7 reload once per merchant or container (at the last
  row); kind 6 becomes credits; malformed rows are notes. Apply: kind 4 removes the NPC quietly (when the copy has it)
  and makes the corpse from the row, also when the NPC is not in the copy (it spawned after it: a respawn, a quest
  timer's spawn): the recorded uid, look and place, loot, coin and looters, its decay and unlock timers running on
  from the time of death (`CorpseTimesAt`: a corpse that would have decayed is not made; once the unlock time has
  gone by it is open to all, as `Corpse::Process` would have made it); then the spawn2 timer from `respawn_times`; kind 1 removes the item or coin from
  a corpse the copy has; kind 2 hides a ground spawn until its respawn or removes the object; kind 3 reloads the
  zone's ground items once (S5-11's load pairs them); kind 5 reloads the merchant's temporary list; kind 7 clears the
  container and reloads `object_contents`. Credits are dropped after `ReplayCreditSeconds` (`Process`, per tick).
- **Grants (kind 6).** The quest event dispatch (all eight `QuestParserCollection::Event*`) opens a source scope (the
  NPC's, bot's or merc's uid, else 0; the event key is FNV-1a of `<event id>:<timer or signal name>` for EVENT_TIMER
  and EVENT_SIGNAL, else `<event id>:`); `Client::HandlePacket` opens a packet scope. A grant inside a source scope and
  outside a packet scope writes a row or, when a credit matches (source, key, character, item and charges or
  amount), is skipped with a log line. Hooks: `SummonItem` (not for items it hands back held), both `AddMoneyToPP`,
  `AddEXP` with `ExpSource::Quest` (its own `SetEXP` is part of it), and a quest's `SetEXP` called alone (the delta).
  Grants outside any event (a GM command, a spell) write nothing.
- **World containers.** A move into or out of a world container (`Client::SwapItem` with a world slot), a combine
  and `Object::Close` are one transaction: the packet's unit at `Hailstorm:UnitMode` 1 or more, and at 0 a strict
  transaction of its own (`OneTransaction`) so `object_contents`, the inventory rows and the kind 7 row commit
  together. Before S5-12, `SwapItem` also wrote `object_contents` for moves between two inventory slots while a
  container was open; it now writes only when a world slot is involved.
- **Retention.** World's sweep (every 60 s, its own timer; not hourly) deletes rows older than
  `CrashWindowMinutes` + 35 minutes (the oldest kept full's 30 plus 5) in batches of 5,000 while a batch deletes the
  full 5,000, at most 20 batches and 250 ms of world's loop per run (`SweepBatches`): up to 100,000 rows a minute,
  well above a busy server's write rate (a few hundred thousand rows an hour), and one short statement when caught up. The zone's own
  prune below the oldest kept full (`DbPrune`) is written and tested but not called: S5-19 owns the kept fulls.
- **Test server.** `#zonestate load <file> effects` applies the rows above the file's seq after the load (the
  takeover path, S5-20); `#zonestate effects [above-seq [limit]]` lists the zone's rows and prints its pid;
  `#zonestate container open|put|take|show|close [slot]` (gated like `load`) drives the client's own container move path
  for the live test (no client change).
- **Not built here.** The zone-epoch fence on these rows (S5-13); calling the prune and applying effects at a takeover
  (S5-19, S5-20). An NPC that a replayed quest timer spawns again after a takeover is S5-20's (its kind 4 row keeps the
  first one's corpse and loot; whether the replayed spawn is suppressed is a takeover question).
- **Tests.** `tests/zone_effects_test.h`: `ZoneEffectsTest` (kinds, kind 4 data round trip and refusals, SQL, row
  parser, migration entry, event key, credits match and expire, a grant in a packet writes no kind 6, the source
  scope, the credit skip, the plan's seq and order, the death fold, reload once, malformed rows, sweep window; the
  death's looters, look, place and timers round trip and refusals, `CorpseTimesAt`, the sweep's batches) and
  `ZoneEffectsLiveTest` (a test schema; `utils/zone_state/smoke/s5_12_zone_effects_db.sh`: a row in a failed unit is
  gone, load above a seq, max seq, prune, sweep). Live: `utils/zone_state/smoke/zs_effects.sh` (quests
  `zs_effects_put.quest`, `zs_effects_after.quest`, SQL beside them): an item moved into a world container, the zone
  killed with `kill -9` while the container is open, and the item is in exactly one place before and after the kill
  and after the restart, then taken out once. `utils/zone_state/smoke/zs_effects_death.sh` (`zs_effects_death.quest`,
  `zs_effects_death_player.lua`, the script SQL beside them): after a save, a quest NPC is moved and killed, a spawn2
  NPC killed, and an NPC not in the copy spawned and killed; `#zonestate load <file> effects` then removes the two
  NPCs, makes the three corpses equal to those before the load (place, loot, coin, looters; decay running on) and
  sets the spawn2's wait from `respawn_times`.
- **Review fixes.** A corpse made from a kind 4 row was open to all looters, lay where the copy had the NPC and had
  fresh timers, and none was made for an NPC not in the copy: the row now carries the looters, look, place and
  timers. A grant skipped by a credit no longer records an `ITEM_CREATION` player event (`SummonItem` checks the
  grant first). The sweep runs in batches every minute (above).

### 16.13 WC as built (world containers' last user)

The owner's answer of 2026-12-14 (step5-plan.md section 4, wave 6 follow-ups): S5-12's live test found a world
container empty after a `kill -9` and restart, because stock tells "a different player" apart by `Client` pointer
(`Object::HandleClick`, `user != last_user` before `ItemInstance::ClearByFlags`), and every `Client` is new after a
restart, a move or a takeover.

- **Rule.** `Object::m_last_user_id` (a character id) replaces `Client *last_user`, set where stock set the pointer
  (`Object::Close`, `Object::Process` when the user left). Opening clears no-drop and no-rent items when
  `hs::world_container::ClearsOnOpen(last, opener)`: another character, or an unknown last user (0). Stock's
  `ClearByFlags(byFlagSet, byFlagSet)` is kept as it is (its no-drop case falls through, so it clears every item).
- **The DB.** `object_contents.hs_last_user` (custom migration 32, `phase: expand`, player DB; the SQL is
  `hs::world_container::kMigrationSql`). `ZoneDatabase::SaveWorldContainer` stamps the rows it writes with
  `hs::effects::ContainerUserNow` (the `ContainerUser` in scope, else the object's user or last user) in the same
  unit; `LoadWorldContainer` returns the stamp, set at boot (`Zone::LoadZoneObjects`) and at a kind 7 reload
  (`ZoneAccess::ApplyEffects`). This is what makes a crash restart work: a `kill -9` saves no zone state.
- **The zone state.** Section 11 goes to 1.2: kind 3 `world_container`, uid `ContentUid(3, object id)`, tags 1
  `object_id` and 2 `last_user` (left out at 0). Written for every world container that answers to a character
  (`Effective`: the user of an open one, else the last user). The section is written even when empty, and at 1.2 it
  speaks for every world container: on a load (`PlanWorldContainers`, pure) a live one whose `object_contents` rows
  carry a stamp keeps that stamp (the contents are those rows', 3.5, and the stamp is written in their unit, so a copy
  older than the rows cannot name the wrong character; read by `ZoneDatabase::LoadWorldContainerLastUsers`, a note
  for each one where it differs from the record), any other takes its record's last user or none, and records of
  containers not here are notes. A state at objects 1.1 (or with no objects section) leaves
  the zone's last users as they are, with a note. A record without tag 2 loads with no last user. S5-16 adds the user
  of a container in use to this record.
- **Deviations.** (1) The last user is also kept in the DB, not only in the zone state: a plain crash restart loads no
  state (S5-20 and S5-22 are later), and the owner's case is the restart. (2) Two stock gaps closed on the way, both
  needed once the same character can see old rows again: `Object::Close` now writes the emptied container back (stock
  handed the items to the player and left their `object_contents` rows, so the next boot would give them a second
  time), but only when something really left: `hs::world_container::ReturnItems` puts an item whose inventory write
  was refused (a poisoned character, a session retired by a ghost hand-over: `~Client` refuses before it closes) back
  into its slot, and when nothing left the rows are not touched (the `object_contents` delete is no character write,
  so nothing else would refuse it and the item would be in neither table); and a clear on open is written back (stock cleared in memory only, so a restart brought the cleared items
  back). Both are one transaction (`OneTransaction`, the packet's unit at `UnitMode` 1 or more).
- **Tests.** `WorldContainerTest` (`tests/world_container_test.h`): the rule by character; round trip with equal
  bytes; objects at 1.2 even when empty; an older record (no tag 2) loads with no last user; a state at 1.1 or with
  no objects section speaks for none; a uid that is not the object's refused; a later kind skipped; the load plan, and
  with DB stamps (the rows' stamp wins over a disagreeing or missing record; no rows: the record's); `ReturnItems`
  (all saved, all refused: the items stay and nothing changed, mixed, part of a stack); the SQL; the migration entry. `ZoneStateZoneTest`'s unknown objects kind moved from 3 to 9; `GroundItemsTest` expects
  objects 1.2. Live: `utils/zone_state/smoke/zs_effects.sh` (S5-12's world container case across a zone `kill -9`
  now passes for the same character) with a second round when `OTHER_CHAR` is set (`zs_effects_other.quest`): a
  different character opens it empty and no `object_contents` row is left; and a close round
  (`zs_effects_close.quest`, `zs_effects_reopen.quest`, `#zonestate container close`): closing with the item inside
  hands it back and leaves no row, and after a `kill -9` the same character reopens it empty with the item once in
  the inventory. A refused hand-back is unit-tested only (it needs a poisoned or retired session).
- **Not live-tested here.** A load in place, a move and a takeover carry the record (unit-tested); their live runs
  belong to S5-17 and S5-20.

### 16.14 S5-16 as built

Players (3.11, 3.3, 3.7; question 17.13, answered by the owner on 2026-12-14). Records in
`common/zone_state/player_records.{h,cpp}`; the zone side in `zone/zone_state_client.cpp`.

- **Sections.** 13 `players` (kind 1 player, nested 20 timer and 21 item timer), 14 `player_full` (kind 1, nested 20
  item; droppable), 15 `sessions` (kind 1), 16 `groups` (kind 1 group, 2 raid, nested 20 and 21 members), 17 `trades`
  (kind 1; droppable), all at 1.0. A player's uid is its `Mob::m_uid`; groups and raids `ContentUid(1|2, id)`; a trade
  `ContentUid(1, lower character id)`. 13, 15 and 16 are written even when empty (they speak for the zone's players);
  a state with no section 13 (before S5-16) leaves every player alone. A player record is refused when its character
  id is 0 or listed twice; a trade whose first character is not the lower one, or with itself; a group or raid whose
  uid is not its id; timers or inventory slots out of order.
- **The player record** (3.11.1): position, vitals, appearance, afk/lfg, target, auto attack and fire, feign, the pet,
  merchant and corpse being looted (mob references), the world container in use, the rez offer, translocate and
  sacrifice offers, duel, guild invitation, a zone summon in flight and `zone_mode`, the Hailstone handshake, tells off,
  the PvP prompt (its age), 24 `Client` timers (`PlayerTimerId`) and item quest timers (possessions and the bags in
  them, by slot and item id; the serial number is kept only as a hint, as a `Client` loaded from the DB on a move or
  takeover has new serials: `ItemTimerMatches`). Its buffs are section 6 records under the player's uid
  (`ZoneAccess::BuffsOf`, the NPCs' code), put back with `ApplyMobBuffs` and a full buff refresh when they changed.
  For a player, unlike an NPC, a buff it holds that the record does not have in that slot fades the normal way
  (`BuffFadeBySlot`: the illusion, mount, levitate, size, bind sight, root or mez undone, its fade event run), and a
  saved buff it did not hold there gets the effects a zone-in puts back (`Client::ReapplyBuffEffects`, taken out of
  `CompleteConnect`'s loop unchanged: the illusion, here also of a buff that is not persistent, the mount, silence,
  amnesia, divine aura, invisibility, levitate, the procs). A buff the same in both keeps its running effects.
- **The checklist.** `kClientMembers` in `zone/zone_state_client.cpp` names every data member of `Client` (334 today)
  as carried, player DB, rebuilt, session or not carried, with a reason. `ZoneStateClientMembersTest` parses
  `zone/client.h` and fails on a member without a row or a row without a member.
- **Offers** (`OffersAfterLoad`): a load in place and a move keep everything; a takeover keeps the rez offer and an
  accepted duel and cancels translocate and sacrifice offers, a pending duel challenge, a guild invitation and a zone
  summon (`zone_mode` back to unsolicited).
- **Trades** (`TradeAfterLoad`, question 17.2): kept with both sides back to "trading" by a load in place and a move;
  cancelled by a takeover. Coin offered to a trade has already left the purse (stock), so a load never changes it, it
  only notes a difference. Each client is told with an empty `OP_TradeCoins` (to clear its accept mark) and a line
  ("accept it again"). A trade is carried only when both traders are.
- **`player_full`** (7.5): the profile and extended profile bytes, the inventory (`hs::ground_items` item encoding),
  `unit_seq`/`save_seq` from `ZoneFence::Get` and a layout id (`PlayerFullLayout`: the structs' sizes). Written only
  by `#zonestate save NAME full` (`TakeFull(..., with_full)`): S5-17's planned move sets it. A load notes what the
  target would do (`UseCarriedCopy`: use it only when both sequences are known and equal to the lease's now and the
  layout matches; else the DB).
- **Sessions.** `ZoneAccess::SessionBlobOf` / `ApplySessionBlob` are the hook C5-5 replaces. The blob today: a format
  byte (1), the Hailstone session id, the last resync id and the same-host attaches. Over `ZoneState:SessionBlobMax`
  (4096) it is not written. Put back only on the same session (resync ids continue from the larger).
- **Groups and raids.** World owns them (world-ha.md 4.3): the records are written for every group or raid with a
  carried member, and a load compares and notes (members, leader); a member here that its group lost hold of is linked
  again (`Group::UpdatePlayer`). A raid's bot member has character id 0: stock keeps a bot in `RaidMember::member` as
  its `Bot` forced to `Client*`, so no `Client` field is read through it unless `is_bot` is false.
- **The content-feed token** is not carried: no tag names it (`ZoneStatePlayerTest::NoContentFeedTokenTest`); a load
  in place keeps the live token.
- **Players not here** (question 17.13). `PlanHeld` gathers, per absent character, its record, session, full copy,
  bots, mercs, pets (a bot's pet with the bot's owner) and their section 6-8 records; `Zone::m_held_players` (a Zone
  member, not a global) keeps them for `HoldMs` = `ZoneState:ResumeWaitSeconds` + `Zone:ClientLinkdeadMS`. The arrival
  (`PlayerArrived`, from the end of `Client::CompleteConnect` and from the resume attach before its resync) follows
  `PlanArrival`: a resume applies the record and session blob too; a zone-in only the companions (the DB character is
  newer). A zone-in uses the hold only when `ZoneInDropsHold` allows it: the owner comes back from character select
  (`character_data.ingame`, set by world at enter-world and cleared at a zone's disconnect) and its character was last
  saved (`last_login`, `Client::Save`'s stamp) before the hold began, both as `Handle_Connect_OP_ZoneEntry` read them
  (`ZoneAccess::NoteZoneEntry`). An owner that comes from another zone, or was saved anywhere after the load, played
  on elsewhere (its pet may have died, a bot been camped, its fights ended): its held entry is dropped with a note and
  nothing of it is applied. Bots up already (a grouped bot respawns at zone-in) are updated; others are made with `Bot::LoadBot` and
  `Spawn` (Bots:Enabled, the spawn limit and the owner checked) and put back in their group slot. A merc is the one the
  stock zone-in brings (`SpawnMercOnZone` if none); a suspended merc is not made. The owner's pet is the one the zone-in
  remade from `character_pet_info`, else made with `MakePoweredPet`; a bot's pet is updated if its bot brought one.
  Then `ApplyNpcRecord` (pets), `LinkCompanions` and `ApplyNpcCombat` as S5-5 does; on a zone-in they stay by their
  owner (the records' positions are dropped). `#zonestate held` shows the hold and the last arrival's notes.
- **Deviations.** (1) The user of a world container in use is on the player record (`tradeskill_object_entity_id`),
  not a field of section 11 kind 3 (16.13 said so): the user is a player, and only a player's own record can be put
  back into its `Client`. (2) Not carried, against 3.11.1's first list: the cast in progress (a load in place does not
  interrupt it, a move or takeover loses it, as the loading-screen move does), `m_last_moved` (a steady clock),
  `p_timers` (player DB), XTargets (rebuilt), `tmSitting`. (3) A load in place puts a player back where it was saved
  with `MovePC` when it moved more than one unit. (4) `#zonestate verify` compares trades with their accept marks
  cleared (its load in place clears them, and tells the clients), and leaves a real load's hold alone. (5) The
  session blob functions are `ZoneAccess` statics in `zone_state_client.cpp`, not a separate file. (6) A zone-in
  arrival within the hold counts only for an owner that was away the whole time (`ZoneInDropsHold`); 17.13's resume
  always does.
- **Tests.** `ZoneStatePlayerTest` (`tests/zone_state_player_test.h`): round trip, equal bytes, defaults left out,
  empty sections speak, a state before S5-16 is silent, malformed refused, offers by load kind, trades, the carried
  copy's use, `PlanHeld`, `PlanArrival`, the hold and blob size, no content-feed tag, timer names, `ZoneInDropsHold`,
  `ItemTimerMatches` (another serial, the same item).
  `ZoneStateClientMembersTest` (`tests/zone_state_client_members_test.h`): the checklist, with a parser test.
- **Live** (written, not run): `utils/zone_state/smoke/zs_players.sh HOST USER PASS CHAR USER2 PASS2 CHAR2`. Round 1:
  two playprobe clients group, A buffs itself and targets B, a trade is opened and A accepts (`#zonestate trade`),
  B has a rez offer (`#zonestate rezoffer`), save and load in place: group, buff, target, trade (both "trading") and
  the rez offer kept, verify passes, both content feeds answer (`FEED=1`: a version applied after the load reaches
  both). Round 2: A's pet and bot saved, A camps, B loads with A away (held), A logs in: its bot is made and its pet
  updated from the held records. Round 3: A's pet and bot saved, A zones to OTHER, B loads with A away (held), A zones
  back: the hold is dropped ("it came from another zone") and its bot and pet stay as they came. The test tools `#zonestate trade` and `rezoffer` need `ZoneState:AllowLoadCommand`.

### 16.15 S5-13 as built

Zone ownership: the epoch and the lease (9.2, 4 rule 1). Rules and statements in `common/hs_zone_owner.{h,cpp}`; the
zone side in `zone/zone_owner.{h,cpp}`; world's seed in `world/zonelist.cpp`.

- **Table.** `hs_zone_owner` (player DB), custom migration 33 (expand; renumbered at merge if needed): `zone_id`,
  `instance_id` (key), `epoch`, `host`, `uid_era`, `lease_until` (DB clock), `updated_at`. Rules
  `ZoneState:OwnerLeaseMS` (3000) and `ZoneState:OwnerRenewMS` (1000), kept in range (lease 500-60000, renew 100 up
  to half the lease), read when the zone takes its zone.
- **Take.** At every `Zone::Bootup`, before the zone is made, on the zone's connection outside any unit (a row lock
  held to the end of a world message would stall the renewals): the row is made when missing, then `epoch = E + 1`,
  `host`, a new `uid_era = LEAST(GREATEST(uid_era + 1, UNIX_TIMESTAMP()), 2^31 - 1)` and the lease, in one `UPDATE ...
  WHERE epoch = E` (a lost race reads again, three tries). The boot's entities take that era (`EntityList::SetUidEra`),
  so it is above every earlier era of the zone, the boot-second eras of 16.1 included; a counter wrap raises the
  row's era at the next renewal. The host id is `<machine>-<pid>` until hosts have configured names (H5-6).
  **Deviation:** a boot takes the zone also from a live owner (logged): the newest boot wins, as S5-14's interim did,
  now with a real epoch, and the old owner finds the epoch moved at its next renewal. hs-control's wait for the old
  lease (9.2's takeover order) is S5-20's, not the boot's. A take that fails at `Hailstorm:UnitMode` 2 or more fails
  the boot (a zone that cannot take its epoch never runs unclaimed); below 2 it is logged and the zone boots without
  an epoch (unfenced, registered with world unclaimed, as before).
- **Renewal.** One renewer thread per process (`hs::zone_owner::Renewer`), on its own connection (lock wait 1 s, read
  and write 2 s, no silent retry; made again after a connection error), every `OwnerRenewMS`, for every zone of the
  process. A zone is renewed while it boots, then only while its last activity was within `OwnerLeaseMS`: its last
  tick end (its zone watch, the tick page's source, H5-4c) moved on by the DB time since it
  (`hs::zone_owner::LastActivity`), so a zone waiting on a slow statement is not taken for hung (the watchdog's rule,
  owner answer 4.3; the fence still guards what it writes). The renewer reads each zone's watch under its own mutex at
  the start of a round, never after `Remove` returned (the host frees a zone's watch once the zone ended; review fix
  for several zones in one host, H5-5a). **Risk (settled by S5-13b, 16.16: the lapsed lease is taken again when unmoved; this paragraph is S5-13 as it was):** a tick that runs the zone's own code (not the DB)
  for longer than `OwnerLeaseMS` (3 s), such as a `#reloadquests` or a large repop in a busy zone, lets the lease
  lapse, and at `UnitMode` 2 or more the zone then stops with abandon (no save, no kick: players lose what they did
  since their last save) even though no other host wants the zone. Raise `ZoneState:OwnerLeaseMS` on a server that
  runs at 2 or more if such ticks are seen ("would stop" lines at `UnitMode` 1 show them first). The lease's age is counted from the send time of the last renewal that
  counted, so the zone stops before the DB's `lease_until` passes. A renewal that changes 0 rows reads the row: epoch
  or host moved, or the row is gone, is "moved", for good.
- **Self-stop.** The zone thread reads its verdict on each running tick (`ZoneOwner::Process`, after the tick
  boundary): moved (at once) or expired (`OwnerLeaseMS` without a renewal; since S5-13b only when the re-take of
  16.16 cannot be confirmed) ends the zone with `StopKind` abandon (no
  save, no kick; leases released and world told, as an abandon from running) when `Hailstorm:UnitMode` is 2 or more.
  Below 2 it logs "would stop zone [..] (epoch [E]): ..." once per episode (again every 60 s) and runs on; a lease
  renewed again logs "holds its lease at epoch [E] again". A frozen zone never stops here: the pause's deadline reads
  the owner (the `OwnerCheck` S5-13 sets on the runner, with the runner's epoch) and becomes a hold.
- **Release.** `Zone::Shutdown` after the last saves (and a failed `Zone::Init`): `lease_until = NOW(3)`; the epoch
  stays, so the next boot anywhere takes E + 1 at once.
- **Fence.** `hs::zone_owner::TouchZoneTables` adds the thread's zone as a unit participant where a zone-owned table
  is written: `hs_ground_items` (insert, lock, delete, uid, the load's purge), `object_contents` (world containers),
  `respawn_times` (`UpdateRespawnTime`, `ClearSpawnTimers`), `merchantlist_temp`, `spawn_condition_values`,
  `zone_state_spawns` (`hs_zone_effects` adds its own zone, S5-12; a player corpse its zone, W5-5d). The zone's
  `Fence::CheckZone` runs `SELECT epoch ... LOCK IN SHARE MODE` in the unit's transaction just before its COMMIT
  (fence on: `UnitMode` 2 or more) and rolls the unit back unless the epoch is the zone's own. Another zone's key (a
  corpse of another zone), or a zone without an epoch, passes.
- **World.** Every zone sends `zone.owner` with its epoch before `SetZone` at its boot and on every new world
  connection, so world registers it at its real epoch. World reads the zone's epoch from `hs_zone_owner` once per zone
  in its life before the zone's first registration (`Registry::SeedHighest`): after a world restart an older owner
  that reconnects first is stale (16.10's blocking point). A failed read does not seed: the zone's next registration
  reads it again. Unclaimed registrations stay, for a zone whose take failed below `UnitMode` 2 only. **Deviation (owner accepted 2026-12-15)
  from 16.10 ("a zone that cannot take the epoch must not register unclaimed"), for the owner to confirm:** at
  `UnitMode` 2 or more such a zone does not boot, and world (reading the same rule) never lets an unclaimed
  registration adopt the zone's epoch (`RegisterUnclaimed(..., adopt = false)`: epoch 0, stale once the zone has an
  epoch). Below 2 an unclaimed registration still adopts the zone's epoch when the zone has no owner, as before
  S5-13, so a DB hiccup at a zone's boot never keeps the zone from running on a server with the fence off (step5-plan.md
  section 2 row 29: new behaviour only at 2 or more); such a zone holds no epoch and writes unfenced, as every zone
  did before. The zone state header's `epoch` is the zone's epoch.
- **Rows are never deleted.** Every zone and instance that ever booted keeps its `hs_zone_owner` row; instance
  deletion does not remove it. On purpose: world keeps a zone's highest epoch for its life, so a deleted row would
  give a reused instance id epoch 1 below world's kept epoch, and its zone would be stale until world restarts. The
  rows stay bounded (instance ids are `uint16` and recycled; a reused id carries on from the old epoch and era, which
  is harmless). A cleanup of rows with no live lease for instances that no longer exist, together with world's
  registry, can come with the D slices if the table ever grows large.
- **GM.** `#zonestate owner` starts with the zone's own lease ("epoch E on host H: held (last renewal N ms ago ...)");
  `#zonestate owner hold <seconds>` (`ZoneState:AllowFaultCommands`) stops this zone's renewals, so the lease expires
  as if the DB did not answer.
- **Tests.** `ZoneOwnerTest` (`tests/zone_owner_test.h`, scripted `hs_zone_owner` and a scripted DBcore): the
  statements, the settings' range, take (row made, epoch and era, from a live owner, an era at the top, a DB error),
  a lost race, renew / moved / another host's name / a gone row / an error, release keeps the epoch, the era raise,
  the zone check, the verdicts and the four unit modes, the renewer (renewed while booting, a zone whose ticks
  stopped expires 3 s after its last renewal and comes back, DB errors and no connection expire it, a lost connection
  is dropped, held renewals, a moved epoch is for good, the era goes out with a renewal, a removed zone), its thread, a
  unit that wrote `respawn_times` committing at the zone's epoch and rolling back once it moved, world's seed, the
  migration entry. `ZoneOwnerLiveTest` (MariaDB, test schema; `utils/zone_state/smoke/s5_13_owner_db.sh`): take,
  renew, a zone-table unit commits, another host's take is moved for the old owner and its next unit rolls back (row
  absent, no transaction left), a 500 ms lease lapses, the renewer expires a held lease, renews and sees a take by
  hand, release and the next take, the era raise.
- **Live** (written, not run): `utils/zone_state/smoke/s5_13_owner.sh` with `MODES="2 1"`: per mode, a zone process
  started by hand takes the zone and world registers it at its epoch; (moved) the epoch is taken by hand in SQL: at 2
  the zone logs "lost its ownership" within 5 s and the process ends, at 1 it logs "would stop" and runs on; (expiry)
  the row is held locked by another session for 8 s so no renewal goes through: at 2 the zone stops ("its lease
  expired"), at 1 it logs "would stop" and then "holds its lease ... again"; (routing, S5-14's older-epoch case with
  real epochs) a second process takes the next epoch and world moves the owner to it; at 2 the first stops itself, at
  1 it runs on stale and, once the second stops, the zone has no owner (the older one is never promoted).
  `Hailstorm:UnitMode` goes back to 0 at the end. **Deviation:** 16's "a write from it is refused" is checked for the
  zone-owned tables by `ZoneOwnerLiveTest`; a character write (`SaveCurrency`, `character_data`) is refused only once
  the takeover moved the character's lease (`MoveLeases`, S5-20); in S5-13's live test the zone stops within a
  renewal period of the take. `s5_14_routing.sh` and `s5_14_a.quest` now expect the S5-13 rule (the first process
  stays stale; the zone has no owner once the second stops).

### 16.16 S5-13b as built (a lapsed lease taken again)

Owner answer 2026-12-15 (step5-plan.md section 4, wave 9 follow-ups): a lapsed lease alone no longer stops the zone.
Code in `common/hs_zone_owner.{h,cpp}` (`Retake`, `Reclaim`, `Renewer::Retaken`/`MarkMoved`) and `ZoneOwner::Process`.

- **When.** At `Hailstorm:UnitMode` 2 or more, when the zone thread's verdict is expired (no renewal that counted for
  `OwnerLeaseMS`: the renewer skips a zone whose last tick ended more than a lease ago, so a tick of the zone's own
  code longer than 3 s, such as a large `#reloadquests`, lets it lapse). Below 2 nothing changed: "would stop" is
  logged (its line now adds that at 2 or more an expired lease is first taken again) and the zone runs on.
- **Only a long tick.** The renewer counts, among the rounds that failed since its last renewal, those that failed
  on the DB (an error, no connection) or were held (`Lease::db_errors`, `last_db_error`); its long-tick skips ("no
  tick ended for N ms") do not count. A lapse with any such round is not a long tick alone: the zone stops at once
  as before S5-13b, without a statement ("...; it could not take the lease again: the renewer could not renew it on
  the DB in this lapse (N such rounds; last: ...)"), so an owner cut from the DB (9.2, S5-20) still stops about
  `OwnerLeaseMS` after its last renewal and never waits on the dead DB (review fix).
- **Re-take.** On a connection of its own (made for the re-take, with the renewer's options: 2 s connect, read and
  write timeouts, no retry, a 1 s lock wait; not the zone thread's `database` connection, whose 10 s timeouts and
  retry would hold a frozen zone for 13 to 25 s on a cut path), at the next running tick: the row is read
  (`ReadRow`); epoch and host still the zone's: `SET STATEMENT innodb_lock_wait_timeout = 1 FOR` the renewal's
  `UPDATE ... SET lease_until = NOW(3) + lease WHERE epoch = mine AND host = me`. One row: re-taken; the renewer's
  lease counts from the statement's send time (`Renewer::Retaken`, errors cleared), the zone logs a warning ("let its
  lease lapse in a long tick (the tick took about [N] ms; no renewal for [M] ms, lease [L] ms). Nobody took the zone,
  so it took its lease again at epoch [E] and runs on (re-take [K] of this zone ...)") and runs on. The tick length is
  the time since the previous tick's check. The epoch never moves in a re-take, so the zone's writes stay fenced at
  the same epoch throughout, and the renewer carries on from there.
- **Moved.** The row read with another epoch or host, or gone, or the UPDATE changing nothing because a take came
  between the read and the update (the take stands: the re-take loses cleanly, never overwriting it): the renewer's
  lease is marked moved for good (`MarkMoved`) and the zone stops with abandon ("lost its ownership at epoch [E]: its
  epoch moved while its lease had lapsed ...: the zone is at epoch [F] on host [H]").
- **Not confirmed.** No connection for the re-take, a read or update error (the DB does not answer, or the row is
  locked past the statement's 1 s), DB errors of the renewer in the lapse (above),
  held renewals (`#zonestate owner hold` stands for a DB that does not answer) or a zone the renewer no longer has:
  the zone stops as before ("lost its ownership at epoch [E]: its lease expired: ...; it could not take the lease
  again: ..."). **Clarification, not a deviation:** the owner answer says only a moved row stops the zone; a zone
  that cannot reach its row cannot tell, and 9.2 (S5-20's "owner cut from the DB" case) needs it to stop so a takeover
  may follow. `s5_13_owner.sh`'s expiry phase (the row locked for 8 s) therefore still stops the zone at 2: the
  re-take's UPDATE waits 1 s on the lock and fails.
- **Cost.** Only after a tick that already ran past the lease with the DB answering the renewer: one connect, one
  read and one update on the zone thread, normally a few ms (about 1 s on a row lock). Worst case, the DB cut during
  the long tick itself (the renewer skipped the zone, so it did not see the cut): the 2 s connect timeout, or once
  connected up to 2 s per statement (read, update, a second read after a lost race), so the zone stops at most a
  few seconds later than before S5-13b; its writes stay fenced meanwhile.
- **Tests.** `ZoneOwnerTest`: `RetakeTest` (lapsed and unmoved: re-taken, epoch unchanged; moved: another epoch,
  another host, a gone row, nothing written; read and update errors are errors), `RetakeRaceTest` (a take between
  the re-take's read and update: Moved, the take's epoch, host and lease stand, the old epoch fails the zone check),
  `ReclaimUnmovedTest` (a 7 s tick with no tick end: expired, re-taken, held, the renewer renews on; a second long
  tick too), `ReclaimMovedTest` (taken meanwhile, row gone, a take racing the re-take: moved for good, no more
  renewals), `ReclaimNotConfirmedTest` (1205, a lost connection, held renewals, an unknown zone: expired; taken again
  once the DB answers), `ReclaimCutFromDbTest` (review fix: a lapse whose renewer rounds failed on the DB (error
  2013, no connection) or were held, alone or mixed with long-tick skips, stops with no connection asked for and no
  statement sent; a re-take that cannot connect is expired; a renewal clears the DB-error count). `ZoneOwnerLiveTest` adds: a lapsed 500 ms lease taken again (live again, same epoch), a row
  locked by another session (error 1205 after about 1 s: `SET STATEMENT` parses on the server), and moved after
  another host's take.
- **Live** (run in wave 10, results below): `utils/zone_state/smoke/s5_13b_retake.sh` with `s5_13b_hang.quest` and
  `s5_13b_moved.quest`, at `UnitMode` 2 with `ZoneState:AllowFaultCommands` on for the run only: a zone process
  started by hand; a GM's `#zonestate hang 5` makes a 5 s tick; the zone logs "took its lease again at epoch [E]",
  never "lost its ownership", its row stays at E with a live lease and the process runs on; then a `#zonestate hang
  8` with the epoch moved in SQL 4 s in: the zone logs "lost its ownership at epoch [E]: its epoch moved" after the
  tick and the process ends. Both rules go back at the end (`UnitMode` 0, `AllowFaultCommands` false). The cut from
  the DB (the review fix) is a step of the integrator's live plan: the zone host's path to MariaDB blocked (for
  example `iptables -I OUTPUT -p tcp --dport 3306 -j DROP` in the zone's network namespace) with the zone ticking
  normally; the zone logs "the renewer could not renew it on the DB in this lapse" and its process ends within
  about 4 s of the block, not 13 to 25 s.
- **Live results (wave 10, 2026-12-15, the merged step 5 build).** `s5_13_owner_db.sh` PASS (ZoneOwnerLiveTest 1/1);
  `s5_13b_retake.sh` 12 PASS 0 FAIL (unmoved: "took its lease again at epoch [57]" after a 5 s tick, row at 57 with a
  live lease, the process on 10 s later; moved: stopped by the zone's own re-read); `s5_13_owner.sh` 28 PASS 0 FAIL
  (its expiry phase now stops with "the renewer could not renew it on the DB in this lapse (2 such rounds; last: the
  renewal failed (error 1205))", no re-take tried). **The cut from the DB, by hand:** a zone process at `UnitMode` 2
  (qeynos2:7099, idle, no players); its three DB connections dropped by source port and every new connection to 3306
  in the server container's namespace dropped (iptables in a helper container sharing that namespace; world's
  connections untouched). The review fix works: the renewer's reconnects failed (2002), the zone stopped with "...;
  it could not take the lease again: the renewer could not renew it on the DB in this lapse (2 such rounds; last: no
  DB connection)" and no re-take connection was tried. **But the process ended about 35 s after the block, not 4 s:**
  the zone thread itself was blocked in a query of its own on its `database` connection (the watchdog's "zone.stuck
  ... phase [game]" at 10.5 s; the renewer's warning reads "no tick ended for 35495 ms"), and the stop is taken only
  at a tick's end. The time is the zone thread's own DB timeouts (W5-1a's 10 s read and write timeouts, a retry and
  a reconnect), not the lease code. Its writes stay fenced throughout and a takeover may start once the lease has
  passed (3 s), so this delays only the old process's exit and its players' link death. **Open, for the owner (S5-20
  design):** shorter DB timeouts on a zone thread at `UnitMode` 2, or accept that an owner cut from the DB exits after
  its blocked query gives up (about 35 s) rather than 3 s.

### 16.17 DBT as built (strict DB timeouts at UnitMode 2 or more)

Owner answer 2026-12-15 (step5-plan.md section 4, wave 10 follow-ups): 16.16's DB cut took about 35 s because the
zone thread waited in its own statements (W5-1a/W5-5d's 10 s read timeout, the silent retry of 10 s more, then a 5 s
connect per later statement of the tick), and the stop is taken only at a tick boundary. Code in `common/dbcore.{h,cpp}`
(the down hold, the presets), `zone/zone_db.{h,cpp}` (`SyncPhase`, `ApplyUnitOptions`, `ApplyHostOptions`) and
`zone/main.cpp` (the tick boundary, the host's start).

- **Values.** `DBcoreOptions::ZoneUnitsStrict()` = `ZoneUnits` with `WithStrictTimeouts`: connect 2 s, read and write
  3 s (above the units' 2 s `innodb_lock_wait_timeout`, so a lock wait still ends in its own 1205, not a lost
  connection), the init command and `retry_once` kept, and a 2 s **down hold** (`down_hold_ms`, new in DBcore, 0 =
  off = stock): once a statement waited 1 s or more for an answer that did not come (a lost connection after a wait:
  a timeout, `kSlowFailMs`) or a connect failed, the session is down for 2 s: its statements fail at once with 2006
  (nothing sent, no connect), then the next statement connects again. A timed-out statement is not retried (the retry
  would wait again); a fast lost connection (an idle session the server closed, a DB restart) is retried as before. A
  ping of a held session does nothing; a ping that timed out takes it down. The hold is the session's: `content_db`
  sharing the zone's session (`SetMySQL`) shares it. One warning per episode ("[db] The DB connection [..] is down:
  ...; its statements, and this thread's on its other connections to that DB server, fail at once for [2000] ms, then
  it connects again"); an answer or a connect ends the episode.
- **The thread's hold of a DB server** (review fix). Each session has its own read timeout, and a zone thread uses
  several sessions to one DB server: its own (with `content_db`), the host's two (pings, log and player event writes,
  quest bodies) and a quest's own (`QuestDB`). Without more, one tick could pay one timeout per session (the 10 s
  pings alone: zone, host, host content, about 9 s). So a session with the hold on that goes down also holds, on the
  calling thread only, every other session with the hold on to the same server (host and port) for the same 2 s: the
  tick pays one timeout. A statement on a session another thread is using (the host's, during that thread's own
  timeout) is not waited for when this thread already holds its server: it fails at once (not inside this thread's
  unit or strict transaction, whose failure is recorded under the session's mutex). Sessions to another server, and
  sessions with the hold off (below 2), are not touched. An answer or a connect to that server on the thread ends it.
- **When.** At `UnitMode` 2 or more while the thread's zone runs (`is_zone_loaded`): `hs::zone_db::SyncPhase`, at each
  tick boundary right after the owner check and outside any unit, compares the wanted options
  (`DBcoreOptions::ForZoneThread`) with the connection's and, on a change, sets them and reconnects (the library reads
  the timeouts only at connect); a session that a begun unit keeps is replaced at the next boundary. A boot (no zone
  loaded yet: content loads, `Zone::Init`, the zone's data buckets, add-ons) keeps `ZoneUnits`' 10 s, and so does a
  thread whose zone ended (its next boot). Below 2 nothing changed: `ZoneUnits` at 1 (a connection that was strict
  goes back to it, also at 0), stock below 1. A rules reload (`#reload rules`) applies the same rule.
- **Other sessions on the zone thread.** A separate content session (a content server) takes the plain strict
  timeouts while running at 2 or more (`ForPlainSession`; library defaults otherwise, as before). The host's sessions
  (`hs::zone_db::Host()`, `HostContent()`: the keepalive every 10 s, log and player event writes, both used from
  zone threads; with the library's defaults they have no read timeout, so a ping on a cut path could hold a zone for
  minutes) take them from the host's rules once the host's own loads are done (`ApplyHostOptions` in main(), before
  any zone thread starts), and again at a rules reload (`#reload rules`, each zone thread; the first changes them, a
  mode that crosses 2 either way reaches them; a session a transaction keeps takes them at its next connect, with a
  warning). A quest's own connection (`QuestDB`: `Database(Database.Default, true)`, or a host it names) opened while
  the zone runs at 2 or more takes the plain strict timeouts before its connect; one opened earlier keeps what it had.
  The renewer, the re-take and the lease worker keep their own short timeouts; the content reader (D5-13) keeps its 2
  s. The quest store's fill lock (`hs_quest_scripts_fill`, a runtime `#reload quests` on `HostContent`, which is
  strict at 2) is asked for in 1 s steps up to 60 s instead of one 60 s `GET_LOCK`, which would end in a lost
  connection after 3 s and hold the host's content session down; the store's other statements are short.
- **Budget.** The cut at t0: the renewer's lease lapses at t0 + 2-3 s with DB-error rounds (16.16). The zone thread's
  in-flight statement fails by t0 + 3 s, the rest of its tick fails at once, so the next boundary's owner check stops
  the zone at about t0 + 3 s; if its first failure came early (a statement that was already waiting), a connect after
  the hold costs at most 2 s more, about t0 + 4 s. This holds across the thread's sessions to the DB server (the
  thread's hold above), not only on one. Unit tests: 60 statements after the cut cost one 3 s timeout (the hold off:
  every statement waits 10 s and is retried); a tick on the zone's session and the host's two costs 3 s.
- **Cost and risk.** A running zone's single statement that legitimately takes over 3 s (a server that stalls under
  load, a very large write) fails at 2 or more, and its unit fails as for any DB error (the fence keeps its writes
  out); at 2 or more a zone whose DB stalls that long cannot hold its lease anyway. For 2 s after such a failure the
  zone's statements, and that zone thread's on its other sessions to the same server, fail at once. Boot-time loads
  keep 10 s; a runtime quest store reload runs on the host's strict content session (its fill lock waits in 1 s
  steps; a single store statement over 3 s would fail and hold that session down for 2 s). **Deviation:** none from
  the owner answer; the values are constants in `DBcoreOptions` (not rules); a rule can follow if a server needs them
  changed.
- **Tests.** `DbTimeoutsTest` (`tests/db_timeouts_test.h`): the presets (strict read above the lock wait; below 2
  unchanged), `ForZoneThread`/`ForPlainSession` by mode and phase, a timed-out statement not retried and the session
  held (2006, nothing sent, no time spent; one episode; the hold passes; an answer ends it), the tick budget (60
  statements: one send, 3 s) against stock (3 statements: 6 sends, 60 s), a fast lost connection retried, other
  errors never hold, the hold off is stock, a shared session (`SetMySQL`) shares the hold, a unit whose write timed out
  fails without COMMIT, options set back clear the hold, and against a refused local port a failed connect holds the
  session (no connect attempt while held, one after it, `Reconnect` not refused, a held ping does nothing). After the
  review: the thread's hold across a zone session and the host's two (one 3 s timeout for all; the host's timeout
  holds the zone's session too; a hold-off session untouched; an answer ends it), another server not held, a session
  another thread holds not waited for; and the zone side's choices (`hs::db::SyncZoneSessions`, which
  `ApplyUnitOptions`/`SyncPhase` run; `hs::db::SyncPlainSessions`, which `ApplyHostOptions` runs) on scripted
  sessions: boot, running and ended at modes 0, 1 and 2, a mode lowered while running, an owed reconnect (retried each
  boundary quietly, the lock wait sent once, one line when it succeeds; a failed connect is not owed), the shared and
  the separate content session, the host's sessions at a mode change and a refused replacement.
- **Live** (written, not run): `utils/zone_state/smoke/dbt_db_cut.sh`, 16.16's cut by script: `UnitMode` 2, a zone
  process started by hand logs "Zone connection options for Hailstorm:UnitMode [2], zone running: connect [2] s, read
  and write [3] s, down hold [2000] ms" and the host's strict line; a helper container (NET_ADMIN, the server
  container's network and PID namespaces) drops the process's DB connections by source port and new connections to
  the DB port; the zone must log "lost its ownership" within 5 s (`CUT_LIMIT`, polled from its log) with "the renewer
  could not renew it on the DB in this lapse"; the process's end (its teardown included) is reported as INFO; the
  rules and the helper are removed and `UnitMode` goes back to 0, also after a failure.

### 16.18 S5-17 as built (planned move between zone hosts)

A zone moves from the zone host that runs it (the source) to another zone host (the target), section 7's steps 0-9,
driven by the source host. Code: `common/hs_zone_move.{h,cpp}` (the wire, the plan, the two state machines, parked
references), `common/hs_free_ids.{h,cpp}` (recently freed entity ids), `zone/zone_move.{h,cpp}` (the zone thread's
side: quiesce, final, decoys, forwarding, the shadow's gate, re-keying by character id), `zone/zone_state_link.{h,cpp}`
(the state link), `zone/zone_move_host.{h,cpp}` (`hs::zonehost::MoveHost`, the host thread's side),
`hs-control/api/zone_move.cpp`, `hsctl cluster move`.

- **Entry.** `hsctl cluster move ZONE[@INST] HOST [--mode shadow|bytes] [--budget MS] [--fault
  refuse_format|digest_mismatch] [--inject] [--strict]` calls `POST zones/{zone}/{instance}/move` (`cluster.manage`,
  audited `zone.move`). hs-control finds the source and the target in its host list (`PlanFromHosts`: the target's
  `local_address` if it has one, else its address, and its resume port), refuses (409) a move when no host runs the
  zone, when two do (a move is under way), to a target that is not connected, draining, already runs the zone or gave
  no address or resume port, and sends `zone.move` on the source's
  host link (180 s). The answer: 200 moved (epoch, mode, freeze ms, players, forwarded messages, the target's `ready`
  with the digest and the fidelity report, the step timings), 502 aborted (the reason; the zone stays on the source),
  504 no answer. hsctl prints "Moved ZONE to HOST at epoch E (mode M): frozen N ms, ..." with "target: digest ...,
  zone sections equal|differ: ..." and "timings: step=ms ...", or "Move aborted, the zone stays on SRC: reason". The
  `--fault` and `--inject` options need `ZoneState:AllowFaultCommands` on the source (refused otherwise).
- **State link.** `ServerOP_HsZoneState` (0x47C9) over servertalk, identity "ZoneState", on the host's resume port
  number (TCP; the resume UDP socket keeps the same number): each host listens; the source connects out. Frames:
  header `u8 kind` (1 control JSON, 2 state blob, 3 forwarded world message), `u8 format` (1), `u16 0`, `u32 move_id`.
  A thread `h:state` owns the link; the host loop takes its messages each pass. Ops: `move.prepare`, `move.prepared`,
  `move.state` (the blob follows as a state frame), `move.ready`, `move.committed`, `move.owner_ack`,
  `move.end_forward`, `move.running`, `move.abort`.
- **Steps as built.** Source: connect, `move.prepare` (zone, instance, epoch E, mode, format, the move id); the target
  checks the format (`ZoneState` format 1 and its sections) and `ZoneState:ShadowsPerHost` (2) and boots the zone
  **frozen as a shadow** (`ZoneSpec.shadow`: the zone loads its content but does not take ownership; `ZoneOwner::BootAsShadow`;
  world is told `zone.owner` role Shadow and routes nothing to it; it pauses itself at once with a 120 s deadline,
  `kPrepareLimitMs`). In shadow mode the source sends a first full (`TakeFull`), which the target checks and applies
  (`LoadForMove`) while the source keeps running; in bytes mode nothing is sent before the freeze. Step 0 (quiesce):
  the zone thread refuses while a client is zoning in or out, a lease is pending or a client is not yet in the zone
  (busy, retried every 100 ms up to 10 s, then an abort), else saves every player (`Save(2)` in a unit) and, in the
  same zone-thread Exec, pauses the zone (`Runner::FreezeHere(Pause)`, deadline = budget, `ZoneState:MoveFreezeBudgetMS`
  750 clamped to 10 s, or `--budget`): no tick runs between step 0's check and the pause, so no player starts zoning
  in or out after it (a frozen zone takes no new client). From here the zone's resume is fenced (below). Steps 2-3:
  it takes the final full and sends it. Step 4: the target parses it (5.3's integrity check: every section and the
  digest), applies it with `LoadKind::kMove`, and compares the zone's player-free sections (2, 4, 9, 10, 11) with what
  the source said (the fidelity report); it answers `move.ready` with the digest and the report. Step 5: the target
  takes the epoch with one conditional write (`ZoneOwner::TakeForMove`, `TakeExact`: `UPDATE ... SET epoch = E+1, host
  = target WHERE epoch = E`), sets a new uid era, turns on its gate (below) and claims `zone.owner` role Owner; it
  answers `move.committed`. Step 6: the source makes its pause a hold (`Hold{E+1}`), sends each player the decoy zone
  change, claims role Held, and once world answers (or after 5 s) sends everything world had sent it since the freeze
  as forward frames, then `move.end_forward`. Step 7: the target runs (`Resume`) and holds world's own messages until
  `end_forward`; it plays the forwarded ones first, then its held ones (dropping a held one that equals a forwarded
  one, by hash), then lets world through. Step 8: each player comes back through a loading screen (below). Step 9:
  the source keeps its frozen copy for `ZoneState:SourceHoldSeconds` (10 s, at most 60), then stops the zone with
  `Stop{moved_out}`. hs-control is answered when the source reaches the hold.
- **The commit point (one writer).** The `hs_zone_owner` row alone decides who owns the zone. The target's step 5 is
  `E -> E+1 WHERE epoch = E`. A frozen source (from step 0's pause on) resumes only through its own fence
  (`ZoneOwner::FenceOnResume`; `hs::zone_owner::Fence`: `UPDATE ... SET epoch = E+1 WHERE epoch = E AND host = self`,
  host and uid era kept): its pause's deadline, and any abort after the pause (which ends the pause at once,
  `Pause{1 ms}`, through the same owner check), run the fence. Fence won: the source takes E+1 itself (renewer,
  runner epoch, `zone.owner` claim at E+1) and resumes; the target's take then fails and it aborts. Fence lost (the
  row is at a higher epoch): the source holds and moves its players out, as if `move.committed` had come, whatever
  made it abort. DB unreachable: the source stays frozen and tries again (no time limit: nobody can know who owns the
  zone). On the target, once the take was asked for (stage committing), `move.abort` and the link's loss are ignored:
  the take's result decides (taken: it runs, opening its gate at once if the link is gone; not taken: it aborts).
- **Abort.** Before step 5 any failure (refused format, a digest or fidelity mismatch with `--strict`, a link down, a
  timeout: prepare 120 s, quiesce 10 s, the final not ready in its budget) sends `move.abort`, resumes the source
  (through the fence once it paused) and stops the shadow (`Stop{abandon}`); nothing moved. A source that aborted while
  frozen answers hs-control only once its fence answered (stage `resuming`). After step 5 there is no abort: the
  target owns the zone.
- **Loading-screen fallback (7.6).** At step 6 each player on the source gets `OP_RequestClientZoneChange` to zone 1
  or 2 (a zone the player is not in; type 1). The client asks to zone (`OP_ZoneChange`); the source answers with
  success to the zone it is in (the client sees a loading screen and zones in to the same zone at the same place),
  posts the client's lease in transit to this zone with no token and drops it. World routes the zone-in to the new
  owner, which finds the player held by S5-16 (`HeldPlayers`) and makes it with its record. A client that does not
  answer within 20 s is dropped (it logs in again at the same place); a client that is gone already counts as moved.
  Leases are not moved with `MoveLeases`: each goes through transit (**deviation**).
- **Re-keying by character id.** Players get new entity ids on the target. References to a player that the zone
  carries (an NPC's hate entry, a feign memory, a target) are parked by character id at load (`ParkHate`, `ParkFeign`,
  `ParkTarget` in `zone_state_npc_ai.cpp`); an NPC that holds parked hate does not wander or go home while it waits
  (`mob_ai.cpp`). When the player arrives (`zone_move_z::Arrived`, after S5-16's `PlayerArrived`) its parked entries
  are applied to the new entity, its pet's entries to the new pet, and the messages parked for it (below) are
  delivered. Parked entries and messages expire after `ZoneState:ResumeWaitSeconds` (the wait S5-16 gives a held
  player).
- **Messages during the freeze.** World keeps routing the zone to the source until step 5; the source's paused queue
  (S5-14) holds what comes. A message aimed at a character that the final carried and that has not arrived on the
  target yet (a tell: `ServerOP_ChannelMessage` by `deliverto`; a cross-zone signal by character id or name) is parked
  for that character and delivered on its arrival; others are played in order. The same parking applies to the
  messages the target's gate held and, after `end_forward`, to world's direct messages while a carried character has
  not arrived (until its arrival, or the resume wait plus the 20 s decoy wait): a tell sent between the commit and the
  player's arrival is not lost either. So a tell and a signal sent in the freeze or the loading screen arrive once.
  The gate lets `ServerOP_ZoneIncClient` and `ServerOP_DropClient` through at once: a moved player's zone-in
  authorisation is the new routing's own, and a held one would make the zone-in close for want of it.
- **Recently freed ids** (`ZoneState:IdCooldownSeconds`, 10). `EntityList`'s free ids are a `FreeIdQueue`: a freed id
  is kept out of use for the cooldown (from its free time), so a message for the old entity does not reach a new one.
  A move's state (`TakeFull(..., for_move)`) carries the recently freed ids with their age (`ids.recent_freed`, tag 10
  of section 1 at 1.1, tags.lock appended), the ids of the players leaving included; the target cools them for the
  rest of their cooldown. Other takes (`#zonestate save`, `digest`, `verify`, a load's compare) leave the list out: its
  ages follow the clock, and two takes of an unchanged zone must be equal. The ids a load frees itself (entities it
  removes and makes again) are forgotten from the list (`FreeIdQueue::ForgetSince`).
- **Timings.** Each side logs `HS_MOVE_TIMINGS side=source|target mode=M <step>=<ms> ...` at its end; the source's
  are in the answer (connect, prepare, shadow_boot, first_take, first_apply, quiesce, take_final, apply_final, commit,
  owner_ack, target_running, forward, players_out, hold, freeze_to_commit, freeze_ms, total).
- **GM commands.** `#zonestate move` (the move module's state: the role, parked references, held messages);
  `#zonestate qtimer <name> <seconds> [pause]` (`AllowFaultCommands`: a quest timer on the targeted NPC, paused
  if asked; the live test's disabled timer).
- **Rules.** `ZoneState:MoveFreezeBudgetMS` 750, `ZoneState:ShadowsPerHost` 2, `ZoneState:SourceHoldSeconds` 10,
  `ZoneState:IdCooldownSeconds` 10.
- **Deviations.** (1) No new zone mode: the move-out (decoys, forwarding, the hold) is tracked in the move module, the
  zone is Held as S5-14 has it. (2) The final is a full, not a delta (deltas come with S5-19's continuous copies), so
  the freeze grows with the zone's size; the shadow mode's first full only checks the target early and warms it. (3)
  The digest check is 5.3's blob integrity plus the fidelity report on the player-free sections; a difference in the
  report aborts only with `--strict` (otherwise reported). (4) `MoveLeases` is not used; leases go through transit at
  each decoy zone change. (5) The shadow drops world's messages (world routes it nothing; it answers only HsCluster).
  (6) The target's gate drops a held world message equal (by hash) to a forwarded one: two identical messages in that
  window collapse into one. (7) A player's own record comes from the step-0 save in the player DB (S5-16's zone-in
  rules, `apply_player` off); what changed for a player during the freeze is the freeze's own (nothing, it is paused).
  (8) Buff casters are not re-keyed (a buff from a moved player keeps its old caster id, as across a zone). (9) After
  `end_forward` the source drops world's messages (world routes to the target). (10) World does not hold zone-ins
  during step 0: the source retries a busy quiesce up to 10 s; step 0 and the pause share one tick boundary, and a
  client still zoning in when the source holds is dropped with its lease in transit. A zone-in that world authorised
  for the source between step 0 and the target's claim is forwarded to the target, but the client connects to the
  frozen source and is dropped when it stops (it logs in again). (11) hs-control answers when the source holds, not
  when it stopped.
- **Tests.** `ZoneMoveTest` (`tests/zone_move_test.h`, 31 tests): frames and forwards, the JSON of request and prepare,
  `PlanFromHosts` (refusals, local address), the source machine (shadow and bytes modes, refused, the budget, the
  target's abort, the link, a busy quiesce, a lost committed with the deadline hold, the hold waiting for players)
  and the target machine (shadow and bytes, the faults, the commit margin, a failed commit, the link, forward order
  and its timeout, abort and link loss while committing decided by the take), the source's fenced resume (an abort
  while frozen waits for the fence; a lost fence commits; a resume not handed over is retried),
  parked references (park, take by character and uid, expiry, held NPCs), message aims (tells, signals by id and
  name), the cooldown and `PickFreeId`, `FreeIdQueue` with a fake clock, `ids.recent_freed` through the state builder
  and back, the fidelity diff, and `TakeExact` on a scripted connection (taken with a conditional update, refused when the row is at another
  epoch, a take racing in between not retried), `Fence` against `TakeExact` on one simulated row (whichever writes
  first wins, the other fails), and `FreeIdQueue::ForgetSince`.
- **Live** (written, not run): `utils/zone_state/smoke/s5_17_move.sh` with `s5_17_a.quest`, `s5_17_player.lua`,
  `s5_17_script.sql`, `s5_17_script_off.sql`. One GM account (playprobe) in ZONE (default qeynos2) on SRC
  (zonehost-1) with its pet and an invulnerable quest NPC fighting both, and a paused quest timer on the NPC; then (a)
  `cluster move ZONE DST --fault refuse_format`: aborted, the GM still on the source's zone server, the NPC engaged;
  (b) `cluster move ZONE DST --inject` (a tell and signal 5170 to every player during the freeze): moved, zone sections
  equal, the GM back at the same loc after a loading screen, the NPC engaged with the GM and the pet in its hate, the
  timer still paused, the tell and the signal each seen exactly once, `#zonestate owner` says this zone server is the
  owner; (c) `cluster move ZONE SRC --mode bytes`: moved back, the NPC engaged; the timings of both modes printed.
  Needs `ZoneState:AllowFaultCommands` true. **Not run (need more than one account):** three clients fighting the
  NPC, a tell from a second player, a group or raid across a move, a trade open across a move, many players' decoys.

### 16.19 S5-19 as built (continuous copies)

Each zone with a backup sends that backup its state: a full, then a delta every `ZoneState:DeltaIntervalMS`. The
backup holds the state as a record map and writes kept fulls to its disk. The code:
- `common/zone_state/delta.{h,cpp}`: the bytes only. This file holds `DeltaProducer`, `CopyReceiver`, `KeepAges` and
  `FullsToDelete`.
- `common/hs_zone_copy.{h,cpp}`: who sends to whom, and the messages.
- `zone/zone_copy.{h,cpp}`: the zone thread's side (`hs::zone_copy_z`).
- `zone/zone_copy_host.{h,cpp}`: the host thread's side (`hs::zonehost::CopyHost`).
- `hs-control/cluster.cpp`: `Cluster::Backups`.

- **Who backs up whom.** hs-control computes one assignment per zone from the `hs_zone_placement` rows (their `backup`,
  H5-7) and its host list, in `hs::zone_copy::Assignments`:
  - A zone gets an assignment only when it runs on exactly one connected host. A zone that runs on two hosts is in a
    move and gets none until the move settles.
  - The assignment names the row's backup when that backup is another connected host with an address and a resume
    port. Otherwise the assignment says "none".
  - The backup's address is its `local_address`, else its `address`. Two hosts on one hs-node use 127.0.0.1, as a
    move does.

  hs-control sends **`zone.backup`** `{zone, zone_id, instance_id, backup, address, state_port}` to the primary host
  on its ZoneHost link. It sends one when the assignment changes, and every `kReassertS` (60 s) in any case. That way
  a host that restarted gets its streams back. A `host.hello` or a lost host makes hs-control send that host's
  assignments again. A failed send is only logged; the next reassertion retries it.
- **Wire.** The copies use S5-17's state link (0x47C9) with two new frame kinds:
  - 4: copy control (JSON).
  - 5: copy state (an HSZS or HSZD blob).

  The frame's id is the stream id. The primary opens one connection per backup host and sends these messages:
  - `copy.open {zone, zone_id, instance_id, epoch, host}`, then a full.
  - The deltas.
  - `copy.heartbeat {streams: [{stream, seq, digest, count}]}`: one every 100 ms for each connection, carrying the
    last state sent on each stream.
  - `copy.close {reason, final}`. `final` (the zone stopped, or its backup changed): the backup writes its last full
    and drops the map. Without it the map is kept (below).

  The backup answers with `copy.resync {reason}`. A lost link closes every stream on it. The primary opens the streams
  again, each starting with a full, after a 2 s retry. The control bodies are read type-checked (`JsonStr`,
  `JsonU64`), and the host thread drops any frame whose handling throws, so a peer of another build cannot end the
  host. Frames of kinds 1-3 still go to the move code; frames of kinds
  4-5 go to `CopyHost`.
- **The writer** runs on the zone thread, in `zone_copy_z::Tick`. The tick runs after `zone_move_z::RunningTick`, at
  most once per `DeltaIntervalMS`. Each tick does the following:
  - **Fingerprint (8.2 step 1).** The fingerprint is FNV-1a over these fields:
    - the entity's generation, HP and max HP, mana and endurance;
    - x, y and z to half a unit, and heading;
    - the buff count and the first buff;
    - the hate count, the top hater's uid and the target's uid;
    - the spell being cast, moving, the appearance, IsPet and the owner's id;
    - the running-timer count (the carried AI timers that are enabled) and the flags the AI record carries (combat
      event, mezzed, stunned, silenced, amnesiad, fleeing, flee mode, distracted from grid, pause complete, primary
      and assist aggro, engaged, invulnerable).

    The fingerprint is taken only for carried NPCs. When an NPC's fingerprint is unchanged and its refresh is not
    due, the NPC is not serialized at all, and its records in sections 5-8 and 12 stay as last sent.
    `ZoneAccess::Gather` and `GatherNpcCombat` skip such an NPC (`CopyQuietNpc`). `GatherNpcCombat` still gathers
    the retired spell records a quiet NPC's buffs read (`RetiredOf`), since section 2 is one record written from
    every buff gathered and the kept buffs record still names them.
  - **Serialize and hash (steps 2-4).** Everything else is gathered by the same code as `TakeFull` and diffed by hash
    against the hashes last sent. Since S5-19b the zone thread only captures the record structs (`zs::CaptureForCopy`);
    the encoding and the diff run on the stream's worker (16.19b).
  - **Rolling refresh.** There are N = `RefreshSeconds` / `DeltaIntervalMS` slots. A uid's slot is a splitmix hash of
    the uid, mod N. A record is due when its slot equals the frame number mod N. Section s's uid set is due when
    s mod N equals the frame number mod N.
  - **Removals.** A record that was sent before and is neither in the frame nor kept quiet is removed (op 2). Each
    uid set (op 3) lists the uids the writer holds. In the mob sections (5-8), a uid that was kept only because it was
    quiet is first dropped from the set if it is no longer alive (all mobs' uids). This heals a missed removal on
    both sides.
  - **Digest and empty frames.** Every delta carries the digest and count of the whole state. The writer keeps them as
    a running sum of the records' hashes. An empty frame sends nothing; the heartbeat covers it.
  - **A section that goes away** (not touched, no record, nothing quiet; for example the last quest timer ends) goes
    as one empty section flagged `kSectionGone` (new in `format.h`). `RecordMap` drops the section with its records,
    so the map's full has no such section, as a fresh full would not. A gone section in a full, or one with records,
    is malformed.
  - **Timing.** The zone thread's time for each frame, delta and full is measured.
- **"Ran" flags.**
  - Lua: `LuaParser::NoteRan(package)` runs at the top of the 8 `_Event*` dispatchers, before every
    `lua_mod` hook call, and after a script's main chunk ran in `LoadScript` (a late load from `HasQuestSub`).
    `ReloadQuests` marks everything as ran, and so does quest data loaded or swapped into the packages' tables
    (`ZoneQuests::Changes`). The copy keeps a cache of each script's capture. It captures a script again only when
    the script ran, its checksum changed, or its refresh is due (the script's uid, `LuaScriptUids`). The refresh
    reaches every loaded script, also one the cache does not hold, so any change outside the noted entries reaches
    the backup within `RefreshSeconds`. Encounters are gathered only when some are loaded.
  - Quest timers and signals (section 18): skipped as a whole section unless `QuestManager::GetStateGeneration` moved
    or a record is due.
  - Add-ons (section 20): skipped as a whole section unless the zone thread's add-on handler calls
    (`AddonSandbox::ThreadCalls`) moved or a record is due.
- **Timers without time left.** The frame is encoded a second time inside `TimersWithoutTimeLeft`, which makes
  `EncodeTimer` leave out a running timer's remaining time. A record whose exact bytes changed but whose normalized
  bytes did not is counted as `timers_only` and is not sent until its refresh. So timers ticking down do not fill
  every delta, and their time left is never more than `RefreshSeconds` old on the backup.
- **Compression.** The zone thread passes the raw blob to the host thread through a queue. The host thread compresses
  it at zlib level 1 (`CompressBlob`, new in `format.h`) and sends it.
- **The backup** keeps one `CopyReceiver` per stream:
  - A full replaces the map.
  - A delta is applied only on the map's seq. Its digest and count are then checked against the delta's.
  - A heartbeat asks for a full when its seq is past the map's (a delta was lost), or when its seq equals the map's
    but the digest or count differs.
  - Only one full is asked for at a time. It is asked again after 2 s, and the deltas in between are refused.
  - When no frame arrives for `LinkTimeoutMS`, the stream is logged as stale and the host sends hs-control
    `copy.stale` (below); that is not a takeover.
  - A map that failed a check is never written out. `ToFull` of a map that is not good is empty.
  - **A stream that ends without `final`** (its link drops, as when the primary's process dies, or a close without
    it) keeps its last good map in memory (`CopyHost::LastCopy`, for 9.4's load in S5-20), keyed by zone and
    instance, and writes it as a kept full at once. A new stream for the zone takes over its kept files, and the kept
    map is dropped once the new stream's map is good. A kept map that is not good never replaces a good one.
- **Alerts (9.3).** The host sends hs-control `copy.stale {zone, instance_id, side, primary, backup, reason}` on its
  ZoneHost link, and `copy.fresh` when it ends:
  - the primary, when a zone runs on it and its stream has not been open for `LinkTimeoutMS`;
  - the backup, when a stream goes stale or ends without `final`.

  hs-control's `HostLinks` logs `copy.stale` as a warning (the alert, as for `zone.stuck`) and publishes both as
  events.
- **A zone that stops** closes its stream with `final` and keeps its assignment: when it runs on the host again (a
  restart, a boot retry) its stream opens again at once, with a full, without waiting for hs-control's reassertion.
- **Kept fulls.** Every `FullEverySeconds`, the backup writes its map as `<state dir>/<zone>-<instance>/<seq>.hszs`
  (a temporary file, then a rename). The state dir is `$HS_NODE_STATE`, else `state`. The backup keeps:
  - the newest file;
  - for each of the `KeepFulls` ages (30 s, 2 min, 5 min, 10 min, 30 min, then doubling), one file in that age's
    band. Keep the oldest in each band and the youngest past the last age. When the first band is empty, use
    its slot for the oldest positive-age copy under 30 seconds so short write intervals can populate the band.

  Every other file is deleted, so there are at most `KeepFulls` + 1 files. The files already on disk are read at the
  first write (`PeekHeader`).
- **Metrics.**
  - `#zonestate copy [reset]` shows the stream, the seq, the records and the digest, plus:
    - the frames, deltas, fulls, resyncs and empty frames;
    - the raw and sent bytes and their rates per second;
    - the zone-thread time per delta (average, maximum and last);
    - the records changed, refreshed and removed, the uid sets, the quiet NPCs, `timers_only` and the unchanged
      records.
  - `#zonestate copy drop|corrupt|full` (needs `ZoneState:AllowFaultCommands`):
    - `drop` loses the next delta;
    - `corrupt` sends it with a wrong header digest;
    - `full` forces a full.
  - Each host logs `HS_COPY side=primary ...` and `HS_COPY side=backup ...` every 10 s. The backup's line includes
    `digest_ok`, `digest_bad`, `base_refused`, `resyncs_asked`, `heartbeat_bad`, `stale_periods`, `good`, `map_seq`,
    `records`, `bytes_per_s` and `files_*`.
  - The host metrics carry `copies: {out, in, kept}`; `HS_COPY side=kept ...` lines show the kept maps.
- **Unit test** `zone_state_delta_test` has 16 cases:
  - **Random round trip.** 400 frames of random upserts, removals, new records and changes, with every seventh delta
    compressed. After each frame, the backup's map written as a full equals byte for byte a fresh full of the model
    state.
  - **Quiet round trip.** The same, with unchanged NPC records kept quiet.
  - The rolling refresh: every record and every uid set is sent exactly once per period.
  - **A missed removal** (the entity is kept quiet but is gone): both sides drop it at the section's uid set, with
    equal digests and no remove record.
  - **A dropped delta:** the heartbeat sees it, and the next delta is refused by `base_seq` with one ask. The deltas
    in between wait. The ask is repeated after 2 s, and the resync full (flag resync) puts the map right.
  - **A corrupted map:** a delta whose record bytes were changed under a good CRC is caught by the digest. The map is
    not trusted (`ToFull` empty) until a full arrives. A heartbeat with another digest also asks for a full, and so
    does a full whose own digest is wrong.
  - Sections that go away (one with records, one touched and empty) are said in a delta and the map drops them (its
    full equals the fresh full); they come back in a delta; a quiet section is kept; a gone section in a full is
    malformed; a new empty section arrives in a delta.
  - `timers_only`.
  - `Skip`, `UidSetDue` and `RefreshSlot`.
  - Stale periods.
  - The kept fulls over two hours at one every 30 s: never more than 6, and always one at least 2 min old after the
    first 150 s.
  - `Assignments` and the `zone.backup` JSON.
  - Frame kinds 4-5.
  - `CompressBlob`.
  - `EncodeTimer` normalization.
  - The link's JSON read type-checked: arrays, numbers, strings and negative or fractional numbers where a field is
    expected read as empty, never an exception.

  The retired records of a quiet NPC and the kept map after a lost link are zone and host code with no unit harness;
  the live test covers the second (step 4 below).

  `placement_test`'s isolate case now sets aside the `zone.backup` calls that the tick sends.
- **Live** (written, not run). The script is `utils/zone_state/smoke/s5_19_copy.sh`, with `s5_19_a.quest`,
  `s5_19_player.lua`, `s5_19_script.sql` and `s5_19_script_off.sql`. One GM account (playprobe) plays in ZONE
  (default qeynos2), on a zone host whose placement row names a backup. The load is the GM (invulnerable), its pet,
  and LOAD (40) invulnerable quest NPCs: half roam (a new point every 2 s), half fight the GM, and the pet fights
  one.
  1. With `#rules set ZoneState:RefreshSeconds 5` (this zone host only), then 1, for WAIT s each, the script reports
     the bytes per second (sent and raw) and the zone-thread time per delta (pass at an average of 2 ms or less). It
     checks that the backup's `HS_COPY` line shows no digest failure, no bad heartbeat, and a good map.
  2. `drop`, `corrupt` and `full`: the backup's `base_refused` or `heartbeat_bad` moves, `digest_bad` moves, at least
     2 resyncs are asked, at least 3 fulls arrive, and the map is good again.
  3. The backup's state dir holds between 1 and `KeepFulls` + 1 kept fulls.
  4. (By hand) kill the primary's zone host process: the backup logs the stream retired with its map kept
     (`HS_COPY side=kept ... good=1`), and hs-control logs `copy.stale`.

  **Not run, because they need more than one account:** the design's 300-bot load, and the Tracy capture. The
  numbers this test prints are for one GM's load only.
- **Deviations from sections 8 and 14:**
  1. Removals come from diffing against what was last sent, not from a hook in `EntityList`'s remove paths. A
     record that is neither in the frame nor quiet goes, and the uid sets heal the quiet ones. There is no code in
     the remove paths.
  2. The fingerprint covers carried NPCs only. Players, pets as players' records, corpses, doors and the other
     sections are serialized every frame and diffed by hash, with the normalized hash keeping timers' time left out.
     8.2's generation still feeds the NPC fingerprint.
  3. The "ran" flags work per package, with a cache and the refresh. Quest timers and add-ons are skipped as whole
     sections.
  4. Compression happens on the host thread, not the job pool. A full requested by the backup is captured on the
     zone thread at the next frame, like a delta, and encoded on the stream's worker (S5-19b).
  5. An empty frame sends nothing; the 100 ms heartbeat carries the seq, digest and count, so a lost delta or a
     different digest is also seen there.
  6. A section that goes away is said with the new `kSectionGone` flag; the format's sections had no way to say it.
  7. At most `KeepFulls` + 1 kept fulls exist: the newest plus one per age band. The files are named `<seq>.hszs`,
     and a restarted zone's seq can overwrite an older file of the same name.
  8. `zone.backup` is a new hs-control-to-host op, not in step5-plan.md 1.3's first tables (added there). It is
     reasserted every 60 s.
  9. The live "corrupted map" case is approximated by a delta with a wrong header digest (`#zonestate copy
     corrupt`). The unit test also covers changed record bytes.
  10. The rules are read live, so `#rules set` changes them for the zone host it runs in, and they are clamped (14).
  11. The fingerprint's "flags" are the AI record's flags plus engaged and invulnerable; the running-timer count is
      over the carried AI timers (`AiTimerCarried`). A timer's period changed in place, or a flag outside that list,
      still waits for the refresh (8.3's fourth row).
  12. 9.3's "zone without backup" alert is `copy.stale` from either side, logged by hs-control as a warning; there
      is no separate alert store. Kept maps (`m_kept`) have no expiry: one per zone at most, dropped by a good new
      stream or a `final` close.

### 16.19b S5-19b as built (the frame off the zone thread)

Owner's answer of 2026-12-17: 8.2's step 2, because S5-19's zone-thread time per delta was 3.4-4.3 ms (wave 15).

- **Split.** The zone thread keeps what reads live objects:
  - the fingerprints and the producer's `Skip` (step 1), and the quiet and live sets;
  - the "ran" checks;
  - the header (`CurrentHeader`);
  - `zs::CaptureForCopy`: `TakeFull`'s `Gather*` functions into plain record structs (`CopySnapshot`).

  Everything after that runs on the stream's worker, in `zs::RunCopyJob` (`common/zone_state/copy_job.{h,cpp}`):
  - `EncodeCopy`: the records, encoded twice (exact, and with `TimersWithoutTimeLeft`, which is thread-local);
  - the producer's `Full` or `Next` (hash, diff, uid sets, digest);
  - the test faults;
  - the hand-off to the host thread, which compresses and sends.

  The snapshot is freed on the worker too.
- **One thread at a time.** `CopyPipeline` owns the stream's `DeltaProducer` and runs at most one job.
  - The zone thread uses the producer only between jobs (`Reset`, `Skip`, `RefreshDue`, `AnyDue`, `SetConfig`). The
    pipeline's mutex hands the producer over.
  - A frame due while the last job still runs waits for the next tick, and is counted in `waits`.
  - A finished job's outcome is collected at the next tick: a failed full or delta, or `NeedFull`, makes the next
    frame a full, and a fault that was used is cleared.
  - `Stop` (and a new `Start`) waits for a job in flight. Its blob is still handed to the host, which drops it for a
    closed stream.
- **Worker.** Each stream has one `std::thread` (`hs_offthread.txt`). It marks itself a log worker and a job thread,
  and it does not log: the zone thread logs the outcomes it collects.
- **Fingerprint.** FNV-1a is now folded field by field, with no string buffer. It gives the same hash.
- **Capture cost.** Empty buff slots skip spell lookups. Lua builds the global and module reference map
  on first use and sorts only possible reference names. It indexes live entities on the first entity reference
  in a capture. Restore still indexes them before running any scripts.
- **Metrics.** `#zonestate copy`'s `delta_us` and `frame_us` are still the zone thread's time: the fingerprints and
  the capture. A fourth line, `copy: worker encode_us avg max last waits`, gives the worker's time per frame.
- **Unit tests** in `zone_state_delta_test` (19 cases now):
  - `OffThreadModelTest`: 320 frames of the random model through an inline pipeline and a threaded one. The test
    covers quiet NPCs, timers only, a dropped and a corrupted delta, two resyncs, a failed frame and its full, and a
    rule change. The two pipelines' blobs and stats are equal byte for byte. On a backup, the worker's blobs end on
    the model's fresh full.
  - `OffThreadSnapshotTest`: real record structs (spawn points whose timers tick down, one that comes and goes, the
    quest section skipped every other frame). `EncodeCopy` equals the on-thread `Add*` order. The inline and
    threaded pipelines' blobs are equal, and `timers_only` is equal on the worker.
  - `PipelineTest`: one job at a time. A result is collected once, and a job in flight when the pipeline ends is
    still made and sent.

  The unit tests pass under TSan (`utils/scripts/hs_tsan_tests.sh`).
- **Live on 2026-12-17.** `s5_19_copy.sh` on qeytoqrg with one GM, a pet and 40 additional NPCs
  (`WAIT=35`, `FILES_WAIT=25`, local fault commands enabled for the test). Both averages passed the 2 ms
  zone-thread budget. Individual deltas exceeded it. The worker reported zero waits at both settings.
  All 13 checks passed. The backup matched the digests at both settings, rejected the dropped delta
  by base sequence and detected the corrupted digest. Two resyncs and a forced full restored a good map.
  Five full snapshots remained on disk. The 300-bot load and Tracy trace remain open.

  | Refresh | Deltas | Zone avg | Zone max | Worker avg | Sent bytes/s |
  |---|---:|---:|---:|---:|---:|
  | 5 s | 178 | 1.305 ms | 2.564 ms | 1.026 ms | 31,107 |
  | 1 s | 179 | 1.892 ms | 3.379 ms | 1.184 ms | 52,043 |

- **Deviations.**
  - The worker is one thread per stream, not a shared job pool. There is no zone-host job pool, and EQEmu's
    `TaskScheduler` drops queued work at `Stop`. A dedicated thread keeps the frames in order with no queue between
    streams. It is idle between frames.
  - If the capture alone is still over 2 ms in a busy zone, the next step is to capture less per frame. One example
    is the spawn points and doors, which are gathered whole every frame. That is not done here.

### 16.20 S5-20 crash takeover

On the host event loop, hs-control remembers each primary's zones and assigned backups. A lost link starts
a candidate. A confirmed process exit permits an immediate take. Otherwise the owner lease must expire, including
after an owner abandons its zone. A returning live owner cancels a pending decision. A state link failure alone
does not start a takeover.

The backup checks the sending host, zone, instance and owner epoch before loading a live or retained map. The
stream close for an abandoned zone preserves this map. The backup boots a frozen zone, takes the exact epoch
conditionally, transfers held character leases when enabled, loads the snapshot with a new UID era and replays
committed effects. A failed lease transfer or unreadable effects journal aborts recovery. The resumed zone reports
ownership to world and raises `zone.resumed`. Its next backup receives the saved full snapshots.

`hsctl --json cluster` exposes pending and recent decisions under `takeovers`. The zone log records the detection,
boot, epoch take and load times under `HS_TAKEOVER`. On a test stack with one player and one zone on the primary,
`utils/zone_state/smoke/s5_20_takeover.sh ZONE PID` waits for a fresh backup report before killing the specified
test process. It checks the server recovery time and player count. Client reconnection belongs to C5-6.

On 2026-12-17, killing the Qeynos2 host with one GM connected recovered its zone on the other host in 2,813 ms
(2,404 ms to decide, 408 ms to boot and load). The epoch advanced from 256 to 257, the snapshot held one player
and the next backup received two full snapshots. The automated rerun on 4696d6d9a recovered Qeynos2
in 327 ms with one player record and advanced the epoch from 260 to 261. LeaseMode was off.
The probe timed out during camp, so this run confirms server recovery only.
A crash during a Qeynos canary with a live backup took 1 ms to decide and 412 ms to recover. A separate crash immediately after the move had no
ready backup and left Qeynos down until booted again. Rollback now waits for recovery on R (hot-patch-ops.md 7.2.2).

Additional checks on the same test stack, with one GM in qeytoqrg and LeaseMode and UnitMode off:

- `s5_20_ground.sh` recovered in 290 ms. One persisted drop remained in the database and one object
  was on the ground after a fresh login. Pickup put exactly one item in inventory, removed the object
  and deleted its database row. The test removed the item and restored the rule. The primary and backup
  must both have `ZoneState:PersistGroundItems` on. A local override on only the primary left the
  row in the database while the recovering zone loaded no object.
- `s5_20_grant.sh` set the local copy interval to 1 s and killed the primary after a player quest
  timer summoned one item. The backup recovered in 299 ms at sequence 7444. The grant was committed
  at 7446, and the load armed one reward credit. The GM logged in again with exactly one item.
  The credit expired unused after 5 s while the character was away. This checks persistence and credit
  creation. It does not exercise a repeated grant consuming a credit or measure the exact delay from
  commit to the kill.
- `s5_20_link.quest` checked that `#zonestate copy disconnect` was refused with fault commands off.
  When enabled, the command closes the shared outgoing copy connection to that backup. The state link
  reopened after 2 s. The same host still owned epoch 83, hs-control recorded no takeover, and the
  backup received a new full and 73 matching deltas after 16 s. This exercises transport disconnect
  and recovery. A silent packet drop can have different timeout behavior.

[Waves 17 and 18](../../utils/cluster/README.md) subsequently exercised combat and corpse loot recovery.
The combined owner DB partition and promotion test and the bazaar move followed by host loss remain open.

### 16.21 S5-21 crash-loop protection

The first part on `phase2/s5-s5-21` adds custom migration 39 for `hs_zone_incidents` in the logs database.
On a zone-attributed exit hs-control matches the node, process, PID, zone name and instance to the host's
last report before queuing the incident write. A job must carry a zone key. A shared network thread, a DB
stall, an intentional stop or a stale PID cannot charge a zone. A SIGKILL without a crash record uses the
stuck tick-page slot. The process log still receives the exit when attribution fails.

`hs::crash_ladder::Decide` evaluates a supplied incident history and validated kept fulls. The caller must
include the current failure exactly once. It filters by zone and instance, counts failures within the window,
excludes used and failed snapshots and measures the rollback age from the first failure. The six cases in
`tests/crash_ladder_test.h` cover attribution, the watchdog, the window, rollback selection, a failed load
and SQL routing.

Control restores incident history from the logs database and sends the zone's history with a prepare
request to its backup. The backup chooses the load, quarantines suspect state and stages the validated
copy for a single-zone process **on that node**. The two processes share the node's private state directory.
After a successful load the former backup redirects returning clients to the isolated endpoint. Other
zones on the failed host follow ordinary takeover. Control publishes the outcome on the cluster topic and
records it for `hsctl cluster incidents`. `hsctl zone pin`, `unpin` and `clear` operate on placement.
The fourth failure reserves the unavailable placement `crash-limit-down` until an operator clears it.
World sends reconnecting players to bind if their bind zone is available.

The test run and remaining verification limits are recorded in [the cluster harness notes](../../utils/cluster/README.md).

## 17. Questions for the owner

1. **Quest scripts' file-level state.** About 397 of 7,966 quest files keep state in file-level variables, raid
   encounters among them. Carry it across moves by capturing those variables automatically (section 3.9), or reset it
   as `#reloadquests` does today? *Recommended:* capture it automatically, with shared tables supported; a script
   whose state cannot be captured is reset and logged, and the 15 encounter files with inline registrations are
   rewritten. S5-8 reports the measured refusals by cause before this is final. *Measured (16.9):* every PEQ script
   loads and captures; 381 of the 384 stateful scripts carry fully (HateEntry userdata in one, an Expedition kept at
   file level in two others). *Measured (16.11):* no encounter file registers an inline function (2,068 of 2,068
   registrations are named), so none is rewritten.
2. **Trades open during a planned move.** Keep the trade window open with both "accept" clicks cleared, or cancel the
   trade? *Recommended:* keep it open and clear the accepts, so nobody's click is applied to anything they did not
   see after the move. A crash always cancels open trades.
3. **Dropped items survive restarts.** Saving dropped items in the player DB (needed so a crash never loses one) also
   means they stay on the ground across a zone restart until they decay, which stock EQEmu does not do. Accept that?
   *Recommended:* yes.
4. **Cold restarts use the full state too.** Replace EQEmu's `zone_state_spawns` with this format (S5-22), so a
   server restart keeps doors, ground spawns, NPC timers and AI, encounters and quest state as well, with hate lists
   and casts dropped? *Recommended:* yes, as the last slice of step 5.
5. **A hot patch with a loading screen first.** Before the client-resume client changes are approved and built,
   planned moves can send players through a loading screen into the same zone on the new host (section 7.6), with no
   client change: the zone, its NPCs and fights stay as they were; players keep items, position, buffs and exp, but
   lose a cast in progress and open trades, and get a new entity id. It needs world routing by owner (S5-14) and the
   decoy zone change evacuation already uses. Ship that as the first working hot patch? *Recommended:* yes; it is
   far better than restarting zones, and it stays as the path for clients without the resume bit. Seamless moves
   replace it in client-resume.md C5-5 (which took over S5-18).
6. **Rollback across a format change.** If a release changes a section's major version, the older build cannot read
   the newer state. Refuse to roll such a release back by moving zones (an admin could still restart those zones
   fresh), or allow the rollback with those sections loaded fresh? *Recommended:* refuse by default, with an
   explicit `--fresh-sections` override in `hsctl deploy rollback` that names what will be reset.
7. **Fourth crash in the window.** Keep the zone down and send reconnecting players to their bind point, or keep
   trying with fresh loads? *Recommended:* keep it down and alert; a zone that crashes on a fresh load three times has
   a bug a restart will not fix.
8. **Rolling refresh instead of "a full snapshot every few seconds", and its recovery point.** The plan says the
   backup gets a full snapshot every few seconds plus changes every ~200 ms. This design sends changes every 200 ms
   and re-sends every record (and the list of live entities) over 5 s instead, so no tick pays for a whole full. Most
   state is then at most ~200 ms old in the copy, but state the change detector does not watch (8.3, fourth row) can
   be up to 5 s old. Accept, or ask for a shorter refresh (1 s costs about five times the refresh bandwidth, measured
   in S5-19)? *Recommended:* accept the rolling refresh at 5 s, and lower it only if S5-19's numbers show it is
   cheap.
9. **The second rung of the crash ladder.** After a second crash, load (a) an older full copy (at least 2 minutes
   before the first crash) with the database's facts applied on top (NPCs killed since stay dead, their loot as
   recorded, respawn timers from the DB), or (b) the zone fresh but with the same DB facts (dead NPCs stay dead,
   corpses and ground items kept), with no quest or NPC state carried? (a) keeps more of the world as it was but can
   replay a scripted event from an earlier phase, which could give its rewards again; (b) has no duplicate risk but
   resets every fight and encounter. *Recommended:* (a), because a second crash in 30 minutes is rare and (a) keeps
   raids going; reward replays from an older phase are logged so a GM can correct them.
10. **"Never bounce" with two hosts.** With two hosts a second crash can only go back to the first host. Define
    "never bounce" as "the same snapshot is never loaded twice, and no automatic move except a ladder step" rather
    than "never the same host"? *Recommended:* yes; with three or more hosts the ladder also avoids hosts the zone
    crashed on.
11. **Isolate a zone after it crashed.** Load the takeover of a zone that caused its own crash into a separate
    one-zone host process on the backup machine, so a snapshot that crashes again cannot take the backup host's other
    zones down? It costs one more process per such crash, for up to 30 minutes. *Recommended:* yes.
12. **Shadow zones for planned moves.** To keep a planned move's freeze to ~150 ms, the target builds the zone before
    the freeze and keeps it current (a "shadow"), costing the memory of one loaded zone per move in progress (at most
    two per host). Without it the freeze is about 1-1.5 s plus the reconnect. Accept the memory? *Recommended:* yes,
    with the final call after S5-17 measures both.
13. **Bots, mercs and player pets when their owner is not in the zone at a load (S5-5's deviation from 3.3).** S5-5
    updates the bots, mercs and pets that are in the zone and makes none for an owner who is not there, because
    `Bot::Spawn` and `Merc::LoadMercenary` need the owner's `Client`. A planned move's shadow and a crash takeover load
    before the players resume, so nothing would bring them back. Make them when the owner resumes (S5-16: the load
    holds the records; the resume spawns each from the player DB, then applies its record: vitals, buffs, timers,
    hate), or carry them without their owner (a bot with no `Client`, which stock code does not support)?
    **Owner's answer (2026-12-14): as recommended.** *Recommended:* make them at the owner's resume in S5-16, before S5-17 and S5-20; owner's answer 4.12 (link death
    held during a resume "so the group and the merc stay") assumes this.
