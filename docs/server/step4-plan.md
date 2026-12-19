# Step 4: shared numbers and landing order

Phase two step 4 is four designs written in parallel on top of the finished content feed
([content-feed.md](content-feed.md)):

| Prefix | Design | What |
|---|---|---|
| N | [hailstone-native.md](hailstone-native.md) | `hailstone.lua` features made native: policy, zone links, quest NPCs, settings, kits, group and guild invites |
| R | [content-registry.md](content-registry.md) | items, spells and AAs live on the server; the apply on a worker; history, undo, git export |
| Q | [quest-data.md](quest-data.md) | keyword conversations and turn-ins as data |
| M | [management.md](management.md) | hs-control, its API, accounts, audit, change sets, hsctl, the GUI |

This file is the list of record for every number the four share, and the one landing order. When a design and this
file differ, this file wins and the design is corrected.

**Status (wave 10):** every slice of waves 1-10 is built and merged on `phase2/step4-content-db`; wave 10 was M9 (the
quest data editors, live-tested) and N9 (this documentation). Section 6 lists each slice's state and what is left for the owner and for step 5.

## 1. Shared numbers

The Slice column of the tables below names the slice that built each number; every one of them is built (section 6
gives each slice's state).

### Content domains

One table in `common/content_feed.h` (built by N1). `DomainBit(d) = 1u << d`, so domains go up to 31.
`hs::content::kFirstServerDomain = 16`; `hs::content::ServerOnly(d)` is `d >= 16`. Server-only domains are journaled
and versioned like the others but never put in a transfer body.

| Number | Constant | Source | Fed | Owner | Slice |
|---|---|---|---|---|---|
| 1 | `kDomainStrings` | `db_str` | yes | content-feed.md | built |
| 2 | `kDomainSpells` | `spells_new` | yes | content-feed.md (server side moves to the registry in R3c) | built |
| 3 | `kDomainBaseData` | `base_data` | yes | content-feed.md | built |
| 4 | `kDomainSkillCaps` | `skill_caps` | yes | content-feed.md | built |
| 5 | `kDomainZones` | `zone` | yes | content-feed.md | built |
| 6 | `kDomainPolicy` | `hs_client_policy`, client form | yes | hailstone-native.md | N8a |
| 7 | `kDomainKitCategories` | `hs_fellowship_kit_categories` | yes | hailstone-native.md | N7a |
| 8-15 | | free for fed domains | | | |
| 16 | `kDomainItems` | `items` | no | content-registry.md | R3b (read, check), R3c (journaled) |
| 17 | `kDomainSpellServer` | `damageshieldtypes` | no | content-registry.md | R3b, R3c |
| 18 | `kDomainAaAbility` | `aa_ability` | no | content-registry.md | R5 |
| 19 | `kDomainAaRank` | `aa_ranks` | no | content-registry.md | R5 |
| 20 | `kDomainAaRankEffect` | `aa_rank_effects` | no | content-registry.md | R5 |
| 21 | `kDomainAaRankPrereq` | `aa_rank_prereqs` | no | content-registry.md | R5 |
| 22 | `kDomainQuests` | quest data drafts (canonical JSON) | no | quest-data.md | Q5 |
| 23 | `kDomainKits` | `hs_fellowship_kits` | no | hailstone-native.md | N7a |
| 24 | `kDomainPolicyServer` | `hs_client_policy`, server keys | no | hailstone-native.md | N8b |
| 25-31 | | free for server-only domains | | | |

Agreed rules for server-only rows (built in N1): `BuildBody` and `BodySize` skip them; `Restore` serves one whose
source hash equals the journal's and withholds one that differs; `MarkResend` never marks one. Each domain chooses
payload rows (23, 24) or hashed rows (16-21 hashed in SQL, 22 FNV-1a of canonical JSON; `Row.hashed` is R3b).

### Capability bits (`common/hailstone_protocol.h`, client `src/net/handshake_packets.h`)

| Bit | Name | Owner | Slice |
|---|---|---|---|
| 0 | `HAILSTONE_CAP_CONTENT_FEED` | content-feed.md | built |
| 1 | `HAILSTONE_CAP_POLICY` (policy from domain 6, `OP_HailstoneSession`) | hailstone-native.md | N8c |
| 2 | `HAILSTONE_CAP_LIVE_TABLES` (AA table reset) | content-registry.md | R5b |
| 3-31 | free (management.md's step 6 in-game tools take the next free bit) | | |

### Client opcodes (RoF2 `utils/patches/patch_RoF2.conf`, `common/emu_oplist.h`)

| Opcode | Name | Direction | Owner | Slice |
|---|---|---|---|---|
| 0x1430 / 0x1431 | Hailstone guild invite hello / answer | C→S / S→C | hailstone-native.md (native hello answered 0) | N3 |
| 0x1432 / 0x1433 | `OP_HailstoneSettingsRequest` / `OP_HailstoneSettings` | C→S / S→C | hailstone-native.md | N4 |
| 0x1434 / 0x1435 | file list and pieces | | `hailstone.lua` until "Patching at login" | - |
| 0x1436 / 0x1437 | `OP_HsQuestNpcsRequest` / `OP_HsQuestNpcs` | C→S / S→C | hailstone-native.md | N5 |
| 0x1438 / 0x1439 | `OP_HsZoneLinksRequest` / `OP_HsZoneLinks` | C→S / S→C | hailstone-native.md | N6 |
| 0x143a / 0x143b | `OP_HailstoneManagementRequest` / `OP_HailstoneManagement` (Server Management window) | C→Z / Z→C | hailstone-native.md: answered natively through world and hs-control (owner's answer 6); `hailstone.lua` on stock servers | N8c |
| 0x143c / 0x143d | group and pet vitals | | `hailstone.lua` until interest levels | - |
| 0x143e | `OP_HailstoneAddonMessage` | both | addons.md | built |
| 0x143f | `OP_HailstoneHandshake` | both | content-feed.md | built |
| 0x1440 / 0x1441 | `OP_HailstoneContentRequest` / `OP_HailstoneContent` | C→S / S→C | content-feed.md | built |
| 0x1442 | `OP_HailstoneSession` | S→C | hailstone-native.md (check against the client's RoF2 dispatch table) | N8c |
| 0x2a50 | `OP_GroupCancelInvite` (was the unused name `OP_CancelInvite`) | both | hailstone-native.md | N2 |

`OP_HailstoneContent` kinds: 1 piece, 2 notice, 3 restart, 4 current (built); **5 reset** (content-registry.md, R5b; server built).

### ServerOPs (`common/servertalk.h`)

| Value | Name | Direction | Owner | Slice |
|---|---|---|---|---|
| 0x47A0 | `ServerOP_HousingGuildRelay` | | phase one | built |
| 0x47A1 | `ServerOP_HailstoneAddon` | zone↔world | addons.md | built |
| 0x47A2-0x47A5 | `ServerOP_HailstoneContentApply`, `...Version`, `...Request`, `...Reply` | | content-feed.md | built |
| 0x47A6 | `ServerOP_HailstoneContentTaken` | zone→world | content-registry.md | R3c |
| 0x47A7 | `ServerOP_HailstoneGuildInvite` | both | hailstone-native.md | N3 |
| 0x47A8 | `ServerOP_HailstoneManagement` | zone↔world | hailstone-native.md | N8c |
| 0x47A9-0x47AF | free | | | |
| 0x47B0 | `ServerOP_HsControlRequest` | hs-control→world | management.md | M3 |
| 0x47B1 | `ServerOP_HsControlReply` | world→hs-control | management.md | M3 |
| 0x47B2 | `ServerOP_HsControlEvent` | world→hs-control | management.md | M3 |
| 0x47B3 | `ServerOP_HsContentInvalidate` | world→zones | management.md | M4a |

Grown structs (world and zones restart together, as content-feed.md already requires):
`ServerHailstoneContentApply_Struct` (R3a/R6 actions, R6 `only`), `ServerOP_HailstoneContentVersion` + `u64
build_hash` (R3c).

### Migrations and tables

Rule: **content tables seeded with game data are custom migrations** (`database_update_manifest_custom.h`,
`content_schema_update = true`); **engine tables and columns are made by their owning code when missing** (as
`hs_content_feed` and `quest_scripts` are today). Custom migration numbers are assigned at merge, in landing order
(the runner applies entries above `custom_version` in order); the numbers below assume N7a merges before N8a.

| Migration | What | Slice |
|---|---|---|
| 14 | `hs_fellowship_kit_categories`, `hs_fellowship_kits` with the 54 seed kits | N7a |
| 15 | `hs_client_policy` | N8a |

| Engine table or column | DB | Made by | Slice |
|---|---|---|---|
| `quest_scripts.handlers` | content | `ScriptStore::EnsureTable` | N5 |
| `quest_scripts.data_name` (adding it also NULLs `handlers`, forcing one rescan) | content | `ScriptStore::EnsureTable` | Q6 |
| `hs_content_meta` + `applied_by`, `registry_version`, `build_hash`; `hs_content_versions`; `hs_content_history` | content | `Feed::EnsureTables` | R3c (versions), R6 (history) |
| `hs_quest`, `hs_quest_rule`, `hs_quest_keyword`, `hs_quest_handin`, `hs_quest_cond`, `hs_quest_action` | content | `quest_data_store` | Q1 |
| `hs_quest_published` | content | quest data domain handler | Q5 |
| `hs_admin_accounts`, `hs_admin_tokens` | player | hs-control | M2 |
| `hs_admin_sessions` (in `kRuntime`) | runtime | hs-control | M2 |
| `hs_audit_log` (in `kLogs`) | logs | `common/hs_audit` | M2 |
| `hs_change_sets`, `hs_change_set_rows` | content | hs-control | M4b |

`hs_content_versions.kind`: 1 apply, 2 boot, 3 undo, 4 rollback, 5 import, 6 hs-control publish.

`quest_scripts` server-maintained columns (left out of management.md's `base_hash`, set by a publish):
`checksum`, `attach`, `attach_sum`, `handlers`, `data_name`, `updated_at`, `updated_by`.

### Magics

`HSCQ` 0x51435348, `HSCF` 0x46435348, `HSCB` 0x42435348 (feed, built); `HSRG` 0x47525348 (segments, R1); `HSSS`
0x53535348 (session, N8c); `NMSP` 0x50534d4e (settings, N4); `HSZL` 0x4c5a5348 (N6); `HSQN` 0x4e515348 (N5); `THSC`
0x43534854 (hs-control envelope, M3); `HSCI` 0x49435348 (invalidate, M4a). All distinct.

### Rules

| Rule | Owner | Slice |
|---|---|---|
| `RULE_CATEGORY(Content)`: `RegistryCompactPercent`, `ItemRefreshPerTick`, `ZoneAckSeconds`, `ZoneRetrySeconds`, `SegmentKeepMinutes`, `HistoryDays`, `AutoExport` | content-registry.md | R3b (category), each with the slice that uses it |
| `World:HailstoneGroupVitals` | hailstone-native.md | N4 |
| `Zone:HailstoneQuestNpcs` | hailstone-native.md | N5 |
| `Zone:HailstoneZoneLinks` | hailstone-native.md | N6 |
| `Group:InvitesPerMinute` | hailstone-native.md | N2 |
| `Guild:InviteAcrossZones`, `Guild:InviteTargetsPerMinute` | hailstone-native.md | N3 |

### Locks, commands, config

- `GET_LOCK('hs_content_publish', ...)`: taken by world's Applier (R3a; timeout 0 for the GM command and hs-control, 60 s at boot),
  hs-control's publish (M4b, 10 s), `quest-data:put` (Q9), `policy:import` (N8a), `content:import` (R8).
- `GET_LOCK('hs_control_instance', 0)`: hs-control's single instance (M1).
- `#content apply [note]`, `check`, `check all`, `status`, `undo`, `rollback`, `history`, `verify` (content-registry.md;
  quest-data.md and hailstone-native.md add no arguments; selective `apply only` if approved, R6).
- World CLI: `quests:import/export` (built; Q1 adds `quest_data/`), `quest-data:*` (Q2, Q9), `policy:import/export`
  (N8a), `content:export/import` (R8).
- Git: the quests repository is committed to by hs-control (M4c) and `quests:export`; the content export
  (`content.export_dir`, R8) must be a separate repository.

### Shared interfaces and their one owner

| Interface | Owner slice | Used by |
|---|---|---|
| Domain table, `ServerOnly`, `BuildBody`/`BodySize` skip, server-only `Restore`/`MarkResend` rule | N1 | everyone |
| `common/content_domains` (`DomainHandler`: `read`, `validate`, `write`, `restore`, `status`) | N1 | N7a, N8a, N8b, Q5, Q7, R6 (restore dispatch), M4b (through `RunApply`) |
| Zone `hs::content::zone::OnDomainChanged`, `kEveryDomain` covering every known domain | N1 (call site moved to the swap in R3c) | N6, N7a, N8b |
| `Plan(force_bump)`, `WriteJournalBody`, `BuildTransfer`, `RunApply` (kinds apply, check, boot, undo, rollback, import-apply, publish, adopt), `Feed::Adopt(ApplyOutput&&)`, `WorldContentFeed::AdoptJournal()`, the Applier and its publish lock, `SetAuditSink` | R3a | M3, M4a, M4b, Q5 |
| `Row.hashed` | R3b | Q5 |
| Zone prepare/swap pairs at `SwapIfPrepared`, `ServerOP_HailstoneContentTaken` | R3c | Q6 |
| History, `restore` dispatch, rollback | R6 | Q7, N (restore hooks) |
| `common/hs_audit` | M2 | M3 (sink), Q9, N8a, R8 |
| `TableInfo` with `document` hooks | M6 | Q9 |
| `ScriptStore::Handlers`, `HandlersOf`, stale-on-NULL | N5 | Q6 (`data_name`), M4b (publish sets them) |
| Playprobe verbs (all four designs) | N0 | every live test |

## 2. Conflicts found and how they were fixed

| # | Conflict | Fix |
|---|---|---|
| 1 | Capability bit 1 claimed twice: policy (native) and AA table reset (registry) | Policy keeps bit 1; registry moves to bit 2 |
| 2 | ServerOP 0x47A6 | Registry keeps 0x47A6 (`ContentTaken`); native's guild invite is 0x47A7; recorded in all three docs that list ServerOPs |
| 3 | Domain numbers: quest data at 16 collided with items; native 6/7/23/24 not in the registry's table; two names for the first server domain | One table in `common/content_feed.h` (above), quests 22, `kFirstServerDomain`; registry section 5 points at it |
| 4 | `Restore`/`MarkResend` for server-only rows: registry withheld changed rows, quest-data said "neither withholds nor marks", native relied on withholding | One rule: withhold like any row, never mark `resend` (N1) |
| 5 | Who builds `BuildBody` skip and the domain table (native 1, registry 3b, quest-data 5 all claimed it) | N1 only |
| 6 | `DomainHandler` interface defined by quest-data Q5, but native's domains needed the same hooks earlier and edited `ReadSource` directly | N1 builds the interface; every non-registry domain registers a handler; nobody else edits `ReadSource` for them |
| 7 | Two different `Feed::Adopt`s (registry: adopt an `ApplyOutput` on the main thread; management: re-read a journal on the main thread), and `WriteJournal(own_transaction)` vs `WriteJournalBody`, and `force_bump` in management 4a | All `content_feed`/`content_apply` refactors are R3a: one `Feed::Adopt(ApplyOutput&&)`; adopting another process's journal is `RunApply` kind `adopt` on the worker; hs-control uses kind `publish` in its own transaction; `force_bump` is R3a's. Management 4a keeps only the zone invalidation and `content.published` |
| 8 | Change set definition: registry "tables vs journal", management drafts as staging | Both docs now say drafts are a layer above; a publish writes the draft then runs `RunApply` kind `publish`; selective apply, if approved, narrows a publish to its keys |
| 9 | Who builds registry segments for an hs-control publish (management said "world or zones", registry had only world's own apply) | World, in the `adopt` kind (R3c); withheld rows from history (R6); before R6 world reports "needs an apply" |
| 10 | Audit hook: registry sink on the main thread after commit; management wanted audit in the same transaction | Sink built in R3a, called on the worker inside the journal transaction, may fail the apply; M3 plugs `hs_audit` in; adopt writes none (hs-control did); CLI writers (`quest-data:put`, `policy:import`, `content:import`) audit their own |
| 11 | Publish lock: management put it on world's main thread in `WorldContentFeed::Apply`; registry had its own "one apply at a time" | The lock lives in R3a's Applier; M3 no longer adds it; all content writers take it |
| 12 | Migration numbering and method: native used migrations (incl. a column on `quest_scripts`), registry and quest-data used create-when-missing | Rule above; only the two seeded tables are migrations (14, 15); `handlers` and `data_name` via `ScriptStore::EnsureTable` |
| 13 | `quest_scripts.data_name` built in quest-data slice 6 but native said "slice 9"; NULL `data_name` is valid so the stale rule could not refill it | Native points at Q6 (column) and Q10 (flags); adding the column NULLs `handlers` for one rescan; Q6 depends on N5 |
| 14 | New `quest_scripts` columns would break management's conflict hash and publish | `handlers`, `data_name` are server-maintained; the publish sets them |
| 15 | Native zones re-reading kit and policy tables could take unvalidated edits; "ask world's served row" was undecided and impossible (server-only rows never travel in transfers) | Zones re-read and accept only rows whose hash equals the journal's; otherwise keep the old data |
| 16 | Zone-side timing: registry swaps at a tick boundary, quest data swaps there, native reloaded kits in `HandleVersion` | N1 hooks run in `Reload` until R3c, then at the swap; quest data registers a prepare/swap pair (R3c) |
| 17 | Registry's retirement reference lists lacked kits and quest data; quest data treated deleted items as missing | Lists extended; retired ids count as missing for anything handed out new |
| 18 | Rollback needs every journaled domain restorable; native had no restore; policy is two domains from one table | Native restore hooks (6 owns the whole table, 24 none); registry refuses rollback for a domain without one |
| 19 | Content git export omitted native tables, could share the quests repository with hs-control's commits | Native tables added; export must be its own repository; adopt also exports |
| 20 | Management said editors are out of step 4; quest-data designs their contract in step 4 | Q9 contract in step 4; GUI editors are new slice M9 (owner's choice) |
| 21 | Management said "the zone drops 0x143a" as fact; native made it an owner's choice; native 8c needed management 6b first | Management defers to the choice; N8c depends on M6b when 0x143a is dropped |
| 22 | Management 6b expected `expect-content-*` verbs and refused unknown policy keys; native's verbs are `expect-policy`/`expect-rule` and unknown keys warn | Management test fixed to native's verbs and warning rule |
| 23 | Probe verbs in four places, all in one client file | One client tools slice, N0, after one approval |
| 24 | hs-control's `hs_client_policy` live effect named only domain 6; kits had no editor; items and AAs "editable later" without a path | Domains 6 and 24; Fellowship tables added to M6; items editable from R3c, AAs from R5 |
| 25 | Dependency gaps: quest-data Q5 said "registry slice 3" (needs R3b), Q6 needed R3c and N5, Q3 needed Q2, Q9 named no management slice | Dependencies made exact in every slice table |

## 3. Landing order

A slice is ready when everything in "Needs" has merged. Slices in one wave touch disjoint code and can be built at
the same time in separate git worktrees (`git worktree add ../step4-<id> -b phase2/step4-<id>`), each branched from
the merged result of the previous waves. Client slices are on hailstone-client branches and need the owner's
approval first.

**Append-only hot spots.** Parallel slices add lines to the same lists in `common/ruletypes.h`, `common/emu_oplist.h`,
`utils/patches/patch_RoF2.conf`, `common/servertalk.h`, `common/CMakeLists.txt`, `tests/main.cpp`,
`tests/CMakeLists.txt`, `database_update_manifest_custom.h`, `zone/client_packet.cpp`'s opcode maps and
`zone/gm_commands/content.cpp`'s usage text. These are line additions, not shared logic: the second slice to merge
rebases. Migration numbers are fixed at merge.

**Deploy groups.** N2-N6 take opcodes away from `hailstone.lua` the moment they are mapped: build them in parallel,
deploy them together with the script still loaded for files and vitals.

### Wave 1

| Id | Delivers | Needs | Side | Tests |
|---|---|---|---|---|
| N0 | Every step 4 playprobe verb: native's table, registry's `expect-item-*`, `mark-stat`/`expect-stat-delta`, `expect-aa-cost`, `expect-no-aa`; management's `expect-merchant-item`, `expect-npc-name` and quest-data's money verb if approved | owner approval | client (tools) | client tools build; each verb used by its slice's live test |
| N1 | Domain table, `ServerOnly`, `BuildBody`/`BodySize` skip, server-only `Restore`/`MarkResend` rule, `common/content_domains`, zone `OnDomainChanged`, `kEveryDomain`, databases.md table | - | server | `content_feed_test`: server-only rows absent from full and delta bodies but move the version; `Restore` serves an unchanged and withholds a changed server-only row; `MarkResend` skips them; a registered handler's `read` and `validate` are called and its errors refuse the apply. Live: feed smoke unchanged |
| N2 | Group: `InviteBook`, `DeliverGroupInvite`, rate limit, `OP_GroupCancelInvite`, GroupFollow check | - | server | `group_invite_test`; live `group_decline_a/b.quest` |
| N3 | Guild: accept tied to the recorded invite and rank, rank bound, `GuildInviteTable`, world relay 0x47A7, 0x1430 answered 0 | - | server | `guild_invite_test`; live `guild_accept_forge.quest`, `guild_invite_a/b.quest` |
| N4 | Native 0x1432/0x1433 settings, `World:HailstoneGroupVitals` | - | server | live `settings.quest` with the script removed |
| R1 | `common/content_registry`, `SegmentWriter` (no wiring) | - | server | `content_registry_test`: Header, ItemOverlay, SpellIndex, ChangedSince, Pin, Manifest |
| Q1 | Quest draft tables, canonical JSON, `WriteDraft`/`DeleteDraft`, `quest_data/` in `quests:export/import` | - | server | `quest_data_store_test`: byte-identical round trip, canonical order, failed import changes nothing |
| Q2 | Compiler, validation, kind registry, `quest-data:check/show/schema/get`, `common/perl_regex` | - | server | `quest_data_compile_test` (golden output, each error and warning, limits, escaping); `perl_regex_test` |
| M1 | hs-control skeleton: target, config, loopback listener, instance lock, router, Host/Origin checks, static files, `GET health` | - | server (new process) | `hs_control_http_test`; live curl checks, second instance refused |

### Wave 2

| Id | Delivers | Needs | Side | Tests |
|---|---|---|---|---|
| N5 | Quest NPCs: `quest_scripts.handlers` (`EnsureTable`), stale-on-NULL, 0x1436/0x1437 | N4 | server | `script_store_test` (`Handlers`, `IsStale`), `quest_npcs_test`; live `quest_npcs.quest` |
| N6 | Zone links: `Filter`, zone builder, rebuild hooks, 0x1438/0x1439 | N4 | server | `zone_links_test`; live `zone_links.quest` |
| N7a | Kit tables (migration 14), domain handlers 7 and 23, zone hook loads kits with the journal hash check | N1 | server | `fellowship_kits_test`, `content_feed_test` (7 and 23 validators); live `kits.quest` |
| N8a | `hs_client_policy` (migration 15), `hs::policy` validator and fixtures, domain handler 6, `policy:import/export` | N1 | server | `client_policy_test` with `tests/fixtures/policy/`; live `policy.quest` |
| R2 | World builds the bases at boot, everything reads through the registry, `SpellTable` with the zone overlay, `shared_memory` retired | R1 | server | BuildItem, BuildSpell, BaseImage, SpellOverlay; live boot from scratch, quest tests, feed smoke |
| R3a | The apply split: `RunApply` (all kinds incl. `publish` and `adopt`), `Feed::Adopt`, `BuildTransfer`, `WriteJournalBody`, `Plan(force_bump)`, the Applier with the publish lock, `AdoptJournal`, `SetAuditSink` | N1 | server | ApplySplit, JournalBody, ForceBump, Adopt, PublishKind, AuditSink; live feed smoke, login during an apply, lock held → "being published" |
| Q3 | Engine `hs_quest_data.lua` and runner support | Q2 | server, runner | `quest_data_engine_test`; runner fixtures with `qtest.py smoke` |
| M2 | Accounts, Argon2id pool, TOTP, sessions, roles, tokens, `common/hs_audit`, sealer, `hsctl login/whoami/audit/admin/token` | M1 | server | `hs_control_auth_test`, `hs_audit_test`; live `auth.sh` |

### Wave 3

| Id | Delivers | Needs | Side | Tests |
|---|---|---|---|---|
| N7c | C2: kit categories from domain 7, live | N7a | client | client `content_feed_test` (domain 7, serial); live `kits.quest` 7c part |
| N8b | Domain handler 24, `ServerPolicy`, `IsHailstoneBuildAdmitted`, `LogoutAllowed` | N8a | server | `client_policy_test` (`RenderServer`, `ParseBuild`); `content_feed_test` (24 served and withheld); live `min_build.sql`, `camp_forge_a/b.quest` |
| R3b | Domains 16 and 17 read and hashed, `Row.hashed`, item and spell validation, retirement rules, `#content check [all]`, `RULE_CATEGORY(Content)` | R3a | server | ServerDomain (hashed), HashedRow, ItemColumns, ItemColumnKinds, ItemWire, ItemValidate, SpellValidate, RetireReference, BaselineWarn; live `#content check all`, `refuse.sql` |
| Q4 | `lua2data.py`, report mode, `qtest.py diff` / `record-lua` | Q3 | tools | converter fixtures; `--write` then `diff` shows 0 differences; Tillin converts |
| M3 | World link: `HsControl` identity, 0x47B0-0x47B2, `hello`, `content.apply/status`, `quests.reload`, events; `hs_audit` in the registry's audit sink | M2, R3a | server | `hs_control_protocol_test`; live `feed_via_control.sh`, `busy.sh` |

### Wave 4

| Id | Delivers | Needs | Side | Tests |
|---|---|---|---|---|
| R3c | Segments, journaling of 16 and 17, boot rules, zone `Prepare`/`SwapIfPrepared`, zone hooks moved to the swap, 0x47A6 acks and resends, segments in `adopt`, interim spell rule | R2, R3b | server | Compact, BootRule, Ack; live `server_edit.quest`, `server_restore.quest`, restart reuses segments |
| Q5 | Domain 22 handler: read, validate (compile), write `hs_quest_published` with reconcile, status drift (built; adds N1's optional `drift` and `moved` hooks, quest-data.md 11.4) | Q2, N1, R3b | server | `content_feed_test` domain 22 cases (never in bodies, written in the journal transaction, invalid quest refuses, boot still serves, drift repaired) |
| M4a | `ServerOP_HsContentInvalidate` (world and zone merge), `content.published` calling `AdoptJournal`, `ProcessReload(announce)` | M3, R3a | server | `hs_content_invalidate_test`, `content.published` merge; live feed smoke |

### Wave 5

| Id | Delivers | Needs | Side | Tests |
|---|---|---|---|---|
| R4 | Items in play follow: `RefreshItemData`, inventory walks, per-client queue, cursor rule, stat updates, trade cancel | R3c | server | RefreshItemData, CursorRefresh; live `items_live.quest`, `cursor_live.quest` |
| R6 | History, baseline, retention, undo, rollback, `history`, `restore` dispatch (incl. native and quest hooks), boot and adopt rebuild from history, selective apply if approved | R3c | server | History, RollbackPlan, Retention, BootRebuild, SelectiveApply; live `rollback.quest` |
| Q6 | Zone: `quest.data`, `quest_scripts.data_name`, batch load, prepare/swap pair at the registry swap, `#questdata` (built, quest-data.md 11.5) | Q3, Q5, R3c, N5 | server | `quest_data_zone_test`, `script_store_test` (`data_name`); live `data_v1/v2/bad.quest` |
| M4b | Quest change sets and publish (`RunApply` kind `publish`), `hs_change_sets`, merged delivery, Lua and header checks, `changesets`/`quests` endpoints, `hsctl quests/cs` | M4a, R3a | server | `content_changes_test`, `quest_check_test`; live `quest_live.sh`, `delivery.sh` |

### Wave 6

| Id | Delivers | Needs | Side | Tests |
|---|---|---|---|---|
| R5 | AAs: domains 18-21, AA file, `BuildAlternateAdvancement`, swap, per-ability resends, `#reload aa` removed | R4 | server | AaFile, AaValidate, AaBuild, AaResend; live `aa_live.quest` |
| R7 | Running buffs keep their spell data (`BuffSpell` at the buff sites, lint) — only with the owner's option A | R3c | server | RetiredSpell, BuffSpellLint; live `buff_keep.quest` |
| R8 | `content:export/import`, auto-export after apply and adopt, own repository | R6 | server | ExportFormat, Import, GitArgv; live export → import → "unchanged" |
| Q7 | Quest history, undo, rollback (`restore`) — built (quest-data.md 11.6) | Q5, R6 | server | domain-22 history and rollback cases (`content_history_test.h`); live `data_undo.quest`, `data_redo.quest` in `data_live.sh` |
| Q10 | Find window flags from quest data (`DataFlags`) | Q6, N5 | server | live `expect-quest-npc Captain_Tillin 3` with Tillin converted |
| M4c | Quests git export and history from hs-control | M4b | server | `quest_git_test`; live `hsctl quests log` |
| M6 | Content change sets: descriptors (with `document` hooks), validation, references, NPC and spawn group invalidation, repop option, Fellowship tables, `content` endpoints, revert | M4b, N7a | server | `content_changes_test` additions; live `content_live.sh` |

R5 and R7 both touch zone code but disjoint files (AA code vs buff sites); R7 removes R3c's interim spell rule.

### Wave 7

| Id | Delivers | Needs | Side | Tests |
|---|---|---|---|---|
| R5b | AA table reset: capability bit 2, `OP_HailstoneContent` kind 5 — only with the owner's approval | R5 | server + client | `expect-no-aa` after disabling an ability; stock smoke on hts-server |
| M5 | Quest tests from hs-control (overlay, `qtest.py` jobs), runner shipped; Spire quest hot reload off | M4c | server | summary parser; live `hsctl quests test` pass, fail, 403 |
| M6b | Client policy descriptor, `GET policy`, policy validation in the publish | M6, N8a | server | policy change set cases (unknown key warns, bad value refused, 16 KiB); live `policy_live.sh` with `expect-policy` |
| Q8 | Bulk conversion of the test server's quests, by zone | Q4, Q6, Q10 | quests repo | per batch: `qtest.py diff` 0, `check` passes, `quest-data:check` clean, smoke quests |
| Q9 | Editor contract: `quest-data:put` with `base_hash` and audit, `hs_quest` document descriptor, stable schema | Q1, Q5, M2, M6 | server | CLI tests (stale hash refused, round trip, audit in the same transaction, mixed change set all or nothing) |

### Wave 8

| Id | Delivers | Needs | Side | Tests |
|---|---|---|---|---|
| M7 | GUI part one: offline build, login and TOTP, Status, Quests, Audit, Account, Tokens; the server-side WebSocket job stream (`jobs/<id>` topic, moved here from M5, which ships polling with `GET jobs/{id}?after=N`) | M2, M4b, M4c, M5 | server (GUI) | vitest (`api.ts`, `session.ts`, `ws.ts`), `svelte-check`, route coverage; `gui.md` checklist; a unit test of the job stream (output from a byte offset, finished state) |
| N8c | Bit 1, `OP_HailstoneSession` 0x1442, 0x143a per the owner's choice, C1 | N4, N8a; M6b if 0x143a is dropped | server + client | client `session_packets_test`, `content_feed_test` (domain 6, file fallback); live `policy.quest` with C1, status held after 90 s; stock smoke on hts-server |
| W7F | Wave 7 loose ends: `data_live.sh`/`data_npcs.sh` and the smokes on the fully converted server, the test character's state; fixed: client `GetItemAt`/`GetAugmentAt` in Lua, death and resurrection experience above level 89 (quest-data.md 11.9) | Q8 | server | `death_exp_test`, `lua_client_api_test`; live `w7f_verify.sh` |

If the owner keeps 0x143a with the script, N8c does not need M6b and can move up to wave 4.

### Wave 9

| Id | Delivers | Needs | Side | Tests |
|---|---|---|---|---|
| M8 | GUI part two: Content pages, Policy page, change set page, Admins | M6, M6b, M7 | server (GUI) | vitest (row form, diff view); `gui.md` content checklist |

### Wave 10

| Id | Delivers | Needs | Side | Tests |
|---|---|---|---|---|
| M9 | GUI quest data editors (conversation, turn-in) — owner's choice: here or step 5 | M8, Q9 | server (GUI) | vitest (form model round trip, byte counter, dead links); `gui.md` |
| N9 | Docs: content-feed.md domains, design statuses, hailstone-client `server/README.md` note | all | docs | - |

Every wave also reruns the existing `utils/content_feed/smoke`, `utils/quests/smoke` and `utils/addons/smoke` quests.

## 4. Owner's choices, merged

Recommendations are the designs' own (marked "no recommendation" where a design leaves it open).

**Client changes (each needs approval before it is made)**

1. **C1** (native N8c): capability bit 1, policy from feed domain 6 with the file as fallback, `OP_HailstoneSession`
   0x1442, account status that does not expire. Recommended: approve.
2. **C2** (native N7c): Fellowship categories from domain 7. Recommended: approve.
3. **AA table reset** (registry R5b): capability bit 2 and content kind 5. Without it a disabled or hidden AA stays
   visible until relog. Recommended (proposed by the registry): approve.
4. **Playprobe verbs** (N0, test tool only): native's verbs, the registry's item/stat/AA verbs, management's
   `expect-merchant-item` and `expect-npc-name`, quest-data's money verb. Recommended: approve all, one branch.

**Numbers and process**

5. **Confirm this file's shared numbers** (quests 22; policy bit 1, AA reset bit 2; 0x47A6/0x47A7; migrations only for
   the seeded kit and policy tables). Recommended: confirm.

**hailstone-native.md**

6. **0x143a in step 4**: drop it with C1 and use the GUI Policy page and `policy:import` (recommended), or leave the
   script's in-game editor until step 6.
7. **Kit category ids**: keep RoF2's 1/6/7 (recommended), or renumber to live's 1/2 plus a Buffs id.
8. **`min_build`**: applies at the next login only (recommended), or also disconnects players below it.
9. **Group and guild fixes in step 4** (no `RemoveFromGroup` on a decline; follows and guild accepts need a recorded
   invite; no rank 1 or above the inviter's): recommended yes.
10. **Early logout becomes linkdead** unless the camp finished, GM, or fast camp out of combat: recommended.
11. **Quest NPC and zone link switches** as rules (recommended) or as policy keys.
12. **Group vitals**: a rule matching the script until interest levels (recommended), or port the handler now.
13. **`content_flags` to the content role now**: no recommendation (the plan treats it as content).

**content-registry.md**

14. **Deletes are retirements**; real removal waits for the management purge tool; journaled AAs can only be
    disabled. Recommended: accept.
15. **Running buffs**: (A) keep their spell data (R7, the plan's rule, the largest slice) or (B) use the new data with
    bonuses recalculated (R3c's interim rule; drops R7). The design builds A as the plan says and offers B as the
    cheaper option; no stronger recommendation.
16. **Selective apply** (`#content apply only ...`, in R6), and with it hs-control publishes limited to their change
    set's keys. Recommended: approve both (it is what stops one developer's apply or publish from carrying another's
    half-finished edits).
17. **World refuses to start** when tables hold invalid unapplied edits and no segments exist for this build (only
    before R6 or past the history window). Recommended: accept.
18. **No AA refunds** when a cost changes. Recommended: accept.
19. **With A, running buffs keep their data only while in the zone**; step 5 carries it across seamless moves.
    Recommended: accept.
20. **Item ids capped at 1,048,575** (link format). Recommended: accept.
21. **Open trades holding a changed item are cancelled.** Recommended: accept.
22. **`shared_memory` retired** for items and spells; test server start scripts change in R2. Recommended: accept.
23. **History keeps a compressed copy of every journaled row** (the cost of one-action undo). Recommended: accept.
24. **Item build rules** (`Items:Disable*`) take effect at the next world restart only. Recommended: accept.

**quest-data.md**

25. **Publish quest data with `#content apply`** (recommended: one change set for all content) or its own
    `#quest apply`.
26. **Bulk-convert in step 4** (Q8) or only when an editor opens a quest: the design plans Q8 in step 4; recommended
    here: yes, after N5 and Q10.
27. **Keep the old API spellings (`form`)** for exact behaviour (recommended, per the design's decision) or normalise.
28. **Find window before the native answer**: order Q8 after N5 and Q10 (recommended here; no client change), or
    teach `hailstone.lua` the stub (a client repository change).
29. **`plugin.try_tome_handins`** (162 scripts): drop it in converted quests or keep it as a hook. No recommendation;
    the design notes `NPC::CheckHandin` already trains tomes for guildmasters.
30. **The 37 quests reading nil qglobal globals**: fix with this work or separately. No recommendation.

**management.md**

31. **Management Add-ons section**: step 4 or step 5 (recommended step 5, with add-on API tokens).
32. **Conversation and turn-in GUI editors** (M9): end of step 4 (recommended here, the plan lists them in step 4) or
    step 5. The contract (Q9) is in step 4 either way.
33. **Review step** before a content developer's publish: no recommendation (the design ships without one; a
    `review` state is small to add).
34. **Zone Lua sandbox** (`io`, `os`): proposed once `hailstone.lua`'s file features are native (late step 4 or step
    5); whether the test runner runs as a separate unprivileged user before then, and who besides owner and admin
    gets `quests.edit`: no recommendation.
35. **Python 3 on the server** for the test runner (recommended: keep `qtest.py`) or a C++ port later.
36. **Items read-only until the registry**: recommended confirm; they become editable at R3c, AAs at R5.
37. **Node in the build image** or the GUI built on the host: no recommendation (the host has Node today).
38. **When to turn off Spire's quest hot reload**: recommended at the end of M5.
39. **Publishing from in game** (step 6): allowed or drafts only. No recommendation; decided when built.

## 5. Owner's answers (2026-12-12)

Asked directly:

- **Client changes (1-4): approved**, all on the client's `content-feed` branch for review; no merge, no push.
- **0x143a / 0x143b (6): keep them.** The in-game Server Management window must keep working on servers still running stock EQEmu code with `hailstone.lua`, so the client keeps today's 0x143a/0x143b path unchanged. Hailstone Server answers 0x143a/0x143b natively (N8c moves up next to N8a): it reads and writes the `hs_client_policy` rows instead of the file, checks GM status on the server, audits every edit, and an edit goes through the same change-set rules as the GUI (below). C1 does not drop the window.
- **Running buffs (15): A**, they keep the data they were cast with (R7 stays).
- **Review step (33): yes.** A content developer's publish (quests, content, policy) is submitted for approval; an admin or owner approves and publishes it. Admins and owners may publish their own change sets directly. Add a `submitted` / `approved` / `rejected` state to change sets in M4b/M6, with the approver recorded in the audit log.

Taken as recommended (not asked): 5, 7-12, 14, 16-28, 31, 32, 35, 36, 38.

Decided without a recommendation:

- 13 `content_flags`: stays where it is in step 4; revisit with the management Content section.
- 29 `plugin.try_tome_handins`: kept as a hook, so converted quests behave exactly as today.
- 30 nil qglobals: separate fix, not mixed into conversion (conversion must not change behaviour).
- 34 Lua sandbox: in step 5. Until then `quests.edit` is owner and admin only, and the test runner runs as the server user.
- 37 Node: in the build image (vendored tarballs, offline build), so releases build the same everywhere.
- 39 Publishing from in game: allowed under the same review rule (content developers submit, admins publish).

## 6. Status at the end of step 4 (wave 10)

Server slices are merged on `phase2/step4-content-db`. Client slices are on hailstone-client branch `content-feed`
(16 commits past `main`, with the first content feed), for the owner's review: approved (section 5), not merged, not
pushed. "Live" means the slice's live test was run by the integrator at its wave's merge (the "live test fix" and
"live results" commits record what it found).

| Wave | Slice | State |
|---|---|---|
| 1 | N0 | built (client tools, `content-feed`) |
| 1 | N1, N2, N3, N4, R1, Q1, Q2, M1 | built, live |
| 2 | N5, N6, N7a, N8a, R2, R3a, Q3, M2 | built, live |
| 3 | N7c | built (client, `content-feed`), live (`kits.quest`'s 7c part, `kit_categories_*.quest`) |
| 3 | N8b, R3b, Q4, M3 | built, live |
| 4 | R3c, Q5, M4a | built, live; R3c's hand check `mold.sh` not run |
| 5 | R4, R6, Q6, M4b | built, live |
| 6 | R5, R7, R8, Q7, Q10, M4c, M6 | built, live |
| 7 | R5b | built: server half merged, client half on `content-feed`; live |
| 7 | M5, M6b, Q8, Q9 | built, live; Q8's conversion of the test server run (all 16 batches) |
| 8 | M7 | built; live scripts run; the `gui.md` browser checklist (sections 1-8) not run |
| 8 | N8c | built: server half merged, client half (C1) on `content-feed`; live `policy_c1.sh`; the client's file fallback and downgrade not checked by hand; `management.sh` (saves made by hand in the window) not run |
| 8 | W7F | built, live |
| 9 | M8 | built; the `gui.md` content checklist (section 9) not run |
| 10 | M9 | built, live (`gui_http.sh` quest data checks, the offline walk, `gui_quest_data_live.sh` in game); the `gui.md` quest data checklist (section 10) not run |
| 10 | N9 | built: content-feed.md, the design statuses, databases.md; the client `server/README.md` "Hailstone Servers" section was already written on `content-feed` |

**Left for the owner** (hand checks and one image change):

- `utils/content_registry/smoke/mold.sh`: R3c's `m_summon_held` with a retired blade through a transformation mold
  (the combine is by hand).
- `utils/hailstone_native/smoke/management.sh`: saves in the in-game Server Management window, made by hand.
- `utils/control/smoke/gui.md`: the browser checklists of M7 (sections 1-8), M8 (section 9) and M9 (section 10).
- The C1 client by hand: with `World:ContentFeed` off and a `hailstone.cfg` in `client_files`, the file's rules
  apply; a world restarted without bit 1 during a session sends the client back to the server's files.
- Node in the build image (answer 37): `hs-control/web/tools/install-node.sh` and the two Dockerfile lines in
  `gui.md` go into hailstone-test-server's `docker/Dockerfile`; not done yet (Node is installed into the running
  container by hand).
- Reviewing and merging the client branch `content-feed`.

**Left for step 5 and later** (by the designs and the owner's answers): the zone Lua sandbox and who besides owner and admin
gets `quests.edit` (34); running buffs keeping their data across zones and seamless moves (19); the management
Add-ons section and add-on API tokens (31); file distribution ("Patching at login", 0x1434/0x1435) and group and pet
vitals (interest levels, 0x143c/0x143d), which stay with `hailstone.lua`; `content_flags`, revisited with the
management Content section (13). The 37 quests reading nil qglobal globals are a separate fix (30).
