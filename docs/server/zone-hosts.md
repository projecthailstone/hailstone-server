# Zone hosts: many zones per process, one thread per zone

Phase two step 5, area H. Status: **building** (wave 1: H5-1 and H5-4d built and merged; wave 2: H5-2 built on
`phase2/s5-h5-2`; waves 3-4: H5-3a, ZX and H5-3b; wave 5: H5-3c built on `phase2/s5-h5-3c`; wave 6: H5-3d; wave 7:
H5-4a built on `phase2/s5-h5-4a`; wave 9: H5-5a; wave 10: H5-5b, H5-5d and H5-9a, merged and live-tested; the rest is design). Slice
prefix **H5-**.

This design covers the zone host process itself: what still stops one process from running many zones, how a host
runs them (one thread per zone), how a zone is started, stopped and paused at a tick boundary, the cap on zones per
host, how world and hs-control place primaries and backups and rebalance, the host resume endpoint, and what the
zone hosts add to hs-node and hs-control when they replace spire-launcher. Section 11 reconciles the numbers and
ownership this design shares with its siblings. It ends with build slices that keep the server working after each
one, and the owner's questions.

It does **not** design the zone state format (save/load), the seamless move and its client changes, continuous
copies and crash takeover, the world leader lock or keepalived, or hs-node's process supervision. Those are sibling
step 5 designs (zone-state.md, client-resume.md, world-ha.md, hot-patch-ops.md). Section 8 lists exactly what this
design hands them.

Every claim about today's code cites the file and line it was read from, in this worktree
(`phase2/step5-zone-hosts`, HEAD `ebd19823a`, which holds all of step 4).

---

## 1. What step 5 asks of zone hosts

From the phase two plan (step 5, "Threading model", "Memory reduction") and the owner's decisions:

| Requirement | Source |
|---|---|
| One process runs many zones, one thread per zone. A zone's tick runs only on its own thread; zones never touch each other's memory; cross-zone traffic goes as messages | plan, step 5 "Zone hosts" |
| Every zone has a primary host and a backup host, on different machines when there are several. Hosts are active/active | plan; owner |
| Backups are saved bytes, not running zones | plan; owner |
| hs-control and world assign primaries and backups and move zones to balance load | plan |
| A capped number of zones per host (for example 10-30), busy zones spread out, because a segfault still takes down every zone on the host | plan |
| Game state has one owner thread and no locks; other threads talk to it through bounded queues; Lua stays on the zone thread | plan, "Threading model" |
| No idle reserve of zone processes (today `minZoneProcesses: 5`) | plan, "Memory reduction" |
| hs-control's control service replaces spire-launcher in this step | plan; management.md "hs-control in step 4 and step 5" |
| No Kubernetes; no Galera; keepalived floating IP for world and login | owner |
| Client changes need the owner's approval and never change behaviour against stock EQEmu servers | owner |

Nothing in this design needs a client change. The client still gets a zone's address and port from world, as today.

---

## 2. Today: one zone per process

| Fact | Where |
|---|---|
| A zone process owns its state through process globals: `entity_list`, `worldserver`, `parse`, `QServ`, `npc_scale_manager`, `title_manager`, `numclients`, `Config`, `frame_time` | `zone/main.cpp:84-97` |
| `zone` is a process-global `Zone*`, set by `Zone::Bootup` and deleted by `Zone::Shutdown` | `zone/zone.cpp:75`, `zone/zone.cpp:945` |
| One event loop runs everything: a 32 ms timer (`process_timer.Start(32, true)`) calls `loop_fn` | `zone/main.cpp:511`, `zone/main.cpp:640-642` |
| In `loop_fn`: open the WebSocket API and the UDP stream manager on `Config->ZonePort`; take identified streams and make `Client`s; process the world link once a second; swap the content registry; run every entity list pass; `zone->Process()`; quest timers every 100 ms; DB pings | `zone/main.cpp:511-638` (stream manager `:538`, registry swap `:596`, entities `:600-621`, pings `:630`) |
| World messages are handled as they arrive (a callback on the servertalk connection), not in the tick: 182 `case ServerOP_` handlers | `zone/worldserver.cpp:143`, `zone/worldserver.cpp:245` |
| Client packets wait in the stream's queue until `Client::Process` runs in the entity pass | `zone/main.cpp:600-611` |
| The event loop is already per thread: `EQ::EventLoop::Get()` returns a `thread_local` instance | `common/event/event_loop.cpp:24-28` |
| A process connects to world as identity `"Zone"`; world makes one `ZoneServer` per connection | `world/main.cpp:327-340` |
| World boots a zone by finding a connected `ZoneServer` with no zone (a sleeping process) and sending it `ServerOP_ZoneBootup`. With none free, the player gets "zone unavailable" | `world/zonelist.cpp:720-765`, `world/client.cpp:1515-1523` |
| A player waiting for a boot is released when any `ZoneServer` reports that zone and instance | `world/clientlist.cpp:1328-1345` |
| A zone tells world its port (`ServerConnectInfo.port`); 0 means "give me one" from world's pool `ZonePortLow..ZonePortHigh` (default 7000-7999) | `world/zoneserver.cpp:659-693`, `world/zonelist.cpp:274-280`, `common/eqemu_config.cpp:197-198` |
| World gives the client the zone's address and port | `world/client.cpp:1627-1658` |
| `ServerConnectInfo.process_id` is `getpid()`; world only reports it (API, Spire) | `zone/worldserver.cpp:205`, `world/zoneserver.cpp:690`, `world/clientlist.cpp:1578` |
| After a dynamic zone's empty timer, `Zone::Shutdown` ends the whole process (`Zone:KillProcessOnDynamicShutdown`, default true) | `zone/zone.cpp:952-955`, `common/ruletypes.h:409` |
| Spire's launcher starts login, UCS, world and at least 5 idle zone processes (`minZoneProcesses: 5`) and is the container's main process | `test-server/runtime/eqemu_config.json` (`web-admin.launcher`), `test-server/docker-compose.yml` (`command:`) |
| The test server publishes UDP 7000-7099 for zones, so at most 100 zones run there at once | `test-server/docker-compose.yml` (`ports:`), `eqemu_config.json` `server.zones.ports` |

**Memory today (measured 2026-12-13 on the test server, `/proc/<pid>/smaps_rollup` of the 8 zone processes in the
`hailstorm-server` container):**

| Zone processes | Private dirty each | Shared clean each |
|---|---|---|
| 2 (idle, no zone booted) | 43.4 MB | 42 MB |
| 3 | 49.2 MB | 42-43 MB |
| 3 | 74.4-79.6 MB | 56-67 MB |
| **All 8** | **465 MB private in total** | |

So an idle zone process costs about 43 MB of private memory before it loads a zone. Each runs 5 threads. These
numbers are the baseline H5-1 records and every later slice compares against.

H5-1 built the script for this, `utils/scripts/hs_mem.sh` (run inside the container; `-a` for every server process,
`-t` for tab-separated kB). A read-only run on 2026-12-13 (5 idle zone processes, nobody on) found most of their pages
**swapped out**: each zone process had 1.2-1.3 MB resident and 43-49 MB in swap, world 7 MB resident and 528 MB in
swap, hs-control 13 MB and 872 MB. So private-dirty alone understates a process on an idle test server: compare
RSS + swap (the script prints both) and measure with players on, or after `swapoff`, when the numbers must be compared
with the table above.

---

## 3. Inventory: what still blocks many zones in one process

### 3.1 How the globals were counted

Measured, not guessed. The objects ninja links into `zone` (163 objects: targets `zone`, `lua_zone`,
`gm_commands_zone`) and into `libcommon` (167 objects) were taken from `build.ninja` of the step 4 build of the same
commit (`ebd19823a`). For each object, `objdump -tC` lists its symbols. Counted: data objects (flag `O`) in writable
sections (`.data*`, `.bss*`, `.tdata`, `.tbss`, but not `.data.rel.ro`, which is read-only after relocation).
Left out: guard variables, vtables, typeinfo, `DW.ref` personality pointers. Names were deduplicated across objects.
A header-defined `static` that is copied into 3 or more objects is counted once as a "header table". The script is
in the scratchpad today and becomes `utils/scripts/hs_globals.py` in H5-1. A grep count of uses (`grep -rhoP
'\bentity_list\.' zone --include=*.cpp --include=*.h`, and so on) gives the use counts.

**As built in H5-1** (`utils/scripts/hs_globals.py`, its allowlist `utils/scripts/hs_globals_allow.txt`), three
corrections to the counts below, measured on the same code: thread-locals have symbol type TLS, which `objdump` prints
without the `O` flag, so the first count missed them (the scanner now counts the 11, all in `common`); 9 header
tables (`bot_*_names`, `ServerEvents::EVENT_TYPE_*`) were counted twice, once as header tables of `zone` and once
as R in `common` (the scanner counts a name once); and luabind's 107 `registered_class<T>::id` objects (3.7) and two
vendored header tables (cereal, httplib) are third-party (X). The scanner's table on this code: Z 106, T 36 (29 + 7
thread-local), D 2, V 15, L 52 (48 + 4 thread-local), H 12, R 104, header tables 50, third-party 153; that is, Z, T,
D, V, L and H as in 3.3 apart from the thread-locals, and R 110 − 9 + 3 = 104: three function-local `const` tables
in `common/quest_data_store.cpp` (`Reader::Array`'s `empty`, `Reader::RuleOf`'s `say_keys`/`trade_keys`) are R, not
third-party (the third-party rule looks at an object's own name, not at its function's parameter types). Since the
wave 1 merge R is 106: D5-1's `hs::release::ThisRelease()::release` and C5-1's `SodiumReady()::ok` are function-local
`const` statics set once.

Limits of the method: it sees storage, not use. A `const`-correct table that the code never writes still counts if
it is not `const`. The class of each object was set by name rules and then read by hand; section 3.3 says where the
rules may be off. Static third-party libraries linked from outside the tree (MariaDB Connector/C, OpenSSL, libuv,
zlib) were **not** scanned; what they need is handled by their own rules (libuv: 3.9; Connector/C: 4.6). Objects in
`zone` and `libcommon` are not the whole story either: a global that the scan classifies correctly can still be read
from the wrong thread (3.9) or rewritten by every zone at once (3.10).

### 3.2 The zone object from step 2: how far it got

Step 2 put the event bus and add-on host in `Zone` (`zone/zone.h:131-133`) and added accessors that still return the
process globals (`zone/zone.h:135-140`): `Entities()` returns `entity_list`, `Quests()` returns `*parse`, `World()`
returns `worldserver`. `Mob::CurrentZone()` returns `*zone` (`zone/mob.h:99`). Converted so far
(docs/server/zone-object.md): bots (115 uses) and mercenaries (55).

Uses today (grep, `zone/*.cpp` and `zone/*.h`, comments included):

| Global | Uses | Files | zone-object.md "at the start" |
|---|---|---|---|
| `zone->` | 1,992 | 139 | 1,944 |
| `entity_list.` | 1,546 | 144 | 1,609 |
| `database.` | 1,358 | 141 | (not counted) |
| `quest_manager.` | 1,136 | 15 | (not counted) |
| `parse->` | 533 | 39 | 554 |
| `worldserver.` | 405 | 85 | 392 |
| `content_db.` | 197 | 61 | (not counted) |
| `CurrentZone()` / `Entities()` / `Quests()` / `World()` | 171 / 57 / 22 / 1 | | converted code |

About 7,200 uses of the per-zone globals remain, against 251 converted. At the step 2 rate, finishing the
conversion before any host runs two zones would be most of step 5. Section 4.1 avoids that.

### 3.3 Globals and statics, by class

