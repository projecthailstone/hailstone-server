# Step 5, area D: how changes go live, and operations

**Status:** design (phase two step 5, branch `phase2/step5-zone-hosts`). **D5-1 (releases) is built** (branch
`phase2/s5-d5-1`; what differs from this design is in 3.6). **D5-2a (the servertalk hello, `struct_abi.py`) is built**
(what differs is in 4.2.1; its TSan lifetime fix D5-2aF too). **D5-3a (migration phases and the boot check) is built** (differences in 5.2.1).
**D5-3b (the migration and DDL linters, `EnsureDdl` with check mode) is built** (differences in 5.4.1).
**D5-4a (hs-node, the processes API, hs-control's 3011 listener) is built** (what differs is in 6.6; its live test runs
in a scratch container). **D5-4b (the test server's cutover to hs-node, and the way back) is built** (as built and
what differs: 6.7; runbook-cutover.md). **D5-2b (the content registry per build) is built** (differences in 4.5.1). **D5-6a (the deploy plan and stage)
is built** (differences in 7.2.1; its live test is `utils/release/live-d5-6a.sh`). **D5-5 (world restarts: `POST world/handover`,
`hsctl world handover`, the standby entry `world-b`, R-W1 to R-W4) is built** (as built and what differs: 8.5; its live test
is `utils/node/live-d5-5.sh`, not yet run). **D5-9 (db-main settings, keyless tables,
audit grants) is built** (as built, what differs and the owner's restart steps: 12.9). **D5-10 (the backup container:
binlog stream, nightly dumps, the LAN copy, `hs_backup_runs`, GET/POST backups) is built**, its live gate still open
(the 24 h stream on the test server waits for D5-9's restart; as built, the owner's answer 4.28/4.29 applied, the owner's
setup and the live test: 12.3.1). The other slices are not. Slice ids are `D5-1` and up
(section 15). The owner's open decisions are in section 16.

This document covers how a change reaches a running server and how the server is run:

- releases built side by side in `releases/<git-sha>/`, and the hot patch that moves zones onto a new build
  (`#hotpatch <sha>` and the Deploy page), with rollback;
- restarting world, login and chat while players stay in their zones;
- version checks between builds, between processes, and with the client;
- database migrations that work for the old and the new build at the same time (expand/contract);
- reloads in place for quests, add-ons, rules and content;
- what the deploy needs from process supervision (hs-control and hs-node taking over from spire-launcher);
- the machine layout (container stacks per role, no Kubernetes);
- the one-machine test harness;
- protecting the four databases.

It leans on the sibling step 5 designs, written at the same time. Where this document needs something from them it
says so as a **requirement** (marked **R-H**, **R-S**, **R-C**, **R-W**), so the integrator can check that each one
is met:

| Area | Doc | Owns | What this document uses |
|---|---|---|---|
| H | zone-hosts.md | Zone hosts: many zones per process, one thread each; the cap per host; placement; host entries on hs-node (H 7) | A host started empty and given zones; host entries under this design's hs-node (section 6) |
| S | zone-state.md | Versioned save and load of zone state; planned moves, continuous copies, crash takeover, crash-loop protection | Per-section state versions (4.4); "move zone Z from host X to host Y" (R-S1, 7.2) |
| C | client-resume.md | The client side of seamless moves (resume token, reconnect, resend and merge) | Nothing directly; moves use it through S |
| W | world-ha.md | World leader lock, epoch, warm takeover, planned world handover, character leases, keepalived | The handover as an operation with a result (R-W1 to R-W4, section 8) |
| M | management.md | hs-control, its API, roles and audit | The API, permissions and audit rules |

If a sibling design names things differently, the sibling's names win and this document is corrected at merge (the
rule step4-plan.md used). step5-plan.md is the list of record for every shared number and the landing order.

---

## 1. Summary

| Change | How it goes live | What players see | Section |
|---|---|---|---|
| Quests, add-ons, Lua formulas | Reloaded in place (built in steps 3 and 4) | Nothing | 9 |
| Rules, most content | Reload sent from world to every zone host (built) | Nothing | 9 |
| Items, spells, AAs | Content registry swap at a tick boundary (built in step 4) | Nothing | 9 |
| Zone C++ code | New release in `releases/<sha>/`; new zone hosts on it, one per old host; zones move one at a time | A hitch under a second per zone | 7 |
| World C++ code | W's planned handover: a standby world on the new build takes over from the leader | A few seconds without tells, zoning and cross-zone chat; players at character select log in again | 8 |
| Login, chat (UCS) C++ code | Restart; the client and the servers reconnect | Login screen down a few seconds; chat reconnects by itself | 8 |
| hs-control | Restarted on the new release by hs-node; it has no children, so nothing else restarts; a running deploy resumes from the database | Nothing | 6, 7.3 |
| Protocol change | Capability bit, or a version bump with the update prompt | Nothing, or "update Hailstone" at the next login | 4.1 |
| DB schema | Expand before the new build starts; data backfills finish once the old build is gone; contract one release later | Nothing | 5 |

The three things that make it work:

1. **Every release is a folder.** `releases/<sha>/` holds the binaries, the opcode and patch files, the GUI and
   `release.json`, which says what the release can talk to. Running processes are never overwritten.
2. **Every boundary is versioned.** Client, servertalk, zone state, content segments and the database each have a
   version or a range, and a hot patch is refused before it starts when the two builds can't overlap.
3. **One deploy engine.** `#hotpatch`, `hsctl deploy` and the Deploy page all start the same job in hs-control. It
   runs in phases, records every step in the database and the audit log, and can be paused, rolled back or committed.

---

## 2. Today (measured on 2026-12-13)

How each number was found is in the last column.

| What | Today | Source / how measured |
|---|---|---|
| How the test server runs binaries | `runtime/bin` is a symlink to `/src/.worktrees/step4/build/bin`. A rebuild writes straight into the folder the running server uses | `ls -la test-server/runtime` |
| Opcode and patch files | Also symlinks into a source tree: `runtime/assets/patches/patch_RoF2.conf -> /src/.worktrees/step4/utils/patches/patch_RoF2.conf`, the other patch files and `assets/opcodes/*` into `/src`. Step 4 changed `patch_RoF2.conf` (commits `730ad5186`, `b8478b06c`), so it is per build. Processes find them through `server.directories.patches`/`opcodes` in `eqemu_config.json` | `ls -la test-server/runtime/assets/*`; `git log -- utils/patches/patch_RoF2.conf`; `common/eqemu_config.cpp:215-216` |
| Who starts the processes | Spire is the container's main process; its launcher starts login, world, UCS and at least `minZoneProcesses` zones. hs-control runs in a restart loop beside it | `test-server/docker-compose.yml:70`, `test-server/scripts/hst-setup:58-67` |
| Building | `hst-build` (main checkout) and `hst-build-wt <worktree>`: own `build/`, but the worktree's `submodules/` is a symlink to the main checkout's, and vcpkg packages come from `/src/build/vcpkg_installed` with `VCPKG_MANIFEST_INSTALL=OFF`. Submodules: `websocketpp`, `vcpkg` | `test-server/scripts/hst-build:9-18`, `hst-build-wt:10,16`; `.gitmodules` |
| Build id | hs-control only: the short git sha (12), `-dirty` for local edits, or `HAILSTORM_BUILD_ID` | `hs-control/build_id.cmake:4-28` |
| World's build string | `CURRENT_VERSION COMPILE_DATE COMPILE_TIME`, not the git sha; zones report none | `world/world_control_link.cpp:72-75`, `common/version.h:24-27` |
| Size of one build's binaries | zone 674 MB, world 243 MB, hs-control 196 MB, loginserver 94 MB, ucs 69 MB; with debug info removed: 51, 22, 20, 13, 12 MB (118 MB together) | `ls -la build/bin`, `strip --strip-debug -o` into the scratchpad |
| Servertalk handshake | Identifier and shared key only; no version | `common/net/servertalk_client_connection.cpp:240-247` |
| Servertalk message checks | zone: 182 `case ServerOP_` handlers, 20 exact-size checks, 1 minimum-size check. world: 195 handlers, 37 exact, 5 minimum. 244 `ServerOP_` defines | `grep -c` on `zone/worldserver.cpp`, `world/zoneserver.cpp`, `common/servertalk.h` |
| Same-build rule | World and zones must be the same build and restart together (grown servertalk structs) | `docs/server/content-feed.md:376`, `content-registry.md:812` |
| Content segments and builds | One `current` file names (set, version, build hash). A zone loads whatever it names and never compares the build hash with its own | `common/content_registry.cpp:1106-1132`, `:1190-1199`; `zone/main.cpp:358-375`; `common/content_build.cpp:439-442` |
| What the build hash covers | `sizeof(EQ::ItemData)`, `sizeof(SPDat_Spell_Struct)`, the segment format and nine item rules. Not field offsets or types | `common/content_build.cpp:501-517` |
| World boot and the registry | Every world process, at boot and before anything else, removes `current` and the version-0 manifests (`WithdrawBootVersion`), then its boot apply waits up to 60 s for the publish lock. Zones wait up to 120 s in `OpenCurrent` for a new `current` | `world/main.cpp:233-240`; `common/content_build.cpp:1160-1182`; `common/content_apply.h:63`; `zone/main.cpp:361-364` |
| The publish lock | `GET_LOCK('hs_content_publish', 10)` is taken by content applies, quest script saves, quest data edits and client policy edits. A GET_LOCK belongs to one DB session; DBcore reconnects silently on `CR_SERVER_LOST`/`GONE`, and the apply code already checks `IS_USED_LOCK = CONNECTION_ID()` for that reason | `common/database/script_store.cpp:1177`, `common/quest_data_edit.cpp:35`, `common/hailstone/client_policy_store.h:38`, `common/content_export.cpp:1511`; `common/dbcore.cpp:115-127` |
| Client protocol | `HAILSTONE_PROTOCOL_VERSION 1`, `HAILSTONE_MIN_CLIENT_PROTOCOL 1`, capability bits 0-2 used; an older client is refused at character select | `common/hailstone_protocol.h:29-47`, `world/client.cpp:533-567`; client `src/net/game_connection.cpp:966-971` |
| Migrations | World runs them at boot when `server.auto_database_updates` (in `eqemu_config.json`, default true) is on, after a full dump (`database_update.cpp:241-247`). Upward only. A zone exits if the DB is *behind* its binary, and runs if the DB is *ahead*, but **only when the same flag is on**: with it off, zone runs on any schema with no check | `common/eqemu_config.cpp:128-130`; `world/world_boot.cpp:331-346`; `common/database/database_update.cpp:224-247`, `:383-400`; `zone/main.cpp:299-307` |
| Migration versions | upstream 9330, bots 9057, custom (Hailstone Server) 15: one integer per set, compared with `>=` | `common/version.h:43-45`; `database_update.cpp:383-391` |
| Repositories and new columns | Generated repositories name their columns (`SELECT`/`INSERT` with a column list), so an added column doesn't break them. But 62 `Repository::ReplaceOne/ReplaceMany` calls and 26 raw `REPLACE INTO` statements in code outside the repositories rewrite whole rows (25 on one line, plus `raid_leaders` in a multi-line raw string at `common/database.cpp:1628`); 6 more are in the upstream migration manifest | `common/repositories/base/base_character_data_repository.h:381-403`, `:1391`; `git grep -cE 'Repository::Replace(One\|Many)'` and `git grep -in 'REPLACE INTO'` (case-insensitive, any line) in zone, world, common, not `common/repositories`: 33 lines, minus 6 manifest lines and 1 comment (`zone/zonedb.cpp:161`) |
| DDL run by code at boot | 25 `CREATE TABLE IF NOT EXISTS` and 8 `ADD COLUMN IF NOT EXISTS` statements in game code (the step 4 "engine tables" rule), for example `common/content_feed.cpp:947-949`, `:992`, `common/database/script_store.cpp:699-702`, `common/hs_audit.cpp` | `git grep -n '<text>' -- common zone world hs-control ':!common/database/database_update_manifest*' \| wc -l` |
| `SELECT *` in game code | 7 matches, 4 of them real queries (`client_policy_store.cpp:167`, `worlddb.cpp:647`, `:680`, `zonedb.cpp:1393`) | `git grep -i 'SELECT \* FROM'` |
| World loss in a zone | Zones keep running, broadcast "World server connection lost", reconnect, and resend their zone and who list | `zone/main.cpp:572-585`, `zone/worldserver.cpp:179-241`, `common/net/servertalk_client_connection.cpp:83-91` |
| Features that need world, in zone | 36 `worldserver.Connected()` checks, for example `zone/client_process.cpp:1954` | `git grep -c 'worldserver.Connected()' -- zone`, summed |
| World's address for clients | World sends its configured address to login, and login hands it to clients | `world/login_server.cpp:613-621` |
| UDP binding | Every UDP listener binds `0.0.0.0` with `UV_UDP_REUSEADDR` | `common/net/reliable_stream_connection.cpp:76-77` |
| Client login address | The client reads only the first `Host` of `[LoginServer]` | client `src/core/server_profile.cpp:338-339` |
| Client chat | Reconnects by itself with a growing delay | client `src/net/chat_server.cpp:295-300` |
| Database server | One MariaDB 11.8 holding `peq`, `peq_runtime`, `peq_logs`, run with `innodb_flush_log_at_trx_commit=2`; no binary log configured | `test-server/docker-compose.yml:18-31`, `runtime/hailstorm.json`, `docs/server/databases.md:69-73` |
| Grants on the logs schema | The game user gets `ALL PRIVILEGES ON peq_logs.*`; `hs_audit_log` lives there and is made by code (`EnsureTable`, `world/cli/cli_content_export.cpp:160-163`) | `docs/server/databases.md:11`, `:96-97` |
| Backups | Hand-made dumps: 35-40 MB compressed each (`peq-2026-12-09` to `-12-12`) | `ls -la test-server/runtime/backups` |
| Tables without a primary key | 12 of 224 in the PEQ schema; 6 have no key at all: `trader_audit`, `raid_leaders`, `db_version`, `eqtime`, `profanity_list`, `inventory_versions` | a script over `peq-dump.zip`'s `create_tables_*.sql` (dump of 2026-11-06), checked by hand |
| Player event retention | Per event type; default 7 days, 365 for feedback, petitions and soulmarks | `common/events/player_event_logs.cpp:1120`, `:1180-1189` |
| Audit log | Append-only by convention plus a hash chain sealed by hs-control; same DB user as everything else | `docs/server/management.md:482-512` |
| The machine | 32 cores, 94 GB RAM, one internal NVMe disk (1.8 TB, 701 GB free); the only other disk is a 29.7 GB removable one. `net.ipv4.ip_nonlocal_bind = 0` | `nproc`, `free -g`, `lsblk`, `df -h`, `ip -4 addr`, `/proc/sys` |
| Tools | No keepalived, restic or `mariadb-binlog` on the host (the MariaDB image has the client tools) | `which` |

What this means for step 5:

- **A rebuild changes the running server's files**, binaries and opcode files alike. Step 5 needs releases that
  never change once made, with everything per build inside them.
- **Nothing tells two builds apart at run time.** World and zones can't check whether a peer can talk to them.
- **The content registry has real gaps for side-by-side builds.** Segments of two layouts can share a build hash
  (offsets aren't hashed), a zone never checks the hash, and any world process that boots withdraws `current`.
  Fixed in D5-2b and R-W3.
- **The migration check is one integer per set and can be switched off.** Expand/contract needs per-phase
  versions and a check that is always on (5.2).
- **Code changes the schema at boot** in 33 places, outside any migration (5.4).
- **Player data is not stored strictly today.** `innodb_flush_log_at_trx_commit=2` applies to the whole server,
  player schema included, and there is no binary log to restore from.

---

## 3. Releases

### 3.1 Layout

```
/server/                       (one per machine; the test server's runtime/)
  releases/
    <sha40>/                   one release, never changed after it is made
      release.json             what it is and what it can talk to (3.2)
      SHA256SUMS               every file below, signed: SHA256SUMS.sig
      bin/                     world zone loginserver ucs hs-control hsctl hs-node export_client_files (stripped)
      assets/patches/          patch_*.conf from utils/patches at this commit
      assets/opcodes/          the opcode files the runtime uses today (login, mail), from this commit
      web/                     the GUI (hs-control-web today)
      debug/                   <binary>.debug (objcopy --only-keep-debug), with a build-id link
    <sha40>.partial/           a release being copied; renamed when complete
  current -> releases/<sha40>  the committed release
  state/                       supervisor state (process table, port leases, crash counters), control-release
  cores/<sha40>/               core files, kept per release
  logs/
```

- The folder name is the full 40-character commit. Commands accept any unique prefix of 7 or more.
- `bin/` holds stripped binaries (118 MB a release, measured). `debug/` holds the debug info (about 1.15 GB a
  release). gdb finds it through the build-id link. `debug/` can be pruned before `bin/`.
- A release is made complete or not at all: it is written to `<sha>.partial/`, checked against `SHA256SUMS`, then
  renamed.
- Nothing ever writes into `releases/<sha>/` after the rename. Files are mode 0444 and the folder 0555.
- **Every file a binary reads that comes from the source tree is in the release.** Today that is the patch and
  opcode files (section 2). A binary started from `releases/<sha>/bin/` sets `PatchDir` and `OpcodeDir` to
  `../assets/patches` and `../assets/opcodes`, resolved from `/proc/self/exe`, and ignores
  `server.directories.patches`/`opcodes` (it logs that it did). So two builds side by side each read their own
  opcode table. Quests, add-ons and maps are content, not code, and stay outside releases. The release build
  (3.3 step 4) fails when a file under `utils/patches/` or `loginserver/login_util/*.conf` changed and is not copied,
  so a new per-build file can't be forgotten silently.

### 3.2 `release.json`

| Field | Type | Example | Meaning |
|---|---|---|---|
| `format` | int | `1` | This file's format |
| `sha` | string | 40 hex | The commit |
| `built_at` | string | ISO 8601 | Build time (builds are not byte-reproducible: `COMPILE_DATE`/`COMPILE_TIME` are compiled in, `common/version.h:26-27`) |
| `dev` | bool | `false` | `true` for a release built from a dirty tree; refused unless `deploy.allow_dev` is set (test server) |
| `submodules` | map path → sha | `{"submodules/vcpkg": "…"}` | The submodule commits recorded in this commit (`git ls-tree`) |
| `vcpkg` | `{manifest_hash, installed}` | | Hash of `vcpkg.json` plus the vcpkg submodule sha; the cache folder the packages came from (3.3) |
| `servertalk` | `{version, min_peer}` | `{4, 1}` | This build's servertalk version and the oldest it talks to (4.2) |
| `zone_state` | map section → `{write, reads, droppable}` | `{"npcs": {"write": 2, "reads": [1, 2], "droppable": false}}` | Output of `zone --state-caps` (S 5.3) taken at build time, per section: the major it writes, the majors it reads (4.4, **R-S2**) |
| `content_build_hash` | string | 16 hex | `BuildHash` with the default item rules, including the field layout hash (4.5) |
| `segment_format` | int | `1` | `kSegmentFormat` (`common/content_registry.h:49`) |
| `hailstone` | `{protocol, min_client, caps}` | `{1, 1, 7}` | `HAILSTONE_PROTOCOL_VERSION`, `HAILSTONE_MIN_CLIENT_PROTOCOL`, `HAILSTONE_SERVER_CAPS` and the caps this build can offer |
| `db` | `{server, bots, custom_newest, custom_required_expand}` | `{9330, 9057, 18, 17}` | Upstream and bots versions as today; the newest custom entry the binary carries; the custom expand entries it needs to boot (5.2) |
| `migrations` | list of `{set, version, phase}` | `[{"custom", 16, "expand"}]` | Migrations added since the release's parent, with their phase (5.2) |
| `control_api` | int | `1` | hs-control's API version (`/api/v1/`) |
| `node_protocol` | int | `1` | The supervisor interface version (6.3) |
| `binaries` | map name → sha256 | | Same as `SHA256SUMS`, for the GUI |

`release.json` is generated by the build from constants in the code, never typed by hand. A test
(`release_manifest_test`) checks that each field equals the constant it comes from.

### 3.3 Building a release

`utils/release/hs-release <ref>`, run in the build container (the test server's `hailstorm-server` today; the
`/src/.git` mount is read-only, which is enough):

1. Resolve `<ref>` to a commit. Refuse when the release already exists.
2. `git archive <sha>` into `/server/build-cache/<sha>/src` (a clean tree, so no `-dirty`). `git archive` leaves
   submodules out, so each submodule is then checked out at the revision the commit records (`git ls-tree <sha>
   submodules/`), from the local mirror of that submodule (`git -C /src/submodules/<name> archive <rev>`; fetched
   first if the revision is missing). `--dev <worktree>` instead copies a worktree's current build and marks the
   release `dev`.
3. vcpkg packages: `vcpkg install` from the commit's `vcpkg.json` with the commit's vcpkg, into
   `/server/build-cache/vcpkg/<manifest_hash>/` (one folder per manifest hash and vcpkg revision, reused by every
   release with the same pair, so this costs nothing in the usual case). Recorded in `release.json`. The main
   checkout's `/src/build/vcpkg_installed` is never used for a release.
4. Configure with `-DHAILSTORM_BUILD_ID=<sha>`, `-DVCPKG_INSTALLED_DIR=<that folder>` and otherwise the same flags
   as `hst-build-wt`, into `/server/build-cache/<sha>/build`. ccache keeps this to the files the commit changed.
5. Build `world zone loginserver ucs hs-control hsctl hs-node export_client_files hs_control_web`. Copy
   `utils/patches/*.conf` and the opcode files into `assets/` (3.1).
6. Split debug info (`objcopy --only-keep-debug`, `strip --strip-debug`, `--add-gnu-debuglink`), write
   `release.json`, `SHA256SUMS`, sign it (3.5), rename `.partial`.
7. Delete `build-cache/<sha>` unless `--keep-build` (the vcpkg cache stays).

Every binary gets the same build id: `hs-control/build_id.cmake` moves to `common/build_id.cmake` and writes
`common/hs_build.h` (`HS_BUILD_ID`), used by world (replacing `Build()` at `world/world_control_link.cpp:72`), zone
hosts, login, UCS, hs-node and hs-control.

### 3.4 Retention

Kept: every release a process runs, the previous committed release (the rollback target), and the newest
`deploy.keep_releases` (default 5). `debug/` of a release no longer kept is kept for `deploy.keep_debug_days`
(default 90) so old core files can still be read. hs-control prunes after each commit.

Disk: 5 releases with debug info is about 6.4 GB (measured sizes); 701 GB are free.

### 3.5 Signing and copying to other machines

- `SHA256SUMS` is signed with Ed25519 using the client's `hailstone_sign` format, with a **server release key**
  separate from the client and add-on keys. The supervisor refuses a release whose signature doesn't verify against
  the key in its config.
- On one machine every stack mounts the same `/server/releases`, read-only in the zone host and control stacks.
- With several machines, hs-node fetches missing releases from hs-control's file service (the one "Patching at login"
  needs; until then a plain HTTPS endpoint in hs-control, behind the shared key), into `<sha>.partial/`, then checks
  and renames.

### 3.6 As built (D5-1)

Code: `common/build_id.cmake` (moved from `hs-control/`), `common/hs_build_id.{h,cpp}` (`hs::BuildId()`; only this
file includes the generated `common/hs_build.h`, so a new id recompiles one file), `common/hs_release.{h,cpp}` (the
constants, `release.json`, `SHA256SUMS`, the signature, `ThisRelease()`), `utils/release/hs_release_tool.cpp`
(`hs-release-tool`), `utils/release/hs-release`, `utils/release/hs-release-prune`; tests
`tests/release_manifest_test.h` and `utils/release/test-hs-release.sh`; key handling in `runbook-release-key.md`.
Every process logs `Build [<id>]` (and `release [<folder>]`) from `PathManager::Init`; world's build string is the id.
Every binary also carries the string `HS_BUILD_ID=<id>` (`hs_build_id_marker`: forced into every program that links
`common` with `-u`, compiled into `shared_memory` and `quest_runner_lua` by `hs_embed_build_id()`), and `hs-release`
checks each binary it packages for its build's marker: a required binary without it stops the release, an optional one
is left out (a stale copy, such as `quest_runner_constants`, which `all` does not build).

Differences from 3.1-3.5, all small:

- **`hs-release-tool`** is a new binary in every release's `bin/` (keygen, public, constants, manifest, sums, sign,
  verify). `hs-release` runs the one from the build it packages, so `release.json`'s constants are that build's. hs-node
  (D5-4a) calls `hs::release::VerifyRelease` directly. `bin/` also takes `shared_memory`, `import_client_files`,
  `quest_runner_lua` and `quest_runner_constants` when built, and the release has `tools/quest-runner/` (hs-control
  looks for it beside its `bin/`).
- **`release.json`** also has `build_id` (the id compiled in) and `hailstone.server_caps`; `hailstone.caps` is
  `HAILSTONE_CLIENT_CAPS_KNOWN` (every bit the build can offer). Until D5-3a, `db.custom_required_expand` equals
  `custom_newest` and every entry in `migrations` has phase `expand`; `migrations` lists the custom entries newer than
  the committed release's (`/server/current/release.json`), all of them without one. `zone_state` is `{}` until the
  zone answers `--state-caps` (`hs-release` runs it only when the zone binary has that flag). `content_build_hash` is
  today's `BuildHash` with default rules; D5-2b adds the layout hash. `servertalk` comes from
  `hs::release::kServertalkVersion`/`kServertalkMinPeer` (1/1), which D5-2a's hello uses or moves to `servertalk.h`.
- **Dev releases** are `releases/<sha40>-dev-<UTC stamp>/` (two dev builds of one commit can't share a name), with
  `"dev": true`; a folder with `-dev-` must hold a dev release.
- **A fast path:** `hs-release --from-worktree <wt>` packages a worktree's existing build as the release of its HEAD,
  refused when the worktree has local changes (untracked or ignored files under `utils/patches/` and
  `loginserver/login_util/*.conf` count, since they would be packaged), when the build's id is not HEAD's (build it with
  `HAILSTORM_BUILD_ID=<sha12>`: the container can't see a worktree's git directory), or when a binary lacks that id's
  marker (a target not rebuilt since). Its vcpkg is the main checkout's,
  which `release.json` says. For test servers; `hs-release <ref>` is the real path.
- **Submodules** come from mirrors in `build-cache/mirrors/<name>.git`, cloned from the main checkout's submodule when
  that is a usable repository (vcpkg today) and otherwise from `.gitmodules`' URL (websocketpp: its git directory is
  outside the container), and fetched when the revision is missing. Each is a `git archive` of its revision, except
  `submodules/vcpkg`, which is a `git clone --shared` of the mirror checked out at the revision: vcpkg resolves
  `vcpkg.json`'s `builtin-baseline` with `git show` in its root's git directory. vcpkg downloads are kept in
  `build-cache/vcpkg-downloads/`.
- **ccache:** `CCACHE_BASEDIR` is `build-cache/`, and the build folder is `build-cache/<sha>/src/build`, so releases of
  different commits share cache entries.
