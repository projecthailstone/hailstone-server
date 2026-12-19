# Step 5: shared numbers and landing order

Phase two step 5 is five designs written in parallel. Together they deliver zone hosts, seamless moves and failover:

| Prefix | Design | What |
|---|---|---|
| H | [zone-hosts.md](zone-hosts.md) | Many zones per process, one thread each; host links; placement with primary and backup; hosts under hs-node |
| S | [zone-state.md](zone-state.md) | The versioned zone state format (HSZS/HSZD); planned moves, continuous copies, crash takeover, crash-loop protection |
| C | [client-resume.md](client-resume.md) | Resume token, reconnect, resync and merge: the client side of seamless moves (CR1-CR6) |
| W | [world-ha.md](world-ha.md) | World leader lock and epoch, warm takeover, character leases, units fenced at commit, save policy |
| D | [hot-patch-ops.md](hot-patch-ops.md) | Releases, hot patch, expand/contract migrations, hs-node, the harness, database protection |

This file is the list of record for every number the five designs share, and it sets the one landing order. When a
design and this file differ, this file wins and the design is corrected. All the corrections found while writing
this file have been made in the designs (section 2), including those from the first review of this file (section
2, rows 21-36).

**Integration status, 2026-12-18.** All 18 scheduled server waves are merged locally on
`phase2/step5-zone-hosts`. See the [closeout audit](step5-closeout.md) for regression results,
remaining live checks, client review and conditions for retiring the legacy path. The dated
entries below record progress at the time of each wave.

**Wave 1 merged and live-tested** (2026-12-13): H5-1, H5-4d, S5-1, W5-0 (scripts; its live
run is still to do), W5-1a (custom migration 16, `hs_holders`), W5-2 (custom migration 17, `hs_counters`), W5-8, C5-1
and D5-1 on the server; C5-0 on client branch `zone-resume`. The work branch is `phase2/step5-zone-hosts`, cut from
step 4's `phase2/step4-content-db` (`ebd19823a`).

---

## 1. Shared numbers

Each number below was checked against today's code so that it clashes with nothing from steps 1-4. Section 1.12
lists the files that were checked.

### 1.1 Capability bits (`common/hailstone_protocol.h`, client `src/net/handshake_packets.h`)

| Bit | Name | Owner | Slice |
|---|---|---|---|
| 0-2 | `HAILSTONE_CAP_CONTENT_FEED`, `_POLICY`, `_LIVE_TABLES` | step 4 (`common/hailstone_protocol.h:42-46`) | built |
| 3 | `HAILSTONE_CAP_RESUME` | client-resume.md | C5-1 (server), C5-1c (client) |
| 4 | `HAILSTONE_CAP_SELECT_MESSAGE`: the client shows `OP_HailstoneSelectMessage` (0x1446) at character select. Every Hailstone Server world offers it (`HAILSTONE_SERVER_CAPS`). Character-select only (`HAILSTONE_CAPS_SELECT_ONLY`): not counted in `caps.held`, ignored by the deploy plan (hot-patch-ops.md 4.1 rule 6) | world-ha.md 5.11, hailstone-native.md 7 | W5-4n (server, wave 7), W5-4nc (client, wave 7) |
| 5-31 | free. management.md's step 6 in-game tools take the next free bit | | |

`HAILSTONE_PROTOCOL_VERSION` and `HAILSTONE_MIN_CLIENT_PROTOCOL` stay at 1 (`common/hailstone_protocol.h:37-38`).
Raising the minimum is owner question 4.5. It comes after CR3 and CR4 ship, as its own release.

### 1.2 Client opcodes (RoF2 `utils/patches/patch_RoF2.conf`, `common/emu_oplist.h`)