Of 369 distinct writable objects in `zone` and `common` (plus 52 header tables), 47 are internals of third-party
code (httplib, websocketpp, std::regex, cereal, rang, cron, fmt). The other 322 are classified below. Thread-local
storage today: none in `zone`; 11 in `common` (the event loop, the reliable stream's compression buffers and receive
buffer, the TCP receive buffer, `Strings::Random` (2), the Perl-regex cache, two quest-data scratch areas, the log system's worker flag).

| Class | What it means | Zone | Common | Total | Examples |
|---|---|---|---|---|---|
| **Z: per zone** | game or cache state that belongs to one zone | 102 | 4 | 106 | `entity_list`, `zone`, `is_zone_loaded`, `worldserver`, `parse`, `quest_manager`, `QServ`, `guild_mgr`, `LuaParser::Instance()::inst`, `lua_encounters`, `RuleManager::Instance()::rules`, `WorldContentService`, `PetitionList`, `MobMovementManager`, `ZoneEventScheduler`, `g_data_bucket_cache`, 21 in `housing.cpp`, `fellowship.cpp`'s campfires and invites, `zone_content_feed.cpp` and `zone_content_registry.cpp` stage and swap, `EntityList::MobProcess()::mob_settle_timer` |
| **T: scratch buffers** | a function-local `static` reused as a temporary (a packet, a string) | 22 | 7 | 29 | `static EQApplicationPacket p` in `Mob::SendHPUpdate`, `Mob::CommonDamage`, `NPC::Death`, `Client::Handle_OP_ClientUpdate`; `itoa`'s buffer; `MakeLowerString`; `Merc::GetRandomName` |
| **D: database connections** | one connection per process | 2 | 0 | 2 | `database`, `content_db` (`zone/zonedb.cpp`) |
| **V: shared data, reloadable** | loaded from the content DB, changed by a reload | 11 | 4 | 15 | `ZoneStore`, `SkillCaps`, `TaskManager` (24 KB object plus its maps), `EvolvingItemsManager`, `title_manager`, `tribute_list`, `npc_scale_manager`, `npcCorpseDecayTimes`, `Horse::horse_types`, `command_subsettings` |
| **L: shared, needs a lock, an atomic or `thread_local`** | process-wide and written while running | 3 | 45 | 48 | `current_time`/`last_time` (`common/timer.cpp:29-30`), `dirty_inst` (`common/inventory_profile.cpp:28`), `next_item_serial_number` and `guids` (`common/item_instance.cpp:30-31`), `RoF2::NextItemInstSerialNumber`, the registry's `g_now` and `g_spell_table`, `ScriptStore::Instance()`, `Feed::Instance()`, saylink cache, profanity list, `PlayerEventLogs`, `EQEmuLogSys`, the send buffer pool (**not** thread-safe today, 3.5) |
| **H: process-wide, stays** | config, paths, crash state, platform | 5 | 7 | 12 | `EQEmuConfig::_config`, `ZoneConfig::_zone_config`, `PathManager`, `process_log`, `crash_in_progress`, `RunLoops`, `DatabaseUpdate` |
| **R: read-only after start** | written once before the zone runs, then only read | 26 | 84 | 110 | `ConnectedOpcodes` (13.5 KB), `RuleManager::s_RuleInfo` (87.6 KB of rule metadata), `commandlist`, `bot_command_list`, `OpcodeNames`, `CRC32Table`, `g_Math`, `LuaEvents`, the content validation tables, `RoF2::struct_strategy` |
| **Header tables** | `static` maps and strings in headers, one copy per object | | | 52 | `class_names`, `deity_names`, `HeroicBonusBucket::*`, `ServerEvents::EVENT_TYPE_*` (zone has 7,535 such copies in all) |

Where the name rules are rough: about 12 objects in Z are really constant tables (`AchievementManager::*::empty`,
`fellowship_kit_domains.cpp`'s table descriptors, `addon_host.cpp`'s tag bytes) and can be shared. Two in R are not
read-only and move to L: `dirty_inst` and `eq_limits.cpp`'s `inventory_dictionary_init` (lazy init flag). `Config`
(`zone/main.cpp:96`) is R except one field: `ZonePort` is per zone (`zone/zone_config.h:24,57`, 15 uses).

### 3.4 Singletons

| Singleton | Today | In a host |
|---|---|---|
| Entity list | `EntityList entity_list` (`zone/main.cpp:84`) | per zone |
| The zone | `Zone* zone` (`zone/zone.cpp:75`), `is_zone_loaded` (`zone/zone.cpp:78`) | per zone |
| Database | `database`, `content_db`, one MariaDB connection each, or one shared with a shared mutex when the content DB is on the same server (`zone/main.cpp:226-249`). `DBcore` locks a recursive mutex on every query (`common/dbcore.cpp:92,297,400`), so sharing is safe but serial | one connection set per zone thread, own connections for host services |
| Objects holding `&database` | 13 wirings in `main()`: rules, `EQEmuLogSys`, `PlayerEventLogs`, `SkillCaps`, `DatabaseUpdate`, `guild_mgr`, `EvolvingItemsManager` (2), profanity, `WorldContentService` (2), `ZoneEventScheduler`, `SayLinkEngine` (`zone/main.cpp:266-415`) | each must point at the connection of the thread that uses it (section 4.6) |
| Quest Lua | `LuaParser::Instance()` is a function-local `static` with one `lua_State* L` (`zone/lua_parser.h:255-256,376`), made by `luaL_newstate` + `luaL_openlibs` (`zone/lua_parser.cpp:1175-1176`) | per zone (Lua states are not thread-safe) |
| Add-on Lua | one sandboxed state per add-on, owned by the zone's `AddonHost` (`zone/addon_sandbox.cpp:69`, `zone/zone.cpp:169`) | already per zone |
| Event bus | `Zone::event_bus_` (`zone/zone.h:131`) | already per zone |
| Quest manager | `quest_manager` (`zone/questmgr.cpp`), 1,136 uses, holds the running-quest stack and quest timers | per zone |
| Timers | `Timer` reads `current_time`, a process global set by `Timer::SetCurrentTime` each tick (`common/timer.cpp:29-30,84`); `EQ::Timer` uses the thread's libuv loop | `current_time` becomes `thread_local`; `EQ::Timer` needs nothing |
| Opcode managers | `ConnectedOpcodes` filled once by `MapOpcodes()` (`zone/main.cpp:337`); `RoF2::Register` creates `opcodes` lazily with no lock (`common/patches/rof2.cpp:53,81-90`); `RoF2::Reload` swaps the table under readers (`:121-133`) | register once at host start; `#reload opcodes` becomes a host-wide stop-the-world or is refused (the translation layer removal deletes this code anyway) |
| Logging | `EQEmuLogSys` singleton with one `process_log` file stream (`common/eqemu_logsys.cpp:46`), reopened by `StartFileLogs` with the zone's name at boot (`zone/zone.cpp:166`) and closed by `CloseFileLogs` in `Zone::Shutdown` (`zone/zone.cpp:950`); console output under a recursive mutex (`:53-56`); a GM-say hook that writes to `entity_list` (`zone/main.cpp:288`); a console hook, one `std::function m_on_log_console_hook` (`common/eqemu_logsys.h:440-445`) called for every log line not from a worker (`common/eqemu_logsys.cpp:436`), which each zone sets to a lambda capturing its WebSocket server by reference (`zone/api_service.cpp:881-891`, `ws_server` at `zone/main.cpp:529`); the API's `set_logging_level` writes the process-wide `log_settings` (`zone/api_service.cpp:906`, `:875`) | one host log, plus one file per zone selected by the calling thread; console and API hooks per zone thread; log levels host-scoped (4.7) |
| Content registry | one per process (`common/content_registry.h:337`), `Now()` reads an atomic `g_now` (`common/content_registry.cpp:73,1281`); the header already says "a thread_local in step 5" (`common/content_registry.h:394`) | shared mappings, a per-thread current pin and `Now()` (section 4.8) |
| Rules | `RuleManager::Instance()` (4.9 KB of values), reloaded per zone by a world message (`zone/zone.cpp:1164`) | per zone at first (same as today); shared later if worth it |
| Player event logs | `PlayerEventLogs` batches under its own mutex (`common/events/player_event_logs.h:145`), but its settings array `m_settings` is read with no lock by `IsEventEnabled` (`common/events/player_event_logs.cpp:167-169`) and rewritten with no lock by `ReloadSettings` (`:1109-1117`); its three `Timer`s read `current_time` (`common/events/player_event_logs.h:140-142`) | one per host with its own logs-DB connection (the plan's logging thread); settings swapped as an immutable snapshot (3.10); the host thread calls `Timer::SetCurrentTime` before processing it |
| Quest bodies | `hs::quests::ScriptStore::Instance()` is a function-local `static` with no mutex (`common/database/script_store.cpp:653-657`), loaded at start (`zone/main.cpp:349`) and again by every `QuestParserCollection::ReloadQuests` (`zone/quest_parser_collection.cpp:86`) | class L, host-shared: one load per reload by the host, published as an immutable snapshot (3.10, 4.8) |

### 3.5 Network layer

- **UDP.** Each zone process opens one `EQStreamManager` on `Config->ZonePort` (`zone/main.cpp:536-558`) on the
  thread's loop. Because `EventLoop::Get()` is per thread, a zone thread can open its own manager on its own port
  with no change to the stream code. The compression buffers are already `thread_local`. **The send buffer pool is
  not safe to share.** It is one process global, `SendBufferPool send_buffer_pool` (`common/net/reliable_stream_connection.cpp:32`).
  `acquire()` and `release()` index `m_pool` and `m_locks` with no lock (`common/net/reliable_stream_pooling.h:59-82`);
  only `grow()` takes `m_grow_mutex` (`:98-123`), and it `reserve`s and appends to `m_pool` (which can reallocate the
  vector under a reader) and then replaces `m_locks` with a new array (`m_locks = std::move(new_locks)`, freeing the
  array other threads are compare-exchanging on). A `release()` that lands between the copy loop and the swap writes
  `false` into the old array and is lost, so that slot stays taken forever. With several zone threads sending UDP
  this is a use-after-free. Fix (H5-2): the pool becomes `thread_local`, one per thread and so one per libuv loop
  (a send request is completed on the loop that issued it, so release always runs on the owning thread). The
  `grow()` swap then has no concurrent reader. TSan test in H5-2.
- **Ports.** The client reaches a zone by address and port given by world. For **normal zone-ins** a port per zone
  stays: the stock zone-in's first packet (`OP_ZoneEntry`) carries the character name but no zone, and a per-host
  port would make the host thread demultiplex every stream before any zone owns it. For **resumes**, client-resume.md
  7.2 needs one endpoint per host, because a backup host has not opened the zone's port before it takes over; its
  hello carries a token naming the zone and instance. Section 4.11 adds that **host resume endpoint**. Each host
  holds a block of ports leased from hs-node (4.9) and tells world the port it chose (`ServerConnectInfo.port`
  non-zero, already supported at `world/zoneserver.cpp:675-678`).
- **WebSocket API.** Opened on TCP `Config->ZonePort` too (`zone/main.cpp:524-530`); same per-thread treatment.
- **World link.** One servertalk client per zone (`zone/worldserver.cpp:143`). Kept per zone: world needs no change
  to see a host's zones, and a zone's world link is part of its state for the move designs. **This departs from the
  owner's threading model**, which puts socket I/O, acknowledgements, resends and compression on a few network
  threads per host and the world connection on a host control thread (plan, "Threading model"). Step 5 keeps all of
  that on each zone thread; the cost is N world connections per host and per-zone UDP sockets. The host resume
  endpoint (4.11) is the first piece of a host network thread. **Owner question 7.**
- **The stream identifier** (`zone/main.cpp:491,560-570`) is per zone; only the patch registration behind it is
  shared (above).

### 3.6 Shared memory and content caches

- Items, spells and AAs come from the step 4 content registry, as files mapped read-only (`common/content_registry.h`
  and docs/server/content-registry.md). Mappings are already shared by the OS page cache across processes; in a
  host they are shared by pointer. The registry already keeps an outgoing version mapped past the swap
  (`kDefaultRetireKeep`, `common/content_registry.h:335`), so a thread that swaps later still reads valid pages.
- `Registry::Prepare` and `SwapPrepared` keep one `m_prepared` and one `m_current` per registry
  (`common/content_registry.h:357-386`). With several zone threads each driven by its own world message, the single
  prepared slot is the blocker: the design in 4.8 gives each thread its own pin over shared mappings.
- Quest bodies: `ScriptStore::Instance()` is one cache per process. quest-data.md risk 11 already plans one immutable
  `name -> {hash, body}` map per content version per host, handed to zone threads as a `shared_ptr`.
- Maps, water maps and nav meshes are loaded per zone (`zone/zone.h:239,245,389`, `Map::LoadMapFile`,
  `WaterMap::LoadWaterMapfile`). Two instances of the same zone in one host could share the read-only map (H5-9).

### 3.7 Lua per zone

Every zone gets its own quest `lua_State` and its own add-on states, as today. Nothing in Lua 5.5 core is
process-global (the Lua objects in `libs/lua` have no writable globals besides `ldump.c`'s constant padding).
luabind's process-wide parts are its class id allocator (`libs/luabind/src/inheritance.cpp:243-256`, a `static`
map, written during static initialization by `registered_class<T>::id`) and two handler pointers, all set before
`main`. Each state's cast graph lives in that state. So Lua needs no lock; it needs one `LuaParser` per zone thread.

**One real hazard:** quest states load every standard library (`luaL_openlibs`, `zone/lua_parser.cpp:1176`); the
`SANITIZE_LUA_LIBS` block that would remove `os.exit` and friends (`zone/lua_parser.cpp:1189` onward) is not enabled
by any CMake file (grep finds the macro only there). In a host, one quest calling `os.exit()` ends every zone on
it, `os.setlocale` changes number formatting for every zone, and `io.popen` runs a shell in the host. None of the
7,966 `.lua` files in the test server's `quests/` and `lua_modules/` calls `os.exit`, `os.execute`, `io.popen` or
`os.setlocale` (grep); `general_ext.lua:234` overrides `os.getenv`. Removing those four costs nothing that exists.
`package.loadlib` goes with them (H5-4d): it dlopens any shared library and calls any exported function, so
`package.loadlib('libc.so.6','exit')()` would end the host without `os.exit`; nothing uses it. This guards against
mistakes, not against a hostile script: quest Lua stays trusted content until the full quest sandbox (section 13,
question 5). `io`, `debug` and C modules that `require` finds on `package.cpath` (lua_modules) still remain.

### 3.8 Process-wide hazards that a single zone never noticed

| Hazard | Measured | Fix |
|---|---|---|
| Non-reentrant libc | `localtime(` 7, `gmtime(` 3, `strtok(` 6 call sites in zone and common (grep) | `_r` versions (H5-2) |
| `std::exit` | `zone/main.cpp:305` (pending DB updates), `zone/sidecar_api/sidecar_api.cpp:36`, test CLI only otherwise | host-level checks only; a zone thread reports failure instead |
| `EQ::EventLoop::Get().Shutdown()` in `Zone::Shutdown` | `zone/zone.cpp:952-955` | ends the zone thread's loop, not the process |
| Leaks hidden by process exit | today every dynamic zone ends with `exit` (`KillProcessOnDynamicShutdown`) | in a host a zone's leaks add up; H5-5a boots and stops one zone 50 times and checks growth; H5-9a found and fixed two stock per-boot leaks with an ASan host (the map's raycast mesh, about 1 MB per freporte boot; LDoN trap templates). **Still open: the cycle test under LSan in CI**, which the design asks for; today the leak check is the manual `ASAN=1` mode of `h5_9a_mem.sh` (H5-9a deviation, for the owner to accept or schedule) |
| glibc malloc arenas | one arena per thread up to 8 × cores; freed memory stays in the arena | measured in H5-5a and H5-9a: once the leaks were fixed, 50 stops and starts grow RSS 2-3 MB with glibc as it is, so H5-9a keeps glibc (no `MALLOC_ARENA_MAX`, no mimalloc) |
| A crash kills every zone on the host | inherent | the cap (section 5), crash attribution (4.7), and the takeover design |
| Memory corruption in one zone can corrupt another silently | inherent to threads | ASan load tests (plan), TSan builds, the cap |
| Spire's "kill zone" uses the zone's PID | world reports `zone_os_pid` (`world/clientlist.cpp:1578`) | in host mode every zone reports the host's PID: Spire's zone kill would kill the host. Spire's launcher is off from H5-6 (section 7) |
| Signals go to any thread | `signal(SIGINT/SIGTERM, CatchSignal)` (`zone/main.cpp:322-329`); `CatchSignal` calls `Shutdown()`, which calls `zone->Shutdown(true)` (`:665-682`). The kernel delivers a process signal to any thread that does not block it: a libuv pool thread or another zone thread, where the `thread_local zone` is null or a different zone | H5-4c: block all signals with `pthread_sigmask` in `main()` before any thread is created (threads inherit the mask); the host thread handles SIGTERM/SIGINT with `uv_signal_t`, which becomes `host.shutdown{shutdown}` |
| Every zone shares libuv's thread pool | `uv_queue_work` uses one pool per process (4 threads unless `UV_THREADPOOL_SIZE` is set before first use), shared by every loop | 3.9 |

### 3.9 Work that already runs off the zone thread

Once a per-zone global is `thread_local`, code that runs on another thread reads that thread's copy: an empty
`EntityList`, a null `zone`. A null `zone->` read on a worker is a segfault that takes down every zone on the host.
Sites found (grep for `EQ::Task(`, `uv_queue_work`, `TaskScheduler`, `std::thread`, `uv_getaddrinfo`,
`MarkWorkerThread` in `zone` and `common`, excluding `httplib.h` and `backward.hpp`):

| Site | Runs on | Per-zone state it touches | Fix |
|---|---|---|---|
| `Client::SendPathPacket` → `CullPoints` in `EQ::Task` (`zone/pathing.cpp:60-64`), which is `uv_queue_work` (`common/event/task.h:82`) | libuv pool thread | `zone->zonemap->CheckLoS` (`zone/pathing.cpp:47`): null `zone` on the pool thread | H5-3a: capture the zone's map on the zone thread and pass it into the task. `Zone::zonemap` is a raw `Map*` today (`zone/zone.h:245`); it becomes a `std::shared_ptr<const Map>` so `#reload maps` (`Zone::ReloadMaps`) cannot free it under the task. **Done in H5-3a** |
| `DNSLookupSync` (`common/net/dns.cpp:87`): a `TaskScheduler` thread that runs `uv_getaddrinfo` | own thread + libuv pool | none (address strings only) | none; listed in the allowlist |
| `ContentApply`'s worker (`common/content_apply.cpp:2404`, marks itself a log worker at `:2543`) | own thread, **world only** | checked in H5-1: none. Zone's `#content apply` only sends a request to world (`zone/gm_commands/content.cpp` → `ZoneContentFeed::RequestApply`); the `Applier` is built only by world, on world's own content connection (`world/world_content_feed.cpp:226-252`) | none |
| Sidecar mode's HTTP server (`zone/sidecar_api/sidecar_api.cpp:99`, `zone sidecar:serve-http`; found by H5-1) | httplib's worker threads | the loot simulator (`zone/sidecar_api/loot_simulator_controller.cpp`) uses `entity_list`, `zone` and `content_db` from them (racy already) | H5-3a: run the handlers on the zone thread, or retire sidecar mode. **Done in H5-3a:** an inline httplib task queue |
| `DatabaseUpdate` (`common/database/database_update.cpp:196`) | own thread, at start | the update connection | runs only in the host part of `main()` |
| `EQEmuLogSys` worker threads (`common/eqemu_logsys.cpp:61`) | marked workers | none: the console hook is skipped for workers (`:436`) | none |
| Rules read on whatever thread calls them (found in H5-3b's review): the crash handler (`common/crash.cpp`, `print_trace` and the Windows handler, on the faulting thread) reads `Analytics:CrashReporting`; `EQEmuLogSys::Out` and the console prefix (`common/eqemu_logsys.cpp`) read `Logging:PrintFileFunctionAndLine` for every line | any thread | the rules: from H5-3b a thread that is not a zone thread reads the zone program's never-loaded process copy (defaults) | H5-3b: they read `RuleBAnyThread`, a lock-free process-wide copy of the bool rules that `LoadRules` and `SetRule` publish on any thread. **Done in H5-3b** |

H5-1 turns this list into a checked inventory (`utils/scripts/hs_offthread.txt`, one line per site with the globals
it reads, checked by `utils/scripts/hs_offthread.py --check`) and CI fails on a new `EQ::Task`, `uv_queue_work`,
`std::thread`, `std::jthread`, `std::async`, `TaskScheduler`, `uv_getaddrinfo`, `uv_thread_create`, `pthread_create`
or `httplib::Server` site not in it (7 sites at H5-1, 2 marked `fix H5-3a`; both fixed in H5-3a). The
plan's job pool (one per host, per-zone caps) later replaces the shared libuv pool for game work; until then the 4
default pool threads serve every zone on the host, which is enough for `/find` paths and DNS but is set explicitly
(`UV_THREADPOOL_SIZE=8`) by the host before its first loop starts.

### 3.10 Host-shared state that every zone rewrites on a world reload

World fans a reload out to every zone (`ServerOP_ServerReloadRequest`; `WorldServer::ProcessReload`,
`zone/worldserver.cpp:4730`). Code that is per zone today but writes a process-wide object becomes N concurrent
writers in a host. Each such object gets one of two treatments: **V** (make it `thread_local`, so each zone keeps its
own copy as today) or **S** (the host applies the reload once and publishes an immutable snapshot that zone threads
read through an atomic `shared_ptr` load; a zone's handler for that reload asks the host and does its own per-zone
part when the host answers). The host deduplicates requests by `(type, reload_at_unix)` of `ServerReload::Request`
(`common/server_reload_types.h:166-175`), or by the reload generation once hot-patch-ops.md D5-8 exists.

| Object | Written by | Read by | Treatment |
|---|---|---|---|
| `EQEmuLogSys` `log_settings` | `Logs` reload: `LoadLogDatabaseSettings` (`zone/worldserver.cpp:4811-4814`); API `set_logging_level` (`zone/api_service.cpp:875`) | every log line, every thread | S: host applies once; the per-category fields become relaxed atomics so a reader never sees a torn value; the API method is refused on zone threads and offered host-scoped through the host link |
| `PlayerEventLogs` `m_settings` | `Logs` reload: `ReloadSettings` (`common/events/player_event_logs.cpp:1109-1117`) | `IsEventEnabled` (`:167-169`), every player event | S: an immutable settings array behind an atomic `shared_ptr` |
| `hs::quests::ScriptStore` | every `ReloadQuests` (`zone/quest_parser_collection.cpp:86`), no mutex (`common/database/script_store.cpp:653-657`) | `LuaParser` on each zone thread | S: one map per load, as quest-data.md risk 11 planned; `ReloadQuests` takes the current snapshot instead of calling `Load` |
| `command_init` / `bot_command_init` tables and `command_subsettings` (`zone/command.cpp:64,273`) | `Commands` reload (`zone/worldserver.cpp:4786-4791`) | every `#` command | ~~S, applied with every zone paused at its tick boundary~~ **V as built in H5-3d**: `thread_local`, each zone rebuilds its own, no pause needed |
| `RoF2` opcode tables | `Opcodes` reload: `ReloadAllPatches` (`zone/worldserver.cpp:4770-4772`) | every packet | S, all zones paused, as for commands (or refused, 3.4). **H5-3d:** runs with one zone thread, refused with more (`hs::host_shared::Opcodes`) |
| Profanity list, `static std::list<std::string> profanity_list` (`common/profanity_manager.cpp:29`) | `ServerOP_RefreshCensorship` (`zone/worldserver.cpp:1089-1090`) | every chat message | S |
| Saylink cache `g_cached_saylinks` (`common/say_link.cpp:31`) and its `s_database` (`:28`) | load at start (`:414`) and on every new saylink at run time (`:439`) | every saylink | V: `thread_local`, as today's per-process cache; `s_database` points at the zone thread's own connection |
| `RuleManager`, `SkillCaps`, `TaskManager`, `WorldContentService` content flags, `database.LoadVariables` | their reloads (`zone/worldserver.cpp:4794-4887`) | the zone | V (already class Z/V in 3.3) |
| `PlayerEventLogs`' three `Timer`s (`common/events/player_event_logs.h:140-142`) | | the host thread | they read `current_time`, which becomes `thread_local`: the host thread calls `Timer::SetCurrentTime` on its own loop tick, or they never fire |

H5-2 (common) and H5-3d (zone) implement this table; H5-5b's TSan run broadcasts each reload to 20 zones.

---

## 4. Design: the host process

```
 zone host process (bin/zonehost --host h1 --ports 7050-7074), started by hs-node
 ┌───────────────────────────────────────────────────────────────────────────────────┐
 │ host thread: signals (uv_signal), HsCluster link to world, link to hs-control,    │
 │   host resume endpoint (UDP 7050), watchdog, shared reloads, zone threads         │
 │   ├── zone thread: qeynos2  (own libuv loop, UDP 7051, world link, DB conns, Lua) │
 │   ├── zone thread: qeynos   (own libuv loop, UDP 7052, ...)                        │
 │   └── zone thread: ...                                                             │
 │ shared, read-only or snapshot-swapped: config, opcode and command tables, rule     │
 │   metadata, content registry mappings, log settings, quest bodies, profanity list  │
 └───────────────────────────────────────────────────────────────────────────────────┘
```

### 4.1 Decision: a zone thread owns its zone; `thread_local` is the bridge

**A zone lives on one thread for its whole life.** It never moves between threads in a process: zones move between
hosts as saved bytes (the plan), and within a host a zone is started on a new thread from those bytes. So "state
owned by the zone" and "state owned by the zone's thread" are the same thing.

That gives a short path: the per-zone globals (class Z, D, the scratch buffers T, and at first the reloadable data V)
are made `thread_local`. Their 7,200 uses compile unchanged, and each zone thread gets its own copy, exactly as each
process has its own copy today. The semantics are today's: a per-process counter becomes a per-zone counter, a
per-process cache becomes a per-zone cache, a reload world sends to each zone is applied by each zone, except for the
host-shared objects of 3.10.

- `Zone::Entities()`, `Quests()`, `World()` and `Mob::CurrentZone()` keep working and keep their meaning. Converting
  the remaining uses to them (zone-object.md's rules) becomes clean-up, not a blocker. **Owner question 1.**
- Singletons that are function-local statics (`LuaParser::Instance()`, `RuleManager::Instance()`,
  `WorldContentService::Instance()`, `ZoneEventScheduler::Instance()`, `PetitionList::Instance()`,
  `MobMovementManager::Get()`, `ZoneQuests::Instance()`, ...) change `static` to `thread_local static`: one line each.
- **Only zone threads may touch class Z, and debug builds check it on every access path:**
  - Objects with a constructor (`entity_list`, `worldserver`, `quest_manager`, `database`, `content_db`, ...): a
    `thread_local` object is constructed lazily on first use **by the thread that uses it**, so a worker that
    reads one constructs its own empty copy. Their constructors assert `t_zone_thread` (a `thread_local bool` the
    zone thread sets at start) in debug and TSan builds.
  - Pointer globals (`zone`, `parse`, `QServ`, `npc_scale_manager`, ...) have no constructor to check, and a read
    of one on a worker is a null dereference that kills the host (3.9). They become `thread_local ZonePtr<T>`: a
    `constinit`, trivially destructible wrapper whose `operator->`, `operator*` and `operator T*()` assert
    `t_zone_thread` in debug and TSan builds and compile to a plain pointer load in release. `zone->X`, `if (zone)`
    and `zone == nullptr` compile unchanged.
  - The off-thread sites of 3.9 are fixed before any of this lands (H5-3a), and CI fails on new ones (H5-1).

Decision: `thread_local` objects first, with zero edits at use sites. Reason: it is the smallest change that keeps the
server working after every slice, and it keeps today's per-process semantics exactly. Cost: an `extern thread_local`
object with a constructor is reached through a small TLS wrapper call (GCC's `_ZTW` function). H5-3a measures the
tick time before and after (Tracy and the loop timing); if the cost is above 2 % of the tick, `entity_list` and
`worldserver` (the hottest objects) also become `ZonePtr`s to an object the zone thread creates, through one renamed
accessor in a mechanical commit.

### 4.2 Host start and zone thread start

`main()` (`zone/main.cpp:106-660`) is split. The host part runs once; the zone part runs on each zone thread.

| Step today | Line | Runs in |
|---|---|---|
| Platform, log defaults, crash handler, `PathManager` | `:108-118` | host |
| Block every signal with `pthread_sigmask` (new; before any thread exists, so every thread inherits the mask) | | host |
| `mysql_library_init` (new; Connector/C's first `mysql_init` runs it implicitly and is not thread-safe, 4.6) | | host, before any zone thread |
| `ZoneConfig::LoadConfig` | `:143` | host (the port moves to the zone thread) |
| Argument parsing (zone name, port, launcher) | `:149-219` | host (`--host NAME --ports LOW-HIGH`, or a zone name for single-zone mode) |
| `database` / `content_db` connect | `:226-249` | zone thread (its own), and host (its own, for host services) |
| Rules | `:252-277` | zone thread (thread-local `RuleManager` values; `s_RuleInfo` is shared read-only) |
| Log system DB, file logs | `:285-289` | host, with a per-zone file selected by thread (4.7) |
| `PlayerEventLogs` | `:295` | host, own logs-DB connection; the host thread's loop calls `Timer::SetCurrentTime` for its timers (3.10) |
| `SkillCaps` | `:297` | zone thread (V, shared later) |
| Pending DB update check | `:299-307` | host |
| `guild_mgr` | `:310`, `:381` | zone thread |
| Signals: `signal(SIGINT/SIGTERM, CatchSignal)` | `:322-336` | host, rewritten: a `uv_signal_t` on the host loop turns SIGTERM/SIGINT into `host.shutdown{shutdown}`. `CatchSignal` and the global `Shutdown()` (`:665-682`), which call `zone->Shutdown(true)`, are kept only in single-zone mode |
| `MapOpcodes` | `:337` | host |
| `LoadVariables`, `ZoneStore`, quest NPCs, quest data | `:339-351` | zone thread (V, shared later) |
| `ScriptStore::Load` | `:349` | **host** (S, 3.10): one immutable snapshot, refreshed by the host on a quest reload |
| Quest plugin check | `:353` | host |
| Content registry `OpenCurrent` | `:362` | host (shared mappings), then each zone thread takes its pin |
| Kits, factions, titles, tributes, evolving items, decay times | `:378-395` | zone thread |
| Profanity list | `:378-395` | host (S, 3.10) |
| `command_init`, `bot_command_init`, bot cast chances | `:397`, `:420-431` | host (read-only tables; a `Commands` reload goes through the host, 3.10) |
| Content flags, scheduled events, `HsZoneLinks`/`HsServerPolicy`/`HsSession` hooks, saylinks | `:405-416` | zone thread (saylink cache V, 3.10) |
| `npc_scale_manager`, `TaskManager`, achievements | `:437-447` | zone thread |
| `parse` + `LuaParser`, `ReloadQuests` | `:449-457` | zone thread |
| `QServ`, `worldserver.Connect` | `:140`, `:461` | zone thread |
| `Zone::Bootup` | `:484` | zone thread |
| `RegisterAllPatches` | `:491` | host registers once; each zone thread has its own `EQStreamIdentifier` |
| The loop | `:511-642` | zone thread (4.3) |
| Teardown, per zone: `entity_list.Clear()`, `RemoveAllEncounters`, `parse->ClearInterfaces()`, `zone->Shutdown(true)`, `safe_delete(npc_scale_manager)`, `safe_delete(parse)`, `safe_delete(QServ)`, close the zone's log file, clear the zone's console hook | `:644-662` | zone thread, before its thread-locals are destroyed |
| Teardown, host: `safe_delete(Config)`, `command_deinit()`, `bot_command_deinit()`, `CloseFileLogs` of the host file | `:650`, `:657-658`, `:661` | host, after every zone thread has ended. Today `Config` is deleted **before** `zone->Shutdown` (`:650` then `:652-655`); a zone thread must not delete it, or the first zone to end frees it under the others |

**Single-zone mode stays.** `zone <shortname>` (and no arguments, which today means "sleep and wait for world") run
a host with one zone thread and no host link, so Spire's launcher keeps working through H5-5 and the test server
needs no change until H5-6. **Owner question 6** asks whether to keep it after step 5.

### 4.3 The zone thread loop and the tick boundary

Each zone thread runs its own libuv loop (`EQ::EventLoop::Get()` is already per thread) with the same 32 ms timer.
The tick, in order:

| # | Phase | Change from today |
|---|---|---|
| 1 | `Timer::SetCurrentTime()`, minus the zone's accumulated pause time (below) | `current_time` is `thread_local`; frozen while paused or held |
| 2 | **Tick boundary:** drain the zone's command inbox (4.4) | new |
| 3 | If paused or held: skip 4-7, keep 8 | new |
| 4 | Open the UDP manager and WebSocket API on the zone's port (first tick); take identified streams, and streams handed over by the host resume endpoint (4.11); make `Client`s | the port comes from the zone context, not `Config` |
| 5 | World link: `worldserver.Process()` once a second; messages that arrived while paused are handled now, in order | the paused queue is new |
| 6 | `ZoneContentRegistry::SwapIfPrepared()` | per-thread pin (4.8) |
| 7 | Entity passes, `zone->Process()`, quest timers | none |
| 8 | End of tick: write `last_tick_end_ms`, tick duration and the phase marker (4.7) to the zone's atomics; DB pings on their timer | new |

The tick boundary is phase 2: nothing in the zone is mid-update, no Lua is running, and nothing of the zone is on the
stack. Every host command and every step-5 hook (snapshot, pause for a move, stop) runs there.

**Timers do not run during a pause.** Every game `Timer` (spawns, buff ticks, AI, quest timers) compares against
`current_time` (`common/timer.cpp:82-90`); the only `EQ::Timer`s in `zone` are the world and QueryServ keepalives
(`zone/worldserver.h:82`, `zone/queryserv.h:75`) and the tick timer. So the zone thread keeps a `thread_local`
offset: while paused or held, phase 1 is skipped (`current_time` stays at its last value), and on resume the pause
length is added to the offset, so `current_time` continues from where it stopped. A 1 s `Timer` started before a 2 s
pause fires 1 s after resume, not at once. This matches zone-state.md 7.2 step 1 ("no timer advances") and
client-resume's shifted timers.

**Pause** (before a move's commit point). A paused zone runs no game logic, dispatches no client packets and creates
no new clients, but its libuv loop keeps running, so the reliable streams keep acknowledging and resending (client
packets wait in the streams' queues, as they do between ticks today). World messages, which today run on arrival
(`zone/worldserver.cpp:143`), are queued while paused by a check at the top of `WorldServer::HandleMessage` and
handled in phase 5 after resume; WebSocket and sidecar API calls are queued the same way at their entry points
(zone-state.md 7.3 needs every outside input held). `Pause{deadline_ms}` carries the move design's budget
(`ZoneState:MoveFreezeBudgetMS`, 750, zone-state.md 7.4); without one the host uses `zone_host.max_pause_ms` (750).
At the deadline the zone does **not** simply resume: it first reads its row in `hs_zone_owner` (zone-state.md
9.2). If the epoch is still its own, it resumes and reports `zone.unpaused{timeout}`. If another host holds a
higher epoch, the move passed its commit point and only the commit message was lost: the zone turns the pause into a
hold and reports `zone.held`.

**Hold** (after the commit point). When the target takes the epoch (zone-state.md 7.2 step 5), the move design sends
`Hold{epoch}`. A held zone is frozen exactly like a paused one, but **never resumes by itself**. It ends only with
`Stop{moved_out}` (after `ZoneState:SourceHoldSeconds`, 10) or `Abort{epoch}`, which only the move design sends and
which ends in `Stop{abandon}`, never in running on. So a lost or late message can never leave a zone running on two
hosts.

### 4.4 Commands to a zone thread

Each zone thread has an inbox: a bounded multi-producer queue (64 entries) plus a `uv_async_t` that wakes its loop.
Commands come from the host thread (which got them from world or hs-control over the host links) and are run at the
tick boundary. A full inbox refuses the command with "busy".

| Command | What the zone thread does |
|---|---|
| `Stop{kind}` | `idle`: the zone's empty timer fired; `Zone::Shutdown()` as today, then the thread ends. `shutdown`: each client saved and kicked to world (`Zone::Shutdown`, `zone/zone.cpp:880-883`, `Save()` then `WorldKick()`), state saved if the rule says so. `moved_out`: the move design has handed the zone and its clients to another host; no kick, no save; tear down. `abandon`: crash-loop, operator or aborted hold; no save |
| `Pause{deadline_ms}` / `Resume` / `Hold{epoch}` / `Abort{epoch}` | 4.3 |
| `Exec{fn}` | runs a function on the zone thread at the boundary and posts its result back. How the sibling designs hook in (snapshot, delta for the backup, load from state) without H knowing their formats |
| `Attach{stream}` | a stream identified by the host resume endpoint for this zone (4.11) |
| `Reload{what}` | the zone's own part of a host-shared reload, after the host applied the shared part (3.10) |

The zone thread reports back to the host thread through the host's own inbox (same shape): `started{port}`,
`stopped{kind}`, `boot_failed{reason}`, `exec_done{id, result}`, `held`, `resumed{reason}`.

**Start.** The host thread allocates a port from its block, creates the thread (8 MB stack set explicitly, the
glibc default for the main thread today), and passes `{zone_id, instance_id, is_static, port, start_from}`.
`start_from` is "boot" (load from the database, today's path) or an opaque state reference owned by the zone state
design. The thread calls `mysql_thread_init`, sets `t_zone_thread` and its zone key (4.7), runs the zone part of 4.2
and `Zone::Bootup`, then connects to world. World sees a normal `"Zone"` connection with `SetConnectInfo` (port set)
and `SetLaunchName` (launcher name `host:<name>`, `world/zoneserver.cpp:699-708`), so world code that lists zones
needs no change.

**End.** In host mode a zone thread **always** ends after `Zone::Shutdown`, whatever
`Zone:KillProcessOnDynamicShutdown` says. Today the rule decides whether the loop stops (`zone/zone.cpp:952-955`);
when it is false the process goes back to sleep mode and waits for world (`zone/main.cpp:478-480`). A host zone
thread that slept would keep its port and a `max_zones` slot forever, so the host ignores the rule (single-zone mode
keeps today's behaviour). When the loop ends the thread runs the per-zone teardown of 4.2, its thread-local
destructors run, it calls `mysql_thread_end`, then it returns the port and posts `stopped`.

### 4.5 Cross-zone messages

Cross-zone traffic stays on world. Every zone keeps its own world link, so tells, group and raid traffic, cross-zone
quest calls (`ServerOP_CZ*`), add-on `hs.cross_zone` and guild messages work exactly as today, including between two
zones on the same host.

Decision: no in-host shortcut in step 5. Reason: world must see this traffic anyway (it is the router and holds
groups, raids and the client list), and a shortcut would be a second path to test. It can be added later as a
measured optimization behind the same message types. Per-zone world links are a departure from the plan's threading
model (3.5); **owner question 7**.

### 4.6 Database connections per thread

| Thread | Connections |
|---|---|
| Each zone thread | its own `database` (player; runtime and logs reach it through `hs::db::QualifyTables`, docs/server/databases.md) and its own `content_db`, or one shared connection when the content DB is on the same server, as `zone/main.cpp:243-248` does today |
| Host thread | one connection for host work (rules check, shared reloads, `hs_zone_owner` reads on a pause deadline) |
| `PlayerEventLogs` and `EQEmuLogSys` DB logging | one logs connection, on the host's logging thread |
| Job pool, DB write queue (plan, "Threading model") | their own, owned by that work, not by any zone |

Rule: **no object outside a zone thread may hold a pointer to a zone thread's connection.** The 13 `&database`
wirings in `main()` (3.4) split into zone-thread wirings (made on the zone thread to its own connection) and host
wirings (to the host's connections). A zone thread's connection dies with the thread, so a host object holding it
would dangle.

**MariaDB Connector/C.** `DBcore`'s constructor calls `mysql_init(nullptr)` (`common/dbcore.cpp:36-40`), which runs
`mysql_library_init` implicitly the first time, and that is not thread-safe. Once `database` and `content_db` are
`thread_local` they are constructed lazily and concurrently on zone threads. grep finds no `mysql_library_init`,
`mysql_thread_init` or `mysql_thread_end` in `common`, `zone`, `world` or `hs-control`. So: the host part of `main()`
calls `mysql_library_init` once before any zone thread starts; each zone thread calls `mysql_thread_init` at start
and `mysql_thread_end` at end (without it Connector/C's per-thread memory leaks each time a zone thread ends, which
H5-5a's LSan cycle test would flag without saying why).

world-ha.md's units (W5-5b) need one connection per zone thread; W5-1a adds read and write timeouts and the init
command. step5-plan.md merged world-ha's W5-5a ("one `MYSQL*` per thread" inside `DBcore`) into H5-3c: the
`thread_local` `database` and `content_db` objects give each zone thread its own `DBcore` and so its own connection,
and worker threads (the lease worker, later the DB write queue) own `Database` objects of their own (section 11).

**Connection count.** A host with 20 zones uses about 20-40 zone connections plus 3; four hosts about 90-170.
MariaDB's default `max_connections` is 151; the test server sets none (`test-server/docker-compose.yml`, db
`command:`). hot-patch-ops.md D5-9 (wave 4, before any host runs) sets `max_connections` 500 on the test server's DB
with its other DB settings, and the deploy docs say so. No H slice sets it. **Deploy note (H5-3c):** from H5-3c on
every zone process holds 2 sessions (its zone connection and the host's; 3 with a content server), twice what it
held before, so a deployment near the default 151 must raise `max_connections` (D5-9's 500) before it runs an
H5-3c build. The zone warns at boot (`[host] The DB server has [n] sessions of max_connections [m]`) once the
server's `Threads_connected` reaches 80 % of its limit; a zone that cannot connect exits with "Cannot continue
without the host's database connection".

### 4.7 Logging, crash attribution and the watchdog

- **Log files.** `process_log` stays the host's file. Each zone thread opens its own file with today's name
  (`<zone>_version_<v>_inst_id_<i>_port_<p>`, `zone/zone.cpp:166`) into a `thread_local` stream that the log
  system writes to when set. Lines from the host thread and workers go to the host file. `CloseFileLogs` closes only
  the calling thread's zone file (it is called from `Zone::Shutdown`, `zone/zone.cpp:950`); the host file is closed
  by the host at exit. The GM-say hook runs only on zone threads (the host thread marks itself a worker,
  `EQEmuLogSys::MarkWorkerThread`, so it never touches a zone's `entity_list`).
- **Console and API hooks.** Today one `m_on_log_console_hook` (`common/eqemu_logsys.h:440-445`) is set by each zone
  to a lambda that captures its `ws_server` by reference (`zone/api_service.cpp:881-891`) and is called for every
  log line from any non-worker thread (`common/eqemu_logsys.cpp:436`). In a host, every zone thread would overwrite
  the same `std::function` (a data race), the last zone would win, all zones' log lines would call that zone's
  libuv WebSocket from foreign threads, and once it ended the reference would dangle. Change: the hook becomes a
  `thread_local` pointer; `SetConsoleHandler` sets the calling thread's hook, and the log system calls only the
  calling thread's hook. A zone clears its hook in teardown before `ws_server` is destroyed. So a zone's API
  subscribers see that zone's lines, as today.
- **Log levels.** `set_logging_level` (`zone/api_service.cpp:906`) writes the host-wide settings. In host mode the
  zone API refuses it with "host-scoped"; hs-control offers it as a host op (`host.log_level`), applied by the host
  thread (3.10).
- **Crash record.** H owns the record; zone-state.md 11.1 owns what is counted from it. Each zone thread sets a
  `thread_local` zone key (short name, instance id) and its thread kind (`zone`; the host thread `host`; the resume
  endpoint `network`; job and DB threads `job`, `db`) at start. The host opens `logs/crash/<host>-<pid>.rec` at
  start; the crash handler (`common/crash.cpp:251-306`) writes one line with plain `write(2)` before it starts gdb:
  `{"host","pid","signal","thread_kind","zone","instance","reason","time"}`, where `reason` is `signal` or
  `watchdog:<phase>` (below). hs-node reads it after `waitpid` and sends it as `proc.exit.breadcrumb`
  (hot-patch-ops.md 6.3). After a `SIGKILL` no handler runs, and hs-node reads zone-state.md 9.1's tick page
  instead; H puts each zone's phase marker into its tick page slot beside the tick start and end, so that case also
  tells a DB stall from a stuck tick.
- **Watchdog.** The host thread checks each zone's `last_tick_end_ms` every second, together with the zone's
  **phase marker**, an atomic the zone thread updates: `boundary`, `game`, `lua`, `db`, `idle`. `DBcore` sets `db`
  around each query through a `thread_local` pointer to the calling zone's marker (and restores the previous value);
  `LuaParser` sets `lua` around each event call.

  | Phase when stuck | At `stuck_alert_seconds` (10) | Later |
  |---|---|---|
  | `game`, `lua`, `boundary` | `zone.stuck` event, log line, hs-control alert | at `stuck_abort_seconds` (60) the host aborts itself (core dump, breadcrumb `watchdog:game` or `watchdog:lua`). Counted against the zone |
  | `db` | `zone.db_stall` event (and a host-level `db_stall` when 2 or more zones are in `db` at once) | no abort at 60 s: a DB stall hits every zone on every host at once, and the DB timeouts of world-ha.md W5-1a end it. At `stuck_db_abort_seconds` (300, well past any DB timeout) the host aborts with breadcrumb `watchdog:db`, **not** counted against any zone or toward isolation |

  **Owner question 3.** A thread can't be killed safely, which is why the action is a host abort.

### 4.8 Shared data and how it changes

| Data | Step 5 | Later (H5-9, one item at a time, measured) |
|---|---|---|
| Content registry (items, spells, AAs) | Mappings shared by the process; a cache keyed by `(set, version, build)` maps a version once for all zones, refcounted. Each zone thread keeps its own current and prepared `Pin` and its own `Now()` (`thread_local`, as content-registry.md section 15 planned), and swaps at its own tick boundary. `SPDAT_RECORDS` and `g_spell_table` follow `Now()` | |
| Rules | per zone thread (4.9 KB each), reloaded per zone by world as today | a shared snapshot, only if measurement says it is worth it |
| `ZoneStore`, skill caps, tasks, titles, tributes, NPC scaling, factions, evolving items, decay times | per zone thread (no change in memory from today's per process) | host-shared immutable snapshot per content version, swapped at each thread's tick boundary |
| Quest bodies (`ScriptStore`) | **host-shared snapshot from the start** (3.10): the host loads once per quest reload and publishes an immutable map; each zone's `ReloadQuests` takes the current one | one map per content version (quest-data.md risk 11) |
| Log settings, player event settings, profanity list, command and opcode tables | host-shared, applied once by the host (3.10) | |
| Saylink cache | per zone thread (3.10) | |
| Maps, water maps, nav meshes | per zone; `zonemap` held by `shared_ptr` so off-thread path work can keep it alive (3.9) | a shared read-only map format (H5-9m, below) |
| Command tables, opcode tables, rule metadata, CRC tables, header tables (class R) | shared, written before the first zone thread starts, or with every zone paused (3.10) | |
| Item serial numbers, `dirty_inst`, RoF2's serial | `thread_local` (each zone counts on its own, as each process does today) | |
| `ContentFeedToken`'s counter | atomic | |

Reloads world sends per zone are applied per zone, **except** the host-shared objects in 3.10's table, which the
host applies once. `Commands` and `Opcodes` reloads apply with every zone paused at its tick boundary (they replace
plain maps read without a lock); both are rare.

**Boot time and shared maps.** The plan says "Shared map files let a backup build a zone in about a second", and the
crash takeover's 2-3 s budget depends on it. Today maps, water maps and nav meshes are loaded and parsed per zone at
`Zone::Bootup` (`zone/zone.h:245,389`, `Map::LoadMapFile`, `WaterMap::LoadWaterMapfile`); the OS page cache already
shares the file bytes, but not the parsed structures. H5-1 measures `Zone::Bootup` per phase (maps, water, nav,
spawns, quests) for the ten largest zones on the test server. If maps and nav take most of the time, H5-9m (a
prebuilt read-only map format, mapped with `mmap` and shared by the page cache across hosts and machines that have the
files) is a **dependency of the takeover slice** (zone-state.md S5-20), not an optional memory item. Making the map
format conditional on this measurement is owner question 4.8 in step5-plan.md, because the owner's plan names shared
maps outright.

### 4.9 Ports and addresses

Ports come from hs-node (hot-patch-ops.md 6.2): the machine's UDP range (7000-7099 on the test server) is leased to
zone hosts in fixed blocks (default 25), and hs-node passes the block when it starts the host (`--ports 7050-7074`).
The host uses the **first port of its block for its resume endpoint** (4.11) and the rest for zones, one per zone (24
per block, above `max_zones` 20). It reports each zone's port to world, so world's own pool
(`world/zonelist.cpp:274-280`) is not used for host zones. While legacy single-zone processes still take ports from
world's pool, the two ranges must not overlap: on the test server, from H5-5a's live tests until D5-4b, legacy
processes keep 7000-7049 (world's `server.zones.ports`) and hand-started hosts use 7050-7099. **From D5-4b** Spire's
launcher is off and no legacy process runs, so hs-node's pool is all of 7000-7099 (4 blocks: two hosts, the spare,
and one for an isolation or T host; step5-plan.md 1.9 has the port budget). On several machines each machine has its own address, so ranges
may repeat between machines. A host's address (and optional local address) comes from `hailstorm.json` (7.3).

### 4.10 Memory

- What a host saves at once: the per-process baseline (43 MB measured for an idle process) for every zone after the
  first, minus what each zone thread still copies (classes Z and V). H5-5a measures a host with 1, 5 and 10 zones
  (the plan's memory script: private, shared and swapped per process) against the same zones as processes.
- No idle reserve: a zone thread is created when world asks for the zone and ends when the zone shuts down.
- Thread stacks are reserved, not committed; only touched pages count.
- Allocator: glibc arenas keep freed memory per thread. H5-5a records it; H5-9 decides (`MALLOC_ARENA_MAX`, mimalloc
  or jemalloc), as the plan's "Memory reduction" asks. **H5-9a decided: glibc as it is.** The growth H5-5a saw was a
  leak, not the allocator (H5-9a below); with it fixed the arenas add 2-3 MB over 50 cycles.

### 4.11 The host resume endpoint

client-resume.md 7.2 needs one UDP endpoint per host that accepts a resume hello for **any zone the host owns or is
building**, because a backup host has not opened the zone's port before it takes over. H provides it:

| Concern | Design |
|---|---|
| Where | the first port of the host's block (4.9), opened by the host thread on the host loop at start, before any zone. Reported as `resume_port` in `hello` (6.1) and stored in `hs_zone_hosts` (6.4), so offers can name it |
| What it accepts | only the `RoF2_resume` signature of client-resume.md C5-4 (first packet `OP_HailstoneResumeRequest`, 136 bytes). Streams with any other first packet are closed. Hellos are rate-limited per IP before any work (client-resume.md section 15) |
| Routing | the host thread reads the token's zone and instance from the hello. Zone running here: hand the stream to that zone thread (`Attach`). Zone being built here (a takeover or move-in in progress): hold the hello until the zone thread posts `started`, up to the resume design's wait, and answer "loading" meanwhile (client-resume's reason 4); as built (H5-5d deviation 8), answered "loading" and closed, not held, since the client retries reason 4 on a new session. Zone not owned and not being built: answer `not_owner` with the owner's endpoint if known (from placement, 6.3) |
| Socket ownership | a UDP socket belongs to the libuv loop that opened it, and a reliable stream lives on that loop. So the host thread **keeps the stream for its life** and relays application packets: the zone thread gets a `RelayedStream`, an `EQStreamInterface` (`common/eq_stream_intf.h:83-125`) backed by two bounded single-producer queues and a `uv_async_t` each way. Acks, resends and compression stay on the host thread. This is the first piece of the plan's per-host network thread (3.5, owner question 7) |
| Cost | one extra queue hop per packet for resumed sessions only; normal zone-ins still go straight to the zone's port. A resumed client stays on the relay until its next zone change |
| Takeover start | a hello for a zone that this host is the **backup** of, when no takeover is running, is reported to hs-control as a hint (`zone.resume_hint`), not acted on: starting a takeover is hs-control's decision (zone-state.md S5-20) |

---

## 5. The cap on zones per host

A host's zones share one fate on a crash and share the machine's cores. The cap bounds both.

| Setting (`zone_host` block) | Default | Why |
|---|---|---|
| `max_zones` | 20 | the plan's 10-30; a crash then costs at most 20 zones' players a reconnect (before takeover) or a 2-3 s freeze (after) |
| `max_busy_zones` | 2 | a busy zone needs most of a core for game logic (plan, "Performance"); two busy zones plus quiet ones fit any host |
| busy zone | 40 players, or a tick p95 of 20 ms over the last minute | the plan's target is a p99 under 50 ms at 300 players; 20 ms p95 is well before trouble |
| hosts per machine | on the test server 2 (enough to test backups and moves); on live `ceil(running zones / 15)`, at least 2 | 15 leaves room under the cap to take another host's zones in a failover |

This machine (the test server) has 32 hardware threads (16 cores) and 94 GB. Four hosts of 20 zones each would use
at most 80 zone threads, of which at most 8 busy. The 100 published UDP ports (7000-7099, four blocks of 25) are the
hard limit of the single container: two hosts, the spare block and one isolation or T host (step5-plan.md 1.9). The
harness (hot-patch-ops.md D5-12) publishes 7000-7199, four blocks per "machine".

hs-control enforces the cap when it places zones (section 6). A host also enforces it itself: `zone.start` past
`max_zones` is refused with `full`.

---

## 6. Placement: primaries, backups and rebalancing

### 6.1 The host links

A host keeps two links, both with the JSON envelope management.md designed for hs-control (a 16-byte header:
`magic`, `format`, `status`, `request_id`, `json_len`; then one JSON object), so peers can run different builds
during a rolling patch:

| Link | Carrier | Why |
|---|---|---|
| host → world | **`ServerOP_HsCluster` (0x47C8), magic `HSCL`**, world-ha.md section 2, identity `"ZoneHost"` (new, beside `"Zone"` at `world/main.cpp:327`). H's ops below are added to world-ha's op set (`world.hello`, `zone.resync`, ...) on the same link; H defines no ServerOP of its own | world boots zones on demand when a player zones in; that must work while hs-control is restarting. world-ha already needs a world ↔ zone host link (its 3.5); one link serves both |
| host → hs-control | the same 16-byte envelope with magic **`THSC`** (not `HSCL`), carried on the existing `ServerOP_HsControlRequest`/`Reply`/`Event` (0x47B0-0x47B2) with the directions of step5-plan.md 1.3 (requests from hs-control, replies and events from the host), identity `"ZoneHost"`, on the servertalk listener hs-control opens on `control.host_port` (default 3011, loopback or the control network). D5-4a builds that listener for hs-node's `HsNode` link (hot-patch-ops.md 6.3); H5-6 adds the `ZoneHost` identity, told apart by identity | metrics, placement, drain and moves must work while world is down, restarting or failing over (management.md: "zone hosts report to hs-control directly") |

Version checks are hot-patch-ops.md D5-2's (`ServerOP_HsPeerHello` with `SERVERTALK_VERSION`/`MIN_PEER`, checked in
CI by `utils/scripts/struct_abi.py`) on both links; H adds no version number of its own.

| `op` | Direction | Fields | Answer |
|---|---|---|---|
| `hello` | host → both, on connect | `host` (= the `hs_holders.holder_id` of world-ha section 5), `machine`, `build`, `pid`, `address`, `local_address`, `ports {low, high}`, `resume_port`, `max_zones`, `max_busy_zones`, `accepting`, `zones [{zone_id, instance_id, port, state, players, epoch}]` | |
| `zone.start` | world or hs-control → host | `zone_id`, `instance_id`, `is_static`, `reason` (`boot`, `gm_boot`, `move_in`, `takeover`), `start_from` (opaque to H) | `{port}` once the thread has started; refused: `full`, `busy_cap`, `draining`, `no_port`, `exists`; failed: `boot_failed` with the reason |
| `zone.stop` | hs-control → host | `zone_id`, `instance_id`, `kind` | after the thread ends |
| `zone.pause`, `zone.hold`, `zone.resume`, `zone.abort`, `zone.exec` | hs-control → host | for the move and takeover designs (4.3, 4.4) | |
| `host.drain` / `host.undrain` | hs-control → host | `deadline_s` | `accepting` changes; zones keep running (6.3) |
| `host.shutdown` | hs-control → host | `kind` | stops every zone with that kind, then exits 0 |
| `host.log_level` | hs-control → host | category, level | applied by the host thread (4.7) |
| `metrics` | host → both, every 5 s | per zone: `players`, `npcs`, `tick_ms {p50, p95, p99, max}`, `phase`, `inbox_depth`, `lua_kb`; host: `rss_kb`, `private_kb`, `threads` | |
| `zone.started`, `zone.stopped`, `zone.stuck`, `zone.db_stall`, `zone.held`, `zone.unpaused`, `zone.boot_failed`, `zone.resume_hint` | host → both | | |

### 6.2 On-demand boot (world)

`ZSList::TriggerBootup` (`world/zonelist.cpp:720`) keeps its first two searches (a running zone server for that zone,
then a sleeping legacy process). New third step: pick a host and send `zone.start`.

1. If this zone and instance is already booting on a host, return that boot's id (two players zoning in at once
   start it once). Boots in progress are kept 30 s.
2. If hs-control's last placement (6.3) names a primary host for this zone that is connected, accepting and under
   its caps, use it.
3. Otherwise use the connected, accepting host with the lowest load (6.3's weight, from the hosts' `metrics`) and a
   free slot, preferring the current release.
4. Return a boot id in a range that never collides with `ZoneServer` ids (high bit set). A refusal or `boot_failed`
   from the host sends the waiting players "zone unavailable" at once instead of after
   `World:ZoneAutobootTimeoutMS` (60 s).

Every world path that boots a zone, and what each does with a host boot (grep for `TriggerBootup`, `SOPZoneBootup`,
`RebootZone` in `world/`):

| Caller | Today | With a host boot |
|---|---|---|
| Zone-in from world: `Client::EnterWorld` path, `zone_waiting_for_bootup = TriggerBootup(...)` (`world/client.cpp:1518`) | holds the id; released by `ClientList::ZoneBootup` when any `ZoneServer` reports that zone and instance (`world/clientlist.cpp:1328-1345`, called at `world/zoneserver.cpp:146`) | works unchanged: the id is only compared with 0 (`world/client.cpp:1519`) and the release matches by zone and instance |
| Zone to zone: `ServerOP_ZoneToZoneRequest`, `server_id = TriggerBootup(...)` then `ingress_server = FindByID(server_id)` (`world/zoneserver.cpp:867-891`) | the egress zone gets `response = 1` (`:877`, `:889`); the ingress (booting) process gets the ZTZ packet, but a zone that is not loaded drops it (`zone/worldserver.cpp:410-411`, `if (!is_zone_loaded) break;`) | `FindByID` returns null for a host boot id and no packet goes to the ingress; `if (ingress_server)` (`:890`) already handles null. Behaviour is the same as today, because today's booting ingress drops the packet anyway. No queueing is needed; a world unit test pins this |
| `#zonebootup` (`ServerOP_ZoneBootup`, `world/zoneserver.cpp:764-766`) and the console's `zonebootup` (`world/console.cpp:646-653`) → `ZSList::SOPZoneBootup` (`world/zonelist.cpp:613-667`) | needs the id of a **sleeping** `ZoneServer` ("Server ID must be specified", `:630-637`); `zs->TriggerBootup(zoneid, 0, adminname, iMakeStatic)` (`:664`) | when the id is 0 or names no sleeping process and a host is connected: the host choice of steps 2-3 with `zone.start{reason: gm_boot, is_static}`; the GM gets "booting on host h1". The "already being hosted" check (`:653-661`) stays. Without this, GM and console boots stop working at H5-10 |
| `ZSList::RebootZone` (`world/zonelist.cpp:670`) | no caller in `world/` (grep) | removed in H5-10 |
| Zone list counts (`world/zonelist.cpp:360-367`: static, booted, idle processes) | counts idle processes as free capacity | shows host free slots (`max_zones` minus running) beside them |

### 6.3 hs-control: placement, backups and rebalancing

hs-control owns the policy and the tables, and pushes a summary to world (`placement` op on its existing world link,
management.md "Talking to world").

- **Weight of a zone:** `1 + players / 10 + npcs / 200 + tick_p95_ms / 5`, averaged over 5 minutes. A host's load
  is the sum of its zones' weights.
- **Primary of a new zone:** the lowest-load accepting host with a free slot and, if the zone is busy, a free busy
  slot. Static zones (always up) are pinned in the placement table.
- **Backup of a running zone:** the lowest-load host other than the primary; on another machine when there is one.
  Recorded per zone and told to both hosts; what the backup does with it (receiving copies, taking over) is the
  continuous-copy design's.
- **Rebalancing:** every 60 s. When the busiest host's load is more than 1.5 × the mean, or a host is over a cap,
  hs-control asks for one planned move (zone-state.md S5-17): the lightest zone whose move fixes it. At most one move
  per host per 5 minutes, and never a zone moved in the last 10 minutes, so a zone never bounces. Before moves exist,
  rebalancing only steers new boots (step 2 of 6.2).
- **Drain.** A drained host takes no new zones. Its zones leave it in one of three ways, in order:
  1. a dynamic zone with no players reaches its empty timer and stops (`Stop{idle}`, as today:
     `zone->Process()` returns false and `Zone::Shutdown` runs, `zone/main.cpp:614-616`);
  2. once planned moves exist (S5-17), hs-control moves each remaining zone, static and occupied ones included, one at
     a time, to another accepting host;
  3. at the drain deadline (`deadline_s`, default 900), any zone still on the host is stopped with `Stop{shutdown}`:
     each player is saved and kicked (`zone/zone.cpp:880-883`, `Client::WorldKick`: `OP_GMKick`, so the client is
     disconnected, "expelled"; wave 14's live run). Logging in again puts the player in its saved zone, which then
     boots on another host; nothing zones it back by itself until H5-8 drains by S5-17's moves. Before S5-17 this is the **only** way a static zone or a zone with an AFK player leaves a
     drained host; after S5-17 it is the fallback when a move fails. Players get an in-game warning at 5 minutes and
     1 minute before. **Owner question 8.**
- **Crash-loop isolation.** The policy is zone-state.md 11.2's: after a crash counted against a zone
  (`hs_zone_incidents`, window `ZoneState:CrashWindowMinutes`, 30), its takeover loads on an **isolation host**,
  and it stays there until the window ends without another crash, then moves back by a planned move. H provides the
  mechanism: an isolation host is a host process hs-node starts on the backup's machine with `max_zones` 1 and
  `isolation` set in `hs_zone_hosts`; placement never puts another zone on it and never chooses it as a backup.
  Not counted against a zone, by H's rules: crashes on non-zone threads (zone-state.md 11.1), watchdog aborts with
  reason `watchdog:db` (4.7), and exit codes 75 and 76 (world-ha.md section 2, fencing).

### 6.4 Tables

Custom expand migrations (step5-plan.md's rule for every new step 5 table; step 4's "made by the owning code when
missing" no longer applies, hot-patch-ops.md 5.4), in the runtime DB (losing them only resets placement, which is
recomputed from the hosts' `hello`):

| Table | Columns |
|---|---|
| `hs_zone_hosts` | `name` PK (= `hs_holders.holder_id`, world-ha.md section 5; the holder row keeps the epoch and heartbeat in the player DB, this row keeps capacity and placement data), `machine`, `address`, `local_address`, `port_low`, `port_high`, `resume_port`, `build`, `pid`, `max_zones`, `max_busy_zones`, `state` (`starting`, `up`, `draining`, `down`, `failed`), `isolation` bool, `drain_deadline`, `started_at`, `last_seen` |
| `hs_zone_placement` | `zone_id`, `instance_id` (0 for the base zone) PK; `primary_host`, `backup_host`, `pinned` bool, `static` bool, `weight`, `moved_at`, `isolated` bool |

Crash counts are not kept here: they are `hs_zone_incidents` (zone-state.md 11.3, logs DB). In the logs DB H defines
`hs_process_events` (`id`, `at`, `process`, `kind` start/exit/crash/restart/give_up, `pid`, `exit_code`, `signal`,
`zone`, `detail`), which hot-patch-ops.md's `proc.exit` already writes to (its 6.3).

---

## 7. hs-node and hs-control replace spire-launcher

### 7.1 What Spire's launcher does on the test server

From `test-server/runtime/eqemu_config.json` (`web-admin.launcher`, `:74-80`; `spire`, `:89-94`) and the compose file:
Spire is the container's main process (`exec /server/spire http:serve --port 3000`) and its launcher runs login
(`runLoginserver: true`), UCS (`runUcs: true`), world, at least 5 idle zone processes (`minZoneProcesses: 5`), shared
memory (`runSharedMemory: true`, though step 4's R2 retired `shared_memory`), not QueryServ (`runQueryServ: false`);
it deletes logs older than 7 days (`deleteLogFilesOlderThanDays: 7`) and keeps restart schedules
(`spire-restart-schedules.json`). The launcher starts because `spire.launcher_start` is `true` (`:92`);
`web-admin.launcher.isRunning` is state Spire writes (it is `false` in the running config while the launcher runs),
not the switch. `test-server/scripts/hst-setup:59-67` writes both `isRunning: true` and `launcher_start: true`.
hs-control today runs in a restart loop beside it (management.md, "Test server command (step 4)"). Spire's internals
were not read (it is a separate Go program); the list above is what its configuration says.

### 7.2 Who supervises

**Decision (reconciled with hot-patch-ops.md 6.1): hs-node is the process parent, and hs-control is not.**
hs-control is restarted by every deploy it runs, so it can't be the parent of world, login and the zone hosts. The
supervisor this design first drew inside hs-control is hot-patch-ops.md's hs-node (its D5-4): process table,
restart back-off (1 s doubling to 60 s), crash-loop stop (3 abnormal exits within `node.crash_window_s`, 300), port
blocks, cores, memory, log retention (`node.log_days`, 14). The test server's container command becomes hs-node
(D5-4). H does not build a second supervisor and needs no adoption code: hs-node rarely restarts, and its children
end with the container.

What H adds on top of D5-4 (slice H5-6):

| Concern | Design |
|---|---|
| Host entries | one hs-node process entry per host: `name` `zonehost-<n>` (D's naming), `bin` `releases/<sha>/bin/zonehost`, args `--host <n> --ports <lease>`, `restart: always`. `bin/zonehost` is the zone executable (`zone`) installed under a second name; `zone <shortname>` stays single-zone mode |
| Start order | hosts after world's servertalk port accepts (hs-node's `after` dependency) |
| Exit handling | hs-node reports `proc.exit` with the crash record (4.7). hs-control: exit codes 75 and 76 are fencing (world-ha.md section 2), restart, not counted; an exit 0 after `host.shutdown` is clean; any other exit is a host crash, attributed to a zone only through the breadcrumb (6.3) |
| Shutdown | `hsctl proc stop zonehost-<n>` sends `host.shutdown{shutdown}` over the host link first, so every zone saves, then hs-node's SIGTERM and SIGKILL after its timeout |
| Health | process alive (hs-node); both host links up; `metrics` age < 15 s; watchdog events. `GET cluster` shows it |

### 7.3 Configuration (`hailstorm.json`)

```json
{
  "control": { "host_port": 3011 },
  "zone_host": {
    "defaults": { "max_zones": 20, "max_busy_zones": 2, "stuck_alert_seconds": 10, "stuck_abort_seconds": 60,
                  "stuck_db_abort_seconds": 300, "max_pause_ms": 750, "drain_deadline_seconds": 900,
                  "control": "127.0.0.1:3011" },
    "hosts": {
      "1": { "machine": "m1", "address": "192.0.2.10" },
      "2": { "machine": "m1", "address": "192.0.2.10" },
      "3": { "machine": "m1", "address": "192.0.2.10", "isolation": true }
    }
  }
}
```

A host is started as `bin/zonehost --host 1 --ports 7050-7074`; it reads `zone_host.defaults` and
`zone_host.hosts.1`, and registers as `zonehost-1`. Ports are not in this file: hs-node leases them (4.9).
`drain_deadline_seconds` (1-86400) is the deadline of a drain that gives none (H5-7: the host keeps it). A host with
`"isolation": true` is an isolation host (6.3; H5-7): `max_zones` 1 whatever else is set, said in its hello; its
hs-node entry is `zonehost-<n>` with `"autostart": false`, which hs-control starts when a zone is isolated and stops
when it has been idle for 2 minutes.

### 7.4 API, hsctl and GUI

Added to management.md's API (version 1), behind the session and audit rules there:

| Endpoint | Permission | What |
|---|---|---|
| `GET cluster` | `cluster.read` (every role) | hosts, zones per host with metrics and phase, placement, backups, process states (from hs-node) |
| `POST hosts/{name}/drain|undrain|shutdown` | `cluster.manage` (owner, admin) | `deadline_s` for drain |
| `POST hosts/{name}/log_level` | `cluster.manage` | 4.7 |
| `POST zones/{zone}/{instance}/stop` | `cluster.manage` | `kind` `shutdown` |
| `POST zones/{zone}/{instance}/isolate|clear` | `cluster.manage` | 6.3 |
| WebSocket `cluster` | `cluster.read` | live host and zone metrics |

The processes API (`GET processes`, `POST processes/{name}/start|stop|restart`) and `hsctl proc` are D5-4a's. H adds `hsctl cluster` and `hsctl host drain|undrain|shutdown NAME`.
Every change is audited (`hs_audit`). The GUI gets the Cluster section's first page (hosts and zones, read-only plus
drain and stop) and host and zone tiles on the Dashboard; moves and failover status are added by the designs that
build them.

### 7.5 The test server's container and Spire

The container command is D5-4b's (hs-node as the main process). For Spire, the switch that stops its launcher is
`spire.launcher_start: false` (as hot-patch-ops.md 6.4 says), plus `web-admin.launcher.minZoneProcesses: 0`, and
`test-server/scripts/hst-setup:59-67` is changed to write the same, or a rebuilt container starts the launcher again.
All of these changes are D5-4b's, in one change with the new container command, so the test server is never left
with the launcher off and nothing else starting the game.
Spire, if kept (owner question 4), runs as an hs-node child with its launcher off. If the launcher stayed on it
would start its own world and 5 zone processes beside hs-node's world, and the two worlds would compete for the
ports; H5-6's live test checks that exactly one process binds world's UDP 9000.

---

## 8. What H hands the other step 5 designs

| Need | Provided by H as |
|---|---|
| Save a zone at a tick boundary, load a zone from bytes | `zone.exec` / `Exec{fn}` at the tick boundary; `zone.start` with an opaque `start_from`; `Stop{moved_out}` |
| Freeze during a move (zone-state.md 7.2) | `Pause{deadline_ms}` before the commit point (its deadline is the move's `MoveFreezeBudgetMS`; on expiry the zone checks `hs_zone_owner` and holds if the epoch moved); `Hold{epoch}` after it, which never resumes by itself; `Abort{epoch}`; world messages queued; `current_time` frozen |
| Continuous copies every ~200 ms | an end-of-tick hook (phase 8) where the copy design registers its delta step; the backup host's name per zone (6.3) |
| Crash takeover | the backup host per zone; `zone.start{reason: takeover}`; host down detection (hs-node's `proc.exit`, link loss) in hs-control; the zone key and thread kind for the breadcrumb; isolation hosts on top of S's ladder; boot phase timings and the shared map format (4.8) |
| Resume after a move or a takeover (client-resume.md 7.2) | the host resume endpoint (4.11): `resume_port` in `hello` and `hs_zone_hosts`, hellos routed by token, held while the zone is being built, `RelayedStream` |
| Rebalancing moves | hs-control's rebalancer asks the move design for one move at a time |
| Hot patch | hosts started from a release path by hs-node; drain with a deadline (6.3); D5-2's version checks on both links |
| World leader failover | hosts reconnect their `"ZoneHost"` link and every zone's `"Zone"` link to the floating world address, as zones do today; `hello` lists the host's zones and epochs so world can rebuild (world-ha.md `zone.resync`) |

---

## 9. Risks

| Risk | Mitigation |
|---|---|
| A `thread_local` is missed and two zones share state through it | H5-1's global scanner and allowlist in CI fail on any new unclassified writable global; H5-5b's TSan run of a 3-zone host (with reloads, `/find`, stop and start) must pass with no reports before any live multi-zone test; the debug checks of 4.1 |
| Off-thread work reads a per-zone global and gets null or empty | 3.9's inventory, fixed in H5-3a; CI fails on new off-thread sites; `ZonePtr` asserts in debug builds; H5-5b runs `/find` on a 2-zone host |
| A host-shared object rewritten by every zone on a reload | 3.10's table, implemented in H5-2 and H5-3d; H5-5b broadcasts each reload to 20 zones under TSan |
| TLS access cost in hot code | measured in H5-3a; fallback to `ZonePtr` for `entity_list` and `worldserver` |
| Leaks that process exit used to hide grow a host | 50 boot/stop cycles of one zone in one host under LSan (H5-5a); `mysql_thread_end` per zone thread; memory per host on the Dashboard |
| One zone's memory corruption crashes or corrupts its neighbours | the cap, ASan load tests, crash attribution, isolation hosts |
| A quest calls `os.exit` | removed in H5-4d, before any host runs two zones |
| Too many DB connections | 4.6; `max_connections` raised; a zone thread with the content DB on the same server shares one connection as today |
| A DB stall looks like a stuck zone and aborts every host | the phase marker (4.7): DB stalls alert and wait for the DB timeouts; `watchdog:db` aborts are not counted toward isolation |
| A lost move message leaves a zone running on two hosts | `Hold` never resumes by itself; a pause that times out checks the epoch first (4.3) |
| Spire's zone kill kills a host | Spire's launcher off and zone kill unused from H5-6; the GUI's zone stop replaces it |
| A drain never finishes | the drain deadline (6.3) |
| The host link is a new single point between world and hosts | world falls back to legacy processes and to its own least-loaded choice; hs-control falls back to world's view |

---

## 10. Decisions made here

1. A zone thread owns its zone for life; `thread_local` per-zone globals are the bridge, with debug checks on every
   access path (4.1). Converting the remaining uses to `Zone` accessors is optional clean-up. (Owner question 1.)
2. A UDP port per zone for normal zone-ins, from a block leased by hs-node; one resume port per host (3.5, 4.9,
   4.11).
3. Each zone keeps its own world link and socket I/O in step 5; cross-zone traffic stays on world (4.5). (Owner
   question 7.)
4. Each zone thread has its own DB connections, initialised for Connector/C per thread; nothing outside a zone thread
   holds them (4.6).
5. Reloadable data stays per zone thread first, except the host-shared objects of 3.10, which the host applies once
   as snapshots (4.8).
6. The world link is world-ha's `ServerOP_HsCluster`; the hs-control link uses the same envelope (6.1).
7. hs-control owns placement and pushes it to world; world can still boot zones on its own, including GM boots
   (6.2, 6.3).
8. hs-node is the process parent; H adds host entries and host-level health, not a supervisor (7.2).
9. Quest Lua loses `os.exit`, `os.execute`, `io.popen` and `os.setlocale` before hosts run two zones (3.7).
10. A pause before a move's commit point may time out; a hold after it never does (4.3).

---

## 11. Reconciliation with the sibling step 5 designs

Each item that two designs had claimed, with the owner chosen here, for step5-plan.md:

| Item | H had | Sibling had | Owner of the item | Resolution |
|---|---|---|---|---|
| World ↔ zone host protocol | `ServerOP_HsHost*` 0x47C0-0x47C2, magic `HSZH` | world-ha.md: `ServerOP_HsCluster`, first 0x47C0, moved by world-ha to 0x47C8 to avoid H (its 2.6), magic `HSCL` | world-ha (W5-3) | one link, not two: H's ops are added to `HsCluster` 0x47C8 (6.1); H takes no ServerOP, so 0x47C0-0x47C2 are free again for step5-plan.md |
| Peer version check | `servertalk_abi` in `hello` | hot-patch-ops.md D5-2: `ServerOP_HsPeerHello`, `struct_abi.py` | hot-patch-ops (D5-2) | H uses D5-2's check on both links |
| Process parent and supervisor | supervisor module in hs-control with adoption | hot-patch-ops.md 6.1: hs-node is the parent | hot-patch-ops (D5-4) | H's supervisor dropped; H5-6 adds host entries on hs-node (7.2) |
| Process crash-loop limit | 5 exits in 10 min | 3 exits in 300 s | hot-patch-ops (D5-4) | 3 in 300 s |
| Log retention | 7 days | 14 days (`node.log_days`) | hot-patch-ops (D5-4) | 14 days |
| Ports | static ranges per host in `hailstorm.json` | blocks of 25 leased by hs-node | hot-patch-ops (D5-4) | hs-node leases; the host takes its first port as the resume port (4.9) |
| Binary | `zone --host` | `zonehost` | hot-patch-ops (D5-1 layout) | `bin/zonehost`, the zone executable under a second name (7.2) |
| Fencing exits 75/76 | counted as crashes | world-ha.md: not counted | world-ha | not counted (6.3, 7.2) |
| Crash record | `logs/crash/<host>-<pid>.json`, read by hs-control | zone-state.md 11.1: written by the host's handler to "the crash record (zone-hosts.md 4.7)", read by hs-node; tick page (9.1) after `SIGKILL` | H for the record's format and writer (H5-4c); hs-node reads it (D5-4); zone-state decides what counts (S5-21) | 4.7: thread kind, zone key, `reason`; phase marker in the tick page slot |
| Crash counts | columns in `hs_zone_placement`; 2 in an hour → isolation | `hs_zone_incidents`, 30-minute window, the ladder (11.3) | zone-state (S5-21) | counts only in `hs_zone_incidents`; `hs_zone_placement` has no crash columns |
| Stuck zones | watchdog abort counted against the stuck zone | zone-state.md 9.1: a stuck zone counts against itself | zone-state for counting, H for the watchdog | settled in step5-plan.md: a `watchdog:db` abort is not counted (4.7); S5-21 reads `reason`; the abort time is owner question 3 there |
| Isolation hosts | after the 2nd crash in an hour, until an operator clears it | zone-state.md 11.2: after a zone-attributed crash, for the crash window, then moved back | zone-state for the policy (its question 11), H for the mechanism | 6.3 |
| Process events table | `hs_process_events` | hot-patch-ops.md writes it from `proc.exit` | H (H5-6) | H defines it, D writes it |
| Host table | `hs_zone_hosts` | world-ha.md `hs_holders` | both | joined by `name` = `holder_id`; epoch and heartbeat in `hs_holders`, capacity and placement in `hs_zone_hosts` (6.4) |
| Resume endpoint | (none) | client-resume.md 7.2 asks H | H (H5-5d) | 4.11 |
| Freeze during a move | 2 s pause that resumes by itself | zone-state.md 7.2: frozen, never runs on after step 5 | zone-state (S5-17) owns the protocol; H provides `Pause`/`Hold` | 4.3 |
| Per-thread DB connections | H5-3c | world-ha.md W5-5a "one connection per thread" | H (H5-3c) | settled in step5-plan.md: W5-5a is merged into H5-3c (`thread_local` `database`/`content_db`, Connector/C per-thread init); world-ha's units need nothing more |

---

## 12. Slices

Each slice leaves the server working. Slices with no shared files can be built in parallel worktrees
(`git worktree add ../step5-<id> -b phase2/step5-<id>`). "Live" means the test server at 192.0.2.10
(`hailstorm-server` container), with playprobe quest files from the client repo (`tools/playprobe.cpp --quest`;
any new probe verb needs the owner's approval, and none is needed below) and shell checks in
`utils/hosts/smoke/`.

| Id | Delivers | Needs | Side |
|---|---|---|---|
| H5-1 | Measure and guard: globals scanner, off-thread inventory, boot phase timing, memory script | - | server, tools |
| H5-2 | Thread-safe `common`: L and T classes, send buffer pool per thread, libc `_r`, opcode registration once, registry per-thread view, log and player-event settings as snapshots | H5-1 | server |
| H5-3a | Class Z core globals `thread_local` with their `extern`s; `ZonePtr`; off-thread fixes (3.9) | H5-2 | server |
| ZX | Static-zone exit: the zone closes its loop handles (stream manager, websocket, world, QueryServ) in its teardown while the loop exists; signals only set a flag; the loop is kept if handles remain (**done in wave 4**) | H5-3a | server |
| H5-3b | Function-local singletons `thread_local static` | H5-3a | server |
| H5-3c | Per-thread DB connections and wirings; Connector/C init per thread (includes world-ha's former W5-5a) | H5-3b | server |
| H5-3d | Class V data `thread_local`; 3.10's treatments on the zone side (ScriptStore snapshot, profanity, commands, saylinks) | H5-3c | server |
| H5-4a | `main()` split; one zone on a zone thread in today's process; inbox, `Exec` | H5-3d | server |
| H5-4b | `Pause`, `Hold`, `Resume`, `Abort`, `Stop` kinds; frozen `current_time`; host mode ignores `KillProcessOnDynamicShutdown` (built: section 12, H5-4b) | H5-4a | server |
| H5-4c | Per-thread log file, console hook and API; signals on the host thread; zone key and thread kind; crash record; tick page (zone-state.md 9.1); watchdog with phase marker | H5-4a, S5-2 (`#zonestate hang` for the live test) | server |
| H5-4d | Quest Lua without `os.exit`, `os.execute`, `io.popen`, `os.setlocale` | - | server |
| H5-5a | Host process: `zonehost --host --ports`, several zone threads started by a local test driver (no world host list yet), port block, teardown | H5-4b, H5-4c, H5-4d | server |
| H5-5b | TSan host run: 3 zones, headless clients, reload broadcasts, `/find`, stop and start | H5-5a | server, CI |
| H5-5c | World: `"ZoneHost"` link with H's `HsCluster` ops, host list, boot path, GM boots; live multi-zone test | H5-5b, W5-3 (envelope) | server |
| H5-5d | Host resume endpoint and `RelayedStream` | H5-5a, C5-4a (`RoF2_resume` signature) | server |
| H5-6 | Hosts under hs-node: host entries, the `ZoneHost` identity on D5-4a's 3011 listener, exit handling, `hs_process_events`. No test-server config change: D5-4b makes every one | H5-5c, D5-4a | server |
| H5-7 | Placement: tables (runtime DB, + `kRuntime`), weights, primary and backup, push to world, drain with deadline, isolation-host mechanism (manual `isolate`; S5-21 adds the automatic trigger), Cluster page | H5-6, D5-4b (its live tests run on the cut-over test server) | server, GUI |
| H5-8 | Release-aware hosts and drain-based rolling restart | H5-7, D5-2a; S5-17 for seamless drains (without it, the deadline kicks) | server |
| H5-9 | Memory: shared snapshots of V data, allocator choice; one sub-slice per item | H5-5a | server |
| H5-9m | Shared read-only map format (`mmap`), if H5-1's boot timings show maps or nav dominate | H5-1, H5-5a | server; **needed by S5-20** if so |
| H5-10 | Retire the legacy path: world's sleeping-process boot, `RebootZone`, `LauncherLink`, `eqlaunch`, Spire's launcher settings; single-zone mode as the owner decides | H5-6, H5-5c's GM boot routing, two-week run waived by owner | server |

H5-4d can land first and in parallel with everything. H5-5d runs in parallel with H5-5b and H5-5c. H5-9 sub-slices
run in parallel with H5-6 to H5-8.

### H5-1 Measure and guard

- `utils/scripts/hs_globals.py`: the objdump scan of section 3.1 over the objects `build.ninja` links into `zone`
  and `libcommon`; prints counts per class; `--check` compares with `utils/scripts/hs_globals_allow.txt` (one line
  per object: name, class, a reason) and exits 1 on an unlisted writable object or a listed one that is gone.
- `utils/scripts/hs_offthread.txt` and its check: every `EQ::Task(`, `uv_queue_work`, `std::thread`,
  `TaskScheduler`, `uv_getaddrinfo` site (and `std::jthread`, `std::async`, `uv_thread_create`, `pthread_create`, any
  `httplib::Server`/`SSLServer`) in `zone` and `common` with the globals it reads (3.9); `ContentApply`'s
  worker read and classified.
- `Zone::Bootup` phase timings (maps, water, nav, spawns, quests) logged at boot; recorded for the ten largest zones.
- `utils/scripts/hs_mem.sh`: private, shared and swapped memory per process (smaps_rollup), the plan's memory script.
- Record the baseline in this file's section 2.
- **Tests:** the script on the current build reproduces section 3.3's counts; a test object with a new global fails
  `--check`; a test file with a new `EQ::Task` fails the off-thread check; CI runs both on every build. Live:
  `hs_mem.sh` on the test server prints the zone processes; the boot timings of the ten largest zones are in this
  file.
- **Built** (branch `phase2/s5-h5-1`): `hs_globals.py` (+ `hs_globals_allow.txt`, 530 objects), `hs_offthread.py`
  (+ `hs_offthread.txt`), `hs_mem.sh`, `hs_boot_timings.sh` (`largest`, `measure`, `report`), `common/boot_phase_timer.h`
  and the phase marks in `Zone::Bootup`/`Zone::Init`, which log one `HS_BOOT_PHASES zone=.. total_ms=.. construct=..
  cfg=.. maps=.. water=.. nav=.. data=.. quests=.. spawns=.. corpses=.. objects=.. tables=.. guilds=.. post_init=..
  addons=..` line per boot after the zone's log file opens. Tests: `tests/boot_phase_timer_test.h` (unit) and
  `utils/scripts/tests/test_hs_*.py` (`python3 -m unittest discover -s utils/scripts/tests -p 'test_hs_*.py'`), in
  CI's Linux job with both checks. Deviations: the 3.3 counts are reproduced with the three corrections in 3.1; the
  allowlist keys an object by its demangled name, so a second file-scope static with the name of a listed one is not
  caught (TSan in H5-5b is the backstop); the allowlist was made from the container's RelWithDebInfo build, and CI's
  Release build has not been checked against it yet. `measure` boots a zone as `zone <short>` so that world assigns
  its port from its pool and takes it back: a zone that names its own port (`HS_BOOT_PORT`, for use without world)
  is not taken out of world's pool, yet world adds the port to the pool when the zone stops (`ZSList::Remove`), so
  world could later hand one port to two zones.

  **Boot timings** (live run at the wave 1 merge, 2026-12-13, the test host, `hs_boot_timings.sh measure` with the step 5
  build; the ten largest zones by map size, then three zones booted normally for comparison; times in ms, a cold
  boot of an empty zone with nobody in it, page cache warm from the build):

  ```
  zone/ver/inst      total_ms   map% construct      cfg     maps    water      nav     data   quests   spawns  corpses  objects   tables   guilds post_init   addons
  dragonscale/0/0       586.7    82%      0.2      1.3    424.1      0.0     56.7      4.5     20.2     64.0      0.3      1.0      8.1      0.3      0.1      5.9
  arelis/0/0            584.1    87%      0.1      0.0    445.5      0.0     64.9      3.4     22.5     35.0      0.2      0.8      5.8      0.3      0.1      5.5
  kattacastrum/0/0      386.6    74%      0.1      1.2    203.1      0.0     83.4      2.6     21.1     58.5      0.3      1.4      8.5      0.3      0.1      6.0
  emeraldjungle/0/0     335.7    82%      0.2      0.0    204.0      3.6     67.2      3.0     21.4     24.9      0.1      0.8      4.6      0.3      0.1      5.4
  postorms/0/0          319.0    69%      0.2      1.2    160.0      0.8     58.3      2.6     20.3     60.7      0.1      0.7      7.9      0.3      0.2      5.6
  overthere/0/0         272.5    66%      0.2      0.0     55.1      7.4    117.1      4.2     21.2     53.0      0.1      1.0      7.2      0.3      0.1      5.6
  timorous/0/0          246.3    72%      0.1      0.0     88.1      6.9     81.9      2.5     20.8     31.9      0.1      1.0      5.6      0.3      0.1      6.8
  skyfire/0/0           245.6    73%      0.2      1.2    119.8      0.8     58.0      3.2     20.3     28.5      0.1      1.5      5.8      0.4      0.1      5.7
  growthplane/0/0       217.9    64%      0.3      0.0     44.1      1.7     93.4      5.3     22.9     36.9      0.1      0.8      5.5      0.3      0.1      6.5
  swampofnohope/0/0     216.6    62%      0.1      0.0     55.8      0.7     77.3      3.5     20.2     44.8      0.1      0.8      7.0      0.3      0.1      5.9
  qeynos/0/0            140.6    25%      0.2      0.0     29.3      1.1      4.4      9.1     28.0     46.9      0.2      3.7      9.9      1.1      0.2      6.4
  qeynos2/0/0           115.5    15%      0.2      0.0     13.7      0.9      3.0      7.4     23.1     50.1      2.1      1.3      6.4      0.3      0.1      7.0
  qeytoqrg/0/0           97.6    30%      0.2      0.0     20.0      0.6      8.5      3.2     21.2     30.9      0.4      0.7      5.8      0.3      0.1      5.6
  ```

  The slowest boot is 0.59 s (dragonscale), and maps (with water and nav) are 62-87% of it in the large zones. By the
  4.8 rule this run does not call for H5-9m before S5-20: no zone's boot is over 1 s. A boot from saved state
  (S5-5) adds the state load on top and is measured again there. Memory (`hs_mem.sh -a`, same run, idle, nobody in):
  a zone process is 43-71 MB private (PSS 49-80 MB; a zone with its NPCs up ~70 MB, an idle sleeper ~43 MB), world
  680 MB (mostly the content registry), hs-control, login and UCS 10-20 MB each.

### H5-2 Thread-safe `common`

- `thread_local`: `current_time`, `last_time`, `dirty_inst`, `next_item_serial_number`, `guids`,
  `RoF2::NextItemInstSerialNumber`, every class T scratch buffer (29), `g_spell_table`, `send_buffer_pool`.
- `localtime`, `gmtime`, `strtok` → `_r` (16 sites).
- `RoF2::Register`'s lazy init under `std::call_once`; `RegisterAllPatches` callable from several threads.
- Content registry: a mapping cache shared by the process keyed by `(set, version, build)`; `Prepare` and
  `SwapPrepared` act on the calling thread's pins; `Now()` reads a `thread_local` pointer (content-registry.md 15).
- `EQEmuLogSys` settings as relaxed atomics; console hook per thread; `CloseFileLogs` per thread.
  `PlayerEventLogs` settings and `ScriptStore` behind atomic `shared_ptr` snapshots (3.10).
- **Tests:** `send_buffer_pool_test` under TSan: 8 threads acquire and release 100,000 times each, with the initial
  capacity at 1 so that grows happen; no reports, no leaked slot (every slot free at the end). `content_registry_test`
  new cases: two threads prepare and swap the same version at different times and each sees its own `Now()`; a
  version stays mapped while one thread still holds it; one mapping serves both (mapping count 1). A settings
  snapshot test: a reader thread calls `IsEventEnabled` while another reloads 1,000 times, under TSan. A TSan build
  of `tests` passes. Live: full quest test suite (`qtest.py`), content feed smoke, `#content apply` with an item edit
  seen by two zones; `hs_mem.sh` unchanged within 2 %.
- **Built** (branch `phase2/s5-h5-2`):
  - **Per thread:** `current_time`/`last_time` (`common/timer.cpp`), `dirty_inst`, `next_item_serial_number`,
    `guids`, `RoF2::NextItemInstSerialNumber` (`RoF2::MaxInstances` became `constexpr`), every class T scratch
    buffer (the 22 packet/string statics in `zone/` and the 7 in `common/`, plus `ItemParse`'s buffer state). The
    send buffer pool is `SendBufferPool::ForThisThread()`; the TCP write pool had the same `grow()` race and is
    `WriteReqPool::ForThisThread()` too (each request records its pool). Each per-thread TCP pool starts at 512 ×
    8 KB = 4 MB, as the process pool did: one per zone thread in a host is H5-9's to trim.
  - **libc:** `common/reentrant.h` (`hs::LocalTime`, `hs::UtcTime`, `hs::StrTok`) at all 16 sites; none of
    `localtime(`, `gmtime(`, `strtok(` is left in `common/` or `zone/`.
  - **Opcodes:** `RoF2::Register` loads the table under `std::call_once`; a failed load throws inside it, so the next
    `Register` retries as before. `RoF2::Reload` is unchanged (stop-the-world or refused: H5-3d).
  - **Registry:** pins per thread (`Registry::m_threads`), a process-wide mapping cache keyed by `(set, version,
    build)` (weak, re-validated by the manifest file's inode, size and mtime, so a version world wrote again is
    mapped again), one load at a time. `Now()` reads a `thread_local` pointer; a thread that never swapped reads the
    newest version any thread swapped to, and `Current()` there returns the same (world's apply worker relies on
    it). `ForgetThread()` drops a thread's pins; the process registry does it at thread exit. **Deviation:**
    `g_spell_table` is not `thread_local` (the `constinit` reference `spells` needs one object); it holds no state
    any more, and its test override (`SetSource`) is per thread on the process table.
  - **Log system:** the six `LogSettings` fields are `hs::Relaxed<>` (relaxed atomics that read and assign like the
    plain value, `common/relaxed_atomic.h`), `m_file_logs_enabled` is atomic. The console hook is per thread. Log
    files: the first thread to open one owns `process_log`; `StartFileLogs` on another thread opens a file of its
    own, `CloseFileLogs` closes the calling thread's (open and close are under the output mutex now). A single-zone
    process behaves as before. The GM-say hook, `origination_info` and the Discord webhooks stay process-wide
    (H5-4c).
  - **Snapshots** (`common/hs_snapshot.h`, an atomic `shared_ptr<const T>`): `PlayerEventLogs` settings
    (`GetSettings()` now returns the snapshot; `queryserv` and `world etl:settings` adapted) and `ScriptStore` (all
    of its index in one `State`, published whole by `Load`/`SetForTest`).
  - **TSan:** `-DEQEMU_SANITIZE=thread|address` in the top `CMakeLists.txt`; `utils/scripts/hs_tsan_tests.sh` builds
    `build-tsan` and runs every unit test under TSan (fails on any report), suppressions in
    `utils/scripts/tsan.supp`.
  - **Tests:** `tests/thread_safety_test.h` (both pool cases of the design, the TCP pool, per-thread clock, the `_r`
    helpers, snapshots, the player event settings reader against 1,000 reloads, log levels rewritten under readers,
    per-thread console hooks, `ScriptStore` readers against 1,000 loads) and `ContentRegistryTest::ThreadPinsTest`
    (two threads swap one version at different times and each sees its own `Now()`; one mapping serves both; two
    threads preparing at once map it once; a version stays mapped while one thread holds it; a replaced process
    fallback is retired with the full keep, not unmapped by the swap). The scanner allowlist
    has the new and reclassified objects; `hs_offthread.py` no longer counts `std::thread::id` as a thread site.
  - **Live** (for the integrator): `utils/hosts/smoke/h5_2.sh` (zone logs: each zone process logged
    `Patch [RoF2] opcodes from [` and none the load error, now `LogError`; and the item edit seen by two zones with
    the ack counted), `utils/hosts/smoke/h5_2_mem.sh record|compare`, plus the client's live smoke set and `qtest.py`.

### H5-3a Class Z core globals

- `entity_list`, `zone`, `is_zone_loaded`, `worldserver`, `parse`, `quest_manager`, `QServ`, `npc_scale_manager`
  and the rest of class Z's 106 file-scope objects become `thread_local`, with their `extern` declarations (224
  `extern` lines for the main globals alone: `grep -rnE '^\s*extern\s+(EntityList|Zone\s*\*|WorldServer|QuestParserCollection|ZoneDatabase|QueryServ|volatile bool is_zone_loaded|QuestManager)' zone | wc -l`).
  Pointer globals become `ZonePtr`. `ZonePort` moves from `ZoneConfig` into a per-zone context read by its 15 uses.
- 3.9's fixes: `CullPoints` takes the zone's map as a `shared_ptr` captured on the zone thread; `zonemap` becomes a
  `shared_ptr<const Map>`.
- **Tests:** `hs_globals.py --check`; unit tests unchanged; a test that starts two threads, each constructing its
  `EntityList` (no DB), and checks they are distinct; a debug-build test that reads `zone` on a non-zone thread and
  expects the assert. Tick time (Tracy or loop timing) on qeynos2 with 1 player and with the 300-bot load test when
  it exists: within 2 % of before, else the fallback of 4.1. Live: login, zone through 5 zones, `/find` to an NPC,
  quest tests.
- **Built** (branch `phase2/s5-h5-3a`):
  - **Zone thread:** `zone/zone_thread.{h,cpp}`: `hs::zone_thread::Mark()` (zone `main()` marks its thread first
    thing), `Check(what)`, a violation handler (default: print to stderr and abort; tests count), and
    `BasicZonePtr<T, Checked>` / `ZonePtr<T>`: constinit, trivially destructible, one pointer wide; `->`, `*`,
    `if (zone)`, `== nullptr`, `= new`, `delete` and passing as `T*` compile unchanged. Checks are on when `NDEBUG` is
    not defined or under TSan (`__SANITIZE_THREAD__`), or with `-DHS_ZONE_THREAD_CHECKS`; RelWithDebInfo (the
    container's build) has none. The constructors of `EntityList`, `WorldServer` and `QuestManager` call `Check`.
  - **Globals:** `zone/zone_globals.h` declares the core ones once (`extern thread_local`, constinit where constant
    initialized); the 131 files that had their own `extern` lines include it instead. Thread-local now:
    `entity_list`, `worldserver`, `quest_manager`, `guild_mgr` (objects); `zone`, `QServ`, `parse`, `GuildBanks`,
    `npc_scale_manager` (`ZonePtr`); `is_zone_loaded`, `numclients`, `frame_time`; the encounter maps of
    `lua_parser.cpp`; `g_scan_bench_timer`; `g_data_bucket_cache` (common); and every file-scope Hailstone Server feature
    static (housing, guild war, trophy tribute, fellowship, find locations, first use, marketplace, merc transfer,
    guild banner, server policy, session, zone links, content feed, the add-on host's graveyard and call depth,
    `ZoneLeases`' `g_zone`). `errorname` was unused and is gone; the add-on host's two tag bytes are `const` (only
    their addresses are used). `Config` stays process-wide (class H now): `ZonePort` moved out of `ZoneConfig` into
    `hs::zone_thread::Context` (`Port()`, `SetPort()`), read by its 15 uses.
  - **Scanner:** class Z not yet `thread_local` went from 105 to 38 (all function-local: H5-3b's), and
    `hs_globals.py --check` now also fails on a class Z object **at file scope** that is not `thread_local`
    (`function_local()` tells the two apart). Allowlist: `Config` Z → H, the new objects classified, three gone.
  - **Off-thread fixes (3.9):** `Zone::zonemap` is a `std::shared_ptr<const Map>` (`#reload maps` no longer leaks
    the old map); `Client::SendPathPacket` takes the map on the zone thread and hands it to the `EQ::Task`, whose
    `CullPoints(map, points)` neither reads `zone` nor logs (a log line can reach the GM-say hook, which reads the
    entity list); the answer finds the client again by entity id on the zone thread (it captured `this` before, so
    a client that left during the task was a use-after-free) and logs the culled count there. Sidecar mode runs
    httplib with an inline task queue (one request per connection), so its handlers run on the thread that booted
    the zone. `hs_offthread.txt`: both sites `ok`, 0 still to fix.
  - **Signals:** `CatchSignal` on a thread that is not the zone thread passes the signal on to it with
    `pthread_kill` (the zone and its loop are that thread's); `Shutdown()` checks `zone` for null (a sleeping zone).
    H5-4c still blocks signals in every thread and handles them on the host thread. *(Replaced by ZX: the handler
    only records the signal, and the zone thread's tick runs `Shutdown()`.)*
  - **Exit order:** a thread's `thread_local`s are destroyed before the process's statics, so `~LuaParser` (a static
    until H5-3b) no longer clears the encounter maps (it would touch destroyed maps); the maps release their luabind
    references themselves while the Lua state is still open. **H5-3b** must keep the parser alive past them, or
    move the maps into it, when the parser becomes `thread_local`.
  - **Tick time:** `zone/tick_stats.h` (`HS_TICK_STATS=<seconds>`: one `HS_TICK zone=.. ticks=.. avg_us=..
    max_us=..` line per period), committed alone first so that commit is the "before";
    `utils/hosts/smoke/h5_3a_ticks.sh ZONE BEFORE AFTER` compares the two. Measured at the wave 3 integration: qeynos2 as a static zone (`zone qeynos2:7095`) with one idle player for 7 minutes, `HS_TICK_STATS=60`: before (`f0a93e234`) 148.80 us/tick, after (step5 with wave 3 merged) 149.58 us/tick, +0.52 %: within 2 %, so 4.1's fallback is not needed. The 300-bot run is still to do when the load test exists.
  - **Tests:** `tests/zone_thread_test.h` (`ZonePtr` as a pointer, per-thread copies with 4 threads, a checked
    `ZonePtr` read on a worker is reported and names the type, a checking constructor on a worker, the port per
    thread), also under TSan; `test_hs_globals.py` (the file-scope rule, `function_local`). The design's two-thread
    `EntityList` test and the debug-build `zone` read are `zone tests:zone-threads` (`zone/cli/tests/
    cli_zone_threads.cpp`): the unit tests do not link the zone program. Its two zone threads are alive at the same
    time and wait for each other before exiting (a joined thread's stack and static TLS block are reused by the next
    thread, so threads run one after the other would see the same addresses). The cull itself is
    `hs::CullFindPath` (`zone/find_path_cull.h`, the line-of-sight test passed in), unit tested by
    `tests/find_path_cull_test.h` with a stand-in map: under 36 points the map is never read, open ground culls to
    35 keeping both ends, no sight culls nothing, a wall keeps the points either side, and the task handover (a
    `shared_ptr<const>` map dropped by the zone before the pool thread runs, the work back through `std::any`).
    TSan: this slice's suites are clean; the run still fails only in D5-2a's `ServertalkHelloTest` (heap
    use-after-free in the servertalk loopback, files this slice does not touch), to be fixed in D5-2a's code before
    TSan gates CI (fixed by D5-2aF in wave 4, hot-patch-ops.md 4.2.1: `hs_tsan_tests.sh` passes with 0 reports). Live: `utils/hosts/smoke/h5_3a.sh` (zone
    logs: per-process port in both lines, no crash line; `h5_3a_zones.quest`: five zones, then `#show proximity` on
    a spawned NPC sends a path through the task, "Too few points"); `/find` itself needs a playprobe verb, which
    needs the owner's approval, so the GM command stands in. Wave 3 integration: `h5_3a.sh` passed (5 zone
    processes, no crash line, `h5_3a_zones` 7/7) and `zone tests:zone-threads` passed (10 checks).

### ZX Static-zone exit (wave 4, a fix found in wave 3)

- **The bug:** a static zone that had a player printed `corrupted double-linked list` after `Proper zone shutdown
  complete` on SIGTERM (on the build before H5-3a too); the H5-3a build then hung until a second signal (the crash
  handler's `popen` waiting on the allocator lock the heap check held). A zone that never had a player exited
  cleanly.
- **Root cause (gdb in the container, `zone tests:zone-teardown`):** exit destroys the thread's `EQ::EventLoop` (a
  `thread_local`, freeing its `uv_loop_t`) before `worldserver`, a thread_local built before the loop (it makes the
  loop only when it connects; before H5-3a a static, destroyed after every thread_local). `~WorldServer` then closed
  its connection's timer and socket with `uv_close`/`uv_timer_stop`, which write into the freed loop (its closing
  list and timer heap). The trace before the fix: `~EventLoop`, then `~WorldServer`, then `uv_close` on a timer whose
  `loop` is the freed `m_loop`. Whether glibc notices depends on what reused that block, which is why it showed only
  after a player's session (a different heap). ASan does not see it: libuv is not instrumented.
- **A second hazard on the same path, for zone hosts:** `ReliableStreamConnectionManager` (the zone's UDP network)
  kept its `uv_udp_t` and `uv_timer_t` inside itself and only stopped them on destruction, so they stayed linked in
  the loop's handle queue as freed memory (and the port stayed bound). Harmless at exit, a heap corruption when a
  zone stops inside a live host.
- **Fix (teardown order):**
  - `zone/main.cpp`: `ZoneProcessTeardown(close_network)` (main's teardown, also callable by tests): entities, zone
    and quest parser as before; then every handle the zone owns on the loop, while the loop exists: main's tick
    timer, websocket server and stream manager (`close_network`), QueryServ, then `worldserver.Disconnect()` (new:
    drops the connection and keepalive; `Connected()` and `SendPacket` are null-safe after it). "Proper zone
    shutdown complete." is logged after all of it.
  - `CatchSignal` only stores the signal (an atomic, read and not consumed, so every zone thread of a process acts
    on it); the zone thread's next tick runs `Shutdown()`. Before, the handler ran the whole zone shutdown (saves,
    `~Zone`, two quest reloads, DB) inside the signal handler, on top of whatever the zone thread was doing (an
    allocation, a tick), and a signal during exit re-entered a torn-down process. A second signal at least 2 s
    after the first ends the process at once (`std::_Exit(128 + signal)`, no saves, a line on stderr), so a zone
    whose tick is stuck (a lock wait, a hung save) can still be stopped without SIGKILL; one sooner is taken as the
    same request delivered twice. `#shutdown confirm` calls `RequestZoneShutdown()` (a `thread_local` flag: this
    zone only): it used to delete the zone, its entities and the GM's own client inside that client's command
    handler; now the zone ends at the next tick. H5-3a's `pthread_kill` hand-over is gone (any thread may set the
    flag). H5-4c's `uv_signal` replaces this the same way.
  - `ReliableStreamConnectionManager`: its socket and timer are heap handles, `uv_close`d on detach (port released
    at once, pending sends cancelled, the close callbacks free them); sends after detach are dropped.
  - The world link closed on a loop that runs on (a zone stopping in a host): `~TCPConnection` unhooks its handle
    (`data` null, also for one `Disconnect()` already closed) so the close callback and cancelled writes' callbacks
    no longer read the destroyed connection (they read its disconnect callback and called it); the close callback
    calls a copy of that callback (it may drop the last reference to the connection); a write callback finds the
    connection through its handle. `~ServertalkClient` takes the callbacks off its connection, and its DNS lookup
    and connect callbacks still pending check a token that expires with it.
  - `EQ::EventLoop::~EventLoop` frees the `uv_loop_t` only when `uv_loop_close` succeeds; with handles still open it
    keeps it (`EventLoop::KeptLoops()` counts these), so any later close (another process's late statics) writes into
    live memory. World, login and UCS get this too.
- **Tests:** `tests/event_loop_teardown_test.h` (a stream manager destroyed on a live loop leaves it after one pass
  with its handles closing at once; an owner built before the loop closing its timer after thread exit finds the
  loop kept; an empty loop is still closed; a live and a `Disconnect()`ed TCP connection destroyed on a running loop
  call no callback and leave it empty (it segfaulted before the fix); a `ServertalkClient` destroyed with its lookup
  pending and when connected to a loopback server leaves it empty). `zone tests:zone-teardown [--no-player] [--zone Z] [--port P]` (a zone
  CLI test: boots a zone, a placeholder player comes and goes, a loopback reliable-stream client connects to a
  stream manager as main's, then `Shutdown()` and `ZoneProcessTeardown`): no handle is left open on the loop, and
  the closed ones finish leaving it empty; without `worldserver.Disconnect()` it fails with "open after the
  teardown: timer". Under gdb (`break EQ::EventLoop::~EventLoop`, `break uv_close`) no `uv_close` follows
  `~EventLoop` any more.
- **Live (for the integrator):** `utils/hosts/smoke/zx_exit.sh HOST USER PASS CHAR` runs the zone as a static zone in
  the container (`ZONE_BIN`, default `/server/bin/zone`, `qeynos2:7095`, nothing else may have qeynos2 booted) four
  times: A never had a player, B a player came and left (`zx_exit_visit.quest`), C a player is in it at SIGTERM
  (`zx_exit_stay.quest`), D the GM types `#shutdown confirm` (`zx_exit_shutdown.quest`, no signal); each passes when
  the process exits 0 within 30 s with "Proper zone shutdown complete." and no heap or crash line. Not run by this
  slice (no live runs in its build). Optional ASan
  build of the zone for the same run: `cmake -S . -B build-asan` with the flags of `hst-build-wt` plus
  `-DCMAKE_C_FLAGS/-DCMAKE_CXX_FLAGS="-fsanitize=address -fno-omit-frame-pointer"
  -DCMAKE_EXE_LINKER_FLAGS=-fsanitize=address`, `ninja -C build-asan zone`, then
  `ZONE_BIN=/src/.worktrees/<wt>/build-asan/bin/zone ZONE_ENV=ASAN_OPTIONS=detect_leaks=0`.

### H5-3b Function-local singletons

- `static` → `thread_local static` in `LuaParser::Instance()`, `RuleManager::Instance()`, `WorldContentService`,
  `ZoneEventScheduler`, `PetitionList`, `MobMovementManager::Get()`, `ZoneQuests` and the rest of class Z's
  function-local objects.
- **Tests:** `hs_globals.py --check`; unit tests; live: add-on smoke (`utils/addons/smoke/`), quest tests.
- **Built** (branch `phase2/s5-h5-3b`):
  - **Zone-only singletons** `thread_local static`: `LuaParser::Instance()`, `MobMovementManager::Get()`,
    `PetitionList`, `ZoneEventScheduler`, `ZoneQuests`, `AchievementManager`, and the Hailstone Server feature caches
    (housing's neighborhood caches, the fellowship kit list and kit spells, guild invite targets, the quest NPC cache,
    `HsSession::Answers`, `HsZoneLinks::Register`'s flag, `#questdata` tracers, the content feed's hooks, the content
    registry's `ZoneSwap`, owed packets, AA stage, reset floor and sweep time). The constructors of `LuaParser` and
    `MobMovementManager` call `hs::zone_thread::Check`.
  - **Deviation: common singletons are per zone thread, not per thread.** `RuleManager::Instance()` and
    `WorldContentService::Instance()` are in `common` and serve world, UCS, the login and query servers too, whose
    other threads (the UCS Discord thread, the content applier, the leader threads) must keep sharing one copy. Each
    returns a `thread_local` copy on a zone thread and the process's copy (`process_rules`, `process_instance`, class
    H) on any other thread. The zone-thread flag `t_zone_thread` moved from `zone/zone_thread.cpp` into
    `common/zone_thread_flag.h` (an `inline thread_local constinit bool`) so common code can read it. In the zone
    program a thread that is not a zone thread reads process rules that are never loaded (defaults). The two common
    paths that read a rule on whatever thread calls them, the crash handler (`Analytics:CrashReporting`) and the
    logger (`Logging:PrintFileFunctionAndLine`), read `RuleBAnyThread` instead: a lock-free, async-signal-safe
    process-wide copy of the bool rules (`RuleManager::s_published_bool`, class L) that `LoadRules` (all of them) and
    `SetRule` (one) publish from whichever thread loads; listed in 3.9. Found in review: before, an operator's
    `CrashReporting=false` was ignored by a crash on the lease worker or a libuv pool thread.
  - **Lua teardown:** the parser now owns the three encounter maps (`zone/lua_encounter_state.h`,
    `LuaEncounters()`; they were H5-3a's file-scope `thread_local`s), and `~LuaParser` drops them before
    `lua_close`, so their luabind references go while the state is open, whatever order a thread's `thread_local`s
    are destroyed in.
  - **Reclassified** Z → R: ten function-local `const` objects built once and only read (`AchievementManager`'s five
    `empty`s, the content registry's two `none`s, `SeedKits()::seed`, the kit domains' `CategoryTable`/`KitTable`),
    shared by every zone thread.
  - **Scanner:** `hs_globals.py --check` fails on **any** class Z object that is not `thread_local`, function-local
    ones included; class Z not yet `thread_local`: 0.
  - **Tests:** `test_hs_globals.py` (`test_class_z_must_be_thread_local`: file-scope and function-local cases);
    `zone tests:zone-threads` gained H5-3b's checks: two zone threads each have their own parser, rules, content
    service, movement manager, petitions, scheduler, quest data and achievements, none the main thread's; two
    threads that are not zone threads share the process's rules and content service; a zone thread opens a quest Lua
    state (`ReloadQuests`, as `main()` does before a zone boots), leaves an encounter event with a live Lua
    reference in it and ends cleanly. Unit test `RulesAnyThreadTest`: a bool rule set on a zone thread's copy is seen by
    `RuleBAnyThread` on other threads while their `RuleB` keeps the process copy.
  - **Live** (for the integrator): `utils/hosts/smoke/h5_3b.sh` with `h5_3b.quest` (rules, `#reload rules`,
    `#reload quest`, a spawned NPC, in two zone processes; zone logs without a crash or Lua panic; `zone
    tests:zone-threads` with `ZONE_BIN`), the add-on smoke, the live smoke set, `qtest.py`, and the tick time against
    the step5 build before this slice with `h5_3a_ticks.sh` (2 % limit; the rule reads now test a thread-local flag
    first).

### H5-3c DB connections

- `database` and `content_db` `thread_local`; the 13 wirings split into zone and host wirings (4.6); `EQEmuLogSys`,
  `PlayerEventLogs` and `DatabaseUpdate` get their own connections from the host part; `mysql_library_init` in the
  host part; `mysql_thread_init`/`mysql_thread_end` per zone thread.
- **Tests:** two threads each construct a `ZoneDatabase` against the test DB at the same moment (100 rounds, TSan);
  each runs a query on its own connection (`SELECT CONNECTION_ID()` differs). Live: login, zone through 5 zones, feed
  smoke, player event logs written.
- **Built** (branch `phase2/s5-h5-3c`; includes world-ha.md's former W5-5a):
  - **Connector/C:** `hs::db::LibraryInit()` (`mysql_library_init` once, `std::call_once`) and `hs::db::ThreadInit()`
    (`mysql_thread_init` the first time on a thread, and a `thread_local` guard that runs `mysql_thread_end` when the
    thread ends) in `common/dbcore.{h,cpp}`. `DBcore`'s constructor calls `ThreadInit` (so `LibraryInit`) before
    its `mysql_init`, so every thread that makes a connection is covered, the lease worker's included; the guard
    is made before the thread's first `DBcore`, so a thread's `thread_local` connections close before its
    `mysql_thread_end`. That holds for `thread_local` connections only: connections with static storage (the host's
    `HostConnections`, world's, ucs's and loginserver's globals) are destroyed after the main thread's
    `thread_local`s, so the main thread's guard skips `mysql_thread_end` (`hs::db::ThreadEndsAtExit()` is false
    there; the process's exit frees that state) and no connection ever closes after its thread's end. Zone `main()`
    calls both right after `Mark()`.
  - **Zone thread:** `thread_local ZoneDatabase database, content_db` (`zone/zonedb.{h,cpp}`; the constructor checks
    the zone thread). `zone/zone_db.{h,cpp}`: `ThreadStart()` (the per-thread init, then both objects made first, so
    they outlive every other per-zone object of the thread) and `ConnectZone(config)` (main's connect code: its own
    content connection with a content server, else `content_db` on `database`'s session and mutex).
    `ApplyUnitOptions(unit_mode)`: with `Hailstorm:UnitMode` 1 or more, `DBcoreOptions::ZoneUnits()` on the calling
    thread's `database` and its init command run now (W5-5b's lock wait of 2 s; `content_db` shares it when it
    shares the session). `ConnectZone` cannot do it, as the thread's rules load through the connection it makes:
    every zone thread calls it once its rules are loaded (`main()` does for its zone; **H5-4a** must for each zone
    thread of a host).
  - **Host part:** `ConnectHost(config)`, `Host()`, `HostContent()`, `PingHost()` (on the interserver timer beside
    the zone's pings): a function-local static made in `main()` after the log system and before `PlayerEventLogs`
    and the script store are first used, so it outlives them and closes cleanly at exit. Host wirings:
    `EQEmuLogSys`, `PlayerEventLogs`, `DatabaseUpdate::RefuseWhenBehind`, the profanity list's boot load and its
    world-message reload (`ServerOP_RefreshCensorship`), and **`ScriptStore::Load`** at boot and in every
    `QuestParserCollection::ReloadQuests` (`HostContent()`, the H5-2 note; it was listed under H5-3d, and is done
    here because the zone's `content_db` is now per thread). `ScriptStore::LoadedFrom()` says which connection the
    snapshot reads through (tests). Zone wirings, unchanged: rules, `SkillCaps`, `guild_mgr`, `EvolvingItemsManager`
    (2), `WorldContentService` (2), `ZoneEventScheduler`, `SayLinkEngine`, and the `#profanity` edits (a GM's
    action, in its unit). `SkillCaps`, `EvolvingItemsManager` and `SayLinkEngine` are still process-wide (class V)
    and so hold the zone thread's connection: right with one zone thread; **H5-3d** makes them `thread_local`
    before a second zone thread exists.
  - **Deviation (connection count):** no separate logs connection yet. `EQEmuLogSys` and `PlayerEventLogs` use the
    host connection: in a zone they only read and write their settings (player events are written by world), and
    there is no host logging thread before H5-4c. So a single-zone process holds 2 sessions (zone and host; 3 with a
    content server), not 3, while the test server's `max_connections` may still be the default 151 until D5-9's DB
    restart. The logs connection comes with the logging thread. `ConnectHost` warns at boot when the server's
    sessions reach 80 % of `max_connections` (4.6's deploy note).
  - **Tests:** `tests/dbcore_thread_test.h`: `DbcoreThreadTest` (no DB; also under TSan): `LibraryInit` once;
    `ThreadInit` runs init once per thread and end at thread exit, and a `DBcore` inits its thread; 100 rounds of
    two threads constructing a connection object at the same moment (and one of 8), each its own handle; a
    `thread_local` connection is one per thread and is destroyed before its thread's `mysql_thread_end`.
    `DbcoreThreadLiveTest` (`HS_TEST_DB=1`): 100 rounds of two threads constructing and connecting at the same
    moment, `SELECT CONNECTION_ID()` differs every round; `thread_local` connections on two live threads differ from
    each other and the main thread's, and a `SetMySQL` sibling is on its thread's session. The design's
    `ZoneDatabase` case is in `zone tests:zone-threads` (the unit tests do not link the zone program): two zone
    threads, alive at once, `ConnectZone` at the same moment; own objects and sessions (not each other's, the main
    thread's or the host's), `content_db` on its thread's session, one host object, `mysql_thread_init`/`_end` per
    thread; `ApplyUnitOptions(1)` on one thread gives its session `innodb_lock_wait_timeout` 2 (and its shared
    `content_db`), `ApplyUnitOptions(0)` on the other leaves it at the host's value; and a zone thread's
    `QuestParserCollection::ReloadQuests` loads the store through `HostContent()`, not its own connections (the main
    thread first loads it through its own `database`, so the check fails unless that reload moved it).
    `DbcoreThreadTest::MainThreadTest`: the main thread's guard skips `mysql_thread_end`, other threads' run it.
  - **Live** (for the integrator): `utils/hosts/smoke/h5_3c_db_threads.sh WORKTREE` (`DbcoreThreadLiveTest`;
    `TSAN=1` also runs the TSan build with it); `utils/hosts/smoke/h5_3c.sh` with `h5_3c.quest` (zone logs: both
    connection lines and no failure; `zone tests:zone-threads` with `ZONE_BIN`; five zones, `#reload quest`,
    `#reload logs`, rules, a spawned NPC; with `SQL`: player event rows for the character and the DB user's
    sessions under 80 % of `max_connections`), plus the content feed smoke, the live smoke set and `qtest.py`.

### H5-3d Class V data and the zone side of 3.10

- Class V `thread_local`; the zone side of 3.10: `ReloadQuests` takes the host's `ScriptStore` snapshot; profanity,
  commands and opcodes reloads routed to the host part (in single-zone mode the host part is the same process);
  saylink cache `thread_local`.
  - The `ScriptStore` snapshot (built in H5-2) keeps the `Database*` its `Load` was given and reads script bodies
    through it from every reader thread. So `Load` must get the host's connection, owned by the host part and
    alive while any zone thread runs, never a zone thread's own: a zone's connection would dangle in the other zones'
    snapshot once that zone ends. No second zone thread may call `Load` before this is in. **Done in H5-3c**
    (`Load(hs::zone_db::HostContent())` at boot and in `ReloadQuests`); H5-3d still makes the reload take the
    host's snapshot instead of loading on each zone thread.
- **Tests:** `hs_globals.py --check`; live: `#reloadquests`, `#reload commands`, `#reload logs`, a profanity edit
  and a saylink click, each seen working in game.
- **Built** (branch `phase2/s5-h5-3d`):
  - **Class V per zone thread.** Zone-only: `TaskManager::Instance()` (`thread_local static`), `title_manager`,
    `tribute_list`, `npcCorpseDecayTimes`, `Horse::horse_types` (`thread_local`). Common (serve world and the other
    programs too): `SkillCaps`, `EvolvingItemsManager` and `ZoneStore` use H5-3b's pattern (a `thread_local`
    `zone_instance` on a zone thread, the `process_instance`, class H, elsewhere); `skill_max_level` became
    `SkillCaps::m_max_level`, so it follows its instance. The saylink cache and its connection (`g_cached_saylinks`,
    `s_database`) are one `SaylinkState` per zone thread the same way (`SayLinkEngine::GetDatabase()` for tests).
    `npc_scale_manager` was already a `thread_local` `ZonePtr` (H5-3a). Each zone thread's copy holds its own
    connections (4.6's rule; H5-3c's note on these three is closed).
  - **Reclassified** V → R: `Bot::spell_casting_chances` (loaded once in `main()` before any zone, never reloaded:
    the host's part, 4.2's table; **H5-4a** keeps the load in the host part), `default_permissions` and
    `default_rank_names` (never written), `skill_cap_max_level` (set at static initialisation only).
  - **Deviation: the command tables are class V, not S.** `commandlist`, `commandaliases`, `command_delete_list`,
    `commands_map`, `command_subsettings`, `command_count`, `command_dispatch` and the bot command tables are
    `thread_local`: `command_init` builds the calling zone thread's, and `#reload commands` rebuilds only that
    zone's, as each zone process does today. No zone pauses for it (3.10 had "S, applied with every zone paused",
    which needs H5-4b's pause); the cost is one set of a few hundred records per zone. **Also per zone thread:**
    the client opcode handler tables `ConnectedOpcodes` (13.5 KB) and `ConnectingOpcodes`, which 3.3 counted as R:
    `MapOpcodes` refills them on every quest reload and a zone's quests clear entries (`eq.clear_opcode`), so they are
    per-zone state.
  - **Host-shared reloads** (`zone/host_shared.{h,cpp}`, on `hs::SharedReload`, `common/hs_shared_reload.h`): one
    reload serves every request that arrived before it began; a caller returns after a reload that began after it
    asked, so N zones asking together cost one or two reloads. The arrival counter is the deduplication, so no
    `(type, reload_at_unix)` key is needed and the same path serves world's broadcasts, a zone boot and a hot reload.
    `QuestStore()`: `QuestParserCollection::ReloadQuests` and `main()` ask the host for a store load (on
    `HostContent()`) and then read the snapshot it published (**deviation:** a zone's reload still asks for a load
    rather than only taking the current snapshot, so a zone booted later sees quest_scripts edits as a zone process
    does today; concurrent asks are coalesced). **Per-zone view (review):** after the load the zone pins the
    snapshot (`ScriptStore::Pin`, a `thread_local` per zone thread) and reads that index until its own next reload,
    so a local `#reloadquests` or a zone boot elsewhere on the host does not change which scripts this zone finds
    (new, removed or re-attached scripts). A body is still read from `quest_scripts` by path when the parser first
    loads it, as a zone process does today without a reload; pinning bodies by checksum is not done (quest-data.md
    risk 11's per-version map would). `LogSettings()`: world's `Logs` reload and `#lootsim`'s restore.
    `ProfanityList()`: `ServerOP_RefreshCensorship` and the boot load. `Opcodes()`: `#reload opcodes` runs
    `ReloadAllPatches` only while `hs::zone_thread::LiveZoneThreads()` is 1 (a count `Mark` keeps, dropped at thread
    exit); with more it is refused with a log line and a GM message (3.4), until H5-4b's pause could allow it. The
    check and the rewrite run under one mutex that `Mark(true)` also takes (`hs::zone_thread::RunAsSoleZoneThread`),
    so no zone thread can start between them; **H5-4a** must `Mark()` a zone thread before it reads any packet.
    Until H5-4a the host's part runs on the calling zone thread under the reload's mutex, on the host connections.
  - **Profanity list** (`common/profanity_manager.cpp`): an `hs::Snapshot<std::list<std::string>>` (S); edits and
    loads build a new list under one writer mutex and publish it; readers (`RedactMessage`,
    `ContainsCensoredLanguage`, `IsCensorshipActive`) hold the list they took. `GetProfanityList()` returns the
    `shared_ptr` (the `#profanity list` caller holds it). The originator flag is an atomic exchange. A load runs its
    `SELECT` and its publish under the writer mutex (review: an edit on another zone thread between them was lost),
    and an edit stores the lowercased word, escaped (`Strings::Escape`; it was raw GM input in SQL before).
  - **Scanner:** `hs_globals.py --check` fails on a class V object that is not `thread_local` (as for Z);
    `test_hs_globals.py` `test_class_v_must_be_thread_local`. Class V not yet `thread_local`: 0.
  - **Tests:** `tests/host_shared_test.h` (`HostSharedTest`, no DB, also under TSan): `SharedReload` with 8 threads ×
    200 requests (every call served by a run that began after it, runs + coalesced = requests, fewer runs than
    requests), a lone caller, a throwing run; the profanity snapshot with 4 readers redacting while 1,000 lists are
    published (no torn list), redaction as before; `SkillCaps`, `EvolvingItemsManager`, `ZoneStore` and the saylink
    connection per zone thread (two zone threads alive at once, own copies; plain threads share the process's).
    `zone tests:zone-threads` gained H5-3d's checks: two zone threads each have their own skill caps, evolving items,
    zone store, tasks, titles, corpse decay times, command tables (built by their own `command_init`), opcode handler
    tables (their own `MapOpcodes`) and saylink connection; the live zone thread count; both ask for the quest store,
    log settings and profanity list at once and are served, the store on `HostContent()`; an opcode reload refused
    while a second zone thread runs and run once it ended. After review: a zone thread's quest reload pins the store
    for that zone; one zone thread makes a silent saylink and resolves its id to the phrase there (what a click
    runs); a profanity edit on one zone thread (a word with a quote, stored lowercased) is redacted by another at once
    and no longer after the delete. `HostSharedTest` (9 tests) adds `ScriptStorePinTest` and
    `SoleZoneThreadRewriteTest` (a second zone thread's `Mark()` waits for a sole-thread rewrite; refused with two).
  - **TSan gate** (`hs_tsan_tests.sh`): 1207 tests, 0 reports. It found S5-8's `ZoneStateLuaTest` destroying a
    `LuaCapture` after `lua_close` of its state (a heap-use-after-free in `luaL_unref`, 6 tests); the test now
    drops the capture first. `zone_state/zone_globals.list` follows the reclassification.
  - **Live** (for the integrator): `utils/hosts/smoke/h5_3d.sh` with `h5_3d.quest` (`ZONE_BIN` for `zone
    tests:zone-threads`, `ZONE_LOGS` for the crash, refusal and profanity reload lines), plus the live smoke set, the
    add-on smoke, `qtest.py`, both scanners and the TSan gate (`hs_tsan_tests.sh`). Not covered in game: a real
    saylink click and seeing a redacted line (playprobe has no saylink click, and the sender is never sent its own
    say or shout); both need a playprobe change (hailstone-client, owner's approval), so `zone tests:zone-threads`
    checks them on two zone threads with the database instead.

### H5-4a The zone on a zone thread

- Split `main()` into host and zone parts (4.2), including the split teardown. The main thread becomes the host
  thread; one zone thread runs the zone. The inbox and `Exec`. The zone thread runs `hs::zone_db::ConnectZone`,
  loads its rules, then `hs::zone_db::ApplyUnitOptions(RuleI(Hailstorm, UnitMode))` (H5-3c: the unit options are
  the thread's own, not set by `ConnectZone`).
- **Tests:** `zone_thread_test`: inbox order, full inbox refuses, `Exec` runs at the boundary. Live: Spire launches
  the new binary unchanged; zone through 5 zones; `#zone` shutdown of an empty zone ends its process (as today);
  quest test suite.
- **Built** (branch `phase2/s5-h5-4a`):
  - **`main()` split** (`zone/main.cpp`). The main thread is the host thread: `mysql_library_init`, platform, log
    defaults, crash handler, `PathManager`, the config, the command line (`ZoneStart`: zone, instance, port, launcher
    names), `ConnectHost`, **the host's rules** (below), `EQ::InitializeDynamicLookups`, the log system (DB settings,
    file log, GMSay hook), `PlayerEventLogs`, the migration check (`RefuseWhenBehind`), signals, the quest script store
    and the plugin check, the content registry's `SetBuild`/`OpenCurrent`, the profanity list and the bots' casting
    chances. Then it starts the zone with `hs::zone_thread::Runner` and waits on its reports until the zone ends; its
    teardown (`safe_delete(Config)`, its log file) runs after the zone thread is joined, and the zone thread's exit
    code is the process's. `ZoneThreadMain` (the zone thread) marks itself first (`Mark()`, before it reads any shared
    table or packet: H5-3d's `RunAsSoleZoneThread` counts it), `ThreadStart`, `ConnectZone`, its rules, then
    `ApplyUnitOptions(RuleI(Hailstorm, UnitMode))` (H5-3c), and the rest of today's zone part in today's order: its
    pin on the registry version the host opened (`Prepare` + `SwapPrepared` on the thread, zone-hosts.md 4.8; the host
    thread drops its own boot pin with `ForgetThread()` right after `OpenCurrent`, so it holds no version for the
    life of the process: the zone thread's `Current()` and the host's `Now()` fall back to the newest swap), class V
    loads, `MapOpcodes`, `command_init`, the parser, the world link, `Zone::Bootup`, its own `EQStreamIdentifier`
    (`RegisterAllPatches` loads the opcode file once, `std::call_once`), the loop and `ZoneProcessTeardown` (which no
    longer deletes `Config`). A `return 1` of the zone part is a boot failure the host logs and exits with. An
    exception that escapes the zone part is not caught by the runner: `std::terminate` at the throw site, so the
    crash handler runs on the zone thread with the stack intact (backtrace, `[Crash]` lines, crash report), as when
    the zone part ran on the main thread; catching it would unwind `ZoneThreadMain`'s locals outside
    `ZoneProcessTeardown`'s order. Only `Exec` functions are caught. `Runner::Start` marks the runner started before
    `pthread_create` (an atomic, reset on failure), so a zone thread that posts to its own runner at once is never
    refused.
  - **Inbox and `Exec`** (`common/hs_inbox.h`: `hs::Inbox<T>`, bounded, multi-producer, `Drain` for the tick
    boundary, `WaitPop` for the host, `Close`, a wake hook; `zone/zone_thread_runner.{h,cpp}`: `Runner`, `Command`,
    `Report`). 64 commands; a full inbox refuses (`Exec` returns 0, "busy"). The loop runs
    `hs::zone_thread::RunInboxAtBoundary()` at phase 2 (after `Timer::SetCurrentTime`, before the tick's unit and
    anything of the zone). Reports to the host's inbox: `started{port, zone}` (once the zone booted or entered sleep
    mode), `boot_failed{code, reason}`, `exec_done{id, code, result}` (a throw is `kExecThrew` with `what()`), and
    `stopped{code}`. Reports are never refused (each command gives one). When the zone part returns, the command inbox
    closes: queued commands are answered `kExecNotRun`, later ones refused. The thread has an 8 MB stack
    (`pthread_attr_setstacksize`) and is named `z:<zone>` (`NameThisThread`; `Zone::Bootup` renames it after the zone
    it booted; the main thread keeps the process's name for `ps` and `pgrep`).
  - **Deviation: the host's rules.** The host part reads rules (the migration check's `Bots:Enabled`, the content
    build hash's item rules, the player event timers, the casting chances' gate, the inventory lookups), and on the
    host thread `RuleManager::Instance()` is the process copy, which nothing loaded before (H5-3b: "the zone program
    never loads it"). So the host loads the same rule set into the process copy from `Host()`. Threads that are not
    zone threads (the lease worker, libuv pool threads) now read the configured rules instead of the defaults. A
    zone's `#reload rules` reloads its own copy only; the process copy keeps its boot values (host work reads it
    only at start).
  - **Deviation: no `uv_async_t` wake.** The 32 ms tick timer runs in every state, sleep mode included, so a command
    waits one tick at most; a wake would only run an empty callback. `Inbox::SetWake` is there for H5-4b, should a
    paused zone need one.
  - **Deviation: zone-thread rows of 4.2's table.** `MapOpcodes`, `command_init` and `bot_command_init` stay on the
    zone thread (class V since H5-3d, not host tables); `RegisterAllPatches` runs per zone thread into its own
    identifier. Console commands (`zone benchmark:...`) and test commands run on the zone thread (they use its
    connections), now after the host part, so after the migration check (before, a console command ran before it).
  - **Also:** `Zone::GMSayHookCallBackProcess` returns on a thread that is not a zone thread (a host-thread log line
    would otherwise reach a per-zone entity list: a violation in debug builds, a stray empty list in release).
    `BotDatabase::LoadBotSpellCastingChances(Database&)` is static and takes the host's connection. The crash dump's
    gdb runs `thread apply all bt` (`common/crash.cpp`): the crashing zone thread is no longer thread 1, which gdb
    selects on attach. Log files: the host keeps the process file (`zone/zone_<pid>.log`, its own and the zone's
    lines before `Bootup`), the zone thread writes its zone's file from `Bootup` on as before (a per-thread file,
    H5-2); the crash log's name uses the process file name until H5-4c's zone key.
  - **Tests:** `ZoneThreadTest` (no DB, also under TSan): `InboxOrderTest` (one producer's order; four producers,
    1,000 posts each, each one's own order kept), `InboxFullRefusesTest` (64 taken, the 65th refused, forced taken,
    closed refuses all and hands back the queue, the wake per post), `ExecAtBoundaryTest` (ten `Exec`s from the host
    run on the zone thread, never inside a tick, in order, ids and results back; a throw reported; started with its
    port, stopped with the body's code; refused after the end; 8 MB stack; thread name `z:boundary`),
    `FullZoneInboxBusyTest` (a zone in a long tick: 64 taken, the 65th busy, all 64 run in order after),
    `EndAnswersQueuedTest` (a zone part that returns before `started` is `boot_failed` with its code; its queued
    commands `not run`, never run), `SelfPostAtStartTest` (50 rounds: the zone thread and a thread it starts `Exec`
    on their own runner as their first act, never refused), `BodyThrowTerminatesTest` (in a forked child, skipped
    under sanitizers: a throw out of the body ends the process with SIGABRT, not exit code 1).
    `zone tests:zone-thread-start` (`zone/cli/tests/cli_zone_thread_start.cpp`, with
    the DB): the test command runs on a Runner thread that is not the main thread, marked, the one live zone thread,
    8 MB stack; its own session, not the host's; the session's lock wait is 2 s with `Hailstorm:UnitMode` 1 or more
    and the host's without; its own rules on the host's rule set; the registry version the host opened, the zone
    thread the only pin holder (`ThreadCount() == 1`); an `Exec`
    from another thread runs on it at its boundary. Unit tests 1305/1305; TSan gate (`hs_tsan_tests.sh`) 1305 tests,
    0 reports; `hs_globals.py --check` and `hs_offthread.py --check` pass (the zone thread's start and the test's
    threads listed).
  - **Live** (for the integrator): `utils/hosts/smoke/h5_4a.sh` with `h5_4a.quest` and `h5_4a_shutdown.quest`
    (`zone tests:zone-thread-start`, `zone-threads` and `zone-teardown` in the container; five zonings, `#reload
    quest`, rules, a spawned NPC; every zone process has a `z:<zone>` thread; `#zoneshutdown zone qcat` of the empty
    zone ends its process; with `ZONE_LOGS`, no crash and no failed zone thread start), plus `zx_exit.sh` (SIGTERM and
    `#shutdown` on the threaded path), the live smoke set, the add-on smoke, `qtest.py`, both scanners and the TSan
    gate.

### H5-4b Pause, hold and stop

- `Pause{deadline_ms}` with the epoch check at the deadline, `Hold`, `Resume`, `Abort`, the paused world message
  queue, `Stop` kinds, frozen `current_time`; in host mode the zone thread always ends after `Zone::Shutdown`.
- **Tests:** `zone_thread_test`: world messages queued in pause are handled in order after resume; a pause past its
  deadline with its own epoch resumes; a pause past its deadline after a (test) epoch take turns into a hold and the
  zone never ticks again (tick counter unchanged after 15 s); a hold ignores `Resume` and ends only with
  `Stop{moved_out}` or `Abort`; a 1 s `Timer` started before a 2 s pause fires 1 s after resume; a zone booted with
  `KillProcessOnDynamicShutdown` false ends its thread in host mode and frees its slot and port.
- **Built** (branch `phase2/s5-h5-4b`):
  - **Commands** (`zone/zone_thread_runner.{h,cpp}`): `Pause{deadline_ms}`, `Resume`, `Hold{epoch}`,
    `Abort{epoch}`, `Stop{idle|shutdown|moved_out|abandon}` beside `Exec`, run at the tick boundary in posting order.
    Each answers `done{id, code, why}` (accepted, or refused with the reason). The state reports are `held{epoch,
    command|deadline}`, `resumed{command|timeout|abort, frozen ms}`, `pause_wait` (below) and `stopped{code, kind,
    port}`. Rules: a pause without a deadline uses `DefaultMaxPauseMs()` (750, `zone_host.max_pause_ms` once H5-5a reads
    it); a second pause sets a new deadline. A hold refuses `Resume`, `Pause` and the saving stops (`idle`,
    `shutdown`), because its players belong to the new owner. `Abort` of a hold must name the held epoch (or 0), and
    it ends in `Stop{abandon}`. `Stop{moved_out}` is refused without a hold.
  - **The deadline** (`Runner::CheckPauseDeadline`, after each boundary's commands): the owner check
    (`SetOwnerCheck`, a function S5-13 sets to read its `hs_zone_owner` row) gives the owner's epoch. Higher than the
    zone's own (`SetEpoch`): the pause becomes a hold (`held{deadline}`). Otherwise it resumes (`resumed{timeout}`).
    With no check set (before S5-13 there is no owner table) the zone owns itself and resumes. **Addition:** an owner
    that cannot be read keeps the zone paused, reported once (`pause_wait`), and is read again every
    `kOwnerRetryMs` (1 s). Resuming on an unread owner could run a zone on two hosts; holding on one could freeze a
    zone that still owns itself.
  - **Frozen time and the tick** (`hs::zone_thread::BeginTick`, the zone loop's phases 1-3): no
    `Timer::SetCurrentTime` while frozen. A thaw calls the new `Timer::ThawCurrentTime()`, which moves the thread's
    `last_time` to now, so `current_time` goes on from the value it stopped at (an offset that is never stored). A
    frozen tick skips phases 4-7 and runs only phase 8 (QueryServ, DB pings, tick stats). The DB pings go by the
    steady clock (every `INTERSERVER_TIMER`), not a game `Timer`, so a long hold still keeps its connections alive;
    the who-list update keeps its game `Timer` and runs only in a tick that runs (a frozen zone tells world nothing of
    its players). The loop's `frame_time`
    (mob movement) also skips the pause. `GameTicks()` counts the ticks that ran.
  - **Held input** (`zone/zone_paused_queue.h`): `WorldServer::HandleMessage` keeps every message except keepalives
    while frozen, and keeps later ones behind anything already held, so the order of arrival is kept. Phase 5 replays
    them after a resume (`ReplayPaused`), before `worldserver.Process()`. `TakePaused()` is for S5-17's forward. The
    zone's WebSocket API does the same (`WebsocketServer::SetHoldGate`/`ReplayHeld`): a request to a frozen zone is
    answered after the resume, and a connection that closes drops its own held requests. Both are bounded, since a
    freeze may last (a hold until its `Stop` or `Abort`, a `pause_wait`): world messages at
    `kMaxPausedWorldMessages` (8192) or `kMaxPausedWorldBytes` (32 MiB), beyond which a message is dropped and logged
    (the first and every 1024th); API requests at 1024 in all, 64 per connection and 8 MiB, beyond which a request is
    answered at once with a `Busy` error. A connection that has not logged in is answered at once (its `login`, or
    `Not logged in`, runs nothing of the game), so it can never fill the queue. The sidecar API
    (`sidecar:serve-http`) is a process of its own with no zone in it, so it has nothing to hold.
  - **Stop and the end of the thread** (`EndZoneThread`, `zone/main.cpp`): `idle` runs `Zone::Shutdown()` as the empty
    timer does; `shutdown` runs the global `Shutdown()` (saves and kicks). `moved_out` and `abandon` run
    `Zone::Shutdown(true)` with `hs::zone_thread::SavesOnTeardown()` false, so there are no client saves or kicks and
    no zone state save. `~Client` reads `hs::zone_thread::Teardown()` (`TeardownPolicyFor(state, stop)`): `saves`
    (false on `moved_out` and `abandon`) gates the final `Save` and the parcel coins' return (`DoParcelCancel`, which
    saves the currency); `handed_off` (`moved_out`, or `abandon` from a hold: a signal while held, or `Abort{epoch}` of
    a hold, when the target already owns the players, zone-state.md 7.2 step 5 and 7.4) also skips everything that
    tells world or the DB the player left: group leave, guild offline, the who-list removal, trader and buyer end, the
    poison clear, and the lease release or transit (the lease moved with the player, world-ha.md 5.5). An `abandon` of
    a zone that was not held (running or paused) only skips the saves. A signal (or `#shutdown`) that finds the zone
    frozen first runs `SettleFrozenForSignal()`: the commands already in the inbox run (a queued `Hold` or `Stop`
    counts, a queued `Resume` makes it run), and a zone still paused reads its owner as the deadline does. Held (by a
    queued `Hold`, or an owner epoch higher than its own: `held{signal}`), it ends `abandon`, handed off. Still its own
    owner, or no owner check, it runs the saving `Shutdown()` (the zone still owns its players). An owner that cannot
    be read also takes the saving `Shutdown()`, with a warning: it must end, its saves are fenced by their leases, and
    an abandon would lose the progress of players it may still own. `Zone::Shutdown` ends the loop when `EndsThreadAfterShutdown(rule)` is true: the rule, host mode
    (`SetHostMode`, which H5-5a's `--host` sets; single-zone mode keeps the rule) or a stop asked for. The stopped
    report carries the kind (`NoteEndKind`: `idle` from the empty timer, `shutdown` from a signal or `#shutdown`) and
    the zone's last port (`NotePort`), so the host can free the port and the slot (the pool itself is H5-5a's).
  - **Deviation: the EQ clock.** The time of day (`zone->zone_time`) is world's clock, kept from real time and synced
    by world for every zone, so a pause does not shift it. While frozen the zone sends no time and runs nothing that
    reads it, so it does not move for the players. Shifting it would put one zone out of step with world and every
    other zone. "Frozen time" is `current_time`: every game `Timer`, the tick and the quest timers.
  - **Open for S5-17:** which other teardown side effects (an add-on's unload hook, bots' and mercs' depop saves)
    must also stay quiet on `moved_out`. This slice covers the client and the zone's own saves.
  - **Test tool:** `#zonestate pause [ms] [moved]` (`ZoneState:AllowFaultCommands`) posts `Pause` to the zone's own
    runner. Nothing reads a packet while the zone is frozen, so the pause ends at its deadline. One boundary after the
    resume the zone checks itself and tells the GM `zonestate pause: PASS|FAIL (...)`: no game tick while frozen, the
    clock still, a 1 s `Timer` started at the freeze still has its time, no HP changed. `moved` sets a test owner check
    that answers epoch + 1, so the deadline holds.
  - **Tests:** `ZoneThreadTest`: `PausedQueueTest`, `ThawCurrentTimeTest`, `PausedWorldMessagesInOrderTest` (messages
    held in a pause are handled after the resume in order, one arriving with the resume goes behind them, no game tick
    while paused), `PauseDeadlineOwnEpochResumesTest` (with and without an owner check),
    `PauseDeadlineEpochTakenHoldsTest` (a fake clock: a test epoch take turns the pause into a hold; the tick counter is
    unchanged after 15 s on the zone's clock; `Resume`, `Pause`, `Stop{shutdown|idle}` refused; `Stop{moved_out}` ends
    it with no save and its port in the report), `PauseOwnerUnreadableWaitsTest`, `HoldEndsOnlyWithStopOrAbortTest`
    (`Resume` and a stale `Abort` refused; the matching `Abort` ends `abandon`, never resumed),
    `AbortOfPauseResumesTest`, `TimerFrozenDuringPauseTest` (a 1 s `Timer` started before a 2 s pause fires 0.9-1.3 s
    after the resume), `HostModeEndsAfterShutdownTest` (the empty timer with the rule false: host mode ends the thread,
    single-zone mode sleeps until a `Stop{idle}`; the stopped report has `idle` and the port), `TeardownPolicyTest`
    (the `saves`/`handed_off` table), `AbandonedHoldHandsOffTest` (a hold ended by `Abort`, by a signal's `StopSelf`
    or by `Stop{abandon}` hands off; a paused or running zone's `abandon` only skips the save),
    `SignalWhileFrozenTest` (running, a queued `Hold`, a queued `Resume`, an owner epoch taken, the same epoch, no
    check, an unreadable owner), `PausedQueueBoundTest`. Unit tests 1341/1341; TSan gate (`hs_tsan_tests.sh`) 1341
    tests, 0 reports; `hs_globals.py --check` (the two host-wide
    settings listed, class R) and `hs_offthread.py --check` pass.
  - **Live** (for the integrator): `utils/hosts/smoke/h5_4b.sh` with `h5_4b.quest` (a pause during combat in qeynos2,
    4 s then 1.5 s, each `PASS`, and the fight goes on) and `h5_4b_hold.quest` (`pause 1000 moved` in qcat: held at the
    deadline, still held 15 s later; `kill -TERM` ends it `abandon` with no save and no kick).

### H5-4c Logging, signals, crash key, watchdog

- Per-thread log file and console hook, API `set_logging_level` host-scoped; signals blocked before any thread and
  handled by `uv_signal` on the host thread; zone key and thread kind for the breadcrumb; the watchdog with the phase
  marker (`DBcore` and `LuaParser` set it).
- **Tests:** a log hook test: two threads set their own hooks and each receives only its own lines. A watchdog test
  with a fake zone stuck in `game` (abort path stubbed) and one stuck in `db` (alert only). Live: `kill -TERM` the
  process: the zone saves and exits cleanly; `kill -SEGV` writes a crash record naming the zone and thread kind
  `zone`; a test-rule hang in a DB call is reported as `zone.db_stall`, not aborted at 60 s; `#zonestate hang` (S5-2, with
  `ZoneState:AllowFaultCommands` on) spins the zone in game code and the process aborts at 60 s with a crash record
  naming the zone; quest test suite.
- **Built** (branch `phase2/s5-h5-4c`). Behaviour changes on purpose (step5-plan.md section 2, row 29; owner answer
  4.3): a zone process whose zone ends no tick for 60 s aborts.
  - **Watchdog and phase marker** (`common/hs_zone_watch.{h,cpp}`): the host gives each zone thread a `ZoneWatch`
    (tick start, tick end, phase: atomics, mirrored into the zone's tick page slot). The loop's `TickScope` marks
    each tick (phase `boundary`, then `game` after the inbox, `idle` at the end); `PhaseScope` marks `db` in
    `DBcore::QueryDatabase`, `QueryDatabaseMulti`, `Send`, `Open` and `PreparedStmt::DoExecute`, and `lua` in every
    protected call into Lua (`hs_lua_pcall`, `zone/lua_phase.h`: `lua_parser.cpp`, `lua_mod.cpp`, `quest_data.cpp`,
    `addon_sandbox.cpp`, not only LuaParser's events). The host thread runs `Watchdog::Check` once a second: stuck
    means **no tick ended** (so code held outside a tick, a world message handler or a boot, counts too; its phase
    `idle` is reported as `game`). The time since the last tick end is split: the watch adds up every `db` stretch
    since that tick end (the one under way included), and only the rest, the zone's own code, counts toward the 60 s
    limit, so a DB wait never does, whatever phase the check sees after the statement returned (review fix). The
    zone's own code for 10 s: `zone.stuck`; for 60 s: the abort (`watchdog:game|lua|boundary`, `db` and `idle`
    reported as `game`). In `db` with 10 s of DB time: `zone.db_stall` (and `db_stall` while 2 or more zones are in
    one). No tick for 300 s without 60 s of the zone's own code: the abort with `watchdog:db` (not counted).
    `zone.recovered` when an alerted zone ticks again. The zone thread writes the watch's fields under a sequence
    counter (one writer), so the check reads tick end, phase and DB time of one moment. The watch arms at the first
    tick end; when the shutdown starts in a tick and again when the loop ends (`hs::watchdog::BeginTeardown`) a new
    episode starts that only `stuck_db_abort_seconds` ends (`watchdog:db`, or the phase's reason when 60 s of it was
    the zone's own code): a slow save of every player is not cut at 60 s, and a teardown that hangs still ends the
    process though the host thread keeps feeding hs-node and no second signal may come (`#shutdown`, world). Settings: `zone_host.defaults.stuck_alert_seconds`, `stuck_abort_seconds`,
    `stuck_db_abort_seconds` in `hailstorm.json` (`EQEmuConfig::HailstormZoneHostDefaults`; a bad value keeps its
    default with a warning). The abort (`Watchdog::DefaultAbort`) logs `[watchdog] abort ...`, sets the crash
    record's override (the stuck zone, kind `zone`, the reason) and calls `std::abort()` on the host thread.
  - **Crash record** (`common/hs_crash_record.{h,cpp}`): `logs/crash/<host>-<pid>.rec` under the server's log path,
    host `$HS_NODE_NAME` else `zone`; the file is made only when a record is written. Thread kind and zone key are
    `constinit` thread-locals (`host` for the main thread, `zone` for the zone thread, `db` for the lease worker's
    threads, `job` by default; the `network` kind waits for H5-5d's endpoint); `Zone::Bootup` sets the key right
    after it makes the zone, `Zone::Shutdown` clears it. `print_trace` (now `print_trace(int sig)`) writes the line
    first with `open`/`write`/`close` (an async-signal-safe formatter), once per process, then runs gdb. The line is
    exactly hs-node's format (`hs::node::ParseCrashRecord` reads it back in the tests). The crash log
    `logs/crashes/crash_<name>_<pid>.log` is named after the crash's zone (this was "the process file name until
    H5-4c's zone key").
  - **Tick page:** the host opens `<state>/tick/<host>-<pid>.page` (D5-4a's writer, one slot in single-zone mode),
    a zone claims its slot when it sets its key and frees it when it sleeps; the page is removed at a clean exit and
    left after a crash for hs-node. Without hs-node (`HS_NODE_STATE` unset: Spire's launcher) each start removes the
    pages whose process is gone, since nobody else does.
  - **Signals** (`common/hs_signals.{h,cpp}`): `main()` blocks SIGINT, SIGTERM and SIGHUP first thing, before any
    thread (every thread inherits it); each zone thread also blocks SIGABRT, so hs-node's SIGABRT runs the handler on
    the host thread (`abort()` on a zone thread still works: glibc unblocks it first). The synchronous faults and
    SIGALRM are never blocked; the crash dump's gdb child starts with an empty mask. **Deviation:** the host thread
    takes the signals with `sigtimedwait` (no wait) from its report loop, which now wakes every 250 ms, not with a
    `uv_signal_t`: the host thread has no libuv loop before H5-5a. It runs `CatchSignal` (ZX's flag, and the forced
    exit on a second signal 2 s later), now off any signal handler. SIGHUP is a shutdown now (it used to kill the
    process). The same loop calls `hs::node::NoteWatchdogProgress` (D5-4a's feed): since H5-4a the main thread's
    libuv timer that fed it never ran, so a zone under hs-node never armed hs-node's watchdog.
  - **Logs:** the per-thread log file and console hook were already H5-2's (`ThreadSafetyTest`'s hook case is the
    "log hook test"). `set_logging_level` is refused ("host-scoped") when `hs::zone_thread::g_host_mode` is set,
    which H5-5a's host mode sets; a single-zone process keeps today's behaviour. Events are log lines
    (`[watchdog] zone.stuck ...`) until H5-6 gives the host a link to hs-control (no hs-control alert yet).
  - **Tests:** `ZoneWatchdogTest` (no DB): the record's line read back by hs-node's parser (escaping, `null` zone,
    `watchdog:db` not attributed), per-thread kind and key, the watchdog override, written once; a real SIGSEGV on a
    zone thread of a forked child writes the record (skipped under sanitizers); settings; a fake zone stuck in
    `game` (alert at 10 s, the stubbed abort at 60 s, once) and outside a tick, in `lua`, in `db` (alert only until
    300 s); a 70 s DB wait then game code (no abort; game code after it counts from the wait's end), many slow
    statements in one tick, a loop stuck in game code that runs statements (counted); the teardown (no abort at 60 s,
    `watchdog:db` at 300 s, game code in it); recovery; the host-level DB stall; not armed before the first tick end
    and after `Disarm`; nested phase
    scopes; DBcore statements in `db` (statement hook) and `hs_lua_pcall` in `lua`; the tick page slot (name, phase,
    in tick, `FindStuck`); a real thread stuck in a tick (1 s/2 s limits) aborts, one stuck in a DBcore statement
    only alerts and, back in game code after it, aborts only once its own code passes the limit; the signals blocked, taken by `TakePending`, inherited.
  - **Live** (for the integrator): `utils/hosts/smoke/h5_4c.sh` with `h5_4c_rules.quest` (sets
    `ZoneState:AllowFaultCommands` true for the run and back to false at its end, a trap), `h5_4c_hang.quest`,
    `h5_4c_db.quest`, `h5_4c_crash.quest`. **Deviations from the test list:** `kill -SEGV` is replaced by
    `#zonestate crash` (a process-directed SIGSEGV goes to whichever thread does not block it, so it names no zone
    reliably; the record's attribution is about faults on the zone thread); the DB stall uses `#zonestate hang db
    [seconds]` (added to S5-2's command: `SELECT SLEEP` in pieces of at most 5 s inside one `db` phase, so the 10 s
    read timeout of `Hailstorm:UnitMode` 1 or more does not end it).

### H5-4d Quest Lua

- Quest states: `os.exit`, `os.execute`, `io.popen`, `os.setlocale` set to nil after `luaL_openlibs`.
- **Tests:** a quest test calling `os.exit` gets a nil error and the zone keeps running. Live: quest test suite.
- **Built:** `LuaRemoveProcessFunctions` (`zone/lua_compat.cpp`; also sets `package.loadlib` to nil, 3.7), called
  after `luaL_openlibs` in `LuaParser::ReloadQuests` and in the quest runner's host (`utils/quests/runner/main.cpp`), so quest tests see the
  zone's state; `runner.lua` returns instead of calling `os.exit(0)`. Unit test
  `LuaRuntimeTest::ProcessFunctionsRemovedTest`; runner fixtures `fixtures/bad/test/Process_Exit.lua` and
  `Process_Loadlib.lua` in `fixtures/run.sh`. No quest, plugin or module on the test server used the four or
  `loadlib` (grep, 7,966 files). The dead `SANITIZE_LUA_LIBS` block is left as it was.

### H5-5a Host process

- `zonehost --host NAME --ports LOW-HIGH` with the `zone_host` block; several zone threads, started for now by a
  local test driver (`--zones qeynos2,qeynos,freporte`), each connecting to world as a normal `"Zone"`; port
  allocation from the block; thread start and end (4.4).
- **Tests:** a host test that boots and stops one zone 50 times under LSan and checks RSS growth under 20 MB. Live,
  with world's legacy port range cut to 7000-7049, a host started by hand inside the container with
  `--ports 7050-7074 --zones qeynos2,qeynos,freporte`: two playprobe sessions zone into all three (seen in world's
  zone list by launcher name `host:<name>`), send a tell and a cross-zone group invite between zones on the same
  host; `kill -TERM` the host: every zone saves; `hs_mem.sh` with 3 zones against 3 processes, recorded here.
- **Built** (branch `phase2/s5-h5-5a`):
  - **Host mode** (`zone/zone_host.{h,cpp}`, `zone/main.cpp`): `zonehost --host NAME --ports LOW-HIGH [--zones
    Z[@INSTANCE],...] [--control FIFO]` (also `zone --host ...`; the build makes `bin/zonehost` a link to `zone`, and
    installs it). Host mode sets `SetHostMode` (a zone thread always ends after `Zone::Shutdown`; the zone API refuses
    `set_logging_level`) before any thread, names the crash record and tick page `zonehost-<NAME>` when hs-node gave
    no `HS_NODE_NAME`, and opens `max_zones` tick page slots. `RunHost` (the host thread) starts the `--zones` with
    `hs::zonehost::Driver`, each on a zone thread of its own (H5-4a's `ZoneThreadMain`, unchanged) with launcher name
    `host:<NAME>`, then serves its duties (signals, hs-node's feed, the watchdog), the zone threads' reports and the
    control FIFO. A signal (or `shutdown` on the FIFO) ends every zone through the same path as a single zone (saves
    and kicks); the host ends when its last zone thread is joined (exit 0), or, without a FIFO, when no zone is left
    (exit 1 if one failed).
  - **Driver**: a zone per spec (`name` or `name@instance`), refused when already running, past `max_zones` or the
    block ("full"), or after a shutdown; its runner's report inbox wakes the host (no polling); an ended zone (stopped or
    boot_failed) is joined, then its watchdog watch removed and its port given back. **Ports** (`PortPool`): the first
    port of the block is the resume endpoint's (H5-5d) and never a zone's; each zone takes the lowest free one above it.
  - **Settings** (7.3): `zone_host.defaults.max_zones` (20) and `max_pause_ms` (750, now read in single-zone mode
    too: H5-4b's pause without a deadline), and `zone_host.hosts.<NAME>` (`address`, `local_address`: what the host's
    zones give world in `ServerOP_SetConnectInfo` instead of the config's; `machine`, logged). A bad key keeps its
    default with a warning.
  - **Fix: the lease worker.** `ZoneLeases::Stop` ran in each zone's teardown and deleted the process's one lease
    worker, so the first zone of a host to end would have freed it under the others. A zone's teardown now only leaves
    it (`ZoneLeases::ZoneEnd`); the host thread stops it after every zone thread has ended (single-zone mode too).
  - **Fix (review): a host zone thread that boots no zone ends.** In host mode a zone thread whose `Zone::Bootup`
    failed (an unknown or misspelled name, a failed `Zone::Init`) or that got no name went to sleep holding its port
    and a `max_zones` slot, connected to world as an idle zone server (zone id 0) that world's `TriggerBootup` could
    boot another zone in under the driver's slot. It now ends before it reports started
    (`hs::zone_thread::EndsThreadWithoutZone`): the runner posts boot_failed and the driver frees the port and the slot.
    Single-zone mode keeps the stock sleep.
  - **Fix (review): a failed start leaks nothing.** `ZoneThreadMain`'s early returns (the zone connections, an empty
    zone table, the content registry pin, the achievements, and now a host zone that booted none) run the same per-zone
    teardown as a normal end (`ZoneProcessTeardown`, which takes a parser not yet made), so a host that retries a
    failing start no longer leaks `QueryServ`, the command tables, the scale manager or the parser per attempt.
  - **Deviation: the local driver's control FIFO.** The design's driver is `--zones` only; stop and start of one zone
    while the others run (the plan's live test) needs a way in before hs-control's link (H5-6): a FIFO with `start
    Z`, `stop Z [shutdown|idle|abandon|moved_out]`, `list`, `shutdown`, and a status file `<FIFO>.status` the host
    rewrites on each change (one line per zone: name, instance, port, state). World's `#zoneshutdown` of a host zone
    also ends just that zone thread.
  - **Deviation: the cycle test.** There is no LSan build (only the TSan gate). The 50 boot/stop cycles are a unit test
    with stand-in zone bodies (no port, watch or slot left, RSS growth under 20 MB) and a live step on the real zone
    (`CYCLES`, default 50: RSS after the first and the last cycle, under 20 MB apart).
  - **Tests:** `ZoneHostTest` (no DB, also under TSan): the command line, zone specs, settings, the port pool, control
    lines, the FIFO (lines split across writes, a writer that closes, removed at close, a non-FIFO refused), three zones
    on ports LOW+1.. with a watch each, `full` and `already`, one stopped while the others tick on and started again on
    the port it gave back, `idle` and `abandon` stops, a refused `moved_out` leaves the zone running, a boot failure
    frees its port and watch, starts refused after a shutdown, 50 cycles; `ZoneThreadTest::HostModeNoZoneEndsTest` (a
    zone thread with no zone booted: boot_failed in host mode, the sleep in single-zone mode). Unit tests 1408/1408; TSan gate
    (`hs_tsan_tests.sh`) 1408 tests, 0 reports; `hs_globals.py --check` (the two address strings, class H) and
    `hs_offthread.py --check` pass.
  - **Live** (for the integrator): `utils/hosts/smoke/h5_5a.sh` with `h5_5a.quest`, `h5_5a_others.quest`,
    `h5_5a_back.quest`, `h5_5a_idle.quest`, and `h5_5a_a.quest`/`h5_5a_b.quest` (the two-player part: a message by
    name through world and a cross-zone group invite, which replace "a tell", as playprobe has no tell verb; it runs
    only with a second GM account, `USER2`/`PASS2`/`CHAR2`); its step 4b starts an unknown zone (`BAD_ZONE`, boot_failed,
    nothing listed, no sleeper) and repeats it `BAD_CYCLES` times (RSS growth under 10 MB). World's pool must be cut to
    7000-7049 first.
  - **Live (wave 9, 2026-12-15):** 39 PASS 1 FAIL (the two-player part not run: no second GM account).
    - Memory (`hs_mem.sh`): the host with qeynos2, qeynos and freporte, 9 threads: RSS 298.9 MB, PSS 258.1 MB, private
      249.5 MB. The legacy processes beside it: asleep (no zone) about 100 MB RSS / 59 MB PSS each; one running
      qeytoqrg 140 MB RSS / 94 MB PSS, 82.4 MB private. Three zones in one host take about the private memory of three
      zone processes (249.5 MB against 3 x 82.4 MB), and the shared part (about 48 MB) once instead of three times.
    - **Fixed: kept event loops leaked their fds.** A zone thread whose loop is kept at its end (ZX: a handle owner
      destroyed after the loop) kept the loop's epoll fd, async eventfd, signal pipe and reserved `/dev/null`: 5 fds per
      zone stop. The host reached its 2048 fds after about 385 starts and aborted in a libuv worker. A pthread key's
      destructor (after every `thread_local`) now closes those fds in place and points the async fd at a process-wide
      sink eventfd (threadpool completions still write to it); the loop's memory stays kept, never walked or run (that
      corrupted the heap: handles of freed objects stay linked in it). Open fds 41 -> 41 over 50 cycles;
      `EventLoopTeardownTest::KeptLoopsGiveBackTheirFdsTest`.
      On kernels that allow io_uring, libuv 1.51 also opens a control ring for epoll.
      After invalidating the inotify descriptor, the retained loop calls the pinned
      static library's `uv__platform_loop_delete` to release ring descriptors and mappings.
      A 40-thread reproduction grew from 10 to 50 open descriptors before this change
      and stayed at 9 afterward. A container blocking io_uring masked the leak.
    - **Open: RSS growth per stop and start.** +48 MB over 50 cycles of freporte (limit 20 MB); soldungb without
      players about 0.4 MB per cycle, slowly falling, also with `MALLOC_ARENA_MAX=2`. Not per-thread arenas alone: a
      per-start leak or main-arena fragmentation. Left for H5-9 (allocator) or an LSan run of the cycle test.
      **Found and fixed in H5-9a:** a leak (stock), the map's raycast mesh's face-normal buffer, 12 bytes per triangle
      at every boot.
    - Other live fixes: the S5-13 lease renewer named its thread (`zone-owner`; it inherited the first zone thread's
      `z:<zone>` and outlived that zone); `bot_command_init` starts from an empty list (a `#reload commands`, which
      this test broadcasts, left bot commands "not available": a stock bug). Script: the host's pid by its command
      line, `wait_state`'s own counter (it reset the cycle loop's), the sleeper check inside the host only, the opcode
      refusal read from each zone's log ("Failed to reload [Opcodes]") and the host console, a thread-gone grace, and
      the fd check.

### H5-5b TSan host run

- A TSan build of `zonehost`, booting 3 zones with headless clients (playprobe), then: `#reloadquests`,
  `#reload logs`, `#reload commands`, a profanity refresh, a `#content apply`, `/find` (`SendPathPacket`) in two zones
  at once, API WebSocket subscribers on two zones with one zone stopped while the other logs, stop and restart of
  one zone. A second run with 20 zones (no clients) and the reload broadcasts.
- **Tests:** must pass with no TSan reports; it runs in CI on every change to `zone/` or `common/` after this slice.
  This slice gates every live multi-zone test.
- **Built** (branch `phase2/s5-h5-5b`; no server code change, the run is the test):
  - **The run** (`utils/hosts/smoke/h5_5b.sh`, for the integrator): builds the TSan zone in `SRC/build-tsan`
    (`hs_tsan_tests.sh` with `HS_TSAN_TARGETS=zone HS_TSAN_RUN=0`; `bin/zonehost` is the link H5-5a's build makes) and
    checks it is instrumented, then starts it by hand inside the container as H5-5a's host is started, with
    `TSAN_OPTIONS` `log_path` in a folder of the run's own and `tsan.supp`. **Run 1** (3 zones, control FIFO):
    `h5_5b_tour.quest` through the three; `h5_5b_reloads.quest` from the first: `#reload` of quest, logs, commands,
    rules, variables, content flags, data buckets, titles, zone points, NPC emotes, blocked spells, tasks, maps and
    opcodes, all `global`, and `#profanity reload` (each zone log must have `RELOADS_MIN`, default 10, `Reloading [`
    lines and the opcode refusal); with `MARIADB`, `#content apply` with `cap_edit.sql`/`cap_restore.sql` (the ack
    counts every zone, all taking it); `/find` (playprobe's `find`, `h5_5b_find.quest`, five requests) in two zones,
    at the same moment with a second account (`USER2`), else one after the other (the second zone first, so the
    player ends in the first); WebSocket log subscribers (`utils/scripts/hs_ws_log.py`) on two zones, the player
    making the first log (`h5_5b_busy.quest`, logging in there) and `stop` on the FIFO ending the second only once
    the first zone's log has the quest's first `Reloading [Logs]` (`BUSY_WAIT`, not a fixed sleep): the second's
    subscriber is closed, the first's stays and gets events after the stop; `start` again on the same port, `/find`
    there and `h5_5b_back.quest` (ends in the first zone); with run 2 to follow, `h5_5b_park.quest` takes the GM to
    `RELOAD_ZONE`; SIGTERM (every zone `stop [shutdown]`, no `[Crash]`). **Run 2**: 20 zones (`ZONES20`), no client
    on the host: the GM is parked in `RELOAD_ZONE`, a zone of world's legacy pool (by run 1, or by
    `h5_5b_park.quest` before the preflight when run 2 runs alone), and the same reloads (and the content apply, whose
    ack must count at least the 20 host zones and `RELOAD_ZONE`, all taking it) come from there; every zone log
    counted; SIGTERM. Each run passes only with
    no TSan report and no `FATAL: ThreadSanitizer` (`utils/scripts/hs_tsan_report.py`, which groups the summaries).
  - **CI** (`.github/workflows/build.yaml`): job `tsan` on every change to what builds the zone host, the unit tests
    or the TSan setup: `zone/`, `common/`, `libs/` (Lua, luabind), `tests/`, `hs-control/` and `hs-node/` (linked
    into the tests), `cmake/`, `submodules`, the top-level `CMakeLists.txt` and `CMakePresets.json`, `vcpkg.json`,
    `utils/scripts/tsan.supp` and the gate's scripts (`utils/scripts/hs_ci_paths.py` matches folders and single
    files; it runs when it cannot tell): the TSan unit gate (`hs_tsan_tests.sh`, now
    configurable by `HS_TSAN_*`/`HS_VCPKG_*` for a runner outside the container) and the TSan `zonehost` built and
    started up to its command line. Job `tsan-host`: `h5_5b.sh` on a self-hosted runner on the test machine, skipped
    until the owner registers it (step5-plan.md section 5, row 13), on the same paths plus the run's own files
    (`utils/hosts/smoke`, the content smoke SQL, the report and WebSocket helpers). That runner can `docker exec` into
    the test server's container, so the job runs only for a push or a pull request from a branch of this repository,
    never for a fork's pull request; its secrets and variables reach the script as environment, never pasted into
    it.
  - **Tests:** `utils/scripts/tests/test_hs_tsan_host.py` (in CI's guard step): the report counter (reports, fatal,
    grouping, empty folder clean, missing path), the WebSocket client against a stand-in zone API (handshake key,
    frames of every length, masking, login refused, fragments and a ping, close, timeout, stop, no listener, a read
    timeout inside a frame and between a message's fragments), the path filter (folders and single files) on a
    scratch repository.
  - **Deviation: CI.** A GitHub-hosted runner has no database, world, game files or playprobe, so the live run cannot
    run there. The hosted job runs what can (the TSan unit tests, which include `ZoneHostTest`'s stand-in host with
    three zone threads, stop, start and 50 cycles, and the TSan host binary); the full run is the self-hosted job.
  - **Deviation: "no clients" in run 2.** The reload broadcasts need a GM: the player is parked in a zone outside the
    host before the host starts and every run-2 login lands there, so the 20 zones have no client, as the design
    asks.
  - **Live (wave 10, 2026-12-15, the merged step 5 build):** 41 PASS 0 FAIL, no TSan report in either run. Run 1:
    3 zones, 801 MB at boot; content apply 9 of 9 zones; 20 /find path requests; the subscribers across `stop` and
    `start`. Run 2: 20 zones, 3.9 GB at boot and 4.2 GB at the end; every zone's reloads; content apply 26 of 26.
    The first runs reported two races, both fixed (commit c391a5eda): `RetiredSpells::Zone()`'s table, swapped by every
    zone thread at a content apply (now thread_local, one per zone), and the logger's `origination_info`, written by
    each zone's `Zone::Init` (now thread_local: a host's log lines carried the last booted zone's name; a host's own
    threads' lines now have none). The quests' NPC names had digits, which `#spawn` drops. TSan unit gate after the
    fixes: 1456/1456, 0 reports. Not run: two players at once (USER2: no second GM account).

### H5-5c World's host list and boot path

- World: the `"ZoneHost"` identity, H's ops on `ServerOP_HsCluster` (6.1), `ZoneHostList`, the third step of
  `TriggerBootup`, boots in progress, fast "zone unavailable"; `SOPZoneBootup` routed to hosts (6.2); host free slots
  in the zone list. (The DB's `max_connections` 500 is D5-9's, already in.)
- **Tests:** `hs_host_protocol_test` (envelope, every op, refusals); world unit tests: host choice, the
  boot-in-progress rule, `ZoneToZone` into a zone not yet booted on a host (egress gets response 1, no crash on the
  null ingress), `#zonebootup` with no legacy process routed to a host. Live, with one host and no legacy processes
  running: `utils/hosts/smoke/host_zones.sh`: two probes zone into qeynos2, qeynos and freporte (booted on demand on
  the host), `#zonebootup` of a fourth zone from a GM probe, `#reloadquests` and a `#content apply` (all zones take
  it), then `kill -9` the host: both probes are disconnected and log back in; the zones boot again on the restarted
  host.
- **Built** (branch `phase2/s5-h5-5c`):
  - **Protocol** (`common/hs_host_protocol.{h,cpp}`, namespace `hs::hosts`, pure): the identity `"ZoneHost"`, every op
    name of 6.1, the JSON bodies (`hello` with `resume_port`, `zone.start`, the reply, `zone.stop`/`pause`/`hold`/
    `resume`/`abort`, `host.drain`/`undrain`/`shutdown`/`log_level`, `metrics`, the zone events), statuses `ok`/
    `refused`/`failed` with named refusals, `DecideStart` (a host's own check: draining, exists, full, no port), the
    weight of 6.2, and `HostList` (world's list: hello, a hello of the same name replaces the old link, metrics,
    events, free slots and ports counting boots not yet listed, `Choose` (accepting, a free slot and port, the build
    preference, lowest load, then most free slots, then name), boots in progress (kept 30 s), answers, link loss),
    `RouteGmBoot` and `ZoneToZoneBoot`.
  - **Host side** (`zone/zone_host_cluster.{h,cpp}`, `zone/host_world_link.{h,cpp}`): `ClusterOps` maps the ops on
    `Driver` (start answered at the started/boot-failed report, stop at the stopped report, pause/hold/resume/abort,
    drain/undrain/shutdown/log level), sends `hello` after an accepted `world.hello` (H5-3c's `EpochRecord`), the zone
    events and `metrics` every 5 s. `HostWorldLink` is a `ServertalkClient` (`"ZoneHost"`) on a thread of its own,
    `h:world`, with its own loop (as `h:resume`). `RunHost` starts it unless `--no-world`; with it a host with no zones
    waits for world's starts. `Settings.max_busy_zones` is read from `zone_host.defaults`.
  - **World** (`world/zone_host_link.{h,cpp}`, `WorldZoneHosts`): the link's messages, the host list, `Boot` (players
    counted from world's own zone list), fast "zone unavailable" (`ClientList::BootFailed`) on a refusal, a failed
    boot or a lost link; `TriggerBootup`: running, a boot in progress, sleeping legacy process, then
    a host (`zone_host.boot_order: "hosts_first"` in `hailstorm.json` puts hosts before the sleepers); `SOPZoneBootup`
    (`#zonebootup`) routed by `RouteGmBoot`; `SetZone` marks the boot up; ZTZ into a boot id answers response 1 and
    never reads a null ingress; `#zonestatus` lists hosts and their free slots. World console commands `zonehosts` and
    `zonehost boot|stop|shutdown|drain|undrain|log` are the operator path until H5-7's tool.
  - **Tests:** `HsHostProtocolTest` (envelope, every body, refusals, names), `ZoneHostListTest` (choice, preferred and
    build, slots and ports, the boot-in-progress rule, refusal, `exists` and its retry after `zone.stopped`, host gone,
    boot failed, events and metrics, hello replace, ZTZ into a boot id, GM boot routing, host zone threads never
    sleeping), `ZoneHostClusterTest` (the host's ops on a stand-in zone, a start during a stop).
    Live: `utils/hosts/smoke/host_zones.sh` (`host_zones*.quest`, `world_console.py`).
  - **Deviations.** (1) Dynamic zones booted on demand end at their empty timer as before, so the live script checks
    boots through the logs and keeps a static zone (`#zonebootup 0 Z static`) for the checks that need one up. (2)
    `zone.start` carries the zone's short name as well as its id; `start_from` (a move, H5-7) and `zone.exec` are
    refused `unsupported`. (3) `metrics` has no per-zone players, NPCs, tick percentiles or Lua memory yet: world counts
    a host's players from its own zone list; `busy_cap` is not counted. (4) A drain's deadline and warnings, placement's
    preferred host (6.2 step 2) and `resume_port` in `hs_zone_hosts` are H5-7's. (5) A boot not answered in 30 s
    expires without telling its waiting players (they still get `World:ZoneAutobootTimeoutMS`). (6) The live script's
    kill -9 step disconnects one probe (the second probe runs only in the zone-in step). (7) New config key
    `zone_host.boot_order` (default `legacy_first`).
  - **Review fixes.** (a) The host answers `exists` for any zone it still holds, one that is ending included (its
    empty timer, a stop): world keeps such a boot marked `exists` and, when that zone's `zone.stopped` comes from the
    host, sends the same boot's `zone.start` again (a new request id, the same boot id, so its waiting players stay;
    at most 2 times, `HostList::ZoneEnded`); a boot the host took whose zone ends before it registers fails at once.
    The host's reply comes before its `zone.stopped` on the link, and the slot is free by the time the second start
    is read. (b) A host's zone thread that runs no zone (after its `~Zone` sent `SetZone(0)`) is never taken as a
    sleeping legacy process: `TriggerBootup`, `SOPZoneBootup` and `RebootZone` skip launchers `host:<name>`
    (`IsSleepingLegacy`). (c) A lost host link fails every boot on it, answered ones too (an answered boot still
    listed never registered; the host most likely died with it), so the next zone-in boots afresh.

### H5-5d Host resume endpoint

- The resume port, hello routing, holding a hello while the zone is being built, `RelayedStream` (4.11).
- **Tests:** `relayed_stream_test` (packet order both ways, queue full, close from either side). With C5-4's
  signature: a resume hello for a zone the host runs is attached; a hello for a zone the host is building is held
  and answered "loading", then attached when the zone starts; a hello for a zone the host does not run and is not
  building gets `not_owner`. Live: needs C5-4's probe verbs (client-resume C5-0, approved there): a probe `rebind`s
  to the host's resume port and resumes in a zone on that host.
- **Built** (branch `phase2/s5-h5-5d`):
  - **The endpoint** (`zone/host_resume_endpoint.{h,cpp}`): `RunHost` starts it on the block's first port before any
    zone and stops it after the last zone thread ends. It runs on a thread of its own, `h:resume` (crash record kind
    `network`, a log worker), with its own event loop: the stream manager (the zone's `Network:*` options), a stream
    identifier with every patch registered (a stream that is not `RoF2_resume` is closed: zone-ins go to the zone's
    port) and `hs::resume::HostResumeCore`. A pass runs every 5 ms while a stream or relay is open (50 ms idle), and at
    once when a zone thread queues a packet (`uv_async_t`). `resume.key` is read again every 5 s. Log lines start
    `Resume endpoint:`; at the end it logs its counts.
  - **Routing** (`common/hailstone/resume_host.{h,cpp}`, pure, unit-tested): `HelloStreams` takes the hello (2 s),
    then `HelloGate::Route` (new: client-resume.md 5.4 steps 1-5, the same code as `Check`) decides: a stranger is
    dropped; a refusal of steps 2-4 is answered here; by the token's zone and instance, from `hs::resume::ZoneRegistry`
    (process-wide, under its lock): **running** here, the stream becomes a relay and its zone side is posted to that
    zone thread's inbox; **being built** here, `refused` 4 (retry 500 ms) and closed after the answer's linger like
    any refusal (not held: deviation 8); **neither**, `refused` 3 without a target. A hand-over the zone thread does
    not take is answered here: its inbox full, `refused` 4 (retry 500 ms); the zone gone between the look-up and the
    hand-over, `refused` 3; the stream lingers 1 s for the answer's resends, then is closed. The zone's own acceptor then runs all seven checks on the relayed hello
    and attaches it exactly as a hello on its own port (`HsResumeAcceptor::AddRelayed`), so A1/A2 (C5-4b) work through
    the host. Each gate keeps its own per-address and per-character counts, so each hello counts once in each.
  - **Zone threads** register through `HsHostResume::ZoneLoading` (once the zone table is loaded and the zone's id is
    known), `ZoneRunning` (after its started report: the attach is an `Exec` that hands the stream to the thread's
    acceptor at its tick boundary, posted under the registry's lock, so a zone thread that removed its entry is never
    reached) and `ZoneEnded` (after its loop, and in a failed start). Nothing in single-zone mode.
  - **`RelayedStream`** (`common/net/relayed_stream.{h,cpp}`): `RelayChannel` (two bounded queues, 1024 packets in and
    16384 out, under one mutex; the state, the last-heard time and the keepalive as atomics), `RelayedStream` (the
    zone's end, the Client's `eqs`) and `RelayEnd` (the endpoint's end, which keeps the socket stream). The struct
    strategy runs on the **zone thread** (an encoder reads the zone's own objects: an item packet carries an
    `ItemInstance` pointer), so what crosses is what an `EQStreamProxy` hands its inner stream; `EQStreamProxy` now
    gives its parts (`Inner`, `Structs`, `Opcodes`). The hello the endpoint read crosses already decoded and is not
    decoded again. A full queue either way **closes the relay both ways** (nothing dropped silently from an open
    relay; the zone takes its lost-link path, or holds it for a resume). `Close` from the zone closes the socket stream
    after the packets queued before it (the endpoint reads the close before it drains, so a packet the zone queues
    while a pass drains, a camp's `OP_LogoutReply` say, goes out at the next pass before the close); a `RelayedStream` destroyed without `Close` does the same; the far end going
    is seen through the state the endpoint copies each pass. `SetKeepaliveDelay` and `MsSinceLastRecv` cross over, so
    C5-3's keepalive and C5-4b's hold window work on a relayed client.
  - **Tests:** `RelayedStreamTest` (order both ways with each ack flag, the struct strategy on the zone side and the
    decoded hello, out full, in full, close from the zone, a close landing while a pass drains, from the far end, the zone side gone, keepalive and
    last-heard, two threads at once) and `HostResumeTest` (routed: hello first, then what followed, the zone's answer
    out, the relay ended when the zone lets go; loading: refused 4 and closed after the linger, never handed over even
    when the zone runs within it, the client's retry relayed; not owner: refused 3, no target; 5.4's order: a bad MAC refused 1 before the zone is
    looked at, a stranger dropped, no key refuses 1, the per-address limit; a zone thread refusing the relay (refused
    4, linger, close); the zone gone before the hand-over (refused 3); the
    registry with a restarted zone; shutdown; `TakeApart` of a proxy). Live: `utils/hosts/smoke/h5_5d.sh`
    (`h5_5d_attach.quest`, `h5_5d_notowner.quest`).
  - **Deviations.** (1) The endpoint has its own thread and loop, not the host thread's: the host thread has no libuv
    loop (it waits on its zones' reports). (2) No wake toward the zone: it reads its clients each tick (32 ms), as for a
    socket stream (H5-4a's inbox made the same choice); the endpoint is woken by an `uv_async_t`. The queues are
    mutex-guarded, not lock-free. (3) The attach is an `Exec`, not a new `Attach` command kind. (4) "Loading" starts
    when the zone thread knows its zone id (after the zone table loads), not at `Driver::Start`: a hello in the first
    moments of a start is answered `not_owner`. (5) `resume_port` in the `hello` op is H5-5c's and in `hs_zone_hosts`
    H5-7's: here the port is only logged at the host's start, and the offers still name the zone's own port; an owner's
    endpoint in reason 3 waits for placement (H5-7), as does `zone.resume_hint` for a backup host. (6) The endpoint's
    rules (`Zone:ResumeHello*`, `Network:*`, `ZoneState:ResumeWaitSeconds`) are read once at the host's start. (7) The
    stock stream manager binds with `UV_UDP_REUSEADDR` and ignores the result, so before it the endpoint test-binds
    the port without it: a port another socket holds gives no endpoint (`[host] No resume endpoint on port [..]: ...
    another socket holds it`) rather than one that shares it; the host runs its zones without it. (8) A hello for a
    zone being built is answered `refused` 4 and closed, **not held** as 4.11 says: the Hailstone client ends an
    attempt on any refusal and retries reason 4 on a new session after `retry_ms` (client-resume.md 6.1), so a held
    stream is one the client has left; attached later (its disconnect datagram lost), it would raise the token's
    generation and the client's real retry would be refused 6, ending the resume. The client's 500 ms retries reach
    the zone once it runs. `ZoneState:ResumeWaitSeconds` is not read by the endpoint.
  - **Live (wave 10, 2026-12-15, the merged step 5 build):** `h5_5d.sh` 23 PASS 1 FAIL. The endpoint listens on
    7050 (thread `h:resume`), refuses 3 and 1 (tampered: before the zone), routes and relays the hello to qeynos2, which
    attaches it as A1 with a 0x3ff resync and no new Client (relay: 1 packet in, about 300 out), holds the relay's loss
    (C5-4b), closes a stock RoF2 zone-in on the port, and stops on SIGTERM (counts: 3 hellos, 1 routed, 2 refused).
    The FAIL is the probe's step: the attach closes the probe's old game session at once while the accept takes the
    relay's extra hop, so the quest ends on that disconnect before it reads the accept (a test-tool ordering race; the
    server checks all pass). The script now makes its log folder. Its restore login boots Z1 in a legacy process after
    the host ends (the GM's last zone): `#zoneshutdown zone Z1` before a second run.

### H5-6 Hosts under hs-node

- Host entries on hs-node (7.2), the `ZoneHost` identity and its ops on hs-control's `control.host_port` listener
  (the listener itself is D5-4a's), exit code handling, `hs_process_events` (logs DB: the migration plus its `kLogs`
  entry in `common/database/db_roles.cpp` and databases.md, step5-plan.md 1.6). **No change to the test server's
  configuration:** turning Spire's launcher off (`spire.launcher_start: false`, `minZoneProcesses: 0`) in
  `test-server/runtime/eqemu_config.json` and `test-server/scripts/hst-setup` is hot-patch-ops.md D5-4b's, in the
  same change that makes hs-node the container's main process. Until then Spire's launcher keeps starting the game.
  H5-6 sets these only in its scratch container's own config.
- **Tests:** `db_roles_test` case: `hs_process_events` qualifies to the logs schema; on a split test DB the table is
  created in `peq_logs`. Live, in a scratch container beside the test server (as D5-4a's) with its own config; the
  same checks are re-run on the test server by D5-4b's cutover: hs-node starts login, world, UCS, `zonehost-1`,
  `zonehost-2` and Spire's UI; exactly one process binds UDP 9000 (`ss -ulpn`); no Spire-launched zone process runs;
  `kill -9` world → restarted, zones reconnect; `kill -9 zonehost-1` → restarted within the backoff, its zones boot
  again on demand; `kill -9` hs-control → no game process exits; a host exiting with 76 is restarted and not counted;
  Spire's UI at 127.0.0.1:3004 still loads.
- **Built** (branch `phase2/s5-h5-6`). No test-server configuration changes; the host's new link is on by default
  (`zone_host.defaults.control`, `127.0.0.1:3011`) and only connects: a hand-started host on the test server talks to
  hs-control there if its listener is up, and nothing else changes.
  - **The host's second link** (`zone/host_world_link.{h,cpp}`, now `HostLink` with two carriers; `zone/main.cpp`
    `RunHost`): beside world's HSCL link (`h:world`), a `"ZoneHost"` servertalk client to hs-control's
    `control.host_port` listener on a thread of its own, `h:control`, with the THSC envelope on step5-plan.md 1.3's
    fixed directions (requests in on 0x47B0, replies out on 0x47B1, hello, metrics and zone events out on 0x47B2).
    Address: `zone_host.defaults.control` (`"host:port"`, `""` none; a bad value keeps the default with a warning);
    `--no-control-link` turns it off. A `--no-world` host whose hs-control has connected once waits for starts like one
    with a world link; one whose hs-control never answered still ends when its last zone stops and it has no FIFO.
  - **Two peers in `ClusterOps`** (`zone/zone_host_cluster.{h,cpp}`, `Peer::World`, `Peer::Control`): each request is
    answered on the link it came on (the waiting entries carry their peer; a lost link forgets only its own); the
    zone events and metrics go to every peer that took the host, each peer on its own 5 s; hs-control takes the host
    at once (the host says `hello` when the link comes up: hs-control has no epoch to check), world after its
    accepted `world.hello`, which only world's link takes. Drain, undrain and shutdown are the host's, whoever asked.
    `hello` carries the host's hs-node names, `node` and `process` (`HS_NODE_ID`, `HS_NODE_NAME`).
  - **hs-control** (`hs-control/host_links.{h,cpp}`): `HostLinks` registers `"ZoneHost"` on D5-4a's
    `ControlListener` beside `"HsNode"`; keeps each host's hello, its zones (from the hello and metrics, kept current
    by `zone.started`, `zone.stopped`, `zone.boot_failed`), its last metrics and newest 50 zone events; logs
    `zone.stuck` and `zone.db_stall` as warnings (the hs-control alert of 4.7) and publishes host hello, loss and
    zone events on the WebSocket topic `processes`. `GET processes` gains `hosts` (each link) and, on each zonehost
    process of a node, `host` (connected, zones, metrics age, `node_ready`).
  - **Ready → hs-node** (`proc.ready {name, pid}`, a new node-link request; `Supervisor::MarkHostReady`): when a
    host's hello names its node and process, hs-control tells that node; hs-node takes it only for a running
    `zonehost` entry of that pid (a hello of an earlier run is refused), and from then on an exit that the crash
    record or tick page puts on a zone is restarted without counting (D5-4a's rule; it had no op until now). Asked
    once per pid, again after a node that was away comes back. `host_ready` is in the process table.
  - **Exit handling.** hs-node's rules are D5-4a's (back-off 1 s doubling to 60 s; 75 and 76 restarted and never
    counted; the crash-loop stop at `node.crash_limit` 3 within `node.crash_window_s` 300, plan 4.37). New:
    hs-node emits `proc.started` for every start (`restart` true when its policy started it again), kept like
    `proc.exit` while the link is down. **Shutdown:** `hsctl proc stop|restart zonehost-<n>` (no `signal` in the
    body, the host's link up) sends hs-node `proc.stop` with signal `NONE`, `ack` and the pid of the host's hello (no
    signal: hs-node marks that run stopping, so the exit is a stop and not restarted, and kills it only at the
    timeout, 120 s unless given; `ack` answers at once instead of at the exit; another run, or none, is refused).
    Only after that answer does `host.shutdown {kind: shutdown}` go on the host's link (every zone saves its players
    and the host exits 0), so a host that exits fast is never taken for a crash and restarted; a second `proc.stop`
    (or `proc.restart`) `NONE` waits for the exit and answers the request. If the host refuses or does not answer in
    10 s, hs-control sends `proc.stop` again with `TERM` (a second stop now sends its signal); if hs-node refuses the
    first stop, the plain stop or restart is sent. The audit row says `host.shutdown first` (or `no host.shutdown`
    and why). hs-node's own shutdown sends SIGTERM to a process whose stop without a signal is still waiting. A start
    by hand during the policy's back-off is a `start`, not a `restart`; `auto_restart` and `stop_signalled` are kept
    across a re-exec.
  - **`hs_process_events`** (`common/hs_process_events.{h,cpp}`; custom migration 34, phase expand; `kLogs`;
    databases.md): `id`, `at`, `node`, `process`, `kind` (`start`, `restart`, `exit`, `crash`, `give_up`), `pid`,
    `exit_code`, `signal` (a reserved word: always quoted), `zone` (`short` or `short@instance`, from the crash
    record or the tick page's stuck slot), `detail` (the event as JSON). hs-control writes one row per `proc.started`
    and `proc.exit` on a worker (`hs-control/process_events.cpp`); a row that fails (the table not yet made by
    world's boot migration) is logged and dropped. The game user's grant was made by D5-9 before the table existed
    (`ReservedLogsTables`); run `utils/db/d5_9_grants.sh` again all the same.
  - **Tests:** `HsProcessEventsTest` (the kinds from each exit and start, the zone from the record, its instance and
    the tick page, the INSERT, the migration and its logs-schema qualification, `HostLinks`' hello, zones, events,
    metrics and `proc.ready` once per pid, `GET processes` with the hosts merged, the control address setting and
    `--no-control-link`); `ZoneHostClusterTest::ControlPeerTest` (the second peer); `DbRolesTest` (the `kLogs`
    entry); `HsNodeTest::HostEntryTest` (hs-node's `selftest-host-entry`, for real: `proc.started` with restart,
    `proc.ready` refusals and the running pid, a `NONE` stop with `ack` refused for another pid and answered at once
    for the running one, that ends by itself and is not restarted, `NONE` then `TERM`, three exits of a zonehost entry
    stop it, a start by hand in a back-off is not a restart, hs-node's shutdown SIGTERMs a waiting `NONE` stop);
    `HsProcessEventsTest`'s `HostStopDecisionTest`, `LinkedHostStopTest` and `LinkedHostFallbackTest`
    (`StopLinkedHost` through fake links: the order ack, wait, `host.shutdown`; `TERM` after a refused or unanswered
    `host.shutdown`; the plain stop after a refused ack; a `signal` in the body or no link takes the plain stop).
  - **Live** (for the integrator, in a scratch container): `utils/hosts/smoke/h5_6.sh` (`up <worktree>`, then
    `all`; `down` at the end). Its own MariaDB with a dump of the test DB, its own `eqemu_config.json` and
    `hailstorm.json` (no Spire, so no launcher; `zone_host.boot_order: hosts_first`; hs-node runs world,
    `zonehost-1` on a block of 7050-7099, hs-control, and `fencer76`), the game data folders mounted read-only.
  - **Deviations.** (1) The live list is the plan's for this wave, not the design's whole list: login, UCS, a second
    host and Spire's UI are D5-4b's cutover checks on the test server. (2) `hs_process_events` has a `node` column the
    design's list lacks (several machines). (3) `zone_host.defaults.control` is one address, not a list (hs-node's
    `node.control` rotates; a host follows a moved hs-control by its config). (4) The host's hs-control link has no
    THSC version beyond D5-2a's peer hello (which this listener does not send yet, D5-4a's note). (5) `GET cluster`,
    the Cluster page and `hsctl host ...` are H5-7's; the hosts are shown in `GET processes` for now. (6) The drain
    timing D5-4a left for H5-6 needs a 20-zone host on the test server: measured by D5-4b.

### H5-7 Placement

- `hs_zone_hosts`, `hs_zone_placement` (runtime DB: migrations plus `kRuntime` entries and databases.md lines,
  step5-plan.md 1.6); weights, primary and backup choice, the 60 s rebalancer (steering only until
  moves exist), drain with its deadline and warnings, isolation hosts started and used on request
  (`POST zones/{zone}/{instance}/isolate|clear`; S5-21 calls the same path when a crash counts against a zone);
  `placement` op to world;
  Cluster page and Dashboard tiles; `GET cluster`, `hsctl cluster`, `hsctl host`.
- Needs D5-4b: its live tests run on the cut-over test server, where hs-node owns 7000-7099 (4 blocks; the isolate
  test uses 3).
- **Tests:** `db_roles_test` cases for both tables, and a split-DB check that they are created in `peq_runtime`.
  `placement_test`: busy zones spread, caps honoured, backup never on the primary and on another machine
  when one exists, anti-bounce windows, an isolation host never gets a second zone or a backup role, `watchdog:db` and
  exit 75/76 not counted. Live: two hosts; 10 zones booted by probes and `#zone` spread 5/5 (±1); `hsctl host drain zonehost-1
  --deadline 120` with a **static zone** and a zone holding an idle probe on it → new boots go to `zonehost-2`; the
  empty dynamic zones stop on their timers; at 120 s the static zone and the occupied zone are stopped with the probe
  saved and kicked (disconnected; logged in again it is in its zone on `zonehost-2`); `zonehost-1` ends with no zones. `hsctl` isolate of a running
  test zone → it next boots on an isolation host with `max_zones` 1, and no other zone or backup role is placed there;
  `clear` → it moves back at its next boot. (The crash-driven trigger is S5-21's live test.)
- **Built** (branch `phase2/s5-h5-7`, from `phase2/step5-zone-hosts` bd876f725):
  - **Tables.** Custom migrations 35 (`hs_zone_hosts`) and 36 (`hs_zone_placement`), phase expand, check `SHOW
    CREATE TABLE` of the bare name, `CUSTOM_BINARY_DATABASE_VERSION` 36 (renumbered at the merge if a sibling took
    them); both in `kRuntime`, so every statement goes to the runtime schema on a split server; databases.md lists
    them. The SQL texts are `hs::placement::kCreateHostsSql` and `kCreatePlacementSql`.
  - **Policy** (`common/hs_placement.h/.cpp`, pure): the weight and busy rules, `WeightAverager` (5 minutes),
    `ChoosePrimary`, `ChooseBackup` (another machine first; never the primary or an isolation host),
    `ChooseIsolationHost` (the backup's machine first), `Rebalance` (1.5 × the mean or a cap; the lightest zone that
    fixes it; 5-minute host and 10-minute zone windows; pinned and isolated zones never), `Recompute` (rows from the
    running zones: primary = where it runs, the backup kept while still good, a fresh static zone pinned, a dynamic
    zone's row removed when it stops), `CountedZone` (75/76, fenced, stop and `watchdog:db` not counted), the push
    (`PushJson`/`ParsePush`) and world's boot hint (`HintFor`), and the drain's `NextDrainStep`/`DrainWarning`.
  - **hs-control** (`hs-control/cluster.cpp`, `api/placement.cpp`): the rows read at start, recomputed every 5 s and
    at each host event, written on a worker; host rows from hellos (up or draining), link loss (down), drains,
    isolation starts (starting) and hs-node's crash-loop stop (failed), every connected host's row again every 60 s;
    the push to world at its hello, at each change and every 60 s; the rebalancer every 60 s (advice in GET cluster
    and the log); routes `GET cluster`, `POST hosts/{name}/drain|undrain|shutdown|log_level`, `POST
    zones/{zone}/{instance}/stop|isolate|clear` (audited `host.*`, `zone.*`; a host by its name or process name);
    WebSocket topic `cluster`. `hsctl cluster`, `hsctl host drain|undrain|shutdown|log-level`, `hsctl zone
    stop|isolate|clear`. GUI: the Cluster page (hosts, zones, weights, backups, drain, isolate, clear, stop, the
    advice) and a Zone hosts tile on the Status page.
  - **World** (`world/zone_host_link.cpp`): takes the `placement` op; an isolated zone boots only on its isolation
    host (none free: "no zone host can take"), a pinned or static zone on its primary when it can take it; an
    isolation host (its hello or the push) is never world's own choice; draining hosts from the push take nothing.
  - **Host** (`zone/zone_host_cluster.cpp`): a drain sets the deadline (the given one, else `drain_deadline_seconds`),
    warns every zone's players in chat at 5 and 1 minutes before (one warning at once when shorter; an Exec on the
    zone thread), stops every zone left at the deadline with `Stop{shutdown}`, and reports `drain_left_s` in hello
    and metrics; undrain clears it. `zone_host.hosts.<n>.isolation` makes the host an isolation host (`max_zones` 1).
  - **Test server config.** `utils/node/cutover/cutover.json` adds `zone_host.hosts.3` (isolation) and hs-node's
    `zonehost-3` (autostart false; it takes the free block when running: 3 of 4); runbook-cutover.md says so.
  - **Tests:** `PlacementTest` (18: weights and the average, HostsFrom, primary with caps, busy slots, ties and a 5/5
    spread, backup on another machine and never the primary or an isolation host, the isolation host choice, the
    rebalancer and its windows and caps, Recompute incl. a cleared zone on the isolation host, CountedZone, the push
    and hints, the drain steps, the SQL and its runtime qualification, migrations 35/36 qualified to `peq_runtime`,
    `IsolationEntries`, and `Cluster` with stand-in I/O: load, recompute, host rows, drain/undrain, isolate with a
    running and a configured isolation host, clear, zone stop, the idle isolation host stopped once);
    `ZoneHostClusterTest::DrainDeadlineTest`; `ZoneHostListTest::IsolationTest`;
    `HsHostProtocolTest::PlacementFieldsTest`; `DbRolesTest`; `HsControlWsTest` (topic `cluster`); `HsCutoverTest`
    (zonehost-3, host 3's settings, the shell test's 8 processes); GUI vitest `lib/cluster.test.ts`, router.
  - **Live** (for the integrator on the test server): `utils/hosts/smoke/h5_7.sh` (`config`, then `all`;
    `h5_7_idle.quest` for the optional probe). Not run here.
  - **Deviations.** (1) Weights: the hosts' metrics carry no NPC counts or tick percentiles yet, so a zone's weight is
    `1 + players / 10` from world's zone list (the formula takes the other terms when metrics add them). (2) The
    backup is recorded (row, GET cluster) but not told to the hosts: nothing uses it before S's continuous copies.
    (3) The rebalancer only advises (log, GET cluster) until S5-17's moves; new boots are steered by world's
    lowest-load choice and the pinned/static hint. (4) `hs_zone_placement` has two columns more than 6.4 (`zone`, the
    short name for hsctl and the GUI, and `updated_at`); `hs_zone_hosts` two more (`node`, `process`: which hs-node
    entry to start or stop). (5) The drain deadline and warnings are the host's (it owns
    `drain_deadline_seconds`); hs-control records the state and deadline. (6) `isolate` takes an extra `stop` flag
    (stop the zone where it runs so its next boot is on the isolation host); without it the zone moves at its next
    boot. (7) The live spread boots zones on world's console (`zonehost boot Z static`), not with probes and `#zone`.
    (8) A static zone's row stays after it stops (pinned): it prefers that host at its next boot. (9) The busy-zone
    cap (`max_busy_zones`, 6.3's "a free busy slot") is advisory until S5-17: `ChoosePrimary` applies it, but world's
    boot choice (`HostList::Choose`) gets no busy hint, so a restart of several formerly busy zones can put more than
    the cap on one host; the rebalancer then reports the breach in its advice (log, GET cluster) and nothing moves
    the zone until planned moves exist.
  - **Review fixes.** (a) `isolate --stop` while the isolation host is still being started no longer stops the zone
    at once (its players would get "zone unavailable": world boots an isolated zone only on its isolation host): the
    stop waits for that host's `host.hello` (GET cluster `pending_stops`; given up with a warning after 180 s; dropped
    by `clear`). (b) An isolated row whose configured isolation host is down (a restart of the container or hs-node,
    a crash, the idle stop) has its host started again by hs-control's tick (at most one ask per 60 s); an isolation
    host being stopped as idle is not chosen as a running one (it is started again once gone). (c) The placement
    routes read body fields with a type check (a wrong type is a 400, never an exception). (d) `hs_zone_hosts.started_at`
    is the hello's time (HostLinks' `since`), not refreshed by the 60 s rewrite. (e) Placement and host-row SQL run on
    one ordered lane (`SerialLane`, `hs-control/workers.h`), so a row's DELETE then INSERT, or a host's down then up,
    commit in order.

### H5-8 Release-aware hosts

- Hosts started from `releases/<sha>/bin/zonehost`; D5-2's version check on both links; drain-based rolling
  restart: start new hosts from the new release, drain the old ones with a deadline, stop each when empty. With S5-17,
  drains move zones instead of waiting.
- **Tests:** live: two releases side by side (the current build and the same build with a different `sha` folder);
  new zones go to the new hosts; with a static zone and an occupied zone on an old host, the old host empties by the
  deadline (before S5-17: the probe is kicked and, logged in again, is on a new host; after S5-17: it is moved with no loading screen); a
  host refused by D5-2's version check with a clear message.
- **Built** (branch `phase2/s5-h5-8`).
  - **Release-aware hosts.** A host started from `releases/<sha>/bin/` says its release in `host.hello` (`release`:
    the folder name of `/proc/self/exe`'s release, empty from `bin/`); world logs it, HostLinks and `GET cluster` show
    it per host, `hsctl cluster` has a RELEASE column (`*` on the preferred release). `hs-release` adds
    `bin/zonehost` to every release as a hard link of `bin/zone` (hs-node starts only release binaries over the link).
    A new `--like NAME` takes `zone_host.hosts.NAME`'s settings for a host whose own name has none.
  - **Preferred release.** hs-control keeps a preferred release (set by a roll): the `placement` op carries `prefer`
    (the connected hosts of that release) and world's `HostList::Choose` takes those first for a new boot when no
    build is asked for, so new zones land on the new hosts. A roll that fails or is aborted puts the preferred release
    back to what it was before it.
  - **Roll hold** (review fix). From its start until its pair is done, the T host is held: the `placement` op carries
    `reserve` (`{T: n}`, n = R's zones still to move there) and T is left out of `prefer`. World's `Choose` sees n fewer
    free slots and ports on T, so new boots cannot take the room R's moves need (when no other host can take a boot,
    it is not booted rather than squeezed onto T). `GET cluster` shows `roll_hold` and each host's `roll_reserve`.
  - **Rolling restart** (`hs-control/host_roll.cpp`, `POST hosts/roll`, `GET hosts/roll`, `POST hosts/roll/abort`;
    `hsctl host roll RELEASE [--hosts A,B] [--deadline S] [--parallel N] [--mode shadow|bytes] [--cold-ok]`,
    `host roll-status`, `host roll-abort`). Pairwise, one host at a time, fewest players first: start T =
    `<base>-<sha7>` on a free block (`zonehost-<T>`, release T, `--host T --like <base> --ports {ports}`,
    `ports: "spare"`), wait for its hello (`start_timeout_s`, 180), drain the old host R with the deadline (900 s),
    move R's zones to T with S5-17's planned move (quietest first, at most `parallel_moves` (2) at once, 2 tries each
    with 10 s between them; a refusal before the move reached R, such as a host list not caught up, is not a try),
    wait until R is empty, stop R's hs-node entry; R's block is then free for the next pair.
    - **No kick without `cold_ok`** (hot-patch-ops.md 7.4, 7.7). A zone whose second try fails pauses the pair: after
      the moves in flight the roll ends `failed` and R is undrained, so the zone and its players stay on R. The same
      when R's deadline is less than 60 s (a quarter of a shorter deadline) away with zones not moved. Only with
      `cold_ok` (`--cold-ok`) is such a zone left to R's drain deadline, which saves and kicks its players.
    - A failure (T never says hello, no free block, a drain refused or unanswered, a pause, T lost, R's stop refused)
      undrains R when it is connected (also after an unanswered drain, which R may have taken) and ends the roll
      `failed`; abort (in any phase, also while R empties) lets moves in flight end, undrains R, starts no new pair.
    - **Running again** after a failure: a T host that is connected, on T and on R's node is adopted (no start), so
      the remaining hosts can be rolled with the same command.
    - A host whose base name (without an earlier roll's `-<sha7>`) is longer than 16 characters is refused (its T name
      would be cut and a later `--like` would name no settings entry), as is a plan in which two hosts get one T name.
    - Every move is audited as `zone.move` (target key as `POST zones/.../move` writes it: the bare zone name for
      instance 0), the roll as `host.roll`.
    - **hs-control restart.** The R hosts a roll holds drained are saved in `<server>/state/host-roll.json`; a
      restarted hs-control undrains them once their link is up (before that no roll starts), so R's drain deadline
      does not kick their players. The roll itself is not resumed: run it again (its T hosts are adopted).
  - **Version window**: D5-2a's peer hello already refuses a host outside the window on world's and hs-control's links
    (nothing new; checked live with `HS_SERVERTALK_WINDOW`).
  - **Tests:** `HostRollTest` (22: names, options, the plan's refusals, a full two-pair roll on a fake Io, move failure
    then deadline with `cold_ok`, deadline margin and deadline passed, hello timeout, no free block, abort, T lost,
    preferred hosts in `HostList::Choose` and the `placement` op, `release` in the hello, `--like`; review fixes: the
    hold and `reserve` in hs-control, the push and world's choice, the preferred release restored, Recover after a
    restart, the retry back-off and plan refusals, the pause, abort while emptying, adopting T, an unanswered drain,
    long names); `test-hs-release.sh` checks `bin/zonehost`. Live:
    `utils/hosts/smoke/h5_8.sh` (release, ps, seed, roll, check, version, back, clean).
  - **Deviations, for the owner to accept:**
    - The roll is in hs-control's memory, not in the database: a restart of hs-control ends it (it is not resumed;
      running it again adopts its T hosts). Only the hosts it drained are kept (a file in `state/`), so the restarted
      hs-control undrains them and nobody is kicked at their deadline. If that file cannot be written (logged), an
      hs-control restart leaves R drained and its deadline kicks its players unless `hsctl host undrain` is run in
      time. D5-6c's deploy roll is meant to drive this API and own resuming.
    - No `release` column in `hs_zone_hosts`: the release is the live hello's. The preferred release is kept until a
      new roll or an hs-control restart.
    - The new hosts are dynamic hs-node entries (not in `hailstorm.json`): after a container or hs-node restart
      `zonehost-1`/`-2` come back from `bin/` and the T entries are not started.
    - Isolation hosts are not rolled; an old release without `bin/zonehost` (made before H5-8) cannot be rolled onto;
      host names over 16 characters (without `-<sha7>`) cannot be rolled.
    - The reserve on T holds as many slots as R has zones to move; while it lasts, a new zone that no other host can
      take is not booted (its player waits for world's autoboot timeout) rather than taking a moving zone's room.
    - The API needs `cluster.manage` and `deploy.run` (not owner-only like `proc.start` with a spec). No GUI page:
      `GET cluster` shows the release per host and the preferred release.

### H5-9 Memory (sub-slices H5-9a, H5-9b, ...)

- One per item of 4.8's "later" column: `ZoneStore`, skill caps, tasks, titles and tributes, NPC scaling, factions,
  evolving items, quest bodies per content version; then the allocator test.
- **Tests per sub-slice:** an equality test (the shared snapshot reads the same as a per-thread load); `hs_mem.sh`
  before and after with a host of 10 zones; the item's reload path live (for example a task edit applied while two
  zones on one host run).
- **H5-9a: the per-boot leaks and the allocator test. Built** (branch `phase2/s5-h5-9a`). H5-5a's open RSS growth
  (+48 MB over 50 stops and starts of freporte) was a leak, not fragmentation: the heap's bytes in use grew with RSS
  (about 1 MB per cycle) while its free bytes stayed flat, and `malloc_trim` gave nothing back.
  - **How it was found.** A scratch stack beside the test server (its own MariaDB 11.8 container with the phase one
    dump, `world database:split` and `database:updates`, world and the host in a container of the server image; no
    test server process or database touched) and an ASan build of the zone (`-DEQEMU_SANITIZE=address`, `build-asan`).
    LeakSanitizer at the host's end after 7 boots of freporte: 7.2 MB in 791 allocations, 7.18 MB of it one stack.
  - **Fix: the raycast mesh (stock).** `MyRaycastMesh`'s constructor allocated a zeroed buffer for the face normals
    (`KSM::AllocatePageAligned`, 12 bytes per triangle: about 1 MB for freporte, 0.4 MB for soldungb), then set the
    pointer to null, so `getFaceNormal` made them again on first use and the first buffer was never freed. A process
    that exits hid it; a host booting the zone again kept every copy. The constructor no longer allocates them (they
    are made on first use, as stock meant, and freed with the mesh).
  - **Fix: LDoN trap entries (stock).** `Zone::LoadLDoNTrapEntries` made a `LDoNTrapTemplate` per entry and dropped it
    for the template the entry names (about 1.5 KB per boot).
  - **Left, known:** each ended zone thread keeps its event loop's memory (H5-5a's wave 9 fix keeps the loop, never
    walked or run): about 3 KB per zone thread, the only leak LeakSanitizer still reports (indirect, through the
    loop). A failed start costs about 2 KB of heap.
  - **Heap numbers on the control FIFO.** `mem` writes `<FIFO>.mem` and logs `allocator=glibc rss_kb in_use free
    mapped` (glibc's `mallinfo2` over every arena: in_use growing is a leak; RSS growing with in_use flat is memory the
    allocator keeps); `mem trim` adds a second line after `malloc_trim(0)`. In an ASan build `mem` also prints the live
    heap by allocation stack (`__sanitizer_print_memory_profile`) to the host's stderr.
  - **Allocator test (the plan's "Memory reduction").** After the fix, glibc as it is: 50 cycles of freporte then 50
    of soldungb with qeynos2 and qeynos running, RSS +2.8 MB and +1.8 MB, in use +1.2 MB and +0.5 MB. No allocator
    change is needed for growth; `MALLOC_ARENA_MAX`, mimalloc and jemalloc are not taken (a smaller steady footprint,
    if wanted, is a later sub-slice with its own measurement).
  - **Measured** (`utils/hosts/smoke/h5_9a_mem.sh` on the scratch stack, host with qeynos2, qeynos, freporte, 50
    cycles each of freporte and soldungb):

    | | freporte RSS | freporte in use | soldungb RSS | soldungb in use | host after (hs_mem.sh private) |
    |---|---|---|---|---|---|
    | before (this branch without the two fixes) | +55.5 MB | +50.2 MB | +20.8 MB | +19.8 MB | 323.3 MB |
    | after | +2.8 MB | +1.2 MB | +1.8 MB | +0.5 MB | 251.9 MB |

    LeakSanitizer after 4 cycles each of freporte and soldungb (with qeynos2): 34 KB in 110 allocations, all the kept
    event loops of 11 zone threads (before: 7.2 MB after 7 boots of freporte).
  - **Tests:** `ZoneMemoryTest` (heap numbers follow an 8 MB allocation; five 80,000-triangle meshes made and released
    leave the heap's in use where it was, which fails without the fix; the face normals are still made on first use:
    a raycast's hit normal on a flat grid is (0, 0, ±1)); `ZoneHostTest::ControlLineTest` (`mem`, `mem trim`, bad
    arguments; `AllocatorNameTest`). In a sanitizer build (ASan, TSan or MSan, told at compile time) `ReadHeapStats`
    reports `allocator=sanitizer` with heap numbers of 0 and the heap checks are skipped: the sanitizer's allocator is
    not glibc's, and `mallinfo2` (libasan intercepts only `mallinfo`, libtsan neither) would read glibc's idle arena.
  - **Deviations, for the owner to accept:**
    - **No LSan gate in CI.** The risk table's "under LSan in CI" is not built: the only leak check is the manual
      `ASAN=1` mode of `h5_9a_mem.sh` (and the ASan run above), so a new per-boot leak in zone code that needs the
      database (a `Zone::Load*`) fails no automated test until someone runs the script. `ZoneMemoryTest` gates only the
      raycast mesh. Open follow-up: an ASan/LSan job that boots and stops a zone (needs a database in CI).
    - **The measurement's host size.** The design asks for `hs_mem.sh` before and after with a host of 10 zones; the
      numbers above are a host of 3 zones plus the cycled one. The 10-zone measurement is a live step for the
      integrator (`HOST_ZONES` with 10 zones in `h5_9a_mem.sh`).
  - **Live** (for the integrator): `utils/hosts/smoke/h5_9a_mem.sh` (no player: a host of its own on 7075-7099,
    CYCLES stops and starts of each CYCLE_ZONES zone, RSS under 20 MB and in use under 5 MB per zone, `hs_mem.sh`
    before and after, `ASAN=1` for an ASan binary: only kept event loops may leak); `h5_5a.sh`'s step 7 also checks the
    heap's in use (under 5 MB over the cycles).
  - **Live on the test server (wave 10, 2026-12-15, the merged step 5 build):**
    - `h5_9a_mem.sh`, host of 3 (qeynos2, qeynos, freporte), 50 cycles each: freporte RSS +3.6 MB, in use +1.1 MB;
      soldungb RSS +2.1 MB, in use +0.5 MB. ALL PASS.
    - `h5_9a_mem.sh`, **host of 10** (qeynos2, qeynos, qeytoqrg, qrg, northkarana, southkarana, eastkarana, highpass,
      highkeep, innothule), 50 cycles each of freporte and soldungb: freporte RSS +2.9 MB, in use +1.7 MB; soldungb RSS
      +3.0 MB, in use +0.7 MB. `hs_mem.sh` private: **536.3 MB before** (10 zones), **646.5 MB after** (12 zones: the
      cycled freporte and soldungb left running), RSS 584.0 -> 694.3 MB. ALL PASS. This settles the host-size
      deviation above.
    - `h5_5a.sh` step 7 (wave 9's open FAIL): 50 stops and starts of freporte, RSS 304728 -> 306200 kB (+1.4 MB, was
      +48 MB), heap in use +379 kB, fds 46 -> 46. 41 PASS 0 FAIL (the two-player step skipped: no second GM account).
      `hs_mem.sh` private for the 3-zone host: 253.5 MB.
    - Not run: the optional `ASAN=1` leak run (no ASan build of the merged tree).
  - **Not in H5-9a:** the shared V-data snapshots (`ZoneStore`, skill caps, tasks, ...) are the next sub-slices
    (H5-9b, ...), one per item, each measured with a host of 10 zones.

### H5-9m Shared map format

- A prebuilt read-only map, water map and nav format, mapped with `mmap`, shared by every zone and host on a machine
  through the page cache; built at release time.
- **Tests:** an equality test (line-of-sight, `FindBestZ` and path queries give the same answers on 10,000 random
  points per zone as the parsed map); boot time of the ten largest zones before and after (target: `Zone::Bootup`
  under 1 s, the plan's number); `hs_mem.sh` with 10 instances of one zone.

### H5-10 Retire the legacy path

World now routes player, GM and console boots through zone hosts. The numeric server argument in
`#zonebootup 0 qcat` and `zonebootup 0 bazaar static` remains for script compatibility. Placement chooses
the host. A repeat request for an active zone reports the existing server. If no host can start a zone,
world refuses the request. There is no sleeping-process fallback.

Named `zone <shortname>` starts remain available for debugging. A failed start ends the thread, as does
shutdown. The launcher executable, world launcher links and boot-order switch have been retired. Keep
`spire.launcher_start` false. Spire rewrites a zero minimum process count to ten at startup.
That field cannot disable the launcher. Verify the process list after restart.

The owner waived the two-week stability run on 2026-12-18. See [the integration audit](step5-closeout.md)
for test evidence and remaining limits.

---

## 13. Questions for the owner

1. **Finish the zone object, or use `thread_local`?** Step 2 planned to move every per-zone global into `Zone` before
   step 5 (about 7,200 uses left, 251 converted). This design makes them `thread_local` instead, because a zone
   lives on one thread for its whole life, and keeps the conversion as optional clean-up.
   **Recommendation: `thread_local` (4.1)**, with the debug checks of 4.1. It gets a working host in a series of small
   slices instead of most of step 5, with today's behaviour per zone.
2. **Zone cap and hosts per machine.** **Recommendation:** `max_zones` 20, `max_busy_zones` 2 (busy: 40 players or a
   20 ms p95 tick), 2 hosts on the test server, `ceil(zones / 15)` and at least 2 on live (section 5).
3. **A zone whose tick never ends.** A thread can't be killed safely, so the only cure is aborting the host. A zone
   stuck in game or Lua code and a zone waiting on a stalled DB look alike from outside; the phase marker tells them
   apart. **Recommendation:** stuck in game or Lua: alert at 10 s, abort the host at 60 s, counted against the zone.
   Stuck in a DB call: alert at 10 s, leave it to the DB timeouts (world-ha W5-1a), abort only at 300 s, never counted
   against a zone. The alternative, never aborting, leaves every player on that host frozen until someone acts.
4. **Spire after the launcher is replaced (H5-6).** **Recommendation:** keep Spire's admin UI as an hs-node child with
   its launcher off until step 6 replaces its remaining parts (rules, accounts, player tools), and stop using its
   zone kill button.
5. **Quest Lua in a shared process.** **Recommendation:** remove `os.exit`, `os.execute`, `io.popen` and
   `os.setlocale` from quest states now (H5-4d); no script on the test server uses them. Leave `io` file access to the
   full quest sandbox already planned for step 5 (owner's answer 34).
6. **Single-zone mode after step 5.** `zone <shortname>` is the same code as a host with one zone.
   **Recommendation:** keep it for debugging and for tools, but not used by hs-node after H5-10.
7. **Network I/O and the world link per zone in step 5.** The plan's threading model puts socket I/O, acks, resends
   and compression on a few network threads per host, and the world connection on a host control thread. This design
   keeps them on each zone thread in step 5 (one world connection and one UDP socket per zone), with only the resume
   endpoint on the host thread. Cost: N world connections per host (20 per full host), a busy zone's packet work on
   its own game thread, and normal zone-ins can't share a port. **Recommendation:** accept this for step 5 and build
   the network threads in the performance work, starting from the resume endpoint's relay (4.11), where the 300-bot
   test can measure what they gain.
8. **Rolling restarts before seamless moves.** Before S5-17, the only way to empty a host holding a static zone or a
   zone with a player in it is to stop the zone, which sends its players through a loading screen. **Recommendation:**
   allow it with a 15-minute drain deadline and in-game warnings at 5 and 1 minutes, for deploys before S5-17; after
   S5-17 the deadline is only the fallback for a failed move. (Merged into step5-plan.md 4.5: S5-17 brings
   zone-state.md 7.6's loading-screen move, which empties a host without a kick; the deadline is the fallback.)

---

## Appendix: commands used for the measurements

```sh
# globals (section 3.1); objects from build.ninja of the step 4 build at ebd19823a
grep -o "zone/CMakeFiles/[a-z_]*zone.dir/[^ :]*\.o" build.ninja | sort -u      # 163
grep -o "common/CMakeFiles/common.dir/[^ :]*\.o" build.ninja | sort -u          # 167
objdump -tC <object>   # data objects (flag O) in .data*/.bss*/.tdata/.tbss, not .data.rel.ro

# uses (section 3.2)
grep -rhoP --include=*.cpp --include=*.h '\bentity_list\.' zone | wc -l

# memory (section 2)
awk '/^Private_Dirty|^Shared_Clean/' /proc/<pid>/smaps_rollup   # each zone process in hailstorm-server

# Lua hazards (section 3.7)
grep -rlE "os\.exit|os\.execute|io\.popen|os\.setlocale" test-server/runtime/quests test-server/runtime/lua_modules
```