- **Signing:** `SHA256SUMS.sig` holds hailstone_sign-style records, `key <hex>` and `signature <hex>` (over every byte
  of `SHA256SUMS`). The secret key goes in on standard input (`--key -`), so it is never stored on the server; without
  a key the release stays complete but unsigned in `<name>.partial/` until `hs-release --finish <name> --key -`. A
  release signed with any key but the supervisors' (`deploy.release_key` in `hailstorm.json`, relative to `/server`,
  else `/server/release.pub` when it exists; `HS_RELEASE_PUB` overrides, `none` skips) is not put in place. The secret
  key is made and kept on a machine that is not a server; the docker host counts as the server
  (`runbook-release-key.md`).
- **Assets:** `utils/patches/patch_*.conf` go to `assets/patches/`, the other `utils/patches/*.conf` and
  `loginserver/login_util/*.conf` to `assets/opcodes/`; any other file in `utils/patches/` stops the release. UCS reads
  its mail opcodes from `assets/opcodes/` too, and hs-control serves the release's `web/` instead of
  `control.web_root`. Each RoF2 patch load logs its file (`Patch [RoF2] opcodes from [...]`).
- **Debug info:** `debug/<binary>.debug` with a GNU debuglink, plus hard links `debug/.build-id/xx/yyyy.debug`, so
  `gdb -iex 'set debug-file-directory /server/releases/<sha>/debug' bin/zone core` finds it. A release folder holds
  plain files only (no symbolic links); `SHA256SUMS` lists `debug/` too, and a release whose whole `debug/` was pruned
  still verifies.
- **Retention** is `hs-release-prune` (3.4): it keeps `current`, the release `state/previous-release` names, the one
  `/server/bin` points into, every release a process runs (`/proc/*/exe`, until hs-node's process table in D5-4a) and
  the newest `deploy.keep_releases`; a removed release's `debug/` moves to `releases-debug/<name>/` for
  `deploy.keep_debug_days`.

---

## 4. Compatibility between builds

A hot patch has two builds running at once for minutes (or longer, if it is paused). Every boundary they share gets
a version, and the deploy engine checks them all before it starts (the "plan" phase, 7.2).

### 4.1 Client protocol

Built in step 1 and 4 (`common/hailstone_protocol.h:29-47`): a version, a minimum, and capability bits. Rules for
step 5:

1. **A hot patch never raises `HAILSTONE_MIN_CLIENT_PROTOCOL`.** The plan check refuses a release whose
   `hailstone.min_client` is above the running one's. Raising it is its own kind of release (4.1.1).
2. **New features are capability bits.** A server keeps the old path for a client without the bit.
3. **World offers only what every running zone build supports.** During a patch, world's `HailstoneServerHello.caps`
   is the intersection of `hailstone.caps` across the running releases (from `release.json`, sent by hs-control as
   `release.caps`). A player who logs in mid-patch gets the smaller set and keeps it until the next login. That way
   a player never moves into a zone on a build that can't answer a capability he was promised.
4. **Zone moves keep the session's caps.** The state of a moving client carries the caps negotiated at login; the
   target host uses them as they are.
5. **A deploy never moves a session to a build that lacks one of its caps.** This matters for a deploy back to an
   older release after commit (7.6): players who logged in after the commit hold the newer build's caps. World
   reports the union of caps held by live sessions (counted per bit at login and logout). The plan check refuses a
   target whose `hailstone.caps` lacks a bit some live session holds, and says how many players hold it. With
   `--drop-caps`, the deploy instead sends those players to the server list with a message ("The server is being
   updated, please log in again") before their zone moves; they log in again and get the target's caps. No client
   change.
6. **Bits used only at character select are not session caps** (`HAILSTONE_CAPS_SELECT_ONLY`, today bit 4,
   `HAILSTONE_CAP_SELECT_MESSAGE`, slice W5-4n). They matter only on the world stream before the player enters a
   zone, so a live session never uses them, and a login during the patch already has them masked by `release.caps`
   (rule 3). World leaves them out of the caps it counts for `caps.held` (`hs::caps::Held`,
   `common/hailstone/caps.h`), and the plan check ignores them both in "T lacks a bit some session holds" and in the
   "sessions with unknown caps" case (`hs-control/deploy_plan.cpp` `ClientCaps`). A rollback to a release before
   W5-4n (7.6) is therefore not refused for bit 4. Limit: an hs-control built before W5-4n still counts bit 4 in the
   unknown-caps case after a world restart (it reports unknown until those sessions zone once, or `--drop-caps`).

#### 4.1.1 Raising the minimum client

1. Publish the client update first (the updater's "update required" path that `IsHailstoneBuildAdmitted` and
   `min_build` already use, `world/client.cpp:550-561`).
2. hs-control shows the share of online players per Hailstone protocol (world reports it from the handshake).
3. The admin raises the minimum. It applies at the next login only; online players are never kicked (the same rule
   the owner chose for `min_build`, step4-plan.md answer 8).

### 4.2 Servertalk (world, zone hosts, login, UCS, hs-control)

Today: no version in the handshake (`servertalk_client_connection.cpp:240-247`), and most handlers either compare
exact sizes or check nothing (section 2). The content feed doc already records that grown structs force a same-build
restart (content-feed.md:376).

Step 5 adds:

1. **A hello on every servertalk connection.** Right after the shared-key handshake, both sides send
   `ServerOP_HsPeerHello` (JSON in the `THSC` envelope management.md already uses):
   `{"servertalk": 4, "min_peer": 1, "build": "<sha40>", "role": "zonehost"}`.
   A peer outside `[min_peer, servertalk]` on either side is refused with a logged reason and the connection closed.
   No other message is handled before the hello. World's leader epoch is not in this hello: it is in W's
   `world.hello` (W 3.4), sent right after it.
2. **`SERVERTALK_VERSION` and `SERVERTALK_MIN_PEER`** live in `common/servertalk.h`. Any change to a servertalk
   struct or the meaning of a message bumps the version. **R-H1:** H's single `servertalk_abi` number in the host
   `hello` (H 6.1) becomes this pair, so release N and N-1 can overlap; a single number that must match forbids
   every rolling patch that changes a struct.
3. **Structs only grow at the end.** A receiver accepts `size >= sizeof(the oldest layout it supports)` and reads the
   fields the size covers. A field is never removed or reordered; a struct that must change shape gets a new
   ServerOP, and the old one is kept until `min_peer` passes it.
4. **A check in CI.** `utils/scripts/struct_abi.py <shaA> <shaB>` compiles a probe of every struct in
   `common/servertalk.h` at both commits (`offsetof` and `sizeof` for each field) and fails when a struct shrank, a
   field moved, or a struct changed without a version bump. The same tool makes the content layout hash (4.5).
5. **Old exact-size checks become minimum-size checks** only where a struct grows; the 57 exact checks (section 2)
   are converted when their struct first grows, not all at once.

`min_peer` is normally the version of the previous committed release, so release N talks to N-1. The plan check
refuses a patch when the running and the new release don't overlap.

#### 4.2.1 As built (D5-2a)

Code: `common/hs_peer_hello.{h,cpp}` (the hello, the window check and `HelloGate`, the per-connection state), driven by
`common/net/servertalk_server_connection.cpp` and `servertalk_client_connection.cpp`, so every servertalk server and
client has it (world, zone, UCS, QueryServ, login, eqlaunch, hs-control, and D5-4a's port 3011 listener when it
lands). `ServerOP_HsPeerHello` 0x47B4, `SERVERTALK_VERSION` 1 and `SERVERTALK_MIN_PEER` 1 are in `common/servertalk.h`;
`hs::release::kServertalkVersion`/`kServertalkMinPeer` stay as copies that `hs_release.cpp` asserts equal. Tests:
`tests/servertalk_hello_test.h` (the window both ways, the gate, and real loopback links: a client and server of this
build, a peer that skips the hello, an out-of-range hello, an overlapping one), `utils/scripts/tests/test_hs_struct_abi.py`.
Live test: `utils/release/live-d5-2a.sh`.

Differences from 4.2, all small:

- **The hello's JSON** is `{"op": "peer.hello", "servertalk", "min_peer", "build", "role", "identity"}`: `build` is
  `hs::BuildId()` (the 12-character id D5-1 compiles in), `role` the program (`GetPlatformName()`), `identity` the
  connection's servertalk identity. Both ends compute the same overlap check (4.7's servertalk row) and speak
  `min(servertalk)`; `PeerHello().Negotiated()` gives it, though nothing needs it while every build is at 1.
- **A peer without a hello is a release before D5-2a** and counts as servertalk 0, outside every window
  (`SERVERTALK_MIN_PEER >= 1` is asserted): its first message is refused, and so is silence for 10 s after the
  handshake. On a listener the connection is handed to the program (`OnConnectionIdentified`) only after the peer's
  hello is accepted; on a client, `OnConnect`'s callback runs only after the server's. A refused link closes 250 ms
  after the refusal, so the peer gets our hello and logs its own reason; a refused client waits 5 s before it connects
  again, and a listener logs a refusal at most once per 30 s per address and reason (the count of the rest follows).
- **Stock EQEmu peers are not refused** where they can occur: world's link to a loginserver (it may be
  login.eqemulator.net), the loginserver's listener (worlds of other servers) and world's `WebInterface` identity use
  the `Optional` policy: a peer that sends no hello talks without a version, as today; a hello, if sent, is checked
  like any other. A legacy-protocol login link has no handshake and no hello. Every other link is `Required`.
  So the login link is **not version-gated**: a Hailstone Server world or loginserver from before D5-2a also sends no hello
  and is served as a stock peer. Its structs and ServerOPs therefore stay stock-compatible forever, whatever the
  windows; `struct_abi.py` holds them frozen (below and 4.6). Owner to confirm this deviation.
- **The hello's wire form is frozen**: a THSC header at format 1 (`hs::peer::kHelloFormat`) and the JSON, written and
  read by `hs_peer_hello.cpp` itself rather than by `hs::control::protocol::Encode`/`Decode`. A hello whose header
  says a later format still reads (same 16-byte layout), so a future THSC format bump for hs-control cannot make two
  overlapping releases refuse each other's hello. `ServerOP_HsPeerHello` 0x47B4 is frozen in the ABI rules too.
- **`HS_SERVERTALK_WINDOW=<servertalk>:<min_peer>`** makes a process say another window, logged as a warning, so the
  live test can play a newer release (`2:1` overlaps today's `[1,1]`, `3:2` does not) without a second build.
- **`struct_abi.py`** reads the layouts from the DWARF of a probe compiled at each commit (`git archive` of `common/`,
  or a folder), not from generated `offsetof` code: every struct, class and union declared in `servertalk.h`, with
  each field's offset, size and type (anonymous unions flattened, bit-fields with their bit offset). It also compares
  the `ServerOP_` numbers (renumbered, or a number reused by another name; a removed ServerOP fails while the
  windows overlap, rule 3). `utils/scripts/struct_abi_rules.txt` adds the **payloads declared in other headers** that
  handlers send over servertalk as they are (`ServerSharedTask*_Struct` of `shared_tasks.h`, `eqTimeOfDay`, and six
  structs of `eq_packet_structs.h`: group invite and cancel, guild tribute timer, parcel, buyer message, who-all),
  which are held to the same rules; a new handler that sends such a struct adds a line. It also lists the **frozen**
  structs and ServerOPs, which fail on any change whatever the windows and the known file: the login link's
  (`ServerOP_NewLSInfo`, `LSStatus`, `LSClientAuth`, `UsertoWorldReq`/`Resp` and the rest, with their structs) and the
  hello's opcode. A rule that matches nothing fails, so the lists cannot go stale silently. Known grown structs are
  listed with their new size in `utils/scripts/struct_abi_known.txt` (today: C5-1's `ServerZoneIncomingClient_Struct`,
  134 → 143), and a ServerOP removed on purpose as `ServerOP_X<TAB>removed<TAB>reason`. Its
  `layout` subcommand prints one commit's probe as JSON for D5-2b's content layout hash. CI runs it against the
  change's base (`.github/workflows/build.yaml`). Step 4 against this branch: the windows do not overlap (step 4 has
  no hello), C5-1's struct is reported as known grown, and `ServerOP_HsPeerHello` as added.
- **The exact-size checks are unchanged** (rule 5: each is converted when its struct first grows).
- **Lifetime fix (D5-2aF, wave 4).** TSan found 44 heap use-after-free reports in `ServertalkHelloTest`; two were
  production bugs, one of them D5-2a's own. (1) D5-2a's client disconnect handler reset `m_connection` first and then
  touched more members: that reset dropped the last reference to the `TCPConnection` running the handler, freeing the
  lambda (and its captured `this`) mid-call. It ran on every lost link of every servertalk client (zone, UCS,
  QueryServ, eqlaunch to world). (2) Stock EQEmu: `~TCPConnection` called `Disconnect()`, whose close callback ran on a
  later loop turn against the freed object, and so did a write cancelled by the close; a connection destroyed while
  its close was pending did the same. A `ServertalkClient` destroyed while connecting got its connect and DNS callbacks
  on freed memory. Fixed in `common/net/tcp_connection.cpp` (a destroyed connection clears its handle's data and closes
  silently; the close callback moves `m_on_disconnect_cb` out before calling it, so an owner may drop the connection
  from inside it; cancelled writes find the connection through the stream), `servertalk_client_connection.cpp` (the
  reset moved last; a liveness token for the DNS and connect callbacks) and both servertalk connection destructors
  (they unhook their callbacks from a `TCPConnection` that `Handle()` may have handed out). The test was not changed:
  its teardown was legal, the code was not. `utils/scripts/hs_tsan_tests.sh` now passes with 0 reports.
  `ServertalkLegacyClient` (stock, unused by Hailstone Server) keeps the same connect/DNS `this` captures; not touched.

#### 4.2.2 EmuOpcode numbers (W5-4n review)

An `EmuOpcode`'s number is its position in `common/emu_oplist.h` (then `mail_oplist.h`), so inserting an entry moves
every entry after it. Some of them travel between processes as raw numbers: `RezzPlayer_Struct.rezzopcode`
(`common/servertalk.h`) carries `OP_RezzRequest`/`OP_RezzComplete` from one zone through world to another. During a
hot patch two releases' zones run under one world, so a moved number loses a resurrection silently. The rule from
W5-4n on: **new opcodes are appended in the `[append-only]` section at the end of `emu_oplist.h`, never inserted
above it.** `HailstoneSelectMessageTest::OplistNumbersTest` pins `OP_RezzComplete` = 568 and `OP_RezzRequest` = 569
(their numbers on `phase2/step5-zone-hosts`) and checks the section is last. struct_abi.py checks layouts and ServerOP
numbers only, not enum values inside payloads. Earlier releases already differ from each other here (step 4 -> step
5 inserted Hailstone opcodes alphabetically, as did C5-1); a hot patch across them is not supported anyway (zone hosts
start in step 5).

### 4.3 hs-control and world

Already tolerant: JSON bodies in a fixed header, so fields can be added (management.md:689-691). hs-control checks
`control_api` and `node_protocol` from `release.json` and refuses to command a supervisor or world whose version it
doesn't know.

### 4.4 Zone state (R-S2)

Area S owns the format (S 5.3): every section has its own version; a **minor** bump adds fields an older build skips;
a **major** bump changes meaning, and the new build carries a converter from the previous major only. A build
answers `zone --state-caps` with the majors it reads per section, and hs-control compares them before every move.
S has no mode in which a build writes an older major.

What the deploy does with that:

- `release.json` carries the `--state-caps` output per section (3.2; **R-S2**: the build runs `zone --state-caps`
  and the format is stable JSON).
- **Forward** (R → T): for every section R writes, T must read R's major. Otherwise the patch is refused (S would
  refuse each move anyway).
- **Back** (T → R, before commit): for every section that is not droppable, R must read T's write major. Minor bumps
  always pass (R skips the new tags, and those fields are lost on the way back, which the plan lists). A major bump
  in a non-droppable section makes the patch **one-way** (7.6): the plan shows it in red and needs `--one-way`.
- A major bump in a droppable section passes; the plan lists the sections that will be reset on a move back.

The rollback refusal across a major bump, and whether an override loads those sections fresh, is S's owner question
6; this design follows its answer and adds nothing. "Move back any time before commit" therefore holds only for
patches without a major bump in a non-droppable section, and the plan says which kind a patch is.

The state carries the content version the zone used (plan, "Live content changes") and the reload generation
(section 9.2, **R-S3**).

### 4.5 Content segments (fixes found while designing)

The content registry maps segment files whose layout depends on the build (`BuildHash`, `common/content_build.cpp:501-517`).
Today a zone opens whatever `current` names and never compares the build hash with its own
(`common/content_registry.cpp:1106-1132`, `:1190-1199`). One `current` file serves all builds
(`content_build.cpp:439-442`). With two builds whose `ItemData` differs, the second would read the first's layout.

The fix (slice D5-2b):

1. **The hash covers the layout, not just the size.** `BuildHash` today hashes only `sizeof(EQ::ItemData)` and
   `sizeof(SPDat_Spell_Struct)`, so a field reordered or retyped without a size change keeps the hash. The build
   generates `common/content_layout_hash.h` with `HS_CONTENT_LAYOUT_HASH`: a hash of `offsetof`, `sizeof` and the
   type name of every field of `EQ::ItemData` and `SPDat_Spell_Struct`, made by the same probe as the servertalk ABI
   check (`struct_abi.py`, 4.2). `BuildHash` adds it. A CI check regenerates the header and fails when it differs
   from the checked-in one, so a struct change can't land without the hash changing.