| Opcode | Name | Direction | Owner | Slice |
|---|---|---|---|---|
| 0x1443 | `OP_HailstoneResume` (offer, move, accepted, refused, resync begin and end; kinds in client-resume.md 3) | S→C | client-resume.md | C5-1 |
| 0x1444 | stock `OP_GuildRemove` (`patch_RoF2.conf:136`). **Not ours, never reuse** | | | |
| 0x1445 | `OP_HailstoneResumeRequest` (header magic "HSRQ", format 1; kind 1 hello, kind 2 fence, kind 3 resync request; client-resume.md 4.2) | C→S | client-resume.md | C5-1 |
| 0x1446 | `OP_HailstoneSelectMessage` (magic "HSSM", format 1; a reason code and UTF-8 text shown at character select; layout in hailstone-native.md 7). Only to clients with bit 4; sent just before the stock `OP_ZoneUnavail` | W→C, world stream | world-ha.md 5.11 | W5-4n |
| 0x1447-0x144f | free (checked: not in `patch_RoF2.conf`, not in the client's `opcodes_rof2.inc` or `src/`) | | | |

The resume hello is kind 1 of `OP_HailstoneResumeRequest` (0x1445): an ordinary application packet whose payload
after the opcode is exactly 136 bytes, and the first application packet on a new session. The zone's `RoF2_resume`
signature (client-resume.md 7.1; registered by the zone only, never by world) recognises a new stream by that first
packet: opcode 0x1445 and length 136, `OP_AckPacket` ignored, as the zone signature does. A 135- or 137-byte packet
does not match. Kind 2, the fence (12 bytes), goes on the old session after a move; kind 3, the client-asked resync
request (12 bytes), on the current zone stream (C5-4a).

### 1.3 ServerOPs (`common/servertalk.h`)

Steps 1-4 use 0x47A0-0x47A8 and 0x47B0-0x47B3 (`common/servertalk.h:295-308`).

| Value | Name | Direction | Owner | Slice |
|---|---|---|---|---|
| 0x47A9 | `ServerOP_HailstoneResumed` | zone→world | client-resume.md 3.3 | C5-5 |
| 0x47AA-0x47AF | free | | | |
| 0x47B4 | `ServerOP_HsPeerHello` (`SERVERTALK_VERSION`, `MIN_PEER`) | every peer, both ways | hot-patch-ops.md 4.2 | D5-2a |
| 0x47B5 | **free**. The world handover is the `world.handover` op, not a ServerOP (section 2, row 3) | | | |
| 0x47B6 | `ServerOP_HsReloadGeneration` | world→zone hosts | hot-patch-ops.md 9.2 | D5-8 |
| 0x47B7-0x47BF | free | | | |
| 0x47C0-0x47C7 | free. zone-hosts.md's earlier 0x47C0-0x47C2 are dropped; H uses the HsCluster link | | | |
| 0x47C8 | `ServerOP_HsCluster` (JSON envelope, magic HSCL) | world↔zone hosts | world-ha.md 2.1 | W5-3; H ops added in H5-5c |
| 0x47C9 | `ServerOP_HsZoneState` (HSZS/HSZD blobs, forwarded messages, move control; frame kinds 1-3 S5-17's, 4 copy control and 5 copy state S5-19's: `copy.open`, `copy.close` (with `final`), `copy.heartbeat`, `copy.resync`) | zone host↔zone host on the state link | zone-state.md 8.1, 16.19 | S5-17, S5-19 |

**Grown struct:** `ServerZoneIncomingClient_Struct` gains `u64 hailstone_session` and `u8 hailstone_local` (C5-1).
C5-1 makes the value: world draws a random 64 bits (libsodium `randombytes_buf`) once per world login, when the
character enters the world from character select, keeps it across zoning and passes it in this struct
(client-resume.md 5.2). W5-4a (wave 2) writes that same value into `hs_character_online.session_id` when the zone
takes the lease, and tests that the two are equal. C5-1 does not need the lease table. World and zones
restart together, as content-feed.md already requires for grown structs. D5-2a's ABI tool must report this as a known
grown struct.

**JSON ops on links** (not numbers, but they must not collide):

| Link | Ops | Owner |
|---|---|---|
| HsCluster (0x47C8, HSCL, world↔hosts) | `world.hello`, `zone.resync`, `world.resync_done`, `world.handover` (world→hosts), `client.intent` (world→hosts, W5-4b), and H's ops: `zone.start`, `zone.stop`, `zone.move`, `host.shutdown`, `host.drain`, `metrics`, `zone.unpaused` and the others in zone-hosts.md 6.1. All of W's ops, including the `world.hello` sender and `world.handover`, are built in W5-3. S's routing ops (S5-14, zone-state.md 16.10): `zone.owner` (host→world, with a reply of the same op) and `zone.owner_changed` (world→hosts). C's `resume.metrics` (zone→world, C5-8: each zone's resume counters until H5-6's host `metrics` carries them; sent only to a world whose `world.hello` has `resume_metrics`) | W (envelope, W5-3), H (H5-5c), S (S5-14), C (C5-8) |
| HsControl (0x47B0-0x47B2, THSC, hs-control↔world on world's servertalk listener) | step 4's ops plus `world.handover` (hs-control→world, with a reply), `deploy.request`, `deploy.status`, `release.caps`, `caps.held`, `resume.metrics` (C5-8: world answers the zones' last reports) | M, W, D, C |
| ZoneHost (host↔hs-control, port 3011) | THSC envelope on the **same three ServerOPs, 0x47B0-0x47B2**, with fixed directions on port 3011: `ServerOP_HsControlRequest` 0x47B0 hs-control→peer (a reply is expected when `request_id` ≠ 0), `ServerOP_HsControlReply` 0x47B1 peer→hs-control (same `request_id`), `ServerOP_HsControlEvent` 0x47B2 peer→hs-control (hello, metrics, `zone.*` reports). Ops: zone-hosts.md 6.1, plus `zone.backup` (hs-control→host: a zone's backup host and state link, sent on change and every 60 s) and the events `copy.stale` / `copy.fresh` (host→hs-control: a zone without a live backup copy, the 9.3 alert, and its end); S5-19, zone-state.md 16.19 | H (H5-6 adds the identity) |
| HsNode (hs-node↔hs-control, port 3011) | the same THSC envelope and the same three ServerOPs with the same directions. Ops: `node.hello`, `proc.start`, `proc.stop`, `proc.exit`, `release.fetch`, `metrics` (hot-patch-ops.md 6.3), `proc.restart` (D5-4a), `proc.started`, `proc.ready` and `proc.stop`'s signal `NONE` (H5-6) | D (D5-4a builds the 3011 listener) |

No new ServerOP is needed for port 3011: the listener is a different server from world's, and `hs-control/` already
encodes and decodes these three (`common/servertalk.h:304-306`, `common/hs_control_protocol.h`). The magic on 3011 is
always THSC; HSCL is only on the world↔host link.

### 1.4 Magics

Existing magics in the code: HSCQ, HSCF, HSCB, HSRG 0x47525348, HSSS 0x53535348, NMSP, HSZL 0x4c5a5348, HSQN, THSC
0x43534854, HSCI, HSHK 0x4b485348, HSAM 0x4d415348. The new ones below are all distinct from these and from each
other.

| Magic | Value | What | Owner |
|---|---|---|---|
| HSCL | 0x4c435348 | HsCluster envelope | W |
| HSZS | 0x535A5348 | full zone state | S |
| HSZD | 0x445A5348 | zone state delta | S |
| HSRS | 0x53525348 | resume packets on 0x1443 | C |
| HSRQ | 0x51525348 | resume hello and resync request | C |
| HSRT | 0x54525348 | resume token | C |
| HSSM | 0x4D535348 | `OP_HailstoneSelectMessage` (0x1446) | W (W5-4n) |
| HSTP | 0x50545348 | the tick page's header (`common/hs_tick_page.h`, format 1; D5-4a defines it, H5-4c writes it) | D, H |
| THSC | 0x43534854 (existing) | reused unchanged for HsPeerHello's JSON and for every message on port 3011 (ZoneHost and HsNode). HsPeerHello's header is frozen at THSC format 1 and read at any format from 1 up (`hs::peer::kHelloFormat`, D5-2a), so a THSC format bump never breaks the version window | M (built) |

zone-hosts.md's earlier HSZH magic is dropped: H uses HSCL.

### 1.5 Format version numbers

| Format | Starts at | Rule | Owner |
|---|---|---|---|
| HSZS/HSZD container `format` | 1 | each section also has a major and a minor. An unknown major of a non-droppable section is refused. Tags are never reused (`tests/zone_state/tags.lock`) | S5-1 |
| Resume packets, hello, token `format` | 1 each | sizes fixed by `static_assert` (hello 136, token 96, accepted 24, begin 24, end 20) | C5-1 |
| HSCL `format` | 1 | | W5-3 |
| `release.json` `format` | 1 | | D5-1 |
| `SERVERTALK_VERSION` / `MIN_PEER` | 3 / 1 (2 since D5-13: `ServerOP_HsContentInvalidate` format 2, sent only on links at 2; 3 since D5-8: `ServerOP_HsReloadGeneration`, sent only on links at 3) | a peer out of range is refused at hello | D5-2a |
| `control_api` / `node_protocol` | 1 / 1 | in `release.json` | D5-1, D5-4a |
| Crash record `logs/crash/<host>-<pid>.rec` | one text line per crash | written with plain `write(2)` by the crash handler | H5-4c |
| Tick page | format 1 | a shared page per host. hs-node reads it after a `SIGKILL` | H5-4c (writer), D5-4a (reader) |

### 1.6 Tables and migrations

Step 4's rule that "engine tables are made by their owning code when missing" does **not** apply in step 5. Every new
step 5 table or column is a **custom migration** in `database_update_manifest_custom.h` with `phase: expand`. Other
designs' "made when missing" wording is replaced by this rule. **One exception:** `hs_migrations_applied` is made by
D5-3a's runner itself, first thing, because the runner needs it to record the migrations (including the one that
would otherwise make it).

**Runtime and logs tables also need `db_roles.cpp`.** A manifest entry can only choose player or content
(`content_schema_update`, `common/database/database_update.h:29`). A table reaches the runtime or logs schema only
because `hs::db::QualifyTables` rewrites its bare name, and it does that only for names in the `kRuntime` and `kLogs`
lists (`common/database/db_roles.cpp:13-47`; every other table is Player). So the slice that creates a runtime or
logs table also adds it to `kRuntime` or `kLogs` (the lists are sorted: `In` uses `std::binary_search`,
`db_roles.cpp:56-60`) and to databases.md's table list, in the same commit as the migration. A missing entry puts the
table in the player schema of a split server, and the test server is split
(`test-server/runtime/hailstorm.json`: `"runtime_schema": "peq_runtime"`). Each such slice adds a case to
`tests/db_roles_test.h` and runs a check on a split test DB that the table exists in its own schema and not in the
player schema. The tables: runtime `hs_zone_hosts`, `hs_zone_placement` (H5-7), `hs_reload_generations` (D5-8); logs
`hs_process_events` (H5-6), `hs_zone_incidents` (S5-21), `hs_event_summaries` (D5-14).

Step 5 started from custom version 15 and assigned versions 16 through 39 in landing order.
See `CUSTOM_BINARY_DATABASE_VERSION` in `common/version.h`.

D5-3a adds the `phase` field. When it lands, it gives `phase: expand` to every custom entry already merged without
one.

| Table | DB | Made by (slice) | Columns owned by |
|---|---|---|---|
| `hs_counters` | player | W5-2 | W (world epoch, group and raid ids) |
| `hs_holders` (with `proc_start`) | player | W5-1a (the migration; wave 1). W5-1b writes the world rows, W5-4a the zone rows; neither makes the table | W |
| `hs_character_online` (`token`, `transit`, `session_id`, `unit_seq`, `save_seq`) | player | W5-4a | W. `unit_seq` and `save_seq` are bumped by the fence update (W5-5c) and read by S's save match (zone-state.md 7.5) |
| `hs_ground_items` | player | S5-11 | S |
| `hs_zone_effects` (kinds 1-7) | player | S5-12 (custom migration 30, wave 6) | S (zone-state.md 10.1). W only states requirements R-W1-R-W3 on it |
| `hs_zone_owner` (epoch, uid era, lease) | player | S5-13 | S |
| `hs_migrations_applied` | player | D5-3a: the runner makes it first thing (the one exception to the migration rule above) | D |
| `hs_releases`, `hs_deploys`, `hs_deploy_steps` | player | D5-6a | D |
| `hs_backup_runs` | player | D5-10 | D |
| `hs_content_holds` | content | D5-6b | D |
| `hs_zone_hosts`, `hs_zone_placement` | runtime (+ `kRuntime`) | H5-7 | H |
| `hs_reload_generations` | runtime (+ `kRuntime`) | D5-8 | D |
| `hs_process_events` | logs (+ `kLogs`) | H5-6 | H (D's hs-node writes rows through hs-control) |
| `hs_zone_incidents` | logs (+ `kLogs`) | S5-21 | S |
| `hs_event_summaries` | logs (+ `kLogs`) | D5-14 | D |
| `rule_values`: `Character:AutosaveIntervalS` 300 → 45 | player | W5-6 (custom migration 31, wave 6) | W |
| `object_contents.hs_last_user` (a world container's last user by character) | player | WC (custom migration 32, wave 7; owner's answer 2026-12-14) | S (zone-state.md 16.13) |
| Primary keys on the keyless tables | player, content | D5-9 | D |

These names are **dropped**: `hs_zone_item_ledger`, `hs_character_save_seq`, and the "ledger" of earlier drafts. All
three are replaced by `hs_zone_effects` and the lease's sequence columns.

### 1.7 Rules (`common/ruletypes.h`)

Step 5 added `Hailstone Server`, `ZoneState` and `Deploy` alongside the existing `Network` category.

| Rule | Default | Owner | Slice |
|---|---|---|---|
| `Character:AutosaveIntervalS` (existing, `ruletypes.h:76`, 300) | 45, plus the `rule_values` migration | W | W5-6 |
| `Character:SaveOnQuestReward` | true | W | W5-6 |
| `Hailstorm:LeaseMode` | 0 (off), 1 shadow, 2 enforce | W | W5-4a |
| `Hailstorm:UnitMode` | 0 (off), 1 units, 2 fence (live tests only: no poison, world-ha.md 6.10), 3 fence and poison | W | W5-5b-d |
| `Hailstorm:BusyRefusal` | true (acts only while the lease worker's last heartbeat failed, `LeaseMode` 1 or 2; owner answer 4.24, world-ha.md 6.12) | W | W5-5d |
| `World:HailstoneResume` | false | C | C5-1 |
| `Zone:ResumeHoldLinkDead` | true | C | C5-1 |
| `Zone:ResumeBufferKB` | 256 | C (used by S5-15) | C5-1 |
| `Zone:ResumeHelloPerIPPerS`, `Zone:ResumeHelloPerCharPerS`, `Zone:ResumeSilenceMS`, `Zone:ResumeTokenLifetimeS`, `Zone:ResumeRefreshS`, `Zone:ResumeRequestMinIntervalS` | client-resume.md 3.3 | C | C5-1 |
| `Network:ZoneKeepaliveMS` | 9000 (stock, `common/net/reliable_stream_connection.h:279`). Hailstone Server's config sets 500. Applies per stream to clients sent an offer (kept for the stream's life, also when `World:HailstoneResume` is turned off), capped at half `Zone:ResumeSilenceMS` (client-resume.md C5-3 notes) | C | C5-3 |
| `ZoneState:` 20 rules: `DeltaIntervalMS`, `RefreshSeconds`, `FullEverySeconds`, `KeepFulls`, `OwnerLeaseMS`, `OwnerRenewMS`, `LinkTimeoutMS`, `MoveFreezeBudgetMS`, `SourceHoldSeconds`, `ShadowsPerHost`, `SessionBlobMax`, `ResumeWaitSeconds`, `ReplayCreditSeconds`, `IdCooldownSeconds`, `CrashWindowMinutes`, `CrashRollbackSeconds`, `QuarantineDays`, `AllowLoadCommand`, `AllowFaultCommands`, `PersistGroundItems` | zone-state.md 14 | S | the category, `AllowLoadCommand` and `AllowFaultCommands` (false; true on the test server) in S5-2; `PersistGroundItems` (false) in S5-11; `DeltaIntervalMS` (200), `RefreshSeconds` (5), `FullEverySeconds` (30), `KeepFulls` (5), `LinkTimeoutMS` (1000) in S5-19; each other rule with the slice that reads it |
| `Deploy:HotpatchInGame` | false (true on the test server) | D | D5-7 |
| `Deploy:HotpatchMinStatus` | 255 | D | D5-7 |

Existing rules that step 5 reads unchanged: `Zone:ClientLinkdeadMS` (`ruletypes.h:390`),
`Zone:KillProcessOnDynamicShutdown` (`:409`, ignored in host mode), `Zone:StateSavingOnShutdown` (`:420`),
`World:ZoneAutobootTimeoutMS` (`:330`), `World:ClearTempMerchantlist` (`:343`, cold start only after W5-4b), and
`World:RequireHailstoneClient` (`:369`).

World timing settings go in `hailstorm.json`, not in rules, because world reads rules only after it becomes leader
(world-ha.md 2.4).

### 1.8 Configuration keys (`hailstorm.json`)

| Block | Keys | Owner |
|---|---|---|
| `control` | `host_port` 3011 | H |
| `zone_host.defaults` | `max_zones` 20, `max_busy_zones` 2, `stuck_alert_seconds` 10, `stuck_abort_seconds` 60, `stuck_db_abort_seconds` 300, `max_pause_ms` 750, `drain_deadline_seconds` 900, `control` | H |
| `zone_host.hosts.<n>` | `machine`, `address` | H |
| `zone_host.boot_order` | `legacy_first` (default) or `hosts_first`: whether world's `TriggerBootup` tries a zone host before a sleeping legacy process (H5-5c; read at world start) | H |
| `world.leader` | `holder_id`, `fence` **false**, `ping_ms` 1000, `fence_ms` 5000, `kill_after_ms` 8000, `lock_session_timeout_s` 10, `try_ms` 1000, `bind_retry_s` 30. With `fence` false (W5-1b's default) the watchdog, main-loop check and write gate log "would fence" and the process runs on; D5-4b sets it true on the test server, once hs-node restarts an exit 75 without counting it | W |
| `cluster` | `warm_boot` **false** (W5-4b: false keeps today's clears at every world boot; true boots warm unless `hsctl cluster cold-start`, question 4.25), `holder_heartbeat_ms` 2000, `holder_dead_s` 15, `zone_in_wait_ms` 5000, `lease_reconcile_ms` 10000, `transit_s` 60 (W); `world`, `control`, `db` addresses (D 10.4) | W, D |
| `node` | `id`, `control`, `ports` (test server after D5-4b: `7000-7099`), `block` 25, `spare_blocks` 1, `hang_kill_ms` 3000, `crash_limit` 3, `crash_window_s` 300, `log_days` 14 | D |
| `deploy` | hot-patch-ops.md 13.6 | D |
| `reload` | `history` 256 (16-100,000): the reload generations world keeps in `hs_reload_generations` (D5-8, hot-patch-ops.md 9.3) | D |
| `database` | `migrate_at_boot` true; `content_reads` (`mode` off, `credentials_file` content-reads.json, `gtid_wait_ms` 5000, `gtid_poll_ms` 20; zones only, D5-13) | D |

Key files: `resume.key` (C, mode 0600, next to hs-control's `secret.key`); `release.pub` (D, `deploy.release_key`).

### 1.9 Ports

Test server today (`test-server/docker-compose.yml:81-89`): UDP 5998-5999, 9000, 7000-7099, 7778 tcp/udp;
`127.0.0.1:3004→3000` (Spire); `127.0.0.1:3005→3010` (hs-control).

| Port | Proto | What | Owner |
|---|---|---|---|
| 3010 | tcp | hs-control HTTP (built) | M |
| 3011 | tcp | hs-control servertalk listener, built by D5-4a. It takes both the `HsNode` identity (D5-4a) and the `ZoneHost` identity (added by H5-6) and tells them apart by identity. Internal only, never published | D (listener), H |
| 9000 | udp | world. Only the leader binds it | W |
| 9001 | tcp | world servertalk in the harness (cluster network only) | D |
| 5998-5999 | udp | login (unchanged); a second loginserver in W5-8 uses 5996-5997 | W |
| 7778 | tcp/udp | UCS (unchanged) | |
| zone blocks of 25 | udp (+ tcp) | hs-node leases each zone host one block. **The block's first port is the host's resume endpoint (UDP) and its zone-state link (TCP, same number)**. The other 24 ports are zone ports | H, S, C, D |
| 7000-7099 | udp | from H5-5a until D5-4b: 7000-7049 world's legacy pool, 7050-7099 hand-started hosts. **From D5-4b: all of 7000-7099 is hs-node's pool** (4 blocks), because Spire's launcher is off and no legacy zone process runs | D |
| 7000-7199 | udp | harness (D5-12): zonehost-a 7000-7099, zonehost-b 7100-7199 (4 blocks each). The harness compose publishes 7100-7199 as well | D |

**Port budget.** A block is 25 ports (`node.block`), so every host, isolation hosts with `max_zones` 1 included, uses
one block. `node.spare_blocks` 1 keeps one block per machine for a T host or a restart. Checked against every live
test that starts hosts:

| Where | Blocks | Normal use | Most a live test needs | Tests that need it |
|---|---|---|---|---|
| single container, from D5-4b | 4 (7000-7099) | zonehost-1, zonehost-2, 1 spare, 1 free | 2 hosts + isolation host + T host on the spare = 4 | H5-7 isolate (3); H5-8 rolling restart, pairwise (3: the T host takes the spare, the emptied old host's block becomes the spare); D5-6b canary (3); S5-21 isolation while a canary or roll runs (4); D5-6c roll (3) |
| harness, each "machine" (D5-12) | 4 | one host, 1 spare, 2 free | host + isolation host + T host on the spare = 3 | chaos cases with isolation and a deploy on the same machine |
| before D5-4b (H5-5a to H5-6, hand-started hosts) | 2 (7050-7099) | up to 2 hosts | 2 | H5-5a, H5-5c, H5-6's scratch container (its own ports) |

`ss -ulnH` on the test host today shows UDP listeners on 7000-7099 (the running zones) and 7500-7519, and none on 7100-7499,
so publishing 7100-7199 for the harness clashes with nothing running on the machine.

### 1.10 Exit codes, locks, commands, events, API

- **Exit codes:** 75 means world fenced; 76 means zone host fenced (world-ha.md 2.5). hs-node restarts the process and
  does not count either one as a crash.
  `hs-node leader-check world` (W5-10, keepalived's track script): 0 a local world leads, 1 local standbys only,
  2 usage, 3 a local leader row stale or its process gone, 4 no local world row, 5 cannot check (config, DB).
- **Locks and holds:** `GET_LOCK('hs_world_leader')` with the world epoch in `hs_counters` (W).
  `hs_deploys.active` unique key (D). The `hs_content_holds` row `deploy`, taken under
  `GET_LOCK('hs_content_publish', 10)` (D). `GET_LOCK('hs_migrations', 600)` around every migration runner pass
  and `--mark-stale` (D5-3a).
- **GM commands:** `#zonestate` (S5-2, including the test-only `crash` and `hang` subcommands, gated by
  `ZoneState:AllowFaultCommands`), `#resync` (C5-2), `#hotpatch` (D5-7). **Events:** `player.resume` (C) and
  `zone.resumed` (S, the event-bus event after a load). H's host report that a paused zone ticks again is the
  HsCluster op `zone.unpaused`, so the two names don't collide.
- **hs-control API (version 1, added).** None of these collides with management.md's paths.

| Paths | Permission | Owner, slice |
|---|---|---|
| `GET cluster`, WebSocket topic `cluster` | `cluster.read` | H5-7 |
| `POST hosts/{name}/drain|undrain|shutdown|log_level` | `cluster.manage` | H5-7 |
| `POST zones/{zone}/{instance}/stop|isolate|clear` | `cluster.manage` | H5-7 |
| `POST zones/{zone}/{instance}/move` | `cluster.manage` | S5-17 |
| `POST zones/{zone}/{instance}/pin|unpin`, `GET cluster/incidents` | `cluster.manage` / `cluster.read` | S5-21 |
| `GET cluster/resume`, `POST resume/rotate` | `cluster.read` / `cluster.manage` | C5-8 / C5-1 |
| `POST cluster/cold-start` | `cluster.manage` | W5-4b |
| `POST world/handover` | `cluster.manage` | D5-5 |
| `GET processes`, `POST processes/{name}/start|stop|restart` | `cluster.read` / `cluster.manage` | D5-4a |
| `GET releases`, `GET releases/{sha}`, `POST releases/{sha}/verify` | `deploy.read` / `deploy.run` | D5-6a |
| `POST deploys`, `GET deploys`, `GET deploys/{id}`, `POST deploys/{id}/pause|resume|rollback|commit|abort`, WebSocket `deploy/<id>` | `deploy.read` / `deploy.run` (+ `deploy.rollback`) | D5-6a-c |
| `GET metrics` | `cluster.read` | D5-7 |
| `GET backups`, `POST backups/run` | `backups.read` / `backups.run` | D5-10 |

New permissions: `cluster.read`, `cluster.manage`, `deploy.read`, `deploy.run`, `deploy.rollback`, `backups.read`,
`backups.run`. **C5-1 adds all seven and the role grants below** in hs-control's permission list and role table,
because it is the first slice with a path that needs one (`POST resume/rotate`). Later slices only use them.

| Role | Gets |
|---|---|
| owner, admin | all |
| GM | `cluster.read`, `deploy.read` |
| content developer, read-only | `deploy.read` |

### 1.11 Shared interfaces and their one owner

| Interface | Owner | Users |
|---|---|---|
| Process parent: hs-node in every container | D (D5-4a) | H5-6 (host entries), W5-9, W5-10 |
| hs-control's servertalk listener on port 3011 (THSC on 0x47B0-0x47B2) | D (D5-4a, with the `HsNode` identity) | H5-6 adds the `ZoneHost` identity and its ops |
| hs-control permissions and role grants (1.10) | C (C5-1) | D5-4a, H5-7, S5-17, S5-21, W5-4b, D5-5, D5-6a, D5-7, D5-10 |
| `#zonestate` and its `crash`/`hang` test subcommands | S (S5-2) | H5-4c, S5-21 tests |
| Crash record `.rec` and the tick page | H (H5-4c) | D5-4a reads them, S5-21 counts from them |
| Host resume endpoint and `RelayedStream` | H (H5-5d) | C5-5, C5-6 |
| `BufferedStream`, `AttachStream`, placeholders | S (S5-15) | C5-4b, C5-5 |
| Per-thread DB connections (`thread_local` `database`/`content_db`) | H (H5-3c) | W's units |
| Units, fence and poison | W (W5-5b-d) | S5-11, S5-12, S5-13, S5-16 |
| The HsCluster link | W (W5-3) | H5-5c adds ops |
| The zone-state link (0x47C9) | S (S5-17) | S5-19 |
| `hs_zone_effects` | S (S5-12) | W5-7 checks R-W1-R-W3 on it |
| The loading-screen move (zone-state.md 7.6) | S (S5-17) | C5-5 for `nocap` clients; every planned move before CR4 |

### 1.12 Files checked for clashes

- `common/servertalk.h`: all 244 `ServerOP_` defines.
- `utils/patches/patch_RoF2.conf`: Hailstone opcodes 0x1430-0x1442, and `OP_GuildRemove=0x1444` at line 136. Wave 7 (W5-4n): 0x1446-0x144f are not in it, and not in the client's `src/net/opcodes_rof2.inc` or `src/` (its only `0x144a`/`0x144b` is a comment about prompt ids); client bits 0-3 only in `src/net/handshake_packets.h` on `zone-resume`.
- `common/hailstone_protocol.h:37-48`.
- Client `src/net/handshake_packets.h:37-45`: bits 0-2 only. 0x1443 and 0x1445 do not appear in the client source.
- `common/ruletypes.h`: categories, plus every rule named above.
- `common/version.h:45`, plus the manifest's custom entries 12-15.
- The magics in `common/` and `world/`.
- management.md's API list.
- `test-server/docker-compose.yml:81-89`, `test-server/scripts/hst-setup` (Spire's `launcher` block and
  `launcher_start: true`) and the container `command:` (Spire is its main process).
- `common/database/db_roles.cpp:13-47` (the runtime and logs lists) and `common/database/database_update.h:22-31`.
- `ss -ulnH` on the test host for the UDP ports in use (7000-7099 and 7500-7519 today).
- The servertalk frame length is a u32 (`common/net/servertalk_server_connection.cpp:172-181`), so HSZS frames of
  about 1 MB fit on the state link.

---

## 2. Conflicts found and how they were fixed

| # | Conflict | Fix (designs corrected) |
|---|---|---|
| 1 | Item durability: S said W owns `hs_zone_effects` and the lease's `save_seq`. W said S owns a ledger and `hs_character_save_seq` | **S owns `hs_zone_effects`** (kinds 1-7, S5-12). The lease gets `unit_seq` and `save_seq`, bumped by W5-5c's fence update. There is no ledger table and no `hs_character_save_seq`. NPC deaths in the crash window are kind 4, written in the death's unit (world-ha question 5 is now settled). |
| 2 | Process parent: H said hs-node everywhere (no adoption; 3 crashes in 300 s; logs kept 14 days). D said hs-control in the control container, with adoption (5 crashes in 10 min) | **hs-node is the parent in every container, and nothing adopts.** hs-control is one of its children and commands it. hs-node upgrades by re-exec in place: `execve` keeps the pid, so the children stay its children. Crash-loop stop at 3 abnormal exits in 300 s; `node.log_days` 14. Owner question 4.1 confirms the parent; 4.37 the limits (taken as recommended). |
| 3 | World handover: W and D each said 0x47B5 belonged to the other | **No ServerOP.** `world.handover` is an op on HsControl (hs-control→world, with a reply) and on HsCluster (world→hosts). D5-5 adds `POST world/handover` and `hsctl world handover`. 0x47B5 stays free. |
| 4 | Two worlds on one machine: W used two network namespaces; D used one control container | **One control container** (owner question 4.9, because the owner's plan says separate Docker networks). One published 9000/udp can't be in two namespaces on one address. A new leader SIGKILLs a same-machine old leader, matching on pid and `hs_holders.proc_start`, before it binds (world-ha.md 11.2). |
| 5 | Per-thread DB connections were built twice (W5-5a, H5-3c) | **W5-5a is merged into H5-3c.** W5-5b then needs only W5-1b. |
| 6 | Placeholders: S used a null stream, C used `BufferedStream` | **S5-15 builds `BufferedStream`, `AttachStream` and placeholders**, and needs only C5-1. C5-4b needs S5-15. |
| 7 | The seamless redirect was built twice (S5-18 and C5-5) | **S5-18 is merged into C5-5.** |
| 8 | Dependency cycle S5-20 ↔ C5-6 | S5-20 no longer needs C5-6; C5-6 needs S5-20. |
| 9 | Dependency cycle H5-7 ↔ S5-21 | H5-7 builds isolation hosts with a manual `isolate`; S5-21 adds the automatic trigger. |
| 10 | Dependency cycle H5-6 ↔ D5-4a ↔ D5-4b | D5-4a needs only D5-1. H5-6 needs H5-5c and D5-4a. D5-4b (the test server cutover) needs D5-4a and H5-6. |
| 11 | Hung host: D sent SIGKILL at 3 s, S wanted a core | **SIGABRT** at `node.hang_kill_ms` 3000, then SIGKILL 5 s later (zone-state.md 9.1). One crash record `.rec`; S's "breadcrumb" is this record. |
| 12 | The zone-state link had no port and no opcode | A servertalk connection to the target host's TCP port with the same number as its UDP resume port. Identity `ZoneState`, `ServerOP_HsZoneState` 0x47C9. Built by S5-17; S5-19 adds the delta stream. |
| 13 | `ServerOP_HailstoneResumed` had no number | 0x47A9. |
| 14 | Port 3011 was claimed by both H and D | One listener for both identities. |
| 15 | New tables: some designs said migrations, others "made when missing" | All step 5 tables are custom expand migrations from 16 on (1.6). |
| 16 | The processes API had no owner | D5-4a. |
| 17 | The reload history table had no name | `hs_reload_generations` (runtime DB, D5-8). |
| 18 | client-resume.md said the decoy-zone move of zone-state.md 7.6 could not work | It works. Evacuation already uses a decoy zone (`zone/zoning.cpp:996-1024`, with the real target in `zonesummon_id`; `zoning.cpp:123-124` routes `EvacToSafeCoords`). On the client, `DoTeleportB` moves locally only for the current zone; another zone id goes through `MoveToZone`/`OP_ZoneChange` (client `src/net/game_connection.cpp:3460-3500`). client-resume.md 8.3 now has option d (a loading-screen move) and recommends it for clients without resume. |
| 19 | Section references were stale (zone-state 9.3 → 9.4, 7.4 → 7.5, 7.3 → 7.4; S5-6 → S5-16 for groups; S5-3 → S5-5/S5-6 for bots and auras) | Fixed in client-resume.md. |
| 20 | H5-8 named D5-2; D5-12 needed "S5-10, W5-4, W5-5"; D5-6b needed S5-7 | Corrected to D5-2a; S5-20, W5-4b and W5-5d; S5-17. |

Found by the first review of this file and fixed in the designs:

| # | Conflict | Fix (designs corrected) |
|---|---|---|
| 21 | W5-1b (wave 2) sent `world.hello` and `world.handover` in the HsCluster envelope that W5-3 builds in wave 3, and used W5-2's `world_epoch` without needing W5-2 | W5-1b keeps the leader lock, the epoch increment and the fence; it needs W5-1a and W5-2. The `world.hello` sender, its host-side check and both sides of `world.handover` move to W5-3. |
| 22 | C5-1 (wave 1) set `hailstone_session` to `hs_character_online.session_id`, made by W5-4a in wave 2 | C5-1 makes the value (random per world login, kept across zoning) and passes it; W5-4a (now needing C5-1) stores it as the lease's `session_id` and owns the equality test (1.3). |
| 23 | `hs_holders` was made by both W5-1b and W5-4a, in the same wave, with no dependency between them | The migration moves to W5-1a (wave 1); W5-1b and W5-4a only write rows. |
| 24 | H5-6 turned Spire's launcher off in the live test-server config one wave before D5-4b starts hs-node, so nothing would start the game | Every test-server config change (launcher off, `minZoneProcesses` 0, compose, `hst-setup`) is D5-4b's. H5-6 changes only its scratch container's config. |
| 25 | After D5-4b hs-node had only 7050-7099 (2 blocks), too few for isolation and T hosts | From D5-4b hs-node gets all of 7000-7099 (4 blocks); the harness publishes 7000-7199. Port budget table in 1.9. |
| 26 | Runtime and logs tables made by custom migrations would land in the player schema without `db_roles.cpp` entries | 1.6: each creating slice adds the `kRuntime`/`kLogs` entry, the databases.md line and a split-DB test. `db_roles.cpp` is an append-only hot spot. |
| 27 | No ServerOP for port 3011, and two magics (HSCL, THSC) named for it | Port 3011 uses THSC on the existing 0x47B0-0x47B2 with fixed directions (1.3). zone-hosts.md 6.1 corrected. |
| 28 | Several heavy edits of `zone/client_packet.cpp`, `zone/worldserver.cpp`, `world/zonelist.cpp` and `zone/main.cpp` in the same wave | Full editor lists in 3.1; waves re-sequenced so each wave has at most one heavy edit per file (3.3). |
| 29 | "All new behaviour is off by default" was false for W5-1b's fence, S5-11, W5-4b, W5-6, H5-4d, H5-4c and S5-13 | New gates: `world.leader.fence`, `ZoneState:PersistGroundItems`, `cluster.warm_boot`, and S5-13's self-stop only at `Hailstorm:UnitMode` ≥ 2. W5-6, H5-4d and H5-4c change behaviour on purpose; 5 row 1 lists the questions to answer before each wave. |
| 30 | Live tests used slices that land later | Each split into an at-merge part and a part re-run by the later slice (3.2, "Deferred live tests"). H5-7 and S5-17 need D5-4b. |
| 31 | S5-14 used the zone epoch from S5-13 (later) and shared `world/zonelist.cpp` with W5-4b in one wave | Until S5-13, zones register with epoch 0 and the newest registration wins; S5-14 and W5-4b are in different waves. |
| 32 | `#zonestate crash|hang`, the permissions and the 3011 listener had no slice or two | S5-2, C5-1 and D5-4a respectively (1.10, 1.11). |
| 33 | Decisions taken without the owner: conditional shared maps, one control container for both worlds, crash-loop limits, the idle-exit resync and the `/camp` hold | Questions 4.8, 4.9 and 4.13; the limits are taken-as-recommended item 4.37. |
| 34 | 4.27 (failover tool) was not a decision for now; 4.12 had only one safe answer | 4.27 moves to "Later" in section 4; 4.12 is taken-as-recommended item 4.38. |
| 35 | W5-7's live test needed an unapproved probe verb | It uses the existing `loot` verb and a test quest's log marker (world-ha.md W5-7). |
| 36 | Stale text: world namespaces, the hello's version numbers, the ABI tool's name, `Zone` owning the Lua parser, `zone.resumed` used twice, the runner-made table, `max_connections` set twice | Corrected: world-ha.md 3.1, hot-patch-ops.md 4.2, zone-hosts.md (`struct_abi.py`, `zone.unpaused`), zone-state.md 2.5 and 13, 1.6 above; `max_connections` 500 is D5-9's only. |

---

## 3. Slices and landing order

### 3.1 Rules for the waves

- A slice is ready when everything in "Needs" has merged.
- Slices in one wave can be built at the same time, each in its own git worktree
  (`git worktree add ../step5-<id> -b phase2/step5-<id>`), branched from the merged result of the earlier waves.
- **Client slices** are on hailstone-client branch `zone-resume` (from `content-feed`). They need the owner's approval
  first and are listed in their own column. Every client slice is checked against the stock test server
  (192.0.2.11), and none changes behaviour there: everything is gated on world granting bit 3.
- **Every wave leaves the server working.** Most new behaviour is behind a switch that is off by default, or behind a
  new process that nothing starts until D5-4b:

  | Switch | Default | Gates | Slice |
  |---|---|---|---|
  | `World:HailstoneResume` | false | bit 3, offers, resume | C5-1 |
  | `Hailstorm:LeaseMode` | 0 | online leases | W5-4a |
  | `Hailstorm:UnitMode` | 0 | units (1), fence (2, live tests only: no poison, world-ha.md 6.10), poison (3); also S5-13's self-stop, which acts only at 2 or more and logs below that | W5-5b-d, S5-13 |
  | `world.leader.fence` (`hailstorm.json`) | false | W5-1b's exit 75 on a lost lock or a 5 s DB stall: logged only while false. D5-4b sets it true, when hs-node (not Spire) restarts world | W5-1b |
  | `cluster.warm_boot` (`hailstorm.json`) | false | W5-4b's warm boot: while false every world boot clears merchants, groups and bazaar listings as today | W5-4b |
  | `ZoneState:PersistGroundItems` | false | S5-11's dropped items surviving a zone restart | S5-11 |
  | `ZoneState:AllowLoadCommand`, `ZoneState:AllowFaultCommands` | false | `#zonestate load`, `crash`, `hang` | S5-2 |
  | `Deploy:HotpatchInGame` | false | `#hotpatch` | D5-7 |

  Three slices change behaviour by default, on purpose, and need the owner's answer before their wave merges
  (section 5, row 1): H5-4d removes `os.exit`, `os.execute`, `io.popen` and `os.setlocale` from quest Lua (4.7,
  wave 1); W5-6 sets autosave to 45 s (4.22, wave 6); H5-4c's watchdog aborts a zone process stuck for 60 s (4.3,
  wave 8). Until H5-5c, `zone <shortname>` (single-zone mode) stays the path the server runs. The live smoke set
  (`tools/live_smoke.sh`) runs at every merge.
- **Append-only hot spots:** parallel slices add lines to the same lists:
  - `common/ruletypes.h`, `common/servertalk.h`, `common/emu_oplist.h`, `utils/patches/patch_RoF2.conf`;
  - `database_update_manifest_custom.h`, `tests/main.cpp`, `tests/CMakeLists.txt`, `common/CMakeLists.txt`;
  - `common/database/db_roles.cpp` (`kRuntime`, `kLogs`; keep them sorted) and databases.md's table list: H5-6,
    H5-7, D5-8, D5-14, S5-21.

  The second slice to merge rebases. Migration numbers are fixed at merge.
- **Real hot spots:** these files get real edits from several slices. The waves (3.3) keep each one to **at most one
  heavy edit per wave**:

  | File | Editors, in wave order |
  |---|---|
  | `common/dbcore.{h,cpp}` | W5-1a (1), W5-1b (2), W5-5b (3), W5-5c (4), H5-3c (5), W5-5d (6), H5-4c (8) |
  | `zone/client_packet.cpp` | W5-4a (2, the zone-in split), W5-5b (3, units in `Client::HandlePacket`), C5-2 (4, the `OP_HailstoneResumeRequest` handler beside the other Hailstone handlers at `zone/client_packet.cpp:291-295`), C5-3 (5, the offer after `CompleteConnect`), W5-6 (6, the merchant room check), C5-4b (7, events skipped in `CompleteConnect`), S5-16 (8, trades) |
  | `zone/worldserver.cpp` | W5-5b (3, units around `WorldServer::HandleMessage`), W5-3 (4, `world.hello`, `world.handover`, `zone.resync`) |
  | `world/zonelist.cpp` | S5-14 (5, the owner registry), W5-4b (6, the bazaar link-loss rule in `ZSList::Remove`), H5-5c (11, host free slots) |
  | `zone/main.cpp` | D5-3a (2, the boot refusal), H5-3a (3, the class Z globals defined at `zone/main.cpp:84-94`), H5-3c (5, the DB wiring at `:239-258`), C5-4a (6, the acceptor branch), H5-4a (7, the `main()` split), H5-4c (8, signal handling) |

  The H5-3 slices (globals made `thread_local`, all over `zone/`, these files included) are mechanical edits and do
  not count as the wave's heavy edit. In waves 3-6 the H5-3 slice merges first, and the S, C and W slices of the same
  wave rebase onto it.
- The H chain (H5-3a to H5-6, then D5-4b) is the critical path. Waves 7-13 are narrow because of it, and the S, W, C
  and D slices that don't need hosts are all done by wave 9.

### 3.2 Slice table

Side: **server** means this repo; **client** means hailstone-client (needs approval); **ops** means the test server
compose, the DB or scripts. "Wave" is the wave in 3.3.

| Id | What | Needs | Wave | Side | Tests (unit; live at merge) |
|---|---|---|---|---|---|
| H5-1 | Globals scanner, off-thread inventory, boot phase timing, memory script | - | 1 | server, tools | scanner on the tree; boot timings logged on the test host |
| H5-2 | Thread-safe `common` (send buffer pool, libc `_r`, opcode registration once, per-thread registry view) | H5-1 | 2 | server | TSan unit runs; live smoke set |
| H5-3a | Class Z core globals `thread_local`, `ZonePtr`, off-thread fixes (**merged and live-tested in wave 3**: `h5_3a.sh`, `zone tests:zone-threads`, tick time +0.52 % on qeynos2; the TSan gate waits on D5-2a's `ServertalkHelloTest`; zone-hosts.md H5-3a) | H5-2 | 3 | server | scanner CI check; live smoke set |
| H5-3b | Function-local singletons `thread_local static` (**merged and live-tested in wave 4**: `zone tests:zone-threads`, `h5_3b.sh` logs and quest 12/0, logger file:line prefix on the lease worker; `qtest.py` at its baseline; the TSan gate `hs_tsan_tests.sh` on the merged tree: 1073 tests, 0 reports; the tick-time comparison against a pre-H5-3b build not run yet) |
| ZX | Static-zone exit: the loop's handles closed before the loop goes, the world link safe to drop on a live loop, signal escalation (zone-hosts.md ZX) (**merged and live-tested in wave 4**: `zx_exit.sh` A-D PASS after the wave 4 fix: the websocket log hook is dropped before the server) | - | 4 | server | `zx_exit.sh` | H5-3a | 4 | server | the same |
| H5-3c | Per-thread DB connections (includes W5-5a; built on `phase2/s5-h5-3c`: `ScriptStore::Load` on the host's content connection is done here; one host connection serves the log and player event settings until the logging thread, zone-hosts.md H5-3c; **merged and live-tested in wave 5**: `h5_3c_db_threads.sh` 2/2 and 5/5, `zone tests:zone-threads` pass, `h5_3c.sh` PASS with 2 DB sessions per zone process and 31 of 151 connections; TSAN run not done) | H5-3b | 5 | server | `dbcore_thread_test`; `zone tests:zone-threads`; `h5_3c_db_threads.sh`, `h5_3c.sh`; live smoke set |
| H5-3d | Class V data `thread_local`; zone side of 3.10 (built on `phase2/s5-h5-3d`: commands and the client opcode handler tables per zone thread instead of a paused host-wide reload; `#reload opcodes` refused with more than one zone thread; host-shared reloads coalesced by `hs::SharedReload`; a zone pins the quest store at its own reload; zone-hosts.md H5-3d. **Merged and live-tested in wave 6** (2026-12-14): `zone tests:zone-threads` 61/0, `h5_3d.sh` 17/0 and its 3 log checks) | H5-3c | 6 | server | `HostSharedTest`; `zone tests:zone-threads`; `h5_3d.sh` with `h5_3d.quest`; live smoke set and reloads |
| H5-4a | `main()` split; one zone on a zone thread; inbox, `Exec` (built on `phase2/s5-h5-4a`: the host part loads the process copy of the rules for its own reads; no `uv_async_t` wake, the 32 ms tick bounds a command's wait; the host thread drops its boot registry pin; a throw out of the zone part is not caught (terminate, crash handler on the zone thread); zone-hosts.md H5-4a) **Merged and live-tested in wave 7** (2026-12-14): `h5_4a.sh` 11 PASS (the three zone CLI tests, `h5_4a.quest` 9/0, all 10 zone processes on a `z:<zone>` thread, `#zoneshutdown` of the empty qcat ends its process, no `[Crash]` line), `zx_exit.sh` A-D PASS, live smoke set and add-ons PASS; scanners and the TSan gate on the merged tree | H5-3d | 7 | server | `ZoneThreadTest`; `zone tests:zone-thread-start`; `h5_4a.sh`; live smoke set on the threaded path |
| H5-4b | `Pause`/`Hold`/`Resume`/`Abort`/`Stop`; frozen time (built on `phase2/s5-h5-4b`: an unreadable owner at the deadline keeps the pause and reads again each second; the EQ time of day stays world's clock, not shifted; `#zonestate pause [ms] [moved]` is the live tool; review fixes: an abandoned hold hands its players off like `moved_out`, a signal while paused runs the queued commands and reads the owner first, held world and API input is bounded, DB pings go by the steady clock while frozen; zone-hosts.md H5-4b) **Merged and live-tested in wave 8** (2026-12-15): `h5_4b.sh` 7 PASS (two pauses in combat resume at their deadline, the hold at epoch 1, SIGTERM of the held qcat ends abandoned with the players handed off, no crash line; no "dropped while the zone is frozen" line); `zone tests:zone-thread-start` 17/0, `zone tests:zone-threads` 61/0, `h5_4a.sh` 9 PASS and `zx_exit.sh` A-D PASS on the merged build; merge: H5-4b's `g_host_mode` folded into H5-4c's `common/zone_thread_flag.h` one | H5-4a | 8 | server | unit; live pause during combat (`h5_4b.sh`) |
| H5-4c | Per-thread logs, signals, zone key, crash record `.rec`, tick page, watchdog (abort at 60 s, question 4.3) (**built on `phase2/s5-h5-4c`**: `ZoneWatchdogTest`; live `h5_4c.sh`; signals taken by the host thread with `sigtimedwait`, not `uv_signal`; `kill -SEGV` replaced by `#zonestate crash`, plus `#zonestate hang db`; zone-hosts.md H5-4c) **Merged and live-tested in wave 8** (2026-12-15): `h5_4c.sh` 17 PASS (hang aborts at 63 s with `watchdog:game`, tick page, `.rec`, crash log; `hang db 75` logs `zone.db_stall`, no abort, no `zone.stuck` after it, the zone takes a new login; SIGTERM on the host thread ends it in 1 s; `#zonestate crash` record with signal 11). Live fixes: the crash log always gets a header line and says when gdb gave no trace (the test container has no sudo, so no gdb dump); the DB stall's end is read from the zone log (`zonestate hang db over after` is logged) and a second login checks the zone runs on, since a client link does not live through a 75 s stall. Merge: `BeginTeardown()` also at `EndZoneThread` and before the signal branch's settle; TSan gate 0 reports | H5-4a, S5-2 (`#zonestate hang`) | 8 | server | unit; live `#zonestate hang` (abort at 60 s) |
| H5-4d | Quest Lua without `os.exit`/`os.execute`/`io.popen`/`os.setlocale` (question 4.7) | - | 1 | server | quest tests |
| H5-5a | Host process `zonehost --host --ports`, several zone threads by a local driver (built on `phase2/s5-h5-5a`: `--zones` plus a control FIFO (`start`, `stop`, `list`, `shutdown`; status file) for stop and start of one zone while the others run; the block's first port kept for H5-5d; `zone_host.hosts.<NAME>.address` given to world; fix: a zone's teardown no longer stops the process's lease worker, the host does after the last zone; the 50-cycle test is a unit test with stand-in zones plus a live step, no LSan build; review fixes: a host zone thread that boots no zone ends (boot_failed, port and slot freed) instead of sleeping, and a failed start runs the per-zone teardown (no leak per retry); zone-hosts.md H5-5a. **Merged and live-tested in wave 9** (2026-12-15): `h5_5a.sh` 39 PASS 1 FAIL: three zones on `z:<zone>` threads of one process on 7051-7053, world sees `host:t1`, zonings and the reload broadcasts (each zone refuses `#reload opcodes global`), stop and start of one zone, `nosuchzone` boot_failed with no sleeper and +6.8 MB over 20 failed starts, open fds 41 -> 41 over 50 cycles, SIGTERM saves and ends every zone in 1 s, no crash line. **FAIL, open:** RSS grows ~1 MB per stop/start of freporte (+48 MB over 50 cycles, limit 20 MB; soldungb ~0.4 MB per cycle, also with `MALLOC_ARENA_MAX=2`, so not only per-thread arenas): a per-start leak or main-arena fragmentation, for H5-9 or an LSan run. Live fixes: a zone thread's kept event loop now gives back its fds at the thread's end (5 fds per zone stop: the host hit its 2048 fds after ~385 starts and aborted); the lease renewer names its thread (it kept the first zone's `z:` name); a `#reload commands` no longer leaves bot commands "not available" (stock); script fixes (host pid, cycle counter, sleeper and opcode checks). Not run: the two-player part (no second GM account)) | H5-4b, H5-4c, H5-4d | 9 | server | live 3 zones in one process |
| H5-5b | TSan host run (**built on `phase2/s5-h5-5b`**: `utils/hosts/smoke/h5_5b.sh` runs a TSan `zonehost` with 3 zones and playprobe clients, then 20 zones; CI's `tsan` job (TSan unit tests and the TSan host binary on every change to the zone host's sources, `libs/`, `tests/`, the build files or the TSan setup) and the self-hosted `tsan-host` job (section 5, row 13); zone-hosts.md H5-5b) **Merged and live-tested in wave 10** (2026-12-15): `h5_5b.sh` 41 PASS 0 FAIL, both runs TSan clean (run 1: 3 zones with the tour, reloads, a content apply 9 of 9, /find 20 path requests, the WebSocket subscribers across `stop`/`start`; run 2: 20 zones, every zone's reloads, content apply 26 of 26, 3.9-4.2 GB). The first runs found two races, fixed: `RetiredSpells::Zone()`'s table and the logger's `origination_info` (every line carried the last booted zone's name) are now thread_local; the script's NPC names had digits (`#spawn` drops them). TSan unit gate 1456/1456, 0 reports. Not run: two players at once (no second GM account); the CI runner (section 5, row 13) | H5-5a | 10 | server, CI | TSan clean with 3 zones and headless clients |
| H5-5c | World: ZoneHost link with H's HsCluster ops, host list, boot path (built on `phase2/s5-h5-5c`: `common/hs_host_protocol`, the host's `ClusterOps` and `h:world` link, world's `WorldZoneHosts`, `TriggerBootup`/`#zonebootup` routed to hosts, console `zonehosts`/`zonehost`, new key `zone_host.boot_order`; review fixes: a boot refused as `exists` is sent again after that zone's `zone.stopped` (at most 2 retries), a host zone thread is never taken as a sleeping legacy process, a lost host link fails every boot on it; zone-hosts.md H5-5c) **Merged and live-tested in wave 11** (2026-12-15): `host_zones.sh` 51 PASS 0 FAIL (one GM account: the second player skipped); the script now waits for the client's own 180 s no-data timeout after the host's kill -9 (a killed host sends nothing), reads the host's console form of the `stop [shutdown]` lines and finds world's once-logged boot order line anywhere in its log. By hand: a stop then an immediate boot gives `already has` then `zone.start sent again (retry 1 of 2)` and the zone up within 1 s; a kill -9 of the host during a boot fails the boot at once (the waiting player was sent to a legacy process by world's fallback, no 30 s wait); a zone-in during a host zone's stop went to a legacy process (best effort: Spire's sleepers stay, so the no-sleeper case was not run). World logs Warning to the console only on the test server (`logsys_categories`), so world's `boot ... failed` lines are not in its file log | H5-5b, W5-3 | 11 | server | live multi-zone test through world |
| H5-5d | Host resume endpoint and `RelayedStream` (built on `phase2/s5-h5-5d`: the endpoint on its own thread `h:resume` with its own loop; 5.4 steps 1-5 there (`HelloGate::Route`), then running: relayed to the zone thread (an `Exec`), whose acceptor runs all seven and attaches; being built: `refused` 4 and closed (not held: the client retries on a new session); neither: `refused` 3; a failed hand-over answered 4 (inbox full) or 3 (zone gone); review fixes: a zone close during a drain no longer drops the packets queued just before it, the resume port is test-bound first (a port in use gives no endpoint), a live zone-in check on the resume port; the struct strategy on the zone thread; a full relay queue closes the relay both ways; `resume_port` in `hello`/`hs_zone_hosts` left to H5-5c/H5-7; zone-hosts.md H5-5d) **Merged and live-tested in wave 10** (2026-12-15): `h5_5d.sh` 23 PASS 1 FAIL: the endpoint listens on 7050 (`h:resume`), refuses 3 (not owner) and 1 (tampered), routes and relays a hello to qeynos2, which attaches it as A1 with a 0x3ff resync and no new Client, holds the relay's loss, closes a stock zone-in on the port, stops on SIGTERM; the FAIL is the probe's own step: the attach closes the probe's old game session before the relayed accept reaches it, so the quest stops on that disconnect (a probe ordering race, server checks all PASS; a test-tool change on `zone-resume` would need the owner's approval). Script fix: it makes its log folder | H5-5a, C5-4a | 10 | server | probe `hello` reaches the right zone (`h5_5d.sh`) |
| H5-6 | Hosts under hs-node: host entries, the `ZoneHost` identity on D5-4a's 3011 listener, exit handling, `hs_process_events` (+ `kLogs`). **No test-server config change** (that is D5-4b's) (**Merged and live-tested in wave 12** (2026-12-16): custom migration 34 (`hs_process_events`, logs schema) applied at world boot, `d5_9_grants.sh` rerun (PASS); `h5_6.sh` in the scratch container `hs-h56` (removed after): 31 PASS 0 FAIL over ps, zones, kill9, crashloop, fenced, stop, control, events (3 zones in `zonehost-1`, kill -9 restart and rows, crash-loop stop after 3 exits, exit 76 never counted, `proc stop` with `host.shutdown` first and exit 0 without a signal, hs-node's no-signal stop line before the host's shutdown line, hs-control kill -9 leaves world and the host running). Live fix: the stop check counts the host's `stop [shutdown,]` lines (it found 0 of 3 before). Not run: none of the slice's steps) | H5-5c, D5-4a | 12 | server | in a scratch container only, with its own config (launcher off there) |
| H5-7 | Placement tables (+ `kRuntime`), primary/backup, drain with deadline, manual `isolate`, Cluster page (built on `phase2/s5-h5-7`: migrations 35/36 in the runtime schema, `hs::placement` policy and `hs-control/cluster.cpp`, the `placement` op to world, the host's own drain deadline and warnings, isolation host `zonehost-3` started on demand and stopped when idle, `GET cluster`, `hosts/*`, `zones/*`, `hsctl cluster|host|zone`, Cluster page and Status tile; rebalancing and the busy cap are advice only until S5-17; review fixes: an isolate's stop waits for a starting isolation host, an isolated zone's downed host is started again, ordered placement SQL; zone-hosts.md H5-7) **Merged and live-tested in wave 14** (2026-12-16): `h5_7.sh` ps 6/6, tables 8/8, drain 9/9, isolate 13/13, idle stop PASS, spread 11/11. Fixes: rows of static zones are pinned; the idle stop read a dangling host list and never fired; hs-control waits for world's boot migrations instead of crash-looping. The drain deadline kicks the player (a relog lands on the new host); zoning back without a relog needs H5-8 | H5-6, D5-4b | 14 | server, GUI | live drain and isolate on the test host (3 of 4 blocks, 1.9) |
| H5-8 | Release-aware hosts, drain-based rolling restart (built on `phase2/s5-h5-8`: `release` in `host.hello`, preferred-release placement, `bin/zonehost` in releases, `--like`, pairwise roll `POST hosts/roll` / `hsctl host roll` by S5-17's moves; review fixes: the pair's T is held (`reserve`, not preferred) until its R is empty, a failed or aborted roll restores the preferred release, no kick without `--cold-ok` (a zone that cannot move ends the roll and R is undrained), a 10 s retry back-off, abort while emptying, T adopted on a re-run, drained hosts kept in `state/host-roll.json` and undrained after an hs-control restart, long names refused; live test `utils/hosts/smoke/h5_8.sh`; zone-hosts.md H5-8) **Merged and live-tested in wave 15** (2026-12-16): `h5_8.sh release` (a throwaway key; `release.pub` removed by `clean`), `all` 41 PASS 0 FAIL (the roll of hosts 1 and 2 onto release T done in 31 s, 4 zones moved once each, frozen 109-152 ms, T held during pair 1, ecommons booted on T, the GM probe followed the move seamlessly and was never kicked, version-window host refused on both links), `back` and `clean` PASS; by hand: hs-control restarted mid-roll, host 1 undrained after its link came back and `state/host-roll.json` removed, the re-run adopted `1-<t7>`. Fixes: hs-node reads each host's watchdog pipe before judging a hang (a release's verify stalled its loop 10 s and both zone hosts were aborted); hs-node sends its releases with each metrics (a release staged after its hello was refused 404 by the roll); h5_8.sh's port-pool, kick and audit checks | H5-7, D5-2a, S5-17 | 15 | server | live rolling restart of 2 hosts, pairwise on the spare block |
| H5-9a.. | Memory: shared V-data snapshots, allocator (one sub-slice each). **H5-9a built** (branch `phase2/s5-h5-9a`): H5-5a's RSS growth was a leak (stock): the map's raycast mesh dropped a face-normal buffer at every boot (~1 MB per freporte boot); also LDoN trap templates; found with an ASan host on a scratch stack; `mem [trim]` on the control FIFO (glibc heap numbers); allocator test: glibc kept; 50 cycles RSS freporte +55.5 -> +2.8 MB, soldungb +20.8 -> +1.8 MB; zone-hosts.md H5-9a; deviations open for the owner: no LSan gate in CI (manual `ASAN=1` run), measured on 3+1 zones (10-zone run is a live step). Shared V-data snapshots: H5-9b.. **Merged and live-tested in wave 10** (2026-12-15): `h5_9a_mem.sh` ALL PASS with 3 zones and with a **host of 10** (hs_mem.sh private 536.3 -> 646.5 MB, the cycled zones left running; 50 cycles each: RSS +2.9/+3.0 MB, in use +1.7/+0.7 MB), settling the host-size deviation; `h5_5a.sh` 41 PASS 0 FAIL, its 50-cycle RSS check +1.4 MB (was +48 MB). Not run: the optional `ASAN=1` leak run. Still open for the owner: no LSan gate in CI | H5-5a | 10 | server | memory script before and after |
| H5-9m | Shared read-only map format, only if H5-1 shows maps dominate boot (question 4.8) | H5-1, H5-5a | 10 | server | boot timings |
| H5-10 | Retire the legacy path (sleeping processes, `eqlaunch`, launcher settings) | H5-6, H5-5c, two-week run waived by owner | Closeout | server | live smoke set; no legacy process left |
| S5-1 | HSZS/HSZD format library, digest, `tags.lock` | - | 1 | server | `zone_state_format_test` |
| S5-2 | Zone-level state, ids, timers; `ZoneState` rule category; `#zonestate save/load/verify/size/digest/diff` and the test-only `crash`/`hang` (`ZoneState:AllowFaultCommands`) | S5-1 | 2 | server | `zone_state_zone_test`; live `zs_zone.quest`; `#zonestate crash` and `hang` refused with the rule off |
| S5-3 | NPC core state; also the NPC-owned leftovers of S5-2 (zone-state.md 16.1): proximities (`proximity_list`), a spawn point's link to its NPC, a trap's hidden trigger NPC (**merged and live-tested in wave 3**, `zs_npc.sh`; zone-state.md 16.2) | S5-2 | 3 | server | round trip (a quest-made proximity included); `#zonestate size` |
| S5-4 | NPC combat and AI state (**merged and live-tested in wave 4**: `zs_ai.sh` 20 PASS on qeytoqrg after the live fixes: an idle NPC's guard anim, the walking timer after `AssignWaypoints`, the test buff; zone-state.md 16.4) | S5-3 | 4 | server | round trip mid-fight |
| S5-5 | Pets, swarm pets, bots, mercs, bot heal rotations (**built in wave 5**, review fixes in; `ZoneStateCompanionTest`; **merged and live-tested in wave 5**: `zs_pets.sh` 33 PASS on qeytoqrg after the fix for a buffed NPC pet depopped on load, merc checks skipped (no merc tables in the test DB); zone-state.md 16.7; its deviation, no bot, merc or player pet made for an absent owner, waits on the owner: zone-state.md 17.13) | S5-4 | 5 | server | live with a bot and a merc |
| S5-6 | Corpses, auras, beacons, encounters (C++) (**merged and live-tested in wave 5**: `zs_corpse.sh` 20 PASS; manual RoF2 loot and rez checks not done) | S5-4 | 5 | server | live corpse and aura round trip |
| S5-7 | Quest timers per zone keyed by uid (**merged and live-tested in wave 4**: `zs_quest_timer.sh` 20 PASS with `NPC_TYPE=4155` on qeytoqrg; zone-state.md 16.5) | S5-3 | 4 | server | live quest timer survives a load |
| S5-8 | Lua upvalue capture; refusal report (**built in wave 5**, zone-state.md 16.9: `ZoneStateLuaTest`; report: all 7,847 PEQ scripts capture at load, 381 of 384 stateful carry fully; review fixes: quoted path steps, removed handlers stay removed, module tables shared, safe reset in place, encounters left to S5-9, refusals logged at info; **merged and live-tested in wave 5**: `zs_lua.sh` 19 PASS with `NPC_TYPE=4155` on qeytoqrg) | S5-7 | 5 | server | capture tests; refusal report on the PEQ quests |
| S5-9 | Encounters by function name; 15 files rewritten; add-on `hs.state` (**built in wave 6**, zone-state.md 16.11: `ZoneStateEncounterTest`; section 19 at 1.1, section 20 at 1.0; report: 2,068 of 2,068 registrations in the 144 encounter files are named, so no file is rewritten. **Merged and live-tested in wave 6** (2026-12-14): `zs_encounter.sh` 22/0 on fresh zones, after the fix to `LoadedRegistrationOrder` (a kept inline registration took the carried one's saved position)) | S5-8, S5-6 | 6 | server, quests | live raid encounter round trip |
| S5-10 | Phase-one systems' records, singleton decisions; also runtime door changes (position, size, name, set by quests; zone-state.md 3.5, 16.1) (**merged and live-tested in wave 3**, `zs_systems.sh`; zone-state.md 16.3) | S5-2 | 3 | server | round trip per system; a door moved by a quest keeps its place |
| S5-11 | `hs_ground_items` in units, behind `ZoneState:PersistGroundItems` (false) (**merged and live-tested in wave 4**: `zs_items.sh` 11 PASS, its step 4b reworked to take the row while the zone is up; `GroundItemsLiveTest` 1/1; zone-state.md 16.6) | W5-5b | 4 | server | live with the rule on: drop, restart, pick up; with it off: today's behaviour |
| S5-12 | `hs_zone_effects` kinds 1-7 (**built on `phase2/s5-s5-12`**, zone-state.md 16.12; custom migration 30. **Merged and live-tested in wave 6** (2026-12-14): `s5_12_zone_effects_db.sh` PASS, `zs_effects_death.sh` 16/0 (in qeytoqrg), `zs_effects.sh` 6 PASS 2 FAIL: after the kill -9 and restart the world container opens empty, because stock `ItemInstance::ClearByFlags` clears droppable items when a new user opens it (last user null after a restart). **Open for the owner:** whether to change that stock behaviour) | W5-5c, S5-6 | 6 | server | unit; live world-container move across a zone kill -9 (takeover part: S5-20) |
| WC | World containers' last user by character id (owner's answer 2026-12-14): `Object::m_last_user_id`, `object_contents.hs_last_user` (custom migration 32), section 11 kind 3 at objects 1.2; the emptied container written back at `Object::Close` and after a clear (**built in wave 7** on `phase2/s5-wc`, zone-state.md 16.13: `WorldContainerTest`) **Merged and live-tested in wave 7** (2026-12-14): migration 32 applied; `zs_effects.sh` 12 PASS 0 FAIL (the 2 wave-6 FAILs gone: the same character finds its item after the kill -9; the new close round passes); its `OTHER_CHAR` round not run (no second GM character the integrator could log in) | S5-12 | 7 | server | `zs_effects.sh` (its 2 FAILs) with `OTHER_CHAR`: a different character clears |
| S5-13 | `hs_zone_owner` epoch and lease; self-stop (acts only at `UnitMode` ≥ 2) (**built in wave 9** on `phase2/s5-s5-13`: custom migration 33, rules `ZoneState:OwnerLeaseMS`/`OwnerRenewMS`, one renewer thread per process, zones claim their real epoch and world seeds it from the table, the zone participant's fence; `ZoneOwnerTest` 17/17 after review fixes (renewer reads a zone's watch only under its mutex, DB time counts as activity, world seeds only on a good read and adopts no epoch at `UnitMode` ≥ 2; long CPU ticks at `UnitMode` ≥ 2 and the unclaimed path below 2 are for the owner, zone-state.md 16.15); zone-state.md 16.15. **Merged and live-tested in wave 9** (2026-12-15): migration 33 applied at world boot; `s5_13_owner_db.sh` PASS (ZoneOwnerLiveTest 1/1); `s5_13_owner.sh` 28 PASS 0 FAIL (UnitMode 2: moved epoch and lease expiry stop the zone, the older process stops when a second takes the zone; UnitMode 1: "would stop" only, the lease held again after the lock, the stale process never promoted; UnitMode back to 0). Live fixes: the script reads the console with brackets dropped (the stock colorizer prints `epoch [3]:` as `epoch [3:]`); the renewer thread named `zone-owner`; its globals and thread registered for the scanners and `zone_globals.list`. Not run: `s5_14_routing.sh` (needs a second account)) | W5-5c, H5-4c | 9 | server | unit; live lease expiry stops the zone (UnitMode 2) and only logs at 1 |
| S5-13b | A lapsed lease no longer stops the zone by itself (owner answer 2026-12-15): at `UnitMode` ≥ 2 the zone re-reads its `hs_zone_owner` row and, when epoch and host are unchanged, re-takes the lease (conditional UPDATE) and runs on with a warning (tick length); a moved row, or a re-take that cannot be confirmed, stops it (abandon) (**built in wave 10** on `phase2/s5-s5-13b`: `hs::zone_owner::Retake`/`Reclaim`, `ZoneOwnerTest` 22/22; zone-state.md 16.16) **Merged and live-tested in wave 10** (2026-12-15): `s5_13_owner_db.sh` PASS, `s5_13b_retake.sh` 12 PASS 0 FAIL, `s5_13_owner.sh` 28 PASS 0 FAIL; the DB cut by hand (iptables in a helper container on the server's namespace): the zone stops without a re-take as designed, but about 35 s after the cut, not 4 s: its own thread was blocked in a DB query (W5-1a's timeouts), open for the owner (zone-state.md 16.16) | S5-13 | 10 | server | unit (unmoved re-takes, moved stops, a re-take racing a take loses); live `s5_13b_retake.sh`: a 5 s `#zonestate hang` at `UnitMode` 2 keeps the zone, an epoch moved in SQL during the hang stops it |
| DBT | Strict DB timeouts on a running zone at `UnitMode` ≥ 2 (owner answer 2026-12-15 after wave 10): `DBcoreOptions::ZoneUnitsStrict` (2 s connect, 3 s read/write, no retry after a timeout, a 2 s down hold in which statements fail at once), applied at the tick boundary once the zone runs (boots keep 10 s); the host's sessions (at start and at a rules reload), a separate content session and a quest's own connection too; one timeout per tick across a zone thread's sessions to one DB server (the thread's hold) (**built, merged and live-tested in wave 11** on `phase2/s5-dbt`, zone-state.md 16.17: `dbt_db_cut.sh` 10 PASS, the zone stopped itself 2.8 s after the cut, the process ended at 9.0 s, 2 `is down` lines (one per DB connection the thread used, not per session), no `zone.stuck`; the script finds the zone's DB connections through `/proc/net/tcp` in the server container; the runtime `#reload rules` check logged both directions) | S5-13b | 11 | server | unit `DbTimeoutsTest`; live `dbt_db_cut.sh`: an iptables cut at `UnitMode` 2 ends the zone within about 3-4 s |
| S5-14 | World routing per owner and epoch (epoch 0, newest registration wins, until S5-13) (**merged and live-tested in wave 5**: `s5_14_routing.sh` 7 PASS) | W5-3 | 5 | server | unit with synthetic epochs; live cross-zone tell after an owner change |
| S5-15 | `BufferedStream`, `AttachStream`, placeholders | C5-1 | 2 | server | unit (overflow rule); live part re-run by C5-4b |
| S5-16 | Players' records, groups, raids, trades, `save_seq` match; **bots, mercs and player pets made at their owner's resume from S5-5's held records** (**built on `phase2/s5-s5-16`**, zone-state.md 16.14: sections 13-17, the `Client` checklist test, the hold in `Zone::m_held_players`; review fixes: raid bot members, zone-in arrivals only for an owner away the whole time, player buffs fade and reapply their effects, item timers by slot and item id; live `zs_players.sh` written, not run) (S5-5 makes none for an absent owner; zone-state.md 3.3, 16.7, question 17.13, open) **Merged in wave 8** (2026-12-15); live: a one-login check (buffed GM, `#zonestate save full`, load in place, buff and player record kept, `verify` passed, `held none`) 8/0; `zs_players.sh` NOT run: it needs a second account (B), which the permission system refuses | S5-4, S5-5, S5-15, W5-5c | 8 | server | checklist test; live group across a load |
| S5-17 | Planned move: shadow, state link 0x47C9, pause, delta, epoch take, `MoveLeases`; loading-screen move (7.6); the recently freed ids with their age (`IdCooldownSeconds`, left by S5-2) **Merged and live-tested in wave 14** (2026-12-16): `s5_17_move.sh` 19 PASS 0 FAIL (abort, shadow move, bytes move back; freeze 120 ms shadow, 102 ms bytes). Fixes: the target accepts `zonehost-N`, the source's reply carries its op (hs-control answered 504), hosts on one node use 127.0.0.1 for the state link, bytes mode takes the owner change from `owner_changed` (it waited 3 s). Multi-account cases not run (only the .env GM account may log in) | S5-5, S5-9, S5-10, S5-12, S5-13, S5-14, S5-16, H5-4b, H5-6, D5-4b | 14 | server, hs-control | live `hsctl` move with probes (loading screen for every client before C5-5) |
| S5-19 | **Built** (zone-state.md 16.19). Continuous copies: deltas, rolling refresh, backup record map **Merged and live-tested in wave 15** (2026-12-16) on qeytoqrg (qeynos2 has its own player.lua): `s5_19_copy.sh` 9 PASS 2 FAIL: every delta's digest matched (513 at RefreshSeconds 5, 828 at 1), the faults (dropped delta refused by base_seq, wrong digest caught, 2 resyncs, 3 fulls, map good again), kept fulls 4 of at most 6; 34 KB/s sent (132 KB/s raw) at 5 s, 51 KB/s (201 KB/s raw) at 1 s. **FAIL: zone-thread time per delta avg 3.4 ms (5 s) and 4.3 ms (1 s), over the 2 ms budget** with about 200 NPCs and one GM (zone-state.md 8.2's step 2, serializing off the zone thread, followed in Wave 16). By hand: kill -9 of the primary host kept both backups' maps (written at once) and hs-control warned "no live backup copy"; the zone's return dropped the kept map and logged "a live backup copy again"; a stopped and restarted zone reopened its stream within 1 s. No Tracy capture, no 300-bot load | S5-17 | 15 | server | bandwidth measured; digest checks |
| S5-19b | **Integrated on phase2/wave16, live-tested** (2026-12-17, zone-state.md 16.19b). Worker encoding and diff. On qeytoqrg the zone thread averaged 1.305 ms per delta at 5 s refresh and 1.892 ms at 1 s, both within 2 ms. Subsequent [300-player runs](step5-closeout.md#copy-performance-with-300-players) exceeded 2 ms. | S5-19 | 16 | server | `s5_19_copy.sh` |
| S5-20 | **Integrated on phase2/wave16, partial live coverage** (2026-12-17, zone-state.md 16.20). Crash takeover on Qeynos2 with one GM in 2,813 ms and 327 ms, Qeynos during a canary in 413 ms. LeaseMode off. Ground pickup, a post-snapshot timer reward and a state-link disconnect passed. Combat, corpse loot, owner database partition and bazaar cases remain open. | S5-19, S5-11, S5-12, S5-13, S5-16, H5-7, D5-4a (H5-9m if needed) | 16 | server, hs-control | live `kill -9` of a host with probes; re-runs S5-12's and W5-4b's deferred parts |
| S5-21 | **Built and live-tested in wave 17** (zone-state.md 16.21). Crash-loop ladder, `hs_zone_incidents` (+ `kLogs`), automatic isolation, pin | S5-20, H5-7 | 17 | server, hs-control | live ladder rungs 1-4, cascade, hang |
| S5-22 | **Built.** Cold shutdown and boot through HSZS (replaces `zone_state_spawns`) | S5-9 (lands last) | 18 | server | live server restart keeps doors, NPCs, encounters |
| C5-0 | Probe verbs: `resume status`, `rebind`, `silence`, `blackout`, `stall`, `nocap`, `hello`, `expect-no-zone-load`, spawn dump | - | 1 | client (tools) | each verb against today's server |
| C5-1 | Resume numbers, packets, bit 3, opcodes, rules, `hailstone_session` (random per world login; W5-4a stores it in the lease), `resume.key`, token; the seven new hs-control permissions and role grants (1.10) | - | 1 | server | `hailstone_resume_test`; live bit granted; `hailstone_session` non-zero, the same across a zone change and new after a camp and login; `POST resume/rotate` refused without `cluster.manage`; stock check |
| C5-1c | CR1: client side of bit 3 and the offer | C5-1, C5-0 | 2 | client | client unit; stock check on the stock host |
| C5-2 | Same-session resync bracket, `#resync`, request handler, the idle-exit resync for bit-3 clients (question 4.13) (**merged and live-tested in wave 4**: `zone tests:client-resync` 49/0, `resync.sh` 18 PASS and the CR2 incarnation check skipped; client-resume.md C5-2 notes) | C5-1 | 4 | server | `hailstone_resync_test`, `zone tests:client-resync`; live `resync.sh` (`resync.quest`); incarnation check re-run by C5-2c |
| C5-2c | CR2: resync merge (**live-tested in wave 5** on the zone-resume client: `resync.sh` CR2=1 19 PASS, cr2 quests pass on the test host; stock check on the stock host: cr2_stock 13/0 and the 6 client suites pass with no feed or new-packet traffic) | C5-2, C5-1c | 5 | client | merge unit cases; stock check |
| C5-3 | Offers and keepalive, `Network:ZoneKeepaliveMS` (**merged and live-tested in wave 5**: zone test 57 checks, `offers.sh` 9 PASS; idle bandwidth in client-resume.md) | C5-1 | 5 | server | live offer cadence, idle datagram every 500 ms |
| C5-4a | Hello path, no attach; checks 5.4 (**built** on `phase2/s5-c5-4a`: `HelloGate`, `HelloStreams` (the stream lifecycle, unit-tested), `HsResumeAcceptor`, `RoF2::RegisterResume`; a hello that passes is answered `accepted` with resync 0 and nothing attached; client-resume.md C5-4a notes. **Merged and live-tested in wave 6** (2026-12-14): `hello.sh` 10/0; 50 hellos from one address all accepted, none refused 7) | C5-1, C5-3 | 6 | server | `hailstone_resume_hello_test`; live `hello.sh`: probe hello with valid/expired/tampered/replayed tokens |
| C5-4b | Same-host attach (A1, A2), held link death (**built** on `phase2/s5-c5-4b`: `DecideHold`/`HoldWindowMs`/`PlanAttach`, `Client::HoldLinkDeadForResume`, `ProcessResumeHold`, `AttachResume`, the acceptor's attach, hook `player.resume`, `#resync hold`; client-resume.md C5-4b notes. The design's rebind/silence/blackout table needs CR3: `reconnect.sh` runs it with `ENGINE=1` after C5-4c) **Merged and live-tested in wave 7** (2026-12-14): `resume_attach_cli.sh` 103 checks PASS; `hello.sh` 14 PASS (outcomes 1,1,2,attached); `reconnect.sh` parts a2, blackout, off, nocap PASS in qeytoqrg (qrg has an imported player.lua; `ZoneState:AllowFaultCommands` turned on for the run and back off); an A2 hello after 45 s idle in the hold attaches (the idle-drop fix). Part a1 (needs a second account, W) not run | C5-4a, C5-2, S5-15 | 7 | server | live `reconnect.sh` with probe verbs (A1 by `hello`, A2 by `#resync hold` + `hello`, 70 s blackout, rule off, `nocap`); re-runs S5-15's live part |
| W5-4n | The refused second login's sentence for Hailstone clients (owner answer 2026-12-14, wave 6 follow-ups): bit 4, `OP_HailstoneSelectMessage` 0x1446 sent by world just before `OP_ZoneUnavail`; stock RoF2 keeps `OP_ZoneUnavail` only (world-ha.md 5.11, hailstone-native.md 7) (**built** on `phase2/s5-rn`, unit tests pass; review fixes: bit 4 out of `caps.held`, shared `hs::caps` negotiation, opcode appended at the end of `emu_oplist.h`) **Merged and live-tested in wave 7** (2026-12-14): `w5_4b_warm.sh refuse` with `SELECT_MESSAGE=1` 5 PASS (`select message sent`, the probe prints the sentence); the stock variant (the script now passes `--nocap select-message` to a bit-4 probe) 4 PASS (`stock popup only`, "That zone is not available"). `caps.held` and the rollback plan not checked live (no hs-control token); `rof2refuse`/`hsrefuse` need a tester | W5-4b | 7 | server | `HailstoneSelectMessageTest`; live `w5_4b_warm.sh` part `refuse` (the `select message sent` line) and `rof2refuse` (none sent) |
| W5-4nc | Client side of W5-4n: advertise bit 4, decode 0x1446 on the world stream, show its text at character select in place of the generic popup of the `OP_ZoneUnavail` that follows (**live-tested in wave 7**: `w5_4nc_granted.quest` 2/0 on the test host, `w5_4nc_stock.quest` 3/0 on the stock host, the 6 client suites on the stock host unchanged) | W5-4n | 7 | client | decode unit cases; refused login on the test host shows the sentence; stock check on the stock host (bit never granted, nothing changes) |
| C5-4c | CR3: client resume engine and banner (**built** on hailstone-client `zone-resume`, 01f8321cb; **live-tested in wave 8** (2026-12-15) against the merged server: `cr3_resume.quest` 17/0, `cr3_replay.quest` 8/0 (refused 6), `cr3_stock.quest` 11/0 on the stock host, on Hailstone Server with the rule off and with `--nocap resume`; `rebind_death`, `silence_death`, `blackout_death` with `--nocap resume` 3/0 each; the six client suites on the stock host PASS with no feed or resume activity. `reconnect.sh` ENGINE=1 NOT run: it needs a second account (W). The real-client checks (banner at 2 s, refusals during a gap) are for the owner) | C5-4b, C5-1c, C5-2c | 8 | client | `reconnect.sh` with the real client; stock check |
| C5-5 | Planned moves seamless (former S5-18): `move`, input forwarding, session blob (**built** on `phase2/s5-c5-5`, wave 15: unit tests pass; placeholders built after the commit through the quiet stock zone-in, the lease taken over by its replace token, held hellos, frame kind 6; deviations in client-resume.md section 18, C5-5 notes; review fixes: forwarded opcodes travel by name, 7.4's column B gated row by row, the built placeholder's spawn sent to late zone-ins, a failed placeholder refuses 5 at once; live `move.sh` written, not run) **Merged and live-tested in wave 15** (2026-12-16): `move.sh` on qeynos2: 50 seamless moves answered Moved, no loading screen, 50 resumes, the freeze's tell delivered, every move attached as case B, 0 unknown opcodes, abort and nocap PASS; the probe's one FAIL is Fippy Darkpaw killed by the guards between a mark and its check (a game death, not the move); freeze 110-156 ms. Merge: the session chunk is state-link frame kind 6 (S5-19 took 4 and 5). Fixes: the player's pet keeps its saved entity id and is made without a spawn packet to its own client (it was replaced at every move); move.sh reads the probe's log line-buffered (every move landed after its checks), retries while the target still holds the zone, and matches nocap's InZone line | C5-4c, H5-5d, S5-16, S5-17 | 15 | server | live `move.sh`, 50 moves, `nocap` gets a loading screen |
| C5-5c | CR4: client side of `move` (**built** on hailstone-client `zone-resume`, 39ae1d0a2; **live-tested in wave 9** (2026-12-15): `cr4_move.quest` 13/0 on the test host (an injected move followed: fence sent, resumed at the owner in 212 ms, no zone load, 190 spawns kept; the zone logs "a resume fence with no move under way; dropped"), `cr4_stock.quest` 11/0 on the stock host (move ignored, stock link death after rebind); client-resume.md 3.4 has the 4 s hello wait of a move's resume) | C5-4c | 9 | client | built; live with C5-5; stock check |
| C5-6 | **Wave 17 passed** with ten clients in 2213–2248 ms. Crash takeover resume (cases C, D) | C5-5, S5-20 | 17 | server | live `kill -9` with 10 probes, ≤ 3 s |
| C5-6c | CR6: client side of takeover (built on client branch `zone-resume`, 4a69e491d and review 13c384d15, placement 6af4e1f7b; **wave 10:** `cr6_stock.quest` PASS 12/0 against the stock server (the stock host) and against Hailstone Server with `World:HailstoneResume` off. **Wave 17** takeover PASS 16/0. Case D and reassigned ids send the own spawn record with the new `player_id` when bit 1 or 2 is set) | C5-5c | 10 | client | built; live with C5-6; stock check |
| C5-7 | AFK return: client-asked resync (**merged and live-tested in wave 5**: `zone tests:client-resync` 67 passed, `afk_stall.sh` CR2=1 21 PASS; client-resume.md C5-7 notes) | C5-2 | 5 | server | live `stall 15` |
| C5-7c | CR5: client AFK trigger | C5-7, C5-2c | 6 | client | stock check |
| C5-8 | Resume metrics; `GET cluster/resume` (**built** on `phase2/s5-c5-8`; **merged and live-tested in wave 8** (2026-12-15): `resume_attach_cli.sh` 110 checks PASS; `metrics.sh` 41 PASS, 0 FAIL (counters equal the zone log lines; read_only 403; `hsctl cluster resume` TOTAL); heartbeat: every zone's AGE stayed at or under 31 s idle. Live fix: `metrics.sh` takes the A2 attach's close before the probe reads accepted as INFO, as `reconnect.sh` a2 does. Merge fixes: `kClientMembers` rows for the new Client members, the hs_globals allowlist and `zone_globals.list` for the per-thread counters. Not run: the unloaded-zone drop (needs `Zone:KillProcessOnDynamicShutdown` false) and the older-world check) | C5-4b | 8 | server | counters match probe runs |
| W5-0 | Measure today's world restart with zones up | - | 1 | test only | report in world-ha.md |
| W5-1a | `hs_named_lock`; `DBcore` timeouts and init command; the `hs_holders` migration | - | 1 | server | unit; live DB pause; `hs_holders` exists after boot |
| W5-1b | World standby, leader lock, epoch increment, world `hs_holders` rows, same-machine kill, bind retry; fence behind `world.leader.fence` (false) | W5-1a, W5-2 | 2 | server | live: kill -9 or STOP the leader (fence set true for the test); with fence false a 6 s DB pause only logs |
| W5-2 | `hs_counters`, group and raid ids from the DB | - | 1 | server | unit; live group ids after restart |
| W5-3 | HsCluster envelope; `world.hello` (sender and host check); both sides of `world.handover` (world release and exit, host side); `zone.resync` (**merged and live-tested in wave 4**: `w5_3_cluster.sh` restart, lowepoch and store all PASS) | W5-1b, W5-2, W5-4a | 4 | server | live world restart with zones up; a lower-epoch hello refused |
| W5-4a | `hs_character_online` leases (LeaseMode 1, then 2); zone `hs_holders` rows; the lease's `session_id` is C5-1's `hailstone_session` | W5-1a, C5-1 | 2 | server | `character_lease_test`; live second login; world log shows `hailstone_session` equal to the lease's `session_id` |
| W5-4b | World side of leases: warm/cold behind `cluster.warm_boot` (false), grace, cold-start command (**built in wave 6**, unit tests pass, review fixes in; world-ha.md 5.10. **Merged and live-tested in wave 6** (2026-12-14): DB suite PASS; `w5_4b_warm.sh` warm 8/0, dbpause 8/0 (the script now turns `world.leader.fence` on and reads `merchantlist_temp` from the runtime schema), refuse 3/0, flagoff 4/0; the parts rof2refuse, delete and gohome need a tester at an RoF2 client, not run. **Open for the owner:** the refused second login shows the client's generic "zone unavailable" popup, not the asked-for sentence, which no stock RoF2 packet carries at character select) | W5-3, W5-4a | 6 | server | live warm restart keeps groups and merchants (flag on); flag off: today's clears (test (c), bazaar move then host kill: S5-20) |
| W5-5b | Units (UnitMode 1) (**merged in wave 3**; `DbUnitLiveTest` 3/3 live; the 30-bot hour waits for 30 test accounts; a 3-bot 15-minute run (merchant buy and sell, a trade pair whose coin trade did not complete) passed: 79 units began, none failed, no item write in the catch-all; world-ha.md 6.9; **wave 5, with LOAD's 30 accounts**: the 30-bot hour passed, 6 PASS: 398 of 398 sessions, 2,972 units began, none failed, no item write in the catch-all, no transaction over 30 s) | W5-1b | 3 | server | `db_unit_test`; live 30 bots, 1 hour |
| W5-5c | Fence at commit (UnitMode 2), `unit_seq`/`save_seq` bump (**merged in wave 4**: `DbUnitFenceLiveTest` 1/1; `w5_5c_trades.sh` with 1 pair (6 trades, kill -9 at 3; zombie phase 17 units rolled back) all PASS after the wave 4 fix to the lease worker's lost wakeup; **wave 5, with LOAD's accounts**: 10 pairs, 1,008 trades, kill -9 at 360, 13 PASS 0 FAIL: zombie phase 16 units rolled back, items and coin unchanged, no guid in two rows) | W5-5b, W5-4a | 4 | server | 1,000 trades with kill -9 |
| W5-5d | Poison, audit (UnitMode 3) (**built in wave 6** on `phase2/s5-w5-5d`: poison set, `Touch` refusal, `Save` no-op, kick, retire refusal, `hs_audit_log` row via the lease worker, busy refusal `Hailstorm:BusyRefusal` (4.24), zone connection read timeout 10 s, the corpse-save unit for wave 5's bug; review fixes: stale corpses after a failed unit, trade/bazaar/barter refused with a poisoned side; `DbUnitPoisonTest`; world-ha.md 6.12. **Merged and live-tested in wave 6** (2026-12-14): `w5_5d_poison.sh` 10/0 once the zone connection's timeouts reach the live session (they were set on an open connection, so a paused DB held the zone and the trade committed afterwards; `DBcore::Reconnect`, and the rules reload applies them); a second run with the busy refusal: refusal PASS, but the trade click came while the zone was held by a read on a connection with no timeout (content), so it ran after the DB answered and committed normally (consistent, no poison). `w5_5b_units.sh UNIT_MODE=2` 7/7, check 3b PASS, 113 sessions) | W5-5c | 6 | server | live trade with the DB paused |
| W5-6 | Save policy: autosave 45 s, `SaveOnQuestReward`, merchant room check (question 4.22) (custom migration 31. **Merged and live-tested in wave 6** (2026-12-14): `w5_6_save_policy.sh` rules PASS, hand-in kept after kill -9 and one save for two rewards, AA buy kept after kill -9 (points 20 -> 19, spent 0 -> 1), full-bags buy kept the money and added nothing, durations 390 autosaves from 30 sessions in 600 s, autosave p99 3.7 ms (ceiling 20 ms); the script's inventory columns, hand-in NPC and merchant faction fixed) | W5-5b | 6 | server | live kill -9 after an AA buy |
| W5-7 | **Built.** R-W1-R-W3 checked on `hs_zone_effects` | W5-5d, S5-12, S5-20, S5-21 | 18 | server, test | crash window test (existing `loot` verb, a test quest's log marker triggers the kill) |
| W5-8 | `[login] addresses` policy key; second loginserver | - (step 4's N8a is built) | 1 | server, ops | live: a client pointed at 5996/5997 logs in through the second loginserver (failover part: W5-8c) |
| W5-8c | C-W1: client login address list | W5-8, owner approval | Later | client | stock check; stop the first loginserver → login through the second |
| W5-9 | UCS under hs-node; chat check (**built on `phase2/s5-w5-9`**: world's relay hold for UCS-bound messages, `hs-ucs-probe`, `utils/world_ha/smoke/w5_9_chat.sh`; world-ha.md 16, "W5-9 as built") **Merged and live-tested in wave 14** (2026-12-16): `hs-ucs-probe` self-test PASS; `w5_9_chat.sh config handover restart` 21 PASS 0 FAIL (UCS on the new world 3.9 s after the handover call; chat back 5.9 s after a UCS restart), with the GM's two characters. Script fix: the channel name is matched without case. Manual in-game steps not run | D5-4b | 14 | ops | live chat across a world handover (needs D5-5's `hsctl world handover`) |
| W5-10 | keepalived templates, `hs-node leader-check world`, runbook (**merged in wave 3**; `w5_10_leader_check.sh all` passed on one machine) | W5-1b, D5-4a | 3 (templates), Later (live) | ops | live test with a second machine (D5-15) |
| D5-1 | Releases, build id, `release.json`, signing (**built**, branch `phase2/s5-d5-1`; hot-patch-ops.md 3.6) | - | 1 | server, tools | live: run from `releases/<sha>/bin` |
| D5-2a | `ServerOP_HsPeerHello`, version window, ABI tool `struct_abi.py` | D5-1 | 2 | server, tools | live: old release refused |
| D5-2aF | D5-2a follow-up: servertalk/TCPConnection lifetime fixes (**merged in wave 4**; UCS kept its link across world restarts; TSan gate passed on the merged tree) | D5-2a | 4 | server | `hs_tsan_tests.sh`; live reconnect |
| D5-2b | Content registry per build (**merged and live-tested in wave 3**, `live-d5-2b.sh all`; hot-patch-ops.md 4.5.1) | D5-2a | 3 | server | two builds side by side |
| D5-3a | Migration runner phases, `hs_migrations_applied` | D5-1 | 2 | server | `database_update_test`; live boot refusal |
| D5-3b | Migration and DDL linters, `EnsureDdl` (**merged and live-tested in wave 3**, `d5_3b_live.sh 1 2 3 4`) | D5-3a | 3 | server, tools | linter fixtures |
| D5-4a | hs-node, the processes API, hs-control's 3011 listener (THSC on 0x47B0-0x47B2) with the `HsNode` identity | D5-1 | 2 | server | `hs_node_test`; scratch container |
| D5-4b | Test-server cutover to hs-node: compose `command:`, `hst-setup` and `eqemu_config.json` (Spire's launcher off, `minZoneProcesses` 0), `node.ports` 7000-7099, `world.leader.fence` true; way-back script (**Merged and live-tested in wave 13** (2026-12-16): `hs-cutover apply --restart` on the test server, `live-d5-4b.sh` ps 16 PASS, all (ps, zones, kill of each of the 7 entries, fenced exit 75, crash loop, drain) 61 PASS 1 FAIL (the drain booted a 21st zone on a host of max_zones 20), the drain alone again after the fix 4 PASS 0 FAIL, DRAIN 20 zones in 0.8 s, `restart` 6-11 s, the way back byte for byte (and equal to the owner's backup) with the 6 client suites passing on it, then the cutover again; probe `d5_4b_zone.quest` 7 PASS. Live fixes: `up -d --no-deps server` (never the db service); the launcher check's `pgrep -f` matched its own shell; the drain boots at most the host's `max_zones` 20; a zone starting on a host opens the content version `current` names (an idle host's own version was swept after two content applies: every boot failed with `no manifest`) | D5-4a, H5-6 | 13 | ops, docs | kill each process in turn; way back |
| D5-5 | World restarts in deploys; `POST world/handover` (**built in wave 14** on `phase2/s5-d5-5`: `hs-control/world_restart`, `hsctl world handover`, the handover mark for R-W3, the standby entry `world-b` with its own holder id; unit tests pass; hot-patch-ops.md 8.5) **Merged and live-tested in wave 14** (2026-12-16): `live-d5-5.sh all` 79 PASS 0 FAIL; every planned handover led in 471-1261 ms; zone host pids kept. Fixes: zones never passed the login key to their clients (Zone::GetAuth), so after a handover every zoning failed with "Bad/Expired session key"; a handover is refused at once while hs-control's world link is down; `--standby` naming the leader is refused although world's machine name differs from hs-node's; audit rows with result `refused` were lost to the ENUM. Also found in wave 14 (W5-1b's lock connection): on the loaded host the leader's heartbeat commit took 1-2 s, the lock connection's 1 s read timeout dropped its session and world fenced ("held by another connection") every few minutes, even alone; the timeout is 3 s now (below `fence_ms`) and no fence followed in the final regressions | D5-2a, D5-4b, W5-1b, W5-3 | 14 | server | live handover under 5 s with probes in zones (also W5-1b's handover case); chaos case 10 runs in D5-12 |
| D5-6a | Deploy plan and stage (**merged and live-tested in wave 4**: `live-d5-6a.sh all` PASS with a release signed by a throwaway test key; its migration is custom 20) | D5-2b, D5-3a, D5-4a | 4 | server | `deploy_plan_test`; live plan |
| D5-6b | **Integrated on phase2/wave16, live-tested** (2026-12-17, hot-patch-ops.md 7.2.2). Automatic and manual rollback, publish hold, control restart and pause at the roll passed on the test server. Deploy 9 verified Qeynos running on R after the crash. Deploy through canary, publish hold (a rollback retires T's content layout, hot-patch-ops.md 4.5.1) | D5-6a, D5-5, H5-8, S5-17 | 16 | server | live canary and rollback |
| D5-6c | **Wave 17** deployment 12 committed live with matching layouts. Roll, observe, commit (retires R's content layout when it differs, hot-patch-ops.md 4.5.1), auto rollback | D5-6b | 17 | server | live full deploy |
| D5-7 | **Built and exercised on Hailstone Server.** `#hotpatch`, `Deploy:*` rules, Deploy page | D5-6c | 18 | server, GUI | live in game; then D5-12's chaos cases 11-12 |
| D5-8 | Reload generations, `hs_reload_generations` (+ `kRuntime`) (**built on `phase2/s5-d5-8`**: world numbers every reload it fans out (global, single-zone with the zone named, content invalidations with their bytes) into the runtime table (custom migration 37) and sends `ServerOP_HsReloadGeneration` on servertalk 3 links; zones drop duplicates, carry their floor and the done generations above it in the state (zone 1.1, tags 34-35), detect a table that went back, and catch up from the table after a state load, a new world link or a gap; hot-patch-ops.md 9.3; live script `utils/node/live-d5-8.sh`) **Merged and live-tested in wave 15** (2026-12-16) on qeytoqrg: `live-d5-8.sh` 16 PASS 0 FAIL (split check; 6 trials at 0-3 s after the shadow boot, shadow and bytes moves, every zone and by name, each new version seen and its generation queued or caught up on the target; the control trial kept the old version). By hand: `#reload opcodes global` then a move into a host with 2 zones: no "Opcodes not reloaded". Not run: a content publish with quests during a move | D5-5, S5-2 | 15 | server | live `#reloadquests` during a move |
| D5-9 | DB settings (incl. `max_connections` 500, the only slice that sets it), PKs, audit grants (**merged in wave 4**: migrations custom 21-26; grants applied, `d5_9_audit_grants.sh` 15 PASS; `d5_9_fsync.sh compare 2000` before the restart: flush 2 avg 51 us p99 195 us, flush 1 avg 3880 us p99 17883 us; `d5_9_db_settings.sh install` done, the restart is the owner's; tables added later (H5-6, S5-21, D5-14) need the grants run again) | D5-3b | 4 | ops, server | live fsync measurement |
| D5-10 | Backup container, restic off-machine (**merged in wave 5**; live test waits on the owner: D5-9's DB restart for the binlog, the backup SSD and the LAN target) | D5-9 | 5 | ops | 24 h binlog stream |
| D5-11 | Restore tests (**built**, hot-patch-ops.md 12.5.1. **Merged and live-tested in wave 6** (2026-12-14): `d5_11_live.sh` build PASS, disk 5/5, lan 1/1, broken 4/4, check_gtids PASS; tables with float or double columns are left out of the checksum step (mariadb-dump text does not round-trip them). The request part needs the backup container recreated: the owner's call, not run) | D5-10 | 6 | ops, docs | live restore to 10 minutes ago |
| D5-12 | **Wave 17** cases 1–10 exercised on Hailstone Server. **Wave 18** cases 11–12 passed. Harness (zonehosts publish 7000-7199) and `chaos.sh` cases 1-12; runs cases 1-10 at merge | D5-4b, D5-5, H5-7, S5-20, W5-4b, W5-5d | 17 | ops | chaos cases 1-10 (11-12 at D5-7) |
| D5-13 | Content reads: user check, GTID wait (**merged in wave 5**: `d5_13_content_user.sh apply` and `d5_13_content_reads.sh check` PASS; the Wave 6 lagging replica test passed 6/6 with a 1,024 ms GTID wait during a 3 s pause, see `be0968d32`) | D5-9 | 5 | server | live lagging replica |
| D5-14 | Log event summaries (+ `kLogs`), 90-day defaults (**merged and live-tested in wave 5**, migrations custom 28-29: `d5_14_summaries.sh all` 17 checks PASS) | D5-9 | 5 | server | summaries match details |
| D5-15 | Several machines, Docker publishing check | D5-12, W5-10, a second machine | Later | ops | live address move within 10 s (as designed about 12-14 s plus the boot: runbook-world-ha.md 1; measure, then tune `advert_int`/`kill_after_ms`) |
| D5-16 | Semi-sync replica and failover | D5-10, D5-15, the failover-tool decision (section 4, "Later") | Later | ops | live primary kill |

The full test lists are in each design's slice table. Every live test runs on the test server at 192.0.2.10.

**Deferred live tests.** A live test that needs a later slice is split: the part that can run at merge runs then,
and the rest is run again by the later slice, which lists it as "also re-run":

| Slice | At merge | Re-run later by |
|---|---|---|
| S5-15 (2) | unit tests (overflow rule) | C5-4b (7): a placeholder binds a probe and the player sees the resync |
| C5-1 (1) | `hailstone_session` non-zero, kept across zoning, new per login | W5-4a (2): equal to the lease's `session_id` |
| C5-2 (4) | `resync.sh`: the bracket, records, hashes, far/new/gone/moved, the request limit, the idle exit | C5-2c (5): `CR2=1 resync.sh` (untouched spawns keep their incarnation) |
| W5-1b (2) | lock, epoch, kill -9 and STOP of the leader | W5-3 (4): `world.hello` carries the epoch; D5-5 (14): handover with players in zones |
| W5-4b (6) | (a), (b), (d), (e) of world-ha.md W5-4b | S5-20 (16): (c) bazaar planned move, then kill -9 of its host |
| S5-12 (6) | unit; a world-container move across a zone kill -9 and restart | S5-20 (16): the summon-before-kill item exists once after a takeover |
| W5-8 (1) | login through the second loginserver directly | W5-8c (later): stop the first, the client logs in through the second |
| D5-5 (14) | handover under 5 s | D5-12 (17): chaos case 10 |
| D5-12 (17) | chaos cases 1-10 | D5-7 (18): cases 11-12 (they need D5-6c) |
| S5-14 (5) | owner routing with epoch 0 | S5-13 (9): an older epoch's registration is ignored, live |

### 3.3 Waves

| Wave | Server slices | Client slices |
|---|---|---|
| 1 | H5-1, H5-4d, S5-1, W5-0, W5-1a, W5-2, W5-8, C5-1, D5-1 | C5-0 |
| 2 | H5-2, S5-2, S5-15, W5-1b, W5-4a, D5-2a, D5-3a, D5-4a | C5-1c |
| 3 | H5-3a, S5-3, S5-10, W5-5b, D5-2b, D5-3b, W5-10 (templates only) | |
| 4 | H5-3b, S5-4, S5-7, S5-11, W5-3, W5-5c, C5-2, D5-6a, D5-9 | |
| 5 | H5-3c, S5-5, S5-6, S5-8, S5-14, C5-3, C5-7, D5-10, D5-13, D5-14 | C5-2c |
| 6 | H5-3d, S5-9, S5-12, W5-4b, W5-5d, W5-6, C5-4a, D5-11 | C5-7c |
| 7 | H5-4a, C5-4b, WC, W5-4n | W5-4nc |
| 8 | H5-4b, H5-4c, S5-16, C5-8 | C5-4c |
| 9 | H5-5a, S5-13 (merged and live-tested 2026-12-15) | C5-5c (built; stock check and injected move done; real move with C5-5) |
| 10 | H5-5b, H5-5d, H5-9a.., H5-9m (if needed), S5-13b | C5-6c (built; live-tested with C5-6) |
| 11 | H5-5c, DBT (merged and live-tested 2026-12-15) | PROBE (client 877a030ad: the attach race; `h5_5d.sh` 24 PASS 0 FAIL, `reconnect.sh` a2 and `metrics.sh` pass with their INFO fallbacks now FAIL) |
| 12 | H5-6 (merged and live-tested 2026-12-16) | |
| 13 | D5-4b (merged and live-tested 2026-12-16; the test server runs under hs-node) | |
| 14 | H5-7, S5-17, D5-5, W5-9 | |
| 15 | H5-8, S5-19, C5-5, D5-8 | |
| 16 | S5-19b, S5-20, D5-6b | Merged locally at `933b82009` on 2026-12-17. The five available live smoke scripts passed. Spells skipped without a caster. Remaining live cases are listed in zone-state.md 16.20 and hot-patch-ops.md 7.2.2. |
| 17 | S5-21, C5-6, D5-6c, D5-12 | Merged at `1227ace46`. [Live results and coverage limits](../../utils/cluster/README.md) |
| 18 | W5-7, D5-7, S5-22 | Merged at `24e6daba9`. [Live checks](../../utils/cluster/README.md). |
| Closeout | H5-10 (owner waived the two-week run on 2026-12-18) | |
| Later | D5-15, D5-16 and W5-10's live test (a second machine) | W5-8c (approval) |

Each wave has at most one heavy edit per real hot spot (3.1). Same-wave slices with shared append-only lists rebase in
merge order.

What each wave leaves running:

| Wave | State of the server afterwards |
|---|---|
| 1 | Libraries, numbers and tools. One behaviour change: quest Lua has no `os.exit`, `os.execute`, `io.popen`, `os.setlocale` (4.7). |
| 2 | World can run a standby (fence logs only). Leases run in shadow mode if switched on. |
| 3 | Units are available (off). |
| 4 | World restarts resync zones. The fence is available (off). Same-session `#resync` works. Dropped items persist if the rule is on. |
| 5 | Offers and the 500 ms keepalive for bit-3 clients (with `World:HailstoneResume` on). Backups and restore run. |
| 6 | Autosave is 45 s. Warm world boots if `cluster.warm_boot` is on. Probes can say hello on the resume path. |
| 7 | Same-host resume for probes. |
| 8 | Same-host resume for Hailstone clients with CR3. Every zone-state section, players included, round-trips with `#zonestate`. A zone process stuck 60 s aborts (4.3). |
| 9-12 | Each step of the host chain keeps today's single-zone path working. After 12, several zones per process run under hs-node in a scratch container. |
| 13 | The test server runs hs-node with 7000-7099 as its pool, and world's fence is on. |
| 14 | Placement works. Planned moves work, with a loading screen. World handover. UCS under hs-node. |
| 15 | Seamless moves for clients with CR4. Continuous copies. Rolling restarts of hosts. |
| 16 | Crash takeover. The first deploys through canary. |
| 17 | Crash-loop protection. Full deploys. The chaos harness. |
| 18 | `#hotpatch` in game. Cold restarts through HSZS. Crash-window checks. |

C5-4a's acceptor branch goes into `zone/main.cpp` in wave 6, before H5-4a splits `main()` in wave 7.

---


## 4. Questions for the owner

**Owner's answers (2026-12-13).** These override the designs where they differ.

- Every recommendation below is taken (4.1-4.38), except 4.28/4.29 as changed here.
- 4.10: client changes C5-0 and CR1-CR6 are approved, built in slice order on the hailstone-client branch
  `zone-resume` (from `content-feed`), stock-checked on hts-server (the stock host), not merged or pushed; left for the
  owner's review. C-W1 stays for later.
- 4.28/4.29 backups: a second SSD (500 GB or more) plus a **LAN copy only**. No cloud bucket. Build the backup
  tooling against a local folder and a LAN target (rsync/restic to another machine on the network); no cloud
  credentials.
- 4.26: the harness replaces the single test container, with the way-back script kept.

**Owner's answers (2026-12-14).**

- `playprobe` (test tool only): fix its trader and merchant steps, so W5-0's world-restart measurement can run in
  full, and add a `/find` verb for H5-5b's run. These are approved client changes on branch `zone-resume`.
- The refused second login: W5-4b refuses at character select through world (its `EnterWorld` check), so the player
  sees "still logged in elsewhere" with no client change (world-ha.md, the lease refusal).
- The login link stays unversioned: world's link to a loginserver, the loginserver's listener and `WebInterface`
  use the `Optional` hello, so stock loginservers (login.eqemulator.net) keep working. Their structs stay frozen by
  `struct_abi.py` (hot-patch-ops.md).
- zone-state.md 17.13: bots, mercs and player pets of an owner who is absent at a load are made at the owner's
  resume in S5-16, from S5-5's held records (before S5-17 and S5-20).
- D5-9's database restart was done 2026-12-14 (every setting verified). D5-10's LAN target is the arm64 build box
  (192.0.2.20, restic over sftp, a key limited to `sftp-server`). A local folder (`~/hailstorm-backup-ssd`) stands
  in for the SSD until it is fitted.
- (wave 6 follow-ups, same day) The refused second login: a Hailstone client gets a native message with the
  sentence at character select (new opcode, gated on a capability bit, approved client change on `zone-resume`); stock
  RoF2 keeps `OP_ZoneUnavail`. World containers: the last user is remembered by character id (kept in the zone state),
  so the same player keeps no-drop and no-rent items across a restart, move or takeover; another player still clears
  them as stock does. Both go in wave 7.
- (wave 9 follow-ups, 2026-12-15, zone-state.md 16.15) Accepted: below `UnitMode` 2 a zone whose epoch take
  failed still boots unclaimed and unfenced; at 2 or more it does not boot and world never adopts an unclaimed
  registration. Changed: a lapsed lease (a long tick of the zone's own code) no longer stops the zone by itself; the
  zone re-reads its `hs_zone_owner` row and, when its epoch and host are unchanged (nobody took it), re-takes the lease
  and goes on; only a moved row stops it (abandon). Built in wave 10 (S5-13b, zone-state.md 16.16).
- (wave 10 follow-ups, 2026-12-15) playprobe: fix the H5-5d attach race (the A2 attach closes the probe's old game
  session before the accept arrives through the host), test tool only. Zone threads at `Hailstorm:UnitMode` 2 or
  more use short DB timeouts so a zone cut from the DB stops within the design's 3 s (wave 11). CR6 case D: the
  resync carries the player's own spawn record when bit 1 or 2 is set; the client takes it as a respawn with the new
  `player_id` (built with C5-6, wave 17).
- (2026-12-16) Later item 7 approved: the test server cutover to hs-node (D5-4b, wave 13): compose `command:`,
  `hst-setup` and `eqemu_config.json`, Spire's launcher off, 7000-7099 to hs-node, `world.leader.fence` on, with the
  way-back script.
- (2026-12-16, after wave 14) The world leader's lock connection read/write timeout is 3 s (was 1 s in W5-1b's
  numbers), below the 5 s fence deadline: confirmed.
- (2026-12-17, after wave 15) S5-19's zone-thread budget: build zone-state.md 8.2 step 2 (serialization off the
  zone thread) in wave 16. H5-8's deviations (zone-hosts.md) and H5-9a's no LSan gate in CI: accepted. The release
  linter's findings on custom migrations 31 and 32: fix them (wave 16).

These merge the five designs' questions. Duplicates are dropped, and questions the designs settled between
themselves are left out (section 2). Each question has a recommendation. Section 5, row 1 says which answers are
needed before which wave. Items 4.30-4.38 are taken as recommended unless you object.

**Process and architecture**

1. **Who starts the game processes.** hs-node is the parent in every container. hs-control is one of its children
   and tells it what to run, and nothing is "adopted" (hot-patch-ops.md 6.1, zone-hosts.md 7.2). management.md's step
   5 row ("hs-control starts, stops and supervises them") is read as "hs-control decides; hs-node does".
   *Recommendation: yes.* hs-control restarts with every deploy and should not be anyone's parent. hs-node upgrades by
   re-exec, which kills nothing.
2. **Finish the zone object, or use `thread_local`** for per-zone globals (about 7,200 uses left)?
   *Recommendation: `thread_local`* (zone-hosts.md 4.1). A working host comes in small slices instead of taking most
   of step 5.
3. **A zone whose tick never ends** can only be cured by aborting its host.
   *Recommendation:*
   - stuck in game or Lua code: alert at 10 s and abort the host at 60 s, counted against the zone. Lower this to
     about 15 s once crash takeover (S5-20) works.
   - stuck in a DB call: alert at 10 s and abort only at 300 s, never counted against a zone.
4. **Network I/O per zone thread in step 5:** each zone keeps its own UDP socket and its own world connection, and
   network threads come later in the performance work. *Recommendation: accept.*
5. **Moves before (and without) seamless resume.** Planned moves can send players through a loading screen into the
   same zone on the new host (zone-state.md 7.6). The zone and its fights stay as they were; players keep items,
   position, buffs and exp, and lose a cast in progress and open trades. This needs no client change.
   *Recommendation:*
   - ship 7.6 as the first working hot patch, and keep it as the path for clients without bit 3;
   - use H's drain deadline kick (15 minutes, warnings at 5 and 1) only when a move fails;
   - raise `HAILSTONE_MIN_CLIENT_PROTOCOL` once CR3 and CR4 ship.
6. **Spire after the launcher goes.** *Recommendation:* keep Spire's admin UI as an hs-node child with its launcher
   off until step 6, and stop using its zone kill button. Keep single-zone mode (`zone <shortname>`) for debugging
   and tools, not used by hs-node after H5-10.
7. **Quest Lua in a shared process.** *Recommendation:* remove `os.exit`, `os.execute`, `io.popen` and `os.setlocale`
   from quest states now (H5-4d, wave 1); no script on the test server uses them.
8. **Shared map files.** Your plan says shared map files let a backup build a zone in about a second. The designs
   make them conditional: H5-1 measures each boot phase first, and H5-9m (a shared read-only map format) is built only
   if maps are a large part of boot; S5-20 then needs it. A takeover loads the zone from bytes, so maps are the main
   cost left only if they dominate.
   - (a) measure first, build H5-9m only if needed;
   - (b) build H5-9m in any case.

   *Recommendation: (a),* with a fixed rule: if H5-1 shows a zone boot from bytes over 1 s on the test host because of maps,
   H5-9m is built before S5-20.
9. **Two worlds on the test server.** Your plan says two world processes on separate Docker networks. Two networks
   would each need 9000/udp published on the machine's one address, which Docker can't do twice (world-ha.md 11.2).
   - (a) both worlds in one control container; the zone hosts are still on two networks (`m1`, `m2`), and a world
     failover across networks is tested on a second machine (D5-15);
   - (b) give the test host a second LAN address (or a macvlan address) so each world network has its own 9000/udp.

   *Recommendation: (a)* now; (b) only if you want the network-level world failover tested before a second machine
   exists.

**Client (Hailstone)**

10. **Approve the client changes:**
    - CR1-CR6 and the probe verbs (C5-0), on a new branch `zone-resume` from `content-feed`;
    - C-W1 (login address list), separately.

    All are gated on world granting bit 3 (C-W1: on the server's policy), so stock servers see no change.
    *Recommendation:*
    - approve C5-0 and CR1-CR6 in slice order;
    - for login, use a floating IP first. Approve C-W1 for later, with its domain limit and confirm dialog.
11. **Same-host resume before zone hosts exist** (a Wi-Fi change or a few seconds' outage resumes instead of a link
    death). *Recommendation: yes.* Turn `World:HailstoneResume` on for Hailstone Server once C5-4c has passed on the test host and on
    the stock check on the stock host. Rotate `resume.key` every 7 days.
12. **Hold the link death while a resume is still possible** (up to 90 s), so the group and the merc stay.
    *Recommendation: yes* (`Zone:ResumeHoldLinkDead` on).
13. **What the player sees, and actions during a gap.** *Recommendation:*
    - planned moves are silent unless they pass 1.5 s;
    - after 2 s of silence, a small "Reconnecting to the zone..." banner;
    - a chat line only when the resume fails;
    - during a gap, refuse state-changing actions with a system line and queue only chat;
    - `/camp` during a gap is held until the gap ends;
    - on a failover, cancel the cast and close the loot and trade windows;
    - for clients with resume, the stock idle exit sends a full spawn resync instead of positions only, so spawns
      that came and went while the client was idle appear and vanish (C5-2 builds it only if you agree).

**Zone state**

14. **Quest scripts' file-level state** (about 397 of 7,966 files). *Recommendation:* capture it automatically. A
    script that can't be captured is reset and logged. Rewrite the 15 encounter files with inline registrations
    (S5-9), through the step 4 review step. *S5-9 measured:* no encounter file registers an inline function; none
    is rewritten.
15. **Trades open during a planned move.** *Recommendation:* keep the window open with both accepts cleared. A crash
    always cancels open trades.
16. **Dropped items survive zone restarts** until they decay (stock EQEmu loses them). *Recommendation: yes,* by
    turning `ZoneState:PersistGroundItems` on after S5-11's live test.
17. **Cold restarts use the full state** (S5-22 replaces `zone_state_spawns`; hate lists and casts are dropped).
    *Recommendation: yes,* as the last slice.
18. **Rollback across a section's format major.** *Recommendation:* refuse by default, with
    `hsctl deploy rollback --fresh-sections` naming what will be reset.
19. **Crash ladder.** *Recommendation:*
    - rung 2 is option (a): an older full copy with the DB's facts on top. Reward replays are logged for a GM.
    - the 4th crash in the window keeps the zone down and alerts.
    - "never bounce" means "the same snapshot is never loaded twice, and no automatic move except a ladder step".
    - a zone that crashed itself is isolated in a one-zone host on the backup machine.
20. **Rolling refresh every 5 s** instead of a full snapshot every few seconds. Most state is about 200 ms old in the
    copy; state the change detector doesn't watch can be up to 5 s old. *Recommendation:* accept, and lower it only if
    S5-19 shows it is cheap.
21. **Shadow zones** for planned moves (about 150 ms freeze instead of 1-1.5 s, at the memory cost of one loaded zone
    per move in progress). *Recommendation: yes,* with the final call after S5-17 measures both.

**World and saves**

22. **Autosave interval.** *Recommendation: 45 s.* Items and coin are saved per action anyway.
23. **A second login while the old session can't be reached.** *Recommendation:* refuse with "still logged in
    elsewhere". It lasts at most 15 s.
24. **A failed save.** *Recommendation:* when the last DB heartbeat failed, refuse loot, trade and merchants with "The
    server is busy, try again in a moment". Units still kick the player as the backstop.
25. **Cold start only on command** (`hsctl cluster cold-start`). A world restart no longer clears merchant stock,
    groups or bazaar listings. *Recommendation: yes,* by setting `cluster.warm_boot` true after W5-4b's live test.

**Operations and database**

26. **The harness replaces the test server's single container** once D5-4b works, with the way-back script kept.
    *Recommendation: replace.*
27. **Durability now** (`innodb_flush_log_at_trx_commit=1`, `sync_binlog=1`). *Recommendation:* strict now on the
    one server. Decide on a separate runtime instance using D5-12's measurement.
28. **A second internal disk** for binlogs and backups. *Recommendation:* buy one (an SSD of 500 GB or more).
29. **The off-machine copy.** *Recommendation:* a cloud bucket (S3-compatible or B2) through restic, plus a LAN copy
    when a second machine exists.

**Taken as recommended unless you object**

30. Zone cap: `max_zones` 20, `max_busy_zones` 2, 2 hosts on the test server.
31. The resume token is not bound to the client's IP. Silence threshold 2 s with a 500 ms keepalive.
32. World failover settings 5 s fence and 8 s kill, kept until the DB replica exists.
33. `#hotpatch` in game: on for the test server only, with status 255 as an extra gate.
34. Automatic rollback when a new-build zone crashes during canary or roll. Content publishes are held during a
    layout-changing hot patch.
35. Release retention: 5 releases, debug info for 90 days.
36. Upstream (9xxx) migrations count as offline unless reviewed and marked expand.
37. hs-node's crash-loop stop: a process that exits abnormally 3 times in 300 s is not restarted again and alerts
    (`node.crash_limit`, `node.crash_window_s`); exits 75 and 76 never count. Logs are kept 14 days. (D's draft had
    5 in 10 minutes; 3 in 300 s stops a broken release sooner, and the zone crash ladder, 4.19, is separate.)
38. Position after a fresh load: the client's position is used only within the movement budget since the DB save;
    otherwise the DB position. Trusting the client always would be a teleport exploit.

**Later (not asked now)**

- **Failover tool for the player DB** when a second machine comes (MaxScale, Orchestrator or
  `replication-manager`). Decided when the second machine is planned, before D5-16. Nothing else in step 5 depends on
  it.

---

## 5. What the owner must do by hand

| # | What | When |
|---|---|---|
| 1 | Answer section 4. Each answer is needed before the wave that builds it: **before wave 1** 4.1, 4.2, 4.5, 4.7 (H5-4d), 4.10 (client branch), 4.26 (harness, it shapes D5-4b); **before wave 2** 4.23 (W5-4a); **before wave 4** 4.13 (C5-2), 4.27 (D5-9); **before wave 5** 4.14 (S5-8); **before wave 6** 4.22 (W5-6), 4.24 (W5-5d); **before wave 7** 4.11, 4.12 (C5-4b); **before wave 8** 4.3 (H5-4c), 4.15 (S5-16); **before wave 9** 4.4 (H5-5a); **before wave 10** 4.8 (H5-9m); **before wave 13** 4.6, 4.9 (D5-4b); **before wave 14** 4.21 (S5-17); **before wave 15** 4.20 (S5-19); **before wave 17** 4.18, 4.19 (D5-6c, S5-21); **before wave 18** 4.17 (S5-22). 4.16 and 4.25 only decide when a switch is turned on. 4.28 and 4.29 by wave 5 | as listed |
| 2 | Approve the client branch `zone-resume` (C5-0, CR1-CR6), then review and merge each client slice after its stock check on the stock host. Keep hts-server (192.0.2.11) running for these checks | waves 1-10 |
| 3 | ~~Approve the 15 encounter-file rewrites (S5-9) through the step 4 review step~~ Not needed: S5-9 found every encounter registration named (zone-state.md 16.11) | wave 6 |
| 4 | DB admin on the test server: `REVOKE`/`GRANT` on `peq_logs`, the `hs_sealer` user, `max_connections` 500, the durability settings and a binlog volume (D5-9). This needs one DB restart in a window you choose | wave 4 |
| 5 | Backups (answer 4.28/4.29: SSD plus LAN, no cloud): fit the second SSD and mount it; choose the LAN machine and give the backup container an ssh account there; keep the restic password off the machine. The steps are in hot-patch-ops.md 12.3.1, "What the owner sets up" | wave 5 |
| 6 | Generate the Ed25519 release signing key (D5-1) and keep the private half off the server | wave 1 |
| 7 | Approve the test server cutover to hs-node (D5-4b): compose `command:`, `hst-setup` and `eqemu_config.json` changes, Spire's launcher off, 7000-7099 to hs-node, `world.leader.fence` on | wave 13 |
| 8 | Approve the harness replacing the single container (D5-12), including publishing UDP 7100-7199 | wave 17 |
| 9 | Set `World:HailstoneResume` true and `Network:ZoneKeepaliveMS` 500 on the test host when 4.11's conditions are met (wave 8); `Hailstorm:LeaseMode` 2 and `Hailstorm:UnitMode` 3 after their live tests (waves 2-6); `ZoneState:PersistGroundItems` and `cluster.warm_boot` when 4.16 and 4.25 are answered yes (waves 4 and 6) | waves 2-8 |
| 10 | Go through the GUI checklists for the Cluster and Deploy pages | waves 14 and 18 |
| 11 | Provide a second machine (or two VMs) for W5-10's live test, D5-15 and D5-16; decide the DB failover tool then | later |
| 12 | Approve C-W1 when wanted | later |
| 13 | For H5-5b's live TSan host run in CI (the `tsan-host` job of `.github/workflows/build.yaml`): register a self-hosted GitHub Actions runner on the test host with the labels `self-hosted, hailstorm-tsan` and its work folder under `eqemu/` (so the server container sees the checkout); set the repository variables `HS_TSAN_HOST_RUNNER` (`true`), `HS_TSAN_HOST_LOGIN` (playprobe's `HOST[:PORT]`) and `HS_TSAN_HOST_SRC` (the checkout's path in the container), and the secrets `HS_PROBE_USER`, `HS_PROBE_PASS`, `HS_PROBE_CHAR` (a GM test account) and `HS_CONTENT_MARIADB`. Until then the job is skipped and the run is by hand (`utils/hosts/smoke/h5_5b.sh`). **Risk:** that runner can `docker exec` into the test server's container, in effect root on the test environment; the job refuses pull requests from forks (it runs for pushes and for pull requests from branches of this repository only), and must keep doing so once the repository is public. Do not loosen its `if:`, and keep "Require approval for all outside collaborators" on for workflows in the repository settings | wave 10 on |