2. A zone computes its own `BuildHash(rules)` and refuses a version whose build hash differs ("segments of build X,
   this zone is build Y"), the check `LoadPublished` already does against the *expected* hash
   (`content_registry.cpp:1149`).
3. `current` becomes one file per build: `current.<build_hash16>`. World writes the file for its own hash. The old
   name `current` stays a copy of world's, for one release, so an old zone still boots.
4. `world content:build-segments` (a new CLI of the *new* release's world binary) builds the segments of the current
   content version for its own build hash and writes its `current.<hash>`. The deploy engine runs it in the
   "segments" phase (7.2) when `content_build_hash` differs between the releases.
5. **A standby world touches no registry file (R-W3).** Today every world process removes `current` and the
   version-0 manifests at boot, then waits up to 60 s for the publish lock (section 2). W's boot order (W 3.2)
   already moves `WithdrawBootVersion` and the boot apply after the leader lock. The deploy needs two more things:
   (a) a standby does no registry writes at all (no withdraw, no apply, no `WriteCurrent`) until it holds the lock;
   (b) a world that becomes leader by a **warm** takeover (W 4.1: zone hosts are connected) does not withdraw
   `current.<hash>` of any build, because running and starting zones depend on them; it withdraws only on a cold
   start. D5-5 has the live test.
6. **Publishes wait during a patch whose build hashes differ**, so no content version exists for only one of the
   two layouts. The hold is a row, not a held lock (a GET_LOCK held for 40 minutes or more is lost silently by any
   hs-control restart or DBcore reconnect, section 2):
   - Table `hs_content_holds` in the content DB (`name` PK, `reason`, `deploy_id`, `since`).
   - The deploy takes `GET_LOCK('hs_content_publish', 10)` (so no publish is half done), inserts the row
     `name='deploy'`, and releases the lock at once. Commit or rollback deletes the row the same way.
   - Every writer that can make a **new registry version** (the content apply: publish from the GUI or hsctl, the
     console and GM applies, imports; and world's boot apply) reads `hs_content_holds` inside its locked transaction,
     right after its `IS_USED_LOCK` check, and refuses with "content publishes are held by deploy N" when the row
     exists. World's boot apply on a warm takeover does not need a new version and is not held.
   - Writers that take the same lock but make no registry version are **not** held: quest script saves
     (`script_store.cpp:1177`) and quest data edits (`quest_data_edit.cpp:35`). A policy-only apply advances the feed version
     and reuses the existing registry segments. It can proceed during a layout hold. A combined apply that
     changes a registry domain or the content set still waits. See `MakesRegistryVersion` in
     `common/content_apply.cpp` and `RegistryDomain` in `common/content_publish.h`.
   - hs-control shows "held by deploy N" on the Content page. When the hashes are equal (most patches), nothing is
     held.

#### 4.5.1 As built (D5-2b)

Code: `common/content_layout_hash.h` (generated, checked in), `utils/scripts/struct_abi.py content-layout`,
`common/content_build.{h,cpp}` (`kContentLayoutHash`, `BuildHash(rules, layout)`, `LayoutReads`,
`WithdrawBootVersion` by layout, `RetireLayout`, `WriteCurrent`/`RemoveCurrent` per build), `common/content_registry.{h,cpp}`
(`CurrentName`, `FindCurrent`, `AllCurrent`, `Registry::SetBuild`/`Reads`/`BuildFor`, the check in `Prepare`),
`common/content_swap.cpp`, `common/content_acks.{h,cpp}`, `common/content_publish.cpp` (`PruneSegments`),
`common/content_apply.{h,cpp}` (`ApplyInput::segments_only`), `world/cli/cli_content_registry.cpp`
(`content:build-segments`, `content:retire-layout`), `world/main.cpp`, `world/world_content_feed.cpp`, `zone/main.cpp`. Tests:
`content_registry_test` (`SideBySideTest`), `content_build_test` (the layout in the hash, `LayoutReads`, withdraw by
layout), `content_segments_test` (`BuildSegmentsTest`, the acks), `utils/scripts/tests/test_hs_struct_abi.py`
(`ContentLayoutTest`: a reorder, retype or rename at equal size, also inside a held struct, changes the hash). CI
step "Content layout hash". Live test: `utils/release/live-d5-2b.sh`.

Differences from 4.5 items 1-4, all small:

- **The layout hash** is FNV-1a 64 over one line per struct (`struct <name> <size>`) and one per field (name, offset,
  size, DWARF type name, bit size and offset) of `EQ::ItemData`, `SPDat_Spell_Struct` and every struct their fields
  hold (today `EQ::item::ItemEffect_Struct`), read from the DWARF of the same probe `struct_abi.py` compiles. Field
  names count too, so a rename changes the hash (harmless: one rebuild of the segments). g++ 13 (the build container)
  and g++ 16 give the same file. The header also has `HS_CONTENT_LAYOUT_ITEM_SIZE`/`_SPELL_SIZE`, which
  `content_build.cpp` `static_assert`s against `sizeof` (not on MSVC), so a size change without regenerating fails the
  build at once; CI's `--check` catches the rest.
- **A process checks its layout, not its exact build hash.** The build hash also covers nine item rules, and world
  reads them only at its boot, so a zone started after a rule change computes another hash for the same layout. A zone
  (and world) therefore accepts a build hash when `LayoutReads` says it is `BuildHash(r)` for some of the 512 rule
  sets under its own layout, and refuses any other ("segments of build X, this process is build Y: another content
  layout"). The check is in `Registry::Prepare`, so it covers the boot and every swap.
- **Which `current` a zone opens** (`FindCurrent`): `current.<own hash>`, else the newest `current.<h>` of its layout
  (world under other item rules), else the legacy `current` when it names a build of its layout (a world from before
  D5-2b). A zone of a layout nobody built for waits its 120 s and exits with "segments of build ... only, this process
  is build ... (another layout)".
- **World's notice names its own build.** A zone of another layout (the T zones of a patch, connected to world R)
  prepares its own build's segments of the same registry version (`Registry::BuildFor`), which `content:build-segments`
  made; world counts such a zone current (`ZoneAcks::SetReads`). A version that only R's build has is "not taken"
  with the reason, and retried, until T's segments exist (publishes are held during such a patch, D5-6b).
- **Withdraw and prune.** World's `WithdrawBootVersion` removes only its own layout's `current.*` (all item rule sets:
  it has not read its rules yet), the legacy `current` when it names that layout, and those builds' version 0
  manifests; another release's are left. `PruneSegments` keeps every version any `current.*` names.
  `PublishBootVersion` (tests and tools since R3c) still clears set 0 of other builds.
- **Retiring a layout.** Because `PruneSegments` keeps whatever any `current.*` names, a release's `current.<hash>`
  files and segments stay until its layout is retired: `world content:retire-layout <layout>|own`
  (`RetireLayout`) removes every `current.*` of that layout (any item rules), the legacy `current` when it names it and
  its version 0 manifests, then prunes as a publish does (files younger than `Content:SegmentKeepMinutes` wait for a
  later prune). It refuses the binary's own layout unless given `own`, which is how the retired release's own binary
  retires itself without knowing its layout hash. It must run only when the two releases' layouts differ (else it
  removes the running world's `current`) and once no world or zone of that layout runs. **D5-6 owns it:** the commit
  (phase 10) runs R's `world content:retire-layout own` from R's release folder, and a rollback that undoes the
  segments phase (5) runs T's; by hand, for a release that is gone. A layout nobody retires keeps one full segment
  set on disk, and a later boot of that release starts from its stale `current.<hash>`, so D5-6 must not skip it.
- **`world content:build-segments`** is an adopt with `ApplyInput::segments_only`: the journal's version, built (or
  reused) for this binary's build hash, `current.<hash>` written; no publish lock, no resend marks, no
  `hs_content_meta` note, no legacy `current`, no pruning. Exit 0 when the segments are ready, 1 otherwise (nothing
  applied yet, tables with withheld edits and no older segments of this build, a write failure).
- **`HS_CONTENT_LAYOUT=<16 hex>`** makes a process say another layout hash (logged as a warning), so the live test
  plays a second release with one build, as `HS_SERVERTALK_WINDOW` does for D5-2a. It never names a real release.
- Not in this slice (as 15 says): R-W3's warm takeover (D5-5) and the publish hold (D5-6b).

### 4.6 Login

Login and world use `EQEMU_PROTOCOL_VERSION "0.3.10"` (`world/login_server.cpp:613`); unchanged in phase two. Login
gets the servertalk hello like everything else.

As built (D5-2a, 4.2.1): login and world send the hello, but neither refuses a peer without one, because the peer may
be a stock EQEmu loginserver or world. The login link is therefore outside the version window: its structs and
ServerOPs never change (frozen in `utils/scripts/struct_abi_rules.txt`), and a release that needs a different login
message adds a new ServerOP rather than changing an old one.

### 4.7 The compatibility check, in one table

The plan phase (7.2) computes this for the running release R and the target T and shows it:

| Check | Pass when | Otherwise |
|---|---|---|
| Servertalk | `T.min_peer <= R.servertalk` and `R.min_peer <= T.servertalk` (the login link is not gated: its messages are frozen, 4.6) | refused |
| Zone state forward | for every section R writes, T reads R's write major | refused |
| Zone state back | for every non-droppable section, R reads T's write major | one-way patch (7.6); droppable sections that reset are listed |
| Client minimum | `T.min_client <= R.min_client` | refused (4.1.1) |
| Client caps | every cap bit a live session holds is in `T.caps` | refused, or `--drop-caps` (4.1 rule 5) |
| Content layout | `T.content_build_hash == R.content_build_hash` | allowed; publishes held for the patch (4.5) |
| DB | T's new migrations pass the linter; `T.custom_required_expand` is met by the DB once T's expand entries have run; no T entry is `offline` | refused |
| Ports | every machine with R hosts has a free port block for the first T host (6.4); no T host would get more than `max_zones` | refused, or sequenced: the plan shows the order |
| Control | `T.control_api`, `T.node_protocol` known to the running hs-control and supervisors | hs-control is patched first (7.3) |

---

## 5. Database migrations: expand and contract

### 5.1 The rule

A schema change is split in two halves that ship in different releases:

| Phase | Allowed | When it runs |
|---|---|---|
| **expand** | `CREATE TABLE`; `ADD COLUMN` at the end, nullable or with a default; `ADD INDEX`; widening an integer or `VARCHAR` when MariaDB can do it in place; new rows of seed data | Before any process of the new release starts (deploy phase "expand"), while the old build runs |
| **data** | Backfills and conversions, idempotent, in batches of at most `deploy.migration_batch_rows` (default 5,000) rows per transaction | A first pass while both builds run (it warms the new representation); the pass that counts runs after the last process of the old release has stopped (deploy "commit") |
| **contract** | `DROP COLUMN`, `DROP TABLE`, `RENAME`, narrowing, `NOT NULL` without a default, removing seed rows | In a *later* release, once no running or rollback build reads what it removes |
| **offline** | Anything that needs every process stopped (for example `world database:split`'s `RENAME TABLE` between schemas, databases.md:110-114) | Only in a maintenance window; a hot patch carrying one is refused |

Old code must keep working on the expanded schema. What the code does today decides two extra rules:

- **No `AFTER`/`FIRST` in `ADD COLUMN`.** Four real `SELECT *` queries read columns by position (section 2).
- **A table the old build `REPLACE`s gets no new column that the new build writes.** `REPLACE` deletes and
  re-inserts the whole row, so the old build would reset the new column to its default. There are 62 repository
  `Replace` calls and 26 raw `REPLACE INTO` in code (section 2). For those tables new data goes in a side table
  keyed by the same primary key. The linter knows which tables are replaced (5.3).

**The old representation is the source of truth until the data entry is applied.** While any process of the old
release can run (the whole deploy, and the observe window), the old build keeps writing only the old form. So:

1. The new build **writes both representations**, old and new, in the same transaction; or it **derives** the new
   one on read from the old one and treats a stored new value only as a cache. Which of the two is named in the
   data entry's comment; the reviewer checks it.
2. A data entry's first pass during the deploy is a warm-up only. Rows the old build changes after their batch are
   stale in the new form, so the entry is **not** marked applied by that pass.
3. At commit, after the last old-release process has stopped, the entry runs again in full (idempotent, batched)
   and only then is it marked applied. From then on the new build may read the new form alone. Code that relies on
   "applied" asks the runner's applied set (5.2), not the release number.
4. **Rollback before commit** marks every data entry of T `stale` in the applied set (it never was applied). Tables
   and columns only T writes stay (expand is not undone), but nothing reads them as current: R ignores them, and a
   later forward deploy of T reruns the data entries in full at its commit. A T build reading a T-only table before
   its data entry is applied must treat it as rule 1 says (derived or cache).

### 5.2 The runner

`ManifestEntry` (`common/database/database_update.h:22-31`) gets two fields:

| Field | Values | Default |
|---|---|---|
| `phase` | `expand`, `data`, `contract`, `offline` | `offline` for upstream (9xxx) and bots entries, required for custom ones |
| `after_release` | a sha | contract entries only, required there |

**Applied entries are a set, not a high-water mark.** Today `db_version` holds one integer per set and the check is
`DB >= binary` (`database_update.cpp:383-391`). With phases, a release whose newest entry is a contract (or data)
entry would refuse to boot until that entry ran, and the contract entry can only run once no older process is left:
the release could never start. So:

- New table `hs_migrations_applied` (player DB: `set`, `version` PK together, `phase`, `state` `applied` or `stale`,
  `applied_at`, `release`, `gtid_after`). The runner writes a row per entry in the same step as the entry.
  `db_version.custom_version` keeps being updated to the highest version below which every entry is applied, so
  stock tools that read it still see a sensible number.
- The binary carries two custom numbers (`common/version.h`): `CUSTOM_BINARY_DATABASE_VERSION` (the newest entry it
  knows, as today) and **`CUSTOM_REQUIRED_EXPAND`**, the highest expand entry the code needs. `release.json` records
  both (3.2).
- **Boot check (every binary):** every custom expand entry up to `CUSTOM_REQUIRED_EXPAND` is in the applied set,
  and the upstream and bots versions are `>=` as today. Data and contract entries never block boot. A process that
  finds the DB behind logs which entries are missing and exits.
- `world database:updates --phase <p>[,<p>...]` runs the pending entries of those phases in version order, and
  **skips** entries of other phases (a pending contract entry no longer blocks later expand entries). An entry may
  name `needs` (earlier versions it depends on); the runner refuses it until they are applied. The linter refuses
  an expand entry that touches a table or column that a pending earlier contract entry drops or renames.
- A contract entry runs only when its `after_release` is committed, no process of an older release runs, and the
  rollback release (3.4) is `after_release` or newer (hs-control's process table and `hs_deploys` answer that).

**Two settings instead of one flag.** Today one flag, `server.auto_database_updates` in `eqemu_config.json`
(`common/eqemu_config.cpp:128-130`), both makes world migrate at boot and turns on zone's "DB is behind" refusal
(`zone/main.cpp:299-307`). Turning it off to stop world migrating would also turn off every check. Step 5 splits it:

| Setting | Where | Default | Effect |
|---|---|---|---|
| migrate at boot | `database.migrate_at_boot` in `hailstorm.json`, read by world only | the value of `server.auto_database_updates`, so today's setup behaves as before | world runs pending `expand` (and, outside cluster mode, all) entries at boot |
| refuse when behind | none: always on, in world, zone hosts, UCS and hs-control | | the boot check above; not gated by any flag |

`server.auto_database_updates` is still read (upstream configs set it), but only as the default of
`migrate_at_boot`. In the cluster layout `migrate_at_boot` is `false` and the deploy engine runs the new release's
`world database:updates --phase expand` in the "expand" phase, and `--phase data` as described in 5.1.

The backup that `UpdateManifest` takes before migrating (`database_update.cpp:241-247`, a full dump) is replaced in
cluster mode by "the last nightly dump plus the binary log" (12.2), and a GTID mark recorded in `hs_deploys`, so a
migration can be undone to the exact point before it.

### 5.2.1 As built (D5-3a)

Code: `common/database/migration_runner.{h,cpp}` (`hs::migrations`: the rules without a database: phases,
`RunCustom`, the contract gate, the boot check, `ContiguousHigh`, the manifest lint, `{batch_rows}`),
`common/database/database_update.{h,cpp}` (the database side: `RunUpdates`, `BootCheck`, `RefuseWhenBehind`,
`EnsureAppliedTable`, `LoadApplied`, `MarkStale`), `MigrationPhase` and the fields `phase`, `after_release`, `needs`
on `ManifestEntry`, `CUSTOM_REQUIRED_EXPAND` in `common/version.h`; test `tests/database_update_test.h`; live test
`utils/scripts/server/migration_boot_refusal.sh`.

- **Only the custom track is a set.** `hs_migrations_applied` holds the custom entries (`set` = `custom`). The
  upstream and bots tracks stay one integer each in `db_version`: their entries run in version order, and since
  every one counts as offline unless reviewed and marked `expand` (owner answer 4.36), a pass that doesn't run
  `offline` stops the track below the first such entry (logged). The `set` column is there for when a reviewed
  upstream entry needs a row.
- **The table and the integer.** The runner makes the table first thing (`CREATE TABLE IF NOT EXISTS`) and records
  every custom entry at or below `db_version.custom_version` that has no row (`release` = `db_version`). A row wins
  over the integer, so a `stale` data entry counts as pending. A process that only checks (zone, UCS, hs-control, or
  world with `migrate_at_boot` off) never makes the table: without it the integer is the whole set. The runner
  raises `custom_version` to the highest version below which every entry is applied and never lowers it (older
  builds read it). `release` is the runner's build id; `gtid_after` is `@@GLOBAL.gtid_current_pos` (empty without
  a binary log).
- **`CUSTOM_REQUIRED_EXPAND`** is defined as `CUSTOM_BINARY_DATABASE_VERSION`, so a slice that adds an expand entry
  needs nothing more; the boot check takes the expand entries up to it (a contract or data entry at the top doesn't
  count), and `release.json`'s `db.custom_required_expand` is the highest expand entry at or below it.
- **Cluster mode is "this process runs from a release"** (`hs::release::ThisRelease()`). There, world's boot
  migration (`migrate_at_boot` true) runs `expand` entries only, `world database:updates` needs `--phase`, contract
  entries wait for their release, and no full dump is taken. A stand-alone server runs every phase at boot and in
  `world database:updates`, with one dump per run (stock took one per track).
- **The contract gate** (`hs::migrations::ContractRefusal`) checks `after_release` against the committed release
  (`/server/current`) and the rollback release (`/server/state/previous-release`): both must be `after_release` or
  later (either may be the older one: after a rollback deploy, 7.6, `current` is the older). Without a release history D5-3a only knows "the same commit" (a sha prefix of 7 or
  more); the gate takes an `at_or_after` answer, which D5-6c gives from `hs_releases`, and D5-6c also checks that no
  process of an older release runs before it asks for `--phase contract`.
- **Data entries:** `--data-warmup` runs them without recording them (rule 2); without it they run **in full** and
  are recorded, whatever their check query says (rules 3 and 4: a check can't see rows the old build changed after
  their warm-up batch, so only a warm-up and the other phases trust the check). An SQL holding `{batch_rows}` runs
  again until a pass matches no row, with `deploy.migration_batch_rows` (`hailstorm.json`, default 5000) in its
  place. The server's connections use `CLIENT_FOUND_ROWS`, so a pass counts rows **matched**, not changed: a batched
  statement's `WHERE` must exclude the rows it already converted (D5-3b's `batch-where` rule checks it). One that doesn't
  is stopped, as failed, after 50,000,000 rows' worth of passes (`MaxBatchPasses`: 10,001 at 5,000).
  `world database:updates --mark-stale <versions>` marks data entries stale (rule 4).
- **One runner at a time:** every pass (and `--mark-stale`) holds `GET_LOCK('hs_migrations')` on the runner's
  connection. A second runner (the standby world booting with the primary, or the deploy's `world database:updates`
  while a world migrates at boot) waits up to 600 s, then reads the applied set afresh; past that it runs nothing
  and fails (world then still makes its boot check).
- **The boot check** runs in world (after the boot migration, whatever `migrate_at_boot` says), zone, UCS and
  hs-control (which loads the default ruleset first, so `Bots:Enabled` decides whether the bots track counts, as in
  the others). Because T's hs-control refuses on a database without T's expand entries, the deploy runs expand
  (7.2 phase 3) before it restarts hs-control on T (phase 4); D5-6a/c must keep that order. The check logs one
  `Database is behind: custom migration [N] [name] (expand) is not applied` line per missing entry (or the
  upstream/bots version) and the process exits 1 (zone after its stock 5 s wait; it exited 0 before).
- **An entry that fails** stops the custom pass and is not recorded (stock asked on a terminal whether to skip it
  and then counted it as applied). Fix the database by hand and its check query records it on the next run (a data
  entry runs again instead).
- `world database:updates` exits 1 when an entry failed or an entry of an asked phase was refused (still pending),
  2 for bad arguments. `world database:version` also prints `custom_required_expand`.
- **`release.json`** lists each custom entry with its own phase; with a parent release it also lists the upstream and
  bots entries newer than the parent's `db.server` and `db.bots` (offline unless marked), so D5-6a's plan check can
  refuse them (`hs-release-tool manifest --since-server/--since-bots`, passed by `hs-release`).
- A manifest lint runs in the unit tests over the real manifests: a custom entry has a phase, only contract entries
  have `after_release` (7-40 hex), `needs` names an earlier entry, `{batch_rows}` only in data entries. Every custom
  entry merged before D5-3a (1-17) is `expand`. **An entry merged after D5-3a without a phase fails the unit tests
  and is refused by the runner**, so wave 2's other entries get `.phase = MigrationPhase::Expand` at merge.

### 5.3 The linter

`utils/scripts/migration_lint.py` runs in CI and in the plan phase on every migration the release adds:

- parses each entry's SQL and checks it against its phase's list (5.1);
- refuses `AFTER`/`FIRST`; refuses a new column on a table in `utils/scripts/replaced_tables.txt`;
- allows a `MODIFY` or same-name `CHANGE` in expand only when it can prove a widening against the column's old
  definition (5.4.1);
- on player tables, requires `ALGORITHM=INSTANT` or `ALGORITHM=INPLACE, LOCK=NONE` in `ALTER TABLE`, so MariaDB
  refuses the statement rather than silently copying a large table under a lock;
- refuses a contract entry without `after_release`, and a data entry without the rule-1 comment (5.1).

`replaced_tables.txt` is regenerated by the script, never edited by hand. It finds the tables from every
`Repository::ReplaceOne/ReplaceMany` call (the repository's table name) and from every `REPLACE INTO` in the code,
**case-insensitive and across lines**: the script extracts C++ string literals, raw strings included, joins
adjacent literals, and matches `REPLACE\s+INTO\s+` followed by the table name. A plain one-line grep for
`"REPLACE INTO` misses `raid_leaders` (`common/database.cpp:1628`, section 2); a fixture with that file checks the
script finds it. CI fails when the checked-in file differs from a fresh run.

### 5.4 DDL run by code

Step 4's rule lets code make its own "engine tables" when missing (step4-plan.md:105-107): 25 `CREATE TABLE IF NOT
EXISTS` and 8 `ADD COLUMN IF NOT EXISTS` today (section 2). In a hot patch the first T process to boot would then
change the schema outside the expand phase, outside the linter and the GTID marks, possibly at the same time as R's
own. Step 5 changes the rule:

1. **New schema changes go in custom expand entries**, from step 5 on. No new `CREATE TABLE`/`ALTER TABLE` in game
   code.
2. **The 33 existing statements go through one helper**, `hs::db::EnsureDdl(db, name, statement)`. A CI script
   (`utils/scripts/engine_ddl_lint.py`) extracts every DDL string in `common/`, `zone/`, `world/`, `hs-control/`
   outside the migration manifests, fails on any that does not go through the helper or is not in its allowlist
   (the 33 of today), and runs the allowlisted statements through the migration linter's expand rules
   (replaced tables, online algorithm on player tables).
3. **In cluster mode no ordinary process runs DDL.** `EnsureDdl` checks a process-wide setting: when
   `database.migrate_at_boot` is false, it only checks that the table and columns exist (`information_schema`) and
   fails the boot with the missing names when they don't. The deploy's expand phase runs `world database:updates
   --phase expand`, which also runs every `EnsureDdl` statement of T in create mode, so T's engine tables exist
   before any T process starts.
4. Stand-alone servers (`migrate_at_boot` true) keep today's behaviour.

### 5.4.1 As built (D5-3b)

Code: `utils/scripts/migration_lint.py` (`lint`, and `replaced --write|--check`), `utils/scripts/hs_sql_source.py`
(the C++ literal lexer and SQL splitter both scripts share), `utils/scripts/engine_ddl_lint.py`, the lists
`replaced_tables.txt` (generated, 69 tables), `migration_lint_allow.txt` (empty) and `engine_ddl_allow.txt`;
`common/database/engine_ddl.{h,cpp}` (`hs::db`); fixtures in `utils/scripts/tests/fixtures/{migration_lint,engine_ddl}`,
tests `utils/scripts/tests/test_hs_migration_lint.py` and `tests/engine_ddl_test.h`; CI step "Migration and DDL
linters"; live test `utils/scripts/server/d5_3b_live.sh` (steps 1-4).

- **One registry, not statements at the call sites.** The statements live in `hs::db::EngineDdlList()` (28 named
  entries: the 25 `CREATE TABLE` and the `ALTER`s, one entry per statement, so the 8 columns are 3 entries). Call
  sites call `EnsureEngineDdl(db, name)`; `world database:updates` with the expand phase runs the whole list in
  create mode ("Engine tables: [28] statements ran"). The logsys tables (`discord_webhooks`, `logsys_categories`)
  are in it, now `IF NOT EXISTS`. `engine_ddl_lint.py` therefore allows DDL literals only inside the registry and in
  the listed tools that make or copy tables on purpose (`outside` lines: the migration runner, dump, split,
  bots/mercs disable). A DDL literal counts as the registry only inside a `Ddl(...)` in `engine_ddl.cpp`;
  `EnsureDdl(...)` is called only there (rule `ensure-ddl`: code elsewhere calls `EnsureEngineDdl(db, name)`, so a
  statement outside the registry, which the expand phase would never run, cannot pass), and a custom migration's
  SQL constant counts only as its own definition, named elsewhere only by the manifest, declarations and readers
  such as `ParseSeed` (rule `manifest-run`).
- **A registry entry may carry a follow-up** (`DdlFollowUp`): in create mode, when its column is missing from an
  existing table just before the statement runs, a second statement runs after it. `quest_scripts.columns` uses it
  for `data_name`: `UPDATE quest_scripts SET handlers = NULL` so every script is scanned again (what
  `ScriptStore::EnsureTable` did itself before). Since `world database:updates --phase expand`, and world's boot
  migration, run the registry before any `ScriptStore::EnsureTable`, the reset has to live with the statement.
- **The mode** comes from `database.migrate_at_boot` when `hailstorm.json` is read. In check mode a missing table,
  column or index fails the call with the names and "run world database:updates --phase expand"; it reads
  `information_schema` in the table's role schema. A check failure does what a creation failure did at that call
  site before: content feed, change sets and hs-control's auth stop the boot; quest data, audit, the addon host and
  logsys log it and go on. Data buckets did not stop world before; now a missing `runtime_data_buckets` (either mode)
  stops world's boot (`DataBucket::PrepareTables` returns false only for that; a failed move of old rows is logged
  and retried at the next boot), and world's `main` now exits when `LoadDatabaseConnections` fails (a lost database
  connection included, which it used to ignore). No new boot-wide check was added.
- **`world database:engine-ddl [--create]`** (new) lists each entry with ok or what is missing and exits 1 when one
  is; the live test and the deploy can use it.
- **online-alter applies to every non-content table**, not only player tables (the roles map in
  `db_roles.cpp` decides; content tables are copied whole by the content feed). It found entries 3 and 7 (copying
  `ALTER`s on `house_plots` and `guild_relations`); they gained `ALGORITHM=INSTANT`, which changes nothing on a
  database that already ran them.
- **MODIFY and same-name CHANGE are contract unless proven a widening** (5.1: narrowing and `NOT NULL` without a
  default are contract). The linter compares the new definition with the column's old one: the definition earlier
  manifest entries left, else a comment line in the entry `widens: <table>.<column> <old definition>` (for a stock
  table; the reviewer checks it against the schema). A widening keeps NULL allowed, keeps a DEFAULT, keeps every
  value (integer as wide or wider with the same sign, or unsigned to a wider signed; longer CHAR/VARCHAR/BINARY/
  VARBINARY, CHAR to VARCHAR; larger TEXT/BLOB; DECIMAL with as many integer and fraction digits; FLOAT to DOUBLE;
  ENUM/SET values added at the end; more fractional seconds), keeps character set, collation and ZEROFILL, gains no
  key, AUTO_INCREMENT or generation, and has no AFTER/FIRST. Content tables follow the same rule; online-alter still
  covers only the non-content ones.
- **Extra rules:** `batch-where` (5.2.1: a `{batch_rows}` statement has `LIMIT {batch_rows}` and a `WHERE` that
  leaves the rows it converted), `contract-touched` (an expand entry touches nothing an earlier contract entry drops
  or renames), `phase-missing`, `sql-source` (a `.sql` naming a constant must resolve). The data-entry marker is a
  comment `rule-1: writes-both` or `rule-1: derived`. `--since <version>` lints only the release's new entries.
- **The `raid_leaders` fixture** is the real shape: a `SQL(...)` stringize macro, not a raw string; the lexer
  handles both, plus joined literals.
- **The live test** applies its expand column with raw SQL after linting it, rather than building a release with a
  new manifest entry.

### 5.5 Keyless tables

Six tables have no key at all and six more only a unique key (section 2). Row-based replication (12.2) applies an
`UPDATE` or `DELETE` on a keyless table by scanning it on the replica, once per row changed. An expand migration
(D5-9) gives the six keyless ones an `INVISIBLE` auto-increment primary key column, added at the end: invisible
columns don't show in `SELECT *` and old `INSERT`s without a column list still work. The tables with a unique
`NOT NULL` key are fine as they are (InnoDB uses that key). Which of the 12 still exist in the Hailstone Server schema is
checked against the test server when D5-9 is built; this count is from the PEQ dump. `raid_leaders` is also a
`REPLACE` target (5.3), so its new key column is written by nobody but `AUTO_INCREMENT`, which `REPLACE` handles.

---

## 6. Process supervision: what the deploy needs

Spire's launcher goes in this step (management.md:95-103). **Settled in step5-plan.md (with zone-hosts.md 7.2):
hs-node is the process parent in every container, and nothing adopts.** hs-control commands hs-node and is itself one
of hs-node's children. H adds host entries on hs-node (H5-6); there is no second supervisor. This section says where
hs-node runs and what the deploy needs from it.

### 6.1 Where the supervisor runs

| Container | Main process (after the init) | Its children |
|---|---|---|
| control (one machine now; today's single test-server container after D5-4b) | hs-node | hs-control, world (leader and standby, W 11.2), login, UCS, optional Spire UI; on the single container also the zone hosts |
| zonehost (each separate zone host container, including the harness's two) | hs-node | the zone hosts in that container |

hs-control can't start processes in another container without the Docker socket, which is root on the host, so each
container needs its own parent anyway. Making hs-node the parent in the control container too means hs-control (which
every deploy restarts, 7.3) is never anyone's parent, and one supervisor is built and tested once.

**hs-node's own upgrade** is a re-exec in place: it writes its process table to `state/node.json` and calls
`execve` on the new binary. `execve` keeps the pid, so the children stay its children and their exit statuses can
still be read with `waitpid`; the new binary reads `state/node.json` and carries on. This happens at commit, only
when T's `node_protocol` differs (7.3).

**Blast radius.**

| What dies | Effect | Why |
|---|---|---|
| hs-control | nothing in game; hs-node restarts it within its back-off (1 s first) | an ordinary hs-node child with no children of its own |
| hs-node | everything in its container stops; Docker restarts the container (`restart: unless-stopped`) | it is the container's main process; it is small, holds no game state and is changed rarely, and its upgrade is a re-exec that kills nothing |
| The container (docker stop, OOM, image change) | every process in it | unavoidable; so the leader and standby worlds share the control container on one machine (W 11.2) and are on two control machines with several |

Because nothing is adopted, every exit status is read with `waitpid`; the crash record and tick page (6.2) say which
zone and phase.

### 6.2 What the deploy and siblings need from the supervisor

| Need | From | Design |
|---|---|---|
| Start a process from a release | the deploy | `bin` is `releases/<sha>/bin/<name>`; the release is checked (3.5) before the first start |
| Port blocks | the deploy, H 4.9 | 6.4 |
| Restart policy | H 7.2 | back-off 1 s doubling to 60 s; process-level crash loop stop at `node.crash_limit` (3) abnormal exits within `node.crash_window_s` (300); exit codes 75 and 76 (fencing, world-ha.md 2.5) are restarted and not counted |
| **A crashed zone host restarts empty** | S 11 | A zone host is restarted with no zones. hs-control places its zones (takeover to their backups, S 9) using S's per-zone crash counts. So a zone that crashes every host it lands on trips S's per-zone ladder, not the process-level stop on each host in turn. The process-level stop counts only exits that S's breadcrumb attributes to no zone, and exits before the host reported `hello` |
| **Hung host watchdog** | S 9.1 ("a hung host is killed by hs-node before its zones are taken over") | Each zone host gets a pipe from its supervisor at start (fd passed by number in the args); the host's control thread writes one byte every second. No byte for `node.hang_kill_ms` (default 3,000) → `SIGABRT` (so the crash handler writes the record and a core), then `SIGKILL` 5 s later if it is still there (zone-state.md 9.1); logged as `hang`, reported before hs-control starts a takeover. Separate from H's in-process zone-thread watchdog (H 4.7), which catches one stuck zone in a live host |
| **Crash attribution** | S 11.1, H 4.7 | After an exit (`waitpid`) hs-node reads H's crash record `logs/crash/<host>-<pid>.rec` (one file; S's "breadcrumb" is this record) and, after a `SIGKILL` where no handler ran, zone-state.md 9.1's tick page. Both are attached to `proc.exit` |
| **Draining stop** | the deploy, machine maintenance | `SIGTERM` to a zone host = `host.shutdown` after hs-control has moved its zones away (or, without a backup host, a normal zone shutdown with saves). Docker's default stop timeout is 10 s, too short: `stop_grace_period` in the zonehost compose file is set from the drain time D5-4a measures (expected: 20 zones, 2 moves at a time, about 2 s each, so about 20 s; set to 120 s) |
| Cores | ops | `ulimit -c unlimited` is already set (`docker-compose.yml:67-68`). Cores go to `cores/<sha>/<name>.<pid>`, reported with the release so the GUI links a crash to its `debug/` |
| Memory | the deploy (7.4) | Every 10 s: PSS and private memory per process from `/proc/<pid>/smaps_rollup` |

### 6.3 The node interface

Every hs-node talks to hs-control over the node link: servertalk with the shared key to hs-control's listener on
`control.host_port` (3011, shared with the zone hosts' `ZoneHost` links, H 6.1), identity `HsNode`, `THSC` JSON
envelope, address list `node.control` in `hailstorm.json`. In the control container hs-node is hs-control's parent
and still uses the same link once hs-control is up; until then it runs its table from `hailstorm.json` alone.

| `op` | Direction | Fields | What happens |
|---|---|---|---|
| `node.hello` | node → control | `node` id, `machine`, `node_protocol`, `releases` present, `processes` (the table), `port_pool` | hs-control merges it into the cluster view; processes it doesn't expect are reported, not killed |
| `proc.start` | control → node | `name`, `release`, `args`, `restart`, `ports` | Start it; reply with the pid or the error |
| `proc.stop` | control → node | `name`, `signal`, `timeout_s` | `SIGTERM`, then `SIGKILL` after the timeout |
| `proc.exit` | node → control | `name`, `pid`, `status`, `signal`, `reason` (`exit`, `crash`, `hang`, `fenced` for 75/76), `breadcrumb` (the crash record line), `tick_page`, `core` | Recorded (`hs_process_events`, H 6.4); restart per policy |
| `release.fetch` | control → node | `sha` | Fetch, check, rename (3.5) |
| `metrics` | node → control | memory, CPU, per process | Dashboard |

Run-time settings of a zone host go over the host's own link to hs-control (H 6.1), not through the supervisor.

### 6.4 Ports

hs-node leases each zone host a port range and the host picks a port per zone (H 4.9); a host is capped at
`max_zones` 20 (H 5). hs-node hands out those ranges as **blocks** of `node.block` ports (default 25: the block's
first port is the host's resume endpoint, UDP, and its zone-state link, TCP (step5-plan.md section 1); the other 24
are zone ports, 20 zones plus room for zones booting while others stop) from the machine's pool, and keeps
`node.spare_blocks` (default 1) per machine free for new hosts only: a deploy's T host or a host started to take
over a crashed one. So a full machine can still start one more host.

A hot patch replaces hosts **pairwise** (7.2): a T host starts on the spare block, takes the zones of exactly one R
host, and that R host stops once empty; its block becomes the spare. This keeps each host under its cap and never
needs more than one extra block per machine. On the harness each zonehost stack has 50 ports (11.1): one block for
its host, one spare.

### 6.5 What replaces each Spire launcher setting

H 7.1 lists them; the deploy adds nothing. In short: `runLoginserver`/`runUcs` become supervised processes;
`runSharedMemory` is gone (step4-plan.md answer 22); `minZoneProcesses` is gone (no idle reserve); `staticZones`
becomes placement (H 6); restart schedules are replaced by hot patching; log retention moves to the supervisor.
Spire's open side channels (world telnet, the zone WebSocket API without a password, management.md:1897-1900) are
not published in the cluster layout.

### 6.6 As built (D5-4a)

Code: `hs-node/` (`node_core` the pure rules, `supervisor` the processes, `node_link` the link, `main.cpp`),
`common/hs_node_protocol.h` (identity, ops, reasons, exit codes 75/76), `common/hs_node_watchdog.{h,cpp}` (the child's
side of the watchdog), `common/hs_tick_page.{h,cpp}` (the tick page, format 1: layout, writer for H5-4c, reader),
`hs-control/node_links.{h,cpp}` (`ControlListener` on `control.host_port`, `NodeLinks` for `HsNode`),
`hs-control/api/processes.cpp`, `hsctl proc ls|start|stop|restart`; tests `tests/hs_node_test.h` (which also runs the
real binary's `selftest-reexec` and `selftest-watchdog`); live test `utils/node/live-d5-4a.sh` (a scratch stack:
its own MariaDB with a copy of the test DB, and a container whose main process is hs-node running world, a zone and
hs-control). Differences from 6.1-6.4, and choices the design left open:

- **The table** is `node.processes` in `hailstorm.json`: entries `{name, bin, release, args, restart
  ("always"|"on-failure"|"never"), after, ready_tcp, ports ("block"|"spare"), watchdog, kind, env, cwd,
  stop_timeout_s, autostart}`. `after` is H 7.2's dependency: an entry starts once each named entry runs and, when
  that entry has `ready_tcp`, its address accepts. `args` take `{name} {node} {server} {state} {ports} {port_low}
  {port_high} {watchdog_fd}`; children get `HS_NODE_NAME`, `HS_NODE_ID`, `HS_NODE_STATE`, `HS_NODE_PORTS`. A
  `release` entry runs `releases/<release>/bin/<bin>` after `VerifyRelease` against `deploy.release_key` (else
  `release.pub`; `HS_RELEASE_PUB=none` skips, as `hs-release`). `proc.start` with `bin` adds or replaces a stopped
  entry that `proc.start` added before (marked `dynamic`, kept in `state/node.json`, not in `hailstorm.json`); an entry
  of `hailstorm.json` is never replaced. Over the link an entry is a release's binary only (`ParseLinkSpec`: `release`
  set, `bin` a bare name, so it always goes through `VerifyRelease`) and never carries `env`, `cwd` or `autostart`,
  which only `hailstorm.json` sets: the API cannot run an arbitrary command. hs-control also needs the owner role for
  such a start and writes the whole entry into its audit row. Extra keys: `node.machine` (default
  the id; the id defaults to the host name) and `control.host_listen` (default `127.0.0.1`, the listen rule of
  `control.listen`); `control.host_port` 0 turns the listener off.
- **Restarts:** the back-off (1 s doubling to 60 s) starts again after a run of 60 s or a start by hand; exits 75/76
  restart after 1 s and leave the window and back-off alone; a start that fails (no binary, exec error, no port block,
  a release that does not verify) counts as an abnormal exit, so a missing binary also stops at the limit. A
  `zonehost` exit that the crash record (zone named, reason not `watchdog:db`) or the tick page (stuck slot not in
  `db`) attributes to a zone restarts after 1 s and is not counted, but only after the host's hello reached
  hs-control: H5-6 sends the node `proc.ready {name, pid}` for that (`Supervisor::MarkHostReady`, refused unless the
  entry is a running zonehost of that pid). `proc.exit` adds the reason
  `stop` (asked to stop) and the fields `counted`, `in_window`, `crash_loop`, `by_zone`, `restart_in_ms`, `state`,
  `ran_ms`, `signal_name`, `release`, `at`; `tick_page` is a summary (slots and the stuck one), not the bytes.
- **Watchdog:** a socket pair, not a pipe (the child writes with `MSG_NOSIGNAL`, so a gone hs-node never raises
  `SIGPIPE`), on fd 3 named by `HS_NODE_WATCHDOG_FD`. Every server process started with `"watchdog": true` feeds it
  (`hs::node::StartWatchdogFeed` in `PathManager::Init`) **from a thread of its own**, one byte a second while the main
  loop has turned (a 1 s libuv timer notes it) within `HS_NODE_WATCHDOG_STALL_S` (default 120 s, 1 to 3600; set it in
  the entry's `env`). Not from the loop itself: a plain zone does seconds of synchronous work there (`Zone::Bootup`
  loads maps, navmesh, spawns and quests in a worldserver packet handler; `#reload`, `#repop`, slow queries), which
  must not count as a hang. So a plain zone is aborted when its loop has been stuck for the stall limit plus
  `hang_kill_ms`, or at once (`hang_kill_ms`) when the whole process is stopped or wedged. H5-4c's zone hosts call
  `NoteWatchdogProgress` from their control thread, which zone work never blocks, and keep the short limit of 6.2. It
  arms on the first byte. At
  `hang_kill_ms` without one: `SIGABRT` then `SIGCONT` (a stopped process takes the abort and its crash handler runs),
  and `SIGKILL` to the process group 5 s later.
- **The tick page (format 1)** is defined here, since H5-4c only writes it: `state/tick/<host>-<pid>.page`, a 64-byte
  header (magic `HSTP` 0x50545348, format, slot size, slot count, pid, host) and 64-byte slots (used, phase, tick
  start, tick end, zone id, instance, short name), `CLOCK_MONOTONIC` milliseconds, relaxed atomic stores. hs-node reads
  it after a `SIGKILL` and deletes the page of every exited pid. The crash record is the newest `*-<pid>.rec` in
  `logs/crash/` written after the process started.
- **Logs and cores:** each child's stdout and stderr go to `logs/node/<name>.log`, rotated at 64 MiB: renamed at a
  start, and while the child runs (it holds the file open with `O_APPEND`) copied to `<name>.log.<stamp>` and truncated
  in place, checked every 10 s (logrotate's copytruncate: lines written between the copy and the truncation are lost). Every hour
  hs-node deletes `*.log`, `*.log.*` and `*.rec` under `logs/` older than `node.log_days`. A core the kernel writes into
  the working folder (`core`, `core.<pid>`) moves to `cores/<release or local>/<name>.<pid>`; with a piped
  `core_pattern` nothing is found and `core` is null.
- **Re-exec:** `hs-node reexec [BIN]` (or `SIGUSR2`, with the binary in `state/node.reexec`) checks that BIN answers
  `--node-protocol`, writes `state/node.json` (written at every change anyway, and read by `hs-release-prune`), keeps
  the watchdog fds open across the exec and execs `BIN --resume`; the new image adopts every pid that `waitpid` still
  knows and reads the exits of those that ended meanwhile. There is no link op for it: D5-6c's commit adds one when
  it needs it. `release.fetch` only verifies a release already on the machine (fetching is D5-15's).
- **hs-control:** `NodeLinks` keeps each node's hello, applies `proc.exit` and `metrics` (every 10 s, the whole table
  with PSS, private memory and CPU), keeps the newest 50 exits per node in memory (and, since H5-6, writes every
  `proc.exit` and `proc.started` to `hs_process_events`), logs a crash-loop stop as an error, and publishes the WebSocket topic `processes`
  (`cluster.read`). A node with another `node_protocol` is listed and never commanded. `POST processes/{name}/...`
  picks the node from the body's `node`, else the one holding the name; `restart` is `proc.stop` then `proc.start`;
  each is audited (`proc.start`, `proc.stop`, `proc.restart`, target `<node>/<name>`). The GUI knows the routes
  (`api-types.ts`); a Processes page is not built.
- **Restart and hs-control itself:** `restart` is the link op `proc.restart` (`{name, signal?, timeout_s?,
  delay_ms?}`): hs-node stops the entry and starts it again by itself, so it does not depend on the asker outliving the
  stop. hs-control knows its own entry (`HS_NODE_ID`, `HS_NODE_NAME`, which hs-node gives every child): a restart of
  itself is sent with `delay_ms` 1000, audited and answered 202 at once; a stop of itself is refused (409 `self`)
  unless the body has `"force": true` (audited before it is sent). The way back without hs-control is hs-node's local
  CLI, `hs-node start|stop|restart NAME`: it leaves `state/cmd/<id>.json`, sends `SIGUSR1`, and prints the answer
  hs-node writes to `state/cmd/<id>.result`.
- **Replies and reconnects:** a reply (a stop answers when the process has gone) goes out only on the connection its
  request came on; after a reconnect it is dropped, since the new link numbers its requests from 1 again.
- **Port blocks:** a start that fails (no binary, exec error, a missing `cwd`, no log file) and leaves the entry
  `failed` or `stopped` gives its block back; only an entry in back-off keeps it.
- **H5-6 additions:** the `proc.started` event (every start, `restart` true for the policy's restarts; kept while
  the link is down, like `proc.exit`), `proc.ready`, and `proc.stop` with signal `NONE` (no signal now: the asker
  ends the process another way, a zone host's `host.shutdown`; SIGKILL at the timeout as always; a later stop with a
  signal sends it, and so does hs-node's own shutdown). `proc.stop` also takes `pid` (refused unless that run is the
  running one) and `ack` (answered once the entry is stopping, not at the exit). hs-control's stop and restart of a
  zone host whose link is up use both, and send `host.shutdown` only after the ack (zone-hosts.md H5-6).
- **Left for later slices:** D5-2a's `ServerOP_HsPeerHello` (built in the same wave) must be sent and checked on this
  listener and by hs-node's link when both merge; the drain timing and `stop_grace_period` need H5-6's hosts; the
  test server's cutover is D5-4b.

### 6.7 As built (D5-4b)

Code: `utils/node/cutover/hs-cutover` (python3, stdlib only) with its settings `utils/node/cutover/cutover.json`; the
operator's steps are `docs/server/runbook-cutover.md`. Tests: `tests/hs_cutover_test.h` (`HsCutoverTest`: the
settings read back by hs-node's `ParseNodeConfig` and `PortPool`, world's `world_leader::ParseConfig`, hs-control's
`ParseControlConfig` and cold-start plan, the zone host's `ParseSettings` and `ParseOptions`; and the shell tests
`utils/node/cutover/tests/run_tests.sh` on a copy of the test server's files: the dry run, apply, the way back byte for
byte, a change made while cut over, no saved copy, the refusals, hst-setup's block writing the same hailstorm.json,
no secret in any output). Live test: `utils/node/live-d5-4b.sh` with `utils/node/d5_4b_zone.quest`.

- **One script, both ways.** `hs-cutover status|check|diff [--back]|apply|back [--restart]`. `diff` is the dry run
  (unified diffs; JSON keys that look like secrets shown `<redacted>`). `apply` saves today's four files in
  `test-server/cutover/before/` (0700; a manifest with their hashes, modes and the JSON values it replaced) and writes
  the new ones; `back` writes the saved files back byte for byte, and refuses when a file changed after the cutover
  beyond the cutover's own changes (`--from-current` undoes only the cutover's changes, `--discard` restores anyway).
  `--restart` stops the server container before writing (Spire rewrites eqemu_config.json) and `up -d` after, which
  recreates it with the new command; without `--restart` both refuse while the container runs.
- **The four files** (runbook-cutover.md has the table): the compose `command:` becomes `cd /server && exec
  /server/bin/hs-node`, with `stop_grace_period: 150s` (6.2; above the zone hosts' `stop_timeout_s` of 120 s, so a
  host still saving at 120 s is SIGKILLed and logged by hs-node before docker kills the container); eqemu_config.json gets `spire.launcher_start` false,
  `minZoneProcesses` 0 and `isRunning` false; hailstorm.json gets `node`, `zone_host` (hosts 1 and 2, `boot_order`
  `hosts_first`, `defaults.control`), `control.host_port`/`host_listen` and `world.leader.fence` true; hst-setup writes
  the same (its node block from the same cutover.json, only when hailstorm.json has none) and keeps a `bin` link
  that has `hs-node` and `zonehost` (else `HS_BIN`, else `/src/build/bin`, and fails when that has neither), so a
  rebuilt container comes up the same way.
- **hs-node's table:** `login`, `world` (ready on 127.0.0.1:9001), `ucs` and the two hosts after world,
  `hs-control`, `spire` (UI only, owner answer 4.6). All `restart: always`, from `bin/` (runtime/bin, the step5
  build), not from `releases/` (H5-8 and D5-6b start release hosts). Node id and machine `hst`. Spire's `http:serve`
  forks a child that holds :3000, so hs-node now SIGKILLs what an entry leaves in its process group when the entry
  ends (6.1's own process group per entry; supervisor.cpp HandleExit), and a restart finds the port free.
- **Ports.** `node.ports` 7000-7099 (4 blocks: two hosts, one free, one spare, 1.9). World's legacy pool
  (`server.zones.ports`), which only a `zone` started by hand now uses, moves from 7000-7049 to 7100-7109, off
  hs-node's blocks and not published: such a zone is for tools inside the container, not for players.
- **Deviations.** (1) hs-control is started through `/bin/sh -c 'exec bin/hs-control --listen <container
  address>'`: its listen address is the container's, known only at start, as in today's command (`exec` keeps the pid
  hs-node supervises). (2) The live crash-loop check kills `ucs` three times instead of adding a test entry that exits
  at once to the test server's table (same rule, no test-only entry left in a live config). (3) The drain timing is
  a 20-zone `hsctl proc stop` of a host (zones that ran nowhere before booted on it until it has 20, its
  `max_zones`: a 21st boot is refused with `full`) (host.shutdown, every zone saves); moves (S5-17) do not exist yet,
  so it measures the shutdown with saves, which is the fallback 6.2 names. Its result is recorded here by the
  integrator: **DRAIN: 20 zones in 0.8 s** (wave 13, 2026-12-16, the test server; two runs, both 0.8 s; zones with no
  players). Far under the zone hosts' 120 s `stop_timeout_s`, so it and the 150 s `stop_grace_period` stay; a timing
  with players and ground items in each zone is for D5-12's harness.

---

## 7. Hot patch

### 7.1 The commands

| Where | Command | Permission |
|---|---|---|
| In game | `#hotpatch status`, `#hotpatch <sha> [--zones-only]`, `#hotpatch pause|resume|rollback|commit` | The admin account linked to the game account (`game_account_id`, `hs-control admin:link`, management.md:360) must have `deploy.run` (`rollback` also `deploy.rollback`), the same check the in-game Server Management window uses (management.md:1024-1039). Extra gates: account status at least rule `Deploy:HotpatchMinStatus` (default 255) and rule `Deploy:HotpatchInGame` on (question 6) |
| hsctl | `hsctl release ls|show|verify|prune`, `hsctl deploy plan|start|status|pause|resume|rollback|commit|abort` | `deploy.run`, `deploy.rollback` (owner, admin) |
| GUI | Deploy page: pick a release, see the plan (4.7), start, live progress, pause, roll back, commit | the same |

`#hotpatch` goes zone → world → hs-control as `deploy.request` on the existing `HsControl` link
(`{"op": "ingame.request" ...}` routing as management.md describes, with the account and character); hs-control
finds the linked admin account, checks its role's permission, runs the job as that admin with source `ingame`, and
audits it. No link or no permission: refused with the reason. All three start the same job.

### 7.2 Phases

The deploy is a job in hs-control (the M5 job runner, `hs-control/jobs.{h,cpp}`). One at a time cluster-wide: a
unique key on `hs_deploys.active` (set while a deploy is not finished), not a GET_LOCK, for the same reason as 4.5.
Each phase is recorded in `hs_deploy_steps` before and after, so an hs-control restart resumes at the step it was
in (each step is written to be safe to run twice).

| # | Phase | What happens | Back out |
|---|---|---|---|
| 1 | plan | Read both `release.json`; the compatibility table (4.7); list zones, hosts, players per zone, free port blocks; pick the canary; the host pairs and their order; estimate time | nothing done |
| 2 | stage | Every supervisor that will run the release has it and its signature checks (3.5) | nothing to undo |
| 3 | expand | T's `world database:updates --phase expand` (with T's `EnsureDdl` statements, 5.4), started by R's hs-control from T's release folder; record the GTID before and after | nothing needed: expand is harmless to R |
| 4 | control | If T's `control_api` or `node_protocol` is new: hs-control itself is restarted on T (7.3), and the job resumes from the DB. After expand, because T's hs-control refuses to start on a database without T's expand entries (5.2.1) | restart on R |
| 5 | segments | Only if `content_build_hash` differs: insert the publish hold (4.5); `world content:build-segments` from T | delete the hold; once T's zones are gone, T's `world content:retire-layout own` (4.5.1) |
| 6 | canary | On the canary zone's machine: start one T host on the spare block; move the canary zone to it (S's planned move, **R-S1**); first data pass of T's data entries begins in the background (5.1); watch for `deploy.canary_minutes` (default 10) | move it back; stop the T host |
| 7 | roll | Pair by pair (`deploy.parallel_pairs`, default 1): a T host on the spare block takes all zones of one R host, `deploy.parallel_moves` at a time (default 2), quietest first; the R host stops once empty (unless `deploy.keep_r_hosts`) and its block becomes the spare. The canary's T host takes the rest of its R host first. Backups are re-pointed so a zone's primary and backup stay on different hosts | per pair: start an R host on the spare block, move the pair's zones back |
| 8 | world | Unless `--zones-only`: W's planned handover to a standby on T (8.2); then UCS and login restart on T (8.3, 8.4) | handover back to R |
| 9 | observe | All zones on T; wait `deploy.rollback_minutes` (default 30) | as in 7, for every pair |
| 10 | commit | Stop any R hosts still kept; delete the publish hold; `current -> T`; R becomes the rollback release; run T's data entries in full and mark them applied (5.1); run contract entries that are now allowed (5.2); prune (3.4); if phase 5 ran, R's `world content:retire-layout own` (4.5.1) | a new deploy to R (7.6) |

**R-S1:** area S provides "move zone Z from host X to host Y" as one operation with a result (done, failed and still
on X, failed and the zone was restarted), callable from hs-control, and a way to know when a zone may not move right
now (for example a raid encounter flagged "don't move"). The deploy engine never moves a zone itself. S's 7.5 ("a
hot patch is a planned move of every zone to a host on the new build, a few zones at a time") matches this.

### 7.2.1 As built (D5-6a)

Code: `hs-control/deploy_plan.{h,cpp}` (the plan, pure: the table of 4.7, the canary, the host pairs and their steps,
the estimate, `hailstorm.json`'s `deploy` block), `hs-control/deploys.{h,cpp}` (the release folders, the cluster
picture from the node tables and world's zone list, the records), `hs-control/api/deploys.cpp` (`GET releases`,
`GET releases/{sha}`, `POST releases/{sha}/verify`, `POST deploys`, `GET deploys`, `GET deploys/{id}`, WebSocket topic
`deploy/<id>` with `deploy.read`), `hsctl release ls|show|verify`, `hsctl deploy plan|start|ls|status`, custom migration
20 (`hs_releases`, `hs_deploys`, `hs_deploy_steps`, 13.3), world's `release.caps` and `caps.held` on the HsControl
link (`world/world_control_link.cpp`; the CLE keeps the session's caps), hs-node's `release.fetch` by a whole folder
name. Tests: `tests/deploy_plan_test.h`. Live test: `utils/release/live-d5-6a.sh`. Differences from 4.7 and 7.2, all
small:

- **Only the dry run.** `POST deploys` with `dry_run` plans (phase 1) and stages (phase 2) and records both as a
  deploy in state `planned`, never `active`, with a `plan` step (the whole plan as its detail) and a `stage` step per
  node; it is audited `deploy.plan`. Without `dry_run` it answers 501 until D5-6b. `hsctl deploy plan` is that dry run
  (exit 0 only when the plan could start and every node staged it); `hsctl deploy start` is the real start's path.
- **Rows beyond 4.7:** `release` (T is not R; a dev release needs `deploy.allow_dev`), `zones` (a zone outside any zone
  host, which is every zone until H5-6, can only move cold, 7.7: refused unless `cold_ok`) and `canary` (a named canary
  must be a zone of an R host). A row whose input is missing (world not connected for `caps.held`, the database not
  read) is `unknown` and stops a start like `refused`. Results: `pass`, `refused`, `one_way`, `held`, `sequenced`,
  `cold`, `drop_caps`, `control_first`, `unknown`; the verdict is `refused`, `one_way` (startable with `one_way`) or
  `ok`.
- **The DB row** reads release.json's `migrations` and `db` against `db_version` and the applied set: every upstream
  (and, with `Bots:Enabled`, bots) entry past the database must be listed as a reviewed `expand`; a custom entry not
  applied that is `offline` (or has no phase) refuses; every custom entry up to T's `custom_required_expand` whose
  phase is `expand` (or unset) must be applied or one of T's expand entries, the rule T's boot check (`CheckBoot`)
  enforces: data and contract entries below it are never required. release.json lists only the entries after its
  parent release, so an entry's phase comes from T's list, else R's, else hs-control's own build; a version none of
  them has is no entry. **The migration linter is not run by the plan**: `hs-release` runs it (`migration_lint.py
  --track all`) on the release's source, a worktree's for `--from-worktree` and `--dev`, and records the verdict in
  release.json's `migration_lint` (`passed`, `entries`, `findings`, `failing`; `passed` null when it could not run).
  A T that brings entries the database has not applied is refused without `passed: true` (a release made by an older
  hs-release has no verdict: make it again).
- **Hosts and machines.** A host is a node process of kind `zonehost` (H5-6), named R's by its `release`; its zones are
  world's zone servers whose port is in its block. The port pool is per **supervisor** (a node's hello), not per
  machine: a T host starts on the node of the R host it replaces. A host of a third release refuses (finish or roll
  back that deploy first); hosts already on T are left out (a resumed deploy).
- **Pairs and steps.** Per supervisor, the canary's host first, then the hosts with the fewest players; within a pair
  the canary first, then the quietest zones. Pairs run `deploy.parallel_pairs` at a time, but never more than the
  free blocks; fewer free blocks than that makes the row `sequenced` (each pair nets no block: its R host's comes back
  as the spare). With `deploy.keep_r_hosts` no R host's block comes back before commit, so a supervisor needs a free
  block for every T host it starts; fewer refuses. Free blocks are the node's pool now: hs-node sends it with every
  metrics event (10 s) and exit as well as its hello, and blocks the process table shows leased never count free. An R host with more than `zone_host.defaults.max_zones` zones gets several T hosts (`part` of
  `parts`) in a step of their own, which needs that many free blocks at once; too few refuses. No free block at all
  refuses. T hosts are named `<r_host>-<t7>[-<part>]`.
- **Stage** is `release.fetch` to every node hs-control may command (not only those that will run T: one machine now),
  which hs-node already answered by verifying a release on its machine (6.6); it now also takes a whole folder name,
  so a dev release can be named. No node connected: the stage step fails ("nothing staged"). `POST
  releases/{sha}/verify` is the same check alone, recorded in `hs_releases.verified_at` and `verify_detail`.
- **R** is the body's `from`, else `<server>/current`, else the release hs-control runs from; else 409. `GET releases`
  lists the folders here and on the nodes, marks `current`, `rollback` (`state/previous-release`) and `running` (a
  node process's release), and refreshes their `hs_releases` rows.
- **`release.caps`** is sent at each world hello: the intersection of `hailstone.caps` over the running releases (node
  processes' and the committed one). Nothing is sent while no release is known (the test server before D5-4b), and
  world then offers what its build offers. World applies the mask to new handshakes only. **`caps.held`** is a request
  (hs-control asks at plan time) rather than world pushing counts: world counts, per bit, the client list entries that
  are zoning or in a zone, each with the caps of its latest world connection. An entry world rebuilt from a zone's
  `ServerOP_ClientList` (world restarted or handed over since the login) has no known caps until the client's next
  world connection (its next zone change); `caps.held` counts those as `unknown`, and while any are, a T lacking a bit
  R offers makes `client_caps` `unknown` (or `drop_caps` with `drop_caps`, counting them as holding it). Carrying the
  caps in the zones' report would change a servertalk struct (a `SERVERTALK_VERSION` bump), left for a later slice.
- **Estimate:** zones moved and cold, canary, roll (`parallel_moves` x `parallel_pairs` at about 2 s each), world (10 s
  unless `zones_only`), observe, and the extra memory per supervisor while pairs are in flight (43 MB per T host plus
  170 MB per zone in flight); `keep_r_hosts` is shown, not costed.

### 7.2.2 Deploy through canary (D5-6b)

`hsctl deploy start` runs the target release's expand step, sets a content publish hold when requested or needed,
and moves the canary to a host on the spare port block. Custom migration 38 creates `hs_content_holds` in
the content database. The planner excludes stopped processes. A development release takes its host suffix from
the hash of the full release name so a build from R's commit gets a separate process. The deploy records the
selected host and steps for recovery when hs-control restarts.

Use `hsctl deploy status ID` to inspect the active step and hold. A clean canary pauses with `waiting` set to
`"roll"`. Resume at this point returns 501 until D5-6c. A canary failure starts rollback automatically.
`hsctl deploy rollback ID` moves remaining zones back to R, stops the canary host, retires the target content
layout when applicable, and releases the hold. Once the canary move succeeds, move-back requires a connected
host on R reporting the same zone and instance running. If the target crashes before its first backup, the
zone may be missing. After 60 seconds without confirmation, move-back pauses and keeps the publish hold.
Check the owner and recovery state, restore the zone on R, then retry `hsctl deploy rollback ID`.
The live crash test waits for placement to settle and for a fresh good backup before killing T.

The test server ran `utils/release/live-d5-6b.sh` on 2026-12-17 with two signed releases sharing one layout.
A forced crash rolled back automatically and wrote the audit row. The clean one-minute canary kept its process
and publish hold across an hs-control restart, paused before the roll, refused a competing roll and moved Qeynos
back on manual rollback. The [Step 5 follow-up](step5-closeout.md) tested a spell edit and a policy-only publish separately.
A rollback between releases with genuinely different layouts remains untested live.

### 7.3 Patching hs-control

hs-control holds no game state and has no children (6.1), so restarting it costs nothing in game
(management.md:104-106). hs-node starts `releases/$(cat state/control-release)/bin/hs-control`. To move hs-control
to T, the job writes T into `state/control-release` and hs-control exits 0; hs-node starts T's, which resumes the job
from `hs_deploys`/`hs_deploy_steps`. This happens in phase
4 when T's API or node protocol is new (after phase 3 has applied T's expand entries: T's hs-control makes the boot
check of 5.2 and exits 1 on a database behind it), or at commit otherwise. The GUI is served by hs-control from its own release
(`web/`), so the GUI and hs-control always match. hs-node moves to T by re-exec in place (6.1), at commit, only when
T's `node_protocol` differs.

### 7.4 What stops a deploy by itself

| Signal | Source | Action |
|---|---|---|
| A zone on T crashes (process or zone thread) | supervisor `proc.exit` with the breadcrumb, S's zone crash count | Pause; if in canary or roll, move the T zones back to R (automatic, owner question 7) |
| A move fails twice for the same zone | R-S1's result | Pause; leave that zone on R |
| Tick time p99 of a moved zone above `deploy.max_tick_ms` (default: its p99 on R before the move, plus 50 %) for 2 minutes | zone metrics | Pause and alert (no automatic rollback) |
| Error log rate of T processes above `deploy.max_errors_per_min` (default 30) | log thread | Pause and alert |
| A T host's memory above its limit | supervisor metrics | Pause |
| hs-control or a supervisor restarts | | Resume where it was (no automatic action); the publish hold, being a row, is still in place |

"Pause" means no new step starts; zones stay where they are; players see nothing.

### 7.5 Timing and cost

- A planned move is a hitch under a second (plan). With 2 moves at a time and about 2 s per move including the
  checks, a host of 20 zones moves in about 20 s; 30 zones in about 30 s after the canary window.
- Memory during a patch, per machine: one extra host per pair in flight (`parallel_pairs` = 1): the T host's empty
  baseline (43 MB measured for an idle process, H 4.10) plus the zones in flight (plan: loaded zone ~170 MB today).
  The R host's memory is given back when it stops at the end of its pair. With `keep_r_hosts` it is kept until
  commit, which costs every R host's memory through observe; the plan shows the estimate.
- CPU: moves are spread out (`parallel_moves`); a move's state save runs on the job pool (plan, "Threading model").

### 7.6 Rollback

| When | How | Players see |
|---|---|---|
| Before commit | The same phases backwards: world handover to R if it moved; per pair, an R host on the spare block and the zones moved back; T hosts stopped. Expand migrations stay (R ignores them); T's data entries are marked `stale` (5.1 rule 4); T's segments stay; the publish hold is deleted | A hitch per zone; fields of minor-bumped state sections reset (4.4) |
| After commit | A new deploy from T to R. Possible when the check (4.7) passes in that direction, including the client caps row (4.1 rule 5) and the zone state forward row for T → R | A hitch per zone |
| A one-way patch (a non-droppable section's major bumped, 4.4) | The plan says "one-way" in red and needs `--one-way`. Rollback can't move zones back: they start **fresh from the DB** on R (spawns and runtime tables, as a cold boot); T's snapshots are kept in quarantine for debugging. Lost: NPC state (positions, health, hate), encounters and events in progress, quest and add-on timers, ground spawns' timers. Never items or money (saved per action) | A loading screen per zone and the losses above; the plan's red warning lists them before `--one-way` is accepted |

### 7.7 Zones that can't move

If a zone can't be moved seamlessly (R-S1 says so, or a move failed twice), the fallback is a **cold move**: the zone
is shut down on R the normal way (players saved and zoned out to the same zone) and booted on T. Players see a
loading screen. The deploy shows these zones and asks before doing it (`--cold-ok` to allow it in advance). S 7.6
describes the same path as the first working hot patch before the client changes exist.

---

## 8. World, login and chat restarts

### 8.1 What happens today when world goes away

From the code: zones keep running, tell their players "World server connection lost", reconnect, and on reconnect
resend their zone and who list (`zone/main.cpp:572-585`, `zone/worldserver.cpp:179-241`). Anything that goes through
world fails meanwhile (36 `worldserver.Connected()` checks in zone/, for example `client_process.cpp:1954`, tells and
zoning). What world loses beyond that is W's slice W5-0 (the plan's open item "Test what world already rebuilds from
reconnecting zones").

### 8.2 World handover: what the deploy needs from W

W designs the world leader lock, the epoch, the hung-leader rule, warm takeover and the planned handover (W 3, 4).
The deploy only calls it. Its requirements:

- **R-W1. A handover with a result.** W's `world.handover` (hs-control → world, W 3.5) gets a reply: `done` (the
  lock was released and the process is exiting), or `refused` with a reason (for example: no standby is ready). The
  deploy then waits for the standby to report leader (its `hs_holders` row, `role = 1`) and reports the time.
- **R-W2. A ready standby.** The deploy starts the standby on T through the supervisor, then waits until the
  standby's `hs_holders` row (`role = 2`) shows it connected and configured (a `ready` flag or heartbeat after
  config load) before it sends the handover.
- **R-W3. A standby is invisible to the content registry**, and a warm takeover withdraws nothing (4.5 point 5).
- **R-W4. Zoning waits instead of failing** during the gap: zone hosts hold zone-change requests for up to 10 s while
  their world link is down after a planned handover, instead of failing them. If W covers this in its rebuild
  (W 4.3), this requirement is met there.

Target: under 5 s from the handover to the standby leading; D5-5 measures it with the deploy running it.

### 8.3 Login

Login holds no game state; worlds reconnect to it by themselves (servertalk client reconnect). On one machine there
is one login process: a restart drops players on the login screen and server list for a few seconds; the client
shows its connection error and the player logs in again. With several machines, login runs on both control machines
behind the floating IP (W 11.1), so a restart is: stop login on the standby machine, restart it on T, move the IP,
restart the other. W's login address list (W 9, W's owner question 2) covers clients during a login outage; the
deploy needs nothing more.

### 8.4 Chat (UCS)

UCS restarts in place. The client reconnects by itself with a growing delay (`chat_server.cpp:295-300`); world and
zones reconnect their servertalk links. The client joins its auto-join channels again; a channel joined by hand is
lost with UCS's restart (world-ha.md 15, traced from the code in W5-9; the live run confirms it). A world handover
does not touch chat (world-ha.md 10; the same).

---

### 8.5 As built (D5-5)

Code: `hs-control/world_restart.{h,cpp}` (the steps, pure: an `Env` gives the clock and timers, the `hs_holders` world
rows, the node tables and requests, the world link; the unit tests fake it), `hs-control/api/world_handover.cpp`
(`POST world/handover`, `cluster.manage`; with `release` also `deploy.run`; one at a time, 409 `busy`; audited
`world.handover` with the timings), `hsctl world handover`, `common/hs_world_handover.{h,cpp}` (R-W3's mark),
`world/main.cpp` and `world/world_cluster.cpp` (the mark), `common/hs_world_leader.{h,cpp}` (the holder id of a second
world entry), the test server's `world-b` entry (`utils/node/cutover/cutover.json`). Tests: `tests/world_restart_steps_test.h`
(`WorldRestartStepsTest`: order, every wait's timeout, the standby start, a named standby, the release path, the build
check, a forced handover, world's refusal, an unanswered reply, the 5 s target, the UCS and login restarts, options,
holder ids, the withdraw decision), `WorldLeaderTest::HolderIdTest`, `HsCutoverTest` and the cutover shell tests (8
processes). Live test: `utils/node/live-d5-5.sh` (`setup`, `standby`, `handover`, `start`, `refuse`, `named`, `force`,
`ucs`, `crash`, `probe`, `release`).

- **The steps** (`world_restart::Run`): read the world rows (alive: heartbeat within 5 s, world's own rule); R-W2: with
  `standby` named, that entry is the target: started if it does not run, its row waited for (`standby_wait_s`, 60),
  then every other live standby stopped so that only it can take the lock (as with `release`, below); without it, any
  ready standby, else one started through hs-node (a world entry of the node table that is not running, or one started
  under 30 s ago waited for). Without `release`, a standby whose `build` differs from the leader's is refused (409,
  stage `standby`, before anything is sent) unless `any_build` is set, so a plain handover never moves the lead to
  another build (after a release's handover the old entry restarts on R as a standby: handing back to it needs
  `any_build`, or a `release`); a new leader of another build without either adds a warning. `force` sends the handover
  with no standby. R-W1: send
  `world.handover` and take world's `done` or `refused` (an unanswered reply is a warning: the rows decide); wait for
  another world's row to lead (`leader_wait_s`, 30; `leader_ms` is from the send, polled every 200 ms). "Another" is
  another holder id, or the old holder id in a new process (another holder `epoch` or pid): after `force`, hs-node
  restarts the old entry, which leads again under its own id. With a target (`release` or `standby`), any other world
  leading fails the run at `leader`. Then wait for
  hs-control's world link to drop and come back (`serving_wait_s`, 60; a timeout is a warning, the handover is done);
  then, when asked, `proc.restart` of the `ucs` and `loginserver` entries (8.3, 8.4: restart in place). The answer has
  `result` (`done`, `refused`, `failed`), `stage`, the old and new leader, `new_build`, `standby_ready_ms`,
  `handover_reply_ms`, `leader_ms`, `serving_ms`, `within_target` (under 5 s), `hosts`, `restarted`, `errors`, `steps`.
  HTTP 200 / 409 / 502.
- **The deploy's world phase** (7.2 phase 8) is the same run with `release` set to T: hs-control starts
  `world-<sha7>` (`ReleaseStandbySpec`: T's `world`, restart `always`, 30 s to stop) over the node link, waits for its
  row (matched by the node's machine and the process pid), **stops every other live standby first** (an R standby
  could otherwise take the released lock), hands over, and fails at `leader` if anyone else leads. D5-6c calls it; until
  then `POST world/handover` with `release` runs it by hand. The old leader's entry restarts on R as a standby (exit 0,
  `restart: always`), which is the handover back for a rollback. For a deployment, `proc.restart` selects the signed
  target release for the configured UCS and login binaries. The node keeps each entry's arguments and policy.
  Control checks the release in both replies. Standalone handovers restart those services in place.
- **A standby on the test server.** Both worlds read the same `hailstorm.json` (world-ha.md 11.2). hs-node names every
  child in `HS_NODE_NAME`, and a world run under an entry other than `world` now adds `-<entry>` to its holder id
  (`ResolveHolderId`; `HS_WORLD_HOLDER_ID` still wins), so `world-b` is `world-<host>-world-b` and a deploy's standby,
  which the node link cannot give an environment, is `world-<host>-world-<sha7>` (a suffix over 32 characters, as a long
  dev release's name gives, keeps its first 23 and adds `-` and 8 hex of an FNV-1a hash of the whole name). `cutover.json` (and so `hst-setup`)
  adds the entry `world-b`, `bin/world`, ready on 127.0.0.1:9001 like `world`: with one address for both, "ready"
  means "a world serves", whichever leads, so `ucs` and the hosts (after `world`) wait for a leader, not for that
  entry's process. The live server gets it from `live-d5-5.sh setup` (hs-node reads its table at start). The cold start
  (W5-4b) restarts both world entries; either may lead after it.
- **R-W3** (4.5 point 5). (a) was W5-1b's: a standby touches no registry file until it leads. (b): the leader that hands
  over writes the `hs_counters` row `world_handover` as its last write as leader (in `SaveState`, before
  `RELEASE_LOCK`); the next leader takes it at boot (younger than 60 s, `hs::world_handover::TakeSql`). The boot then
  decides (`hs::world_handover::DecideWithdraw`, logged as "Content registry: <reason>; the current version stays" or
  "...; this boot withdraws the last boot's version"): `--cold-start`, or a cold-start request from hs-control still
  pending (`hs_counters` `cold_start` younger than 10 minutes, read without taking it: `WorldWarm::DecideAtBoot` takes it
  later), always withdraws; a taken mark keeps the version ("this world takes over from a planned handover"); a warm
  takeover keeps it too ("a warm takeover: N zone hosts are live": `cluster.warm_boot` is true and a zone host holder
  heartbeated within `holder_dead_s`, 15 s, as after a leader's crash or fence while the hosts run); every other boot
  (a first start, `cluster.warm_boot` false, no live zone host, a failed count) withdraws as before. `POST
  cluster/cold-start` clears a mark not yet taken when it writes its request. So the withdraw moved after
  `LoadDatabaseConnections` (nothing between the lock and there touches the registry). A warm takeover here uses a
  shorter window (15 s) than `WorldWarm`'s empty-cluster rule (5 minutes): the version stays only while hosts still run.
- **R-W4** is W5-3's hold (zones hold world-bound messages for up to 10 s until the next accepted `world.hello`);
  nothing more is needed.
- **Not done here:** the live run (the integrator's, `live-d5-5.sh all`); chaos case 10 (D5-12). `live-d5-4b.sh`'s
  `kill world` and `fenced` cases assume the entry `world` leads: with `world-b` present, run them while `world` leads (a
  handover back) or read the leader from `hs_holders`.

## 9. Reloads in place

### 9.1 What exists, and what step 5 adds

| Change | Mechanism (built) | Step 5 adds |
|---|---|---|
| Quests | `#reloadquests`, hs-control `quests.reload` (quests.md, management.md) | fan-out to every zone host (9.2) |
| Add-ons | `#addon reload`, all or nothing with `hs.state` handed over (addons.md:77-84) | the same, per zone thread |
| Lua formulas | event bus overrides, reloaded with their add-on (event-bus.md) | nothing |
| Rules | `ServerReload::Rules` (`common/server_reload_types.h:52`) | fan-out |
| Other `#reload` types (31 in `ServerReload::Type`) | `ServerOP_ServerReloadRequest` | fan-out |
| Content (fed and server-only domains) | publish → `ServerOP_HsContentInvalidate`, registry swap at a tick (management.md, content-registry.md) | per-build segments (4.5) |
| Client files | content feed (content-feed.md); later "Patching at login" | nothing |

### 9.2 Reload generations

A reload sent while a zone is moving could reach the old host after the zone left and the new host before the zone
arrived, and be lost. So:

1. World numbers every reload it fans out: `generation` (a counter, persisted in the runtime DB so a new world leader
   continues it).
2. Each zone remembers the last generation it applied, and its saved state carries it (**R-S3**).
3. A zone that lands on a host applies every reload newer than its generation (world keeps the last
   `reload.history` reloads, default 256, in memory and in the runtime DB) before its first tick there.
4. A zone host reconnecting to world gets the reloads it missed the same way.

### 9.3 As built (D5-8)

Built on `phase2/s5-d5-8`. Code: `common/hs_reload_generation.{h,cpp}` (pure: the wire form, the table's statements,
world's counter, the zone's `Tracker` and its catch-up plan), `zone/reload_generations.{h,cpp}` (the zone's hooks),
`world/zonelist.cpp` (`ZSList::NumberReload`, `ZSList::SendServerReload`), `world/world_control_link.cpp`
(`content.published`). Unit tests: `tests/reload_generation_test.h`, a `db_roles_test` case.

- **World.** Every reload world fans out is numbered: `SendServerReload` for all zones; `SendServerReload` for one
  zone server (`#reload quest` without `global`, hs-control's `quests reload` with named zones), whose row names that
  server's zone and instance (a zone server with no zone loaded gets it unnumbered: nothing there to go stale); and a
  content publish's invalidation (`ServerOP_HsContentInvalidate`, kind 1000), whose row keeps the packet's bytes and
  the zones it repops. The next generation is one above the higher of this world's last one and the table's
  `MAX(generation)`, so a new world leader goes on from the table; the row is inserted first (a duplicate key, another
  world, takes the next one), then the rows more than `reload.history` below it are deleted. A zone server whose link
  negotiated servertalk 3 or later gets `ServerOP_HsReloadGeneration`: u8 format, u64 generation, u32 length, then
  format 1 the stock `ServerReload::Request` or format 2 the `ServerOP_HsContentInvalidate` packet (with the repop flag
  for the zones it repops); an older one gets the stock message. When the table cannot be read or written the reload
  goes out unnumbered with a warning (as before D5-8). Numbered reload packets remain available from servertalk 3;
  Receipt tracking (Rules and Logs) requires servertalk 4. A v4 World advertises `logs_reload_receipts` in `world.hello`, so a
  v4 zone connected to an older World stays silent and an older zone connected to a v4 World is recorded as
  untracked/unknown instead of remaining pending. `SERVERTALK_VERSION` is 4.
- **Table.** `hs_reload_generations` (runtime, `kRuntime`, custom migration 37, expand): `generation` PK, `kind`
  (`ServerReload::Type`, 1000 for a content invalidation), `kind_name`, `opt_param`, `sent_at` (`NOW(3)`), `sent_by`
  (the GM's name, `world` or `hs-control`), `zone` and `instance_id` (a reload for one zone server; empty for every
  zone), `repop_zones` and `payload` (a content invalidation's repop list and bytes).
- An idle host has no zone link to receive a global Logs reload. At zone boot,
  the host checks the newest retained global Logs generation against the one
  it loaded. A missed generation refreshes the host's log categories and
  player event settings before the zone records its starting generation.
  A zone-specific reload does not trigger this check on another host.
  For unnumbered or pruned requests, reload again once a zone is running.
- **Zone.** Each zone thread keeps a tracker: the generation its data was read at (`OnBoot`, the table's `MAX` read
  before the zone loads anything), the floor its entities have applied, the generations above the floor they also
  hold (done), the numbered reloads queued. A numbered reload at or below the floor, or already queued or done, is
  dropped (the move's forward and world's own copy); a new one is queued as a stock reload (`QueueReload`) or a content
  invalidation (`QueueInvalidate`). `ProcessReload` marks every queued one of its type done (a repop and a timer reset
  also cover a queued quests reload; the static data rebuild covers its four types and the data it re-reads), and
  `RunInvalidate` every queued invalidation. The floor only rises over generations that ran, so a state taken while a
  reload waits in the stagger carries the generation below it. A dropped reload makes the zone read the table's `MAX`:
  below what the zone holds means the table went back (a runtime schema restored, the table emptied), and the zone
  starts over at the generation before it instead of dropping every reload until world's counter passes it (the
  catch-up does the same check). A zone that could not read its generation at boot keeps what it accepted meanwhile
  queued when its first catch-up learns the newest.
- **The state.** Section zone 1.1: tag 34 `zone.reload_generation` (the floor) and tag 35 `zone.reload_done` (packed
  varints, the done generations above it: the queue runs by type, so a higher generation can run before a lower one).
  Absent from an older build's state and from a zone that could not read its generation: a load then keeps the
  zone's own.
- **Catch-up.** Due after any state load (a move's target, a load in place), at every `world.hello` (a new world
  link) and when a live generation skips one (another zone's named reload does that too). It runs from
  `WorldServer::Process` once the zone is loaded, not frozen and not a move's shadow, so a target catches up after its
  commit, before its first running ticks: it reads the rows above the lower of its floor and its data generation
  (pages of 1024), passes over the rows named for another zone or instance, and queues one reload per type (the newest
  row's `opt_param`) and each content invalidation. What the state holds (at or below its floor, or in its done list)
  keeps only its data part, and only when it is above the target's data generation: a repop or a timer reset becomes a
  quests reload, the static data rebuild becomes the zone points, NPC emotes, alternate currencies, veteran rewards
  and content flags it also re-reads, a trap rebuild nothing; a content invalidation loses its repop, its timer reset
  becomes a quests reload and its static types become their data the same way. What the state does not hold runs
  whole (a content invalidation repops the zone when its row's list names it). Log settings queue the shared host
  reload handler, so the catch-up's floor does not pass a Logs generation before its delayed live packet; opcodes
  remain excluded because a multi-zone host refuses them per zone. Generations with no row (pruned) are logged and
  skipped. A failed read tries again after 5 s.
- **Logs.** World: `Sending reload to all zones for type [Quest] as reload generation [N]`, `Sending reload to zone
  server [id] ([zone] instance [i]) for type [..] as reload generation [N]`. Zone: `ReloadGen: boot at reload
  generation [N]`, `ReloadGen: reload [..] generation [N] queued (..)` or `.. already in this zone ..: dropped`,
  `ReloadGen: a state at reload generation [N] loaded: catch-up due`, `ReloadGen: catch-up in [zone] to generation
  [N]: [r] row(s), [s] skipped, [o] for other zones, queued: Quest (N) ..`, `ReloadGen: .. went back to [N] ..: the
  zone starts over ..`.
- **Deviations.** (1) The zones read the history from the runtime table, not from world's memory: world keeps only
  its counter, and no zone→world request is needed (one op, world→zones, as 13.1 says). (2) The catch-up runs in the
  first ticks after the commit (the reload queue), not strictly before the first tick: a quest reload can take longer
  than a move's freeze. (3) The column is `sent_by`, not `by` (a reserved word); `kind_name`, `opt_param`, `zone`,
  `instance_id`, `repop_zones` and `payload` are added. (4) The data generation (the target's boot) is tracked apart
  from the state's floor, so a reload the shadow dropped after the target booted but before the source's final state
  still reaches the target's data. (5) A move from a build before D5-8 shows the zone section as differing once (the
  target writes the tags); only a move with `fidelity_strict` refuses that. (6) Zone cfg (`LoadZoneCFG`, part of the
  static data rebuild) is not in the data-only reloads: it reads the host's zone store, which the rebuild does not
  refresh either, so the target's is as fresh as the source's.

---

## 10. Machine layout

### 10.1 Stacks per role

Each role is its own Docker Compose project, so it can be moved to another machine without changing the others. No
Kubernetes: EQEmu's fixed UDP port ranges and the per-zone ports fit it badly (plan).

| Stack | Containers | Main process | Ports published |
|---|---|---|---|
| **control** | `control` (hs-node supervising hs-control, world leader and standby, login, ucs), later `keepalived` (host network, `NET_ADMIN`, W 11.1) | the init, then hs-node | login 5998-5999/udp, world 9000/udp, ucs 7778; servertalk 9001/tcp on the cluster network only; hs-control 3010 on 127.0.0.1 only |
| **zonehost** | `zonehost` (hs-node supervising zone hosts) | the init, then hs-node | the machine's zone UDP range |
| **db** | `db-main` (player, content, logs), later `db-runtime`, `backup` (12.3), `restore-test` (on demand) | mariadbd | 3306 on the cluster network only |

All of them share one image built from the hts `docker/Dockerfile` toolchain today; a slim runtime image (Ubuntu
24.04 plus the shared libraries, no compiler) is used for control and zonehost once releases exist (D5-1), so a
container never needs the source tree. Releases are mounted read-only.

### 10.2 One machine (now) and several (later)

| | One machine | Two or more |
|---|---|---|
| control | 1 stack, both world processes in it (W 11.2) | one stack on each of two machines; one world leader cluster-wide |
| zonehost | 2 stacks (so zones have a backup host that is a different process) | at least one per machine; primary and backup on different machines (S, H 6) |
| db | 1 stack | primary on one machine, semi-sync replica on another (12.8) |
| Floating IP | none needed (one address) | keepalived for login, world and UCS (W 11.1) |

### 10.3 keepalived

W 11.1 designs it (one VRRP address following the world leader, `track_script` reading the local world's
`hs_holders` row, `nopreempt`). The deploy adds one item to check when it is built (D5-15): Docker publishes ports
on a specific address only if the address exists when the container starts. Either the control containers publish
on `0.0.0.0` restricted by firewall rules, or `net.ipv4.ip_nonlocal_bind=1` on the host (it is 0 now). Which one
works with Docker 29's UDP publishing is not verified here.

Built in W5-10 (templates, not live-tested): `utils/world_ha/keepalived/` and
[runbook-world-ha.md](runbook-world-ha.md), which lists both ways to run keepalived (on the host with `docker exec`,
or as a control-stack container, not before D5-15 has tried it).

### 10.4 Addresses processes use to find each other

No Docker DNS names across stacks (they don't cross machines). `hailstorm.json` names them; on one machine every
address is the control container's, with several it is the floating IP (W 11), so no list of world addresses is
needed:

```json
{ "cluster": {
    "world": "10.77.0.11:9001",
    "control": ["10.77.0.11:3011"],
    "db": { "main": "10.77.0.20:3306", "runtime": "10.77.0.20:3306" } } }
```

---

## 11. The one-machine test harness

### 11.1 Layout

A second compose project, `hailstorm-cluster`, in `test-server/cluster/`. It replaces the single `server`
container of `hailstorm-test` when it is switched on (owner question 2); the old compose file stays for going back.

```
network "lan"  (internal bridge, 10.77.0.0/24: cross-"machine" traffic and the DB)
network "m1"   (bridge: "machine 1")        network "m2"   (bridge: "machine 2")

 m1 + lan: control     (hs-node: hs-control, world A, world B standby, login, ucs)   ports 192.0.2.10:5998-5999, 9000/udp, 7778
 m1 + lan: zonehost-a  (hs-node: one zone host + one spare block)         ports 192.0.2.10:7000-7099/udp
 m2 + lan: zonehost-b  (hs-node: one zone host + one spare block)         ports 192.0.2.10:7100-7199/udp
      lan: db          (the existing hailstorm-db volume)
      lan: backup
```

- Both worlds are in the control container (W 11.2): only the leader binds 9000, the standby opens no listener, so
  no second LAN address is needed. A world failover between two "machines" (two network namespaces) needs a second
  address or a floating IP and is tested in D5-15 with a second machine.
- The client always uses port 9000 for world (`docker-compose.yml:10`); login hands out 192.0.2.10.
- playprobe and the live scripts run on the host, as today (`tools/live_smoke.sh HOST USER PASS CHAR`).

### 11.2 What it tests: `utils/cluster/chaos.sh`

Each case runs with two playprobe characters in two zones, one on each zone host, doing a scripted loop (move, hail,
loot, trade between them), and checks afterwards that items and money match the database.

| # | Fault | How | Expect |
|---|---|---|---|
| 1 | Zone host dies | `docker kill zonehost-a` | its zones continue on zonehost-b within 3 s (S); no item lost or doubled |
| 2 | Zone host hangs | `docker pause zonehost-a` for 30 s, then unpause | takeover as in 1; when unpaused, zonehost-a's zones stop themselves (fencing, S 9.2) |
| 3 | Network split | `docker network disconnect hailstorm-cluster_lan zonehost-a` | as in 2 |
| 4 | Zone host process hangs | `kill -STOP` one zone host process | hs-node's watchdog sends `SIGABRT` at 3 s, `SIGKILL` 5 s later (a stopped process can't run its handler, so the tick page names the phase, 6.2); takeover as in 1 |
| 5 | World leader dies | kill world A (`hsctl proc kill world-a`) | world B leads (W 3.3); zones reconnect; probes keep playing |
| 6 | World leader hangs | `kill -STOP` world A | B leads once A's lock session ends (W 3.3, at most 10 s); B kills the frozen A before it binds (W 11.2), or A exits 75 on `SIGCONT` |
| 7 | Control and node die | `kill -9` hs-control in `control`; later `kill -9` hs-node in `zonehost-a` | hs-control: nothing else dies, probes keep playing, it is back within 2 s and the deploy page shows the same state. hs-node: its container restarts and its zones are taken over as in case 1 |
| 8 | Crash loop | a test build whose zone crashes on boot | S's ladder for that zone; the host is restarted empty each time and is not stopped (6.2) |
| 9 | DB restart | `docker restart db` | zones and world reconnect; no item lost (event saves retried) |
| 10 | Standby world churn | start and kill a standby world 20 times while zonehost-b boots 10 zones | no zone waits on `current` (zone logs show no `OpenCurrent` wait); content registry files unchanged |
| 11 | Hot patch | `hsctl deploy start <T>` with probes running | probes see hitches under 1 s; all zones on T; rollback, then again and commit |
| 12 | Hot patch, crash | a T build that crashes one zone after 1 minute | the deploy pauses and moves T zones back to R |

Each case is run in turn: the script waits for the cluster to report healthy before the next.

---

## 12. Database protection

### 12.1 Per database

| DB | Loss allowed | Runs as | Protection now (step 5) | Later |
|---|---|---|---|---|
| Player | none | `db-main`, strict | binary log on, archived continuously to a second disk and off the machine; nightly dump; weekly restore test | semi-sync replica on another machine, automatic failover |
| Content | rebuilt from git | `db-main` (same instance) | nightly dump; published versions and history (content-registry.md); the content git export (R8) and quests git | read replica that zones read from |
| Runtime | spawns reset, merchants restock | `db-main` now; own relaxed instance later (12.4) | light nightly dump | `db-runtime`, `innodb_flush_log_at_trx_commit=2`, no binary log |
| Logs | history lost | `db-main` | retention (12.6); the audit log append-only and in the player backups | own instance, after the audit outbox (management.md:512) |

### 12.2 Settings for `db-main`, set now

`innodb_flush_log_at_trx_commit` is a server-wide setting in MariaDB, so the four schemas on one server can't have
different durability. Player data decides: strict for all of it, now (owner question 3).

| Setting | Value | Why |
|---|---|---|
| `innodb_flush_log_at_trx_commit` | 1 | a committed trade survives a power cut (today 2, `docker-compose.yml:30`) |
| `log_bin` | `/var/lib/mysql-binlog/main-bin` (its own volume) | point-in-time restore, replication |
| `binlog_format` | `ROW` | exact replay; required by semi-sync replicas |
| `binlog_row_image` | `FULL` | a row's before image, for audits and manual repair |
| `sync_binlog` | 1 | the binary log is as durable as the data |
| `server_id` | 1 (replica: 2, ...) | replication |
| `gtid_domain_id` | 1 | |
| `gtid_strict_mode` | 1 | a replica refuses out-of-order transactions |
| `log_slave_updates` | 1 | a promoted replica has a complete log |
| `binlog_expire_logs_seconds` | 604800 (7 days) | local copies; the archive keeps longer |
| `max_binlog_size` | 256M | archive in small pieces |
| `rpl_semi_sync_master_enabled` | 0 (built in, off until there is a replica) | turned on with the replica |
| `max_connections` | 500 (the only slice that sets it, step5-plan.md 1.6) | zone hosts hold a connection per zone thread; the default 151 is too few |
| `innodb_buffer_pool_size`, `max_allowed_packet`, `innodb_log_file_size` | as today | |

The cost of `=1` and `sync_binlog=1`: one or two fsyncs per commit. Zones still make database calls on their own
thread today (about 700, plan "Threading model"), so this can show up in tick time until the database write queue
exists. It is measured **twice**:

1. **D5-9**, on today's load: tick time and commit latency before and after, with the live smoke set. This sets the
   settings for now.
2. **D5-12**, on step 5's real load: the harness running W's holder heartbeats (every 2 s per process, W 2),
   character online leases and item units, S's `hs_zone_effects` rows and the `LOCK IN SHARE MODE` epoch read in every
   item transaction (S 9.2), with the probes playing. Owner question 3 (split the runtime schema now or later) is
   decided on this second number, not the first.

If either hurts, `innodb_flush_log_at_trx_commit=1` stays and `sync_binlog` is relaxed first (the binary log is
then the weaker copy, the data is not).

### 12.3 Backups

The `backup` container (image `mariadb:11.8`, which has `mariadb-binlog`, `mariadb-dump`, `mariadb-backup`, plus
restic):

| Job | How | When | Kept |
|---|---|---|---|
| Binary log stream | `mariadb-binlog --read-from-remote-server --raw --stop-never --connection-server-id=900` from `db-main`, into `/backup/binlog/` | continuously; restarted from the last file by its supervisor | 35 days |
| LAN copy (owner answer 4.28/4.29: **no cloud**) | `restic backup /backup` to a repository on another machine on the LAN (sftp) or a mounted share, encrypted; or an rsync mirror | every 5 minutes (binlogs), after each dump | 35 days of binlogs; dumps 7 daily, 5 weekly, 12 monthly |
| Dump: player and logs | `mariadb-dump --single-transaction --master-data=2 --gtid --routines --triggers peq peq_logs`, compressed | nightly 04:00 | as above |
| Dump: content | the same for the content tables (they share `peq` today; databases.md:69-73, the dump takes the whole schema) | nightly | as above |
| Dump: runtime | `peq_runtime` | nightly | 7 days |

"Another disk": the machine has one internal disk (section 2). `/backup` must be a second internal disk to protect
against a disk failure (owner question 4). Until it exists the off-machine copy is the only copy that survives one.

**Recovery point.** With the stream running, a lost `db-main` loses at most the transactions not yet streamed
(normally under a second). If the disk and the machine are lost, the LAN copy is at most 5 minutes old. The owner's
answer 4.28/4.29 keeps every copy on the site (a second SSD and a LAN machine): a fire or a theft that takes both
machines takes the backups too.

### 12.3.1 As built (D5-10)

**Files.** `utils/backup/`: `Dockerfile` (image `hailstorm-backup:11.8`: `mariadb:11.8` plus restic 0.16, rsync,
openssh-client, jq, zstd), `hs-backupd` (the supervisor), `binlog_stream.sh`, `dump.sh`, `ship.sh` (the LAN copy),
`retention.sh`, `check_gtids.sh`, `lib.sh`, `backup.conf.example`, `docker-compose.yml`, `hs-backup.sh` (host side:
`build`, `init-volume`, `install`, `db-user`, `restic-key`, `ssh-key`, `up`/`down`/`logs`, `status`, `run`,
`check-gtids`, `list`), `tests/run_tests.sh`, `smoke/d5_10_scratch.sh`, `smoke/d5_10_live.sh`. Code: custom migration
27 (`hs_backup_runs`), `hs-control/backups.{h,cpp}` and `api/backups.cpp` (`GET backups`, `POST backups/run`),
`hsctl backup status|ls|run`, the GUI's route list and types (no Database page yet). Tests:
`tests/hs_control_backups_test.h` (`HsControlBackupsTest`: the summary and its alerts, routes, migration;
`BackupScriptsTest`: runs `utils/backup/tests/run_tests.sh`, 100 shell cases where rsync and zstd are installed (the
backup image; 85 in the server container): config and the LAN-host rule, retention, the stream's start, gap, reset
and same-name decisions, the GTID check, a dump's per-file positions and checksums against a stub database, a
requested LAN copy claiming its row before it waits, the orphaned-run test, the rsync delete limit).

**How it runs.** A compose project of its own (`hailstorm-backup`) on the database's network
(`hailstorm-test_default`), so the test server's compose files do not change. `hs-backupd` keeps the stream running
(`mariadb-binlog --read-from-remote-server --raw --stop-never --stop-never-slave-server-id=900`, restarted from the
last local file, which it fetches again whole), copies the disk to the LAN target every `LAN_EVERY_S` (300 s), dumps
once a day at `DUMP_AT` (04:00; then the LAN copy and the retention), applies the retention hourly, and claims the
requests hs-control writes. At its start it also dumps at once, whatever the time, when the disk has no dump of the
last 24 hours. A day counts as dumped once a dump (scheduled, requested or by hand) finishes at `DUMP_AT` or later;
a scheduled run skipped because a requested dump is running is tried again an hour later, so a requested dump that
fails does not cost the night's dump. Before resuming at the last local file the stream checks that the server's file
of that name is the same file (its first `Gtid list` event, from `SHOW BINLOG EVENTS`, equal to the local copy's, and
no shorter): a server whose numbering restarted and has already reached that number (`RESET MASTER`, a recreated
binlog volume, a promoted replica) is a reset, so the archived file is never overwritten with other transactions.
When the server's head cannot be read the stream resumes and logs a warning (`binlog_stream.sh heads` shows both
heads; the live check runs it). Everything is written under `BACKUP_DIR` (the SSD):
`binlog/`, `dumps/<UTC time>/` (`player.sql.zst` with player and logs, and content while it shares the player schema;
`runtime.sql.zst`; `content.sql.zst` only for a content schema of its own; `MANIFEST.json`, format 2; `SHA256SUMS`),
`state/`. Every file is its own `mariadb-dump --single-transaction --master-data=2 --gtid` and `MANIFEST.json` records
each file's own position (`files.<name>.gtid`, `binlog_file`, `binlog_pos`, `schemas`); the top-level `gtid` is
`player.sql.zst`'s. **A restore replays each schema's binary log events from its own file's GTID**: the runtime dump is
taken after the player one, so replaying runtime events from the player GTID would apply rows `runtime.sql.zst`
already holds (duplicate keys in ROW format). D5-11's replay therefore runs per file: from that file's GTID, filtered
to that file's `schemas`. `MANIFEST.json`'s `checksums` (12.5 step 3): `CHECKSUM TABLE`
of `CHECKSUM_TABLES` (`account`, `character_data`) in the player schema, taken right after the dumps in one
`START TRANSACTION WITH CONSISTENT SNAPSHOT` with that snapshot's position (`Binlog_snapshot_file`/`_position`) and
GTID (`BINLOG_GTID_POS`): `{gtid, binlog_file, binlog_pos, consistent, tables}`; `consistent` is false if the
transaction did not survive `CHECKSUM TABLE`. A restore test replays to `checksums.gtid` and compares. A checksum that
cannot be taken is `{error}` and does not fail the dump. Nothing is written unless the disk carries the marker
`.hs-backup-volume` (`hs-backup.sh init-volume`): an unmounted mount point stays empty. A configuration with a cloud
target (`s3:`, `b2:`, `azure:`, `gs:`, `swift:`, `rclone:`) is refused, and so is a target on another machine
(`rest:`, `sftp:`, rsync's `host:path`) whose host is not on the LAN: allowed are a private IPv4 address (10/8,
172.16/12, 192.168/16, 127/8, 169.254/16), `localhost`, IPv6 `::1`, `fc00::/7` and `fe80::/10`, a name without a dot,
and names ending `.lan`, `.local`, `.home`, `.internal` or `.home.arpa`. A LAN machine known by another DNS name is
allowed by naming it in `LAN_TRUST_HOST` (one host). A folder (`/lan/...`, `local:`) is always allowed.

**`hs_backup_runs`** (player schema): `kind` `stream`, `dump`, `archive` (the LAN copy), `restore_test` (D5-11);
`state` `requested`, `running`, `done`; `pending` (the kind while requested or running, unique: one of each kind at a
time, like `hs_deploys.active`); `requested_by`, `requested_at`, `started_at`, `ended_at`, `updated_at` (the stream's
heartbeat every `STREAM_STATUS_S`, 60 s: its file, bytes and `lag_bytes` against `SHOW BINARY LOGS`), `ok`, `detail`
(JSON: the dump's manifest, the copy's summary, the error). Scheduled LAN copies share one row an hour (`detail.count`);
failures always get their own. A gap (the server purged files the stream had not copied) or a reset (the server's
numbering went backwards: the old files move to `binlog/old-<time>/`) is a failed stream row whose error starts
`gap`/`reset`. `GET backups` summarises: stream `running`/`stale`/`down`/`never`, the last (good) dump and LAN copy,
pending runs, and alerts (`stream_down`, `stream_stale` after 3 min without a heartbeat, `stream_lag` over 64 MB,
`stream_gap` for 7 days, `no_dump`, `dump_old` over 26 h, `dump_failed`, `no_lan_copy`, `archive_old` over 15 min,
`archive_failed`, `request_waiting` after 2 min; D5-11 adds the restore test's, 12.5.1). `POST backups/run {kind:
dump|archive|restore_test}` inserts a requested row
(202; 409 `busy` while one of that kind waits or runs), audited `backup.run`; the container claims it within 15 s. A
requested LAN copy claims its row before it waits for a copy already running (up to 30 minutes), so it is started
once and shows `running` meanwhile. A dump or LAN copy that owns a row writes its pid to `/run/hs-backup/runs/<id>.pid`;
at every request poll `hs-backupd` closes, as failed (`interrupted: its process is gone`), the dump and archive rows
running for over 2 minutes with no live process behind them (killed by hand, the OOM killer), so a dead run cannot
hold its kind's `pending` key until the container restarts.

**What differs from the design above.**

- **No cloud** (owner answer 4.28/4.29): the off-machine copy is a LAN copy, restic (recommended: encrypted, with
  history, `forget --keep-within 2d --keep-daily 35 --keep-weekly 5 --keep-monthly 12 --prune` weekly) or an rsync
  mirror (`--delete-after --max-delete=500`, so a disk that lost its files stops the copy instead of emptying it).
- `--connection-server-id` is `--stop-never-slave-server-id` in MariaDB 11.8's `mariadb-binlog`.
- `hs_backup_runs` has more than 13.3's columns (`state`, `pending`, `requested_by`, `requested_at`, `updated_at`) and
  the kind `stream`: hs-control and the container share the table to pass requests and the stream's heartbeat.
- The dump without a binary log (before D5-9's restart) runs without `--master-data` and records `log_bin: false`.
- Dumps add `--events --hex-blob --quick` and `--databases` (the restore makes the schemas). The retention keeps the
  newest dump of each day, so a dump requested by hand replaces that day's nightly one on the disk (the LAN copy's
  snapshots keep both).
- The DB user `hs_backup` (`hs-backup.sh db-user`, as root): `REPLICATION SLAVE, BINLOG MONITOR, RELOAD` globally,
  `SELECT, SHOW VIEW, TRIGGER, EVENT, LOCK TABLES, SHOW CREATE ROUTINE` on the four schemas, `SELECT, INSERT, UPDATE,
  DELETE` on `hs_backup_runs` only; `MAX_USER_CONNECTIONS 10`.
- 12.5 step 3's checksum is taken by the dump job, but not at the dump's own GTID (no second session can share
  mariadb-dump's snapshot): at the GTID of its own consistent snapshot just after the dumps, recorded with it. The
  restore test replays to that GTID before comparing. **Settled (wave 6):** `CHECKSUM TABLE` inside
  `START TRANSACTION WITH CONSISTENT SNAPSHOT` reads the snapshot (shown on a scratch MariaDB 11.8: an update committed
  by another session after the snapshot does not change it; and live, `account` equal at the checksum point). But a
  table with `FLOAT` or `DOUBLE` columns can never match after a restore: mariadb-dump writes those values as text that
  does not give the same stored value back (`1234.5678` comes back as `1234.57`), and `CHECKSUM TABLE` reads the stored
  bytes. `character_data` (`x`, `y`, `z`, `heading`) is such a table, so the restore test leaves these tables out of
  the comparison and names them in the step; step 12's row checksums (values as text on both sides) still cover them.
- Each dump file carries its own GTID (12.3's table gives one position per dump): see "how it runs" above.
- No Database GUI page yet (13.5): the API, `hsctl backup` and the route list are here.

**What the owner sets up.**

1. **The second SSD** (500 GB or more): format it (ext4), mount it, e.g. at `/srv/hailstorm-backup`, with an
   `/etc/fstab` line using its UUID and `nofail` (the machine still boots without it), owned by the user who runs the
   stack. Then `utils/backup/hs-backup.sh init-volume /srv/hailstorm-backup` (writes the marker) and
   `hs-backup.sh install test-server/backup --backup-dir /srv/hailstorm-backup` (keeps the other settings), `hs-backup.sh
   restart test-server/backup`. Copy the stand-in folder's contents across first (`rsync -a`) to keep the archive
   continuous. Optionally move the database's own binary log volume (`hst-db-binlog`, D5-9) onto the SSD too.
2. **The LAN machine**: any Linux box or NAS with ssh. Make an account (e.g. `hsbackup`) with a folder for the
   repository, then on this machine `hs-backup.sh ssh-key test-server/backup <lan host>` and put the printed key in
   that account's `~/.ssh/authorized_keys` (restrict it: `restrict,command="internal-sftp"` for restic; for rsync
   `restrict` and rsync installed there). Then `hs-backup.sh install test-server/backup --lan-method restic
   --lan-target sftp:hsbackup@<lan host>:/srv/hailstorm-restic` and restart. A NAS share mounted on this machine also
   works: `--lan-dir <mount point> --lan-target /lan/restic`. A restic rest-server on the LAN works too
   (`--lan-target rest:http://<lan ip>:8000/`). The LAN machine is named by a private IP or a LAN name (see "how it
   runs"); if it is only known by a public-looking DNS name, add `LAN_TRUST_HOST=<that name>` to `backup.conf`.
3. **The restic password** (`test-server/backup/secrets/restic.pass`): keep a copy away from this machine (a password
   manager). Without it the LAN copy cannot be read.

**Live test (the integrator).** `utils/backup/smoke/d5_10_live.sh` (its header lists every check). **Not passed yet on
the test server**: `hailstorm-db` still runs with the binary log off until D5-9's restart, and D5-10's live gate (the
stream running 24 h with the GTIDs continuous, a dump, the LAN copy listed) stays open until `d5_10_live.sh setup`,
`check` and, after 24 h, `day` have passed there. What has run: the slice's scratch stack (`smoke/d5_10_scratch.sh`:
MariaDB 11.8 with `db-main.cnf`, a writer committing every 200 ms, an sshd container as the LAN machine, restic over
sftp), where the scratch checks passed and the stream ran **about 27 minutes** at the time of the slice's report (from
10:53 UTC, through a rotation, a MariaDB restart and container restarts; `check_gtids.sh` PASS over 4 files), and was
left running. That run used the code before the review fixes (per-file positions, checksums, the resume check, the
orphan sweep); none of them has run against a real MariaDB yet.

### 12.4 Runtime on its own instance (later)

When the measurements (12.2) show the runtime schema's writes cost tick time, or its share of the binary log is
large, `peq_runtime` moves to `db-runtime` (relaxed durability, no binary log). Before that, the queries that join
runtime tables with others are split up (databases.md:86-88: `world database:split` lists them on a test server).
Losing `db-runtime` costs what the four-database table says: spawns reset, merchants restock, instances close.

### 12.5 Restore tests

`utils/backup/restore_test.sh`, run weekly by the backup container and on demand from the Database page:

1. Start a throwaway `mariadb:11.8` container (`restore-test`, no ports, own volume).
2. Load the last nightly dump; apply the binary logs from its GTID up to a chosen time (default: 10 minutes ago)
   with `mariadb-binlog --start-position=<gtid> --stop-datetime=...`.
3. Check: every table of the four-database list exists; row counts of `character_data`, `inventory`,
   `character_currency`, `hs_audit_log` within the expected range of the live server at that time (read from the
   live server's binary log position); `CHECKSUM TABLE` of `account` and `character_data` equal to a checksum taken
   on the live server at the dump's GTID (taken by the dump job); `hs_audit_log`'s hash chain verifies (the
   management.md `audit/verify` walk, run against the restored copy).
4. Record the result in `hs_backup_runs`; the Dashboard alerts when the last good restore is older than 8 days.
5. Delete the container.

A full drill (restore to a new `db-main` and boot a world on it) runs by hand once a quarter; the steps are in
[runbook-restore.md](runbook-restore.md) (written with D5-11).

### 12.5.1 As built (D5-11)

**Files.** `utils/backup/restore_test.sh` (the test), helpers in `utils/backup/lib.sh` (GTID lists: `hsb_gtid_norm`,
`_merge`, `_min`, `_le`, `_ahead`, `hsb_gtids_last`, `hsb_gtid_list_first`, the header patterns
`HSB_GTID_HEADER_ERE` and `HSB_GTID_LIST_HEADER_ERE`; `hsb_cross_schema_ddl`, `hsb_restore_need_mb`; `hsb_dump_pick`, `hsb_restore_due`, `hsb_restore_source`,
`hsb_count_in_range`, `hsb_rowsum_sql`, `hsb_audit_verify_sql`, `hsb_write_ssh_config`), `hs-backupd` (the weekly run
and requested runs), `hs-backup.sh restore-test` and `run <dir> restore_test`, the `RESTORE_*` keys in
`backup.conf.example`, `smoke/d5_11_live.sh` (the live test), [runbook-restore.md](runbook-restore.md). hs-control:
`POST backups/run {kind: "restore_test", from: "disk"|"lan"}`, the summary's `last_restore_test` and
`last_good_restore_test` and the alerts `no_restore_test` (warn), `restore_old` (error, the last good one over 8
days old), `restore_failed` (error) and `restore_inconclusive` (warn, below); `hsctl backup run restore_test [--lan]`; the GUI's Status page shows a Backups
panel (stream, last good dump, LAN copy and restore test, the alerts, two buttons). Tests: `HsControlBackupsTest`
(`RestoreTest`; `AuditSqlFieldsTest`: the SQL chain check names `CanonicalJson`'s 17 fields in its order),
`BackupScriptsTest` (180 shell cases on the host and in the backup image, fewer where zstd is missing: the GTID
helpers, the dump choice, the schedule, and whole runs of `restore_test.sh` against stand-ins for mariadbd, mariadb,
mariadb-binlog and restic: the per-file positions, a checksum mismatch, a damaged file, a file whose sums were
rewritten, a refused replay, a broken audit chain, an archive that ends early, counts out of range, the live
comparison passing and failing, the LAN copy fetching only what it needs, `--keep`), and a vitest case for the API call.

**How it runs.** `restore_test.sh scheduled|manual|request <id>` with `--from disk|lan`, `--source DIR`, `--dump NAME`,
`--to TIME` (UTC; default `RESTORE_MINUTES_AGO`, 10, minutes ago), `--no-live`, `--keep DIR` (by hand only). The
scratch server is the image's own `mariadbd`, started by the script on a data folder under `RESTORE_DIR`
(`/var/tmp/hs-restore`, refused on the backup disk) with `--skip-networking` and no binary log, stopped and deleted
at the end whatever happens. The live server is only read, as `hs_backup` (whose only write grant is
`hs_backup_runs`). The steps (each in the result's `steps`; the first failure ends the run):

1. `source`: the disk; or the LAN copy: restic restores the newest snapshot's manifests, then only the chosen dump and
   the binary log files from its position on (rsync: the same files; a mounted folder is read in place); or a folder.
2. `dump`: the newest dump that ended at or before the target with `log_bin` true; `SHA256SUMS`, each file's sha256
   against `MANIFEST.json`, a GTID in every file, `zstd -t`.
   Then `space`: `RESTORE_DIR` must have `RESTORE_MIN_FREE_MB` (4096) plus `RESTORE_FREE_FACTOR` (15) times the
   dump's compressed size free (`result.space`). `RESTORE_DIR` is in the container's writable layer, i.e. on the
   host's root filesystem: on a one-disk host that is the live database's disk. While the scratch server runs, a
   watch checks every 5 s and stops it (failing the run) when less than `RESTORE_FLOOR_MB` (2048) is free, so a
   restore cannot fill the live database's disk. With the second SSD fitted, a `RESTORE_DIR` on its filesystem (a
   folder outside `BACKUP_DIR`, mounted into the container) keeps restores off the live disk altogether.
3. `archive`: the files from the dump's lowest `binlog_file` on (top level only, not `old-*/`), `check_gtids.sh`
   PASS, and an event at or after the target (or, from the disk, an idle server: the server's `@@gtid_binlog_pos` is
   at or before the archive's newest position, taken from the GTID events of every file from the dump's on, the
   newest file's `Gtid list` (after a restart or `FLUSH LOGS` with nothing since, the newest file holds no GTID event)
   and the dump's own start).
4. `load`: every dump file, player first.
5. `target`: the target's GTID list, from `mariadb-binlog --stop-datetime` (UTC) read from the files' lowest GTID.
6. `replay_checksum_point`, 7. `checksums`, 8. `replay_target`: **per file and per schema**: each dump file from its
   own GTID (`files.<name>.gtid`), one `mariadb-binlog --database=<schema>` per schema of `files.<name>.schemas`, to
   `checksums.gtid`; then `CHECKSUM TABLE` against `checksums.tables`; then every schema from `checksums.gtid` to the
   target. When the checksums were not taken consistently, or their point is after the target, the replay goes
   straight to the target and `checksums` is recorded as skipped (`ok: null`), not failed.
9. `tables`: every base table of the dump's schemas that the live server's `information_schema` shows with a
   `CREATE_TIME` at or before the target exists in the copy (and always `account`, `CHECKSUM_TABLES`,
   `RESTORE_COUNT_TABLES` and `hs_audit_log`).
10. `counts`: `COUNT(*)` of `RESTORE_COUNT_TABLES` (`character_data`, `inventory`, `character_currency`) and
    `hs_audit_log` at the target, within `RESTORE_COUNT_SLACK_ROWS` (1000) rows or `RESTORE_COUNT_SLACK_PCT` (5) % of
    the live counts now.
11. `audit`: the hash chain in SQL on the copy (`hsb_audit_verify_sql`: a stored function and procedure in a schema of
    the scratch server's own, `hs_restore_check`): seal_seq 1, 2, ... without a hole, each hash SHA-256 of the
    previous (32 zero bytes first) and the row's canonical JSON as `common/hs_audit.cpp` `CanonicalJson` builds it.
12. `live` (from the disk with `RESTORE_LIVE=1`): one consistent snapshot of the live server (`START TRANSACTION WITH
    CONSISTENT SNAPSHOT`: `Binlog_snapshot_file`/`_position` and its `BINLOG_GTID_POS`, the four counts, and a row
    checksum of `CHECKSUM_TABLES` computed by a `SELECT`, `hsb_rowsum_sql`, so it reads the snapshot); the archive
    waited for until it holds that position (`RESTORE_LIVE_WAIT_S`, 120 s); the copy replayed on to it; row
    checksums, counts and the list of base tables must be equal.

A replay passes when a header read of the same range without the schema filter reaches the stop GTID in every domain
that moved, the scratch server accepted every statement, and `mariadb-binlog` reported nothing but a read error (the
newest file is being written). Replays use `--skip-gtid-strict-mode`: start and stop lists carry domains that did not
move, and the archive's continuity is `check_gtids.sh`'s job. The result JSON (`ok`, `from`, `target_time`,
`target_gtid`, `dump`, `space`, `counts`, `audit`, `live`, `lan`, `steps`, `seconds`, `recorded`, `inconclusive`,
`error`) is printed on stdout and is the `hs_backup_runs` row's detail; the progress goes to stderr and, step by step,
into the row's detail while it runs.

**Which runs are recorded.** Only a standard run writes an `hs_backup_runs` row: the weekly one, a requested one, and a
manual one without `--source`, `--dump` and `--to` (`--from lan`, `--no-live` and `--keep` still test the backups as
they stand). A manual run with any of those three tests something else (a broken copy, an older dump, another time):
it prints its result with `recorded: false` and writes no row, so it can neither raise `restore_failed` (the smoke
test's deliberately broken copies) nor reset `restore_old` without the real backups being tested.

**GTIDs are read from event headers only.** Every GTID the test and `check_gtids.sh` take from `mariadb-binlog`'s text
(the target, a replay's reach, the idle check, the continuity check) comes from a GTID event's header line
(`HSB_GTID_HEADER_ERE`: `#YYMMDD HH:MM:SS server id N  end_log_pos N [CRC32 0x..] <TAB>GTID d-s-n`), and the header
reads use `--skip-annotate-row-events`. Without both, a row event's annotated SQL (`#Q> INSERT ... 'see GTID
1-1-999999'`: a player's mail, petition or bug report) or a DDL statement's text would be read as a GTID, failing the
continuity check for days or moving the target past the archive's end. `ERROR:` lines count only at the start of a
line.

Limits of the schema filter (`mariadb-binlog --database`): row events follow their table's schema, but a statement
(DDL: migrations, `EnsureDdl`) follows the session's default schema, so it is replayed in that schema's pass. A
statement on another schema's table therefore lands in the pass of the schema its session used (the game's sessions
use the player schema, replayed first, so a logs or runtime table it creates exists before that schema's rows); a
statement run with no default schema is not replayed at all; and a `CREATE TABLE` (without `IF NOT EXISTS`) on a
runtime table that ran between the player and the runtime dump is replayed twice and fails the test (a false alarm:
run it again on the next night's dump). Worse, destructive DDL (`DROP COLUMN`, `DROP TABLE`, a column type change,
`RENAME`) run from a player-schema session on a logs or runtime table is applied in the player pass, before that
table's earlier row events, which the scratch server then refuses (more columns than the table, or no table). The
test detects this case: when the scratch server refuses a replay, it reads the same range's statements and looks for
DDL that names a table of another of the dump's schemas than its session's default one (`hsb_cross_schema_ddl`). If
there is one, the run ends as **inconclusive** (`inconclusive: true`, the error names the GTIDs and statements),
which GET backups shows as the warning `restore_inconclusive`, not `restore_failed`; `restore_old` still follows the
last good run. Run it again after the next nightly dump (whose position is past the DDL), or by hand with `--to`
before the DDL (not recorded). DDL that names another schema's table only without a qualifier cannot happen (it
would name a table of the session's own schema).

`hs-backupd` runs it weekly on `RESTORE_WEEKDAY` (7, Sunday; 0 never) at `RESTORE_AT` (05:00, after the nightly dump)
once a day (`state/last_restore_day`), from the LAN copy in every `RESTORE_LAN_EVERY_WEEKS`-th (4th) ISO week, and
starts requested ones (`detail.from`). Its orphan sweep closes a restore test row still running after 6 hours (a run
in a throwaway container leaves no pid file in the backup container). `hs-backup.sh restore-test <dir>` runs it in a
throwaway container of the image (`docker run --rm`, the backup disk read-only, on the database's network, as the
backup uid; `--source` and `--keep` folders mounted).

**What differs from the design above.**

- Step 1's "throwaway `mariadb:11.8` container" is a throwaway server: the backup image is `mariadb:11.8`, and the
  backup container has no Docker socket (it should not), so the weekly and requested runs start `mariadbd` inside it
  on a scratch folder, socket only. `hs-backup.sh restore-test` runs the same script in a throwaway container.
- Step 2 replays per dump file and per schema from each file's own GTID (12.3.1), first to the dump job's checksum
  point, then to the target; the target time becomes a GTID list first, so every stop is a GTID (inclusive) and every
  start a GTID (exclusive).
- Step 3's row counts are checked against the live counts now within a slack (the live count at the target time is
  not readable); the exact check is step 12's, at a live snapshot. The table list comes from the live server's
  `information_schema` (`CREATE_TIME`), as there is no list of record of all tables.
- Step 3's `CHECKSUM TABLE` compare is at the checksum point (12.3.1), and step 12 adds a `SELECT`-based row checksum
  at a live snapshot, which needs no `CHECKSUM TABLE` semantics.
- Step 3's audit walk is done in SQL on the copy (no hs-control there); a C++ test keeps its field list equal to
  `CanonicalJson`'s.
- The weekly run's day and time and the LAN rotation are settings; the request is `POST backups/run` (audited
  `backup.run` with target `restore_test`, as D5-10's kinds, not a separate `backup.restore_test` action).
- "Results on the Dashboard": the hs-control GUI's Status page has the Backups panel (no Database page yet, 13.5).
- `--keep` keeps a passing restore's data folder for the quarterly drill ([runbook-restore.md](runbook-restore.md)).

**Live test (the integrator).** `utils/backup/smoke/d5_11_live.sh build`, `disk`, `lan`, `broken` and, with the
backup container recreated from the new image and `HSCTL_TOKEN`, `request` (its header lists every check). **Run in
wave 6:** `build`, `disk` (5/5: every step, `account` equal at the checksum point, audit chain of 4,687 rows, equal to
the live server), `lan` (1/1) and `broken` (4/4) pass; `request` waits for the backup container's recreation (the
owner's call). The first `disk` run settled 12.3.1's open point (above): `character_data`'s FLOAT columns made its
checksum differ, so FLOAT and DOUBLE tables are left out of the CHECKSUM TABLE compare. `broken` also checks that its runs print `recorded: false` and add no `hs_backup_runs` row.
Worth a look on the real archive: `check_gtids.sh` PASS over the archive (header-only GTIDs, `--skip-annotate-row-events`
supported by the image's `mariadb-binlog` 11.8).

### 12.6 Logs retention and the audit log

- `player_event_*`: retention per event type exists (default 7 days, `player_event_logs.cpp:1120`). The plan asks
  for "90 days in detail, then summaries": a nightly job writes per-day summaries (counts and coin and item totals
  per character and event type) to `hs_event_summaries` before the detail is deleted, and the default retention is
  set to 90 for the events that move items or money (trade, loot, merchant, parcel, bazaar). The summaries are kept
  for good. **Built in D5-14 (12.10):** each day is summarised once it is over, not only before deletion, and
  retention never deletes past the newest summarised day.
- **Audit log append-only by grants.** Today all processes share one DB user (management.md:509-510), and it holds
  `ALL PRIVILEGES ON peq_logs.*` (databases.md:96-97). MariaDB grants only add, so a table-level `INSERT, SELECT`
  can't take `UPDATE`, `DELETE`, `DROP` or `ALTER` away while that schema-level grant exists. Step 5 (D5-9):
  1. `REVOKE ALL PRIVILEGES ON peq_logs.* FROM` the game user, then grant table by table: full DML on every other
     `peq_logs` table (the list comes from `db_roles.cpp`'s `kLogs`, `common/database/db_roles.cpp:28`, checked by a
     test that every table in it has a grant), `CREATE` on `peq_logs` for tables still made by code there, and only
     `INSERT, SELECT` on `hs_audit_log`.
  2. `hs_audit_log` is created by a privileged expand migration, run as the migration user, not by game code.
     `hs::audit::EnsureTable` (`world/cli/cli_content_export.cpp:162`) goes through `EnsureDdl` (5.4) and only checks
     that the table exists when the game user can't create it.
  3. hs-control's sealer connects as a second user, `hs_sealer`, with `UPDATE (seal_seq, hash)` on that table only
     (MariaDB column privileges). Writers still insert in the same transaction as the change; only the sealer can
     touch the two seal columns. This closes the 60 s window management.md:1881-1882 lists.
- The audit log is on `db-main`, so it is in the binary log stream and the nightly player dump ("backed up with the
  player DB", plan).

### 12.7 Content replica (when there are several machines)

Zones read content through `content_db`. A replica of `db-main` on the zone host machine can serve those reads.
Two things first:

1. **Every content read goes through `content_db`** (the plan's open item). D5-13 starts with a check: run the
   server with `content_db` pointed at a user that can read only content tables, and log every refused query.
2. **Read your own publish.** After a publish, hs-control records the commit's GTID (`@@last_gtid`) in the
   `content.published` message; a zone that re-reads content first runs `SELECT MASTER_GTID_WAIT('<gtid>', 5)` on
   its replica connection, and falls back to the primary if it times out.

#### 12.7.1 As built (D5-13)

**Code.** `common/database/content_reads.{h,cpp}` (settings, the Router, the zone's re-read gate),
`common/database/gtid_pos.{h,cpp}` (GTID positions: parse, merge), a statement route hook in `DBcore` (offered each
statement after the table qualification, unit checks and write gate; `hs::db::StatementRoute`), the hook in
`zone/main.cpp` after the content_db wiring, the wait in `WorldServer::Process` (`zone/worldserver.cpp`),
`world database:content-reader` (the grants, `--check`). Config (`hailstorm.json`, read by zones only):

```json
{ "database": { "content_reads": { "mode": "check", "credentials_file": "content-reads.json",
                                   "gtid_wait_ms": 5000, "gtid_poll_ms": 20 } } }
```

`mode` is `off` (default), `check` or `replica`. The credentials file (mode 0600) holds `user` and `password`, and
optionally `host`, `port`, `database` (default: the content database's). `HS_CONTENT_READS=<the block as JSON>`
replaces the block for one process (the live tests use it, so `hailstorm.json` and the running zones are left alone).
Tests: `tests/content_reads_test.h`. Scripts: `utils/db/d5_13_content_user.sh` (the content-only user
`hs_content_ro` and its file), `utils/db/d5_13_replica.sh` (a throwaway replica container), and
`utils/db/d5_13_content_reads.sh` (the live tests).

**How it works.** With a mode set, the zone opens a second connection, the content reader, and content_db's plain
reads go to it; everything else stays on content_db's own connection (the primary): writes, DDL, locking reads, reads
inside a transaction, a strict transaction or a begun unit (one that has written; a unit's reads before its first
write run in autocommit and are routed), `SHOW` and `information_schema` (both answer by the user's
privileges, so the reader's answer would be silently short), and reads tied to the session (`@` variables,
`LAST_INSERT_ID()`, the lock and sequence functions, `MASTER_GTID_WAIT`). A read the reader refuses (1142 and the other
privilege or read-only errors) is logged once per query shape (`Content reads: REFUSED ...`, with counts at the 10th,
100th ... time; the reader connection's own `MySQL Error` lines are off) and run on the primary; any other reader
error runs on the primary too. So the check never breaks the zone, and a replica can never serve a non-content table.

**A reader that does not answer.** The reader connection has short timeouts (connect 1 s, read and write 2 s,
`max_statement_time` 2 s, `Router::ReaderOptions()`) and no retry, so a replica that is gone or hangs costs the zone's
thread at most about 2 s once. The reader is then down: reads go to the primary at once, and the Router's own thread
(not the zone's) opens a new reader, waiting 1 s, doubling to 30 s, between failed tries.

- `check`: the reader is `hs_content_ro` on the primary, `SELECT` on the content tables only
  (`hs::db::content_reads::ReaderTables()`: `DatabaseSchema::GetContentTables()`, Hailstone Server's content tables from
  databases.md, `hs_content_holds` and `bot_spells_entries`). Writes through content_db are logged too, for
  information. A read that stays on the primary anyway (in a transaction or a begun unit, so under
  `Hailstorm:UnitMode` >= 1 most of a tick's reads) is checked with `EXPLAIN <the read>` on the reader, so a refused
  table there is listed too (the read itself still runs on the primary).
- `replica`: the same user on a replica. A publish's re-read waits for the replica (below).

**The GTID wait.** hs-control's delivery reads `@@global.gtid_binlog_pos` after it reads the pending change sets and
puts it in `content.published` as `gtid`; world copies it into `ServerOP_HsContentInvalidate`, which becomes format 2
when it carries one (the position after the ids; without one the packet is byte for byte format 1). The zone merges
the positions of the packets it holds, and its re-read gate polls `SELECT MASTER_GTID_WAIT('<pos>', 0)` on the reader
every `gtid_poll_ms` from its tick; once it answers 0 the invalidation runs (reads from the replica); after
`gtid_wait_ms` (or on a reader error) it runs with every statement on the primary (`PrimaryScope`) and sets the hold
(below). Messages without a position (an older world, or `POST content/published` by hand) make the zone read the
primary's `@@global.gtid_binlog_pos`, which is at or after those publishes' commits since their messages come after
them; it is read again for each such arrival during one wait.

**The hold.** Much of a re-read happens later: a retired NPC type is read at its next spawn, the content feed's
domains are re-read when the registry takes the notice. So while the replica lacks a change, every content_db read
goes to the primary: `Router::HoldPrimaryUntil(pos)` keeps them there until the zone's tick sees
`MASTER_GTID_WAIT(pos, 0)` answer 0 (polled every `gtid_poll_ms`, every second while the reader is down; a warning
once a hold lasts past `gtid_wait_ms`). Two things set it: a re-read that timed out or met a reader error (the
position it waited for), and every content feed notice (`ServerOP_HailstoneContentVersion`: a publish adopts the
journal and sends it before the invalidation, and a plain `#content apply` sends only it), with the primary's
position read when the notice arrives, which is after the commit it is about. A publish that changes only feed
domains (world sends no invalidation then) is covered by the notice's hold. Log lines: `Content reads: holding
content reads on the primary until the replica reaches [G] (...)` and `Content reads: the replica reached [G] after
[N] ms; content reads go to it again`.
After the run the zone logs one line: `Content reads: publish re-read from the replica|primary after [N] ms with [P]
polls at position [G] - it shows content version [V] publish [W]` (nothing but a space after a bracket: the log
writer moves punctuation that follows a `]` inside it, wave 6) (`hs_content_meta.version` on the connection that
served it), and `STALE` when V < W.

**Fixed on the way.** Four stock call sites read or wrote player tables through content_db (`bot_spell_settings` and
`bot_inventories` in `zone/bot.cpp`, `account` in `#delacct`, `bot_data` in `#find bot`, `character_data` in
`#set anon`); they use `database` now. They would have been refused, or read stale player rows from a replica.

**What differs from the design above.**

- **The position is `@@global.gtid_binlog_pos` read at delivery, not `@@last_gtid` at the commit.** Change sets are
  delivered merged and re-delivered until world confirms them, by a different worker than the one that committed;
  a position read after the pending sets are read covers all of them without a column to store each commit's GTID.
- **The wait does not block.** `MASTER_GTID_WAIT('<pos>', 5)` on the zone's thread would stop the zone for up to 5 s;
  the gate polls with a timeout of 0 from the tick instead, and the invalidation waits meanwhile.
- **Zones only.** World and hs-control keep reading content from the primary: world writes the journal and reads it
  back in the same breath, and neither is on a zone host machine.
- **Not covered by the check:** content reads made through `database` rather than content_db (they go to the
  primary, which is always correct, only not offloaded), and the stock `#reload` commands (they do not wait for the
  replica; a GM's direct edit followed by `#reload` may read the replica before it has the edit).
- **Servertalk version 2** (`SERVERTALK_MIN_PEER` stays 1): a zone built before D5-13 drops a format-2 packet (it
  checks the exact size), so world sends format 2 only on links whose hello negotiated servertalk 2 or later
  (`hs::content::invalidate::kGtidServertalk`), and format 1 without the position to older zones. Such a zone does
  not wait for a replica, which it does not read from anyway.

**Live (the integrator).** On the test server, with this build's world, zone and hs-control installed:

1. `WORLD_BIN=<this build>/world utils/db/d5_13_content_user.sh apply` (the user, its grants, `/server/content-reads.json`,
   then the check: a content table read, `account` and `character_data` refused).
2. `ZONE=<a zone nobody is in> BIN=<this build's bin> utils/db/d5_13_content_reads.sh check 300`: a zone process in
   check mode; walk a character in, or run the smoke set against it, meanwhile. Each REFUSED shape it lists is fixed
   (read through `database`) or its table added to `ReaderTables()`; lines that say "checked with EXPLAIN" came
   from reads in a transaction or a begun unit. For a whole-server check put
   `"content_reads": {"mode": "check"}` in `hailstorm.json` and restart the zones; take it out afterwards.
3. Needs the primary's binary log (D5-9's restart): `utils/db/d5_13_replica.sh up`, then
   `NPC=<an npc_types id> BIN=<this build's bin> utils/db/d5_13_content_reads.sh replica` (in step; paused 3 s: waited
   then read from the replica; paused 8 s: the primary after 5 s, then a hold until the replica catches up; a hand
   publish: the primary's position), then `utils/db/d5_13_replica.sh down`.

### 12.8 Semi-sync replica and automatic failover (later)

With a second machine: a replica with `rpl_semi_sync_slave_enabled=1`, the primary with
`rpl_semi_sync_master_enabled=1`, `rpl_semi_sync_master_wait_point=AFTER_SYNC`,
`rpl_semi_sync_master_timeout=1000` (fall back to asynchronous after 1 s rather than stop the game). Failover by a
tool that promotes the replica with the most GTIDs and moves the DB address (the plan names MaxScale and
Orchestrator; owner question 9). The application connects to the DB through one address (a keepalived address on the
DB machines, or the tool's proxy), so no process needs reconfiguring.

Galera stays out (plan): besides the primary key rule, the measured keyless tables (5.5) would have to change first.

### 12.9 D5-9 as built

**Files.** `utils/db/db-main.cnf` (12.2's settings, `max_connections` 500), `utils/db/docker-compose.db-main.yml` (the
test server's `db` service: the command without `--innodb_flush_log_at_trx_commit=2`, the cnf in
`/etc/mysql/conf.d`, the `hst-db-binlog` volume at `/var/lib/mysql-binlog`), `utils/db/d5_9_db_settings.sh`
(`install`, `restart`, `verify`, `rollback`), `utils/db/d5_9_grants.sh`, `utils/db/d5_9_audit_grants.sh`,
`utils/db/d5_9_fsync.sh`. Code: `common/database/db_grants.{h,cpp}` and `world database:grants [--check]`; custom
migrations 21-26 (the keyless tables, one per table); `EnsureDdl`'s fallback for a refused statement; hs-control's sealer user
(`control.sealer_credentials_file`, default `hs-control/sealer.json`); `p99_us` on the zone's `HS_TICK` line
(`common/latency_histogram.h`). Tests: `tests/db_grants_test.h`.

**What differs from the design above.**

- **No migration user exists**, so "a privileged expand migration, run as the migration user" (12.6) is the first
  statement of `world database:grants`' output, run as root by `d5_9_grants.sh`: `CREATE TABLE IF NOT EXISTS` of the
  registry's own `hs_audit_log` statement, qualified with the logs schema. The registry entry stays, so a stand-alone
  (unsplit) server still makes it; when the game user is refused a registry statement (`command denied`), `EnsureDdl`
  checks the table instead (`hs::db::IsPrivilegeDenied`). The game user keeps `CREATE` on the logs schema, which lets
  `CREATE TABLE IF NOT EXISTS hs_audit_log` pass as a no-op (checked on MariaDB 11.8) and lets a migration add a logs
  table.
- **"Full DML" is `ALL PRIVILEGES` table by table** on every other `kLogs` table: stock code and upstream migrations
  `ALTER`, `TRUNCATE` and purge them. MariaDB accepts a table grant on a table that does not exist yet, so a table in
  `kLogs` is granted before a migration makes it. The three logs tables later step 5 slices add (`hs_process_events`
  H5-6, `hs_zone_incidents` S5-21, `hs_event_summaries` D5-14; step5-plan.md 1.6) are granted now, before they exist
  (`ReservedLogsTables()`), because MariaDB gives the game user, which makes them, no privileges on what it creates.
  Any other release that adds a logs table runs `d5_9_grants.sh` again (it can repeat) as a deploy step; world checks
  the grants at every boot on a split server (`WorldBoot::CheckLogsGrants`) and logs an error naming each logs table
  the game user cannot use, and `world database:grants --check` names them too.
- **The game user inserts audit rows column by column**: `INSERT` on every column but `id`, `seal_seq` and `hash`
  (12.6 item 3). A table-level `INSERT` would let it write its own `seal_seq` and `hash`: a forged sealed row, or a
  `seal_seq` the sealer can never take (the `UNIQUE` key), which stops sealing for good. `--check` treats a
  table-level `INSERT`, or an `INSERT` on either seal column, as "not append-only"; the sealer may not insert at all.
- **Only the configured game users are changed**: `d5_9_grants.sh` takes the accounts of the configured user names
  (`world database:grants --list-users`) that hold a grant on the logs schema, or `ACCOUNTS=` given explicitly; any
  other account with a grant there (a backup or read-only user) is left alone and named. Before applying anything
  (and in `--dry-run`) it checks, as root, that no game account holds global privileges (a `REVOKE` on the schema
  could not narrow them) and that the logs schema holds no table outside `kLogs` and the reserved names (the game
  user would lose it); either stops it. The sealer's file is `control.sealer_credentials_file` from `hailstorm.json`
  (default `hs-control/sealer.json`), as hs-control reads it; hs-control ignores the file on an unsplit server.
- **The audit log is protected only on a split server** (a logs schema of its own): with the logs tables in the player
  schema the schema-level grant covers it. `world database:grants` refuses there. `world database:split --undo` now
  needs an administrator (the game user can't move `hs_audit_log`).
- **The keyless tables** (5.5): the six of the PEQ dump of 2026-11-06 are still keyless in today's manifest
  (`trader_audit`, `raid_leaders`, `db_version`, `eqtime`, `profanity_list`, `inventory_versions`, all player-server
  tables); the six unique-only tables have a unique key on `NOT NULL` columns. MariaDB can't add an `AUTO_INCREMENT`
  column with `LOCK=NONE`, so entries 21-26 are `LOCK=SHARED` (writes wait while each small table is rebuilt; reads
  go on), excused in `migration_lint_allow.txt` with the `replaced-table` finding for `raid_leaders` (22) and
  `profanity_list` (25) (no unique key, so `REPLACE` is a plain insert before and after). One entry per table, each
  checking that its table exists and has no `PRIMARY` index, so a table keyed some other way is skipped instead of
  failing with "Multiple primary key defined"; no `ALGORITHM` clause, so a MyISAM table (the stock migration makes
  `eqtime` MyISAM) takes the `COPY` it needs. Online-safe and applied with `world database:updates` like any expand
  entry.
- **The binary log volume** is a named Docker volume on the one NVMe until the second disk is fitted (4.28); a new
  named volume is owned by root, so the override's entrypoint gives it to `mysql` first.
- **Tick p99**: no tick percentile existed, so `zone/tick_stats.h` adds `p99_us` (a 16-per-octave histogram, at most
  6.25 % high) at the end of its `HS_TICK` line; `d5_9_fsync.sh ticks` summarises a window.

**What runs without a restart (the integrator).** In this order:

1. Install the slice's world, hs-control (and zone, for `p99_us`) builds.
2. `world database:updates` (custom 21-26; online, `LOCK=SHARED` for milliseconds per table).
3. `utils/db/d5_9_grants.sh --dry-run`, then `WORLD_BIN=... utils/db/d5_9_grants.sh` (grants, `hs_sealer`, its
   file and the repeatable audit result enum expansion); restart hs-control; `utils/db/d5_9_audit_grants.sh` in the
   server container; `hsctl audit verify` after 70 s.
4. The live fsync measurement: `utils/db/d5_9_fsync.sh compare` (sets `innodb_flush_log_at_trx_commit` 1 for the
   probe and puts it back) and a tick window at each setting (`set-flush`, `ticks`). Record the numbers below.
5. `utils/db/d5_9_db_settings.sh install <test-server dir>`: copies the files only.

**What the owner runs, in a window of their choosing** (MariaDB restarts; every process loses its connection for
30-60 s): `utils/db/d5_9_db_settings.sh restart <test-server dir>`, which recreates the `db` container and checks
every setting (`verify`). Then `d5_9_fsync.sh compare` once more for the binary log's share (`sync_binlog` 0 and 1).
Back out with `d5_9_db_settings.sh rollback <test-server dir>`.

**Measurements.** A scratch MariaDB 11.8 container on this machine's disk (not the test server; 300-500 single-row
commits, `d5_9_fsync.sh`): `innodb_flush_log_at_trx_commit=2` about 30-60 us a commit (p99 0.2-1.4 ms);
`=1` about 1.5 ms (p99 4-5 ms); `=1` with the binary log and `sync_binlog=1` about 3.4-4.3 ms (p99 8-17 ms). The live
numbers on the test server (commit latency and tick p99 before and after) are still to record here.

### 12.10 D5-14 as built

**Files.** `common/events/hs_event_summary.{h,cpp}` (the measure, the day accumulator, the store and the
summariser), `common/events/player_event_logs.{h,cpp}` (the defaults, the summariser step, the retention gate),
`world/cli/cli_events_summaries.cpp` (`world events:summaries --run | --check <day> | --day <day> | --last`), the
barter and alternate-currency sell logging in zone (below), custom migrations 27
(`hs_event_summaries`, expand) and 28 (the 90-day defaults, data), `hs_event_summaries` in `kLogs`
(`common/database/db_roles.cpp`), `utils/db/d5_14_summaries.sh` (the live test). Tests: `tests/event_summary_test.h`
and a `db_roles_test` case.

**The table** (logs schema): `day`, `character_id`, `event_type_id` (the primary key), `events`, `coin_in`,
`coin_out` (copper), `items_in`, `items_out` (item stacks, not charges), `summarised_at`. One row per day, character
and event type, for every event type (a count for most); plus one **marker row** a day, character 0 and type 0, with
the day's totals. The newest marker day is the **watermark**.

**What a detail row counts** (`hs::events::MeasureEvent`, from the character's side; missing keys count 0): trade
(logged for both characters with the same data; the row's character picks the side): each side's coin and item
entries; hand-in: the hand-in out, the return in; merchant buy and sell: one stack, the cost as coin unless an
alternate currency paid (a sale for an alternate currency is told by `alternate_currency_id`, or, in rows logged
before this build, which wrote 0 there, by a non-zero `player_currency_balance`: a coin sale logs 0); split money: coin
in; trader buy and sell: one stack, `total_cost`; barter: logged for the seller, and across zones for the buyer too,
with the same data, so the row's character against `buyer_id` and `seller_id` picks the side: the seller one stack
out, `total_cost` and the `trade_items` stacks in, the buyer the other way round; a failed (rolled back) barter, or
one logged before this build (no ids, its side unknown), is counted only; parcel send and retrieve: one stack, or `quantity` copper for a money
parcel (item 99990); guild tribute platinum: coin out; loot, ground spawn pickup, forage, fish, item creation, guild
bank withdrawal: one stack in; destroy, drop, guild bank deposit, guild tribute item: one stack out; parcel delete
(the prune routine): counted only. These 22 types are `hs::events::DetailedEventTypes()`: their default retention is
90 days.

**When.** World (or QueryServ with `Logging:PlayerEventsQSProcess`) steps the summariser from
`PlayerEventLogs::Process` (once a second): it looks for a due day at the first call and every 10 minutes, and then
reads 2,000 detail rows a call, so a large day never stalls the main loop. A day is due once `NOW() - 1 hour` (DB
clock) is past it, so a zone's last batch of the day is in. The day after the watermark with detail (days without any
are skipped) is read by primary key between its lowest and highest id, then replaced whole in one transaction
(`DELETE` of the day, `INSERT`s, the marker last). A backlog is worked through one day after another.

**The retention gate.** `ProcessRetentionTruncation` deletes only rows older than their retention **and** before the
day after the watermark (`hs::events::RetentionCondition`); with no watermark (or the table unreadable, logged as an
error) it deletes nothing. So after this build is installed, the first deletes wait until the backlog (up to the
stock 7 days still in detail) is summarised, a few minutes.

**What differs from the design above.**

- Every day is summarised once it is over, not "before the detail is deleted": the summaries are there to compare
  with the detail for 90 days (the live test), and deletion is gated on them instead.
- Summaries are per character and event type for **all** event types (a count for most), not only the item and
  money ones; coin and items are summed for the 22 detailed types.
- Items are counted in stacks (entries), not units: the detail has no reliable unit count (a stack's charges and a
  wand's charges look the same).
- The 90-day default is a **data** migration (29) that moves only settings rows still at the stock 7 days, so a
  value an operator chose stays; a new install gets 90 from `SetSettingsDefaults`. Run it with `world
  database:updates --phase data` (a release layout boots with expand only).
- The migration's check is `SHOW CREATE TABLE` of the bare name: unlike `SHOW TABLES LIKE`, it is qualified with the
  logs schema on a split server. While the table is missing the check logs one MySQL error (table does not exist).
- Zone logging changed for this (stock bugs the summaries would keep for good): `PlayerEvent::BarterTransaction`
  carries `buyer_id` and `seller_id` (the logging side's id is always set; both in the same-zone path), and
  `Handle_OP_AltCurrencySell` logs its real `alternate_currency_id` instead of 0. Install the zone with world.
- `world events:summaries --day <day>` summarises one day again, whole (`hs::events::ResummariseDay`), for a day at
  or before the watermark whose detail changed (the live test's seed). It refuses a day after the watermark (the
  summariser takes those in order, so the watermark never skips a day), a day not yet due, and a day that the
  smallest `retention_days` (with a day to spare) may have cut into, whose stored summary is then kept.
- **Known limits.** A detail row written more than an hour after its day ended (a zone's queue held that long) is
  not in that day's summary, and retention deletes it in time. A bazaar purchase delivered by parcel is logged as a
  parcel send on the buyer (zone/trading.cpp), so it counts as a stack out there. The first day summarised after
  install may be partial: the stock 7-day retention already deleted its start. Barter rows logged before this build
  are counted only (a cross-zone one is logged on both sides with no way to tell them apart).

**Grants.** `hs_event_summaries` was granted to the game user by D5-9 before it existed
(`hs::db::grants::ReservedLogsTables`); it stays there (harmless once it is in `kLogs`). Run
`utils/db/d5_9_grants.sh` again all the same, as for any release that adds a logs table.

**Live test (the integrator).** In order: install the slice's world and zone; `world database:updates` (custom 28,
expand) and `world database:updates --phase data` (custom 29); `utils/db/d5_9_grants.sh`; restart world (and the
zones); then `utils/db/d5_14_summaries.sh all` (after 01:00; world may keep running and will most likely have
summarised yesterday already): the schema check (table in the logs schema only, grants, 90-day rows), a seed of 15
labelled detail rows at noon yesterday (barter seller, buyer and failed rows and an old-style alternate-currency sale
among them), `world events:summaries --run` and `--day <yesterday>` (yesterday summarised again with the seed), and
the day checked three ways (C++ recomputation, an SQL recomputation with `JSON_VALUE` written from this section, the
marker against `COUNT(*)`), the seed's 11 rows against hand-worked values, then the seed removed, `--day` again, and
the day checked again. Also
`d5_14_summaries.sh check <day>` for any day of real play within the last 7 days, and world's log shows
`Event summaries: [<day>] summarised`.

---

## 13. Shared numbers, API and tables

### 13.1 ServerOPs and link ops (final; step5-plan.md section 1)

| Value | Name | Direction | Slice |
|---|---|---|---|
| 0x47B4 | `ServerOP_HsPeerHello` | every servertalk peer, both ways | D5-2a |
| 0x47B6 | `ServerOP_HsReloadGeneration` | world → zone hosts (wraps a reload with its generation) | D5-8 |

World handover uses W's `world.handover` op (W 3.6) on the `HsControl` link; this design adds no world opcode, and
0x47B5 stays free. The reload history is the runtime DB table `hs_reload_generations` (D5-8, 9.2).

`HsControl` JSON ops added: `deploy.request` (world → hs-control, from `#hotpatch`, with the account),
`deploy.status`, `release.caps` (hs-control → world: the capability intersection, 4.1), `caps.held` (world →
hs-control: per-bit count of live sessions, 4.1 rule 5). `HsNode` ops: section 6.3.

### 13.2 Locks and holds

| Lock or hold | Holder | Slice |
|---|---|---|
| `hs_deploys.active` unique key | the running deploy (7.2) | D5-6a |
| `hs_content_holds` row `deploy` | the deploy, from the segments phase to commit, when build hashes differ (4.5); taken and removed under a short `GET_LOCK('hs_content_publish', 10)` | D5-6b |
| world leader lock and epoch | W 3 | W5-1b, W5-2 |
| `GET_LOCK('hs_migrations', 600)` | every migration runner pass and `world database:updates --mark-stale` (5.2.1): two worlds booting, or a world and the deploy's `world database:updates`, never run one entry at once | D5-3a |

### 13.3 Tables

| Table | DB | Columns (main) | What | Made by |
|---|---|---|---|---|
| `hs_releases` | player | `sha` PK, `manifest` JSON, `added_at`, `verified_at`, `state` (`present`, `current`, `rollback`, `pruned`) | releases hs-control knows | expand migration |
| `hs_deploys` | player | `id` PK, `from_sha`, `to_sha`, `state` (`planned`, `running`, `paused`, `rolling_back`, `observing`, `committed`, `rolled_back`, `failed`), `active` (unique, NULL when finished), `options` JSON, `started_by`, `source`, `started_at`, `ended_at`, `gtid_before_expand`, `gtid_after_expand` | one row per deploy | expand migration |
| `hs_deploy_steps` | player | `deploy_id`, `seq`, `phase`, `target`, `state`, `started_at`, `ended_at`, `detail` JSON | every step, for resume and the GUI | expand migration |
| `hs_migrations_applied` | player | `set`, `version` (PK together), `phase`, `state` (`applied`, `stale`), `applied_at`, `release`, `gtid_after` | the applied set (5.2) | the runner, first thing |
| `hs_content_holds` | content | `name` PK, `reason`, `deploy_id`, `since` | publish holds (4.5) | expand migration |
| `hs_backup_runs` | player | `id`, `kind` (`stream`, `dump`, `archive`, `restore_test`), `state`, `pending` (unique), `requested_by`, `requested_at`, `started_at`, `ended_at`, `updated_at`, `ok`, `detail` JSON (12.3.1) | Database page, the backup container | expand migration (custom 27) |
| `hs_event_summaries` | logs | `day`, `character_id`, `event_type_id` (PK together), `events`, `coin_in`, `coin_out`, `items_in`, `items_out`, `summarised_at` | per-day event summaries, kept for good (12.10) | expand migration (custom 28, + `kLogs`) |
| `hs_reload_generations` | runtime | `generation` PK, `kind`, `kind_name`, `opt_param`, `sent_at`, `sent_by`, `zone`, `instance_id`, `repop_zones`, `payload` (9.3) | reload history (9.2) | expand migration (custom 37, + `kRuntime`) |
| `hs_holders`, `hs_counters` | player | W 2 | world leader, holders | W |

Every deploy action writes an `hs_audit_log` row (`deploy.start`, `deploy.pause`, `deploy.rollback`,
`deploy.commit`, `proc.restart`, `backup.restore_test`).

### 13.4 API (version 1, added)

| Method and path | Permission | What |
|---|---|---|
| `GET releases`, `GET releases/{sha}` | `deploy.read` | list, `release.json` |
| `POST releases/{sha}/verify` | `deploy.run` | re-check files and signature on every node |
| `POST deploys` `{sha, zones_only, one_way, cold_ok, drop_caps, dry_run}` | `deploy.run` | plan, or plan and start; returns the job id |
| `GET deploys`, `GET deploys/{id}` | `deploy.read` | state and steps; live on the WebSocket topic `deploy/<id>` |
| `POST deploys/{id}/pause|resume|rollback|commit|abort` | `deploy.run` (`rollback` also `deploy.rollback`) | |
| `GET metrics` | `cluster.read` | memory, tick times, replication lag |
| `GET backups`, `POST backups/run {kind, from}` | `backups.read`, `backups.run` | kinds `dump`, `archive`, `restore_test` (`from` `disk` or `lan`) |
| `GET processes` | `cluster.read` | hs-node process tables of every node (D5-4a) |
| `POST processes/{name}/start|stop|restart` | `cluster.manage` | through the node link (D5-4a) |
| `POST world/handover` | `cluster.manage` | W's `world.handover` with its result; `hsctl world handover` (D5-5) |

Cluster and host endpoints are H's (H 7.4: `GET cluster`, `hosts/{name}/drain`, permission `cluster.manage`). Roles: owner and admin get all of these; GM gets `cluster.read` and
`deploy.read`; content developer and read-only get `deploy.read`.

### 13.5 GUI pages (the plan's step 5 sections)

| Page | Shows | Actions |
|---|---|---|
| Deploy | releases, the running one, the plan's compatibility table, a running deploy's steps live, the publish hold | start, pause, resume, roll back, commit |
| Cluster (H's page, extended) | release per process, host pairs during a deploy | |
| Dashboard | players, zone tick p50/p99, memory per process, crash and core list, replication lag, last backup and restore test, alerts | |
| Database | backup runs, binlog archive lag, restore test results, migrations per release with their phase and applied state | run a dump, run a restore test |

### 13.6 Configuration (`hailstorm.json`)

```json
{ "deploy": { "keep_releases": 5, "keep_debug_days": 90, "allow_dev": false,
              "canary_minutes": 10, "parallel_pairs": 1, "parallel_moves": 2, "keep_r_hosts": false,
              "rollback_minutes": 30, "max_errors_per_min": 30, "migration_batch_rows": 5000,
              "release_key": "release.pub" },
  "node":   { "id": "m1-zonehost", "control": ["10.77.0.11:3011"], "ports": "7000-7049", "block": 25,
              "spare_blocks": 1, "hang_kill_ms": 3000, "crash_limit": 3, "crash_window_s": 300,
              "log_days": 14 },
  "database": { "migrate_at_boot": true,
                "content_reads": { "mode": "off", "credentials_file": "content-reads.json",
                                   "gtid_wait_ms": 5000, "gtid_poll_ms": 20 } } }
```

`database.content_reads` (D5-13, 12.7.1): zones only; `off`, `check` or `replica`.

Rules: `Deploy:HotpatchInGame` (bool), `Deploy:HotpatchMinStatus` (int, 255).

---

## 14. Risks

| Risk | Mitigation |
|---|---|
| Servertalk messages without size checks (about 310 of the 377 handlers) misread a peer's grown struct | the hello refuses out-of-range peers; the ABI check in CI; structs only grow |
| A migration's expand half is not really harmless (for example a `REPLACE` by the old build) | the linter and a generated `replaced_tables.txt`; the canary runs the old and new builds on the same tables for 10 minutes; D5-3b's live test |
| A backfill reads rows the old build changes afterwards | 5.1: old form is the source of truth until the full pass after the old build is gone; rollback marks data entries stale |
| Code-made DDL changes the schema mid-patch | 5.4: no DDL from ordinary processes in cluster mode; CI allowlist |
| Fsync per commit slows zones that still call the DB on their thread | measured in D5-9, again in D5-12 with step 5's own writes; `sync_binlog` relaxed first if needed |
| A deploy stuck half way (hs-control crash, a node lost) | every step recorded; the publish hold is a row; resume or roll back from the GUI; zones stay playable in either build |
| A world process booting disturbs running zones | R-W3; chaos case 10 |
| hs-node's crash stops its container | hs-node is small and rarely changed; upgrades are a re-exec that kills nothing (6.1); hs-control, which changes often, is an ordinary child; a zonehost container's zones are taken over (chaos case 7) |
| Two builds share one opcode file or segment layout | assets per release (3.1); layout hash (4.5) |
| Docker and a floating IP | checked in D5-15 before relying on it |
| Restores that don't work when needed | weekly automatic restore tests, a quarterly drill |
| Release signing key lost or leaked | it signs only release checksums; a new key is put in each supervisor's config; releases are rebuilt from git |
| Only one internal disk | owner question 4; the off-machine copy meanwhile |

---

## 15. Slices

A slice is ready when everything in "Needs" has merged. "Live" means a test on the test server at 192.0.2.10
(this machine), run by the integrator at merge. Sibling slice ids are `H5-`, `S5-`, `C5-`, `W5-` as in their
designs.

| Id | Delivers | Needs | Side | Tests |
|---|---|---|---|---|
| D5-1 (built) | Releases: `common/build_id.cmake` and `HS_BUILD_ID` in every binary (world's `Build()` too), `utils/release/hs-release` with submodules at their recorded revisions and vcpkg per manifest hash, `assets/` per release and the `PatchDir`/`OpcodeDir` override, `release.json`, `SHA256SUMS` and signature, debug split, retention script | - | server, tools | `release_manifest_test` (each field equals its constant); `hs-release` twice on one sha refused; a dirty tree refused without `--dev`; a release of a commit with a different submodule revision builds against that revision (checked in `release.json` and the build log). Live: build a release of the step 5 branch, point `runtime/bin` at `releases/<sha>/bin`, run the live smoke set unchanged; two releases whose `patch_RoF2.conf` differ (a test opcode renamed) run one zone each side by side, and each logs its own file |
| D5-2a (built) | Servertalk: `ServerOP_HsPeerHello`, `SERVERTALK_VERSION`/`MIN_PEER`, refusing out-of-range peers on all servertalk servers; `utils/scripts/struct_abi.py` in CI; R-H1 agreed with H | D5-1 | server, tools | `servertalk_hello_test` (in range, out of range both ways, no message before hello); ABI tool on step 4 vs step 5 (reports the known grown structs). Live: a zone of an older release refused with a clear log line; a release with `min_peer` one below runs beside the current one |
| D5-2b (built, 4.5.1) | Content registry per build: layout hash header and its CI check, zones check their own `BuildHash`, `current.<hash>`, `world content:build-segments`, `world content:retire-layout` | D5-1, D5-2a (the probe tool) | server | `content_registry_test` (a zone refuses another build's segments; per-build current; a field reorder with equal size changes the hash). Live: two releases with different `BuildHash` boot side by side from their own segments |
| D5-3a (built) | Migration runner: `phase`, `after_release`, `needs`, `hs_migrations_applied`, `CUSTOM_REQUIRED_EXPAND`, the always-on boot check, `migrate_at_boot` split from `auto_database_updates` | D5-1 | server | `database_update_test`: runs only the asked phases and skips the others (a pending contract doesn't block a later expand); contract refused before its release; **a release whose newest entry is a contract boots on a DB where only its expand entries ran**; data entries never block boot. Live: with `migrate_at_boot` off and the DB one expand entry behind, world and a zone both refuse to start with a log line naming the entry; with it on, world migrates and both start |
| D5-3b | Linter: `migration_lint.py`, generated `replaced_tables.txt` (multi-line, case-insensitive), `engine_ddl_lint.py` and `EnsureDdl` with check mode | D5-3a | server, tools | linter fixtures for each rule; the `raid_leaders` fixture; `EnsureDdl` in check mode fails boot on a missing column. Live: an expand migration adding a column to a table not in `replaced_tables.txt` is applied while the old release's zones run the live smoke set, which passes; with `migrate_at_boot` off, no process runs DDL at boot (general log shows none) |
| D5-4a (built, 6.6) | hs-node: process table, back-off, crash-loop stop, node link, pipe watchdog (SIGABRT then SIGKILL), crash record and tick page read, empty restart of crashed hosts, spare port blocks, re-exec upgrade, the processes API; hs-control's servertalk listener on port 3011 (THSC on 0x47B0-0x47B2) with the `HsNode` identity; drain timing | D5-1 | server | `hs_node_test` (back-off, crash window, 75/76 not counted, port leases with spare blocks, watchdog kill, crash record parsing, re-exec keeps children and their exit statuses). Live, in a scratch container beside the test server: start a plain zone under hs-node, `kill -STOP` it (aborted at 3 s), re-exec hs-node to a new build (the zone's pid unchanged), measure a 20-zone drain time once H5-6 is in |
| D5-4b (built, 6.7) | Test-server cutover: the container's main process becomes hs-node (hs-control, world, login, UCS, zone hosts as its children), every test-server configuration change of the cutover in one change: compose `command:`, Spire's launcher off (`spire.launcher_start: false`, `minZoneProcesses: 0`) in `test-server/runtime/eqemu_config.json` and `test-server/scripts/hst-setup`, `node.ports` 7000-7099 (all four blocks; no legacy processes remain), `world.leader.fence` true; documented way back (`docs/server/runbook-cutover.md`: the old command and config, restored by one script) | D5-4a, H5-6 | test server compose, docs | Live: kill world, login, ucs, a zone host, hs-control in turn; each comes back and nothing else restarts; a binary that exits at once stops after the crash-loop limit; exactly one process binds UDP 9000 and no Spire-launched zone process runs; a world exit 75 is restarted and not counted; the live smoke set passes; then the way-back script restores Spire and the smoke set passes again |
| D5-5 | **Built (8.5).** World restarts in deploys: R-W1 to R-W4 checked and wired (standby start through hs-node, ready wait, handover with result, UCS and login restart), `POST world/handover` and `hsctl world handover` | D5-2a, D5-4b, W5-1b, W5-3 | server | `world_restart_steps_test` (fake node link: order and timeouts). Live: during a playprobe session in a zone, handover through `hsctl` (under 5 s, probe keeps playing, a tell sent during it arrives or fails cleanly); also re-runs W5-1b's handover case (players in zones keep playing). Chaos case 10 (standby churn while zones boot) needs the harness and runs in D5-12 |
| D5-6a (built, 7.2.1) | Deploy plan and stage: `hs_releases`, `hs_deploys`, `hs_deploy_steps`, the compatibility table (4.7) incl. caps held and port blocks, host pairing, dry run, `release.caps` to world, API and `hsctl deploy plan` | D5-2b, D5-3a, D5-4a | server | `deploy_plan_test` (every row of 4.7; a full port pool refuses or sequences the patch; no T host above `max_zones`; one-way detection from per-section majors). Live: `hsctl deploy plan` between two releases shows the table; a dry run stages the release on every supervisor |
| D5-6b | Deploy phases through canary: expand, control, segments with the publish hold (its rollback retires T's layout, 4.5.1), canary, rollback before commit, resume | D5-6a, D5-5, H5-8, S5-17 (R-S1) | server | `deploy_resume_test` (restart at every phase up to canary). Live: canary moves a zone to T with two probes playing, then rollback; a publish during the hold is refused; **restart hs-control during the canary: the publish is still held**; checks whether a policy publish makes a registry version (4.5) |
| D5-6c | Roll, world, observe, commit: pairwise roll, automatic pause and rollback (7.4), data entries' full pass and `stale` marking, contract entries, prune, retiring R's content layout when it differs (4.5.1) | D5-6b | server | `deploy_resume_test` (all phases). Live: full deploy with two probes; rollback before commit; again and commit; a release that crashes a zone after 1 minute (pauses and moves back); a data entry with a row changed on R after its batch reads correctly on T after commit |
| D5-7 | **Built (Wave 18).** `#hotpatch` through the linked admin account and `deploy.run`, rules `Deploy:*`, GUI Deploy page and Dashboard tiles | D5-6c | server (GUI) | vitest for the pages; `gui.md` checklist section. Live: `#hotpatch status` and `#hotpatch <sha>` in game by a character whose linked admin has `deploy.run`; refused without a link, without the permission, and below the status. Also runs D5-12's chaos cases 11-12, which need D5-6c |
| D5-8 (**built**, 9.3) | Reload generations: numbering, `hs_reload_generations` in the runtime DB (migration plus its `kRuntime` entry in `common/database/db_roles.cpp` and databases.md, step5-plan.md 1.6), applied on landing and on reconnect | D5-5, S5-2 (state carries the generation, R-S3) | server | `reload_generation_test`; a `db_roles_test` case and a split-DB check that the table is created in `peq_runtime`. Live: `#reloadquests` sent while a zone moves; the quest change is live on the target host |
| D5-9 | DB settings now: `db-main` settings (12.2, `max_connections` 500 included), binlog volume, PKs on the keyless tables (expand migration), audit grants (revoke schema grant, per-table grants, privileged creation of `hs_audit_log`, `hs_sealer`); first measurement | D5-3b | test server compose, server | migration tests; `hs_audit_test` with the restricted user (insert works; update, delete, drop, alter refused; sealer updates only its columns); a test that every `kLogs` table has a grant. Live: tick p99 and commit latency of the live smoke set before and after, recorded in the slice's notes; `audit/verify` passes |
| D5-10 | Backup container: binlog stream, nightly dumps, a LAN copy (restic or rsync; no cloud, owner answer 4.28/4.29), `hs_backup_runs`, Database API (**built; live gate open** until D5-9's restart and the 24 h run on the test server, 12.3.1) | D5-9 | test server compose, tools | Live: stream running for 24 h with no gap (GTIDs continuous); a dump made; restic snapshot listed at the LAN target |
| D5-11 (built, 12.5.1; live test open) | Restore tests: `restore_test.sh`, weekly job, results on the Dashboard; `runbook-restore.md` | D5-10 | tools, docs | Live: a restore to 10 minutes ago passes all checks; a deliberately broken dump fails the check |
| D5-12 | Test harness: `test-server/cluster/` compose (networks lan, m1, m2; one control container; zonehost-a publishes 7000-7099, zonehost-b 7100-7199), `utils/cluster/chaos.sh` cases 1-10; the second fsync measurement (12.2) | D5-4b, D5-5, H5-7, S5-20, W5-4b, W5-5d | test server compose, tools | Live: chaos cases 1-10 (cases 11-12 need D5-6c, which lands in the same wave, so D5-7 runs them); tick p99 and commit latency with leases, heartbeats and `hs_zone_effects` running, recorded for owner question 3 |
| D5-13 (built, 12.7.1) | Content reads: the `content_db`-only user check; GTID wait after publish; replica support in config | D5-9 | server | Live: the check's log of refused queries is empty (or each one fixed); a publish read through a lagging replica (replication paused for 3 s) shows the new data after the wait |
| D5-14 (built, 12.10) | Logs: event summaries (`hs_event_summaries` in the logs DB: migration plus `kLogs` entry and databases.md line, step5-plan.md 1.6), 90-day defaults for item and money events | D5-9 | server | `event_summary_test`. Live: summaries for a day of the test server match the detail rows' totals |
| D5-15 | Several machines: the Docker publishing check (10.3) with W5-10's keepalived; zone host and control stacks on a second machine | D5-12, W5-10, a second machine | stacks | Live with two machines (or two VMs): pull the network of the leader machine; the address moves, login and world answer on it within 10 s |
| D5-16 | Semi-sync replica and automatic failover | D5-10, D5-15, owner question 9 | DB stack | Live: kill the primary under the probe loop; the replica is promoted; no committed trade missing |

**Order.** D5-1 first. Then D5-2a, D5-3a, D5-4a and D5-9's settings part in parallel (disjoint code: servertalk;
the migration runner; a new target; compose). D5-2b after D5-2a; D5-3b after D5-3a. D5-10 and D5-11 follow D5-9
and need nothing from the siblings, so database protection can be finished early. D5-4b waits for H5-6; D5-5 for
W5-1b and W5-3; D5-6b for H's release-aware hosts and S's planned move (S5-17). D5-12's cases 1-4 need S's takeover (S5-20).
step5-plan.md section 3 is the landing order across all five designs. D5-15
and D5-16 wait for a second machine.

---

## 16. Questions for the owner

1. **Who starts the game processes.** management.md's step 5 row says hs-control "starts, stops and supervises
   them". **Recommendation (taken in step5-plan.md, with zone-hosts.md 7.2):** hs-node is the parent in every
   container, hs-control is one of its children and commands it over the node link, and nothing adopts (6.1). hs-control
   is restarted by every deploy, so it should not be a parent; hs-node upgrades by re-exec, which kills nothing.
   management.md's row is read as "hs-control decides; hs-node does".
2. **The harness replaces the test server's single container** (`hailstorm-test`'s `server`) once D5-4b works,
   with the old compose file and the way-back script kept; or it runs beside it on other addresses.
   **Recommendation:** replace, so every later live test runs on the real layout. No second LAN address is needed:
   both worlds share the control container (W 11.2).
3. **Durability now:** `innodb_flush_log_at_trx_commit=1` and `sync_binlog=1` for the one MariaDB server (runtime
   data pays the same fsync as player data), with a separate relaxed runtime instance later; or split the runtime
   schema into its own instance now. **Recommendation:** strict now on the one server; decide the split on D5-12's
   measurement with step 5's own DB load (12.2), not D5-9's (the cross-role queries have to be split first either
   way).
4. **A second internal disk** for the binary log archive and backups. The machine has one internal NVMe; the other
   disk is a 29.7 GB removable one. **Recommendation:** add one (any SSD of 500 GB or more is enough at today's sizes);
   until then rely on the off-machine copy.
5. **Where the off-machine copy goes:** another machine on the LAN, a NAS, or a cloud bucket (restic supports
   S3-compatible storage, Backblaze B2 and SFTP), encrypted. **Recommendation:** a cloud bucket (survives a fire or
   theft at the site), and a LAN copy too if a second machine exists.
6. **`#hotpatch` in game.** It authorizes through the admin account linked to the game account and its `deploy.run`
   permission, like the Server Management window. Should it be on outside test servers? **Recommendation:** rule
   `Deploy:HotpatchInGame` on for the test server and off by default elsewhere; status 255 as an extra gate.
7. **Automatic rollback:** when a zone on the new build crashes during the canary or roll phases, the deploy moves
   the new-build zones back by itself; slower ticks or more errors only pause and alert. **Recommendation:** yes,
   as described.
8. **Release retention:** the last 5 releases plus anything running, debug info for 90 days (about 6.4 GB with debug
   info). **Recommendation:** as described.
9. **The failover tool for the player DB** when the second machine comes: MaxScale (MariaDB's own; its licence
   terms for production use have to be read first, not checked here), Orchestrator, or `replication-manager`.
   **Recommendation:** decide when the second machine is planned; nothing in step 5 depends on it.
10. **Content publishes wait during a hot patch that changes the content layout** (rare: only when `ItemData`, the
    spell struct or the segment format changes). The hold covers publishes, GM applies and imports
    that make a new registry version. Quest script saves, quest data edits and policy-only publishes can proceed.
    **Recommendation:** yes; the GUI shows "held by deploy N".
11. **Upstream EQEmu migrations (9xxx) count as offline** (a maintenance window) unless someone reviews one and marks
    it expand. **Recommendation:** yes; upstream merges are rare now.

S's question 6 (rollback across a state format major) and W's question 2 (login address list in the client) also
decide parts of this design (4.4, 8.3); step5-plan.md section 4 holds the merged list.

### Not verified here

- How Docker 29 publishes UDP ports on an address that is not yet on the host (10.3): tested in D5-15.
- D5-6b confirmed that a policy-only publish reuses the registry version (4.5).
- The fsync cost of strict durability on this NVMe, on today's load (D5-9, live run pending; a scratch measurement is
  in 12.9) and step 5's (D5-12).
- Which of the 12 keyless or unique-only tables exist in the live Hailstone Server schema (5.5): D5-9 checked the manifest
  and the dump; migrations 21-26 check each table and skip one that is gone or already keyed.
- The drain time of a full zone host, which sets `stop_grace_period` (6.2): measured in D5-4a.
- MaxScale's licence terms (question 9).
- keepalived inside a container with host networking on this distribution (D5-15).
